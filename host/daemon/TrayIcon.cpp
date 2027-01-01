#include "TrayIcon.h"

#include <shellapi.h>

namespace
{
constexpr UINT kTrayMsg = WM_APP + 101;
constexpr UINT kMenuLauncher = 1001;
constexpr UINT kMenuReclaim = 1002;
constexpr UINT kMenuShutdown = 1003;
constexpr UINT kMenuSharedFolder = 1004;
constexpr UINT kMenuModeTablet = 1005;
constexpr UINT kMenuModePhone = 1006;
constexpr UINT kMenuSettings = 1007;
}  // namespace

TrayIcon::TrayIcon(Callbacks callbacks) : m_callbacks(std::move(callbacks)) {}

TrayIcon::~TrayIcon()
{
    Stop();
}

void TrayIcon::Start()
{
    m_stop.store(false, std::memory_order_release);
    m_thread = std::thread([this] { UiThread(); });
}

void TrayIcon::Stop()
{
    m_stop.store(true, std::memory_order_release);
    const HWND h = m_hwnd.load(std::memory_order_acquire);
    if (h)
    {
        ::PostMessageW(h, WM_CLOSE, 0, 0);
    }
    if (m_thread.joinable())
    {
        m_thread.join();
    }
}

void TrayIcon::UiThread()
{
    const HINSTANCE hInst = ::GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.lpfnWndProc = &TrayIcon::WndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = L"WsaDaemonTrayWindowClass";
    ::RegisterClassW(&wc);

    HWND hwnd = ::CreateWindowExW(
        0,
        wc.lpszClassName,
        L"WSA Daemon",
        0,
        0,
        0,
        0,
        0,
        nullptr,
        nullptr,
        hInst,
        this);
    if (!hwnd)
    {
        return;
    }
    m_hwnd.store(hwnd, std::memory_order_release);

    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd;
    nid.uID = 1;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = kTrayMsg;
    nid.hIcon = ::LoadIconW(nullptr, IDI_APPLICATION);
    wcsncpy_s(nid.szTip, L"WSA Android Subsystem (WHP Zero-Copy)", _TRUNCATE);
    ::Shell_NotifyIconW(NIM_ADD, &nid);

    MSG msg{};
    while (!m_stop.load(std::memory_order_acquire) && ::GetMessageW(&msg, nullptr, 0, 0) > 0)
    {
        ::TranslateMessage(&msg);
        ::DispatchMessageW(&msg);
    }

    ::Shell_NotifyIconW(NIM_DELETE, &nid);
    m_hwnd.store(nullptr, std::memory_order_release);
}

LRESULT CALLBACK TrayIcon::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    TrayIcon* self = reinterpret_cast<TrayIcon*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE)
    {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<TrayIcon*>(cs->lpCreateParams);
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        return TRUE;
    }
    if (!self)
    {
        return ::DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    if (msg == kTrayMsg)
    {
        if (lParam == WM_LBUTTONDBLCLK)
        {
            if (self->m_callbacks.onOpenLauncher)
            {
                std::thread(self->m_callbacks.onOpenLauncher).detach();
            }
            return 0;
        }
        if (lParam == WM_RBUTTONUP || lParam == WM_CONTEXTMENU)
        {
            HMENU menu = ::CreatePopupMenu();
            if (menu)
            {
                const std::string curMode = self->m_callbacks.onQueryWindowMode
                    ? self->m_callbacks.onQueryWindowMode()
                    : std::string("tablet");
                ::AppendMenuW(menu, MF_STRING, kMenuLauncher, L"Open Android App Launcher...");
                ::AppendMenuW(menu, MF_STRING, kMenuSettings, L"WSA Settings...");
                ::AppendMenuW(menu, MF_STRING, kMenuSharedFolder, L"Open Windows Shared Folder...");
                ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
                ::AppendMenuW(
                    menu,
                    MF_STRING | (curMode == "tablet" ? MF_CHECKED : 0),
                    kMenuModeTablet,
                    L"Window Mode: Tablet (2-Pane Landscape)");
                ::AppendMenuW(
                    menu,
                    MF_STRING | (curMode == "phone" ? MF_CHECKED : 0),
                    kMenuModePhone,
                    L"Window Mode: Phone (Compact Portrait)");
                ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
                ::AppendMenuW(menu, MF_STRING, kMenuReclaim, L"Reclaim Idle Memory Now");
                ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
                ::AppendMenuW(menu, MF_STRING, kMenuShutdown, L"Shutdown Android Subsystem");
                POINT pt{};
                ::GetCursorPos(&pt);
                ::SetForegroundWindow(hwnd);
                const UINT chosen = ::TrackPopupMenu(
                    menu, TPM_RIGHTBUTTON | TPM_RETURNCMD, pt.x, pt.y, 0, hwnd, nullptr);
                ::DestroyMenu(menu);
                if (chosen == kMenuLauncher && self->m_callbacks.onOpenLauncher)
                {
                    std::thread(self->m_callbacks.onOpenLauncher).detach();
                }
                else if (chosen == kMenuSettings && self->m_callbacks.onOpenSettings)
                {
                    std::thread(self->m_callbacks.onOpenSettings).detach();
                }
                else if (chosen == kMenuSharedFolder && self->m_callbacks.onOpenSharedFolder)
                {
                    std::thread(self->m_callbacks.onOpenSharedFolder).detach();
                }
                else if (chosen == kMenuModeTablet && self->m_callbacks.onSetWindowMode)
                {
                    std::thread([cb = self->m_callbacks.onSetWindowMode] { cb("tablet"); }).detach();
                }
                else if (chosen == kMenuModePhone && self->m_callbacks.onSetWindowMode)
                {
                    std::thread([cb = self->m_callbacks.onSetWindowMode] { cb("phone"); }).detach();
                }
                else if (chosen == kMenuReclaim && self->m_callbacks.onReclaimMemory)
                {
                    std::thread(self->m_callbacks.onReclaimMemory).detach();
                }
                else if (chosen == kMenuShutdown && self->m_callbacks.onShutdown)
                {
                    std::thread(self->m_callbacks.onShutdown).detach();
                }
            }
            return 0;
        }
    }
    else if (msg == WM_QUERYENDSESSION)
    {
        return TRUE;
    }
    else if (msg == WM_ENDSESSION && wParam)
    {
        if (self->m_callbacks.onShutdown)
        {
            self->m_callbacks.onShutdown();
        }
        return 0;
    }
    else if (msg == WM_CLOSE)
    {
        ::DestroyWindow(hwnd);
        return 0;
    }
    else if (msg == WM_DESTROY)
    {
        ::PostQuitMessage(0);
        return 0;
    }
    return ::DefWindowProcW(hwnd, msg, wParam, lParam);
}
