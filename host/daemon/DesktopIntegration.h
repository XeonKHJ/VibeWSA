#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winrt/Windows.Data.Json.h>

/**
 * Phase G3 Windows Desktop Deep Integration (Medium Integrity, 0 Admin, 0 ADB):
 *   1. Extracts lossless Android app icons via Protocol v1.10 GetAppIcon (0x0015), converts them
 *      into multi-resolution Windows .ico (48x48 32-bpp BGRA DIB + 128x128 HiDPI PNG) + .png,
 *      and auto-maintains Windows Start Menu .lnk shortcuts on app install/refresh/uninstall.
 *   2. Registers per-user HKCU\Software\Classes\.apk ("Open with WSA") and HKCU\Software\Classes\wsa-toast
 *      URI activation handler without requiring Administrator elevation.
 *   3. Mirrors guest Android notifications (Protocol v1.10 GetNotifications 0x0050) to Windows 11
 *      Native Toast notifications (ToastNotificationManager) with app icon override and protocol
 *      deep-link activation routing clicks directly to the target Android zero-copy window.
 */
class DesktopIntegration
{
public:
    static constexpr wchar_t kSubsystemAumid[] = L"Org.Wsa.Whp.Subsystem";

    struct Callbacks
    {
        std::function<winrt::Windows::Data::Json::JsonObject()> listApps;
        std::function<std::vector<uint8_t>(
            std::string_view packageName, std::string_view activity, uint32_t size)>
            getAppIcon;
        std::function<winrt::Windows::Data::Json::JsonObject(uint64_t afterSeq)> getNotifications;
        std::function<winrt::Windows::Data::Json::JsonObject(
            std::string_view action, std::string_view key, uint64_t displayId)>
            notificationAction;
        std::function<bool()> isIdleReclaimed;
    };

    struct Options
    {
        std::filesystem::path shortcutsDir;
        std::filesystem::path iconCacheDir;
        std::filesystem::path ctlExePath;
        std::filesystem::path windowHostExePath;
        std::wstring daemonPipePath;
        bool autoRegisterAssociations = true;
        bool enableToasts = true;
    };

    DesktopIntegration(Options options, Callbacks callbacks);
    ~DesktopIntegration();

    static std::filesystem::path DefaultStartMenuShortcutsDir();
    static std::filesystem::path DefaultIconCacheDir();
    static std::filesystem::path DefaultCtlExePath(const std::filesystem::path& siblingHint = {});

    void Start();
    void Stop();

    const std::filesystem::path& ShortcutsDir() const noexcept { return m_options.shortcutsDir; }
    const std::filesystem::path& IconCacheDir() const noexcept { return m_options.iconCacheDir; }

    /** Synchronizes Start Menu .lnk shortcuts + .ico/.png cache against guest ListApps. */
    winrt::Windows::Data::Json::JsonObject SyncShortcuts(bool forceIcons = false);

    /** Enriches a ListApps JSON response with cached iconPngPath, iconIcoPath, and shortcutPath. */
    void EnrichAppsListJson(winrt::Windows::Data::Json::JsonObject& listAppsResp);

    /** Registers or unregisters per-user HKCU .apk and wsa-toast:// associations. */
    winrt::Windows::Data::Json::JsonObject RegisterAssociations();
    winrt::Windows::Data::Json::JsonObject UnregisterAssociations();

    /** Polls guest notifications immediately and posts/removes Windows Native Toasts. */
    winrt::Windows::Data::Json::JsonObject SyncNotificationsNow();

    /** Look up packageName for a known active/recent notification key if caller omitted it. */
    std::string LookupPackageForNotificationKey(std::string_view key) const;

    /** Removes a mirrored Toast from Windows Action Center and optionally dismisses on guest. */
    winrt::Windows::Data::Json::JsonObject DismissNotification(
        std::string_view key, std::string_view packageNameHint = "");

    void RecordToastActivation(std::string_view key, std::string_view packageName);

    winrt::Windows::Data::Json::JsonObject GetDesktopStatusJson() const;
    winrt::Windows::Data::Json::JsonObject GetNotificationsStatusJson() const;

    static std::string PercentEncode(std::string_view s);
    static std::string PercentDecode(std::string_view s);

private:
    struct TrackedShortcut
    {
        std::string packageName;
        std::string activity;
        std::wstring label;
        int64_t versionCode = 0;
        bool isSystem = false;
        std::wstring lnkFileName;
        std::filesystem::path lnkPath;
        std::filesystem::path icoPath;
        std::filesystem::path pngPath;
    };

    struct MirroredNotificationRecord
    {
        uint64_t seq = 0;
        std::string action;
        std::string key;
        std::string packageName;
        std::wstring appLabel;
        std::wstring title;
        std::wstring text;
        std::wstring tag;
        std::wstring group;
        std::wstring launchUri;
        bool toastPosted = false;
        std::string toastError;
    };

    Options m_options;
    Callbacks m_callbacks;

    std::atomic<bool> m_running{false};
    std::thread m_worker;
    mutable std::mutex m_cvMutex;
    std::condition_variable m_cv;

    mutable std::mutex m_shortcutMutex;
    std::map<std::string, TrackedShortcut> m_shortcuts;
    uint64_t m_shortcutSyncCount = 0;
    std::string m_lastShortcutError;
    bool m_associationsRegistered = false;

    mutable std::mutex m_notifMutex;
    uint64_t m_lastNotifSeq = 0;
    bool m_listenerConnected = false;
    uint64_t m_toastsShown = 0;
    uint64_t m_toastsRemoved = 0;
    uint64_t m_activationsHandled = 0;
    std::string m_lastToastError;
    std::map<std::string, std::string> m_keyToPackage;
    std::deque<MirroredNotificationRecord> m_recentNotifications;

    void WorkerLoop();
    void LoadManifestLocked();
    void SaveManifestLocked() const;
    void EnsureSubsystemAumidShortcut() const;
    std::filesystem::path EnsureAppIconCachedLocked(
        const std::string& pkg,
        const std::string& activity,
        int64_t versionCode,
        bool forceRefresh,
        std::filesystem::path* pngOut);

    static bool WriteMultiSizeIcoFromPng(
        const std::vector<uint8_t>& pngBytes, const std::filesystem::path& icoOut);
    static bool CreateShellShortcut(
        const std::filesystem::path& lnkPath,
        const std::filesystem::path& targetExe,
        const std::wstring& arguments,
        const std::filesystem::path& workingDir,
        const std::filesystem::path& iconPath,
        const std::wstring& description,
        const std::wstring& appUserModelId);
    static std::wstring SanitizeShortcutStem(std::wstring_view label, std::string_view fallbackPkg);
    static std::wstring HashHex16(std::string_view input);
    static std::wstring XmlEscape(std::wstring_view input);
};
