#pragma once

#include <atomic>

constexpr uint32_t kWsabMagic = 0x42415357;
constexpr uint16_t kHello = 0x0001;
constexpr uint16_t kInstallBegin = 0x0010;
constexpr uint16_t kInstallData = 0x0011;
constexpr uint16_t kInstallCommit = 0x0012;
constexpr uint16_t kOpenApp = 0x0020;
constexpr uint16_t kCloseWindow = 0x0021;
constexpr uint16_t kUpdateGeometry = 0x0022;
constexpr uint16_t kSetFocus = 0x0023;
constexpr uint16_t kInput = 0x0024;
constexpr uint16_t kStreamHello = 0x0030;
constexpr uint16_t kVideoFrame = 0x0031;
constexpr uint16_t kResponse = 0x8000;
constexpr uint16_t kError = 0xffff;
constexpr uint32_t kControlPort = 0x5753;
constexpr uint32_t kVideoPort = 0x5754;
constexpr uint32_t kMaxJson = 64 * 1024;
constexpr uint32_t kMaxData = 1024 * 1024;

struct DisplaySize
{
    uint32_t width{};
    uint32_t height{};
};

DisplaySize FitDisplaySize(int32_t width, int32_t height);

struct WireFrame
{
    uint16_t type{};
    uint32_t requestId{};
    std::vector<uint8_t> payload;
};

class SocketTimeoutException : public std::runtime_error
{
public:
    explicit SocketTimeoutException(std::string message) : std::runtime_error(std::move(message)) {}
};

class HyperVStream
{
public:
    explicit HyperVStream(SOCKET socket = INVALID_SOCKET);
    ~HyperVStream();
    HyperVStream(const HyperVStream&) = delete;
    HyperVStream& operator=(const HyperVStream&) = delete;
    HyperVStream(HyperVStream&& other) noexcept;
    HyperVStream& operator=(HyperVStream&& other) noexcept;

    static HyperVStream Connect(const GUID& vmId, uint32_t port, std::chrono::milliseconds timeout);
    static HyperVStream ConnectWithRetry(const GUID& vmId, uint32_t port, std::chrono::seconds total);

    void SendFrame(uint16_t type, uint32_t requestId, std::span<const uint8_t> payload);
    WireFrame ReceiveFrame(std::chrono::milliseconds timeout, uint32_t maximumPayload);
    void SetReceiveTimeout(std::chrono::milliseconds timeout);
    void CancelReceive() noexcept;
    void Close() noexcept;

private:
    std::atomic<SOCKET> m_socket;
    void SendAll(std::span<const uint8_t> bytes);
    void ReceiveExactly(std::span<uint8_t> bytes);
};

class ControlClient
{
public:
    explicit ControlClient(HyperVStream stream);
    std::string Hello(uint32_t requiredMinor = 1);
    void Install(const std::filesystem::path& apkPath, std::string_view packageName);
    winrt::Windows::Data::Json::JsonObject OpenApp(
        uint32_t windowId,
        std::string_view packageName,
        std::string_view activity,
        uint32_t width,
        uint32_t height,
        uint32_t densityDpi,
        uint32_t fps,
        bool lowLatency = false,
        std::string_view networkUrl = {});
    winrt::Windows::Data::Json::JsonObject CloseWindow(uint32_t windowId);
    winrt::Windows::Data::Json::JsonObject UpdateGeometry(
        uint32_t windowId,
        uint32_t width,
        uint32_t height,
        uint32_t densityDpi,
        uint32_t expectedGeometryVersion,
        bool lowLatency = false);
    winrt::Windows::Data::Json::JsonObject SetFocus(uint32_t windowId, bool focused);
    winrt::Windows::Data::Json::JsonObject Input(const winrt::Windows::Data::Json::JsonObject& payload);

    const std::string& SessionId() const noexcept { return m_sessionId; }

private:
    std::mutex m_requestMutex;
    HyperVStream m_stream;
    uint32_t m_nextRequestId = 1;
    std::string m_sessionId;

    winrt::Windows::Data::Json::JsonObject Request(
        uint16_t type,
        const winrt::Windows::Data::Json::JsonObject& payload,
        std::chrono::seconds timeout = std::chrono::seconds(30));
    void ThrowGuestError(const WireFrame& frame);
    static std::vector<uint8_t> Bytes(const winrt::Windows::Data::Json::JsonObject& value);
    static winrt::Windows::Data::Json::JsonObject Parse(const std::vector<uint8_t>& payload);
};

std::string JsonString(std::string_view value);
std::string ToUtf8(const std::wstring& value);
std::string Sha256(const std::filesystem::path& path);
uint64_t QueryPerformanceNow();
double QueryPerformanceMilliseconds(uint64_t ticks);
