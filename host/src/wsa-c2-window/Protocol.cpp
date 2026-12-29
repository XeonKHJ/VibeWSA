#include "pch.h"
#include "Protocol.h"
#include "CliOptions.h"

using winrt::Windows::Data::Json::JsonObject;
using winrt::Windows::Data::Json::JsonValue;

DisplaySize FitDisplaySize(int32_t width, int32_t height)
{
    constexpr uint32_t minimum = 64;
    // Match crosvm Windows 4K UHD WinDisplayMode limits (3840x2160) and gfxstream 8-pixel width alignment.
    constexpr uint32_t maximumWidth = 3840;
    constexpr uint32_t maximumHeight = 2160;
    width = std::max<int32_t>(width, static_cast<int32_t>(minimum));
    height = std::max<int32_t>(height, static_cast<int32_t>(minimum));
    const double scale = std::min({
        1.0,
        static_cast<double>(maximumWidth) / width,
        static_cast<double>(maximumHeight) / height });
    auto alignedWidth = static_cast<uint32_t>(
        std::floor(static_cast<double>(width) * scale / 8.0) * 8.0);
    auto alignedHeight = static_cast<uint32_t>(
        std::floor(static_cast<double>(height) * scale / 2.0) * 2.0);
    alignedWidth = std::clamp(alignedWidth, minimum, maximumWidth);
    alignedHeight = std::clamp(alignedHeight, minimum, maximumHeight);
    return DisplaySize{alignedWidth, alignedHeight};
}

namespace
{
std::wstring Win32ErrorText(DWORD error)
{
    wchar_t* buffer = nullptr;
    const auto count = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr,
        error,
        0,
        reinterpret_cast<wchar_t*>(&buffer),
        0,
        nullptr);
    std::wstring text = count ? std::wstring(buffer, count) : L"unknown Win32 error";
    if (buffer)
    {
        LocalFree(buffer);
    }
    while (!text.empty() && (text.back() == L'\r' || text.back() == L'\n'))
    {
        text.pop_back();
    }
    return text;
}

void WriteLittleEndian(std::span<uint8_t> target, uint32_t value)
{
    for (size_t index = 0; index < sizeof(value); ++index)
    {
        target[index] = static_cast<uint8_t>(value >> (index * 8));
    }
}

void WriteLittleEndian(std::span<uint8_t> target, uint16_t value)
{
    target[0] = static_cast<uint8_t>(value);
    target[1] = static_cast<uint8_t>(value >> 8);
}

uint16_t ReadUInt16(std::span<const uint8_t> source)
{
    return static_cast<uint16_t>(source[0] | (static_cast<uint16_t>(source[1]) << 8));
}

uint32_t ReadUInt32(std::span<const uint8_t> source)
{
    uint32_t value = 0;
    for (size_t index = 0; index < sizeof(value); ++index)
    {
        value |= static_cast<uint32_t>(source[index]) << (index * 8);
    }
    return value;
}

std::vector<uint8_t> DigestFile(const std::filesystem::path& path)
{
    BCRYPT_ALG_HANDLE algorithm{};
    BCRYPT_HASH_HANDLE hash{};
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0)
    {
        throw std::runtime_error("BCryptOpenAlgorithmProvider failed");
    }
    DWORD objectLength = 0;
    DWORD resultLength = 0;
    if (BCryptGetProperty(
            algorithm, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&objectLength),
            sizeof(objectLength), &resultLength, 0) < 0 ||
        BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) < 0)
    {
        BCryptCloseAlgorithmProvider(algorithm, 0);
        throw std::runtime_error("cannot initialize SHA-256");
    }
    std::ifstream input(path, std::ios::binary);
    if (!input)
    {
        BCryptDestroyHash(hash);
        BCryptCloseAlgorithmProvider(algorithm, 0);
        throw std::runtime_error("cannot open APK for hashing");
    }
    std::array<uint8_t, 64 * 1024> block{};
    while (input)
    {
        input.read(reinterpret_cast<char*>(block.data()), static_cast<std::streamsize>(block.size()));
        const auto count = static_cast<ULONG>(input.gcount());
        if (count && BCryptHashData(hash, block.data(), count, 0) < 0)
        {
            BCryptDestroyHash(hash);
            BCryptCloseAlgorithmProvider(algorithm, 0);
            throw std::runtime_error("BCryptHashData failed");
        }
    }
    std::vector<uint8_t> digest(32);
    const auto status = BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0);
    BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(algorithm, 0);
    if (status < 0)
    {
        throw std::runtime_error("BCryptFinishHash failed");
    }
    return digest;
}
}  // namespace

BridgePipeStream::BridgePipeStream(HANDLE handle) : m_handle(handle) {}

BridgePipeStream::~BridgePipeStream()
{
    Close();
}

BridgePipeStream::BridgePipeStream(BridgePipeStream&& other) noexcept
    : m_handle(other.m_handle.exchange(INVALID_HANDLE_VALUE))
{
}

BridgePipeStream& BridgePipeStream::operator=(BridgePipeStream&& other) noexcept
{
    if (this != &other)
    {
        Close();
        m_handle.store(other.m_handle.exchange(INVALID_HANDLE_VALUE));
    }
    return *this;
}

BridgePipeStream BridgePipeStream::Connect(
    const std::wstring& pipePath, std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    for (;;)
    {
        HANDLE h = ::CreateFileW(
            pipePath.c_str(),
            GENERIC_READ | GENERIC_WRITE,
            0,
            nullptr,
            OPEN_EXISTING,
            FILE_FLAG_OVERLAPPED,
            nullptr);
        if (h != INVALID_HANDLE_VALUE)
        {
            return BridgePipeStream(h);
        }
        const DWORD err = ::GetLastError();
        if (err == ERROR_ACCESS_DENIED)
        {
            throw std::runtime_error(
                "access denied opening pipe " + Narrow(pipePath) + ": " + Narrow(Win32ErrorText(err)));
        }
        if (std::chrono::steady_clock::now() >= deadline)
        {
            throw BridgeTimeoutException(
                "timed out opening pipe " + Narrow(pipePath) + " (err=" + std::to_string(err) + ")");
        }
        if (err == ERROR_PIPE_BUSY)
        {
            ::WaitNamedPipeW(pipePath.c_str(), 100);
        }
        else
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }
}

void BridgePipeStream::SendFrame(
    uint16_t type, uint32_t requestId, std::span<const uint8_t> payload)
{
    std::array<uint8_t, 16> header{};
    WriteLittleEndian(std::span<uint8_t>(header).first<4>(), kWsabMagic);
    WriteLittleEndian(std::span<uint8_t>(header).subspan<4, 2>(), type);
    WriteLittleEndian(std::span<uint8_t>(header).subspan<8, 4>(), requestId);
    WriteLittleEndian(
        std::span<uint8_t>(header).subspan<12, 4>(), static_cast<uint32_t>(payload.size()));
    SendAll(header);
    if (!payload.empty())
    {
        SendAll(payload);
    }
}

WireFrame BridgePipeStream::ReceiveFrame(
    std::chrono::milliseconds timeout, uint32_t maximumPayload)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    std::array<uint8_t, 16> header{};
    ReceiveExactly(header, deadline);
    if (ReadUInt32(std::span<const uint8_t>(header).first<4>()) != kWsabMagic)
    {
        throw std::runtime_error("guest sent bad WSAB magic");
    }
    if (ReadUInt16(std::span<const uint8_t>(header).subspan<6, 2>()) != 0)
    {
        throw std::runtime_error("guest sent non-zero WSAB flags");
    }
    WireFrame result;
    result.type = ReadUInt16(std::span<const uint8_t>(header).subspan<4, 2>());
    result.requestId = ReadUInt32(std::span<const uint8_t>(header).subspan<8, 4>());
    const uint32_t length = ReadUInt32(std::span<const uint8_t>(header).subspan<12, 4>());
    if (length > maximumPayload)
    {
        throw std::runtime_error(
            "guest frame payload exceeds " + std::to_string(maximumPayload) + " bytes");
    }
    result.payload.resize(length);
    if (length)
    {
        ReceiveExactly(result.payload, deadline);
    }
    return result;
}

void BridgePipeStream::SendAll(std::span<const uint8_t> bytes)
{
    const HANDLE h = m_handle.load(std::memory_order_acquire);
    if (h == INVALID_HANDLE_VALUE)
    {
        throw BridgeClosedException("pipe is closed");
    }
    HANDLE evt = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!evt)
    {
        throw std::runtime_error("CreateEventW failed");
    }
    auto cleanup = [&] { ::CloseHandle(evt); };
    size_t offset = 0;
    while (offset < bytes.size())
    {
        ::ResetEvent(evt);
        OVERLAPPED ov{};
        ov.hEvent = evt;
        DWORD written = 0;
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(bytes.size() - offset, 64 * 1024));
        const BOOL ok = ::WriteFile(h, bytes.data() + offset, chunk, &written, &ov);
        if (!ok)
        {
            const DWORD err = ::GetLastError();
            if (err == ERROR_IO_PENDING)
            {
                const DWORD waitRes = ::WaitForSingleObject(evt, 30000);
                if (waitRes != WAIT_OBJECT_0)
                {
                    ::CancelIoEx(h, &ov);
                    cleanup();
                    throw BridgeTimeoutException("timed out writing to control pipe");
                }
                if (!::GetOverlappedResult(h, &ov, &written, FALSE))
                {
                    const DWORD ovErr = ::GetLastError();
                    cleanup();
                    throw BridgeClosedException(
                        "control pipe write closed (err=" + std::to_string(ovErr) + ")");
                }
            }
            else
            {
                cleanup();
                throw BridgeClosedException(
                    "control pipe write failed (err=" + std::to_string(err) + ")");
            }
        }
        if (written == 0)
        {
            cleanup();
            throw BridgeClosedException("control pipe wrote 0 bytes");
        }
        offset += written;
    }
    cleanup();
}

void BridgePipeStream::ReceiveExactly(
    std::span<uint8_t> bytes, std::chrono::steady_clock::time_point deadline)
{
    const HANDLE h = m_handle.load(std::memory_order_acquire);
    if (h == INVALID_HANDLE_VALUE)
    {
        throw BridgeClosedException("pipe is closed");
    }
    HANDLE evt = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!evt)
    {
        throw std::runtime_error("CreateEventW failed");
    }
    auto cleanup = [&] { ::CloseHandle(evt); };
    size_t offset = 0;
    while (offset < bytes.size())
    {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline)
        {
            cleanup();
            throw BridgeTimeoutException("timed out reading from control pipe");
        }
        const DWORD remainMs = static_cast<DWORD>(std::clamp<int64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count(),
            1,
            0x7fffffff));
        ::ResetEvent(evt);
        OVERLAPPED ov{};
        ov.hEvent = evt;
        DWORD got = 0;
        const DWORD want = static_cast<DWORD>(std::min<size_t>(bytes.size() - offset, 64 * 1024));
        const BOOL ok = ::ReadFile(h, bytes.data() + offset, want, &got, &ov);
        if (!ok)
        {
            const DWORD err = ::GetLastError();
            if (err == ERROR_IO_PENDING)
            {
                const DWORD waitRes = ::WaitForSingleObject(evt, remainMs);
                if (waitRes != WAIT_OBJECT_0)
                {
                    ::CancelIoEx(h, &ov);
                    ::GetOverlappedResult(h, &ov, &got, TRUE);
                    cleanup();
                    throw BridgeTimeoutException("timed out waiting for guest control frame");
                }
                if (!::GetOverlappedResult(h, &ov, &got, FALSE))
                {
                    const DWORD ovErr = ::GetLastError();
                    cleanup();
                    throw BridgeClosedException(
                        "control pipe closed by guest (err=" + std::to_string(ovErr) + ")");
                }
            }
            else
            {
                cleanup();
                throw BridgeClosedException(
                    "control pipe read failed (err=" + std::to_string(err) + ")");
            }
        }
        if (got == 0)
        {
            cleanup();
            throw BridgeClosedException("control pipe EOF");
        }
        offset += got;
    }
    cleanup();
}

void BridgePipeStream::Close() noexcept
{
    const HANDLE h = m_handle.exchange(INVALID_HANDLE_VALUE, std::memory_order_acq_rel);
    if (h != INVALID_HANDLE_VALUE)
    {
        ::CancelIoEx(h, nullptr);
        ::CloseHandle(h);
    }
}

DisplayControlClient::DisplayControlClient(std::wstring pipePath)
    : m_pipePath(std::move(pipePath))
{
}

void DisplayControlClient::WaitReady(std::chrono::seconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    for (;;)
    {
        try
        {
            JsonObject cmd;
            cmd.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"list"));
            const auto resp = SendCommand(cmd, std::chrono::seconds(3));
            if (resp.GetNamedBoolean(L"ok"))
            {
                return;
            }
        }
        catch (...)
        {
        }
        if (std::chrono::steady_clock::now() >= deadline)
        {
            throw std::runtime_error(
                "timed out waiting for crosvm WSA_DISPLAY_CTRL_PIPE: " + Narrow(m_pipePath));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
}

uint32_t DisplayControlClient::AddDisplay(
    uint32_t width, uint32_t height, uint32_t dpi, uint32_t refreshRate)
{
    JsonObject cmd;
    cmd.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"add"));
    cmd.SetNamedValue(L"width", JsonValue::CreateNumberValue(width));
    cmd.SetNamedValue(L"height", JsonValue::CreateNumberValue(height));
    cmd.SetNamedValue(L"dpi", JsonValue::CreateNumberValue(dpi));
    cmd.SetNamedValue(L"refresh_rate", JsonValue::CreateNumberValue(refreshRate));
    const auto resp = SendCommand(cmd);
    if (!resp.GetNamedBoolean(L"ok"))
    {
        throw std::runtime_error(
            "crosvm display add failed: " + ToUtf8(resp.Stringify().c_str()));
    }
    const auto scanoutId = static_cast<uint32_t>(resp.GetNamedNumber(L"scanout_id"));
    std::cout << "crosvm_display_add scanout_id=" << scanoutId
              << " size=" << width << "x" << height
              << " dpi=" << dpi << " rr=" << refreshRate << '\n';
    return scanoutId;
}

void DisplayControlClient::ResizeDisplay(
    uint32_t scanoutId, uint32_t width, uint32_t height, uint32_t dpi, uint32_t refreshRate)
{
    JsonObject cmd;
    cmd.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"resize"));
    cmd.SetNamedValue(L"scanout_id", JsonValue::CreateNumberValue(scanoutId));
    cmd.SetNamedValue(L"width", JsonValue::CreateNumberValue(width));
    cmd.SetNamedValue(L"height", JsonValue::CreateNumberValue(height));
    cmd.SetNamedValue(L"dpi", JsonValue::CreateNumberValue(dpi));
    cmd.SetNamedValue(L"refresh_rate", JsonValue::CreateNumberValue(refreshRate));
    const auto resp = SendCommand(cmd);
    if (!resp.GetNamedBoolean(L"ok"))
    {
        throw std::runtime_error(
            "crosvm display resize failed: " + ToUtf8(resp.Stringify().c_str()));
    }
    std::cout << "crosvm_display_resize scanout_id=" << scanoutId
              << " size=" << width << "x" << height
              << " dpi=" << dpi << " rr=" << refreshRate << '\n';
}

void DisplayControlClient::RemoveDisplay(uint32_t scanoutId)
{
    JsonObject cmd;
    cmd.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"remove"));
    cmd.SetNamedValue(L"scanout_id", JsonValue::CreateNumberValue(scanoutId));
    const auto resp = SendCommand(cmd);
    if (!resp.GetNamedBoolean(L"ok"))
    {
        throw std::runtime_error(
            "crosvm display remove failed: " + ToUtf8(resp.Stringify().c_str()));
    }
    std::cout << "crosvm_display_remove scanout_id=" << scanoutId << '\n';
}

JsonObject DisplayControlClient::SendCommand(
    const JsonObject& command, std::chrono::milliseconds timeout)
{
    std::lock_guard lock(m_mutex);
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    HANDLE pipe = INVALID_HANDLE_VALUE;
    for (;;)
    {
        pipe = ::CreateFileW(
            m_pipePath.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (pipe != INVALID_HANDLE_VALUE)
        {
            break;
        }
        if (std::chrono::steady_clock::now() >= deadline)
        {
            throw std::runtime_error(
                "cannot connect to WSA_DISPLAY_CTRL_PIPE (err="
                + std::to_string(::GetLastError()) + ")");
        }
        ::WaitNamedPipeW(m_pipePath.c_str(), 100);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    auto line = ToUtf8(command.Stringify().c_str()) + "\n";
    DWORD written = 0;
    const BOOL wok = ::WriteFile(
        pipe, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
    if (!wok || written != line.size())
    {
        const DWORD err = ::GetLastError();
        ::CloseHandle(pipe);
        throw std::runtime_error("WSA_DISPLAY_CTRL_PIPE write failed (err=" + std::to_string(err) + ")");
    }
    std::string response;
    char buf[1024];
    for (;;)
    {
        DWORD got = 0;
        if (!::ReadFile(pipe, buf, sizeof(buf), &got, nullptr) || got == 0)
        {
            break;
        }
        response.append(buf, got);
        if (response.find('\n') != std::string::npos)
        {
            break;
        }
    }
    ::CloseHandle(pipe);
    const auto nl = response.find('\n');
    if (nl != std::string::npos)
    {
        response.resize(nl);
    }
    if (response.empty())
    {
        throw std::runtime_error("empty response from WSA_DISPLAY_CTRL_PIPE");
    }
    return JsonObject::Parse(winrt::to_hstring(response));
}

ControlClient::ControlClient(BridgePipeStream stream) : m_stream(std::move(stream)) {}

std::unique_ptr<ControlClient> ControlClient::ConnectAndHelloWithRetry(
    const std::wstring& pipePath,
    std::chrono::seconds totalWait,
    uint32_t requiredMinor)
{
    const auto deadline = std::chrono::steady_clock::now() + totalWait;
    size_t attempts = 0;
    std::string lastError;
    for (;;)
    {
        ++attempts;
        try
        {
            auto stream = BridgePipeStream::Connect(pipePath, std::chrono::seconds(3));
            auto client = std::make_unique<ControlClient>(std::move(stream));
            client->Hello(requiredMinor);
            std::cout << "bridge_pipe_connected attempts=" << attempts
                      << " session_id=" << client->SessionId() << '\n';
            return client;
        }
        catch (const std::exception& error)
        {
            lastError = error.what();
            if (std::chrono::steady_clock::now() >= deadline)
            {
                throw std::runtime_error(
                    "timed out connecting to WHP bridge pipe after " + std::to_string(attempts)
                    + " attempts: " + lastError);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }
    }
}

std::string ControlClient::Hello(uint32_t requiredMinor)
{
    const uint32_t advertisedMinor = std::max(requiredMinor, 5u);
    JsonObject payload;
    payload.SetNamedValue(L"major", JsonValue::CreateNumberValue(1));
    payload.SetNamedValue(L"minor", JsonValue::CreateNumberValue(advertisedMinor));
    payload.SetNamedValue(L"client", JsonValue::CreateStringValue(L"wsa-c2-window-whp"));
    const auto response = Request(kHello, payload);
    const uint32_t negotiatedMinor = static_cast<uint32_t>(response.GetNamedNumber(L"minor"));
    if (static_cast<uint32_t>(response.GetNamedNumber(L"major")) != 1 ||
        negotiatedMinor < requiredMinor)
    {
        throw std::runtime_error(
            "guest negotiated protocol 1." +
            std::to_string(negotiatedMinor) +
            ", but this client requires 1." + std::to_string(requiredMinor));
    }
    m_negotiatedMinor = negotiatedMinor;
    m_sessionId = ToUtf8(response.GetNamedString(L"sessionId").c_str());
    if (m_sessionId.size() != 16)
    {
        throw std::runtime_error("Hello returned an invalid sessionId");
    }
    if (response.HasKey(L"buildType"))
    {
        std::cout << "bridge_build_type="
                  << ToUtf8(response.GetNamedString(L"buildType").c_str()) << '\n'
                  << "bridge_build_tags="
                  << ToUtf8(response.GetNamedString(L"buildTags").c_str()) << '\n'
                  << "bridge_secure="
                  << (response.GetNamedBoolean(L"secure") ? "true" : "false") << '\n'
                  << "bridge_debuggable="
                  << (response.GetNamedBoolean(L"debuggable") ? "true" : "false") << '\n'
                  << "bridge_selinux_enforced="
                  << (response.GetNamedBoolean(L"selinuxEnforced") ? "true" : "false") << '\n'
                  << "bridge_adb_tcp_port="
                  << static_cast<int32_t>(response.GetNamedNumber(L"adbTcpPort")) << '\n';
    }
    return m_sessionId;
}

void ControlClient::Install(const std::filesystem::path& apkPath, std::string_view packageName)
{
    std::lock_guard lock(m_requestMutex);
    const auto size = std::filesystem::file_size(apkPath);
    if (size == 0 || size > 1024ULL * 1024 * 1024)
    {
        throw std::runtime_error("APK size must be between 1 byte and 1 GiB");
    }
    const auto requestId = m_nextRequestId++;
    JsonObject begin;
    begin.SetNamedValue(L"packageName", JsonValue::CreateStringValue(winrt::to_hstring(packageName)));
    begin.SetNamedValue(L"size", JsonValue::CreateNumberValue(static_cast<double>(size)));
    begin.SetNamedValue(L"sha256", JsonValue::CreateStringValue(winrt::to_hstring(Sha256(apkPath))));
    m_stream.SendFrame(kInstallBegin, requestId, Bytes(begin));
    auto frame = m_stream.ReceiveFrame(std::chrono::seconds(30), kMaxJson);
    if (frame.type == kError)
    {
        ThrowGuestError(frame);
    }
    if (frame.type != (kResponse | kInstallBegin) || frame.requestId != requestId)
    {
        throw std::runtime_error("InstallBegin response did not match request");
    }
    std::ifstream input(apkPath, std::ios::binary);
    std::vector<uint8_t> chunk(kMaxData);
    uint64_t sent = 0;
    while (input)
    {
        input.read(reinterpret_cast<char*>(chunk.data()), static_cast<std::streamsize>(chunk.size()));
        const auto count = static_cast<size_t>(input.gcount());
        if (count)
        {
            m_stream.SendFrame(kInstallData, requestId, std::span<const uint8_t>(chunk.data(), count));
            sent += count;
        }
    }
    if (sent != size)
    {
        throw std::runtime_error("APK read changed during install");
    }
    m_stream.SendFrame(kInstallCommit, requestId, Bytes(JsonObject{}));
    frame = m_stream.ReceiveFrame(std::chrono::seconds(180), kMaxJson);
    if (frame.type == kError)
    {
        ThrowGuestError(frame);
    }
    if (frame.type != (kResponse | kInstallCommit) || frame.requestId != requestId)
    {
        throw std::runtime_error("InstallCommit response did not match request");
    }
    const auto response = Parse(frame.payload);
    if (response.GetNamedString(L"packageName") != winrt::to_hstring(packageName))
    {
        throw std::runtime_error("InstallCommit package mismatch");
    }
}

JsonObject ControlClient::OpenApp(
    uint32_t windowId,
    std::string_view packageName,
    std::string_view activity,
    uint32_t scanoutId,
    uint32_t width,
    uint32_t height,
    uint32_t densityDpi,
    uint32_t fps,
    const std::map<std::string, std::string>& stringExtras)
{
    JsonObject payload;
    payload.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(windowId));
    payload.SetNamedValue(L"packageName", JsonValue::CreateStringValue(winrt::to_hstring(packageName)));
    if (!activity.empty())
    {
        payload.SetNamedValue(L"activity", JsonValue::CreateStringValue(winrt::to_hstring(activity)));
    }
    payload.SetNamedValue(L"scanoutId", JsonValue::CreateNumberValue(scanoutId));
    payload.SetNamedValue(L"width", JsonValue::CreateNumberValue(width));
    payload.SetNamedValue(L"height", JsonValue::CreateNumberValue(height));
    payload.SetNamedValue(L"densityDpi", JsonValue::CreateNumberValue(densityDpi));
    payload.SetNamedValue(L"fps", JsonValue::CreateNumberValue(fps));
    if (!stringExtras.empty())
    {
        JsonObject extras;
        for (const auto& [k, v] : stringExtras)
        {
            extras.SetNamedValue(
                winrt::to_hstring(k),
                JsonValue::CreateStringValue(winrt::to_hstring(v)));
        }
        payload.SetNamedValue(L"stringExtras", extras);
    }
    return Request(kOpenApp, payload, std::chrono::seconds(45));
}

JsonObject ControlClient::CloseWindow(uint32_t windowId)
{
    JsonObject payload;
    payload.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(windowId));
    return Request(kCloseWindow, payload);
}

JsonObject ControlClient::UpdateGeometry(
    uint32_t windowId,
    uint32_t width,
    uint32_t height,
    uint32_t densityDpi,
    uint32_t expectedGeometryVersion)
{
    JsonObject payload;
    payload.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(windowId));
    payload.SetNamedValue(L"width", JsonValue::CreateNumberValue(width));
    payload.SetNamedValue(L"height", JsonValue::CreateNumberValue(height));
    payload.SetNamedValue(L"densityDpi", JsonValue::CreateNumberValue(densityDpi));
    payload.SetNamedValue(
        L"expectedGeometryVersion", JsonValue::CreateNumberValue(expectedGeometryVersion));
    return Request(kUpdateGeometry, payload, std::chrono::seconds(30));
}

JsonObject ControlClient::SetFocus(uint32_t windowId, bool focused)
{
    JsonObject payload;
    payload.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(windowId));
    payload.SetNamedValue(L"focused", JsonValue::CreateBooleanValue(focused));
    return Request(kSetFocus, payload);
}

JsonObject ControlClient::Input(const JsonObject& payload)
{
    return Request(kInput, payload);
}

JsonObject ControlClient::Request(
    uint16_t type, const JsonObject& payload, std::chrono::seconds timeout)
{
    std::lock_guard lock(m_requestMutex);
    const auto requestId = m_nextRequestId++;
    m_stream.SendFrame(type, requestId, Bytes(payload));
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    for (;;)
    {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline)
        {
            throw BridgeTimeoutException("control request timed out");
        }
        auto frame = m_stream.ReceiveFrame(
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now),
            kMaxJson);
        if (frame.type == kError)
        {
            ThrowGuestError(frame);
        }
        if (frame.requestId != requestId)
        {
            continue;
        }
        if (frame.type != (kResponse | type))
        {
            throw std::runtime_error("control response type did not match request");
        }
        return Parse(frame.payload);
    }
}

[[noreturn]] void ControlClient::ThrowGuestError(const WireFrame& frame)
{
    const auto error = Parse(frame.payload);
    std::ostringstream message;
    message << "guest error " << ToUtf8(error.GetNamedString(L"code").c_str())
            << " fatal=" << (error.GetNamedBoolean(L"fatal") ? "true" : "false")
            << ": " << ToUtf8(error.GetNamedString(L"message").c_str());
    throw std::runtime_error(message.str());
}

std::vector<uint8_t> ControlClient::Bytes(const JsonObject& value)
{
    const auto text = ToUtf8(value.Stringify().c_str());
    return {text.begin(), text.end()};
}

JsonObject ControlClient::Parse(const std::vector<uint8_t>& payload)
{
    if (payload.empty())
    {
        return {};
    }
    const std::string_view text(reinterpret_cast<const char*>(payload.data()), payload.size());
    return JsonObject::Parse(winrt::to_hstring(text));
}

std::string ToUtf8(const std::wstring& value)
{
    return Narrow(value);
}

std::string Sha256(const std::filesystem::path& path)
{
    const auto digest = DigestFile(path);
    std::ostringstream output;
    output << std::hex << std::setfill('0');
    for (const auto byte : digest)
    {
        output << std::setw(2) << static_cast<unsigned>(byte);
    }
    return output.str();
}

uint64_t QueryPerformanceNow()
{
    LARGE_INTEGER value{};
    QueryPerformanceCounter(&value);
    return static_cast<uint64_t>(value.QuadPart);
}

uint64_t QueryQpcUs()
{
    static LARGE_INTEGER freq = [] {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return f;
    }();
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    return static_cast<uint64_t>((now.QuadPart * 1000000LL) / (freq.QuadPart ? freq.QuadPart : 1));
}

double QueryPerformanceMilliseconds(uint64_t ticks)
{
    static const double frequency = [] {
        LARGE_INTEGER value{};
        QueryPerformanceFrequency(&value);
        return static_cast<double>(value.QuadPart);
    }();
    return static_cast<double>(ticks) * 1000.0 / frequency;
}
