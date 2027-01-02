#include "AddonManager.h"
#include "ErofsWriter.h"
#include "Ext4Reader.h"
#include "TextUtil.h"

#include <windows.h>
#include <bcrypt.h>
#include <objbase.h>
#include <winhttp.h>

#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <map>
#include <regex>
#include <sstream>
#include <stdexcept>

namespace wsa::addon
{
namespace
{

using winrt::Windows::Data::Json::JsonArray;
using winrt::Windows::Data::Json::JsonObject;
using winrt::Windows::Data::Json::JsonValue;

constexpr uint16_t kElfMachineX86_64 = 62;
constexpr uint16_t kElfMachineAarch64 = 183;
constexpr uint32_t kPtLoad = 1;
constexpr uint32_t kPtDynamic = 2;
constexpr uint32_t kShtDynsym = 11;
constexpr int64_t kDtStrtab = 5;
constexpr int64_t kDtSymtab = 6;
constexpr int64_t kDtStrsz = 10;

constexpr wchar_t kOfficialPlayStoreSysImgBase[] =
    L"https://dl.google.com/android/repository/sys-img/google_apis_playstore/";
constexpr wchar_t kOfficialPlayStoreXmlUrl[] =
    L"https://dl.google.com/android/repository/sys-img/google_apis_playstore/sys-img2-3.xml";

uint16_t ReadLe16(const uint8_t* p) noexcept
{
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

uint32_t ReadLe32(const uint8_t* p) noexcept
{
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8)
        | (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

uint64_t ReadLe64(const uint8_t* p) noexcept
{
    return static_cast<uint64_t>(ReadLe32(p)) | (static_cast<uint64_t>(ReadLe32(p + 4)) << 32);
}

std::string BytesToLowerHex(const uint8_t* data, size_t len)
{
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out(len * 2, '\0');
    for (size_t i = 0; i < len; ++i)
    {
        out[i * 2] = kHex[(data[i] >> 4) & 0x0F];
        out[i * 2 + 1] = kHex[data[i] & 0x0F];
    }
    return out;
}

std::string ToLowerAscii(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

bool EndsWithIgnoreCase(std::string_view text, std::string_view suffix) noexcept
{
    if (text.size() < suffix.size()) return false;
    const size_t off = text.size() - suffix.size();
    for (size_t i = 0; i < suffix.size(); ++i)
    {
        if (std::tolower(static_cast<unsigned char>(text[off + i]))
            != std::tolower(static_cast<unsigned char>(suffix[i])))
        {
            return false;
        }
    }
    return true;
}

bool StartsWith(std::string_view text, std::string_view prefix) noexcept
{
    return text.size() >= prefix.size() && text.compare(0, prefix.size(), prefix) == 0;
}

std::string CurrentUtcIso8601()
{
    const auto now = std::chrono::system_clock::now();
    const std::time_t tt = std::chrono::system_clock::to_time_t(now);
    std::tm utc{};
    gmtime_s(&utc, &tt);
    std::ostringstream oss;
    oss << std::put_time(&utc, "%Y-%m-%dT%H:%M:%SZ");
    return oss.str();
}

class CngHasher
{
public:
    explicit CngHasher(LPCWSTR algId)
    {
        if (::BCryptOpenAlgorithmProvider(&m_alg, algId, nullptr, 0) < 0)
        {
            throw std::runtime_error("BCryptOpenAlgorithmProvider failed");
        }
        DWORD objLen = 0;
        DWORD cb = 0;
        if (::BCryptGetProperty(
                m_alg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&objLen), sizeof(objLen), &cb, 0)
            < 0)
        {
            Close();
            throw std::runtime_error("BCryptGetProperty(OBJECT_LENGTH) failed");
        }
        if (::BCryptGetProperty(
                m_alg, BCRYPT_HASH_LENGTH, reinterpret_cast<PUCHAR>(&m_hashLen), sizeof(m_hashLen), &cb, 0)
            < 0)
        {
            Close();
            throw std::runtime_error("BCryptGetProperty(HASH_LENGTH) failed");
        }
        m_obj.resize(objLen);
        if (::BCryptCreateHash(
                m_alg, &m_hash, m_obj.data(), static_cast<ULONG>(m_obj.size()), nullptr, 0, 0)
            < 0)
        {
            Close();
            throw std::runtime_error("BCryptCreateHash failed");
        }
    }

    ~CngHasher() { Close(); }

    void Update(const uint8_t* data, size_t len)
    {
        if (len == 0) return;
        if (::BCryptHashData(m_hash, const_cast<PUCHAR>(data), static_cast<ULONG>(len), 0) < 0)
        {
            throw std::runtime_error("BCryptHashData failed");
        }
    }

    std::string FinalHex()
    {
        std::vector<uint8_t> digest(m_hashLen);
        if (::BCryptFinishHash(m_hash, digest.data(), static_cast<ULONG>(digest.size()), 0) < 0)
        {
            throw std::runtime_error("BCryptFinishHash failed");
        }
        return BytesToLowerHex(digest.data(), digest.size());
    }

private:
    void Close() noexcept
    {
        if (m_hash) { ::BCryptDestroyHash(m_hash); m_hash = nullptr; }
        if (m_alg) { ::BCryptCloseAlgorithmProvider(m_alg, 0); m_alg = nullptr; }
    }

    BCRYPT_ALG_HANDLE m_alg{nullptr};
    BCRYPT_HASH_HANDLE m_hash{nullptr};
    std::vector<uint8_t> m_obj;
    DWORD m_hashLen{0};
};

std::string Sha256Bytes(const uint8_t* data, size_t len)
{
    CngHasher h(BCRYPT_SHA256_ALGORITHM);
    h.Update(data, len);
    return h.FinalHex();
}

std::string Sha256File(const std::filesystem::path& path)
{
    HANDLE hIn = ::CreateFileW(
        path.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_SEQUENTIAL_SCAN,
        nullptr);
    if (hIn == INVALID_HANDLE_VALUE)
    {
        throw std::runtime_error("cannot open file for SHA-256: " + path.string());
    }
    CngHasher h(BCRYPT_SHA256_ALGORITHM);
    std::vector<uint8_t> buf(1024 * 1024);
    for (;;)
    {
        DWORD got = 0;
        if (!::ReadFile(hIn, buf.data(), static_cast<DWORD>(buf.size()), &got, nullptr))
        {
            ::CloseHandle(hIn);
            throw std::runtime_error("ReadFile failed computing SHA-256");
        }
        if (got == 0) break;
        h.Update(buf.data(), got);
    }
    ::CloseHandle(hIn);
    return h.FinalHex();
}

std::string Sha1File(const std::filesystem::path& path)
{
    HANDLE hIn = ::CreateFileW(
        path.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_SEQUENTIAL_SCAN,
        nullptr);
    if (hIn == INVALID_HANDLE_VALUE)
    {
        throw std::runtime_error("cannot open file for SHA-1: " + path.string());
    }
    CngHasher h(BCRYPT_SHA1_ALGORITHM);
    std::vector<uint8_t> buf(1024 * 1024);
    for (;;)
    {
        DWORD got = 0;
        if (!::ReadFile(hIn, buf.data(), static_cast<DWORD>(buf.size()), &got, nullptr))
        {
            ::CloseHandle(hIn);
            throw std::runtime_error("ReadFile failed computing SHA-1");
        }
        if (got == 0) break;
        h.Update(buf.data(), got);
    }
    ::CloseHandle(hIn);
    return h.FinalHex();
}

// Opens a WinHTTP session that automatically inherits Windows system proxy settings
// (IE/WinINET proxy, PAC, WPAD) AND honors optional HTTPS_PROXY / HTTP_PROXY env vars.
HINTERNET OpenWinHttpSessionWithHostProxy()
{
    auto getEnvW = [](const wchar_t* name) -> std::wstring {
        wchar_t buf[512]{};
        const DWORD n = ::GetEnvironmentVariableW(name, buf, static_cast<DWORD>(std::size(buf)));
        return (n > 0 && n < std::size(buf)) ? std::wstring(buf, n) : std::wstring{};
    };

    std::wstring envProxy = getEnvW(L"HTTPS_PROXY");
    if (envProxy.empty()) envProxy = getEnvW(L"https_proxy");
    if (envProxy.empty()) envProxy = getEnvW(L"HTTP_PROXY");
    if (envProxy.empty()) envProxy = getEnvW(L"http_proxy");

    if (!envProxy.empty())
    {
        // Strip scheme prefix (http:// or https://) for WinHTTP named proxy syntax "host:port".
        const auto schemePos = envProxy.find(L"://");
        if (schemePos != std::wstring::npos)
        {
            envProxy = envProxy.substr(schemePos + 3);
        }
        while (!envProxy.empty() && envProxy.back() == L'/') envProxy.pop_back();
        HINTERNET h = ::WinHttpOpen(
            L"WsaWhpAddonManager/1.0",
            WINHTTP_ACCESS_TYPE_NAMED_PROXY,
            envProxy.c_str(),
            WINHTTP_NO_PROXY_BYPASS,
            0);
        if (h) return h;
    }

    HINTERNET h = ::WinHttpOpen(
        L"WsaWhpAddonManager/1.0",
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0);
    if (!h)
    {
        throw std::runtime_error(
            "WinHttpOpen failed (err=" + std::to_string(::GetLastError()) + ")");
    }
    return h;
}

struct ParsedUrl
{
    std::wstring host;
    std::wstring path;
    INTERNET_PORT port{INTERNET_DEFAULT_HTTPS_PORT};
    bool isHttps{true};
};

ParsedUrl CrackHttpsUrl(const std::wstring& url)
{
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t hostBuf[256]{};
    wchar_t pathBuf[2048]{};
    uc.lpszHostName = hostBuf;
    uc.dwHostNameLength = static_cast<DWORD>(std::size(hostBuf));
    uc.lpszUrlPath = pathBuf;
    uc.dwUrlPathLength = static_cast<DWORD>(std::size(pathBuf));
    if (!::WinHttpCrackUrl(url.c_str(), static_cast<DWORD>(url.size()), 0, &uc))
    {
        throw std::runtime_error("WinHttpCrackUrl failed on " + Narrow(url));
    }
    if (uc.nScheme != INTERNET_SCHEME_HTTPS)
    {
        throw std::runtime_error("refusing non-HTTPS addon download URL: " + Narrow(url));
    }
    return ParsedUrl{
        std::wstring(uc.lpszHostName, uc.dwHostNameLength),
        std::wstring(uc.lpszUrlPath, uc.dwUrlPathLength),
        uc.nPort,
        true,
    };
}

std::string WinHttpDownloadString(const std::wstring& url)
{
    const auto parsed = CrackHttpsUrl(url);
    HINTERNET hSession = OpenWinHttpSessionWithHostProxy();
    HINTERNET hConnect = nullptr;
    HINTERNET hRequest = nullptr;
    auto cleanup = [&]() {
        if (hRequest) ::WinHttpCloseHandle(hRequest);
        if (hConnect) ::WinHttpCloseHandle(hConnect);
        if (hSession) ::WinHttpCloseHandle(hSession);
    };

    try
    {
        ::WinHttpSetTimeouts(hSession, 15000, 20000, 30000, 60000);
        hConnect = ::WinHttpConnect(hSession, parsed.host.c_str(), parsed.port, 0);
        if (!hConnect) throw std::runtime_error("WinHttpConnect failed");

        hRequest = ::WinHttpOpenRequest(
            hConnect,
            L"GET",
            parsed.path.c_str(),
            nullptr,
            WINHTTP_NO_REFERER,
            WINHTTP_DEFAULT_ACCEPT_TYPES,
            WINHTTP_FLAG_SECURE);
        if (!hRequest) throw std::runtime_error("WinHttpOpenRequest failed");

        if (!::WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0, nullptr, 0, 0, 0)
            || !::WinHttpReceiveResponse(hRequest, nullptr))
        {
            throw std::runtime_error(
                "HTTPS request failed (err=" + std::to_string(::GetLastError())
                + ") for " + Narrow(url));
        }

        DWORD statusCode = 0;
        DWORD statusSize = sizeof(statusCode);
        ::WinHttpQueryHeaders(
            hRequest,
            WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX,
            &statusCode,
            &statusSize,
            WINHTTP_NO_HEADER_INDEX);
        if (statusCode != 200)
        {
            throw std::runtime_error(
                "HTTPS status " + std::to_string(statusCode) + " for " + Narrow(url));
        }

        std::string body;
        std::vector<char> buf(65536);
        for (;;)
        {
            DWORD avail = 0;
            if (!::WinHttpQueryDataAvailable(hRequest, &avail) || avail == 0) break;
            const DWORD want = static_cast<DWORD>(std::min<DWORD>(avail, static_cast<DWORD>(buf.size())));
            DWORD got = 0;
            if (!::WinHttpReadData(hRequest, buf.data(), want, &got) || got == 0) break;
            body.append(buf.data(), got);
        }
        cleanup();
        return body;
    }
    catch (...)
    {
        cleanup();
        throw;
    }
}

std::string FormatDownloadDetail(
    const std::string& zipName, uint64_t done, uint64_t total, double bytesPerSec)
{
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(1);
    const double doneMb = static_cast<double>(done) / (1024.0 * 1024.0);
    const double totalMb = static_cast<double>(total) / (1024.0 * 1024.0);
    oss << "Downloading " << zipName << " — " << doneMb;
    if (total > 0)
    {
        oss << " / " << totalMb << " MiB";
    }
    else
    {
        oss << " MiB";
    }
    if (bytesPerSec >= 1024.0 * 1024.0)
    {
        oss << " (" << (bytesPerSec / (1024.0 * 1024.0)) << " MB/s)";
    }
    else if (bytesPerSec >= 1024.0)
    {
        oss << " (" << (bytesPerSec / 1024.0) << " KB/s)";
    }
    else if (bytesPerSec > 0.0)
    {
        oss << " (" << static_cast<uint64_t>(bytesPerSec) << " B/s)";
    }
    return oss.str();
}

std::string WinHttpDownloadToFile(
    const std::wstring& url,
    const std::filesystem::path& dstPath,
    uint64_t expectedSize,
    const std::string& expectedSha1,
    const std::function<void(uint64_t done, uint64_t total, double bytesPerSec)>& progressCb)
{
    const auto parsed = CrackHttpsUrl(url);
    if (dstPath.has_parent_path())
    {
        std::filesystem::create_directories(dstPath.parent_path());
    }
    const auto partPath = dstPath.wstring() + L".part";

    // Support HTTP Range resume on an existing partial file in the persistent cache.
    uint64_t resumeOffset = 0;
    {
        std::error_code ec;
        if (std::filesystem::is_regular_file(partPath, ec))
        {
            const uint64_t existing = std::filesystem::file_size(partPath, ec);
            if (!ec && existing > 0 && (expectedSize == 0 || existing < expectedSize))
            {
                resumeOffset = existing;
            }
            else if (!ec && expectedSize > 0 && existing > expectedSize)
            {
                ::DeleteFileW(partPath.c_str());
            }
        }
    }

    HINTERNET hSession = OpenWinHttpSessionWithHostProxy();
    HINTERNET hConnect = nullptr;
    HINTERNET hRequest = nullptr;
    HANDLE hOut = INVALID_HANDLE_VALUE;
    bool deletePartOnError = false;
    auto cleanup = [&]() {
        if (hOut != INVALID_HANDLE_VALUE) { ::CloseHandle(hOut); hOut = INVALID_HANDLE_VALUE; }
        if (hRequest) { ::WinHttpCloseHandle(hRequest); hRequest = nullptr; }
        if (hConnect) { ::WinHttpCloseHandle(hConnect); hConnect = nullptr; }
        if (hSession) { ::WinHttpCloseHandle(hSession); hSession = nullptr; }
    };

    try
    {
        ::WinHttpSetTimeouts(hSession, 15000, 30000, 30000, 120000);
        hConnect = ::WinHttpConnect(hSession, parsed.host.c_str(), parsed.port, 0);
        if (!hConnect) throw std::runtime_error("WinHttpConnect failed");

        DWORD statusCode = 0;
        for (int attempt = 0; attempt < 2; ++attempt)
        {
            if (hRequest) { ::WinHttpCloseHandle(hRequest); hRequest = nullptr; }
            hRequest = ::WinHttpOpenRequest(
                hConnect,
                L"GET",
                parsed.path.c_str(),
                nullptr,
                WINHTTP_NO_REFERER,
                WINHTTP_DEFAULT_ACCEPT_TYPES,
                WINHTTP_FLAG_SECURE);
            if (!hRequest) throw std::runtime_error("WinHttpOpenRequest failed");

            std::wstring rangeHeader;
            if (resumeOffset > 0)
            {
                rangeHeader = L"Range: bytes=" + std::to_wstring(resumeOffset) + L"-\r\n";
            }
            if (!::WinHttpSendRequest(
                    hRequest,
                    rangeHeader.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : rangeHeader.c_str(),
                    rangeHeader.empty() ? 0 : static_cast<DWORD>(-1),
                    nullptr,
                    0,
                    0,
                    0)
                || !::WinHttpReceiveResponse(hRequest, nullptr))
            {
                throw std::runtime_error(
                    "HTTPS download failed (err=" + std::to_string(::GetLastError())
                    + ") for " + Narrow(url));
            }

            DWORD statusSize = sizeof(statusCode);
            ::WinHttpQueryHeaders(
                hRequest,
                WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                WINHTTP_HEADER_NAME_BY_INDEX,
                &statusCode,
                &statusSize,
                WINHTTP_NO_HEADER_INDEX);
            if (statusCode == 416 && resumeOffset > 0 && attempt == 0)
            {
                ::DeleteFileW(partPath.c_str());
                resumeOffset = 0;
                continue;
            }
            break;
        }

        const bool resumed = (resumeOffset > 0 && statusCode == 206);
        if (statusCode != 200 && !resumed)
        {
            throw std::runtime_error(
                "HTTPS download status " + std::to_string(statusCode) + " for " + Narrow(url));
        }

        uint64_t totalBytes = expectedSize;
        wchar_t clBuf[64]{};
        DWORD clLen = sizeof(clBuf);
        if (::WinHttpQueryHeaders(
                hRequest,
                WINHTTP_QUERY_CONTENT_LENGTH,
                WINHTTP_HEADER_NAME_BY_INDEX,
                clBuf,
                &clLen,
                WINHTTP_NO_HEADER_INDEX))
        {
            try
            {
                const uint64_t cl = std::stoull(Narrow(clBuf));
                totalBytes = resumed ? (resumeOffset + cl) : cl;
            }
            catch (...) {}
        }

        CngHasher sha1(BCRYPT_SHA1_ALGORITHM);
        uint64_t done = 0;
        if (resumed)
        {
            // Hash existing prefix into SHA-1 and append from EOF.
            HANDLE hIn = ::CreateFileW(
                partPath.c_str(),
                GENERIC_READ,
                FILE_SHARE_READ,
                nullptr,
                OPEN_EXISTING,
                FILE_FLAG_SEQUENTIAL_SCAN,
                nullptr);
            if (hIn == INVALID_HANDLE_VALUE)
            {
                throw std::runtime_error("cannot open existing .part file for resume");
            }
            std::vector<uint8_t> preBuf(1024 * 1024);
            uint64_t hashed = 0;
            while (hashed < resumeOffset)
            {
                const DWORD want = static_cast<DWORD>(
                    std::min<uint64_t>(resumeOffset - hashed, preBuf.size()));
                DWORD got = 0;
                if (!::ReadFile(hIn, preBuf.data(), want, &got, nullptr) || got == 0)
                {
                    ::CloseHandle(hIn);
                    throw std::runtime_error("failed hashing existing .part prefix for resume");
                }
                sha1.Update(preBuf.data(), got);
                hashed += got;
            }
            ::CloseHandle(hIn);

            hOut = ::CreateFileW(
                partPath.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (hOut == INVALID_HANDLE_VALUE)
            {
                throw std::runtime_error("cannot reopen .part file for append resume");
            }
            LARGE_INTEGER endPos{};
            endPos.QuadPart = static_cast<LONGLONG>(resumeOffset);
            if (!::SetFilePointerEx(hOut, endPos, nullptr, FILE_BEGIN) || !::SetEndOfFile(hOut))
            {
                throw std::runtime_error("failed seeking .part file to resume offset");
            }
            done = resumeOffset;
        }
        else
        {
            hOut = ::CreateFileW(
                partPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (hOut == INVALID_HANDLE_VALUE)
            {
                throw std::runtime_error("cannot create download .part file");
            }
            done = 0;
        }

        std::vector<uint8_t> buf(256 * 1024);
        const uint64_t startDone = done;
        uint64_t lastReported = done;
        const auto tStart = std::chrono::steady_clock::now();
        auto lastReportTime = tStart;
        if (progressCb)
        {
            progressCb(done, totalBytes, 0.0);
        }
        for (;;)
        {
            DWORD avail = 0;
            if (!::WinHttpQueryDataAvailable(hRequest, &avail) || avail == 0) break;
            DWORD remAvail = avail;
            while (remAvail > 0)
            {
                const DWORD want = static_cast<DWORD>(std::min<DWORD>(remAvail, static_cast<DWORD>(buf.size())));
                DWORD got = 0;
                if (!::WinHttpReadData(hRequest, buf.data(), want, &got) || got == 0) break;
                sha1.Update(buf.data(), got);
                DWORD wr = 0;
                if (!::WriteFile(hOut, buf.data(), got, &wr, nullptr) || wr != got)
                {
                    throw std::runtime_error("WriteFile failed during addon download");
                }
                done += got;
                remAvail -= got;
                const auto now = std::chrono::steady_clock::now();
                const auto sinceMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                    now - lastReportTime).count();
                if (progressCb && ((done - lastReported >= 512ULL * 1024) || sinceMs >= 500))
                {
                    const double elapsedSec = std::max(
                        0.05,
                        std::chrono::duration<double>(now - tStart).count());
                    const double bps = static_cast<double>(done - startDone) / elapsedSec;
                    lastReported = done;
                    lastReportTime = now;
                    progressCb(done, totalBytes, bps);
                }
            }
        }
        ::FlushFileBuffers(hOut);
        cleanup();

        if (expectedSize > 0 && done != expectedSize)
        {
            deletePartOnError = (done > expectedSize);
            throw std::runtime_error(
                "download incomplete (got " + std::to_string(done) + " of "
                + std::to_string(expectedSize) + " bytes; retry to resume)");
        }
        const std::string actualSha1 = sha1.FinalHex();
        if (!expectedSha1.empty() && actualSha1 != ToLowerAscii(expectedSha1))
        {
            deletePartOnError = true;
            throw std::runtime_error(
                "download SHA-1 mismatch: got " + actualSha1 + ", expected " + expectedSha1);
        }
        if (progressCb)
        {
            const double elapsedSec = std::max(
                0.05,
                std::chrono::duration<double>(std::chrono::steady_clock::now() - tStart).count());
            progressCb(done, totalBytes, static_cast<double>(done - startDone) / elapsedSec);
        }

        if (!::MoveFileExW(partPath.c_str(), dstPath.c_str(), MOVEFILE_REPLACE_EXISTING))
        {
            throw std::runtime_error("MoveFileExW failed finalizing downloaded archive");
        }
        return actualSha1;
    }
    catch (...)
    {
        cleanup();
        if (deletePartOnError)
        {
            ::DeleteFileW(partPath.c_str());
        }
        throw;
    }
}

struct Elf64Info
{
    uint16_t machine{0};
    uint32_t nativeBridgeVersion{0};
};

Elf64Info ValidateElf64Binary(const std::vector<uint8_t>& data, const std::string& label, bool requireNativeBridgeItf)
{
    if (data.size() < 64 || std::memcmp(data.data(), "\x7f" "ELF", 4) != 0)
    {
        throw std::runtime_error("not a valid ELF binary: " + label);
    }
    if (data[4] != 2 || data[5] != 1)
    {
        throw std::runtime_error("expected 64-bit little-endian ELF: " + label);
    }
    const uint16_t eMachine = ReadLe16(data.data() + 18);
    const uint64_t ePhoff = ReadLe64(data.data() + 32);
    const uint64_t eShoff = ReadLe64(data.data() + 40);
    const uint16_t ePhentsize = ReadLe16(data.data() + 54);
    const uint16_t ePhnum = ReadLe16(data.data() + 56);
    const uint16_t eShentsize = ReadLe16(data.data() + 58);
    const uint16_t eShnum = ReadLe16(data.data() + 60);

    Elf64Info info{eMachine, 0};
    if (!requireNativeBridgeItf)
    {
        return info;
    }

    struct LoadSeg
    {
        uint64_t vaddr;
        uint64_t filesz;
        uint64_t offset;
    };
    std::vector<LoadSeg> loads;
    uint64_t dynOff = 0;
    uint64_t dynSz = 0;
    for (uint16_t i = 0; i < ePhnum; ++i)
    {
        const uint64_t po = ePhoff + static_cast<uint64_t>(i) * ePhentsize;
        if (po + 56 > data.size()) break;
        const uint32_t pType = ReadLe32(data.data() + po);
        const uint64_t pOffset = ReadLe64(data.data() + po + 8);
        const uint64_t pVaddr = ReadLe64(data.data() + po + 16);
        const uint64_t pFilesz = ReadLe64(data.data() + po + 32);
        if (pType == kPtLoad)
        {
            loads.push_back({pVaddr, pFilesz, pOffset});
        }
        else if (pType == kPtDynamic)
        {
            dynOff = pOffset;
            dynSz = pFilesz;
        }
    }

    auto vaddrToOff = [&](uint64_t vaddr, uint64_t size, uint64_t& outOff) -> bool {
        for (const auto& s : loads)
        {
            if (s.vaddr <= vaddr && (vaddr - s.vaddr) + size <= s.filesz)
            {
                outOff = s.offset + (vaddr - s.vaddr);
                return outOff + size <= data.size();
            }
        }
        return false;
    };

    uint64_t symVaddr = 0;
    if (eShoff > 0 && eShnum > 0 && eShentsize >= 64
        && eShoff + static_cast<uint64_t>(eShnum) * eShentsize <= data.size())
    {
        for (uint16_t i = 0; i < eShnum && symVaddr == 0; ++i)
        {
            const uint64_t so = eShoff + static_cast<uint64_t>(i) * eShentsize;
            const uint32_t shType = ReadLe32(data.data() + so + 4);
            const uint64_t shOff = ReadLe64(data.data() + so + 24);
            const uint64_t shSz = ReadLe64(data.data() + so + 32);
            const uint32_t shLink = ReadLe32(data.data() + so + 40);
            uint64_t shEntsz = ReadLe64(data.data() + so + 56);
            if (shType != kShtDynsym || shLink >= eShnum) continue;
            if (shEntsz < 24) shEntsz = 24;
            const uint64_t strSo = eShoff + static_cast<uint64_t>(shLink) * eShentsize;
            const uint64_t strOff = ReadLe64(data.data() + strSo + 24);
            const uint64_t strSz = ReadLe64(data.data() + strSo + 32);
            if (strOff + strSz > data.size() || shOff + shSz > data.size()) continue;
            for (uint64_t off = shOff; off + 24 <= shOff + shSz; off += shEntsz)
            {
                const uint32_t stName = ReadLe32(data.data() + off);
                const uint16_t stShndx = ReadLe16(data.data() + off + 6);
                const uint64_t stVal = ReadLe64(data.data() + off + 8);
                if (stShndx == 0 || stVal == 0 || stName >= strSz) continue;
                const char* s = reinterpret_cast<const char*>(data.data() + strOff + stName);
                const size_t maxL = static_cast<size_t>(strSz - stName);
                if (maxL >= 16 && std::strncmp(s, "NativeBridgeItf", 16) == 0)
                {
                    symVaddr = stVal;
                    break;
                }
            }
        }
    }

    if (symVaddr == 0 && dynOff > 0 && dynOff + dynSz <= data.size())
    {
        uint64_t strTabVa = 0;
        uint64_t strTabSz = 0;
        uint64_t symTabVa = 0;
        for (uint64_t off = dynOff; off + 16 <= dynOff + dynSz; off += 16)
        {
            const int64_t tag = static_cast<int64_t>(ReadLe64(data.data() + off));
            const uint64_t val = ReadLe64(data.data() + off + 8);
            if (tag == 0) break;
            if (tag == kDtStrtab) strTabVa = val;
            else if (tag == kDtStrsz) strTabSz = val;
            else if (tag == kDtSymtab) symTabVa = val;
        }
        uint64_t strOff = 0;
        uint64_t symOff = 0;
        if (strTabVa && strTabSz && symTabVa && vaddrToOff(strTabVa, strTabSz, strOff)
            && vaddrToOff(symTabVa, 24, symOff))
        {
            const uint64_t maxSyms = (strOff > symOff) ? std::min<uint64_t>((strOff - symOff) / 24, 32768) : 4096;
            for (uint64_t i = 0; i < maxSyms; ++i)
            {
                const uint64_t off = symOff + i * 24;
                if (off + 24 > data.size()) break;
                const uint32_t stName = ReadLe32(data.data() + off);
                const uint16_t stShndx = ReadLe16(data.data() + off + 6);
                const uint64_t stVal = ReadLe64(data.data() + off + 8);
                if (stShndx == 0 || stVal == 0 || stName >= strTabSz) continue;
                const char* s = reinterpret_cast<const char*>(data.data() + strOff + stName);
                const size_t maxL = static_cast<size_t>(strTabSz - stName);
                if (maxL >= 16 && std::strncmp(s, "NativeBridgeItf", 16) == 0)
                {
                    symVaddr = stVal;
                    break;
                }
            }
        }
    }

    if (symVaddr == 0)
    {
        throw std::runtime_error(label + ": missing exported NativeBridgeItf symbol");
    }
    uint64_t itfOff = 0;
    if (!vaddrToOff(symVaddr, 4, itfOff))
    {
        throw std::runtime_error(label + ": NativeBridgeItf symbol outside PT_LOAD");
    }
    info.nativeBridgeVersion = ReadLe32(data.data() + itfOff);
    if (info.nativeBridgeVersion < 2 || info.nativeBridgeVersion > 9)
    {
        throw std::runtime_error(
            label + ": unsupported NativeBridgeCallbacks version "
            + std::to_string(info.nativeBridgeVersion) + " (expected 2..9)");
    }
    return info;
}

std::map<std::string, std::string> ParseBuildProps(std::string_view text)
{
    std::map<std::string, std::string> out;
    size_t pos = 0;
    while (pos < text.size())
    {
        size_t nl = text.find('\n', pos);
        if (nl == std::string_view::npos) nl = text.size();
        std::string line(text.substr(pos, nl - pos));
        pos = nl + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
            line.pop_back();
        size_t first = 0;
        while (first < line.size() && (line[first] == ' ' || line[first] == '\t')) ++first;
        if (first >= line.size() || line[first] == '#') continue;
        const size_t eq = line.find('=', first);
        if (eq == std::string::npos) continue;
        std::string k = line.substr(first, eq - first);
        std::string v = line.substr(eq + 1);
        while (!k.empty() && (k.back() == ' ' || k.back() == '\t')) k.pop_back();
        out[k] = v;
    }
    return out;
}

void ValidateNoForbiddenArtifact(const std::string& relPath)
{
    for (const char* ext : {".apk", ".apex", ".jar", ".dex"})
    {
        if (EndsWithIgnoreCase(relPath, ext))
        {
            throw std::runtime_error("forbidden package artifact in ARM64 addon: " + relPath);
        }
    }
}

void ValidateSystemSymlinkTarget(const std::string& absPath, const std::string& target)
{
    if (target.empty())
    {
        throw std::runtime_error("empty symlink target at " + absPath);
    }
    if (target[0] == '/')
    {
        if (!StartsWith(target, "/system/"))
        {
            throw std::runtime_error("symlink escapes /system/: " + absPath + " -> " + target);
        }
        return;
    }
    // Resolve relative path lexically within /system/
    std::vector<std::string> stack;
    auto pushParts = [&](const std::string& p) {
        size_t i = 0;
        while (i < p.size())
        {
            while (i < p.size() && p[i] == '/') ++i;
            if (i >= p.size()) break;
            const size_t s = i;
            while (i < p.size() && p[i] != '/') ++i;
            std::string c = p.substr(s, i - s);
            if (c == ".") continue;
            if (c == "..")
            {
                if (stack.empty())
                {
                    throw std::runtime_error(
                        "relative symlink escapes /system/: " + absPath + " -> " + target);
                }
                stack.pop_back();
            }
            else
            {
                stack.push_back(std::move(c));
            }
        }
    };
    const auto slash = absPath.rfind('/');
    pushParts(slash == std::string::npos ? "/" : absPath.substr(0, slash));
    pushParts(target);
    if (stack.empty() || stack[0] != "system")
    {
        throw std::runtime_error("relative symlink escapes /system/: " + absPath + " -> " + target);
    }
}

struct TempDirGuard
{
    std::filesystem::path dir;
    ~TempDirGuard()
    {
        if (!dir.empty())
        {
            std::error_code ec;
            std::filesystem::remove_all(dir, ec);
        }
    }
};

std::string MakeRandomHex8()
{
    GUID g{};
    ::CoCreateGuid(&g);
    uint8_t b[4]{};
    std::memcpy(b, &g.Data1, 4);
    return BytesToLowerHex(b, 4);
}

void RewriteBinfmtInterpreterPaths(std::string& bmText)
{
    static const std::pair<std::string_view, std::string_view> kRewrites[] = {
        {":/system/bin/ndk_translation_", ":/oem/system/bin/ndk_translation_"},
        {":/system/bin/berberis_program_runner_", ":/oem/system/bin/berberis_program_runner_"},
    };
    for (const auto& [oldInterp, newInterp] : kRewrites)
    {
        size_t rpos = 0;
        while ((rpos = bmText.find(oldInterp, rpos)) != std::string::npos)
        {
            bmText.replace(rpos, oldInterp.size(), newInterp);
            rpos += newInterp.size();
        }
    }
}

bool IsTrustedGoogleHttpsUrl(const std::string& url)
{
    const std::wstring wurl = Widen(url);
    URL_COMPONENTSW uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t hostBuf[256]{};
    uc.lpszHostName = hostBuf;
    uc.dwHostNameLength = static_cast<DWORD>(std::size(hostBuf));
    if (!::WinHttpCrackUrl(wurl.c_str(), static_cast<DWORD>(wurl.size()), 0, &uc))
    {
        return false;
    }
    if (uc.nScheme != INTERNET_SCHEME_HTTPS || uc.dwHostNameLength == 0)
    {
        return false;
    }
    const std::string host = ToLowerAscii(Narrow(std::wstring_view(uc.lpszHostName, uc.dwHostNameLength)));
    return host == "dl.google.com" || EndsWithIgnoreCase(host, ".google.com");
}

std::string SanitizeDownloadFileName(const std::string& url, const std::string& fallback)
{
    const auto qPos = url.find_first_of("?#");
    const std::string cleanUrl = (qPos == std::string::npos) ? url : url.substr(0, qPos);
    const auto slashPos = cleanUrl.rfind('/');
    const std::string rawName = (slashPos == std::string::npos) ? cleanUrl : cleanUrl.substr(slashPos + 1);
    const std::string base = std::filesystem::path(rawName).filename().string();
    if (base.empty() || base == "." || base == ".." || base.find('/') != std::string::npos
        || base.find('\\') != std::string::npos || base.find(':') != std::string::npos)
    {
        return fallback;
    }
    return base;
}

bool ContainsIgnoreCase(std::string_view hay, std::string_view needle)
{
    if (needle.empty()) return true;
    const std::string h = ToLowerAscii(std::string(hay));
    const std::string n = ToLowerAscii(std::string(needle));
    return h.find(n) != std::string::npos;
}

bool IsAllowedGmsAppDir(const std::string& dirName)
{
    if (StartsWith(dirName, "PrebuiltGmsCore") || StartsWith(dirName, "GmsCore"))
    {
        return true;
    }
    static const char* const kAllowed[] = {
        "Phonesky",
        "GoogleServicesFramework",
        "GoogleLoginService",
        "GooglePartnerSetup",
        "PartnerSetupPrebuilt",
        "GoogleOneTimeInitializer",
        "ConfigUpdater",
        "GoogleExtServices",
        "AndroidPlatformServices",
    };
    for (const char* a : kAllowed)
    {
        if (dirName == a) return true;
    }
    return false;
}

bool IsExcludedGmsConfigName(const std::string& name)
{
    static const char* const kExcluded[] = {
        "setupwizard",
        "velvet",
        "wellbeing",
        "androidauto",
        "gearhead",
        "pixel",
        "turbo",
        "safetyhub",
        "youtube",
        "chrome",
        "maps",
        "photos",
        "gmail",
        "drive",
        "calendar",
        "dialer",
        "contacts",
        "messaging",
        "gboard",
        "latinime",
    };
    for (const char* ex : kExcluded)
    {
        if (ContainsIgnoreCase(name, ex)) return true;
    }
    return false;
}

bool IsAllowedGmsConfigFile(const std::string& name)
{
    if (!EndsWithIgnoreCase(name, ".xml")) return false;
    if (IsExcludedGmsConfigName(name)) return false;
    return ContainsIgnoreCase(name, "google")
        || ContainsIgnoreCase(name, "gms")
        || ContainsIgnoreCase(name, "vending")
        || ContainsIgnoreCase(name, "phonesky")
        || ContainsIgnoreCase(name, "play")
        || ContainsIgnoreCase(name, "gsf");
}

bool IsAllowedGmsSharedLib(const std::string& name)
{
    if (!EndsWithIgnoreCase(name, ".so")) return false;
    if (StartsWith(name, "libgoogletest")) return false;
    return StartsWith(name, "libgmscore")
        || StartsWith(name, "libconscrypt_gmscore")
        || StartsWith(name, "libcronet")
        || StartsWith(name, "libvending")
        || StartsWith(name, "libgoogle");
}

std::string BuildDefaultBinfmtRc()
{
    return "# WSA ARM64 binfmt_misc registration\n"
           "on early-init\n"
           "    mount binfmt_misc binfmt_misc /proc/sys/fs/binfmt_misc\n\n"
           "on property:ro.dalvik.vm.native.bridge=libndk_translation.so && property:ro.dalvik.vm.isa.arm64=x86_64\n"
           "    copy /system/etc/binfmt_misc/arm64_exe /proc/sys/fs/binfmt_misc/register\n"
           "    copy /system/etc/binfmt_misc/arm64_dyn /proc/sys/fs/binfmt_misc/register\n";
}

}  // namespace

AddonManager::AddonManager(std::filesystem::path addonsDir) : m_addonsDir(std::move(addonsDir)) {}

OfficialCatalogEntry AddonManager::QueryOfficialAndroid17Catalog(const std::string& preferredApiPrefix)
{
    const std::string xml = WinHttpDownloadString(kOfficialPlayStoreXmlUrl);

    // Parse <remotePackage path="..."> ... <complete><size>...</size><checksum type="sha1">...</checksum><url>...</url></complete>
    std::vector<OfficialCatalogEntry> candidates;
    size_t pos = 0;
    while (true)
    {
        const size_t pkgStart = xml.find("<remotePackage ", pos);
        if (pkgStart == std::string::npos) break;
        const size_t pkgEnd = xml.find("</remotePackage>", pkgStart);
        if (pkgEnd == std::string::npos) break;
        const std::string block = xml.substr(pkgStart, pkgEnd - pkgStart);
        pos = pkgEnd + 16;

        std::smatch pm;
        static const std::regex kPathRe("path=\"([^\"]+)\"");
        if (!std::regex_search(block, pm, kPathRe)) continue;
        const std::string pkgPath = pm[1].str();
        if (pkgPath.find(preferredApiPrefix) == std::string::npos
            || pkgPath.find(";x86_64") == std::string::npos)
        {
            continue;
        }
        // Skip beta/preview images and 16k page size variants (WHP GKI x86_64 uses 4K pages).
        if (pkgPath.find("beta") != std::string::npos || pkgPath.find("ps16k") != std::string::npos)
        {
            continue;
        }

        std::smatch sm, cm, um;
        static const std::regex kSizeRe("<size>([0-9]+)</size>");
        static const std::regex kShaRe("<checksum[^>]*>([0-9a-fA-F]{40})</checksum>");
        static const std::regex kUrlRe("<url>([^<]+)</url>");
        if (!std::regex_search(block, sm, kSizeRe) || !std::regex_search(block, cm, kShaRe)
            || !std::regex_search(block, um, kUrlRe))
        {
            continue;
        }

        OfficialCatalogEntry entry{};
        entry.packagePath = pkgPath;
        entry.sizeBytes = std::stoull(sm[1].str());
        entry.sha1Hex = ToLowerAscii(cm[1].str());
        const std::string relUrl = um[1].str();
        entry.downloadUrl = StartsWith(relUrl, "https://")
            ? relUrl
            : (Narrow(kOfficialPlayStoreSysImgBase) + relUrl);
        if (!IsTrustedGoogleHttpsUrl(entry.downloadUrl))
        {
            continue;
        }
        const auto semi1 = pkgPath.find(';');
        const auto semi2 = (semi1 == std::string::npos) ? std::string::npos : pkgPath.find(';', semi1 + 1);
        if (semi1 != std::string::npos && semi2 != std::string::npos)
        {
            entry.apiLevel = pkgPath.substr(semi1 + 1, semi2 - semi1 - 1);
        }
        candidates.push_back(std::move(entry));
    }

    if (candidates.empty())
    {
        throw std::runtime_error(
            "no matching stable x86_64 Android 17 system image found in official Google catalog");
    }

    // Prefer highest API minor revision (e.g. android-37.2 over android-37.0).
    std::sort(
        candidates.begin(),
        candidates.end(),
        [](const OfficialCatalogEntry& a, const OfficialCatalogEntry& b) {
            return a.packagePath > b.packagePath;
        });
    return candidates.front();
}

std::vector<AddonRecord> AddonManager::ListAddons() const
{
    std::vector<AddonRecord> out;
    const auto regPath = RegistryPath();
    if (!std::filesystem::is_regular_file(regPath))
    {
        return out;
    }
    std::ifstream in(regPath, std::ios::binary);
    if (!in)
    {
        return out;
    }
    std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (content.empty())
    {
        return out;
    }
    try
    {
        const auto root = JsonObject::Parse(winrt::hstring(Widen(content)));
        if (!root.HasKey(L"addons"))
        {
            return out;
        }
        const auto arr = root.GetNamedArray(L"addons");
        for (uint32_t i = 0; i < arr.Size(); ++i)
        {
            const auto obj = arr.GetObjectAt(i);
            AddonRecord r{};
            r.id = Narrow(obj.GetNamedString(L"id", L"").c_str());
            r.installed = obj.GetNamedBoolean(L"installed", false);
            r.enabled = obj.GetNamedBoolean(L"enabled", false);
            r.version = Narrow(obj.GetNamedString(L"version", L"").c_str());
            r.sourceSdk = Narrow(obj.GetNamedString(L"sourceSdk", L"").c_str());
            r.sourceUrl = Narrow(obj.GetNamedString(L"sourceUrl", L"").c_str());
            r.imagePath = Narrow(obj.GetNamedString(L"imagePath", L"").c_str());
            r.imageSha256 = Narrow(obj.GetNamedString(L"imageSha256", L"").c_str());
            r.bundleSha256 = Narrow(obj.GetNamedString(L"bundleSha256", L"").c_str());
            r.imageSizeBytes = static_cast<uint64_t>(obj.GetNamedNumber(L"imageSizeBytes", 0.0));
            r.fileCount = static_cast<uint32_t>(obj.GetNamedNumber(L"fileCount", 0.0));
            r.symlinkCount = static_cast<uint32_t>(obj.GetNamedNumber(L"symlinkCount", 0.0));
            r.nativeBridgeVersion = static_cast<uint32_t>(obj.GetNamedNumber(L"nativeBridgeVersion", 0.0));
            r.installedUtc = Narrow(obj.GetNamedString(L"installedUtc", L"").c_str());

            // Verify image file still exists on disk.
            if (r.installed && (r.imagePath.empty() || !std::filesystem::is_regular_file(Widen(r.imagePath))))
            {
                r.installed = false;
                r.enabled = false;
            }
            if (!r.id.empty())
            {
                out.push_back(std::move(r));
            }
        }
    }
    catch (...)
    {
    }
    return out;
}

AddonRecord AddonManager::GetAddon(const std::string& id) const
{
    for (const auto& r : ListAddons())
    {
        if (r.id == id) return r;
    }
    AddonRecord empty{};
    empty.id = id;
    return empty;
}

bool AddonManager::SeedBundledAddonsIfNeeded(const std::filesystem::path& bundledAddonsDir)
{
    std::error_code ec;
    if (bundledAddonsDir.empty() || !std::filesystem::is_directory(bundledAddonsDir, ec))
    {
        return false;
    }
    const auto bundledReg = bundledAddonsDir / L"addons.json";
    if (!std::filesystem::is_regular_file(bundledReg, ec))
    {
        return false;
    }

    // Track per-addon seed history so upgrading to a newer MSIX that bundles an additional addon
    // (e.g. adding built-in `gms` alongside existing `arm64`) seeds the newly bundled addon once,
    // while NEVER re-installing an addon the user explicitly disabled or uninstalled.
    const auto seededMarkerPath = m_addonsDir / L".seeded_bundled.txt";
    std::vector<std::string> previouslySeeded;
    if (std::filesystem::is_regular_file(seededMarkerPath, ec))
    {
        std::ifstream min(seededMarkerPath, std::ios::binary);
        std::string line;
        while (std::getline(min, line))
        {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
            {
                line.pop_back();
            }
            if (!line.empty()) previouslySeeded.push_back(line);
        }
    }

    auto wasPreviouslySeeded = [&](const std::string& id) {
        return std::find(previouslySeeded.begin(), previouslySeeded.end(), id) != previouslySeeded.end();
    };

    std::vector<AddonRecord> current = ListAddons();
    auto isAlreadyPresent = [&](const std::string& id) {
        for (const auto& cur : current)
        {
            if (cur.id == id) return true;
        }
        return false;
    };

    std::ifstream in(bundledReg, std::ios::binary);
    if (!in) return false;
    std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (content.empty()) return false;

    bool changed = false;
    try
    {
        const auto root = JsonObject::Parse(winrt::hstring(Widen(content)));
        if (!root.HasKey(L"addons")) return false;
        const auto arr = root.GetNamedArray(L"addons");
        if (arr.Size() == 0) return false;

        std::filesystem::create_directories(m_addonsDir);
        for (uint32_t i = 0; i < arr.Size(); ++i)
        {
            const auto obj = arr.GetObjectAt(i);
            AddonRecord r{};
            r.id = Narrow(obj.GetNamedString(L"id", L"").c_str());
            r.installed = obj.GetNamedBoolean(L"installed", false);
            r.enabled = obj.GetNamedBoolean(L"enabled", true);
            r.version = Narrow(obj.GetNamedString(L"version", L"").c_str());
            r.sourceSdk = Narrow(obj.GetNamedString(L"sourceSdk", L"").c_str());
            r.sourceUrl = Narrow(obj.GetNamedString(L"sourceUrl", L"").c_str());
            r.imageSha256 = Narrow(obj.GetNamedString(L"imageSha256", L"").c_str());
            r.bundleSha256 = Narrow(obj.GetNamedString(L"bundleSha256", L"").c_str());
            r.imageSizeBytes = static_cast<uint64_t>(obj.GetNamedNumber(L"imageSizeBytes", 0.0));
            r.fileCount = static_cast<uint32_t>(obj.GetNamedNumber(L"fileCount", 0.0));
            r.symlinkCount = static_cast<uint32_t>(obj.GetNamedNumber(L"symlinkCount", 0.0));
            r.nativeBridgeVersion = static_cast<uint32_t>(obj.GetNamedNumber(L"nativeBridgeVersion", 0.0));
            r.installedUtc = Narrow(obj.GetNamedString(L"installedUtc", L"").c_str());
            if (r.id.empty() || !r.installed) continue;

            if (isAlreadyPresent(r.id))
            {
                if (!wasPreviouslySeeded(r.id)) previouslySeeded.push_back(r.id);
                continue;
            }
            if (wasPreviouslySeeded(r.id))
            {
                continue;
            }

            const auto imgName = Widen(r.id + "-addon.img");
            const auto srcImg = bundledAddonsDir / imgName;
            if (!std::filesystem::is_regular_file(srcImg, ec)) continue;

            const auto dstImg = m_addonsDir / imgName;
            const auto tmpImg = dstImg.wstring() + L".seed_tmp";
            std::filesystem::copy_file(srcImg, tmpImg, std::filesystem::copy_options::overwrite_existing);
            if (!r.imageSha256.empty() && Sha256File(tmpImg) != ToLowerAscii(r.imageSha256))
            {
                ::DeleteFileW(tmpImg.c_str());
                continue;
            }
            if (!::MoveFileExW(tmpImg.c_str(), dstImg.c_str(), MOVEFILE_REPLACE_EXISTING))
            {
                ::DeleteFileW(tmpImg.c_str());
                continue;
            }

            // Copy sidecar <id>.addon.prop so multi-addon merging (e.g. arm64 + gms) preserves properties.
            const auto propName = Widen(r.id + ".addon.prop");
            const auto srcProp = bundledAddonsDir / propName;
            if (std::filesystem::is_regular_file(srcProp, ec))
            {
                std::filesystem::copy_file(
                    srcProp, m_addonsDir / propName, std::filesystem::copy_options::overwrite_existing, ec);
            }

            r.imagePath = Narrow(dstImg.wstring());
            r.imageSizeBytes = std::filesystem::file_size(dstImg, ec);
            if (r.sourceUrl.empty() || StartsWith(r.sourceUrl, "local:"))
            {
                r.sourceUrl = "bundled:msix";
            }
            current.push_back(r);
            previouslySeeded.push_back(r.id);
            changed = true;
        }
    }
    catch (...)
    {
        return false;
    }

    if (!changed) return false;
    SaveRegistry(current);
    RebuildActiveSelectionUnlocked(current);
    {
        const auto tmpMarker = seededMarkerPath.wstring() + L".tmp";
        std::ofstream mout(tmpMarker, std::ios::binary | std::ios::trunc);
        for (const auto& id : previouslySeeded)
        {
            mout << id << '\n';
        }
        mout.flush();
        mout.close();
        ::MoveFileExW(tmpMarker.c_str(), seededMarkerPath.c_str(), MOVEFILE_REPLACE_EXISTING);
    }
    return true;
}

void AddonManager::SaveRegistry(const std::vector<AddonRecord>& records) const
{
    std::filesystem::create_directories(m_addonsDir);
    JsonObject root;
    root.SetNamedValue(L"schema", JsonValue::CreateStringValue(L"wsa.addons.v1"));
    JsonArray arr;
    for (const auto& r : records)
    {
        JsonObject o;
        o.SetNamedValue(L"id", JsonValue::CreateStringValue(winrt::hstring(Widen(r.id))));
        o.SetNamedValue(L"installed", JsonValue::CreateBooleanValue(r.installed));
        o.SetNamedValue(L"enabled", JsonValue::CreateBooleanValue(r.enabled));
        o.SetNamedValue(L"version", JsonValue::CreateStringValue(winrt::hstring(Widen(r.version))));
        o.SetNamedValue(L"sourceSdk", JsonValue::CreateStringValue(winrt::hstring(Widen(r.sourceSdk))));
        o.SetNamedValue(L"sourceUrl", JsonValue::CreateStringValue(winrt::hstring(Widen(r.sourceUrl))));
        o.SetNamedValue(L"imagePath", JsonValue::CreateStringValue(winrt::hstring(Widen(r.imagePath))));
        o.SetNamedValue(L"imageSha256", JsonValue::CreateStringValue(winrt::hstring(Widen(r.imageSha256))));
        o.SetNamedValue(L"bundleSha256", JsonValue::CreateStringValue(winrt::hstring(Widen(r.bundleSha256))));
        o.SetNamedValue(L"imageSizeBytes", JsonValue::CreateNumberValue(static_cast<double>(r.imageSizeBytes)));
        o.SetNamedValue(L"fileCount", JsonValue::CreateNumberValue(static_cast<double>(r.fileCount)));
        o.SetNamedValue(L"symlinkCount", JsonValue::CreateNumberValue(static_cast<double>(r.symlinkCount)));
        o.SetNamedValue(
            L"nativeBridgeVersion", JsonValue::CreateNumberValue(static_cast<double>(r.nativeBridgeVersion)));
        o.SetNamedValue(
            L"installedUtc", JsonValue::CreateStringValue(winrt::hstring(Widen(r.installedUtc))));
        arr.Append(o);
    }
    root.SetNamedValue(L"addons", arr);

    const std::string jsonText = Narrow(root.Stringify().c_str()) + "\n";
    const auto regPath = RegistryPath();
    const auto tmpPath = regPath.wstring() + L".tmp";
    {
        std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
        out.write(jsonText.data(), static_cast<std::streamsize>(jsonText.size()));
        out.flush();
    }
    ::MoveFileExW(tmpPath.c_str(), regPath.c_str(), MOVEFILE_REPLACE_EXISTING);
}

void AddonManager::WriteProgress(const AddonProgress& prog) const
{
    std::error_code ec;
    std::filesystem::create_directories(m_addonsDir, ec);
    JsonObject o;
    o.SetNamedValue(L"addonId", JsonValue::CreateStringValue(winrt::hstring(Widen(prog.addonId))));
    o.SetNamedValue(L"stage", JsonValue::CreateStringValue(winrt::hstring(Widen(prog.stage))));
    o.SetNamedValue(L"bytesDone", JsonValue::CreateNumberValue(static_cast<double>(prog.bytesDone)));
    o.SetNamedValue(L"bytesTotal", JsonValue::CreateNumberValue(static_cast<double>(prog.bytesTotal)));
    o.SetNamedValue(L"percent", JsonValue::CreateNumberValue(prog.percent));
    o.SetNamedValue(L"detail", JsonValue::CreateStringValue(winrt::hstring(Widen(prog.detail))));
    const std::string text = Narrow(o.Stringify().c_str()) + "\n";
    const auto pPath = ProgressPath();
    const auto tmp = pPath.wstring() + L".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
    }
    ::MoveFileExW(tmp.c_str(), pPath.c_str(), MOVEFILE_REPLACE_EXISTING);
}

std::string AddonManager::ReadProgressJson() const
{
    const auto pPath = ProgressPath();
    if (!std::filesystem::is_regular_file(pPath))
    {
        return "{}";
    }
    std::ifstream in(pPath, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

ActiveAddonSelection AddonManager::RebuildActiveSelectionUnlocked(
    const std::vector<AddonRecord>& records) const
{
    ActiveAddonSelection sel{};
    std::vector<AddonRecord> enabled;
    for (const auto& r : records)
    {
        if (r.installed && r.enabled && !r.imagePath.empty()
            && std::filesystem::is_regular_file(Widen(r.imagePath)))
        {
            enabled.push_back(r);
        }
    }
    std::sort(enabled.begin(), enabled.end(), [](const AddonRecord& a, const AddonRecord& b) {
        return a.id < b.id;
    });

    const auto mergedPath = m_addonsDir / L"active-addons.img";
    if (enabled.empty())
    {
        std::error_code ec;
        std::filesystem::remove(mergedPath, ec);
        return sel;
    }

    for (const auto& r : enabled)
    {
        sel.activeIds.push_back(r.id);
    }

    if (enabled.size() == 1)
    {
        // Single enabled addon: attach its standalone read-only EROFS image directly (zero duplicate disk space).
        std::error_code ec;
        std::filesystem::remove(mergedPath, ec);
        sel.hasActiveAddon = true;
        sel.activeImagePath = std::filesystem::path(Widen(enabled[0].imagePath));
        sel.activeImageSha256 = enabled[0].imageSha256;
        return sel;
    }

    // Multiple addons enabled (e.g. arm64 + gms): merge all EROFS trees + combine /addon.prop lines.
    wsa::erofs::ErofsBuilder merged("wsa_addons");
    std::string combinedProps;
    for (const auto& r : enabled)
    {
        merged.ImportFromErofsImage(std::filesystem::path(Widen(r.imagePath)));
        const auto propSidecar = m_addonsDir / Widen(r.id + ".addon.prop");
        if (std::filesystem::is_regular_file(propSidecar))
        {
            std::ifstream pin(propSidecar, std::ios::binary);
            combinedProps.append((std::istreambuf_iterator<char>(pin)), std::istreambuf_iterator<char>());
            if (!combinedProps.empty() && combinedProps.back() != '\n') combinedProps.push_back('\n');
        }
    }
    if (!combinedProps.empty())
    {
        std::vector<uint8_t> propBytes(combinedProps.begin(), combinedProps.end());
        merged.AddFileBytes("/addon.prop", std::move(propBytes), 0644, "u:object_r:system_file:s0");
    }
    sel.activeImageSha256 = merged.WriteImage(mergedPath);
    sel.hasActiveAddon = true;
    sel.activeImagePath = mergedPath;
    return sel;
}

ActiveAddonSelection AddonManager::ResolveActiveAddonImage() const
{
    const auto records = ListAddons();
    std::vector<AddonRecord> enabled;
    for (const auto& r : records)
    {
        if (r.installed && r.enabled && !r.imagePath.empty()
            && std::filesystem::is_regular_file(Widen(r.imagePath)))
        {
            enabled.push_back(r);
        }
    }
    std::sort(enabled.begin(), enabled.end(), [](const AddonRecord& a, const AddonRecord& b) {
        return a.id < b.id;
    });
    if (enabled.empty())
    {
        return {};
    }
    if (enabled.size() == 1)
    {
        ActiveAddonSelection sel{};
        sel.hasActiveAddon = true;
        sel.activeImagePath = std::filesystem::path(Widen(enabled[0].imagePath));
        sel.activeIds.push_back(enabled[0].id);
        sel.activeImageSha256 = enabled[0].imageSha256;
        return sel;
    }
    const auto mergedPath = m_addonsDir / L"active-addons.img";
    if (std::filesystem::is_regular_file(mergedPath))
    {
        ActiveAddonSelection sel{};
        sel.hasActiveAddon = true;
        sel.activeImagePath = mergedPath;
        for (const auto& r : enabled) sel.activeIds.push_back(r.id);
        sel.activeImageSha256 = Sha256File(mergedPath);
        return sel;
    }
    return RebuildActiveSelectionUnlocked(records);
}

AddonRecord AddonManager::InstallArm64Addon(const InstallOptions& opts)
{
    std::filesystem::create_directories(m_addonsDir);
    auto emitProgress = [&](std::string stage, uint64_t done, uint64_t total, std::string detail) {
        AddonProgress p{};
        p.addonId = "arm64";
        p.stage = std::move(stage);
        p.bytesDone = done;
        p.bytesTotal = total;
        p.percent = (total > 0) ? (100.0 * static_cast<double>(done) / static_cast<double>(total)) : 0.0;
        p.detail = std::move(detail);
        WriteProgress(p);
        if (opts.onProgress) opts.onProgress(p);
    };

    TempDirGuard workGuard{m_addonsDir / Widen(".work_arm64_" + MakeRandomHex8())};
    std::filesystem::create_directories(workGuard.dir);

    std::filesystem::path sourcePath = opts.localSourcePath;
    std::string sourceLabel;
    std::map<std::string, std::string> externalProps;

    try
    {
        if (sourcePath.empty())
        {
            if (!opts.acceptLicense)
            {
                throw std::runtime_error(
                    "downloading official Android ARM64 translation components from Google requires "
                    "explicit user consent (--accept-license)");
            }
            emitProgress("catalog", 0, 0, "Querying official Google Android 17 SDK catalog...");
            const auto cat = QueryOfficialAndroid17Catalog("android-" + opts.expectedSdk);
            sourceLabel = cat.downloadUrl;

            const auto cacheDir = opts.downloadCacheDir.empty() ? (m_addonsDir / L"cache") : opts.downloadCacheDir;
            std::filesystem::create_directories(cacheDir);
            const std::string zipName = SanitizeDownloadFileName(cat.downloadUrl, "android-37-x86_64.zip");
            const auto zipFile = cacheDir / Widen(zipName);

            bool cachedValid = false;
            if (std::filesystem::is_regular_file(zipFile)
                && std::filesystem::file_size(zipFile) == cat.sizeBytes)
            {
                emitProgress("verifying", 0, cat.sizeBytes, "Verifying cached official archive SHA-1...");
                if (Sha1File(zipFile) == cat.sha1Hex)
                {
                    cachedValid = true;
                }
            }
            if (!cachedValid)
            {
                emitProgress("downloading", 0, cat.sizeBytes, "Downloading " + zipName + " from dl.google.com...");
                WinHttpDownloadToFile(
                    Widen(cat.downloadUrl),
                    zipFile,
                    cat.sizeBytes,
                    cat.sha1Hex,
                    [&](uint64_t done, uint64_t total, double bps) {
                        emitProgress("downloading", done, total, FormatDownloadDetail(zipName, done, total, bps));
                    });
            }
            sourcePath = zipFile;
        }
        else
        {
            if (!std::filesystem::exists(sourcePath))
            {
                throw std::runtime_error("local addon source not found: " + sourcePath.string());
            }
            sourceLabel = "local:" + sourcePath.filename().string();
        }

        // If source is a ZIP archive, extract build.prop + system.img into workGuard.dir.
        std::filesystem::path imgOrDirPath = sourcePath;
        if (std::filesystem::is_regular_file(sourcePath) && EndsWithIgnoreCase(sourcePath.string(), ".zip"))
        {
            emitProgress("extracting", 0, 100, "Inspecting official system image ZIP...");
            wsa::ext4::ZipArchiveReader zip(sourcePath);
            if (const auto* bp = zip.FindSuffix("build.prop"))
            {
                const auto bpBytes = zip.ReadEntryBytes(*bp);
                externalProps = ParseBuildProps(
                    std::string_view(reinterpret_cast<const char*>(bpBytes.data()), bpBytes.size()));
            }
            const auto* sysEnt = zip.FindSuffix("system.img");
            if (!sysEnt)
            {
                throw std::runtime_error("ZIP archive does not contain system.img: " + sourcePath.string());
            }
            const auto extractedSys = workGuard.dir / L"extracted_system.img";
            zip.ExtractEntryToFile(*sysEnt, extractedSys, [&](uint64_t done, uint64_t total) {
                emitProgress("extracting", done, total, "Extracting x86_64/system.img...");
            });
            imgOrDirPath = extractedSys;
        }

        emitProgress("verifying", 0, 100, "Extracting and verifying ARM64 NativeBridge ELF64 binaries...");

        wsa::erofs::ErofsBuilder erofs("wsa_arm64");
        erofs.SetRootContext("u:object_r:system_file:s0");
        erofs.AddDirectory("/system", 0755, "u:object_r:system_file:s0");
        erofs.AddDirectory("/system/bin", 0755, "u:object_r:system_file:s0");
        erofs.AddDirectory("/system/etc", 0755, "u:object_r:system_file:s0");
        erofs.AddDirectory("/system/etc/binfmt_misc", 0755, "u:object_r:system_file:s0");
        erofs.AddDirectory("/system/etc/init", 0755, "u:object_r:system_file:s0");
        erofs.AddDirectory("/system/lib64", 0755, "u:object_r:system_lib_file:s0");

        std::map<std::string, std::string> props = externalProps;
        std::vector<std::pair<std::string, std::string>> regularSums;
        uint32_t symlinkCount = 0;
        uint32_t x86Count = 0;
        uint32_t arm64Count = 0;
        uint32_t proxyCount = 0;
        uint32_t nativeBridgeVer = 0;
        bool hasBinfmtRc = false;
        bool hasLdConfig = false;
        bool hasArm64Exe = false;
        bool hasArm64Dyn = false;

        auto addCheckedFile = [&](const std::string& dstAbsPath,
                                  std::vector<uint8_t> bytes,
                                  uint16_t mode,
                                  uint16_t expectedElfMachine,
                                  bool checkNativeBridgeItf) {
            ValidateNoForbiddenArtifact(dstAbsPath);
            if (expectedElfMachine != 0)
            {
                const auto ei = ValidateElf64Binary(bytes, dstAbsPath, checkNativeBridgeItf);
                if (ei.machine != expectedElfMachine)
                {
                    throw std::runtime_error(
                        dstAbsPath + ": ELF e_machine mismatch (got " + std::to_string(ei.machine)
                        + ", expected " + std::to_string(expectedElfMachine) + ")");
                }
                if (checkNativeBridgeItf)
                {
                    nativeBridgeVer = ei.nativeBridgeVersion;
                }
                if (expectedElfMachine == kElfMachineX86_64) ++x86Count;
                else if (expectedElfMachine == kElfMachineAarch64) ++arm64Count;
            }
            const std::string h = Sha256Bytes(bytes.data(), bytes.size());
            regularSums.emplace_back(dstAbsPath, h);
            const std::string ctx =
                wsa::erofs::ErofsBuilder::DefaultSelinuxContextForPath(dstAbsPath, wsa::erofs::EntryType::RegularFile);
            erofs.AddFileBytes(dstAbsPath, std::move(bytes), mode, ctx);
        };

        auto addCheckedSymlink = [&](const std::string& dstAbsPath, const std::string& target) {
            ValidateNoForbiddenArtifact(dstAbsPath);
            ValidateSystemSymlinkTarget(dstAbsPath, target);
            const std::string ctx =
                wsa::erofs::ErofsBuilder::DefaultSelinuxContextForPath(dstAbsPath, wsa::erofs::EntryType::Symlink);
            erofs.AddSymlink(dstAbsPath, target, ctx);
            ++symlinkCount;
        };

        if (std::filesystem::is_directory(imgOrDirPath))
        {
            // Local staged directory mode (e.g. directory containing system/lib64/libndk_translation.so).
            std::filesystem::path sysDir = imgOrDirPath / L"system";
            if (!std::filesystem::is_directory(sysDir / L"lib64")) sysDir = imgOrDirPath;
            if (!std::filesystem::is_regular_file(sysDir / L"lib64" / L"libndk_translation.so"))
            {
                throw std::runtime_error("missing lib64/libndk_translation.so in " + imgOrDirPath.string());
            }
            if (std::filesystem::is_regular_file(sysDir / L"build.prop"))
            {
                std::ifstream bpIn(sysDir / L"build.prop", std::ios::binary);
                std::string bpTxt((std::istreambuf_iterator<char>(bpIn)), std::istreambuf_iterator<char>());
                for (const auto& [k, v] : ParseBuildProps(bpTxt)) props[k] = v;
            }

            std::function<void(const std::filesystem::path&, const std::string&, int)> walkDir =
                [&](const std::filesystem::path& curFs, const std::string& curAbs, int depth) {
                    if (depth > 32)
                    {
                        throw std::runtime_error("local addon directory recursion depth exceeded");
                    }
                    std::vector<std::filesystem::directory_entry> items;
                    for (const auto& de : std::filesystem::directory_iterator(curFs)) items.push_back(de);
                    std::sort(items.begin(), items.end(), [](const auto& a, const auto& b) {
                        return a.path().filename().wstring() < b.path().filename().wstring();
                    });
                    for (const auto& de : items)
                    {
                        const std::string name = Narrow(de.path().filename().wstring());
                        const std::string childAbs = curAbs + "/" + name;
                        if (de.is_symlink())
                        {
                            addCheckedSymlink(childAbs, Narrow(std::filesystem::read_symlink(de.path()).wstring()));
                        }
                        else if (de.is_directory())
                        {
                            erofs.AddDirectory(
                                childAbs,
                                0755,
                                wsa::erofs::ErofsBuilder::DefaultSelinuxContextForPath(
                                    childAbs, wsa::erofs::EntryType::Directory));
                            walkDir(de.path(), childAbs, depth + 1);
                        }
                        else if (de.is_regular_file())
                        {
                            std::ifstream fin(de.path(), std::ios::binary);
                            std::vector<uint8_t> bytes(
                                (std::istreambuf_iterator<char>(fin)), std::istreambuf_iterator<char>());
                            uint16_t mode = StartsWith(childAbs, "/system/bin/") ? 0755 : 0644;
                            uint16_t mach = 0;
                            bool checkItf = false;
                            if (StartsWith(childAbs, "/system/lib64/arm64/") && EndsWithIgnoreCase(name, ".so"))
                                mach = kElfMachineAarch64;
                            else if (StartsWith(childAbs, "/system/bin/arm64/"))
                                mach = kElfMachineAarch64;
                            else if (StartsWith(childAbs, "/system/lib64/") && EndsWithIgnoreCase(name, ".so"))
                            {
                                mach = kElfMachineX86_64;
                                if (name == "libndk_translation.so") checkItf = true;
                                if (StartsWith(name, "libproxy_arm64_to_x86_64_")) ++proxyCount;
                            }
                            else if (StartsWith(childAbs, "/system/bin/"))
                                mach = kElfMachineX86_64;
                            if (childAbs == "/system/etc/ld.config.arm64.txt") hasLdConfig = true;
                            if (childAbs == "/system/etc/binfmt_misc/arm64_exe"
                                || childAbs == "/system/etc/binfmt_misc/arm64_dyn")
                            {
                                std::string bmText(reinterpret_cast<const char*>(bytes.data()), bytes.size());
                                RewriteBinfmtInterpreterPaths(bmText);
                                bytes.assign(bmText.begin(), bmText.end());
                                if (childAbs == "/system/etc/binfmt_misc/arm64_exe") hasArm64Exe = true;
                                if (childAbs == "/system/etc/binfmt_misc/arm64_dyn") hasArm64Dyn = true;
                            }
                            if (StartsWith(childAbs, "/system/etc/init/") && EndsWithIgnoreCase(name, ".rc"))
                                hasBinfmtRc = true;
                            addCheckedFile(childAbs, std::move(bytes), mode, mach, checkItf);
                        }
                    }
                };
            walkDir(sysDir, "/system", 0);
        }
        else
        {
            // Pure-Windows ext4/GPT/super/sparse image extraction!
            wsa::ext4::Ext4ImageReader reader(imgOrDirPath, "system");
            std::string prefix = reader.Stat("/system/lib64/libndk_translation.so").exists ? "/system" : "";
            if (!reader.Stat(prefix + "/lib64/libndk_translation.so").exists)
            {
                throw std::runtime_error(
                    "system image does not contain /system/lib64/libndk_translation.so");
            }

            if (reader.Stat(prefix + "/build.prop").IsFile())
            {
                const auto bpBytes = reader.ReadFile(prefix + "/build.prop");
                for (const auto& [k, v] : ParseBuildProps(
                         std::string_view(reinterpret_cast<const char*>(bpBytes.data()), bpBytes.size())))
                {
                    props[k] = v;
                }
            }

            // 1. Host x86_64 libndk_translation*, libberberis*, libproxy_arm64_to_x86_64_*
            for (const auto& de : reader.ListDir(prefix + "/lib64"))
            {
                if (!(StartsWith(de.name, "libndk_translation")
                      || StartsWith(de.name, "libberberis")
                      || StartsWith(de.name, "libproxy_arm64_to_x86_64_")))
                {
                    continue;
                }
                if (!EndsWithIgnoreCase(de.name, ".so")) continue;
                const std::string srcP = prefix + "/lib64/" + de.name;
                const std::string dstP = "/system/lib64/" + de.name;
                const auto st = reader.Stat(srcP);
                if (st.IsSymlink())
                {
                    addCheckedSymlink(dstP, reader.ReadSymlink(srcP));
                }
                else if (st.IsFile())
                {
                    if (StartsWith(de.name, "libproxy_arm64_to_x86_64_")) ++proxyCount;
                    addCheckedFile(
                        dstP,
                        reader.ReadFile(srcP),
                        0644,
                        kElfMachineX86_64,
                        de.name == "libndk_translation.so");
                }
            }

            // 2. Recursive helper for /system/lib64/arm64, /system/bin/arm64, /system/etc/berberis
            std::function<void(const std::string&, const std::string&, uint16_t, uint16_t, int)> copyTree =
                [&](const std::string& srcDir, const std::string& dstDir, uint16_t fileMode, uint16_t elfMach, int depth) {
                    if (depth > 32)
                    {
                        throw std::runtime_error("ext4 directory recursion depth exceeded");
                    }
                    if (!reader.Stat(srcDir).IsDir()) return;
                    erofs.AddDirectory(
                        dstDir,
                        0755,
                        wsa::erofs::ErofsBuilder::DefaultSelinuxContextForPath(
                            dstDir, wsa::erofs::EntryType::Directory));
                    auto ents = reader.ListDir(srcDir);
                    std::sort(ents.begin(), ents.end(), [](const auto& a, const auto& b) {
                        return a.name < b.name;
                    });
                    for (const auto& de : ents)
                    {
                        const std::string s = srcDir + "/" + de.name;
                        const std::string d = dstDir + "/" + de.name;
                        const auto st = reader.Stat(s);
                        if (st.IsSymlink())
                        {
                            addCheckedSymlink(d, reader.ReadSymlink(s));
                        }
                        else if (st.IsDir())
                        {
                            copyTree(s, d, fileMode, elfMach, depth + 1);
                        }
                        else if (st.IsFile())
                        {
                            const uint16_t checkMach = (elfMach != 0 && (fileMode == 0755 || EndsWithIgnoreCase(de.name, ".so")))
                                ? elfMach
                                : 0;
                            addCheckedFile(d, reader.ReadFile(s), fileMode, checkMach, false);
                        }
                    }
                };

            copyTree(prefix + "/lib64/arm64", "/system/lib64/arm64", 0644, kElfMachineAarch64, 0);

            // 3. Host x86_64 binfmt_misc runners + guest /system/bin/arm64
            for (const auto& de : reader.ListDir(prefix + "/bin"))
            {
                if (!(StartsWith(de.name, "ndk_translation_")
                      || StartsWith(de.name, "berberis_program_runner_")))
                {
                    continue;
                }
                const std::string srcP = prefix + "/bin/" + de.name;
                const std::string dstP = "/system/bin/" + de.name;
                const auto st = reader.Stat(srcP);
                if (st.IsSymlink())
                {
                    addCheckedSymlink(dstP, reader.ReadSymlink(srcP));
                }
                else if (st.IsFile())
                {
                    addCheckedFile(dstP, reader.ReadFile(srcP), 0755, kElfMachineX86_64, false);
                }
            }
            copyTree(prefix + "/bin/arm64", "/system/bin/arm64", 0755, kElfMachineAarch64, 0);

            // 4. ld.config.arm64.txt, binfmt_misc/arm64_*, etc/berberis, etc/init/*berberis*.rc
            if (reader.Stat(prefix + "/etc/ld.config.arm64.txt").IsFile())
            {
                addCheckedFile(
                    "/system/etc/ld.config.arm64.txt",
                    reader.ReadFile(prefix + "/etc/ld.config.arm64.txt"),
                    0644,
                    0,
                    false);
                hasLdConfig = true;
            }
            for (const auto& de : reader.ListDir(prefix + "/etc/binfmt_misc"))
            {
                if (!StartsWith(de.name, "arm64_")) continue;
                const std::string srcP = prefix + "/etc/binfmt_misc/" + de.name;
                const std::string dstP = "/system/etc/binfmt_misc/" + de.name;
                if (reader.Stat(srcP).IsFile())
                {
                    auto bmBytes = reader.ReadFile(srcP);
                    // Point binfmt_misc interpreter directly at read-only EROFS /oem/system/bin/...
                    // so /system/bin itself does not need an overlayfs mount (avoids exec_type neverallow).
                    std::string bmText(reinterpret_cast<const char*>(bmBytes.data()), bmBytes.size());
                    RewriteBinfmtInterpreterPaths(bmText);
                    bmBytes.assign(bmText.begin(), bmText.end());
                    addCheckedFile(dstP, std::move(bmBytes), 0644, 0, false);
                    if (de.name == "arm64_exe") hasArm64Exe = true;
                    if (de.name == "arm64_dyn") hasArm64Dyn = true;
                }
            }
            copyTree(prefix + "/etc/berberis", "/system/etc/berberis", 0644, 0, 0);
            for (const auto& de : reader.ListDir(prefix + "/etc"))
            {
                if (StartsWith(de.name, "cpuinfo.arm64"))
                {
                    const std::string srcP = prefix + "/etc/" + de.name;
                    if (reader.Stat(srcP).IsFile())
                    {
                        addCheckedFile("/system/etc/" + de.name, reader.ReadFile(srcP), 0644, 0, false);
                    }
                }
            }
            for (const auto& de : reader.ListDir(prefix + "/etc/init"))
            {
                if ((de.name.find("berberis") != std::string::npos
                     || de.name.find("ndk_translation") != std::string::npos)
                    && EndsWithIgnoreCase(de.name, ".rc"))
                {
                    const std::string srcP = prefix + "/etc/init/" + de.name;
                    if (reader.Stat(srcP).IsFile())
                    {
                        addCheckedFile("/system/etc/init/" + de.name, reader.ReadFile(srcP), 0644, 0, false);
                        hasBinfmtRc = true;
                    }
                }
            }
        }

        // Strict completeness & SDK match checks
        const std::string srcSdk = props.count("ro.system.build.version.sdk")
            ? props["ro.system.build.version.sdk"]
            : (props.count("ro.build.version.sdk") ? props["ro.build.version.sdk"] : "");
        if (!opts.expectedSdk.empty() && !srcSdk.empty() && srcSdk != opts.expectedSdk
            && !opts.allowSdkMismatch)
        {
            throw std::runtime_error(
                "ARM64 translator source SDK " + srcSdk + " does not match expected SDK "
                + opts.expectedSdk);
        }
        if (nativeBridgeVer == 0 || x86Count < 2 || arm64Count < 5 || !hasLdConfig
            || !hasArm64Exe || !hasArm64Dyn)
        {
            throw std::runtime_error(
                "incomplete ARM64 translator payload (nbVer=" + std::to_string(nativeBridgeVer)
                + ", x86=" + std::to_string(x86Count) + ", arm64=" + std::to_string(arm64Count)
                + ", ldCfg=" + std::to_string(hasLdConfig) + ")");
        }

        if (!hasBinfmtRc)
        {
            const std::string rc = BuildDefaultBinfmtRc();
            std::vector<uint8_t> rcBytes(rc.begin(), rc.end());
            erofs.AddFileBytes(
                "/system/etc/init/wsa_arm64_binfmt.rc",
                std::move(rcBytes),
                0644,
                "u:object_r:system_file:s0");
        }

        // Deterministic bundle SHA-256 across all extracted payload files.
        std::sort(regularSums.begin(), regularSums.end());
        std::ostringstream sumStream;
        for (const auto& [p, h] : regularSums)
        {
            sumStream << h << "  " << p << "\n";
        }
        const std::string sumsText = sumStream.str();
        const std::string bundleSha256 =
            Sha256Bytes(reinterpret_cast<const uint8_t*>(sumsText.data()), sumsText.size());

        // Write /addon.prop for Android init PropertyLoadBootDefaults() (overlayfs-independent,
        // never overwrites /system/build.prop so MSIX OS upgrades preserve their own fingerprint!).
        const std::string berberisFlags =
            props.count("ro.berberis.flags") && !props["ro.berberis.flags"].empty()
            ? props["ro.berberis.flags"]
            : "accurate-sigsegv";
        const std::string berberisVer = props.count("ro.berberis.version") ? props["ro.berberis.version"] : "";

        std::ostringstream addonProp;
        addonProp
            << "ro.product.cpu.abi=x86_64\n"
            << "ro.product.cpu.abilist=x86_64,arm64-v8a\n"
            << "ro.product.cpu.abilist32=\n"
            << "ro.product.cpu.abilist64=x86_64,arm64-v8a\n"
            << "ro.system.product.cpu.abilist=x86_64,arm64-v8a\n"
            << "ro.system.product.cpu.abilist32=\n"
            << "ro.system.product.cpu.abilist64=x86_64,arm64-v8a\n"
            << "ro.product.product.cpu.abilist=x86_64,arm64-v8a\n"
            << "ro.product.product.cpu.abilist32=\n"
            << "ro.product.product.cpu.abilist64=x86_64,arm64-v8a\n"
            << "ro.dalvik.vm.isa.arm64=x86_64\n"
            << "ro.dalvik.vm.native.bridge=libndk_translation.so\n"
            << "ro.enable.native.bridge.exec=1\n"
            << "ro.berberis.flags=" << berberisFlags << "\n";
        if (!berberisVer.empty())
        {
            addonProp << "ro.berberis.version=" << berberisVer << "\n";
        }
        const std::string propStr = addonProp.str();
        erofs.AddFileBytes(
            "/addon.prop",
            std::vector<uint8_t>(propStr.begin(), propStr.end()),
            0644,
            "u:object_r:system_file:s0");

        emitProgress("building", 50, 100, "Building read-only EROFS arm64-addon.img...");
        const auto stagedImgPath = workGuard.dir / L"arm64-addon.img.staged";
        const std::string imgSha256 = erofs.WriteImage(stagedImgPath);

        // Only after all validation, download, extraction, and EROFS construction succeed do we
        // allow the caller to stop a running VM before replacing arm64-addon.img in addonsDir.
        if (opts.beforeFinalize)
        {
            opts.beforeFinalize();
        }

        const auto outImgPath = m_addonsDir / L"arm64-addon.img";
        if (!::MoveFileExW(
                stagedImgPath.c_str(),
                outImgPath.c_str(),
                MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        {
            const DWORD err = ::GetLastError();
            throw std::runtime_error(
                "cannot commit " + outImgPath.string() + " (err=" + std::to_string(err)
                + "; shut down WSA first or pass --restart)");
        }

        // Save sidecar prop for multi-addon merging (e.g. arm64 + gms in H3).
        {
            std::ofstream pout(m_addonsDir / L"arm64.addon.prop", std::ios::binary | std::ios::trunc);
            pout.write(propStr.data(), static_cast<std::streamsize>(propStr.size()));
        }

        AddonRecord rec{};
        rec.id = "arm64";
        rec.installed = true;
        rec.enabled = opts.enableAfterInstall;
        rec.sourceSdk = srcSdk.empty() ? opts.expectedSdk : srcSdk;
        rec.version = "android-sdk-" + rec.sourceSdk
            + (berberisVer.empty() ? "" : (" / berberis-" + berberisVer));
        rec.sourceUrl = sourceLabel;
        rec.imagePath = Narrow(outImgPath.wstring());
        rec.imageSha256 = imgSha256;
        rec.bundleSha256 = bundleSha256;
        rec.imageSizeBytes = std::filesystem::file_size(outImgPath);
        rec.fileCount = static_cast<uint32_t>(regularSums.size());
        rec.symlinkCount = symlinkCount;
        rec.nativeBridgeVersion = nativeBridgeVer;
        rec.installedUtc = CurrentUtcIso8601();

        auto all = ListAddons();
        bool replaced = false;
        for (auto& existing : all)
        {
            if (existing.id == "arm64")
            {
                existing = rec;
                replaced = true;
                break;
            }
        }
        if (!replaced) all.push_back(rec);
        SaveRegistry(all);
        RebuildActiveSelectionUnlocked(all);

        emitProgress(
            "done",
            rec.imageSizeBytes,
            rec.imageSizeBytes,
            "Installed arm64-addon.img (" + std::to_string(rec.fileCount) + " files, "
                + std::to_string(proxyCount) + " proxies)");
        return rec;
    }
    catch (const std::exception& e)
    {
        emitProgress("error", 0, 0, e.what());
        throw;
    }
}

AddonRecord AddonManager::InstallGmsAddon(const InstallOptions& opts)
{
    std::filesystem::create_directories(m_addonsDir);
    auto emitProgress = [&](std::string stage, uint64_t done, uint64_t total, std::string detail) {
        AddonProgress p{};
        p.addonId = "gms";
        p.stage = std::move(stage);
        p.bytesDone = done;
        p.bytesTotal = total;
        p.percent = (total > 0) ? (100.0 * static_cast<double>(done) / static_cast<double>(total)) : 0.0;
        p.detail = std::move(detail);
        WriteProgress(p);
        if (opts.onProgress) opts.onProgress(p);
    };

    TempDirGuard workGuard{m_addonsDir / Widen(".work_gms_" + MakeRandomHex8())};
    std::filesystem::create_directories(workGuard.dir);
    const auto stageDir = workGuard.dir / L"gms_stage";
    std::filesystem::create_directories(stageDir);

    std::filesystem::path sourcePath = opts.localSourcePath;
    std::string sourceLabel;
    std::map<std::string, std::string> externalProps;

    try
    {
        if (sourcePath.empty())
        {
            if (!opts.acceptLicense)
            {
                throw std::runtime_error(
                    "downloading official Google Play & GMS components from Google Android SDK "
                    "(google_apis_playstore) requires explicit user consent (--accept-license); "
                    "note that sideloaded WSA does not pass hardware-backed Play Integrity "
                    "(MEETS_DEVICE / STRONG_INTEGRITY)");
            }
            emitProgress("catalog", 0, 0, "Querying official Google Android 17 PlayStore SDK catalog...");
            const auto cat = QueryOfficialAndroid17Catalog("android-" + opts.expectedSdk);
            sourceLabel = cat.downloadUrl;

            const auto cacheDir = opts.downloadCacheDir.empty() ? (m_addonsDir / L"cache") : opts.downloadCacheDir;
            std::filesystem::create_directories(cacheDir);
            const std::string zipName = SanitizeDownloadFileName(cat.downloadUrl, "android-37-x86_64.zip");
            const auto zipFile = cacheDir / Widen(zipName);

            bool cachedValid = false;
            if (std::filesystem::is_regular_file(zipFile)
                && std::filesystem::file_size(zipFile) == cat.sizeBytes)
            {
                emitProgress("verifying", 0, cat.sizeBytes, "Verifying cached official archive SHA-1...");
                if (Sha1File(zipFile) == cat.sha1Hex)
                {
                    cachedValid = true;
                }
            }
            if (!cachedValid)
            {
                emitProgress("downloading", 0, cat.sizeBytes, "Downloading " + zipName + " from dl.google.com...");
                WinHttpDownloadToFile(
                    Widen(cat.downloadUrl),
                    zipFile,
                    cat.sizeBytes,
                    cat.sha1Hex,
                    [&](uint64_t done, uint64_t total, double bps) {
                        emitProgress("downloading", done, total, FormatDownloadDetail(zipName, done, total, bps));
                    });
            }
            sourcePath = zipFile;
        }
        else
        {
            if (!std::filesystem::exists(sourcePath))
            {
                throw std::runtime_error("local GMS addon source not found: " + sourcePath.string());
            }
            sourceLabel = "local:" + sourcePath.filename().string();
        }

        std::filesystem::path imgOrDirPath = sourcePath;
        if (std::filesystem::is_regular_file(sourcePath) && EndsWithIgnoreCase(sourcePath.string(), ".zip"))
        {
            emitProgress("extracting", 0, 100, "Inspecting official PlayStore system image ZIP...");
            wsa::ext4::ZipArchiveReader zip(sourcePath);
            if (const auto* bp = zip.FindSuffix("build.prop"))
            {
                const auto bpBytes = zip.ReadEntryBytes(*bp);
                externalProps = ParseBuildProps(
                    std::string_view(reinterpret_cast<const char*>(bpBytes.data()), bpBytes.size()));
            }
            const auto* sysEnt = zip.FindSuffix("system.img");
            if (!sysEnt)
            {
                throw std::runtime_error("ZIP archive does not contain system.img: " + sourcePath.string());
            }
            const auto extractedImg = workGuard.dir / L"system.img";
            zip.ExtractEntryToFile(
                *sysEnt,
                extractedImg,
                [&](uint64_t done, uint64_t total) {
                    emitProgress("extracting", done, total, "Extracting system.img from official PlayStore ZIP...");
                });
            imgOrDirPath = extractedImg;
        }

        emitProgress("verifying", 0, 100, "Extracting minimal Pico/Core GMS payload (excluding bloatware)...");
        wsa::erofs::ErofsBuilder erofs("wsa_gms_addon");
        std::vector<std::pair<std::string, std::string>> regularSums;
        std::map<std::string, std::string> props = externalProps;
        std::vector<std::string> extractedPackages;
        uint32_t symlinkCount = 0;
        uint32_t stagedCounter = 0;
        bool hasGmsCore = false;
        bool hasPhonesky = false;
        bool hasGsf = false;

        auto recordPackageHit = [&](const std::string& dirName) {
            if (dirName == "Phonesky") hasPhonesky = true;
            if (dirName == "GoogleServicesFramework") hasGsf = true;
            extractedPackages.push_back(dirName);
        };

        auto addBytesChecked = [&](const std::string& dstAbsPath, std::vector<uint8_t> bytes, uint16_t mode) {
            if (bytes.empty()) return;
            const std::string h = Sha256Bytes(bytes.data(), bytes.size());
            regularSums.emplace_back(dstAbsPath, h);
            const std::string ctx =
                wsa::erofs::ErofsBuilder::DefaultSelinuxContextForPath(dstAbsPath, wsa::erofs::EntryType::RegularFile);
            erofs.AddFileBytes(dstAbsPath, std::move(bytes), mode, ctx);
        };

        auto addStagedDiskFile = [&](const std::string& dstAbsPath, const std::filesystem::path& diskPath, uint16_t mode) {
            const std::string h = Sha256File(diskPath);
            regularSums.emplace_back(dstAbsPath, h);
            const std::string ctx =
                wsa::erofs::ErofsBuilder::DefaultSelinuxContextForPath(dstAbsPath, wsa::erofs::EntryType::RegularFile);
            erofs.AddFileFromDisk(dstAbsPath, diskPath, mode, ctx);
        };

        if (std::filesystem::is_directory(imgOrDirPath))
        {
            // Local staged directory mode (e.g. directory containing product/priv-app/{PrebuiltGmsCore,Phonesky,...}).
            std::function<void(const std::filesystem::path&, const std::string&, int)> walkGmsDir =
                [&](const std::filesystem::path& curFs, const std::string& curAbs, int depth) {
                    if (depth > 32)
                    {
                        throw std::runtime_error("GMS local staging directory recursion depth exceeded");
                    }
                    std::vector<std::filesystem::directory_entry> items;
                    for (const auto& de : std::filesystem::directory_iterator(curFs)) items.push_back(de);
                    std::sort(items.begin(), items.end(), [](const auto& a, const auto& b) {
                        return a.path().filename().wstring() < b.path().filename().wstring();
                    });
                    for (const auto& de : items)
                    {
                        const std::string name = Narrow(de.path().filename().wstring());
                        if (name == "oat") continue;
                        const std::string childAbs = curAbs + "/" + name;
                        if (de.is_directory())
                        {
                            if ((curAbs == "/product/priv-app" || curAbs == "/product/app"
                                 || curAbs == "/system_ext/priv-app" || curAbs == "/system_ext/app"
                                 || curAbs == "/system/priv-app" || curAbs == "/system/app")
                                && !IsAllowedGmsAppDir(name))
                            {
                                continue;
                            }
                            if (curAbs == "/product/priv-app" || curAbs == "/product/app"
                                || curAbs == "/system_ext/priv-app" || curAbs == "/system_ext/app"
                                || curAbs == "/system/priv-app" || curAbs == "/system/app")
                            {
                                recordPackageHit(name);
                            }
                            erofs.AddDirectory(
                                childAbs,
                                0755,
                                wsa::erofs::ErofsBuilder::DefaultSelinuxContextForPath(
                                    childAbs, wsa::erofs::EntryType::Directory));
                            walkGmsDir(de.path(), childAbs, depth + 1);
                        }
                        else if (de.is_regular_file())
                        {
                            if (name == "build.prop")
                            {
                                std::ifstream fin(de.path(), std::ios::binary);
                                std::string txt(
                                    (std::istreambuf_iterator<char>(fin)), std::istreambuf_iterator<char>());
                                for (const auto& [k, v] : ParseBuildProps(txt)) props[k] = v;
                                continue;
                            }
                            const auto fsz = de.file_size();
                            if (childAbs.find("PrebuiltGmsCore") != std::string::npos
                                && EndsWithIgnoreCase(name, ".apk")
                                && childAbs.find("app_chimera") == std::string::npos)
                            {
                                hasGmsCore = true;
                            }
                            if (fsz > 1024 * 1024)
                            {
                                addStagedDiskFile(childAbs, de.path(), 0644);
                            }
                            else
                            {
                                std::ifstream fin(de.path(), std::ios::binary);
                                std::vector<uint8_t> bytes(
                                    (std::istreambuf_iterator<char>(fin)), std::istreambuf_iterator<char>());
                                addBytesChecked(childAbs, std::move(bytes), 0644);
                            }
                        }
                    }
                };
            for (const char* partName : {"product", "system_ext", "system"})
            {
                const auto sub = imgOrDirPath / Widen(partName);
                if (std::filesystem::is_directory(sub))
                {
                    erofs.AddDirectory(std::string("/") + partName, 0755, "u:object_r:system_file:s0");
                    walkGmsDir(sub, std::string("/") + partName, 0);
                }
            }
        }
        else
        {
            // Pure-Windows ext4 / GPT / Android LP '0PLA' super / sparse extraction!
            struct PartSpec
            {
                std::string partName;
                std::string mountRoot;
                bool allowRawFallback;
            };
            const std::vector<PartSpec> partSpecs = {
                {"product", "/product", true},
                {"system_ext", "/system_ext", false},
            };

            int openedPartitions = 0;
            for (const auto& ps : partSpecs)
            {
                std::unique_ptr<wsa::ext4::Ext4ImageReader> readerPtr;
                try
                {
                    readerPtr = std::make_unique<wsa::ext4::Ext4ImageReader>(
                        imgOrDirPath, ps.partName, ps.allowRawFallback);
                }
                catch (...)
                {
                    continue;
                }
                ++openedPartitions;
                auto& reader = *readerPtr;

                // Determine root prefix inside the ext4 partition (system-as-root uses /system,
                // standalone product/system_ext partitions mount directly at /).
                std::string prefix;
                if (ps.partName == "system" && reader.Stat("/system/build.prop").IsFile())
                {
                    prefix = "/system";
                }
                else if (ps.partName == "product" && reader.Stat("/product/priv-app").IsDir())
                {
                    prefix = "/product";
                }
                else if (ps.partName == "system_ext" && reader.Stat("/system_ext/priv-app").IsDir())
                {
                    prefix = "/system_ext";
                }

                for (const std::string& bpRel : {prefix + "/etc/build.prop", prefix + "/build.prop"})
                {
                    if (reader.Stat(bpRel).IsFile())
                    {
                        const auto bpBytes = reader.ReadFile(bpRel);
                        for (const auto& [k, v] : ParseBuildProps(
                                 std::string_view(reinterpret_cast<const char*>(bpBytes.data()), bpBytes.size())))
                        {
                            props[k] = v;
                        }
                    }
                }

                auto copyExt4File = [&](const std::string& srcAbs, const std::string& dstAbs, uint16_t mode) {
                    const auto st = reader.Stat(srcAbs);
                    if (!st.IsFile() || st.size == 0) return;
                    if (st.size > 1024ULL * 1024ULL)
                    {
                        const auto stagedFile = stageDir / Widen("f_" + std::to_string(++stagedCounter) + ".bin");
                        reader.ExtractFileToDisk(srcAbs, stagedFile);
                        addStagedDiskFile(dstAbs, stagedFile, mode);
                    }
                    else
                    {
                        addBytesChecked(dstAbs, reader.ReadFile(srcAbs), mode);
                    }
                };

                std::function<void(const std::string&, const std::string&, int)> copyAppTree =
                    [&](const std::string& srcDir, const std::string& dstDir, int depth) {
                        if (depth > 16)
                        {
                            throw std::runtime_error("GMS app directory depth exceeded");
                        }
                        if (!reader.Stat(srcDir).IsDir()) return;
                        erofs.AddDirectory(
                            dstDir,
                            0755,
                            wsa::erofs::ErofsBuilder::DefaultSelinuxContextForPath(
                                dstDir, wsa::erofs::EntryType::Directory));
                        auto ents = reader.ListDir(srcDir);
                        std::sort(ents.begin(), ents.end(), [](const auto& a, const auto& b) {
                            return a.name < b.name;
                        });
                        for (const auto& de : ents)
                        {
                            // Skip prebuilt ART oat/odex/vdex so guest ART compiles cleanly against our bootclasspath.
                            if (de.name == "oat") continue;
                            const std::string s = srcDir + "/" + de.name;
                            const std::string d = dstDir + "/" + de.name;
                            const auto st = reader.Stat(s);
                            if (st.IsDir())
                            {
                                // Only extract x86_64 native libs (skip arm/arm64 inside lib/ unless x86_64)
                                if (depth >= 1 && (de.name == "arm" || de.name == "arm64" || de.name == "x86"))
                                {
                                    continue;
                                }
                                copyAppTree(s, d, depth + 1);
                            }
                            else if (st.IsFile())
                            {
                                if (d.find("PrebuiltGmsCore") != std::string::npos
                                    && EndsWithIgnoreCase(de.name, ".apk")
                                    && d.find("app_chimera") == std::string::npos)
                                {
                                    hasGmsCore = true;
                                }
                                copyExt4File(s, d, 0644);
                            }
                        }
                    };

                // 1. Allowed minimal Pico/Core GMS packages under priv-app/ and app/
                for (const char* appBucket : {"priv-app", "app"})
                {
                    const std::string bucketSrc = prefix + "/" + appBucket;
                    if (!reader.Stat(bucketSrc).IsDir()) continue;
                    auto dirs = reader.ListDir(bucketSrc);
                    std::sort(dirs.begin(), dirs.end(), [](const auto& a, const auto& b) {
                        return a.name < b.name;
                    });
                    for (const auto& de : dirs)
                    {
                        if (!IsAllowedGmsAppDir(de.name)) continue;
                        const std::string s = bucketSrc + "/" + de.name;
                        if (!reader.Stat(s).IsDir()) continue;
                        recordPackageHit(de.name);
                        const std::string d = ps.mountRoot + "/" + appBucket + "/" + de.name;
                        copyAppTree(s, d, 0);
                    }
                }

                // 2. Partition-scoped permissions, sysconfig, and default-permissions XMLs
                for (const char* etcSub : {"etc/permissions", "etc/sysconfig", "etc/default-permissions"})
                {
                    const std::string srcSub = prefix + "/" + etcSub;
                    if (!reader.Stat(srcSub).IsDir()) continue;
                    auto files = reader.ListDir(srcSub);
                    std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) {
                        return a.name < b.name;
                    });
                    for (const auto& de : files)
                    {
                        if (!IsAllowedGmsConfigFile(de.name)) continue;
                        const std::string s = srcSub + "/" + de.name;
                        if (!reader.Stat(s).IsFile()) continue;
                        copyExt4File(s, ps.mountRoot + "/" + etcSub + "/" + de.name, 0644);
                    }
                }

                // 3. Google shared framework JARs (com.google.*.jar)
                const std::string fwSrc = prefix + "/framework";
                if (reader.Stat(fwSrc).IsDir())
                {
                    auto fwFiles = reader.ListDir(fwSrc);
                    std::sort(fwFiles.begin(), fwFiles.end(), [](const auto& a, const auto& b) {
                        return a.name < b.name;
                    });
                    for (const auto& de : fwFiles)
                    {
                        if (StartsWith(de.name, "com.google.") && EndsWithIgnoreCase(de.name, ".jar"))
                        {
                            const std::string s = fwSrc + "/" + de.name;
                            if (reader.Stat(s).IsFile())
                            {
                                copyExt4File(s, ps.mountRoot + "/framework/" + de.name, 0644);
                            }
                        }
                    }
                }

                // 4. Optional Google shared native libs under <part>/lib64
                const std::string libSrc = prefix + "/lib64";
                if (reader.Stat(libSrc).IsDir())
                {
                    auto libFiles = reader.ListDir(libSrc);
                    std::sort(libFiles.begin(), libFiles.end(), [](const auto& a, const auto& b) {
                        return a.name < b.name;
                    });
                    for (const auto& de : libFiles)
                    {
                        if (!IsAllowedGmsSharedLib(de.name)) continue;
                        const std::string s = libSrc + "/" + de.name;
                        if (reader.Stat(s).IsFile())
                        {
                            copyExt4File(s, ps.mountRoot + "/lib64/" + de.name, 0644);
                        }
                    }
                }

                // 5. Android 17+ GMS Core APEX extraction (`product/apex/com.google.android.gmssystem*.apex`):
                // Unpack PrebuiltGmsCore*.apk + privapp_allowlist XML + preinstalled_packages XML directly
                // into /product/priv-app/PrebuiltGmsCore/, /product/etc/permissions/, /product/etc/sysconfig/
                // so it mounts cleanly via existing read-only overlayfs with zero apexd/loop-device friction.
                const std::string apexSrc = prefix + "/apex";
                if (!hasGmsCore && ps.partName == "product" && reader.Stat(apexSrc).IsDir())
                {
                    auto apexFiles = reader.ListDir(apexSrc);
                    std::sort(apexFiles.begin(), apexFiles.end(), [](const auto& a, const auto& b) {
                        return a.name < b.name;
                    });
                    for (const auto& de : apexFiles)
                    {
                        if (!StartsWith(de.name, "com.google.android.gmssystem")
                            || !EndsWithIgnoreCase(de.name, ".apex"))
                        {
                            continue;
                        }
                        emitProgress("extracting", 35, 100, "Unpacking GmsCore from " + de.name + "...");
                        const auto apexPath = workGuard.dir / Widen(de.name);
                        reader.ExtractFileToDisk(apexSrc + "/" + de.name, apexPath);

                        wsa::ext4::ZipArchiveReader apexZip(apexPath);
                        const auto* payloadEnt = apexZip.FindSuffix("apex_payload.img");
                        if (!payloadEnt) continue;
                        const auto payloadPath = workGuard.dir / L"gmssystem_apex_payload.img";
                        apexZip.ExtractEntryToFile(*payloadEnt, payloadPath);

                        wsa::erofs::ErofsImageReader apexFs(payloadPath);
                        const auto apexRootEnts = apexFs.ListDir("/");
                        auto apexHasDir = [](const std::vector<wsa::erofs::ErofsDirEntry>& ents, const char* name) {
                            return std::any_of(ents.begin(), ents.end(), [&](const auto& e) {
                                return e.fileType == 2 && e.name == name;
                            });
                        };

                        // Extract priv-app/PrebuiltGmsCore*/*.apk -> /product/priv-app/PrebuiltGmsCore/PrebuiltGmsCore.apk
                        if (apexHasDir(apexRootEnts, "priv-app"))
                        {
                            for (const auto& appDir : apexFs.ListDir("/priv-app"))
                            {
                                if (appDir.fileType != 2
                                    || !(StartsWith(appDir.name, "PrebuiltGmsCore")
                                         || StartsWith(appDir.name, "GmsCore")))
                                {
                                    continue;
                                }
                                const std::string dirPath = "/priv-app/" + appDir.name;
                                for (const auto& fEnt : apexFs.ListDir(dirPath))
                                {
                                    if (fEnt.fileType != 1 || !EndsWithIgnoreCase(fEnt.name, ".apk")) continue;
                                    const auto stagedApk =
                                        stageDir / Widen("gmscore_" + std::to_string(++stagedCounter) + ".apk");
                                    apexFs.ExtractFileToDisk(dirPath + "/" + fEnt.name, stagedApk);
                                    addStagedDiskFile(
                                        "/product/priv-app/PrebuiltGmsCore/PrebuiltGmsCore.apk",
                                        stagedApk,
                                        0644);
                                    hasGmsCore = true;
                                }
                            }
                        }

                        // Extract APEX privapp allowlist & sysconfig XMLs into /product/etc/{permissions,sysconfig}
                        if (apexHasDir(apexRootEnts, "etc"))
                        {
                            const auto etcEnts = apexFs.ListDir("/etc");
                            for (const char* etcSub : {"permissions", "sysconfig"})
                            {
                                if (!apexHasDir(etcEnts, etcSub)) continue;
                                const std::string subPath = std::string("/etc/") + etcSub;
                                for (const auto& fEnt : apexFs.ListDir(subPath))
                                {
                                    if (fEnt.fileType != 1 || !EndsWithIgnoreCase(fEnt.name, ".xml")) continue;
                                    addBytesChecked(
                                        std::string("/product/etc/") + etcSub + "/" + fEnt.name,
                                        apexFs.ReadFileBytes(subPath + "/" + fEnt.name),
                                        0644);
                                }
                            }
                        }
                        std::error_code ec;
                        std::filesystem::remove(payloadPath, ec);
                        std::filesystem::remove(apexPath, ec);
                        if (hasGmsCore) break;
                    }
                }
            }

            if (openedPartitions == 0)
            {
                throw std::runtime_error(
                    "could not open product/system_ext/system ext4 partitions from " + imgOrDirPath.string());
            }
        }

        // Strict completeness & SDK match checks
        std::string srcSdk;
        for (const char* k : {"ro.product.build.version.sdk", "ro.system.build.version.sdk", "ro.build.version.sdk"})
        {
            if (props.count(k) && !props[k].empty())
            {
                srcSdk = props[k];
                break;
            }
        }
        if (!opts.expectedSdk.empty() && !srcSdk.empty() && srcSdk != opts.expectedSdk
            && !opts.allowSdkMismatch)
        {
            throw std::runtime_error(
                "GMS source SDK " + srcSdk + " does not match expected SDK " + opts.expectedSdk);
        }
        if (!hasGmsCore || !hasPhonesky || !hasGsf)
        {
            throw std::runtime_error(
                "incomplete GMS payload in source image (hasGmsCore=" + std::to_string(hasGmsCore)
                + ", hasPhonesky=" + std::to_string(hasPhonesky)
                + ", hasGsf=" + std::to_string(hasGsf)
                + "; ensure source is an official Google google_apis_playstore image)");
        }

        std::sort(regularSums.begin(), regularSums.end());
        std::ostringstream sumStream;
        for (const auto& [p, h] : regularSums)
        {
            sumStream << h << "  " << p << "\n";
        }
        const std::string sumsText = sumStream.str();
        const std::string bundleSha256 =
            Sha256Bytes(reinterpret_cast<const uint8_t*>(sumsText.data()), sumsText.size());

        const std::string gmsVer = props.count("ro.com.google.gmsversion") ? props["ro.com.google.gmsversion"] : "";
        std::ostringstream addonProp;
        addonProp << "ro.wsa.gms.addon=1\n";
        if (!gmsVer.empty())
        {
            addonProp << "ro.com.google.gmsversion=" << gmsVer << "\n";
        }
        const std::string propStr = addonProp.str();
        erofs.AddFileBytes(
            "/addon.prop",
            std::vector<uint8_t>(propStr.begin(), propStr.end()),
            0644,
            "u:object_r:system_file:s0");

        emitProgress("building", 50, 100, "Building read-only EROFS gms-addon.img...");
        const auto stagedImgPath = workGuard.dir / L"gms-addon.img.staged";
        const std::string imgSha256 = erofs.WriteImage(stagedImgPath);

        if (opts.beforeFinalize)
        {
            opts.beforeFinalize();
        }

        const auto outImgPath = m_addonsDir / L"gms-addon.img";
        if (!::MoveFileExW(
                stagedImgPath.c_str(),
                outImgPath.c_str(),
                MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        {
            const DWORD err = ::GetLastError();
            throw std::runtime_error(
                "cannot commit " + outImgPath.string() + " (err=" + std::to_string(err)
                + "; shut down WSA first or pass --restart)");
        }

        // Save sidecar prop for multi-addon merging (e.g. arm64 + gms -> active-addons.img).
        {
            std::ofstream pout(m_addonsDir / L"gms.addon.prop", std::ios::binary | std::ios::trunc);
            pout.write(propStr.data(), static_cast<std::streamsize>(propStr.size()));
        }

        AddonRecord rec{};
        rec.id = "gms";
        rec.installed = true;
        rec.enabled = opts.enableAfterInstall;
        rec.sourceSdk = srcSdk.empty() ? opts.expectedSdk : srcSdk;
        rec.version = "android-sdk-" + rec.sourceSdk + (gmsVer.empty() ? " / gms-core" : (" / gms-" + gmsVer));
        rec.sourceUrl = sourceLabel;
        rec.imagePath = Narrow(outImgPath.wstring());
        rec.imageSha256 = imgSha256;
        rec.bundleSha256 = bundleSha256;
        rec.imageSizeBytes = std::filesystem::file_size(outImgPath);
        rec.fileCount = static_cast<uint32_t>(regularSums.size());
        rec.symlinkCount = symlinkCount;
        rec.nativeBridgeVersion = 0;
        rec.installedUtc = CurrentUtcIso8601();

        auto all = ListAddons();
        bool replaced = false;
        for (auto& existing : all)
        {
            if (existing.id == "gms")
            {
                existing = rec;
                replaced = true;
                break;
            }
        }
        if (!replaced) all.push_back(rec);
        SaveRegistry(all);
        RebuildActiveSelectionUnlocked(all);

        emitProgress(
            "done",
            rec.imageSizeBytes,
            rec.imageSizeBytes,
            "Installed gms-addon.img (" + std::to_string(rec.fileCount) + " files, "
                + std::to_string(extractedPackages.size()) + " core packages)");
        return rec;
    }
    catch (const std::exception& e)
    {
        emitProgress("error", 0, 0, e.what());
        throw;
    }
}

AddonRecord AddonManager::SetAddonEnabled(const std::string& id, bool enabled)
{
    auto all = ListAddons();
    for (auto& r : all)
    {
        if (r.id == id)
        {
            if (!r.installed)
            {
                throw std::runtime_error("addon '" + id + "' is not installed");
            }
            r.enabled = enabled;
            SaveRegistry(all);
            RebuildActiveSelectionUnlocked(all);
            return r;
        }
    }
    throw std::runtime_error("addon '" + id + "' is not installed");
}

void AddonManager::UninstallAddon(const std::string& id)
{
    auto all = ListAddons();
    std::filesystem::path imgToDelete;
    auto it = std::remove_if(all.begin(), all.end(), [&](const AddonRecord& r) {
        if (r.id == id)
        {
            if (!r.imagePath.empty()) imgToDelete = std::filesystem::path(Widen(r.imagePath));
            return true;
        }
        return false;
    });
    const bool found = (it != all.end());
    all.erase(it, all.end());

    if (!imgToDelete.empty() && std::filesystem::is_regular_file(imgToDelete))
    {
        if (!::DeleteFileW(imgToDelete.c_str()))
        {
            const DWORD err = ::GetLastError();
            throw std::runtime_error(
                "cannot remove " + imgToDelete.string() + " (err=" + std::to_string(err)
                + "; shut down WSA first or pass --restart)");
        }
    }
    std::error_code ec;
    std::filesystem::remove(m_addonsDir / Widen(id + ".addon.prop"), ec);
    if (found)
    {
        SaveRegistry(all);
    }
    RebuildActiveSelectionUnlocked(all);
}

}  // namespace wsa::addon
