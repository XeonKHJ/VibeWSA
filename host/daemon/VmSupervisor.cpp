#include "VmSupervisor.h"
#include "../core/AddonManager.h"
#include "../core/GzipStream.h"
#include "../core/PackagePaths.h"
#include "../core/TextUtil.h"
#include "../core/WhpPreflight.h"

#include <bcrypt.h>
#include <objbase.h>
#include <psapi.h>
#include <tlhelp32.h>
#include <winioctl.h>

#include <algorithm>
#include <array>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <unordered_set>

namespace
{
std::wstring QuoteArg(const std::wstring& arg)
{
    if (arg.find_first_of(L" \t\"") == std::wstring::npos)
    {
        return arg;
    }
    std::wstring out = L"\"";
    for (wchar_t ch : arg)
    {
        if (ch == L'"')
        {
            out += L"\\\"";
        }
        else
        {
            out.push_back(ch);
        }
    }
    out.push_back(L'"');
    return out;
}

HANDLE SendConsoleShutdown(const std::wstring& consolePipe)
{
    if (consolePipe.empty())
    {
        return INVALID_HANDLE_VALUE;
    }
    HANDLE h = ::CreateFileW(
        consolePipe.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE)
    {
        return INVALID_HANDLE_VALUE;
    }
    const char cmd[] = "\nsu 0 sync; su 0 setprop sys.powerctl shutdown\n";
    DWORD written = 0;
    const BOOL ok = ::WriteFile(h, cmd, static_cast<DWORD>(sizeof(cmd) - 1), &written, nullptr);
    if (!ok || written == 0)
    {
        ::CloseHandle(h);
        return INVALID_HANDLE_VALUE;
    }
    // Keep handle open until crosvm exits so v_console_input does not see BrokenPipe!
    return h;
}

struct ImageManifestFlags
{
    bool osReadOnly = false;
    bool isUserRelease = false;
    uint64_t userdataImgBytes = 0;
    std::string userdataImgSha256;
};

ImageManifestFlags ReadImageManifestFlags(const std::filesystem::path& imageDir)
{
    ImageManifestFlags flags;
    std::ifstream in(imageDir / L"manifest.txt");
    if (!in)
    {
        return flags;
    }
    std::string line;
    while (std::getline(in, line))
    {
        if (!line.empty() && line.back() == '\r')
        {
            line.pop_back();
        }
        if (line == "os_readonly=1")
        {
            flags.osReadOnly = true;
        }
        else if (line == "build_type=user")
        {
            flags.isUserRelease = true;
        }
        else if (line.rfind("userdata_img_bytes=", 0) == 0)
        {
            try
            {
                flags.userdataImgBytes = std::stoull(line.substr(19));
            }
            catch (...)
            {
                flags.userdataImgBytes = 0;
            }
        }
        else if (line.rfind("userdata_img_sha256=", 0) == 0)
        {
            flags.userdataImgSha256 = line.substr(20);
        }
    }
    return flags;
}

void InitializeSparseUserdataIfMissing(
    const std::filesystem::path& srcImg, const std::filesystem::path& dstImg)
{
    if (std::filesystem::is_regular_file(dstImg))
    {
        return;
    }
    if (!std::filesystem::is_regular_file(srcImg))
    {
        throw std::runtime_error("missing template userdata.img: " + srcImg.string());
    }
    std::filesystem::create_directories(dstImg.parent_path());
    const auto tmpDst = dstImg.wstring() + L".init_tmp";
    ::DeleteFileW(tmpDst.c_str());

    HANDLE hIn = ::CreateFileW(
        srcImg.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_SEQUENTIAL_SCAN,
        nullptr);
    if (hIn == INVALID_HANDLE_VALUE)
    {
        throw std::runtime_error(
            "cannot open template userdata.img for reading (err="
            + std::to_string(::GetLastError()) + "): " + srcImg.string());
    }

    LARGE_INTEGER totalSize{};
    if (!::GetFileSizeEx(hIn, &totalSize))
    {
        ::CloseHandle(hIn);
        throw std::runtime_error("GetFileSizeEx failed on template userdata.img");
    }

    HANDLE hOut = ::CreateFileW(
        tmpDst.c_str(),
        GENERIC_READ | GENERIC_WRITE,
        0,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (hOut == INVALID_HANDLE_VALUE)
    {
        const DWORD err = ::GetLastError();
        ::CloseHandle(hIn);
        throw std::runtime_error(
            "cannot create writable userdata.img in diskDir (err=" + std::to_string(err)
            + "): " + dstImg.string());
    }

    DWORD bytesRet = 0;
    ::DeviceIoControl(hOut, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &bytesRet, nullptr);

    if (!::SetFilePointerEx(hOut, totalSize, nullptr, FILE_BEGIN) || !::SetEndOfFile(hOut))
    {
        const DWORD err = ::GetLastError();
        ::CloseHandle(hOut);
        ::CloseHandle(hIn);
        ::DeleteFileW(tmpDst.c_str());
        throw std::runtime_error(
            "failed sizing sparse userdata.img (err=" + std::to_string(err) + ")");
    }

    constexpr DWORD kChunk = 1024 * 1024;
    std::vector<uint8_t> buf(kChunk);
    LARGE_INTEGER offset{};
    while (offset.QuadPart < totalSize.QuadPart)
    {
        DWORD got = 0;
        if (!::ReadFile(hIn, buf.data(), kChunk, &got, nullptr))
        {
            const DWORD err = ::GetLastError();
            ::CloseHandle(hOut);
            ::CloseHandle(hIn);
            ::DeleteFileW(tmpDst.c_str());
            throw std::runtime_error(
                "failed reading template userdata.img (err=" + std::to_string(err) + ")");
        }
        if (got == 0)
        {
            break;
        }
        bool anyNonZero = false;
        const uint64_t* words = reinterpret_cast<const uint64_t*>(buf.data());
        const size_t wordCount = got / sizeof(uint64_t);
        for (size_t i = 0; i < wordCount; ++i)
        {
            if (words[i] != 0)
            {
                anyNonZero = true;
                break;
            }
        }
        if (!anyNonZero)
        {
            for (size_t i = wordCount * sizeof(uint64_t); i < got; ++i)
            {
                if (buf[i] != 0)
                {
                    anyNonZero = true;
                    break;
                }
            }
        }
        if (anyNonZero)
        {
            ::SetFilePointerEx(hOut, offset, nullptr, FILE_BEGIN);
            DWORD written = 0;
            if (!::WriteFile(hOut, buf.data(), got, &written, nullptr) || written != got)
            {
                const DWORD err = ::GetLastError();
                ::CloseHandle(hOut);
                ::CloseHandle(hIn);
                ::DeleteFileW(tmpDst.c_str());
                throw std::runtime_error(
                    "failed writing sparse userdata.img chunk (err=" + std::to_string(err) + ")");
            }
        }
        offset.QuadPart += got;
    }

    if (offset.QuadPart != totalSize.QuadPart)
    {
        ::CloseHandle(hOut);
        ::CloseHandle(hIn);
        ::DeleteFileW(tmpDst.c_str());
        throw std::runtime_error(
            "unexpected EOF initializing sparse userdata.img (copied "
            + std::to_string(offset.QuadPart) + " of " + std::to_string(totalSize.QuadPart)
            + " bytes)");
    }

    ::FlushFileBuffers(hOut);
    ::CloseHandle(hOut);
    ::CloseHandle(hIn);

    if (!::MoveFileExW(tmpDst.c_str(), dstImg.c_str(), MOVEFILE_REPLACE_EXISTING))
    {
        const DWORD err = ::GetLastError();
        ::DeleteFileW(tmpDst.c_str());
        throw std::runtime_error(
            "failed finalizing sparse userdata.img (err=" + std::to_string(err) + ")");
    }
    std::cout << "daemon_userdata_initialized path=" << dstImg.string() << '\n';
}
bool IsValidCddDeviceSerial(std::string_view s) noexcept
{
    // Android CDD Section 3.2.2: ro.serialno MUST match ^([a-zA-Z0-9]{6,20})$
    // (Google Checkin rejects non-alphanumeric characters such as hyphens).
    if (s.size() < 6 || s.size() > 20)
    {
        return false;
    }
    for (unsigned char ch : s)
    {
        const bool isDigit = (ch >= '0' && ch <= '9');
        const bool isUpper = (ch >= 'A' && ch <= 'Z');
        const bool isLower = (ch >= 'a' && ch <= 'z');
        if (!isDigit && !isUpper && !isLower)
        {
            return false;
        }
    }
    return true;
}

std::string GenerateRandomDeviceSerial()
{
    std::array<uint8_t, 5> rnd{};
    if (::BCryptGenRandom(
            nullptr,
            rnd.data(),
            static_cast<ULONG>(rnd.size()),
            BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
    {
        GUID g{};
        if (FAILED(::CoCreateGuid(&g)))
        {
            throw std::runtime_error("failed generating random device serial");
        }
        const auto* bytes = reinterpret_cast<const uint8_t*>(&g);
        for (size_t i = 0; i < rnd.size(); ++i)
        {
            rnd[i] = bytes[i];
        }
    }
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string serial = "WSAWHP";
    serial.reserve(16);
    for (uint8_t b : rnd)
    {
        serial.push_back(kHex[(b >> 4) & 0x0F]);
        serial.push_back(kHex[b & 0x0F]);
    }
    return serial;
}
}  // namespace

std::string VmSupervisor::GenerateGuidString()
{
    GUID guid{};
    if (FAILED(::CoCreateGuid(&guid)))
    {
        throw std::runtime_error("CoCreateGuid failed");
    }
    wchar_t buf[64]{};
    const int n = ::StringFromGUID2(guid, buf, static_cast<int>(std::size(buf)));
    if (n <= 2)
    {
        throw std::runtime_error("StringFromGUID2 failed");
    }
    std::wstring s(buf + 1, static_cast<size_t>(n - 3));  // strip { }
    std::transform(s.begin(), s.end(), s.begin(), ::towlower);
    return Narrow(s);
}

std::string VmSupervisor::LoadOrCreateDeviceSerial(const std::filesystem::path& diskDir)
{
    const auto serialPath = diskDir / L"device_serial.txt";
    try
    {
        if (std::filesystem::is_regular_file(serialPath))
        {
            std::ifstream in(serialPath, std::ios::binary);
            std::string existing;
            if (in && std::getline(in, existing))
            {
                while (!existing.empty() &&
                       (existing.back() == '\r' || existing.back() == '\n' ||
                        existing.back() == ' ' || existing.back() == '\t'))
                {
                    existing.pop_back();
                }
                size_t start = 0;
                while (start < existing.size() &&
                       (existing[start] == ' ' || existing[start] == '\t'))
                {
                    ++start;
                }
                existing.erase(0, start);
                if (IsValidCddDeviceSerial(existing))
                {
                    return existing;
                }
            }
        }
    }
    catch (const std::exception& e)
    {
        std::cerr << "daemon_device_serial_read_warn: " << e.what() << '\n';
    }

    const std::string fresh = GenerateRandomDeviceSerial();
    try
    {
        std::filesystem::create_directories(diskDir);
        const auto tmpPath =
            serialPath.wstring() + L".tmp." + std::to_wstring(::GetCurrentProcessId());
        HANDLE hOut = ::CreateFileW(
            tmpPath.c_str(),
            GENERIC_WRITE,
            0,
            nullptr,
            CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);
        if (hOut != INVALID_HANDLE_VALUE)
        {
            const std::string payload = fresh + "\n";
            DWORD written = 0;
            const BOOL ok = ::WriteFile(
                hOut, payload.data(), static_cast<DWORD>(payload.size()), &written, nullptr);
            if (ok && written == payload.size())
            {
                ::FlushFileBuffers(hOut);
            }
            ::CloseHandle(hOut);
            if (ok && written == payload.size())
            {
                if (!::MoveFileExW(
                        tmpPath.c_str(),
                        serialPath.c_str(),
                        MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
                {
                    std::cerr << "daemon_device_serial_persist_warn: MoveFileExW err="
                              << ::GetLastError() << '\n';
                    ::DeleteFileW(tmpPath.c_str());
                }
            }
            else
            {
                ::DeleteFileW(tmpPath.c_str());
            }
        }
        else
        {
            std::cerr << "daemon_device_serial_persist_warn: CreateFileW err="
                      << ::GetLastError() << '\n';
        }
    }
    catch (const std::exception& e)
    {
        std::cerr << "daemon_device_serial_persist_warn: " << e.what() << '\n';
    }
    return fresh;
}

std::vector<std::wstring> VmSupervisor::ReadKernelCmdlineTokens(const std::filesystem::path& path)
{
    std::ifstream in(path);
    if (!in)
    {
        throw std::runtime_error("cannot read kernel-cmdline.txt: " + path.string());
    }
    std::vector<std::wstring> tokens;
    std::string tok;
    while (in >> tok)
    {
        tokens.push_back(Widen(tok));
    }
    return tokens;
}

VmSupervisor::VmSupervisor(VmConfig config) : m_config(std::move(config))
{
    if (m_config.diskDir.empty())
    {
        m_config.diskDir = m_config.imageDir;
    }
    m_hostGuid = GenerateGuidString();
    if (m_config.enableConsolePipe)
    {
        m_consolePipe = L"\\\\.\\pipe\\WsaDaemonConsole_" + Widen(m_hostGuid.substr(0, 8));
    }
}

VmSupervisor::~VmSupervisor()
{
    try
    {
        Stop(std::chrono::seconds(15));
    }
    catch (...)
    {
    }
}

std::wstring VmSupervisor::VmControlPipe() const
{
    return L"\\\\.\\pipe\\" + Widen(m_hostGuid) + L"\\vm-control";
}

std::wstring VmSupervisor::ControlPipe() const
{
    return L"\\\\.\\pipe\\" + Widen(m_hostGuid) + L"\\vsock-guest-22355";
}

std::wstring VmSupervisor::DisplayCtrlPipe() const
{
    return L"\\\\.\\pipe\\" + Widen(m_hostGuid) + L"\\wsa-display-ctrl";
}

std::wstring VmSupervisor::ZeroCopyPipe() const
{
    return L"\\\\.\\pipe\\" + Widen(m_hostGuid) + L"\\wsa-zerocopy";
}

std::wstring VmSupervisor::NetCtrlPipe() const
{
    return L"\\\\.\\pipe\\" + Widen(m_hostGuid) + L"\\wsa-net-ctrl";
}

std::wstring VmSupervisor::SlirpCtrlPipe() const
{
    return L"\\\\.\\pipe\\" + Widen(m_hostGuid) + L"\\wsa-slirp-ctrl";
}

std::wstring VmSupervisor::SndCtrlPipe() const
{
    return L"\\\\.\\pipe\\" + Widen(m_hostGuid) + L"\\wsa-snd-ctrl";
}

std::wstring VmSupervisor::ProxyVsockPipe() const
{
    return L"\\\\.\\pipe\\" + Widen(m_hostGuid) + L"\\vsock-22357";
}

std::wstring VmSupervisor::MediaCtrlPipe() const
{
    return L"\\\\.\\pipe\\" + Widen(m_hostGuid) + L"\\wsa-media-ctrl";
}

bool VmSupervisor::QueryMediaBridgeControl(
    const std::string& jsonReq,
    std::string& jsonRespOut,
    uint32_t timeoutMs) const
{
    jsonRespOut.clear();
    const std::wstring pipePath = MediaCtrlPipe();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    HANDLE h = INVALID_HANDLE_VALUE;
    while (std::chrono::steady_clock::now() < deadline)
    {
        h = ::CreateFileW(
            pipePath.c_str(),
            GENERIC_READ | GENERIC_WRITE,
            0,
            nullptr,
            OPEN_EXISTING,
            FILE_FLAG_OVERLAPPED,
            nullptr);
        if (h != INVALID_HANDLE_VALUE) break;
        const DWORD err = ::GetLastError();
        if (err == ERROR_PIPE_BUSY)
        {
            ::WaitNamedPipeW(pipePath.c_str(), 100);
        }
        else
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }
    if (h == INVALID_HANDLE_VALUE) return false;

    HANDLE evt = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!evt)
    {
        ::CloseHandle(h);
        return false;
    }

    std::string line = jsonReq;
    if (line.empty() || line.back() != '\n') line.push_back('\n');

    OVERLAPPED wov{};
    wov.hEvent = evt;
    DWORD written = 0;
    bool ok = ::WriteFile(h, line.data(), static_cast<DWORD>(line.size()), &written, &wov) != FALSE;
    if (!ok && ::GetLastError() == ERROR_IO_PENDING)
    {
        if (::WaitForSingleObject(evt, timeoutMs) == WAIT_OBJECT_0)
        {
            ok = ::GetOverlappedResult(h, &wov, &written, FALSE) != FALSE;
        }
        else
        {
            ::CancelIoEx(h, &wov);
        }
    }

    std::string resp;
    if (ok)
    {
        char buf[2048];
        while (resp.size() < 65536 && resp.find('\n') == std::string::npos)
        {
            ::ResetEvent(evt);
            OVERLAPPED rov{};
            rov.hEvent = evt;
            DWORD got = 0;
            BOOL rok = ::ReadFile(h, buf, sizeof(buf), &got, &rov);
            if (!rok)
            {
                if (::GetLastError() == ERROR_IO_PENDING)
                {
                    if (::WaitForSingleObject(evt, timeoutMs) != WAIT_OBJECT_0 ||
                        !::GetOverlappedResult(h, &rov, &got, FALSE))
                    {
                        ::CancelIoEx(h, &rov);
                        break;
                    }
                }
                else
                {
                    break;
                }
            }
            if (got == 0) break;
            resp.append(buf, got);
        }
    }
    ::CloseHandle(evt);
    ::CloseHandle(h);
    while (!resp.empty() && (resp.back() == '\n' || resp.back() == '\r')) resp.pop_back();
    jsonRespOut = std::move(resp);
    return !jsonRespOut.empty();
}

std::filesystem::path VmSupervisor::ActiveOsImgPath() const
{
    std::lock_guard lk(m_mutex);
    return m_activeOsImg;
}

std::filesystem::path VmSupervisor::ActiveUserdataImgPath() const
{
    std::lock_guard lk(m_mutex);
    return m_activeUserdataImg;
}

std::filesystem::path VmSupervisor::ActiveAddonImgPath() const
{
    std::lock_guard lk(m_mutex);
    return m_activeAddonImg;
}

std::vector<std::string> VmSupervisor::ActiveAddonIds() const
{
    std::lock_guard lk(m_mutex);
    return m_activeAddonIds;
}

std::string VmSupervisor::DeviceSerial() const
{
    std::lock_guard lk(m_mutex);
    return m_deviceSerial;
}

std::string VmSupervisor::UserdataInitSource() const
{
    std::lock_guard lk(m_mutex);
    return m_userdataInitSource;
}

bool VmSupervisor::IsRunning() const noexcept
{
    std::lock_guard lk(m_mutex);
    if (!m_proc)
    {
        return false;
    }
    DWORD code = 0;
    return ::GetExitCodeProcess(m_proc, &code) && code == STILL_ACTIVE;
}

void VmSupervisor::Start()
{
    std::lock_guard lk(m_mutex);
    if (m_proc)
    {
        DWORD code = 0;
        if (::GetExitCodeProcess(m_proc, &code) && code == STILL_ACTIVE)
        {
            return;
        }
        ::CloseHandle(m_proc);
        m_proc = nullptr;
    }

    const auto whpStatus = wsa::whp::CheckHypervisorPlatform(false);
    if (!whpStatus.hypervisorPresent)
    {
        throw std::runtime_error("WHP preflight failed: " + whpStatus.detail);
    }

    std::filesystem::create_directories(m_config.logDir);
    if (!m_config.diskDir.empty())
    {
        std::filesystem::create_directories(m_config.diskDir);
    }

    const auto manifestFlags = ReadImageManifestFlags(m_config.imageDir);
    m_isReleaseUserBuild = manifestFlags.isUserRelease;

    const auto crosvmExe = m_config.runtimeDir / L"crosvm.exe";
    const auto kernelPath = m_config.imageDir / L"kernel";
    const auto initrdPath = m_config.imageDir / L"initrd.img";
    const auto cmdlinePath = m_config.imageDir / L"kernel-cmdline.txt";

    // When os_readonly=1 (G5+ layout), os.img contains ONLY immutable EROFS partitions and is
    // mounted 100% read-only (ro=true) directly from imageDir (e.g. WindowsApps) with zero copy!
    // For legacy os_readonly=0 packages (where /metadata resides inside os.img), NEVER force ro=true.
    std::filesystem::path osImg;
    bool mountOsReadOnly = false;
    if (manifestFlags.osReadOnly)
    {
        osImg = m_config.imageDir / L"os.img";
        mountOsReadOnly = true;
    }
    else
    {
        const auto diskOsImg = m_config.diskDir / L"os.img";
        osImg = std::filesystem::is_regular_file(diskOsImg)
            ? diskOsImg
            : (m_config.imageDir / L"os.img");
        mountOsReadOnly = false;
    }

    const auto dataImg = m_config.diskDir / L"userdata.img";
    m_userdataInitSource = "existing";
    m_userdataInitElapsedMs.store(0, std::memory_order_release);
    m_userdataInitSparseWrittenBytes.store(0, std::memory_order_release);
    if (!std::filesystem::is_regular_file(dataImg))
    {
        const auto compressedTemplate = m_config.imageDir / L"userdata.img.gz";
        if (std::filesystem::is_regular_file(compressedTemplate))
        {
            const auto t0 = std::chrono::steady_clock::now();
            const auto res = wsa::gzip::DecompressGzipToSparseFile(
                compressedTemplate,
                dataImg,
                manifestFlags.userdataImgBytes,
                manifestFlags.userdataImgSha256);
            const auto ms = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - t0).count());
            m_userdataInitSource = "gzip";
            m_userdataInitElapsedMs.store(ms, std::memory_order_release);
            m_userdataInitSparseWrittenBytes.store(res.nonZeroBytesWritten, std::memory_order_release);
            std::cout << "daemon_userdata_initialized path=" << dataImg.string()
                      << " source=gzip uncompressed_bytes=" << res.uncompressedBytes
                      << " sparse_written_bytes=" << res.nonZeroBytesWritten
                      << " elapsed_ms=" << ms
                      << " sha256=" << res.sha256Hex << '\n';
        }
        else if (m_config.diskDir != m_config.imageDir)
        {
            const auto t0 = std::chrono::steady_clock::now();
            InitializeSparseUserdataIfMissing(m_config.imageDir / L"userdata.img", dataImg);
            const auto ms = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - t0).count());
            m_userdataInitSource = "copy";
            m_userdataInitElapsedMs.store(ms, std::memory_order_release);
        }
    }

    for (const auto& req : {crosvmExe, kernelPath, initrdPath, osImg, dataImg, cmdlinePath})
    {
        if (!std::filesystem::is_regular_file(req))
        {
            throw std::runtime_error("missing required WHP file: " + req.string());
        }
    }

    m_activeOsImg = osImg;
    m_activeUserdataImg = dataImg;
    m_deviceSerial = LoadOrCreateDeviceSerial(m_config.diskDir);
    m_activeAddonImg.clear();
    m_activeAddonIds.clear();
    if (!m_config.addonsDir.empty())
    {
        try
        {
            wsa::addon::AddonManager addonMgr(m_config.addonsDir);
            const std::filesystem::path bundledAddonsDir = wsa::pkg::IsRunningPackaged()
                ? (wsa::pkg::PackagedInstalledLocation() / L"addons")
                : (m_config.imageDir.parent_path() / L"addons");
            if (addonMgr.SeedBundledAddonsIfNeeded(bundledAddonsDir))
            {
                std::cout << "daemon_seeded_bundled_addons from=" << bundledAddonsDir.string()
                          << " to=" << m_config.addonsDir.string() << '\n';
            }
            const auto sel = addonMgr.ResolveActiveAddonImage();
            if (sel.hasActiveAddon && std::filesystem::is_regular_file(sel.activeImagePath))
            {
                m_activeAddonImg = sel.activeImagePath;
                m_activeAddonIds = sel.activeIds;
            }
        }
        catch (const std::exception& e)
        {
            std::cerr << "daemon_addon_resolve_warn: " << e.what() << '\n';
        }
    }
    m_osReadOnly.store(mountOsReadOnly, std::memory_order_release);
    std::cout << "daemon_vm_disks os_img=" << osImg.string()
              << " os_ro=" << (mountOsReadOnly ? "true" : "false")
              << " userdata_img=" << dataImg.string()
              << " addon_img=" << (m_activeAddonImg.empty() ? "none" : m_activeAddonImg.string())
              << '\n';

    if (!m_job)
    {
        m_job = ::CreateJobObjectW(nullptr, nullptr);
        if (m_job)
        {
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
            jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            ::SetInformationJobObject(
                m_job, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
        }
    }

    // Launch isolated H5 media bridge (D3D11VA hardware decoder + Media Foundation camera)
    // in the same Job Object before crosvm starts so vsock-22358 / vsock-22359 pipes are ready.
    if (!m_config.mediaBridgeExe.empty() && std::filesystem::is_regular_file(m_config.mediaBridgeExe))
    {
        std::wostringstream mbCmd;
        mbCmd << QuoteArg(m_config.mediaBridgeExe.wstring())
              << L" --host-guid " << Widen(m_hostGuid)
              << L" --camera-mode " << Widen(m_config.cameraMode.empty() ? "auto" : m_config.cameraMode)
              << L" --parent-pid " << ::GetCurrentProcessId();
        std::wstring mbCmdStr = mbCmd.str();

        SECURITY_ATTRIBUTES mbSa{};
        mbSa.nLength = sizeof(mbSa);
        mbSa.bInheritHandle = TRUE;
        HANDLE hMbLog = ::CreateFileW(
            (m_config.logDir / L"media-bridge.log").c_str(),
            GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE,
            &mbSa,
            CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);

        STARTUPINFOW mbSi{};
        mbSi.cb = sizeof(mbSi);
        mbSi.dwFlags = STARTF_USESTDHANDLES;
        mbSi.hStdInput = INVALID_HANDLE_VALUE;
        mbSi.hStdOutput = hMbLog;
        mbSi.hStdError = hMbLog;

        PROCESS_INFORMATION mbPi{};
        if (::CreateProcessW(
                m_config.mediaBridgeExe.c_str(),
                mbCmdStr.data(),
                nullptr,
                nullptr,
                TRUE,
                CREATE_NO_WINDOW | CREATE_SUSPENDED,
                nullptr,
                m_config.mediaBridgeExe.parent_path().c_str(),
                &mbSi,
                &mbPi))
        {
            if (m_job)
            {
                ::AssignProcessToJobObject(m_job, mbPi.hProcess);
            }
            ::ResumeThread(mbPi.hThread);
            ::CloseHandle(mbPi.hThread);
            m_mediaProc = mbPi.hProcess;
            m_mediaBridgePid.store(mbPi.dwProcessId, std::memory_order_release);
            std::string probeResp;
            QueryMediaBridgeControl("{\"cmd\":\"status\"}", probeResp, 2500);
            std::cout << "daemon_media_bridge_started pid=" << mbPi.dwProcessId
                      << " camera_mode=" << m_config.cameraMode << '\n';
        }
        else
        {
            std::cerr << "daemon_media_bridge_warn: CreateProcessW failed err="
                      << ::GetLastError() << '\n';
        }
        if (hMbLog != INVALID_HANDLE_VALUE) ::CloseHandle(hMbLog);
    }

    std::wostringstream cmd;
    cmd << QuoteArg(crosvmExe.wstring())
        << L" run-mp --hypervisor whpx"
        << L" --cpus " << m_config.cpus
        << L" --mem " << m_config.memMb
        << L" --socket " << QuoteArg(VmControlPipe())
        << L" --initrd " << QuoteArg(initrdPath.wstring());
    for (const auto& tok : ReadKernelCmdlineTokens(cmdlinePath))
    {
        if (tok.rfind(L"androidboot.serialno=", 0) == 0)
        {
            continue;
        }
        cmd << L" --params " << QuoteArg(tok);
    }
    cmd << L" --params " << QuoteArg(L"androidboot.serialno=" + Widen(m_deviceSerial));
    if (!m_activeAddonImg.empty())
    {
        cmd << L" --params androidboot.wsa_addon=1";
    }
    const std::wstring osRoOpt = mountOsReadOnly ? L",ro=true,sparse=false" : L"";
    cmd << L" --block " << QuoteArg(L"path=" + osImg.wstring() + osRoOpt + L",pci-address=00:01.0")
        << L" --block " << QuoteArg(L"path=" + dataImg.wstring() + L",pci-address=00:02.0");
    if (!m_activeAddonImg.empty())
    {
        cmd << L" --block "
            << QuoteArg(L"path=" + m_activeAddonImg.wstring() + L",ro=true,sparse=false,pci-address=00:03.0");
    }
    cmd << L" --host-guid " << Widen(m_hostGuid)
        << L" --vsock cid=3";
    if (m_config.enableAudio)
    {
        if (m_config.enableAudioCapture)
        {
            cmd << L" --virtio-snd "
                << QuoteArg(
                       L"backend=winaudio,capture=true,num_output_devices=1,num_input_devices=1,"
                       L"num_output_streams=2,num_input_streams=1");
        }
        else
        {
            cmd << L" --virtio-snd "
                << QuoteArg(
                       L"backend=winaudio,capture=false,num_output_devices=1,num_input_devices=0,"
                       L"num_output_streams=2,num_input_streams=0");
        }
    }
    else
    {
        cmd << L" --virtio-snd "
            << QuoteArg(
                   L"backend=null,capture=false,num_output_devices=1,num_input_devices=0,"
                   L"num_output_streams=1,num_input_streams=0");
    }
    cmd << L" --gpu "
        << QuoteArg(
               L"backend=gfxstream,context-types=gfxstream-vulkan:gfxstream-composer,"
               L"egl=false,gles=false,glx=false,surfaceless=false,vulkan=true,wsi=vk,"
               L"displays=[[mode=windowed[256,256],hidden=true,dpi=[160,160],refresh-rate=60]]")
        << L" --serial "
        << QuoteArg(
               L"hardware=serial,num=1,type=file,path="
               + (m_config.logDir / L"earlycon.log").wstring() + L",earlycon=true")
        << L" --serial "
        << QuoteArg(
               L"hardware=virtio-console,num=1,type=file,path="
               + (m_config.logDir / L"kernel_hvc0.log").wstring() + L",console=true");
    if (m_config.enableConsolePipe && !m_consolePipe.empty())
    {
        cmd << L" --serial "
            << QuoteArg(L"hardware=virtio-console,num=2,type=namedpipe,path=" + m_consolePipe);
    }
    cmd << L" --logs-directory " << QuoteArg(m_config.logDir.wstring())
        << L" " << QuoteArg(kernelPath.wstring());

    // Set required WHP environment variables for child crosvm process
    ::SetEnvironmentVariableW(L"WSA_VSOCK_HOST_PORTS", L"22355");
    ::SetEnvironmentVariableW(L"WSA_DISPLAY_CTRL_PIPE", DisplayCtrlPipe().c_str());
    ::SetEnvironmentVariableW(L"WSA_ZEROCOPY_PIPE", ZeroCopyPipe().c_str());
    ::SetEnvironmentVariableW(L"WSA_NET_CTRL_PIPE", NetCtrlPipe().c_str());
    ::SetEnvironmentVariableW(L"WSA_SLIRP_CTRL_PIPE", SlirpCtrlPipe().c_str());
    ::SetEnvironmentVariableW(L"WSA_SND_CTRL_PIPE", SndCtrlPipe().c_str());

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE hOut = ::CreateFileW(
        (m_config.logDir / L"crosvm.stdout.log").c_str(),
        GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        &sa,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    HANDLE hErr = ::CreateFileW(
        (m_config.logDir / L"crosvm.stderr.log").c_str(),
        GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        &sa,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = INVALID_HANDLE_VALUE;
    si.hStdOutput = hOut;
    si.hStdError = hErr;

    std::wstring cmdLine = cmd.str();
    PROCESS_INFORMATION pi{};
    const BOOL created = ::CreateProcessW(
        crosvmExe.c_str(),
        cmdLine.data(),
        nullptr,
        nullptr,
        TRUE,
        CREATE_NO_WINDOW | CREATE_SUSPENDED,
        nullptr,
        m_config.runtimeDir.c_str(),
        &si,
        &pi);
    if (hOut != INVALID_HANDLE_VALUE) ::CloseHandle(hOut);
    if (hErr != INVALID_HANDLE_VALUE) ::CloseHandle(hErr);
    if (!created)
    {
        throw std::runtime_error(
            "CreateProcessW(crosvm.exe) failed err=" + std::to_string(::GetLastError()));
    }
    if (m_job)
    {
        ::AssignProcessToJobObject(m_job, pi.hProcess);
    }
    ::ResumeThread(pi.hThread);
    ::CloseHandle(pi.hThread);

    m_proc = pi.hProcess;
    m_crosvmPid.store(pi.dwProcessId, std::memory_order_release);
    m_running.store(true, std::memory_order_release);
    std::cout << "daemon_vm_started crosvm_pid=" << pi.dwProcessId
              << " host_guid=" << m_hostGuid
              << " device_serial=" << m_deviceSerial
              << " vm_control_pipe=" << Narrow(VmControlPipe()) << '\n';
}

int VmSupervisor::Stop(std::chrono::seconds timeout)
{
    HANDLE procToWait = nullptr;
    HANDLE mediaProcToWait = nullptr;
    HANDLE jobToClose = nullptr;
    DWORD pid = 0;
    {
        std::lock_guard lk(m_mutex);
        procToWait = m_proc;
        m_proc = nullptr;
        mediaProcToWait = m_mediaProc;
        m_mediaProc = nullptr;
        jobToClose = m_job;
        m_job = nullptr;
        pid = m_crosvmPid.exchange(0, std::memory_order_acq_rel);
        m_mediaBridgePid.store(0, std::memory_order_release);
        m_running.store(false, std::memory_order_release);
    }
    if (mediaProcToWait)
    {
        std::string dummy;
        QueryMediaBridgeControl("{\"cmd\":\"shutdown\"}", dummy, 800);
    }
    if (!procToWait)
    {
        if (mediaProcToWait)
        {
            if (::WaitForSingleObject(mediaProcToWait, 2000) != WAIT_OBJECT_0)
            {
                ::TerminateProcess(mediaProcToWait, 0);
                ::WaitForSingleObject(mediaProcToWait, 1000);
            }
            ::CloseHandle(mediaProcToWait);
        }
        if (jobToClose) ::CloseHandle(jobToClose);
        return 0;
    }

    DWORD exitCode = 0;
    const bool stillAlive =
        ::GetExitCodeProcess(procToWait, &exitCode) && exitCode == STILL_ACTIVE;
    if (stillAlive)
    {
        // Prefer graceful guest S5 shutdown:
        // 1) On userdebug with console pipe, send `su 0 sync; su 0 setprop sys.powerctl shutdown`.
        // 2) Otherwise (including release user builds with no debug shell), send ACPI powerbtn first
        //    so Linux flushes & unmounts F2FS /data and ext4 /metadata cleanly, then fall back to `crosvm stop`.
        HANDLE consoleHandle = INVALID_HANDLE_VALUE;
        bool signaled = false;
        if (m_config.enableConsolePipe && !m_isReleaseUserBuild)
        {
            consoleHandle = SendConsoleShutdown(m_consolePipe);
            if (consoleHandle != INVALID_HANDLE_VALUE)
            {
                if (::WaitForSingleObject(procToWait, 5000) == WAIT_OBJECT_0)
                {
                    signaled = true;
                }
            }
        }
        if (!signaled)
        {
            std::string pwrOut;
            if (RunCrosvmSubcommand(
                    L"powerbtn " + QuoteArg(VmControlPipe()), pwrOut, std::chrono::seconds(5)) == 0)
            {
                if (::WaitForSingleObject(procToWait, 8000) == WAIT_OBJECT_0)
                {
                    signaled = true;
                }
            }
        }
        if (!signaled)
        {
            std::string out;
            if (RunCrosvmSubcommand(L"stop " + QuoteArg(VmControlPipe()), out, std::chrono::seconds(10)) == 0)
            {
                signaled = true;
            }
        }
        const DWORD waitMs = static_cast<DWORD>(
            std::chrono::duration_cast<std::chrono::milliseconds>(timeout).count());
        if (::WaitForSingleObject(procToWait, waitMs) != WAIT_OBJECT_0)
        {
            std::cerr << "daemon_vm_stop timed out waiting for crosvm pid=" << pid
                      << ", terminating job\n";
            if (jobToClose)
            {
                ::TerminateJobObject(jobToClose, 0);
            }
            else
            {
                ::TerminateProcess(procToWait, 0);
            }
            ::WaitForSingleObject(procToWait, 5000);
        }
        ::GetExitCodeProcess(procToWait, &exitCode);
        if (consoleHandle != INVALID_HANDLE_VALUE)
        {
            ::CloseHandle(consoleHandle);
        }
    }
    ::CloseHandle(procToWait);
    if (mediaProcToWait)
    {
        if (::WaitForSingleObject(mediaProcToWait, 2000) != WAIT_OBJECT_0)
        {
            ::TerminateProcess(mediaProcToWait, 0);
            ::WaitForSingleObject(mediaProcToWait, 1000);
        }
        ::CloseHandle(mediaProcToWait);
    }
    if (jobToClose)
    {
        ::TerminateJobObject(jobToClose, 0);
        ::CloseHandle(jobToClose);
    }
    // Brief settle so Windows releases sparse disk file locks cleanly
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    std::cout << "daemon_vm_stopped pid=" << pid << " exit_code=" << exitCode << '\n';
    return static_cast<int>(exitCode);
}

std::vector<DWORD> VmSupervisor::ListCrosvmTreePids() const
{
    const DWORD rootPid = m_crosvmPid.load(std::memory_order_acquire);
    if (rootPid == 0)
    {
        return {};
    }
    HANDLE snap = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE)
    {
        return {rootPid};
    }
    std::vector<std::pair<DWORD, DWORD>> edges;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (::Process32FirstW(snap, &pe))
    {
        do
        {
            edges.emplace_back(pe.th32ProcessID, pe.th32ParentProcessID);
        } while (::Process32NextW(snap, &pe));
    }
    ::CloseHandle(snap);

    std::unordered_set<DWORD> tree{rootPid};
    bool added = true;
    while (added)
    {
        added = false;
        for (const auto& [pid, ppid] : edges)
        {
            if (tree.count(ppid) && !tree.count(pid))
            {
                tree.insert(pid);
                added = true;
            }
        }
    }
    return std::vector<DWORD>(tree.begin(), tree.end());
}

RamSnapshot VmSupervisor::QueryCrosvmRam() const
{
    RamSnapshot snap{};
    const auto pids = ListCrosvmTreePids();
    for (DWORD pid : pids)
    {
        HANDLE h = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, FALSE, pid);
        if (!h)
        {
            h = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        }
        if (!h)
        {
            continue;
        }
        PROCESS_MEMORY_COUNTERS_EX pmc{};
        pmc.cb = sizeof(pmc);
        if (::GetProcessMemoryInfo(h, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc)))
        {
            snap.processCount++;
            snap.workingSetMb += static_cast<double>(pmc.WorkingSetSize) / (1024.0 * 1024.0);
            snap.privateCommitMb += static_cast<double>(pmc.PrivateUsage) / (1024.0 * 1024.0);
        }
        ::CloseHandle(h);
    }
    return snap;
}

uint32_t VmSupervisor::TrimCrosvmWorkingSets() const
{
    uint32_t trimmed = 0;
    for (DWORD pid : ListCrosvmTreePids())
    {
        HANDLE h = ::OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_SET_QUOTA, FALSE, pid);
        if (h)
        {
            if (::EmptyWorkingSet(h))
            {
                ++trimmed;
            }
            ::CloseHandle(h);
        }
    }
    return trimmed;
}

int VmSupervisor::RunCrosvmSubcommand(
    const std::wstring& args, std::string& stdoutOut, std::chrono::seconds timeout) const
{
    stdoutOut.clear();
    const auto crosvmExe = m_config.runtimeDir / L"crosvm.exe";
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE hRead = nullptr;
    HANDLE hWrite = nullptr;
    if (!::CreatePipe(&hRead, &hWrite, &sa, 0))
    {
        return -1;
    }
    ::SetHandleInformation(hRead, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = INVALID_HANDLE_VALUE;
    si.hStdOutput = hWrite;
    si.hStdError = hWrite;

    std::wstring cmdLine = QuoteArg(crosvmExe.wstring()) + L" " + args;
    PROCESS_INFORMATION pi{};
    const BOOL ok = ::CreateProcessW(
        crosvmExe.c_str(),
        cmdLine.data(),
        nullptr,
        nullptr,
        TRUE,
        CREATE_NO_WINDOW,
        nullptr,
        m_config.runtimeDir.c_str(),
        &si,
        &pi);
    ::CloseHandle(hWrite);
    if (!ok)
    {
        ::CloseHandle(hRead);
        return -1;
    }

    std::thread reader([hRead, &stdoutOut] {
        char buf[4096];
        DWORD got = 0;
        while (::ReadFile(hRead, buf, sizeof(buf), &got, nullptr) && got > 0)
        {
            stdoutOut.append(buf, got);
        }
    });

    const DWORD waitMs = static_cast<DWORD>(
        std::chrono::duration_cast<std::chrono::milliseconds>(timeout).count());
    if (::WaitForSingleObject(pi.hProcess, waitMs) != WAIT_OBJECT_0)
    {
        ::TerminateProcess(pi.hProcess, 1);
    }
    DWORD exitCode = 1;
    ::GetExitCodeProcess(pi.hProcess, &exitCode);
    ::CloseHandle(pi.hProcess);
    ::CloseHandle(pi.hThread);
    if (reader.joinable())
    {
        reader.join();
    }
    ::CloseHandle(hRead);
    return static_cast<int>(exitCode);
}
