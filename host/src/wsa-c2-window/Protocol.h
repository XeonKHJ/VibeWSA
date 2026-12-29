#pragma once

#include <atomic>

constexpr uint32_t kWsabMagic = 0x42415357;
constexpr uint16_t kHello = 0x0001;
constexpr uint16_t kPing = 0x0002;
constexpr uint16_t kInstallBegin = 0x0010;
constexpr uint16_t kInstallData = 0x0011;
constexpr uint16_t kInstallCommit = 0x0012;
constexpr uint16_t kOpenApp = 0x0020;
constexpr uint16_t kCloseWindow = 0x0021;
constexpr uint16_t kUpdateGeometry = 0x0022;
constexpr uint16_t kSetFocus = 0x0023;
constexpr uint16_t kInput = 0x0024;
constexpr uint16_t kResponse = 0x8000;
constexpr uint16_t kError = 0xffff;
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

class BridgeTimeoutException : public std::runtime_error
{
public:
    explicit BridgeTimeoutException(std::string message) : std::runtime_error(std::move(message)) {}
};

class BridgeClosedException : public std::runtime_error
{
public:
    explicit BridgeClosedException(std::string message) : std::runtime_error(std::move(message)) {}
};

/** Non-admin Windows Named Pipe client stream with overlapped read timeouts for WSAB framing. */
class BridgePipeStream
{
public:
    explicit BridgePipeStream(HANDLE handle = INVALID_HANDLE_VALUE);
    ~BridgePipeStream();
    BridgePipeStream(const BridgePipeStream&) = delete;
    BridgePipeStream& operator=(const BridgePipeStream&) = delete;
    BridgePipeStream(BridgePipeStream&& other) noexcept;
    BridgePipeStream& operator=(BridgePipeStream&& other) noexcept;

    static BridgePipeStream Connect(const std::wstring& pipePath, std::chrono::milliseconds timeout);

    void SendFrame(uint16_t type, uint32_t requestId, std::span<const uint8_t> payload);
    WireFrame ReceiveFrame(std::chrono::milliseconds timeout, uint32_t maximumPayload);
    void Close() noexcept;

private:
    std::atomic<HANDLE> m_handle{INVALID_HANDLE_VALUE};
    void SendAll(std::span<const uint8_t> bytes);
    void ReceiveExactly(std::span<uint8_t> bytes, std::chrono::steady_clock::time_point deadline);
};

/** Client for crosvm's WSA_DISPLAY_CTRL_PIPE JSON-lines dynamic display control channel. */
class DisplayControlClient
{
public:
    explicit DisplayControlClient(std::wstring pipePath);

    void WaitReady(std::chrono::seconds timeout);
    uint32_t AddDisplay(uint32_t width, uint32_t height, uint32_t dpi, uint32_t refreshRate);
    void ResizeDisplay(
        uint32_t scanoutId, uint32_t width, uint32_t height, uint32_t dpi, uint32_t refreshRate);
    void RemoveDisplay(uint32_t scanoutId);

private:
    std::wstring m_pipePath;
    std::mutex m_mutex;

    winrt::Windows::Data::Json::JsonObject SendCommand(
        const winrt::Windows::Data::Json::JsonObject& command,
        std::chrono::milliseconds timeout = std::chrono::seconds(15));
};

class ControlClient
{
public:
    explicit ControlClient(BridgePipeStream stream);

    static std::unique_ptr<ControlClient> ConnectAndHelloWithRetry(
        const std::wstring& pipePath,
        std::chrono::seconds totalWait,
        uint32_t requiredMinor = 4);

    std::string Hello(uint32_t requiredMinor = 4);
    void Install(const std::filesystem::path& apkPath, std::string_view packageName);
    winrt::Windows::Data::Json::JsonObject OpenApp(
        uint32_t windowId,
        std::string_view packageName,
        std::string_view activity,
        uint32_t scanoutId,
        uint32_t width,
        uint32_t height,
        uint32_t densityDpi,
        uint32_t fps,
        const std::map<std::string, std::string>& stringExtras = {});
    winrt::Windows::Data::Json::JsonObject CloseWindow(uint32_t windowId);
    winrt::Windows::Data::Json::JsonObject UpdateGeometry(
        uint32_t windowId,
        uint32_t width,
        uint32_t height,
        uint32_t densityDpi,
        uint32_t expectedGeometryVersion);
    winrt::Windows::Data::Json::JsonObject SetFocus(uint32_t windowId, bool focused);
    winrt::Windows::Data::Json::JsonObject Input(const winrt::Windows::Data::Json::JsonObject& payload);

    const std::string& SessionId() const noexcept { return m_sessionId; }
    uint32_t NegotiatedMinor() const noexcept { return m_negotiatedMinor; }

private:
    std::mutex m_requestMutex;
    BridgePipeStream m_stream;
    uint32_t m_nextRequestId = 1;
    std::string m_sessionId;
    uint32_t m_negotiatedMinor = 0;

    winrt::Windows::Data::Json::JsonObject Request(
        uint16_t type,
        const winrt::Windows::Data::Json::JsonObject& payload,
        std::chrono::seconds timeout = std::chrono::seconds(30));
    void ThrowGuestError(const WireFrame& frame);
    static std::vector<uint8_t> Bytes(const winrt::Windows::Data::Json::JsonObject& value);
    static winrt::Windows::Data::Json::JsonObject Parse(const std::vector<uint8_t>& payload);
};

std::string ToUtf8(const std::wstring& value);
std::string Sha256(const std::filesystem::path& path);
uint64_t QueryPerformanceNow();
uint64_t QueryQpcUs();
double QueryPerformanceMilliseconds(uint64_t ticks);
