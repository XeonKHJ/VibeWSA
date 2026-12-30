#include "SharedFolderSync.h"
#include "../core/BridgeProtocol.h"
#include "../core/TextUtil.h"

#include <shlobj.h>
#include <winrt/Windows.Foundation.Collections.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <iostream>
#include <set>
#include <vector>

using winrt::Windows::Data::Json::JsonArray;
using winrt::Windows::Data::Json::JsonObject;
using winrt::Windows::Data::Json::JsonValue;

namespace
{
constexpr size_t kMaxRelPathLen = 512;
constexpr size_t kMaxSegLen = 128;
constexpr size_t kMaxDepth = 16;
constexpr uint64_t kEpochDiff100Ns = 116444736000000000ULL;

bool IsIgnoredSystemFile(std::string_view segLower)
{
    return segLower == "desktop.ini" || segLower == "thumbs.db" || segLower == ".ds_store";
}

bool IsReservedWin32DeviceStem(std::string_view stemUpper)
{
    static const std::set<std::string> kReserved = {
        "CON",  "PRN",  "AUX",  "NUL",  "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7",
        "COM8", "COM9", "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9"};
    return kReserved.find(std::string(stemUpper)) != kReserved.end();
}

bool TimestampsMatch(uint64_t a, uint64_t b)
{
    return (a >= b ? (a - b) : (b - a)) <= 2000ULL;
}
}  // namespace

SharedFolderSync::SharedFolderSync(std::filesystem::path hostRootDir, Callbacks callbacks)
    : m_hostRoot(std::move(hostRootDir)), m_cb(std::move(callbacks))
{
    EnsureHostRootSafe();
}

SharedFolderSync::~SharedFolderSync()
{
    Stop();
}

std::filesystem::path SharedFolderSync::DefaultHostSharedDir()
{
    PWSTR downloadsPath = nullptr;
    if (SUCCEEDED(::SHGetKnownFolderPath(FOLDERID_Downloads, KF_FLAG_CREATE, nullptr, &downloadsPath))
        && downloadsPath)
    {
        std::filesystem::path p(downloadsPath);
        ::CoTaskMemFree(downloadsPath);
        return p / L"WSA";
    }
    wchar_t userProfile[MAX_PATH]{};
    const DWORD n = ::GetEnvironmentVariableW(
        L"USERPROFILE", userProfile, static_cast<DWORD>(std::size(userProfile)));
    if (n > 0 && n < std::size(userProfile))
    {
        return std::filesystem::path(userProfile) / L"Downloads" / L"WSA";
    }
    return std::filesystem::current_path() / L"WsaShared";
}

void SharedFolderSync::EnsureHostRootSafe()
{
    std::error_code ec;
    if (!std::filesystem::exists(m_hostRoot, ec))
    {
        std::filesystem::create_directories(m_hostRoot, ec);
    }
    if (HasReparsePoint(m_hostRoot))
    {
        throw std::runtime_error(
            "refusing to use reparse point / symlink as shared folder: " + m_hostRoot.string());
    }
    m_canonicalRoot = std::filesystem::weakly_canonical(m_hostRoot, ec);
    if (ec || m_canonicalRoot.empty())
    {
        throw std::runtime_error(
            "cannot canonicalize shared folder root: " + m_hostRoot.string());
    }
}

void SharedFolderSync::Start()
{
    if (m_running.exchange(true, std::memory_order_acq_rel))
    {
        return;
    }
    m_stopEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    m_worker = std::thread([this] {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        WorkerLoop();
        winrt::uninit_apartment();
    });
}

void SharedFolderSync::Stop()
{
    if (!m_running.exchange(false, std::memory_order_acq_rel))
    {
        return;
    }
    if (m_stopEvent)
    {
        ::SetEvent(m_stopEvent);
    }
    if (m_worker.joinable())
    {
        m_worker.join();
    }
    if (m_stopEvent)
    {
        ::CloseHandle(m_stopEvent);
        m_stopEvent = nullptr;
    }
}

void SharedFolderSync::WorkerLoop()
{
    {
        std::lock_guard lk(m_syncMutex);
        ReconcileLocked();
    }

    HANDLE changeHandle = ::FindFirstChangeNotificationW(
        m_canonicalRoot.c_str(),
        TRUE,
        FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME
            | FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE);

    while (m_running.load(std::memory_order_acquire))
    {
        DWORD waitRes = WAIT_TIMEOUT;
        if (changeHandle != INVALID_HANDLE_VALUE && changeHandle != nullptr)
        {
            HANDLE handles[2] = {m_stopEvent, changeHandle};
            waitRes = ::WaitForMultipleObjects(2, handles, FALSE, 2000);
        }
        else
        {
            waitRes = ::WaitForSingleObject(m_stopEvent, 2000);
        }

        if (!m_running.load(std::memory_order_acquire) || waitRes == WAIT_OBJECT_0)
        {
            break;
        }

        const bool hostChanged = (waitRes == WAIT_OBJECT_0 + 1);
        if (hostChanged)
        {
            ::FindNextChangeNotification(changeHandle);
            // Brief debounce so multi-step Win32 file saves settle cleanly
            if (::WaitForSingleObject(m_stopEvent, 200) == WAIT_OBJECT_0)
            {
                break;
            }
            while (::WaitForSingleObject(changeHandle, 0) == WAIT_OBJECT_0)
            {
                ::FindNextChangeNotification(changeHandle);
            }
        }
        else if (m_cb.isIdleReclaimed && m_cb.isIdleReclaimed())
        {
            continue;
        }

        std::lock_guard lk(m_syncMutex);
        ReconcileLocked();
    }

    if (changeHandle != INVALID_HANDLE_VALUE && changeHandle != nullptr)
    {
        ::FindCloseChangeNotification(changeHandle);
    }
}

JsonObject SharedFolderSync::SyncNow()
{
    std::lock_guard lk(m_syncMutex);
    ReconcileLocked();
    return BuildStatusJsonLocked();
}

JsonObject SharedFolderSync::GetStatusJson()
{
    std::lock_guard lk(m_syncMutex);
    return BuildStatusJsonLocked();
}

JsonObject SharedFolderSync::BuildStatusJsonLocked() const
{
    JsonObject obj;
    obj.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(m_lastError.empty()));
    obj.SetNamedValue(L"running", JsonValue::CreateBooleanValue(m_running.load()));
    obj.SetNamedValue(
        L"hostRoot", JsonValue::CreateStringValue(winrt::hstring(m_canonicalRoot.wstring())));
    obj.SetNamedValue(
        L"guestRoot", JsonValue::CreateStringValue(winrt::to_hstring(m_guestRootPath)));
    obj.SetNamedValue(
        L"guestStorageReady", JsonValue::CreateBooleanValue(m_guestStorageReady));
    obj.SetNamedValue(
        L"syncedEntryCount",
        JsonValue::CreateNumberValue(static_cast<double>(m_baseline.size())));
    obj.SetNamedValue(
        L"pushedFiles", JsonValue::CreateNumberValue(static_cast<double>(m_pushedFiles)));
    obj.SetNamedValue(
        L"pushedDirs", JsonValue::CreateNumberValue(static_cast<double>(m_pushedDirs)));
    obj.SetNamedValue(
        L"pulledFiles", JsonValue::CreateNumberValue(static_cast<double>(m_pulledFiles)));
    obj.SetNamedValue(
        L"pulledDirs", JsonValue::CreateNumberValue(static_cast<double>(m_pulledDirs)));
    obj.SetNamedValue(
        L"deletedOnGuest", JsonValue::CreateNumberValue(static_cast<double>(m_deletedOnGuest)));
    obj.SetNamedValue(
        L"deletedOnHost", JsonValue::CreateNumberValue(static_cast<double>(m_deletedOnHost)));
    obj.SetNamedValue(
        L"skippedUnsafe", JsonValue::CreateNumberValue(static_cast<double>(m_skippedUnsafe)));
    if (!m_lastError.empty())
    {
        obj.SetNamedValue(
            L"error", JsonValue::CreateStringValue(winrt::to_hstring(m_lastError)));
    }
    return obj;
}

std::string SharedFolderSync::FoldRelPathKey(std::string_view relPath)
{
    if (relPath.empty())
    {
        return {};
    }
    const std::wstring wide = Widen(relPath);
    if (wide.empty())
    {
        return {};
    }
    const int needed = ::LCMapStringEx(
        LOCALE_NAME_INVARIANT,
        LCMAP_LOWERCASE,
        wide.data(),
        static_cast<int>(wide.size()),
        nullptr,
        0,
        nullptr,
        nullptr,
        0);
    if (needed <= 0)
    {
        std::string fallback(relPath);
        std::transform(fallback.begin(), fallback.end(), fallback.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        return fallback;
    }
    std::wstring folded(static_cast<size_t>(needed), L'\0');
    ::LCMapStringEx(
        LOCALE_NAME_INVARIANT,
        LCMAP_LOWERCASE,
        wide.data(),
        static_cast<int>(wide.size()),
        folded.data(),
        needed,
        nullptr,
        nullptr,
        0);
    return ToUtf8(folded);
}

void SharedFolderSync::ReconcileLocked()
{
    try
    {
        EnsureHostRootSafe();

        std::map<std::string, GuestEntry> guestMap;
        std::string cursor;
        bool listingComplete = true;
        for (size_t page = 0; page < 256; ++page)
        {
            const auto guestListResp = m_cb.listGuest(cursor);
            if (page == 0)
            {
                m_guestRootPath = ToUtf8(
                    guestListResp
                        .GetNamedString(
                            L"guestRoot", L"/storage/emulated/0/Download/WindowsShared")
                        .c_str());
                m_guestStorageReady = guestListResp.GetNamedBoolean(L"storageReady", false);
                if (!m_guestStorageReady)
                {
                    m_lastError.clear();
                    return;
                }
            }
            if (guestListResp.HasKey(L"entries"))
            {
                const auto arr = guestListResp.GetNamedArray(L"entries");
                for (uint32_t i = 0; i < arr.Size(); ++i)
                {
                    const auto item = arr.GetObjectAt(i);
                    GuestEntry ge;
                    ge.relPath = ToUtf8(item.GetNamedString(L"path", L"").c_str());
                    if (!IsValidRelPath(ge.relPath))
                    {
                        ++m_skippedUnsafe;
                        continue;
                    }
                    ge.isDir = item.GetNamedBoolean(L"isDir", false);
                    ge.size = static_cast<uint64_t>(item.GetNamedNumber(L"size", 0));
                    ge.mtimeMs = static_cast<uint64_t>(item.GetNamedNumber(L"mtimeMs", 0));
                    guestMap[FoldRelPathKey(ge.relPath)] = std::move(ge);
                }
            }
            const bool truncated = guestListResp.GetNamedBoolean(L"truncated", false);
            if (!truncated)
            {
                break;
            }
            const std::string nextCursor =
                ToUtf8(guestListResp.GetNamedString(L"nextAfterPath", L"").c_str());
            if (nextCursor.empty() || nextCursor <= cursor)
            {
                listingComplete = false;
                break;
            }
            cursor = nextCursor;
            if (page == 255)
            {
                listingComplete = false;
            }
        }

        std::map<std::string, LocalEntry> hostMap;
        ScanHostTree(hostMap);

        std::set<std::string> keySet;
        for (const auto& [k, _] : hostMap) keySet.insert(k);
        for (const auto& [k, _] : guestMap) keySet.insert(k);
        for (const auto& [k, _] : m_baseline) keySet.insert(k);

        // Process parents before children deterministically by directory depth
        std::vector<std::string> allKeys(keySet.begin(), keySet.end());
        std::sort(allKeys.begin(), allKeys.end(), [](const std::string& a, const std::string& b) {
            const auto da = std::count(a.begin(), a.end(), '/');
            const auto db = std::count(b.begin(), b.end(), '/');
            return da != db ? (da < db) : (a < b);
        });

        auto pushHostEntry = [&](const std::string& key, const LocalEntry& le) {
            if (le.isDir)
            {
                const auto r = m_cb.putGuestDir(le.relPath, le.mtimeMs);
                const uint64_t gMtime =
                    static_cast<uint64_t>(r.GetNamedNumber(L"mtimeMs", static_cast<double>(le.mtimeMs)));
                m_baseline[key] =
                    SyncBaseline{true, le.relPath, le.relPath, 0, le.mtimeMs, 0, gMtime};
                ++m_pushedDirs;
            }
            else
            {
                HANDLE hCheck = ::CreateFileW(
                    le.fullPath.c_str(),
                    GENERIC_READ,
                    FILE_SHARE_READ,
                    nullptr,
                    OPEN_EXISTING,
                    FILE_ATTRIBUTE_NORMAL,
                    nullptr);
                if (hCheck == INVALID_HANDLE_VALUE)
                {
                    return;
                }
                ::CloseHandle(hCheck);

                const auto r = m_cb.putGuestFile(le.relPath, le.fullPath, le.mtimeMs);
                const uint64_t gMtime =
                    static_cast<uint64_t>(r.GetNamedNumber(L"mtimeMs", static_cast<double>(le.mtimeMs)));
                m_baseline[key] = SyncBaseline{
                    false, le.relPath, le.relPath, le.size, le.mtimeMs, le.size, gMtime};
                ++m_pushedFiles;
            }
        };

        auto pullGuestEntry = [&](const std::string& key, const GuestEntry& ge) {
            const auto destPath = ResolveSafeHostTarget(ge.relPath);
            std::error_code ec;
            if (ge.isDir)
            {
                std::filesystem::create_directories(destPath, ec);
                if (HasReparsePoint(destPath))
                {
                    throw std::runtime_error("reparse point detected at " + ge.relPath);
                }
                SetHostFileMtime(destPath, ge.mtimeMs, true);
                bool isDir = true;
                uint64_t hSize = 0;
                uint64_t hMtime = ge.mtimeMs;
                QueryHostFileMeta(destPath, isDir, hSize, hMtime);
                m_baseline[key] =
                    SyncBaseline{true, ge.relPath, ge.relPath, 0, hMtime, 0, ge.mtimeMs};
                ++m_pulledDirs;
            }
            else
            {
                const auto parentDir = destPath.parent_path();
                if (!std::filesystem::exists(parentDir, ec))
                {
                    std::filesystem::create_directories(parentDir, ec);
                }
                if (HasReparsePoint(parentDir) || HasReparsePoint(destPath))
                {
                    throw std::runtime_error("reparse point detected pulling " + ge.relPath);
                }
                const auto tmpName = L".wsa_tmp_pull_"
                    + std::to_wstring(::GetTickCount64()) + L"_"
                    + destPath.filename().wstring();
                const auto tmpPath = parentDir / tmpName;

                uint64_t actualTotal = 0;
                uint64_t actualGuestMtime = ge.mtimeMs;
                try
                {
                    m_cb.getGuestFile(ge.relPath, tmpPath, &actualTotal, &actualGuestMtime);
                    if (actualGuestMtime > 0)
                    {
                        SetHostFileMtime(tmpPath, actualGuestMtime, false);
                    }
                    // On NTFS, deleting an existing case-variant file right before atomic MoveFileExW
                    // ensures NTFS adopts the new filename casing when only letter case changed.
                    if (std::filesystem::exists(destPath, ec)
                        && !std::filesystem::is_directory(destPath, ec))
                    {
                        WIN32_FIND_DATAW fdExisting{};
                        HANDLE hEx = ::FindFirstFileW(destPath.c_str(), &fdExisting);
                        if (hEx != INVALID_HANDLE_VALUE)
                        {
                            ::FindClose(hEx);
                            if (destPath.filename().wstring() != fdExisting.cFileName)
                            {
                                ::DeleteFileW(destPath.c_str());
                            }
                        }
                    }
                    if (!::MoveFileExW(
                            tmpPath.c_str(),
                            destPath.c_str(),
                            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
                    {
                        throw std::runtime_error(
                            "MoveFileExW failed err=" + std::to_string(::GetLastError()));
                    }
                }
                catch (...)
                {
                    std::filesystem::remove(tmpPath, ec);
                    throw;
                }

                bool isDir = false;
                uint64_t hSize = actualTotal;
                uint64_t hMtime = actualGuestMtime;
                QueryHostFileMeta(destPath, isDir, hSize, hMtime);
                m_baseline[key] = SyncBaseline{
                    false, ge.relPath, ge.relPath, hSize, hMtime, actualTotal, actualGuestMtime};
                ++m_pulledFiles;
            }
        };

        auto renameHostLeafCaseOnly = [&](const LocalEntry& h, const std::string& desiredRelPath) -> bool {
            const auto destPath = ResolveSafeHostTarget(desiredRelPath);
            if (h.fullPath.parent_path() != destPath.parent_path())
            {
                return false;
            }
            if (h.fullPath.filename().wstring() == destPath.filename().wstring())
            {
                return true;
            }
            const auto stagePath = h.fullPath.parent_path()
                / (L".wsa_tmp_case_" + std::to_wstring(::GetTickCount64()) + L"_"
                   + destPath.filename().wstring());
            if (!::MoveFileExW(h.fullPath.c_str(), stagePath.c_str(), 0))
            {
                return false;
            }
            if (!::MoveFileExW(stagePath.c_str(), destPath.c_str(), 0))
            {
                ::MoveFileExW(stagePath.c_str(), h.fullPath.c_str(), 0);
                return false;
            }
            return true;
        };

        // Pass 1: handle creates, updates, and case-only renames without ever queueing self-deletions!
        struct PendingDelete
        {
            std::string foldedKey;
            std::string targetRelPath;
        };
        std::vector<PendingDelete> deleteOnGuestQueue;
        std::vector<PendingDelete> deleteOnHostQueue;

        for (const auto& key : allKeys)
        {
            const auto hIt = hostMap.find(key);
            const auto gIt = guestMap.find(key);
            const auto bIt = m_baseline.find(key);
            const bool inHost = (hIt != hostMap.end());
            const bool inGuest = (gIt != guestMap.end());
            const bool inBase = (bIt != m_baseline.end());

            if (inHost && inGuest)
            {
                const auto& h = hIt->second;
                const auto& g = gIt->second;
                if (h.isDir != g.isDir)
                {
                    m_cb.deleteGuest(g.relPath);
                    pushHostEntry(key, h);
                    continue;
                }
                if (h.isDir)
                {
                    if (inBase && h.relPath != bIt->second.hostRelPath
                        && g.relPath == bIt->second.guestRelPath)
                    {
                        pushHostEntry(key, h);
                    }
                    else if (
                        inBase && g.relPath != bIt->second.guestRelPath
                        && h.relPath == bIt->second.hostRelPath)
                    {
                        renameHostLeafCaseOnly(h, g.relPath);
                        m_baseline[key] =
                            SyncBaseline{true, g.relPath, g.relPath, 0, h.mtimeMs, 0, g.mtimeMs};
                    }
                    else
                    {
                        m_baseline[key] =
                            SyncBaseline{true, h.relPath, g.relPath, 0, h.mtimeMs, 0, g.mtimeMs};
                    }
                    continue;
                }
                if (!inBase)
                {
                    if (h.size == g.size && TimestampsMatch(h.mtimeMs, g.mtimeMs))
                    {
                        if (h.relPath != g.relPath)
                        {
                            // Unify casing to host on initial merge without deleting data
                            pushHostEntry(key, h);
                        }
                        else
                        {
                            m_baseline[key] = SyncBaseline{
                                false, h.relPath, g.relPath, h.size, h.mtimeMs, g.size, g.mtimeMs};
                        }
                    }
                    else if (h.mtimeMs >= g.mtimeMs)
                    {
                        pushHostEntry(key, h);
                    }
                    else
                    {
                        pullGuestEntry(key, g);
                    }
                }
                else
                {
                    const auto& base = bIt->second;
                    const bool hostModified =
                        (h.size != base.hostSize) || !TimestampsMatch(h.mtimeMs, base.hostMtimeMs);
                    const bool guestModified =
                        (g.size != base.guestSize) || !TimestampsMatch(g.mtimeMs, base.guestMtimeMs);
                    const bool hostCaseChanged = (h.relPath != base.hostRelPath);
                    const bool guestCaseChanged = (g.relPath != base.guestRelPath);

                    if (hostModified && !guestModified)
                    {
                        pushHostEntry(key, h);
                    }
                    else if (guestModified && !hostModified)
                    {
                        pullGuestEntry(key, g);
                    }
                    else if (hostModified && guestModified)
                    {
                        if (h.mtimeMs >= g.mtimeMs)
                        {
                            pushHostEntry(key, h);
                        }
                        else
                        {
                            pullGuestEntry(key, g);
                        }
                    }
                    else if (hostCaseChanged && !guestCaseChanged)
                    {
                        // Case-only rename on Windows -> update guest dentry casing safely
                        pushHostEntry(key, h);
                    }
                    else if (guestCaseChanged && !hostCaseChanged)
                    {
                        // Case-only rename on Android -> rename NTFS leaf in-place without data loss
                        if (renameHostLeafCaseOnly(h, g.relPath))
                        {
                            m_baseline[key] = SyncBaseline{
                                false,
                                g.relPath,
                                g.relPath,
                                h.size,
                                h.mtimeMs,
                                g.size,
                                g.mtimeMs};
                        }
                        else
                        {
                            pullGuestEntry(key, g);
                        }
                    }
                }
            }
            else if (inHost && !inGuest)
            {
                if (!m_initialMergeComplete || !inBase)
                {
                    pushHostEntry(key, hIt->second);
                }
                else
                {
                    const auto& h = hIt->second;
                    const auto& base = bIt->second;
                    const bool hostModified = !h.isDir
                        && ((h.size != base.hostSize)
                            || !TimestampsMatch(h.mtimeMs, base.hostMtimeMs));
                    if (hostModified || !listingComplete)
                    {
                        if (hostModified)
                        {
                            pushHostEntry(key, h);
                        }
                    }
                    else
                    {
                        deleteOnHostQueue.push_back(PendingDelete{key, h.relPath});
                    }
                }
            }
            else if (!inHost && inGuest)
            {
                if (!m_initialMergeComplete || !inBase)
                {
                    pullGuestEntry(key, gIt->second);
                }
                else
                {
                    const auto& g = gIt->second;
                    const auto& base = bIt->second;
                    const bool guestModified = !g.isDir
                        && ((g.size != base.guestSize)
                            || !TimestampsMatch(g.mtimeMs, base.guestMtimeMs));
                    if (guestModified)
                    {
                        pullGuestEntry(key, g);
                    }
                    else
                    {
                        deleteOnGuestQueue.push_back(PendingDelete{key, g.relPath});
                    }
                }
            }
            else
            {
                if (inBase && listingComplete)
                {
                    m_baseline.erase(bIt);
                }
            }
        }

        // Pass 2: process deletions deepest-path-first so child files delete before empty dirs
        auto deepestFirst = [](const PendingDelete& a, const PendingDelete& b) {
            const auto da = std::count(a.foldedKey.begin(), a.foldedKey.end(), '/');
            const auto db = std::count(b.foldedKey.begin(), b.foldedKey.end(), '/');
            return da != db ? (da > db) : (a.foldedKey > b.foldedKey);
        };
        std::sort(deleteOnGuestQueue.begin(), deleteOnGuestQueue.end(), deepestFirst);
        for (const auto& item : deleteOnGuestQueue)
        {
            m_cb.deleteGuest(item.targetRelPath);
            m_baseline.erase(item.foldedKey);
            ++m_deletedOnGuest;
        }

        std::sort(deleteOnHostQueue.begin(), deleteOnHostQueue.end(), deepestFirst);
        for (const auto& item : deleteOnHostQueue)
        {
            const auto target = ResolveSafeHostTarget(item.targetRelPath);
            if (!HasReparsePoint(target))
            {
                std::error_code ec;
                std::filesystem::remove_all(target, ec);
                if (!ec)
                {
                    ++m_deletedOnHost;
                }
            }
            m_baseline.erase(item.foldedKey);
        }

        m_initialMergeComplete = true;
        m_lastError.clear();
    }
    catch (const std::exception& e)
    {
        m_lastError = e.what();
    }
}

void SharedFolderSync::ScanHostTree(std::map<std::string, LocalEntry>& outEntries)
{
    outEntries.clear();
    ScanHostDirRecursive(m_canonicalRoot, "", 0, outEntries);
}

void SharedFolderSync::ScanHostDirRecursive(
    const std::filesystem::path& dir,
    const std::string& prefix,
    size_t depth,
    std::map<std::string, LocalEntry>& outEntries)
{
    if (depth >= kMaxDepth)
    {
        return;
    }
    WIN32_FIND_DATAW fd{};
    const std::wstring pattern = (dir / L"*").wstring();
    HANDLE hFind = ::FindFirstFileW(pattern.c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE)
    {
        return;
    }
    auto closeFind = [&] { ::FindClose(hFind); };

    do
    {
        const std::wstring_view wname(fd.cFileName);
        if (wname == L"." || wname == L"..")
        {
            continue;
        }
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
        {
            ++m_skippedUnsafe;
            continue;
        }
        const std::string seg = ToUtf8(wname);
        if (seg.rfind(".wsa_tmp_", 0) == 0)
        {
            continue;
        }
        std::string segLower = seg;
        std::transform(segLower.begin(), segLower.end(), segLower.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        if (IsIgnoredSystemFile(segLower))
        {
            continue;
        }
        if (!IsValidSegment(seg))
        {
            ++m_skippedUnsafe;
            continue;
        }

        const std::string rel = prefix.empty() ? seg : (prefix + "/" + seg);
        if (rel.size() > kMaxRelPathLen)
        {
            ++m_skippedUnsafe;
            continue;
        }

        const std::filesystem::path childFull = dir / fd.cFileName;
        const bool isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        const uint64_t size = isDir
            ? 0ULL
            : ((static_cast<uint64_t>(fd.nFileSizeHigh) << 32)
               | static_cast<uint64_t>(fd.nFileSizeLow));
        if (!isDir && size > kMaxSharedFileSize)
        {
            ++m_skippedUnsafe;
            continue;
        }
        const uint64_t mtimeMs = FileTimeToUnixMs(fd.ftLastWriteTime);

        outEntries[FoldRelPathKey(rel)] = LocalEntry{rel, childFull, isDir, size, mtimeMs};
        if (isDir)
        {
            ScanHostDirRecursive(childFull, rel, depth + 1, outEntries);
        }
    } while (::FindNextFileW(hFind, &fd));

    closeFind();
}

std::filesystem::path SharedFolderSync::ResolveSafeHostTarget(std::string_view relPath) const
{
    if (!IsValidRelPath(relPath))
    {
        throw std::runtime_error("unsafe relative path rejected: " + std::string(relPath));
    }
    std::filesystem::path cur = m_canonicalRoot;
    size_t start = 0;
    while (start < relPath.size())
    {
        const auto slash = relPath.find('/', start);
        const auto seg =
            relPath.substr(start, slash == std::string_view::npos ? relPath.size() - start : slash - start);
        cur /= Widen(seg);
        if (HasReparsePoint(cur))
        {
            throw std::runtime_error(
                "reparse point / symlink rejected inside shared folder: " + std::string(relPath));
        }
        if (slash == std::string_view::npos)
        {
            break;
        }
        start = slash + 1;
    }

    std::error_code ec;
    const auto weakTarget = std::filesystem::weakly_canonical(cur, ec);
    if (ec)
    {
        throw std::runtime_error("cannot canonicalize target path: " + std::string(relPath));
    }
    const std::wstring rootStr = m_canonicalRoot.wstring();
    const std::wstring targetStr = weakTarget.wstring();
    std::wstring prefix = rootStr;
    if (!prefix.empty() && prefix.back() != L'\\' && prefix.back() != L'/')
    {
        prefix.push_back(L'\\');
    }
    if (targetStr.size() <= prefix.size()
        || ::_wcsnicmp(targetStr.c_str(), prefix.c_str(), prefix.size()) != 0)
    {
        throw std::runtime_error("path escapes host shared folder root: " + std::string(relPath));
    }
    return cur;
}

bool SharedFolderSync::IsValidSegment(std::string_view seg)
{
    if (seg.empty() || seg.size() > kMaxSegLen || seg == "." || seg == "..")
    {
        return false;
    }
    if (seg.rfind(".wsa_tmp_", 0) == 0 || seg.back() == '.' || seg.back() == ' ')
    {
        return false;
    }
    for (unsigned char c : seg)
    {
        if (c < 0x20 || c == '/' || c == '\\' || c == ':' || c == '*' || c == '?'
            || c == '"' || c == '<' || c == '>' || c == '|')
        {
            return false;
        }
    }
    const auto dot = seg.find('.');
    std::string stem(seg.substr(0, dot == std::string_view::npos ? seg.size() : dot));
    std::transform(stem.begin(), stem.end(), stem.begin(), [](unsigned char c) {
        return static_cast<char>(std::toupper(c));
    });
    return !IsReservedWin32DeviceStem(stem);
}

bool SharedFolderSync::IsValidRelPath(std::string_view relPath)
{
    if (relPath.empty() || relPath.size() > kMaxRelPathLen
        || relPath.front() == '/' || relPath.back() == '/'
        || relPath.find('\\') != std::string_view::npos)
    {
        return false;
    }
    size_t depth = 0;
    size_t start = 0;
    while (start <= relPath.size())
    {
        const auto slash = relPath.find('/', start);
        const auto seg = relPath.substr(
            start, slash == std::string_view::npos ? relPath.size() - start : slash - start);
        if (!IsValidSegment(seg))
        {
            return false;
        }
        ++depth;
        if (depth > kMaxDepth)
        {
            return false;
        }
        if (slash == std::string_view::npos)
        {
            break;
        }
        start = slash + 1;
    }
    return true;
}

bool SharedFolderSync::HasReparsePoint(const std::filesystem::path& p)
{
    const DWORD attrs = ::GetFileAttributesW(p.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES)
    {
        return false;
    }
    return (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

uint64_t SharedFolderSync::FileTimeToUnixMs(const FILETIME& ft)
{
    const uint64_t ticks =
        (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | static_cast<uint64_t>(ft.dwLowDateTime);
    if (ticks <= kEpochDiff100Ns)
    {
        return 0;
    }
    return (ticks - kEpochDiff100Ns) / 10000ULL;
}

FILETIME SharedFolderSync::UnixMsToFileTime(uint64_t ms)
{
    const uint64_t ticks = ms * 10000ULL + kEpochDiff100Ns;
    FILETIME ft{};
    ft.dwLowDateTime = static_cast<DWORD>(ticks & 0xffffffffULL);
    ft.dwHighDateTime = static_cast<DWORD>(ticks >> 32);
    return ft;
}

bool SharedFolderSync::QueryHostFileMeta(
    const std::filesystem::path& p, bool& outIsDir, uint64_t& outSize, uint64_t& outMtimeMs)
{
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!::GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &data))
    {
        return false;
    }
    outIsDir = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    outSize = outIsDir
        ? 0ULL
        : ((static_cast<uint64_t>(data.nFileSizeHigh) << 32)
           | static_cast<uint64_t>(data.nFileSizeLow));
    outMtimeMs = FileTimeToUnixMs(data.ftLastWriteTime);
    return true;
}

void SharedFolderSync::SetHostFileMtime(
    const std::filesystem::path& p, uint64_t mtimeMs, bool isDir)
{
    if (mtimeMs == 0)
    {
        return;
    }
    const DWORD flags = isDir ? FILE_FLAG_BACKUP_SEMANTICS : FILE_ATTRIBUTE_NORMAL;
    HANDLE h = ::CreateFileW(
        p.c_str(),
        FILE_WRITE_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        flags,
        nullptr);
    if (h != INVALID_HANDLE_VALUE)
    {
        const FILETIME ft = UnixMsToFileTime(mtimeMs);
        ::SetFileTime(h, nullptr, nullptr, &ft);
        ::CloseHandle(h);
    }
}
