#include "DesktopIntegration.h"
#include "../core/DaemonRpc.h"
#include "../core/PackagePaths.h"
#include "../core/TextUtil.h"

#include <objbase.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <propkey.h>
#include <propvarutil.h>
#include <shellapi.h>
#include <wincodec.h>

#include <winrt/Windows.Data.Xml.Dom.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.UI.Notifications.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <set>
#include <sstream>

using winrt::Windows::Data::Json::JsonArray;
using winrt::Windows::Data::Json::JsonObject;
using winrt::Windows::Data::Json::JsonValue;
using winrt::Windows::Data::Xml::Dom::XmlDocument;
using winrt::Windows::UI::Notifications::ToastDismissalReason;
using winrt::Windows::UI::Notifications::ToastDismissedEventArgs;
using winrt::Windows::UI::Notifications::ToastNotification;
using winrt::Windows::UI::Notifications::ToastNotificationManager;

namespace
{
constexpr wchar_t kApkProgId[] = L"WsaWhp.ApkPackage";
constexpr wchar_t kToastScheme[] = L"wsa-toast";

std::wstring GetEnvVarW(const wchar_t* name)
{
    wchar_t buf[MAX_PATH * 2]{};
    const DWORD n = ::GetEnvironmentVariableW(name, buf, static_cast<DWORD>(std::size(buf)));
    return (n > 0 && n < std::size(buf)) ? std::wstring(buf, n) : std::wstring{};
}

std::wstring QuoteCmdArg(const std::wstring& s)
{
    if (s.empty())
    {
        return L"\"\"";
    }
    if (s.find_first_of(L" \t\"") == std::wstring::npos)
    {
        return s;
    }
    return L"\"" + s + L"\"";
}

bool SetHkcuStringValue(const std::wstring& subKey, const wchar_t* valueName, const std::wstring& data)
{
    HKEY hKey = nullptr;
    if (::RegCreateKeyExW(
            HKEY_CURRENT_USER,
            subKey.c_str(),
            0,
            nullptr,
            REG_OPTION_NON_VOLATILE,
            KEY_SET_VALUE,
            nullptr,
            &hKey,
            nullptr)
        != ERROR_SUCCESS)
    {
        return false;
    }
    const DWORD cb = static_cast<DWORD>((data.size() + 1) * sizeof(wchar_t));
    const LSTATUS st = ::RegSetValueExW(
        hKey,
        valueName,
        0,
        REG_SZ,
        reinterpret_cast<const BYTE*>(data.c_str()),
        cb);
    ::RegCloseKey(hKey);
    return st == ERROR_SUCCESS;
}

std::wstring QueryHkcuStringValue(const std::wstring& subKey, const wchar_t* valueName)
{
    HKEY hKey = nullptr;
    if (::RegOpenKeyExW(HKEY_CURRENT_USER, subKey.c_str(), 0, KEY_QUERY_VALUE, &hKey)
        != ERROR_SUCCESS)
    {
        return {};
    }
    wchar_t buf[1024]{};
    DWORD cb = sizeof(buf);
    DWORD type = 0;
    const LSTATUS st = ::RegQueryValueExW(
        hKey, valueName, nullptr, &type, reinterpret_cast<BYTE*>(buf), &cb);
    ::RegCloseKey(hKey);
    if (st != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ))
    {
        return {};
    }
    return std::wstring(buf);
}

void WriteU16LE(std::vector<uint8_t>& out, uint16_t v)
{
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
}

void WriteU32LE(std::vector<uint8_t>& out, uint32_t v)
{
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
}

std::wstring ReadShellShortcutArguments(const std::filesystem::path& lnkPath)
{
    winrt::com_ptr<IShellLinkW> shellLink;
    if (FAILED(::CoCreateInstance(
            CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(shellLink.put()))))
    {
        return {};
    }
    auto persist = shellLink.try_as<IPersistFile>();
    if (!persist || FAILED(persist->Load(lnkPath.c_str(), STGM_READ)))
    {
        return {};
    }
    wchar_t argsBuf[2048]{};
    if (FAILED(shellLink->GetArguments(argsBuf, static_cast<int>(std::size(argsBuf)))))
    {
        return {};
    }
    return std::wstring(argsBuf);
}
}  // namespace

std::filesystem::path DesktopIntegration::DefaultStartMenuShortcutsDir()
{
    const auto appData = GetEnvVarW(L"APPDATA");
    if (!appData.empty())
    {
        return std::filesystem::path(appData) / L"Microsoft" / L"Windows" / L"Start Menu"
            / L"Programs" / L"WSA";
    }
    return std::filesystem::temp_directory_path() / L"WsaStartMenu";
}

std::filesystem::path DesktopIntegration::DefaultIconCacheDir()
{
    const auto defIcons = wsa::pkg::DefaultIconCacheDir();
    if (!defIcons.empty())
    {
        return defIcons;
    }
    return std::filesystem::temp_directory_path() / L"WsaIcons";
}

std::filesystem::path DesktopIntegration::DefaultCtlExePath(const std::filesystem::path& siblingHint)
{
    if (wsa::pkg::IsRunningPackaged())
    {
        // Prefer %LOCALAPPDATA%\Microsoft\WindowsApps\wsa-ctl.exe (AppExecutionAlias) so Start Menu
        // .lnk shortcuts survive MSIX version upgrades without pointing to an old version folder.
        return wsa::pkg::ResolveStableExePath(L"wsa-ctl.exe");
    }
    wchar_t selfPath[MAX_PATH]{};
    ::GetModuleFileNameW(nullptr, selfPath, static_cast<DWORD>(std::size(selfPath)));
    const auto selfDir = std::filesystem::path(selfPath).parent_path();

    const std::array<std::filesystem::path, 3> candidates = {
        selfDir / L"wsa-ctl.exe",
        siblingHint.empty() ? std::filesystem::path{} : (siblingHint.parent_path() / L"wsa-ctl.exe"),
        selfDir / L".." / L".." / L".." / L".." / L"ctl" / L"bin" / L"Release" / L"x64" / L"wsa-ctl.exe",
    };
    for (const auto& c : candidates)
    {
        if (!c.empty() && std::filesystem::is_regular_file(c))
        {
            std::error_code ec;
            const auto canon = std::filesystem::weakly_canonical(c, ec);
            return ec ? c : canon;
        }
    }
    return selfDir / L"wsa-ctl.exe";
}

DesktopIntegration::DesktopIntegration(Options options, Callbacks callbacks)
    : m_options(std::move(options)), m_callbacks(std::move(callbacks))
{
    if (m_options.shortcutsDir.empty())
    {
        m_options.shortcutsDir = DefaultStartMenuShortcutsDir();
    }
    if (m_options.iconCacheDir.empty())
    {
        m_options.iconCacheDir = DefaultIconCacheDir();
    }
    if (m_options.ctlExePath.empty())
    {
        m_options.ctlExePath = DefaultCtlExePath(m_options.windowHostExePath);
    }
    if (m_options.daemonPipePath.empty())
    {
        m_options.daemonPipePath = DaemonRpcClient::DefaultPipePath();
    }
}

DesktopIntegration::~DesktopIntegration()
{
    Stop();
}

void DesktopIntegration::Start()
{
    if (m_running.exchange(true, std::memory_order_acq_rel))
    {
        return;
    }

    std::error_code ec;
    std::filesystem::create_directories(m_options.shortcutsDir, ec);
    std::filesystem::create_directories(m_options.iconCacheDir, ec);
    {
        std::lock_guard lk(m_shortcutMutex);
        LoadManifestLocked();
    }

    EnsureSubsystemAumidShortcut();
    if (m_options.autoRegisterAssociations)
    {
        RegisterAssociations();
    }

    m_worker = std::thread([this] { WorkerLoop(); });
}

void DesktopIntegration::Stop()
{
    if (!m_running.exchange(false, std::memory_order_acq_rel))
    {
        return;
    }
    m_cv.notify_all();
    if (m_worker.joinable())
    {
        m_worker.join();
    }
}

void DesktopIntegration::WorkerLoop()
{
    winrt::init_apartment(winrt::apartment_type::multi_threaded);

    try
    {
        SyncShortcuts(false);
    }
    catch (const std::exception& e)
    {
        std::lock_guard lk(m_shortcutMutex);
        m_lastShortcutError = e.what();
    }

    auto lastAppReconcile = std::chrono::steady_clock::now();
    while (m_running.load(std::memory_order_acquire))
    {
        const bool reclaimed = m_callbacks.isIdleReclaimed && m_callbacks.isIdleReclaimed();
        if (!reclaimed)
        {
            try
            {
                SyncNotificationsNow();
            }
            catch (const std::exception& e)
            {
                std::lock_guard lk(m_notifMutex);
                m_lastToastError = e.what();
            }

            const auto now = std::chrono::steady_clock::now();
            if (now - lastAppReconcile >= std::chrono::seconds(15))
            {
                lastAppReconcile = now;
                try
                {
                    SyncShortcuts(false);
                }
                catch (const std::exception& e)
                {
                    std::lock_guard lk(m_shortcutMutex);
                    m_lastShortcutError = e.what();
                }
            }
        }

        std::unique_lock lk(m_cvMutex);
        m_cv.wait_for(
            lk,
            reclaimed ? std::chrono::milliseconds(2000) : std::chrono::milliseconds(600),
            [this] { return !m_running.load(std::memory_order_acquire); });
    }

    winrt::uninit_apartment();
}

void DesktopIntegration::EnsureSubsystemAumidShortcut() const
{
    const bool isDefaultPipe = (m_options.daemonPipePath == DaemonRpcClient::DefaultPipePath());
    if (wsa::pkg::IsRunningPackaged())
    {
        // Inside an MSIX package, AppxManifest.xml already provides the official Start Menu tile
        // and packaged AUMID. Also publish "WSA Settings.lnk" inside shortcutsDir so users can open
        // WSA Settings Center directly from the WSA Start Menu folder (cleaned up on uninstall).
        if (!m_options.shortcutsDir.empty())
        {
            std::error_code ec;
            std::filesystem::create_directories(m_options.shortcutsDir, ec);
            const auto iconSource = std::filesystem::is_regular_file(m_options.windowHostExePath)
                ? m_options.windowHostExePath
                : m_options.ctlExePath;
            const std::wstring settingsArgs = isDefaultPipe
                ? L"settings"
                : (L"--daemon-pipe " + QuoteCmdArg(m_options.daemonPipePath) + L" settings");
            CreateShellShortcut(
                m_options.shortcutsDir / L"WSA Settings.lnk",
                m_options.ctlExePath,
                settingsArgs,
                m_options.ctlExePath.parent_path(),
                iconSource,
                L"Open WSA Settings Center",
                L"");
            if (!isDefaultPipe)
            {
                const std::wstring customArgs =
                    L"--daemon-pipe " + QuoteCmdArg(m_options.daemonPipePath) + L" launcher";
                CreateShellShortcut(
                    m_options.shortcutsDir / L"WSA Android Launcher.lnk",
                    m_options.ctlExePath,
                    customArgs,
                    m_options.ctlExePath.parent_path(),
                    iconSource,
                    L"Open WSA Android App Launcher (Isolated Pipe)",
                    L"");
            }
        }
        return;
    }

    // Windows 10 1903+ / Windows 11 official HKCU AUMID registration for unpackaged Toast senders
    const std::wstring aumidRegKey =
        L"Software\\Classes\\AppUserModelId\\" + std::wstring(kSubsystemAumid);
    SetHkcuStringValue(aumidRegKey, L"DisplayName", L"Windows Subsystem for Android (WHP)");
    SetHkcuStringValue(aumidRegKey, L"IconBackgroundColor", L"FF1A73E8");

    // The permanent Start Menu shortcut under %APPDATA%\Microsoft\Windows\Start Menu\Programs\WSA
    // MUST ALWAYS use the default daemon pipe ("launcher"), never an ephemeral test --daemon-pipe!
    // If an older test run ever polluted Arguments with --daemon-pipe, self-heal it immediately.
    const auto realStartMenuDir = DefaultStartMenuShortcutsDir();
    std::error_code ec;
    std::filesystem::create_directories(realStartMenuDir, ec);
    const auto hostLnk = realStartMenuDir / L"WSA Android Launcher.lnk";
    const auto iconSource = std::filesystem::is_regular_file(m_options.windowHostExePath)
        ? m_options.windowHostExePath
        : m_options.ctlExePath;

    const bool hostLnkExists = std::filesystem::is_regular_file(hostLnk);
    const bool needWriteRealLnk = !hostLnkExists
        || isDefaultPipe
        || (ReadShellShortcutArguments(hostLnk) != L"launcher");
    if (needWriteRealLnk)
    {
        CreateShellShortcut(
            hostLnk,
            m_options.ctlExePath,
            L"launcher",
            m_options.ctlExePath.parent_path(),
            iconSource,
            L"Open WSA Android App Launcher",
            kSubsystemAumid);
    }

    const auto settingsLnk = realStartMenuDir / L"WSA Settings.lnk";
    const bool needWriteSettingsLnk = !std::filesystem::is_regular_file(settingsLnk)
        || isDefaultPipe
        || (ReadShellShortcutArguments(settingsLnk) != L"settings");
    if (needWriteSettingsLnk)
    {
        CreateShellShortcut(
            settingsLnk,
            m_options.ctlExePath,
            L"settings",
            m_options.ctlExePath.parent_path(),
            iconSource,
            L"Open WSA Settings Center",
            kSubsystemAumid);
    }

    // When running with an isolated custom shortcutsDir, also create isolated launcher & settings .lnk there
    if (!isDefaultPipe)
    {
        const auto normReal = std::filesystem::weakly_canonical(realStartMenuDir, ec);
        const auto normCustom = std::filesystem::weakly_canonical(m_options.shortcutsDir, ec);
        if (!m_options.shortcutsDir.empty() && normCustom != normReal)
        {
            std::filesystem::create_directories(m_options.shortcutsDir, ec);
            const std::wstring customArgs =
                L"--daemon-pipe " + QuoteCmdArg(m_options.daemonPipePath) + L" launcher";
            CreateShellShortcut(
                m_options.shortcutsDir / L"WSA Android Launcher.lnk",
                m_options.ctlExePath,
                customArgs,
                m_options.ctlExePath.parent_path(),
                iconSource,
                L"Open WSA Android App Launcher (Isolated Pipe)",
                L"");
            const std::wstring customSettingsArgs =
                L"--daemon-pipe " + QuoteCmdArg(m_options.daemonPipePath) + L" settings";
            CreateShellShortcut(
                m_options.shortcutsDir / L"WSA Settings.lnk",
                m_options.ctlExePath,
                customSettingsArgs,
                m_options.ctlExePath.parent_path(),
                iconSource,
                L"Open WSA Settings Center (Isolated Pipe)",
                L"");
        }
    }
}

JsonObject DesktopIntegration::RegisterAssociations()
{
    JsonObject resp;
    if (wsa::pkg::IsRunningPackaged()
        && m_options.daemonPipePath == DaemonRpcClient::DefaultPipePath())
    {
        // AppxManifest.xml natively owns .apk FileTypeAssociation and wsa-toast: Protocol in MSIX mode
        // so Remove-AppxPackage leaves zero orphaned HKCU\Software\Classes keys upon uninstall.
        {
            std::lock_guard lk(m_shortcutMutex);
            m_associationsRegistered = true;
        }
        resp.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(true));
        resp.SetNamedValue(L"packagedManifestManaged", JsonValue::CreateBooleanValue(true));
        resp.SetNamedValue(L"apkProgId", JsonValue::CreateStringValue(L"MSIX.FileTypeAssociation.apk"));
        resp.SetNamedValue(L"toastProtocol", JsonValue::CreateStringValue(kToastScheme));
        return resp;
    }

    const std::wstring ctlQuoted = QuoteCmdArg(m_options.ctlExePath.wstring());
    std::wstring pipeOpt;
    if (m_options.daemonPipePath != DaemonRpcClient::DefaultPipePath())
    {
        pipeOpt = L" --daemon-pipe " + QuoteCmdArg(m_options.daemonPipePath);
    }

    const std::wstring apkCmd = ctlQuoted + pipeOpt + L" install-apk \"%1\"";
    const std::wstring toastCmd = ctlQuoted + pipeOpt + L" toast-activate \"%1\"";
    const std::wstring iconVal = (std::filesystem::is_regular_file(m_options.windowHostExePath)
                                      ? m_options.windowHostExePath.wstring()
                                      : m_options.ctlExePath.wstring())
        + L",0";

    bool ok = true;
    ok = SetHkcuStringValue(L"Software\\Classes\\.apk", nullptr, kApkProgId) && ok;
    ok = SetHkcuStringValue(
             L"Software\\Classes\\.apk", L"Content Type", L"application/vnd.android.package-archive")
        && ok;
    ok = SetHkcuStringValue(
             L"Software\\Classes\\" + std::wstring(kApkProgId),
             nullptr,
             L"Android Application Package (WSA)")
        && ok;
    ok = SetHkcuStringValue(
             L"Software\\Classes\\" + std::wstring(kApkProgId) + L"\\DefaultIcon", nullptr, iconVal)
        && ok;
    ok = SetHkcuStringValue(
             L"Software\\Classes\\" + std::wstring(kApkProgId) + L"\\shell\\open",
             L"FriendlyAppName",
             L"WSA Android Installer")
        && ok;
    ok = SetHkcuStringValue(
             L"Software\\Classes\\" + std::wstring(kApkProgId) + L"\\shell\\open\\command",
             nullptr,
             apkCmd)
        && ok;

    // Also register in HKCU OpenWithProgids so Windows 11 Explorer lists WSA cleanly
    HKEY hOpenWith = nullptr;
    if (::RegCreateKeyExW(
            HKEY_CURRENT_USER,
            L"Software\\Classes\\.apk\\OpenWithProgids",
            0,
            nullptr,
            REG_OPTION_NON_VOLATILE,
            KEY_SET_VALUE,
            nullptr,
            &hOpenWith,
            nullptr)
        == ERROR_SUCCESS)
    {
        ::RegSetValueExW(hOpenWith, kApkProgId, 0, REG_NONE, nullptr, 0);
        ::RegCloseKey(hOpenWith);
    }

    // Per-user wsa-toast:// custom URI scheme for Windows 11 Toast click activation
    const std::wstring schemeBase = L"Software\\Classes\\" + std::wstring(kToastScheme);
    ok = SetHkcuStringValue(schemeBase, nullptr, L"URL:WSA Notification Activation") && ok;
    ok = SetHkcuStringValue(schemeBase, L"URL Protocol", L"") && ok;
    ok = SetHkcuStringValue(schemeBase + L"\\shell\\open\\command", nullptr, toastCmd) && ok;

    if (ok)
    {
        ::SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    }
    {
        std::lock_guard lk(m_shortcutMutex);
        m_associationsRegistered = ok;
    }

    resp.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(ok));
    resp.SetNamedValue(L"apkProgId", JsonValue::CreateStringValue(kApkProgId));
    resp.SetNamedValue(L"apkOpenCommand", JsonValue::CreateStringValue(apkCmd));
    resp.SetNamedValue(L"toastProtocol", JsonValue::CreateStringValue(kToastScheme));
    resp.SetNamedValue(L"toastOpenCommand", JsonValue::CreateStringValue(toastCmd));
    return resp;
}

JsonObject DesktopIntegration::UnregisterAssociations()
{
    ::RegDeleteTreeW(HKEY_CURRENT_USER, (L"Software\\Classes\\" + std::wstring(kApkProgId)).c_str());
    ::RegDeleteTreeW(HKEY_CURRENT_USER, (L"Software\\Classes\\" + std::wstring(kToastScheme)).c_str());

    const auto curDefault = QueryHkcuStringValue(L"Software\\Classes\\.apk", nullptr);
    if (curDefault == kApkProgId)
    {
        ::RegDeleteKeyValueW(HKEY_CURRENT_USER, L"Software\\Classes\\.apk", nullptr);
    }
    ::RegDeleteKeyValueW(HKEY_CURRENT_USER, L"Software\\Classes\\.apk\\OpenWithProgids", kApkProgId);
    ::SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);

    {
        std::lock_guard lk(m_shortcutMutex);
        m_associationsRegistered = false;
    }

    JsonObject resp;
    resp.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(true));
    resp.SetNamedValue(L"unregistered", JsonValue::CreateBooleanValue(true));
    return resp;
}

JsonObject DesktopIntegration::SyncShortcuts(bool forceIcons)
{
    if (!m_callbacks.listApps)
    {
        throw std::runtime_error("listApps callback not configured");
    }
    const auto listResp = m_callbacks.listApps();
    if (!listResp.HasKey(L"apps"))
    {
        throw std::runtime_error("ListApps response missing apps array");
    }

    struct GuestAppEntry
    {
        std::string pkg;
        std::string activity;
        std::wstring label;
        int64_t versionCode = 0;
        bool isSystem = false;
    };
    std::vector<GuestAppEntry> guestApps;
    const auto arr = listResp.GetNamedArray(L"apps");
    guestApps.reserve(arr.Size());
    for (uint32_t i = 0; i < arr.Size(); ++i)
    {
        const auto obj = arr.GetObjectAt(i);
        const std::string pkg = ToUtf8(obj.GetNamedString(L"packageName", L"").c_str());
        if (pkg.empty())
        {
            continue;
        }
        GuestAppEntry e;
        e.pkg = pkg;
        e.activity = ToUtf8(obj.GetNamedString(L"activity", L"").c_str());
        e.label = obj.GetNamedString(L"label", winrt::to_hstring(pkg)).c_str();
        e.versionCode = static_cast<int64_t>(obj.GetNamedNumber(L"versionCode", 0));
        e.isSystem = obj.GetNamedBoolean(L"isSystem", false);
        guestApps.push_back(std::move(e));
    }

    std::lock_guard lk(m_shortcutMutex);
    std::error_code ec;
    std::filesystem::create_directories(m_options.shortcutsDir, ec);
    std::filesystem::create_directories(m_options.iconCacheDir, ec);

    std::set<std::string> currentPkgs;
    std::set<std::wstring> usedLnkNamesLower;
    // Reserve the Launcher & Settings shortcut filenames so no app collides with them
    usedLnkNamesLower.insert(L"wsa android launcher.lnk");
    usedLnkNamesLower.insert(L"wsa settings.lnk");

    auto toLowerW = [](std::wstring s) {
        std::transform(s.begin(), s.end(), s.begin(), ::towlower);
        return s;
    };

    uint32_t createdOrUpdated = 0;
    uint32_t removedCount = 0;

    for (const auto& app : guestApps)
    {
        currentPkgs.insert(app.pkg);

        std::filesystem::path pngPath;
        const auto icoPath = EnsureAppIconCachedLocked(
            app.pkg, app.activity, app.versionCode, forceIcons, &pngPath);

        const std::wstring stem = SanitizeShortcutStem(app.label, app.pkg);
        std::wstring lnkName = stem + L".lnk";
        if (usedLnkNamesLower.count(toLowerW(lnkName)) > 0)
        {
            lnkName = stem + L" (" + Widen(app.pkg) + L").lnk";
        }
        usedLnkNamesLower.insert(toLowerW(lnkName));

        const auto newLnkPath = m_options.shortcutsDir / lnkName;
        auto prevIt = m_shortcuts.find(app.pkg);
        const bool needWriteLnk = forceIcons
            || prevIt == m_shortcuts.end()
            || prevIt->second.lnkFileName != lnkName
            || prevIt->second.versionCode != app.versionCode
            || prevIt->second.activity != app.activity
            || !std::filesystem::is_regular_file(newLnkPath);

        if (prevIt != m_shortcuts.end() && prevIt->second.lnkFileName != lnkName
            && !prevIt->second.lnkPath.empty())
        {
            std::filesystem::remove(prevIt->second.lnkPath, ec);
        }

        if (needWriteLnk)
        {
            std::wostringstream args;
            if (m_options.daemonPipePath != DaemonRpcClient::DefaultPipePath())
            {
                args << L"--daemon-pipe " << QuoteCmdArg(m_options.daemonPipePath) << L" ";
            }
            args << L"launch " << Widen(app.pkg);
            if (!app.activity.empty())
            {
                args << L" --activity " << QuoteCmdArg(Widen(app.activity));
            }

            const auto iconForLnk = std::filesystem::is_regular_file(icoPath)
                ? icoPath
                : m_options.ctlExePath;
            const std::wstring appAumid = L"Org.Wsa.Whp.App." + Widen(app.pkg);
            if (CreateShellShortcut(
                    newLnkPath,
                    m_options.ctlExePath,
                    args.str(),
                    m_options.ctlExePath.parent_path(),
                    iconForLnk,
                    L"Launch " + app.label + L" (" + Widen(app.pkg) + L")",
                    appAumid))
            {
                ++createdOrUpdated;
            }
        }

        TrackedShortcut ts;
        ts.packageName = app.pkg;
        ts.activity = app.activity;
        ts.label = app.label;
        ts.versionCode = app.versionCode;
        ts.isSystem = app.isSystem;
        ts.lnkFileName = lnkName;
        ts.lnkPath = newLnkPath;
        ts.icoPath = icoPath;
        ts.pngPath = pngPath;
        m_shortcuts[app.pkg] = std::move(ts);
    }

    // Remove Start Menu .lnk + cached .ico/.png for any uninstalled package!
    for (auto it = m_shortcuts.begin(); it != m_shortcuts.end();)
    {
        if (currentPkgs.count(it->first) == 0)
        {
            if (!it->second.lnkPath.empty())
            {
                std::filesystem::remove(it->second.lnkPath, ec);
            }
            if (!it->second.icoPath.empty())
            {
                std::filesystem::remove(it->second.icoPath, ec);
            }
            if (!it->second.pngPath.empty())
            {
                std::filesystem::remove(it->second.pngPath, ec);
            }
            ++removedCount;
            it = m_shortcuts.erase(it);
        }
        else
        {
            ++it;
        }
    }

    ++m_shortcutSyncCount;
    m_lastShortcutError.clear();
    SaveManifestLocked();

    JsonObject out;
    out.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(true));
    out.SetNamedValue(
        L"shortcutsDir",
        JsonValue::CreateStringValue(winrt::hstring(m_options.shortcutsDir.wstring())));
    out.SetNamedValue(
        L"iconCacheDir",
        JsonValue::CreateStringValue(winrt::hstring(m_options.iconCacheDir.wstring())));
    out.SetNamedValue(
        L"trackedShortcuts",
        JsonValue::CreateNumberValue(static_cast<double>(m_shortcuts.size())));
    out.SetNamedValue(L"updated", JsonValue::CreateNumberValue(createdOrUpdated));
    out.SetNamedValue(L"removed", JsonValue::CreateNumberValue(removedCount));
    return out;
}

void DesktopIntegration::EnrichAppsListJson(JsonObject& listAppsResp)
{
    if (!listAppsResp.HasKey(L"apps"))
    {
        return;
    }
    std::lock_guard lk(m_shortcutMutex);
    const auto arr = listAppsResp.GetNamedArray(L"apps");
    for (uint32_t i = 0; i < arr.Size(); ++i)
    {
        auto item = arr.GetObjectAt(i);
        const std::string pkg = ToUtf8(item.GetNamedString(L"packageName", L"").c_str());
        const std::string act = ToUtf8(item.GetNamedString(L"activity", L"").c_str());
        const int64_t ver = static_cast<int64_t>(item.GetNamedNumber(L"versionCode", 0));
        auto it = m_shortcuts.find(pkg);
        if (it != m_shortcuts.end() && std::filesystem::is_regular_file(it->second.pngPath))
        {
            item.SetNamedValue(
                L"iconPngPath",
                JsonValue::CreateStringValue(winrt::hstring(it->second.pngPath.wstring())));
            item.SetNamedValue(
                L"iconIcoPath",
                JsonValue::CreateStringValue(winrt::hstring(it->second.icoPath.wstring())));
            item.SetNamedValue(
                L"shortcutPath",
                JsonValue::CreateStringValue(winrt::hstring(it->second.lnkPath.wstring())));
        }
        else if (!pkg.empty() && m_callbacks.getAppIcon)
        {
            std::filesystem::path pngPath;
            const auto icoPath = EnsureAppIconCachedLocked(pkg, act, ver, false, &pngPath);
            if (std::filesystem::is_regular_file(pngPath))
            {
                item.SetNamedValue(
                    L"iconPngPath", JsonValue::CreateStringValue(winrt::hstring(pngPath.wstring())));
            }
            if (std::filesystem::is_regular_file(icoPath))
            {
                item.SetNamedValue(
                    L"iconIcoPath", JsonValue::CreateStringValue(winrt::hstring(icoPath.wstring())));
            }
        }
    }
}

std::filesystem::path DesktopIntegration::EnsureAppIconCachedLocked(
    const std::string& pkg,
    const std::string& activity,
    int64_t versionCode,
    bool forceRefresh,
    std::filesystem::path* pngOut)
{
    const auto pngPath = m_options.iconCacheDir / (Widen(pkg) + L".png");
    const auto icoPath = m_options.iconCacheDir / (Widen(pkg) + L".ico");
    if (pngOut)
    {
        *pngOut = pngPath;
    }

    const auto it = m_shortcuts.find(pkg);
    const bool cacheHit = !forceRefresh
        && it != m_shortcuts.end()
        && it->second.versionCode == versionCode
        && std::filesystem::is_regular_file(pngPath)
        && std::filesystem::is_regular_file(icoPath);
    if (cacheHit)
    {
        return icoPath;
    }

    if (!m_callbacks.getAppIcon)
    {
        return icoPath;
    }

    try
    {
        const auto pngBytes = m_callbacks.getAppIcon(pkg, activity, 128);
        if (pngBytes.size() > 8)
        {
            {
                std::ofstream pf(pngPath, std::ios::binary | std::ios::trunc);
                pf.write(
                    reinterpret_cast<const char*>(pngBytes.data()),
                    static_cast<std::streamsize>(pngBytes.size()));
            }
            WriteMultiSizeIcoFromPng(pngBytes, icoPath);
        }
    }
    catch (const std::exception& e)
    {
        m_lastShortcutError = "icon fetch failed for " + pkg + ": " + e.what();
    }
    return icoPath;
}

bool DesktopIntegration::WriteMultiSizeIcoFromPng(
    const std::vector<uint8_t>& pngBytes, const std::filesystem::path& icoOut)
{
    if (pngBytes.size() < 24)
    {
        return false;
    }

    // Read PNG IHDR width/height (big-endian at bytes 16..23)
    auto readBE32 = [&](size_t off) -> uint32_t {
        return (static_cast<uint32_t>(pngBytes[off]) << 24)
            | (static_cast<uint32_t>(pngBytes[off + 1]) << 16)
            | (static_cast<uint32_t>(pngBytes[off + 2]) << 8)
            | static_cast<uint32_t>(pngBytes[off + 3]);
    };
    const uint32_t pngW = readBE32(16);
    const uint32_t pngH = readBE32(20);
    if (pngW == 0 || pngH == 0 || pngW > 512 || pngH > 512)
    {
        return false;
    }

    // Build a 48x48 32-bpp BGRA bottom-up DIB + 1-bpp AND mask via WIC so legacy Win32 icon
    // APIs (LoadImageW / ExtractIconExW) AND modern HiDPI Windows 11 Start Menu both work 100%.
    constexpr uint32_t kSmall = 48;
    std::vector<uint8_t> dibChunk;
    winrt::com_ptr<IWICImagingFactory> factory;
    if (SUCCEEDED(::CoCreateInstance(
            CLSID_WICImagingFactory,
            nullptr,
            CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(factory.put()))))
    {
        winrt::com_ptr<IWICStream> stream;
        winrt::com_ptr<IWICBitmapDecoder> decoder;
        winrt::com_ptr<IWICBitmapFrameDecode> frame;
        winrt::com_ptr<IWICBitmapScaler> scaler;
        if (SUCCEEDED(factory->CreateStream(stream.put()))
            && SUCCEEDED(stream->InitializeFromMemory(
                const_cast<BYTE*>(pngBytes.data()), static_cast<DWORD>(pngBytes.size())))
            && SUCCEEDED(factory->CreateDecoderFromStream(
                stream.get(), nullptr, WICDecodeMetadataCacheOnLoad, decoder.put()))
            && SUCCEEDED(decoder->GetFrame(0, frame.put()))
            && SUCCEEDED(factory->CreateBitmapScaler(scaler.put()))
            && SUCCEEDED(scaler->Initialize(
                frame.get(), kSmall, kSmall, WICBitmapInterpolationModeFant)))
        {
            winrt::com_ptr<IWICBitmapSource> bgra;
            if (SUCCEEDED(::WICConvertBitmapSource(
                    GUID_WICPixelFormat32bppBGRA, scaler.get(), bgra.put())))
            {
                std::vector<uint8_t> topDown(kSmall * kSmall * 4);
                if (SUCCEEDED(bgra->CopyPixels(
                        nullptr,
                        kSmall * 4,
                        static_cast<UINT>(topDown.size()),
                        topDown.data())))
                {
                    constexpr uint32_t andRowStride = ((kSmall + 31u) / 32u) * 4u; // 8 bytes
                    const uint32_t xorBytes = kSmall * kSmall * 4u;
                    const uint32_t andBytes = andRowStride * kSmall;
                    dibChunk.reserve(40u + xorBytes + andBytes);

                    // BITMAPINFOHEADER (40 bytes)
                    WriteU32LE(dibChunk, 40u);
                    WriteU32LE(dibChunk, kSmall);
                    WriteU32LE(dibChunk, kSmall * 2u); // XOR + AND height
                    WriteU16LE(dibChunk, 1u);
                    WriteU16LE(dibChunk, 32u);
                    WriteU32LE(dibChunk, 0u); // BI_RGB
                    WriteU32LE(dibChunk, xorBytes + andBytes);
                    WriteU32LE(dibChunk, 0u);
                    WriteU32LE(dibChunk, 0u);
                    WriteU32LE(dibChunk, 0u);
                    WriteU32LE(dibChunk, 0u);

                    // Bottom-up BGRA XOR bitmap
                    for (int y = static_cast<int>(kSmall) - 1; y >= 0; --y)
                    {
                        const uint8_t* row = topDown.data() + static_cast<size_t>(y) * kSmall * 4u;
                        dibChunk.insert(dibChunk.end(), row, row + kSmall * 4u);
                    }
                    // Bottom-up 1-bpp AND mask (bit=1 when alpha == 0)
                    for (int y = static_cast<int>(kSmall) - 1; y >= 0; --y)
                    {
                        std::array<uint8_t, andRowStride> maskRow{};
                        const uint8_t* row = topDown.data() + static_cast<size_t>(y) * kSmall * 4u;
                        for (uint32_t x = 0; x < kSmall; ++x)
                        {
                            const uint8_t alpha = row[x * 4u + 3u];
                            if (alpha == 0)
                            {
                                maskRow[x / 8u] |= static_cast<uint8_t>(0x80u >> (x % 8u));
                            }
                        }
                        dibChunk.insert(dibChunk.end(), maskRow.begin(), maskRow.end());
                    }
                }
            }
        }
    }

    std::vector<uint8_t> ico;
    if (!dibChunk.empty())
    {
        // 2-entry ICO: [48x48 32-bpp DIB, 128x128 PNG]
        const uint32_t headerSize = 6u + 2u * 16u;
        const uint32_t off0 = headerSize;
        const uint32_t off1 = off0 + static_cast<uint32_t>(dibChunk.size());

        WriteU16LE(ico, 0u);
        WriteU16LE(ico, 1u); // ICO
        WriteU16LE(ico, 2u); // 2 images

        // Entry 0: 48x48 DIB
        ico.push_back(static_cast<uint8_t>(kSmall));
        ico.push_back(static_cast<uint8_t>(kSmall));
        ico.push_back(0u);
        ico.push_back(0u);
        WriteU16LE(ico, 1u);
        WriteU16LE(ico, 32u);
        WriteU32LE(ico, static_cast<uint32_t>(dibChunk.size()));
        WriteU32LE(ico, off0);

        // Entry 1: HiDPI PNG
        ico.push_back(pngW >= 256 ? 0u : static_cast<uint8_t>(pngW));
        ico.push_back(pngH >= 256 ? 0u : static_cast<uint8_t>(pngH));
        ico.push_back(0u);
        ico.push_back(0u);
        WriteU16LE(ico, 1u);
        WriteU16LE(ico, 32u);
        WriteU32LE(ico, static_cast<uint32_t>(pngBytes.size()));
        WriteU32LE(ico, off1);

        ico.insert(ico.end(), dibChunk.begin(), dibChunk.end());
        ico.insert(ico.end(), pngBytes.begin(), pngBytes.end());
    }
    else
    {
        // 1-entry PNG ICO fallback
        WriteU16LE(ico, 0u);
        WriteU16LE(ico, 1u);
        WriteU16LE(ico, 1u);
        ico.push_back(pngW >= 256 ? 0u : static_cast<uint8_t>(pngW));
        ico.push_back(pngH >= 256 ? 0u : static_cast<uint8_t>(pngH));
        ico.push_back(0u);
        ico.push_back(0u);
        WriteU16LE(ico, 1u);
        WriteU16LE(ico, 32u);
        WriteU32LE(ico, static_cast<uint32_t>(pngBytes.size()));
        WriteU32LE(ico, 22u);
        ico.insert(ico.end(), pngBytes.begin(), pngBytes.end());
    }

    std::ofstream out(icoOut, std::ios::binary | std::ios::trunc);
    if (!out)
    {
        return false;
    }
    out.write(reinterpret_cast<const char*>(ico.data()), static_cast<std::streamsize>(ico.size()));
    return static_cast<bool>(out);
}

bool DesktopIntegration::CreateShellShortcut(
    const std::filesystem::path& lnkPath,
    const std::filesystem::path& targetExe,
    const std::wstring& arguments,
    const std::filesystem::path& workingDir,
    const std::filesystem::path& iconPath,
    const std::wstring& description,
    const std::wstring& appUserModelId)
{
    winrt::com_ptr<IShellLinkW> shellLink;
    if (FAILED(::CoCreateInstance(
            CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(shellLink.put()))))
    {
        return false;
    }
    HRESULT hrPath = shellLink->SetPath(targetExe.c_str());
    if (FAILED(hrPath))
    {
        const std::wstring fallbackEnv =
            L"%LOCALAPPDATA%\\Microsoft\\WindowsApps\\" + targetExe.filename().wstring();
        hrPath = shellLink->SetPath(fallbackEnv.c_str());
        if (FAILED(hrPath))
        {
            std::cerr << "shortcut SetPath failed hr=0x" << std::hex
                      << static_cast<uint32_t>(hrPath) << std::dec << " target="
                      << ToUtf8(targetExe.wstring()) << '\n';
        }
    }
    shellLink->SetArguments(arguments.c_str());
    if (!workingDir.empty())
    {
        shellLink->SetWorkingDirectory(workingDir.c_str());
    }
    if (!iconPath.empty())
    {
        shellLink->SetIconLocation(iconPath.c_str(), 0);
    }
    shellLink->SetDescription(description.c_str());
    // Minimize helper CLI window so clicking Start Menu shortcut never flashes a console box.
    shellLink->SetShowCmd(SW_SHOWMINNOACTIVE);

    if (!appUserModelId.empty())
    {
        if (auto propStore = shellLink.try_as<IPropertyStore>())
        {
            PROPVARIANT pv{};
            if (SUCCEEDED(::InitPropVariantFromString(appUserModelId.c_str(), &pv)))
            {
                propStore->SetValue(PKEY_AppUserModel_ID, pv);
                propStore->Commit();
                ::PropVariantClear(&pv);
            }
        }
    }

    auto persist = shellLink.try_as<IPersistFile>();
    if (!persist)
    {
        return false;
    }
    const HRESULT hrSave = persist->Save(lnkPath.c_str(), TRUE);
    if (FAILED(hrSave))
    {
        std::cerr << "shortcut Save failed hr=0x" << std::hex << static_cast<uint32_t>(hrSave)
                  << std::dec << " path=" << ToUtf8(lnkPath.wstring()) << '\n';
        return false;
    }
    return true;
}

std::wstring DesktopIntegration::SanitizeShortcutStem(
    std::wstring_view label, std::string_view fallbackPkg)
{
    std::wstring out;
    out.reserve(label.size());
    for (wchar_t ch : label)
    {
        if (ch < 0x20 || ch == L'<' || ch == L'>' || ch == L':' || ch == L'"' || ch == L'/'
            || ch == L'\\' || ch == L'|' || ch == L'?' || ch == L'*')
        {
            out.push_back(L' ');
        }
        else
        {
            out.push_back(ch);
        }
    }
    while (!out.empty() && (out.front() == L' ' || out.front() == L'.'))
    {
        out.erase(out.begin());
    }
    while (!out.empty() && (out.back() == L' ' || out.back() == L'.'))
    {
        out.pop_back();
    }
    if (out.empty())
    {
        out = Widen(fallbackPkg);
    }
    if (out.size() > 80)
    {
        out.resize(80);
    }
    return out;
}

void DesktopIntegration::LoadManifestLocked()
{
    m_shortcuts.clear();
    const auto manifestPath = m_options.iconCacheDir / L"shortcuts-manifest.json";
    if (!std::filesystem::is_regular_file(manifestPath))
    {
        return;
    }
    try
    {
        std::ifstream in(manifestPath, std::ios::binary);
        std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        const auto root = JsonObject::Parse(winrt::to_hstring(text));
        if (!root.HasKey(L"entries"))
        {
            return;
        }
        const auto arr = root.GetNamedArray(L"entries");
        for (uint32_t i = 0; i < arr.Size(); ++i)
        {
            const auto o = arr.GetObjectAt(i);
            const std::string pkg = ToUtf8(o.GetNamedString(L"packageName", L"").c_str());
            if (pkg.empty())
            {
                continue;
            }
            TrackedShortcut ts;
            ts.packageName = pkg;
            ts.activity = ToUtf8(o.GetNamedString(L"activity", L"").c_str());
            ts.label = o.GetNamedString(L"label", L"").c_str();
            ts.versionCode = static_cast<int64_t>(o.GetNamedNumber(L"versionCode", 0));
            ts.isSystem = o.GetNamedBoolean(L"isSystem", false);
            ts.lnkFileName = o.GetNamedString(L"lnkFileName", L"").c_str();
            if (!ts.lnkFileName.empty())
            {
                ts.lnkPath = m_options.shortcutsDir / ts.lnkFileName;
            }
            ts.icoPath = m_options.iconCacheDir / (Widen(pkg) + L".ico");
            ts.pngPath = m_options.iconCacheDir / (Widen(pkg) + L".png");
            m_shortcuts[pkg] = std::move(ts);
        }
    }
    catch (...)
    {
    }
}

void DesktopIntegration::SaveManifestLocked() const
{
    try
    {
        JsonArray arr;
        for (const auto& [pkg, ts] : m_shortcuts)
        {
            JsonObject o;
            o.SetNamedValue(
                L"packageName", JsonValue::CreateStringValue(winrt::to_hstring(ts.packageName)));
            o.SetNamedValue(
                L"activity", JsonValue::CreateStringValue(winrt::to_hstring(ts.activity)));
            o.SetNamedValue(L"label", JsonValue::CreateStringValue(winrt::hstring(ts.label)));
            o.SetNamedValue(
                L"versionCode", JsonValue::CreateNumberValue(static_cast<double>(ts.versionCode)));
            o.SetNamedValue(L"isSystem", JsonValue::CreateBooleanValue(ts.isSystem));
            o.SetNamedValue(
                L"lnkFileName", JsonValue::CreateStringValue(winrt::hstring(ts.lnkFileName)));
            arr.Append(o);
        }
        JsonObject root;
        root.SetNamedValue(L"entries", arr);
        const auto text = ToUtf8(root.Stringify().c_str());
        const auto manifestPath = m_options.iconCacheDir / L"shortcuts-manifest.json";
        std::ofstream out(manifestPath, std::ios::binary | std::ios::trunc);
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
    }
    catch (...)
    {
    }
}

std::string DesktopIntegration::PercentEncode(std::string_view s)
{
    std::ostringstream out;
    out << std::uppercase << std::hex << std::setfill('0');
    for (unsigned char c : s)
    {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')
            || c == '-' || c == '_' || c == '.' || c == '~')
        {
            out << static_cast<char>(c);
        }
        else
        {
            out << '%' << std::setw(2) << static_cast<unsigned>(c);
        }
    }
    return out.str();
}

std::string DesktopIntegration::PercentDecode(std::string_view s)
{
    auto hexVal = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
        if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
        return -1;
    };
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i)
    {
        if (s[i] == '%' && i + 2 < s.size())
        {
            const int hi = hexVal(s[i + 1]);
            const int lo = hexVal(s[i + 2]);
            if (hi >= 0 && lo >= 0)
            {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
                continue;
            }
        }
        else if (s[i] == '+')
        {
            out.push_back(' ');
            continue;
        }
        out.push_back(s[i]);
    }
    return out;
}

std::wstring DesktopIntegration::HashHex16(std::string_view input)
{
    uint64_t h = 14695981039346656037ULL;
    for (unsigned char b : input)
    {
        h ^= b;
        h *= 1099511628211ULL;
    }
    std::wostringstream out;
    out << std::hex << std::setfill(L'0') << std::setw(16) << h;
    return out.str();
}

std::wstring DesktopIntegration::XmlEscape(std::wstring_view input)
{
    std::wstring out;
    out.reserve(input.size() + 16);
    for (wchar_t c : input)
    {
        switch (c)
        {
        case L'&': out.append(L"&amp;"); break;
        case L'<': out.append(L"&lt;"); break;
        case L'>': out.append(L"&gt;"); break;
        case L'"': out.append(L"&quot;"); break;
        case L'\'': out.append(L"&apos;"); break;
        default:
            if (c >= 0x20 || c == L'\n' || c == L'\t')
            {
                out.push_back(c);
            }
            break;
        }
    }
    return out;
}

JsonObject DesktopIntegration::SyncNotificationsNow()
{
    if (!m_callbacks.getNotifications)
    {
        throw std::runtime_error("getNotifications callback not configured");
    }

    uint64_t cursor = 0;
    {
        std::lock_guard lk(m_notifMutex);
        cursor = m_lastNotifSeq;
    }

    uint32_t processed = 0;
    for (int page = 0; page < 8; ++page)
    {
        const auto resp = m_callbacks.getNotifications(cursor);
        const bool connected = resp.GetNamedBoolean(L"listenerConnected", false);
        const uint64_t latestSeq = static_cast<uint64_t>(resp.GetNamedNumber(L"latestSeq", 0));
        const bool hasMore = resp.GetNamedBoolean(L"hasMore", false);

        if (!resp.HasKey(L"events"))
        {
            std::lock_guard lk(m_notifMutex);
            m_listenerConnected = connected;
            break;
        }

        const auto arr = resp.GetNamedArray(L"events");
        for (uint32_t i = 0; i < arr.Size(); ++i)
        {
            const auto ev = arr.GetObjectAt(i);
            const uint64_t seq = static_cast<uint64_t>(ev.GetNamedNumber(L"seq", 0));
            const std::string action = ToUtf8(ev.GetNamedString(L"action", L"").c_str());
            const std::string key = ToUtf8(ev.GetNamedString(L"key", L"").c_str());
            const std::string pkg = ToUtf8(ev.GetNamedString(L"packageName", L"").c_str());
            const std::wstring appLabel = ev.GetNamedString(L"appLabel", winrt::to_hstring(pkg)).c_str();
            const std::wstring title = ev.GetNamedString(L"title", L"").c_str();
            const std::wstring text = ev.GetNamedString(L"text", L"").c_str();

            if (seq > cursor)
            {
                cursor = seq;
            }
            if (key.empty() || pkg.empty())
            {
                continue;
            }

            const std::wstring tagHex = HashHex16(key);
            const std::wstring groupHex = HashHex16(pkg);
            const std::string launchUriUtf8 = "wsa-toast://activate?pipe="
                + PercentEncode(ToUtf8(m_options.daemonPipePath))
                + "&pkg=" + PercentEncode(pkg)
                + "&key=" + PercentEncode(key);
            const std::wstring launchUri = Widen(launchUriUtf8);

            MirroredNotificationRecord rec;
            rec.seq = seq;
            rec.action = action;
            rec.key = key;
            rec.packageName = pkg;
            rec.appLabel = appLabel;
            rec.title = title;
            rec.text = text;
            rec.tag = tagHex;
            rec.group = groupHex;
            rec.launchUri = launchUri;

            if (action == "posted")
            {
                std::filesystem::path pngLogo;
                {
                    std::lock_guard slk(m_shortcutMutex);
                    EnsureAppIconCachedLocked(pkg, "", 0, false, &pngLogo);
                }

                if (m_options.enableToasts)
                {
                    try
                    {
                        const std::wstring headerLine = title.empty()
                            ? appLabel
                            : (appLabel + L" \x2014 " + title);
                        std::wostringstream xml;
                        xml << L"<toast activationType=\"protocol\" launch=\""
                            << XmlEscape(launchUri) << L"\"><visual><binding template=\"ToastGeneric\">";
                        if (!pngLogo.empty() && std::filesystem::is_regular_file(pngLogo))
                        {
                            std::wstring fileUri = L"file:///" + pngLogo.generic_wstring();
                            xml << L"<image placement=\"appLogoOverride\" src=\""
                                << XmlEscape(fileUri) << L"\"/>";
                        }
                        xml << L"<text>" << XmlEscape(headerLine) << L"</text>";
                        if (!text.empty())
                        {
                            xml << L"<text>" << XmlEscape(text) << L"</text>";
                        }
                        xml << L"</binding></visual></toast>";

                        XmlDocument doc;
                        doc.LoadXml(xml.str());
                        ToastNotification toast(doc);
                        toast.Tag(tagHex);
                        toast.Group(groupHex);
                        toast.Dismissed([this, key](
                                            ToastNotification const&,
                                            ToastDismissedEventArgs const& args) {
                            if (args.Reason() == ToastDismissalReason::UserCanceled
                                && m_callbacks.notificationAction)
                            {
                                std::thread([cb = m_callbacks.notificationAction, key] {
                                    try
                                    {
                                        cb("dismiss", key, 0);
                                    }
                                    catch (...)
                                    {
                                    }
                                }).detach();
                            }
                        });

                        for (int attempt = 0; attempt < 3; ++attempt)
                        {
                            try
                            {
                                if (wsa::pkg::IsRunningPackaged())
                                {
                                    ToastNotificationManager::CreateToastNotifier().Show(toast);
                                }
                                else
                                {
                                    ToastNotificationManager::CreateToastNotifier(kSubsystemAumid)
                                        .Show(toast);
                                }
                                rec.toastPosted = true;
                                rec.toastError.clear();
                                break;
                            }
                            catch (const winrt::hresult_error& he)
                            {
                                if (static_cast<uint32_t>(he.code()) == 0x87AF0813u && attempt < 2)
                                {
                                    std::this_thread::sleep_for(std::chrono::milliseconds(180));
                                    continue;
                                }
                                throw;
                            }
                        }
                    }
                    catch (const winrt::hresult_error& he)
                    {
                        std::ostringstream oss;
                        oss << "Toast Show hr=0x" << std::hex << static_cast<uint32_t>(he.code())
                            << ": " << ToUtf8(he.message().c_str());
                        rec.toastError = oss.str();
                    }
                    catch (const std::exception& e)
                    {
                        rec.toastError = e.what();
                    }
                }

                std::lock_guard lk(m_notifMutex);
                m_keyToPackage[key] = pkg;
                if (rec.toastPosted)
                {
                    ++m_toastsShown;
                    m_lastToastError.clear();
                }
                else if (!rec.toastError.empty())
                {
                    m_lastToastError = rec.toastError;
                }
                while (m_recentNotifications.size() >= 32)
                {
                    m_recentNotifications.pop_front();
                }
                m_recentNotifications.push_back(std::move(rec));
            }
            else if (action == "removed")
            {
                if (m_options.enableToasts)
                {
                    try
                    {
                        if (wsa::pkg::IsRunningPackaged())
                        {
                            ToastNotificationManager::History().Remove(tagHex, groupHex);
                        }
                        else
                        {
                            ToastNotificationManager::History().Remove(
                                tagHex, groupHex, kSubsystemAumid);
                        }
                        rec.toastPosted = true;
                    }
                    catch (...)
                    {
                    }
                }
                std::lock_guard lk(m_notifMutex);
                m_keyToPackage.erase(key);
                ++m_toastsRemoved;
                while (m_recentNotifications.size() >= 32)
                {
                    m_recentNotifications.pop_front();
                }
                m_recentNotifications.push_back(std::move(rec));
            }
            ++processed;
        }

        {
            std::lock_guard lk(m_notifMutex);
            m_listenerConnected = connected;
            if (cursor > m_lastNotifSeq)
            {
                m_lastNotifSeq = cursor;
            }
            else if (latestSeq < m_lastNotifSeq && arr.Size() == 0)
            {
                m_lastNotifSeq = latestSeq;
            }
        }

        if (!hasMore || arr.Size() == 0)
        {
            break;
        }
    }

    auto out = GetNotificationsStatusJson();
    out.SetNamedValue(L"processedEvents", JsonValue::CreateNumberValue(processed));
    return out;
}

std::string DesktopIntegration::LookupPackageForNotificationKey(std::string_view key) const
{
    std::lock_guard lk(m_notifMutex);
    const auto it = m_keyToPackage.find(std::string(key));
    if (it != m_keyToPackage.end())
    {
        return it->second;
    }
    for (auto rit = m_recentNotifications.rbegin(); rit != m_recentNotifications.rend(); ++rit)
    {
        if (rit->key == key && !rit->packageName.empty())
        {
            return rit->packageName;
        }
    }
    return {};
}

JsonObject DesktopIntegration::DismissNotification(
    std::string_view key, std::string_view packageNameHint)
{
    std::string pkg(packageNameHint);
    if (pkg.empty())
    {
        pkg = LookupPackageForNotificationKey(key);
    }
    if (m_options.enableToasts && !pkg.empty())
    {
        try
        {
            if (wsa::pkg::IsRunningPackaged())
            {
                ToastNotificationManager::History().Remove(HashHex16(key), HashHex16(pkg));
            }
            else
            {
                ToastNotificationManager::History().Remove(
                    HashHex16(key), HashHex16(pkg), kSubsystemAumid);
            }
        }
        catch (...)
        {
        }
    }
    if (m_callbacks.notificationAction)
    {
        auto resp = m_callbacks.notificationAction("dismiss", key, 0);
        resp.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(true));
        return resp;
    }
    JsonObject out;
    out.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(false));
    out.SetNamedValue(L"error", JsonValue::CreateStringValue(L"notificationAction unavailable"));
    return out;
}

void DesktopIntegration::RecordToastActivation(std::string_view key, std::string_view packageName)
{
    std::lock_guard lk(m_notifMutex);
    ++m_activationsHandled;
    m_keyToPackage.erase(std::string(key));
    if (m_options.enableToasts && !packageName.empty())
    {
        try
        {
            if (wsa::pkg::IsRunningPackaged())
            {
                ToastNotificationManager::History().Remove(
                    HashHex16(key), HashHex16(packageName));
            }
            else
            {
                ToastNotificationManager::History().Remove(
                    HashHex16(key), HashHex16(packageName), kSubsystemAumid);
            }
        }
        catch (...)
        {
        }
    }
}

JsonObject DesktopIntegration::GetDesktopStatusJson() const
{
    JsonObject out;
    out.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(true));
    out.SetNamedValue(L"aumid", JsonValue::CreateStringValue(kSubsystemAumid));
    out.SetNamedValue(
        L"shortcutsDir",
        JsonValue::CreateStringValue(winrt::hstring(m_options.shortcutsDir.wstring())));
    out.SetNamedValue(
        L"iconCacheDir",
        JsonValue::CreateStringValue(winrt::hstring(m_options.iconCacheDir.wstring())));
    out.SetNamedValue(
        L"ctlExePath",
        JsonValue::CreateStringValue(winrt::hstring(m_options.ctlExePath.wstring())));

    const auto apkOpenCmd = QueryHkcuStringValue(
        L"Software\\Classes\\" + std::wstring(kApkProgId) + L"\\shell\\open\\command", nullptr);
    const auto toastOpenCmd = QueryHkcuStringValue(
        L"Software\\Classes\\" + std::wstring(kToastScheme) + L"\\shell\\open\\command", nullptr);
    out.SetNamedValue(L"apkOpenCommand", JsonValue::CreateStringValue(apkOpenCmd));
    out.SetNamedValue(L"toastOpenCommand", JsonValue::CreateStringValue(toastOpenCmd));
    out.SetNamedValue(
        L"associationsRegistered",
        JsonValue::CreateBooleanValue(!apkOpenCmd.empty() && !toastOpenCmd.empty()));

    JsonArray arr;
    {
        std::lock_guard lk(m_shortcutMutex);
        out.SetNamedValue(
            L"shortcutSyncCount",
            JsonValue::CreateNumberValue(static_cast<double>(m_shortcutSyncCount)));
        out.SetNamedValue(
            L"lastShortcutError",
            JsonValue::CreateStringValue(winrt::to_hstring(m_lastShortcutError)));
        for (const auto& [pkg, ts] : m_shortcuts)
        {
            JsonObject s;
            s.SetNamedValue(
                L"packageName", JsonValue::CreateStringValue(winrt::to_hstring(ts.packageName)));
            s.SetNamedValue(
                L"activity", JsonValue::CreateStringValue(winrt::to_hstring(ts.activity)));
            s.SetNamedValue(L"label", JsonValue::CreateStringValue(ts.label));
            s.SetNamedValue(
                L"versionCode", JsonValue::CreateNumberValue(static_cast<double>(ts.versionCode)));
            s.SetNamedValue(L"isSystem", JsonValue::CreateBooleanValue(ts.isSystem));
            s.SetNamedValue(
                L"shortcutPath",
                JsonValue::CreateStringValue(winrt::hstring(ts.lnkPath.wstring())));
            s.SetNamedValue(
                L"shortcutExists",
                JsonValue::CreateBooleanValue(std::filesystem::is_regular_file(ts.lnkPath)));
            s.SetNamedValue(
                L"iconIcoPath",
                JsonValue::CreateStringValue(winrt::hstring(ts.icoPath.wstring())));
            s.SetNamedValue(
                L"iconPngPath",
                JsonValue::CreateStringValue(winrt::hstring(ts.pngPath.wstring())));
            s.SetNamedValue(
                L"iconExists",
                JsonValue::CreateBooleanValue(std::filesystem::is_regular_file(ts.icoPath)));
            arr.Append(s);
        }
    }
    out.SetNamedValue(L"shortcuts", arr);
    return out;
}

JsonObject DesktopIntegration::GetNotificationsStatusJson() const
{
    JsonObject out;
    out.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(true));
    out.SetNamedValue(L"aumid", JsonValue::CreateStringValue(kSubsystemAumid));

    std::lock_guard lk(m_notifMutex);
    out.SetNamedValue(
        L"listenerConnected", JsonValue::CreateBooleanValue(m_listenerConnected));
    out.SetNamedValue(
        L"lastSeq", JsonValue::CreateNumberValue(static_cast<double>(m_lastNotifSeq)));
    out.SetNamedValue(
        L"toastsShown", JsonValue::CreateNumberValue(static_cast<double>(m_toastsShown)));
    out.SetNamedValue(
        L"toastsRemoved", JsonValue::CreateNumberValue(static_cast<double>(m_toastsRemoved)));
    out.SetNamedValue(
        L"activationsHandled",
        JsonValue::CreateNumberValue(static_cast<double>(m_activationsHandled)));
    out.SetNamedValue(
        L"lastToastError", JsonValue::CreateStringValue(winrt::to_hstring(m_lastToastError)));

    JsonArray arr;
    for (const auto& r : m_recentNotifications)
    {
        JsonObject o;
        o.SetNamedValue(L"seq", JsonValue::CreateNumberValue(static_cast<double>(r.seq)));
        o.SetNamedValue(L"action", JsonValue::CreateStringValue(winrt::to_hstring(r.action)));
        o.SetNamedValue(L"key", JsonValue::CreateStringValue(winrt::to_hstring(r.key)));
        o.SetNamedValue(
            L"packageName", JsonValue::CreateStringValue(winrt::to_hstring(r.packageName)));
        o.SetNamedValue(L"appLabel", JsonValue::CreateStringValue(r.appLabel));
        o.SetNamedValue(L"title", JsonValue::CreateStringValue(r.title));
        o.SetNamedValue(L"text", JsonValue::CreateStringValue(r.text));
        o.SetNamedValue(L"tag", JsonValue::CreateStringValue(r.tag));
        o.SetNamedValue(L"group", JsonValue::CreateStringValue(r.group));
        o.SetNamedValue(L"launchUri", JsonValue::CreateStringValue(r.launchUri));
        o.SetNamedValue(L"toastPosted", JsonValue::CreateBooleanValue(r.toastPosted));
        o.SetNamedValue(
            L"toastError", JsonValue::CreateStringValue(winrt::to_hstring(r.toastError)));
        arr.Append(o);
    }
    out.SetNamedValue(L"recent", arr);
    return out;
}
