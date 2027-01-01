#pragma once

#include <atomic>
#include <functional>
#include <string>
#include <thread>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

/**
 * Optional Win32 system tray icon (Shell_NotifyIconW) for wsa-daemon with quick menu:
 *   - Open Android App Launcher
 *   - Reclaim Idle Memory Now
 *   - Shutdown Android Subsystem
 * Also handles WM_QUERYENDSESSION / WM_ENDSESSION for clean VM S5 shutdown on Windows sign-out.
 */
class TrayIcon
{
public:
    struct Callbacks
    {
        std::function<void()> onOpenLauncher;
        std::function<void()> onOpenSettings;
        std::function<void()> onOpenSharedFolder;
        std::function<void()> onReclaimMemory;
        std::function<std::string()> onQueryWindowMode;
        std::function<void(std::string)> onSetWindowMode;
        std::function<std::wstring()> onQueryTooltip;
        std::function<void()> onShutdown;
    };

    explicit TrayIcon(Callbacks callbacks);
    ~TrayIcon();

    void Start();
    void Stop();

private:
    Callbacks m_callbacks;
    std::atomic<bool> m_stop{false};
    std::atomic<HWND> m_hwnd{nullptr};
    std::thread m_thread;

    void UiThread();
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
};
