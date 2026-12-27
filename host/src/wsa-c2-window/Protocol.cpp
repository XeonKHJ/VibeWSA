#include "pch.h"
#include "Protocol.h"
#include "CliOptions.h"

using winrt::Windows::Data::Json::JsonObject;
using winrt::Windows::Data::Json::JsonValue;

DisplaySize FitDisplaySize(int32_t width, int32_t height)
{
    constexpr uint32_t minimum = 64;
    constexpr uint32_t maximum = 2560;
    constexpr uint64_t maximumPixels = 4ULL * 1024 * 1024;
    width = std::max<int32_t>(width, static_cast<int32_t>(minimum));
    height = std::max<int32_t>(height, static_cast<int32_t>(minimum));
    const double scale = std::min({
        1.0,
        static_cast<double>(maximum) / width,
        static_cast<double>(maximum) / height,
        std::sqrt(
            static_cast<double>(maximumPixels)
            / static_cast<double>(static_cast<uint64_t>(width) * height)) });
    auto alignedWidth = static_cast<uint32_t>(
        std::floor(static_cast<double>(width) * scale / 16.0) * 16.0);
    auto alignedHeight = static_cast<uint32_t>(
        std::floor(static_cast<double>(height) * scale / 16.0) * 16.0);
    alignedWidth = std::clamp(alignedWidth, minimum, maximum);
    alignedHeight = std::clamp(alignedHeight, minimum, maximum);
    while (static_cast<uint64_t>(alignedWidth) * alignedHeight > maximumPixels)
    {
        if (alignedWidth >= alignedHeight && alignedWidth > minimum)
        {
            alignedWidth -= 16;
        }
        else
        {
            alignedHeight -= 16;
        }
    }
    return DisplaySize{alignedWidth, alignedHeight};
}

namespace
{
std::wstring ErrorText(int error)
{
    wchar_t* buffer = nullptr;
    const auto count = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr,
        static_cast<DWORD>(error),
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

[[noreturn]] void ThrowSocket(const char* operation)
{
    const int error = WSAGetLastError();
    throw std::runtime_error(std::string(operation) + " failed (" + std::to_string(error) + "): " + Narrow(ErrorText(error)));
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

std::string GuidText(const GUID& value)
{
    wchar_t text[40]{};
    StringFromGUID2(value, text, static_cast<int>(std::size(text)));
    return Narrow(text);
}

GUID ServiceGuid(uint32_t port)
{
    std::wstringstream stream;
    stream << L'{'
           << std::hex << std::setw(8) << std::setfill(L'0') << port
           << L"-facb-11e6-bd58-64006a7986d3}";
    GUID result{};
    winrt::check_hresult(IIDFromString(stream.str().c_str(), &result));
    return result;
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
    if (BCryptGetProperty(algorithm, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&objectLength), sizeof(objectLength), &resultLength, 0) < 0 ||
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
}

HyperVStream::HyperVStream(SOCKET socket) : m_socket(socket) {}

HyperVStream::~HyperVStream()
{
    Close();
}

HyperVStream::HyperVStream(HyperVStream&& other) noexcept
    : m_socket(other.m_socket.exchange(INVALID_SOCKET))
{
}

HyperVStream& HyperVStream::operator=(HyperVStream&& other) noexcept
{
    if (this != &other)
    {
        Close();
        m_socket.store(other.m_socket.exchange(INVALID_SOCKET));
    }
    return *this;
}

HyperVStream HyperVStream::Connect(const GUID& vmId, uint32_t port, std::chrono::milliseconds timeout)
{
    SOCKET socket = ::socket(AF_HYPERV, SOCK_STREAM, HV_PROTOCOL_RAW);
    if (socket == INVALID_SOCKET)
    {
        ThrowSocket("Hyper-V socket creation");
    }
    const ULONG milliseconds = static_cast<ULONG>(std::min<int64_t>(timeout.count(), HVSOCKET_CONNECT_TIMEOUT_MAX));
    if (setsockopt(socket, SOL_SOCKET, HVSOCKET_CONNECT_TIMEOUT, reinterpret_cast<const char*>(&milliseconds), sizeof(milliseconds)) == SOCKET_ERROR)
    {
        closesocket(socket);
        ThrowSocket("setsockopt(HVSOCKET_CONNECT_TIMEOUT)");
    }
    SOCKADDR_HV address{};
    address.Family = AF_HYPERV;
    address.VmId = vmId;
    address.ServiceId = ServiceGuid(port);
    if (connect(socket, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == SOCKET_ERROR)
    {
        const int error = WSAGetLastError();
        closesocket(socket);
        WSASetLastError(error);
        ThrowSocket("Hyper-V socket connect");
    }
    std::cout << "hvsock connected vm=" << GuidText(vmId) << " port=0x" << std::hex << port << std::dec << '\n';
    return HyperVStream(socket);
}

HyperVStream HyperVStream::ConnectWithRetry(const GUID& vmId, uint32_t port, std::chrono::seconds total)
{
    const auto deadline = std::chrono::steady_clock::now() + total;
    size_t attempts = 0;
    for (;;)
    {
        ++attempts;
        try
        {
            return Connect(vmId, port, std::chrono::seconds(3));
        }
        catch (const std::exception& error)
        {
            if (std::chrono::steady_clock::now() >= deadline)
            {
                throw std::runtime_error("timed out connecting to port 0x" + std::to_string(port) + " after " +
                    std::to_string(attempts) + " attempts: " + error.what());
            }
            std::this_thread::sleep_for(std::chrono::seconds(1));
        }
    }
}

void HyperVStream::SendFrame(uint16_t type, uint32_t requestId, std::span<const uint8_t> payload)
{
    if (m_socket.load() == INVALID_SOCKET)
    {
        throw std::runtime_error("socket is closed");
    }
    std::array<uint8_t, 16> header{};
    WriteLittleEndian(std::span<uint8_t>(header).first<4>(), kWsabMagic);
    WriteLittleEndian(std::span<uint8_t>(header).subspan<4, 2>(), type);
    WriteLittleEndian(std::span<uint8_t>(header).subspan<8, 4>(), requestId);
    WriteLittleEndian(std::span<uint8_t>(header).subspan<12, 4>(), static_cast<uint32_t>(payload.size()));
    SendAll(header);
    if (!payload.empty())
    {
        SendAll(payload);
    }
}

WireFrame HyperVStream::ReceiveFrame(std::chrono::milliseconds timeout, uint32_t maximumPayload)
{
    SetReceiveTimeout(timeout);
    std::array<uint8_t, 16> header{};
    ReceiveExactly(header);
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
        throw std::runtime_error("guest frame payload exceeds " + std::to_string(maximumPayload) + " bytes");
    }
    result.payload.resize(length);
    if (length)
    {
        ReceiveExactly(result.payload);
    }
    return result;
}

void HyperVStream::SetReceiveTimeout(std::chrono::milliseconds timeout)
{
    const DWORD milliseconds = static_cast<DWORD>(std::min<int64_t>(timeout.count(), 0x7fffffff));
    if (setsockopt(
            m_socket.load(), SOL_SOCKET, SO_RCVTIMEO,
            reinterpret_cast<const char*>(&milliseconds), sizeof(milliseconds)) == SOCKET_ERROR)
    {
        ThrowSocket("setsockopt(SO_RCVTIMEO)");
    }
}

void HyperVStream::SendAll(std::span<const uint8_t> bytes)
{
    const SOCKET socket = m_socket.load();
    if (socket == INVALID_SOCKET)
    {
        throw std::runtime_error("socket is closed");
    }
    size_t offset = 0;
    while (offset < bytes.size())
    {
        const auto count = send(socket, reinterpret_cast<const char*>(bytes.data() + offset),
            static_cast<int>(std::min<size_t>(bytes.size() - offset, INT_MAX)), 0);
        if (count == SOCKET_ERROR || count == 0)
        {
            ThrowSocket("send");
        }
        offset += static_cast<size_t>(count);
    }
}

void HyperVStream::ReceiveExactly(std::span<uint8_t> bytes)
{
    const SOCKET socket = m_socket.load();
    if (socket == INVALID_SOCKET)
    {
        throw std::runtime_error("socket is closed");
    }
    size_t offset = 0;
    while (offset < bytes.size())
    {
        const auto count = recv(socket, reinterpret_cast<char*>(bytes.data() + offset),
            static_cast<int>(std::min<size_t>(bytes.size() - offset, INT_MAX)), 0);
        if (count == SOCKET_ERROR)
        {
            if (WSAGetLastError() == WSAETIMEDOUT && offset == 0)
            {
                throw SocketTimeoutException("timed out waiting for the next Hyper-V frame");
            }
            ThrowSocket("recv");
        }
        if (count == 0)
        {
            throw std::runtime_error("Hyper-V socket closed by guest");
        }
        offset += static_cast<size_t>(count);
    }
}

void HyperVStream::Close() noexcept
{
    const SOCKET socket = m_socket.exchange(INVALID_SOCKET);
    if (socket != INVALID_SOCKET)
    {
        shutdown(socket, SD_BOTH);
        closesocket(socket);
    }
}

void HyperVStream::CancelReceive() noexcept
{
    Close();
}

ControlClient::ControlClient(HyperVStream stream) : m_stream(std::move(stream)) {}

std::string ControlClient::Hello(uint32_t requiredMinor)
{
    JsonObject payload;
    payload.SetNamedValue(L"major", JsonValue::CreateNumberValue(1));
    payload.SetNamedValue(L"minor", JsonValue::CreateNumberValue(requiredMinor));
    payload.SetNamedValue(L"client", JsonValue::CreateStringValue(L"wsa-c2-window"));
    const auto response = Request(kHello, payload);
    if (static_cast<uint32_t>(response.GetNamedNumber(L"major")) != 1 ||
        static_cast<uint32_t>(response.GetNamedNumber(L"minor")) < requiredMinor)
    {
        throw std::runtime_error(
            "guest negotiated protocol 1." +
            std::to_string(static_cast<uint32_t>(response.GetNamedNumber(L"minor"))) +
            ", but this client requires 1." + std::to_string(requiredMinor));
    }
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
    if (frame.type == kError || frame.type != (kResponse | kInstallBegin) || frame.requestId != requestId)
    {
        if (frame.type == kError)
        {
            ThrowGuestError(frame);
        }
        throw std::runtime_error("InstallBegin response did not match request");
    }
    std::ifstream input(apkPath, std::ios::binary);
    std::vector<uint8_t> chunk(kMaxData);
    uint64_t sent = 0;
    uint64_t nextProgress = 16ULL << 20;
    while (input)
    {
        input.read(reinterpret_cast<char*>(chunk.data()), static_cast<std::streamsize>(chunk.size()));
        const auto count = static_cast<size_t>(input.gcount());
        if (count)
        {
            m_stream.SendFrame(kInstallData, requestId, std::span<const uint8_t>(chunk.data(), count));
            sent += count;
            if (sent >= nextProgress)
            {
                std::cout << "install_streamed_bytes=" << sent << '\n';
                nextProgress += 16ULL << 20;
            }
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
    uint32_t windowId, std::string_view packageName, std::string_view activity,
    uint32_t width, uint32_t height, uint32_t densityDpi, uint32_t fps, bool lowLatency,
    std::string_view networkUrl)
{
    JsonObject payload;
    payload.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(windowId));
    payload.SetNamedValue(L"packageName", JsonValue::CreateStringValue(winrt::to_hstring(packageName)));
    if (!activity.empty())
    {
        payload.SetNamedValue(L"activity", JsonValue::CreateStringValue(winrt::to_hstring(activity)));
    }
    payload.SetNamedValue(L"width", JsonValue::CreateNumberValue(width));
    payload.SetNamedValue(L"height", JsonValue::CreateNumberValue(height));
    payload.SetNamedValue(L"densityDpi", JsonValue::CreateNumberValue(densityDpi));
    payload.SetNamedValue(L"fps", JsonValue::CreateNumberValue(fps));
    if (lowLatency)
    {
        payload.SetNamedValue(L"lowLatency", JsonValue::CreateBooleanValue(true));
    }
    if (!networkUrl.empty())
    {
        JsonObject stringExtras;
        stringExtras.SetNamedValue(
            L"network_url",
            JsonValue::CreateStringValue(winrt::to_hstring(networkUrl)));
        payload.SetNamedValue(L"stringExtras", stringExtras);
    }
    return Request(kOpenApp, payload);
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
    uint32_t expectedGeometryVersion,
    bool lowLatency)
{
    JsonObject payload;
    payload.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(windowId));
    payload.SetNamedValue(L"width", JsonValue::CreateNumberValue(width));
    payload.SetNamedValue(L"height", JsonValue::CreateNumberValue(height));
    payload.SetNamedValue(L"densityDpi", JsonValue::CreateNumberValue(densityDpi));
    payload.SetNamedValue(
        L"expectedGeometryVersion",
        JsonValue::CreateNumberValue(expectedGeometryVersion));
    payload.SetNamedValue(
        L"lowLatency",
        JsonValue::CreateBooleanValue(lowLatency));
    return Request(kUpdateGeometry, payload);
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

JsonObject ControlClient::Request(uint16_t type, const JsonObject& payload, std::chrono::seconds timeout)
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
            throw std::runtime_error("control request timed out");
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

std::string JsonString(std::string_view value)
{
    JsonValue string = JsonValue::CreateStringValue(winrt::to_hstring(value));
    return ToUtf8(string.Stringify().c_str());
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

double QueryPerformanceMilliseconds(uint64_t ticks)
{
    static const double frequency = [] {
        LARGE_INTEGER value{};
        QueryPerformanceFrequency(&value);
        return static_cast<double>(value.QuadPart);
    }();
    return static_cast<double>(ticks) * 1000.0 / frequency;
}
