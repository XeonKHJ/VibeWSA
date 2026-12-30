#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winrt/Windows.Data.Json.h>

/**
 * Bidirectional scoped directory synchronizer (Protocol v1.9):
 *   Windows: %USERPROFILE%\Downloads\WSA (or --shared-dir override)
 *   Android: /storage/emulated/0/Download/WindowsShared (also exposed via WsaSharedDocumentsProvider)
 *
 * Strictly forbids symlinks/reparse points, path traversal, and access outside the dedicated folder.
 */
class SharedFolderSync
{
public:
    struct Callbacks
    {
        std::function<winrt::Windows::Data::Json::JsonObject(std::string_view afterPath)> listGuest;
        std::function<winrt::Windows::Data::Json::JsonObject(
            std::string_view relPath, uint64_t mtimeMs)> putGuestDir;
        std::function<winrt::Windows::Data::Json::JsonObject(
            std::string_view relPath,
            const std::filesystem::path& hostPath,
            uint64_t mtimeMs)> putGuestFile;
        std::function<void(
            std::string_view relPath,
            const std::filesystem::path& destTempPath,
            uint64_t* totalSizeOut,
            uint64_t* guestMtimeMsOut)> getGuestFile;
        std::function<winrt::Windows::Data::Json::JsonObject(std::string_view relPath)> deleteGuest;
        std::function<bool()> isIdleReclaimed;
    };

    SharedFolderSync(std::filesystem::path hostRootDir, Callbacks callbacks);
    ~SharedFolderSync();

    static std::filesystem::path DefaultHostSharedDir();

    void Start();
    void Stop();

    /** Runs an immediate bidirectional reconciliation pass and returns full status JSON. */
    winrt::Windows::Data::Json::JsonObject SyncNow();
    winrt::Windows::Data::Json::JsonObject GetStatusJson();

    const std::filesystem::path& HostRootDir() const noexcept { return m_hostRoot; }

private:
    struct LocalEntry
    {
        std::string relPath;
        std::filesystem::path fullPath;
        bool isDir = false;
        uint64_t size = 0;
        uint64_t mtimeMs = 0;
    };

    struct GuestEntry
    {
        std::string relPath;
        bool isDir = false;
        uint64_t size = 0;
        uint64_t mtimeMs = 0;
    };

    struct SyncBaseline
    {
        bool isDir = false;
        std::string hostRelPath;
        std::string guestRelPath;
        uint64_t hostSize = 0;
        uint64_t hostMtimeMs = 0;
        uint64_t guestSize = 0;
        uint64_t guestMtimeMs = 0;
    };

    std::filesystem::path m_hostRoot;
    std::filesystem::path m_canonicalRoot;
    Callbacks m_cb;

    std::atomic<bool> m_running{false};
    HANDLE m_stopEvent = nullptr;
    std::thread m_worker;

    mutable std::mutex m_syncMutex;
    bool m_initialMergeComplete = false;
    bool m_guestStorageReady = false;
    std::string m_guestRootPath = "/storage/emulated/0/Download/WindowsShared";
    std::map<std::string, SyncBaseline> m_baseline;

    uint64_t m_pushedFiles = 0;
    uint64_t m_pushedDirs = 0;
    uint64_t m_pulledFiles = 0;
    uint64_t m_pulledDirs = 0;
    uint64_t m_deletedOnGuest = 0;
    uint64_t m_deletedOnHost = 0;
    uint64_t m_skippedUnsafe = 0;
    std::string m_lastError;

    void WorkerLoop();
    void EnsureHostRootSafe();
    void ScanHostTree(std::map<std::string, LocalEntry>& outEntries);
    void ScanHostDirRecursive(
        const std::filesystem::path& dir,
        const std::string& prefix,
        size_t depth,
        std::map<std::string, LocalEntry>& outEntries);
    void ReconcileLocked();
    winrt::Windows::Data::Json::JsonObject BuildStatusJsonLocked() const;

    std::filesystem::path ResolveSafeHostTarget(std::string_view relPath) const;
    static std::string FoldRelPathKey(std::string_view relPath);
    static bool IsValidSegment(std::string_view seg);
    static bool IsValidRelPath(std::string_view relPath);
    static bool HasReparsePoint(const std::filesystem::path& p);
    static uint64_t FileTimeToUnixMs(const FILETIME& ft);
    static FILETIME UnixMsToFileTime(uint64_t ms);
    static bool QueryHostFileMeta(
        const std::filesystem::path& p, bool& outIsDir, uint64_t& outSize, uint64_t& outMtimeMs);
    static void SetHostFileMtime(const std::filesystem::path& p, uint64_t mtimeMs, bool isDir);
};
