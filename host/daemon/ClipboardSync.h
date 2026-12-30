#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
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
 * Bidirectional Windows <-> Android plain-text clipboard synchronizer (Protocol v1.9).
 *
 * Uses a Win32 message-only window + AddClipboardFormatListener for instant host-change events,
 * adaptive guest polling (paused during virtio-balloon idle reclaim), and sequence + content
 * echo suppression to eliminate feedback loops.
 */
class ClipboardSync
{
public:
    using GetGuestClipFn =
        std::function<winrt::Windows::Data::Json::JsonObject(uint64_t knownSeq)>;
    using SetGuestClipFn =
        std::function<winrt::Windows::Data::Json::JsonObject(std::wstring_view text)>;
    using IsIdleFn = std::function<bool()>;

    ClipboardSync(
        GetGuestClipFn getGuestClip,
        SetGuestClipFn setGuestClip,
        IsIdleFn isIdleReclaimed);
    ~ClipboardSync();

    void Start();
    void Stop();

    /** Immediately pushes Windows clipboard to guest if changed since last push. */
    winrt::Windows::Data::Json::JsonObject PushHostToGuestIfChanged(bool force = false);

    /** Immediately pulls Android clipboard to Windows if changed since knownGuestSeq. */
    winrt::Windows::Data::Json::JsonObject PullGuestToHostNow();

    /** Runs full two-way sync barrier (host->guest if Win32 seq changed, then guest->host). */
    winrt::Windows::Data::Json::JsonObject SyncNow();

    /** Sets plain-text clipboard on BOTH Windows and Android deterministically. */
    winrt::Windows::Data::Json::JsonObject SetBothSides(std::wstring_view text);

    /** Schedules an early guest->host poll (e.g. ~80 ms after Ctrl+C / Ctrl+X in Android). */
    void ScheduleFastGuestPull(uint32_t delayMs = 80);

    winrt::Windows::Data::Json::JsonObject GetStatusJson();

private:
    static constexpr size_t kMaxClipboardChars = 16384;
    static constexpr size_t kMaxClipboardUtf8Bytes = 32768;

    GetGuestClipFn m_getGuestClip;
    SetGuestClipFn m_setGuestClip;
    IsIdleFn m_isIdleReclaimed;

    std::atomic<bool> m_running{false};
    std::thread m_msgThread;
    std::thread m_workerThread;

    std::mutex m_wakeMutex;
    std::condition_variable m_wakeCv;
    bool m_hostClipDirty = false;
    bool m_fastPullRequested = false;
    std::chrono::steady_clock::time_point m_fastPullAt{};

    mutable std::mutex m_opMutex;
    HWND m_hwnd = nullptr;
    DWORD m_msgThreadId = 0;
    DWORD m_lastObservedWinSeq = 0;
    DWORD m_lastAppliedFromGuestWinSeq = 0;
    uint64_t m_knownGuestSeq = 0;
    std::wstring m_lastSyncedText;
    bool m_hasPendingWinWrite = false;
    std::wstring m_pendingWinWriteText;
    uint64_t m_hostToGuestCount = 0;
    uint64_t m_guestToHostCount = 0;
    std::string m_lastError;

    void MessageLoop();
    void WorkerLoop();
    void NotifyHostClipboardChanged();

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static bool ReadWin32ClipboardText(std::wstring& outText, DWORD& outSeq);
    static bool WriteWin32ClipboardText(HWND owner, std::wstring_view text, DWORD& outNewSeq);
    static std::wstring TruncateClipboardText(std::wstring_view input);
};
