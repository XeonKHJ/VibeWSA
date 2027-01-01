#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winrt/Windows.Data.Json.h>

#include "TextUtil.h"

constexpr uint32_t kWsabMagic = 0x42415357;
constexpr uint16_t kHello = 0x0001;
constexpr uint16_t kPing = 0x0002;
constexpr uint16_t kInstallBegin = 0x0010;
constexpr uint16_t kInstallData = 0x0011;
constexpr uint16_t kInstallCommit = 0x0012;
constexpr uint16_t kListApps = 0x0013;
constexpr uint16_t kUninstallApp = 0x0014;
constexpr uint16_t kGetAppIcon = 0x0015;
constexpr uint16_t kOpenApp = 0x0020;
constexpr uint16_t kCloseWindow = 0x0021;
constexpr uint16_t kUpdateGeometry = 0x0022;
constexpr uint16_t kSetFocus = 0x0023;
constexpr uint16_t kInput = 0x0024;
constexpr uint16_t kFastInput = 0x0025;
constexpr uint16_t kSetNetworkConfig = 0x0026;
constexpr uint16_t kGetClipboard = 0x0040;
constexpr uint16_t kSetClipboard = 0x0041;
constexpr uint16_t kSharedList = 0x0042;
constexpr uint16_t kSharedPutBegin = 0x0043;
constexpr uint16_t kSharedPutData = 0x0044;
constexpr uint16_t kSharedPutCommit = 0x0045;
constexpr uint16_t kSharedGet = 0x0046;
constexpr uint16_t kSharedDelete = 0x0047;
constexpr uint16_t kGetNotifications = 0x0050;
constexpr uint16_t kNotificationAction = 0x0051;
constexpr uint16_t kGetGmsStatus = 0x0052;
constexpr uint16_t kSetGmsControl = 0x0053;
constexpr uint16_t kResponse = 0x8000;
constexpr uint16_t kError = 0xffff;
constexpr uint32_t kProxyVsockPort = 22357;
constexpr uint32_t kVideoDecodeVsockPort = 22358;
constexpr uint32_t kCameraVsockPort = 22359;
constexpr uint32_t kMaxJson = 64 * 1024;
constexpr uint32_t kMaxData = 1024 * 1024;
constexpr size_t kSharedGetHeaderSize = 20;
constexpr uint64_t kMaxSharedFileSize = 512ULL * 1024ULL * 1024ULL;

constexpr uint8_t kFastInputPointerMove = 1;
constexpr uint8_t kFastInputScroll = 2;
constexpr uint8_t kFastInputTouchMove = 3;
constexpr uint8_t kFastInputGamepad = 4;
constexpr size_t kMaxTouchPointers = 10;

#pragma pack(push, 1)
struct FastInputPacket
{
    uint32_t windowId{};
    uint32_t geometryVersion{};
    uint8_t kind{};
    uint8_t reserved[3]{};
    float x{};
    float y{};
    float vScroll{};   // vScroll for scroll; pressure for pointer_move
    float hScroll{};
    uint32_t metaState{};
};

struct FastTouchHeader
{
    uint32_t windowId{};
    uint32_t geometryVersion{};
    uint8_t kind{kFastInputTouchMove};
    uint8_t source{};        // 0 = touchscreen, 1 = stylus
    uint8_t pointerCount{};  // 1..10
    uint8_t reserved{};
    uint32_t metaState{};
};

struct FastTouchPointer
{
    uint16_t pointerId{};
    uint8_t toolType{1};     // 1=finger, 2=stylus, 3=mouse, 4=eraser
    uint8_t reserved{};
    float x{};
    float y{};
    float pressure{1.0f};
    float touchMajor{};
    float touchMinor{};
    float tilt{};
};

struct FastTouchMovePacket
{
    FastTouchHeader header{};
    FastTouchPointer pointers[kMaxTouchPointers]{};

    size_t ByteLength() const noexcept
    {
        const size_t n = std::min<size_t>(header.pointerCount, kMaxTouchPointers);
        return sizeof(FastTouchHeader) + n * sizeof(FastTouchPointer);
    }
};
struct FastGamepadPacket
{
    uint32_t windowId{};
    uint32_t geometryVersion{};
    uint8_t kind{kFastInputGamepad};
    uint8_t controllerId{};
    uint16_t reserved{};
    float axisX{};
    float axisY{};
    float axisZ{};
    float axisRz{};
    float axisLTrigger{};
    float axisRTrigger{};
    float axisHatX{};
    float axisHatY{};
};
#pragma pack(pop)
static_assert(sizeof(FastInputPacket) == 32, "FastInputPacket must be 32 bytes");
static_assert(sizeof(FastTouchHeader) == 16, "FastTouchHeader must be 16 bytes");
static_assert(sizeof(FastTouchPointer) == 28, "FastTouchPointer must be 28 bytes");
static_assert(sizeof(FastGamepadPacket) == 44, "FastGamepadPacket must be 44 bytes");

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

class ControlClient
{
public:
    explicit ControlClient(BridgePipeStream stream);

    static std::unique_ptr<ControlClient> ConnectAndHelloWithRetry(
        const std::wstring& pipePath,
        std::chrono::seconds totalWait,
        uint32_t requiredMinor = 4,
        std::string_view clientName = "wsa-window-host");

    std::string Hello(uint32_t requiredMinor = 4, std::string_view clientName = "wsa-window-host");
    winrt::Windows::Data::Json::JsonObject Ping();
    winrt::Windows::Data::Json::JsonObject ListApps();
    winrt::Windows::Data::Json::JsonObject Install(
        const std::filesystem::path& apkPath, std::string_view packageName = "");
    uint32_t InstallFileBegin(
        uint64_t size, std::string_view sha256, std::string_view packageName = "");
    void InstallFileChunk(uint32_t requestId, std::span<const uint8_t> chunk);
    winrt::Windows::Data::Json::JsonObject InstallFileCommit(
        uint32_t requestId, std::string_view expectedPackageName = "");
    winrt::Windows::Data::Json::JsonObject UninstallApp(std::string_view packageName);
    std::vector<uint8_t> GetAppIcon(
        std::string_view packageName, std::string_view activity = "", uint32_t size = 128);
    winrt::Windows::Data::Json::JsonObject GetNotifications(uint64_t afterSeq = 0);
    winrt::Windows::Data::Json::JsonObject NotificationAction(
        std::string_view action, std::string_view key, uint64_t displayId = 0);
    winrt::Windows::Data::Json::JsonObject GetGmsStatus(
        const winrt::Windows::Data::Json::JsonObject& request = {});
    winrt::Windows::Data::Json::JsonObject SetGmsControl(
        const winrt::Windows::Data::Json::JsonObject& request);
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

    /** Protocol v1.6 one-way fire-and-forget binary fast input (no reply frame, 0 JSON GC). */
    void SendFastInput(const FastInputPacket& packet);

    /** Protocol v1.7 one-way fire-and-forget binary multi-touch / stylus move. */
    void SendFastTouchMove(const FastTouchMovePacket& packet);

    /** Protocol v1.12 one-way fire-and-forget binary gamepad stick/trigger axes. */
    void SendFastGamepad(const FastGamepadPacket& packet);

    /** Protocol v1.8 dynamic network / scoped HTTP proxy configuration. */
    winrt::Windows::Data::Json::JsonObject SetNetworkConfig(
        const winrt::Windows::Data::Json::JsonObject& payload);

    /** Protocol v1.9 bidirectional plain-text clipboard sync. */
    winrt::Windows::Data::Json::JsonObject GetClipboard(uint64_t knownSeq = 0);
    winrt::Windows::Data::Json::JsonObject SetClipboard(std::wstring_view text);

    /** Protocol v1.9 scoped shared-folder sync (/storage/emulated/0/Download/WindowsShared). */
    winrt::Windows::Data::Json::JsonObject SharedList(std::string_view afterPath = "");
    winrt::Windows::Data::Json::JsonObject SharedPutDir(
        std::string_view relPath, uint64_t mtimeMs);
    uint32_t SharedPutFileBegin(
        std::string_view relPath,
        uint64_t size,
        uint64_t mtimeMs,
        std::string_view sha256);
    void SharedPutFileChunk(uint32_t requestId, std::span<const uint8_t> chunk);
    winrt::Windows::Data::Json::JsonObject SharedPutFileCommit(uint32_t requestId);
    void SharedPutFileAbort(uint32_t requestId) noexcept;
    winrt::Windows::Data::Json::JsonObject SharedPutFile(
        std::string_view relPath,
        const std::filesystem::path& hostFilePath,
        uint64_t mtimeMs);
    std::vector<uint8_t> SharedGetChunk(
        std::string_view relPath, uint64_t offset, uint32_t maxBytes);
    void SharedGetFile(
        std::string_view relPath,
        const std::filesystem::path& destTempPath,
        uint64_t* totalSizeOut = nullptr,
        uint64_t* guestMtimeMsOut = nullptr);
    winrt::Windows::Data::Json::JsonObject SharedDelete(std::string_view relPath);

    const std::string& SessionId() const noexcept { return m_sessionId; }
    uint32_t NegotiatedMinor() const noexcept { return m_negotiatedMinor; }
    const std::string& GuestCharacteristics() const noexcept { return m_guestCharacteristics; }
    bool GuestLargeScreenOpt() const noexcept { return m_guestLargeScreenOpt; }
    bool GuestWindowExtensionsEnabled() const noexcept { return m_guestWindowExtensionsEnabled; }
    const std::string& GuestSupportedAbis() const noexcept { return m_guestSupportedAbis; }
    const std::string& GuestNativeBridge() const noexcept { return m_guestNativeBridge; }
    bool GuestGmsInstalled() const noexcept { return m_guestGmsInstalled; }
    const std::string& GuestGmsState() const noexcept { return m_guestGmsState; }

private:
    std::mutex m_requestMutex;
    BridgePipeStream m_stream;
    uint32_t m_nextRequestId = 1;
    std::string m_sessionId;
    uint32_t m_negotiatedMinor = 0;
    std::string m_guestCharacteristics;
    bool m_guestLargeScreenOpt = false;
    bool m_guestWindowExtensionsEnabled = false;
    std::string m_guestSupportedAbis;
    std::string m_guestNativeBridge;
    bool m_guestGmsInstalled = false;
    std::string m_guestGmsState;

    winrt::Windows::Data::Json::JsonObject Request(
        uint16_t type,
        const winrt::Windows::Data::Json::JsonObject& payload,
        std::chrono::seconds timeout = std::chrono::seconds(30));
    std::vector<uint8_t> RequestBinary(
        uint16_t type,
        const winrt::Windows::Data::Json::JsonObject& payload,
        std::chrono::seconds timeout = std::chrono::seconds(60));
    [[noreturn]] void ThrowGuestError(const WireFrame& frame);
    static std::vector<uint8_t> Bytes(const winrt::Windows::Data::Json::JsonObject& value);
    static winrt::Windows::Data::Json::JsonObject Parse(const std::vector<uint8_t>& payload);
};

std::string Sha256(const std::filesystem::path& path);
uint64_t QueryPerformanceNow();
double ElapsedMilliseconds(uint64_t start, uint64_t end);
