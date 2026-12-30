#include "ClipboardSync.h"
#include "../core/TextUtil.h"

#include <algorithm>
#include <cstring>
#include <iostream>

using winrt::Windows::Data::Json::JsonObject;
using winrt::Windows::Data::Json::JsonValue;

namespace
{
constexpr wchar_t kClipboardWndClass[] = L"WsaClipboardListenerWindow";

JsonObject MakeClipOk()
{
    JsonObject obj;
    obj.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(true));
    return obj;
}

JsonObject MakeClipErr(const std::string& msg)
{
    JsonObject obj;
    obj.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(false));
    obj.SetNamedValue(L"error", JsonValue::CreateStringValue(winrt::to_hstring(msg)));
    return obj;
}

std::wstring NormalizeWinNewlinesToLf(std::wstring_view in)
{
    std::wstring out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); ++i)
    {
        if (in[i] == L'\r' && i + 1 < in.size() && in[i + 1] == L'\n')
        {
            out.push_back(L'\n');
            ++i;
        }
        else
        {
            out.push_back(in[i]);
        }
    }
    return out;
}

std::wstring NormalizeLfToCrLf(std::wstring_view in)
{
    std::wstring out;
    out.reserve(in.size() + 16);
    for (size_t i = 0; i < in.size(); ++i)
    {
        if (in[i] == L'\r' && i + 1 < in.size() && in[i + 1] == L'\n')
        {
            out.push_back(L'\r');
            out.push_back(L'\n');
            ++i;
        }
        else if (in[i] == L'\n')
        {
            out.push_back(L'\r');
            out.push_back(L'\n');
        }
        else
        {
            out.push_back(in[i]);
        }
    }
    return out;
}
}  // namespace

ClipboardSync::ClipboardSync(
    GetGuestClipFn getGuestClip,
    SetGuestClipFn setGuestClip,
    IsIdleFn isIdleReclaimed)
    : m_getGuestClip(std::move(getGuestClip)),
      m_setGuestClip(std::move(setGuestClip)),
      m_isIdleReclaimed(std::move(isIdleReclaimed))
{
}

ClipboardSync::~ClipboardSync()
{
    Stop();
}

void ClipboardSync::Start()
{
    if (m_running.exchange(true, std::memory_order_acq_rel))
    {
        return;
    }

    // Seed baseline from current host clipboard without clobbering guest unless non-empty
    {
        std::lock_guard opLk(m_opMutex);
        std::wstring initialHost;
        DWORD winSeq = 0;
        if (ReadWin32ClipboardText(initialHost, winSeq))
        {
            m_lastObservedWinSeq = winSeq;
            if (!initialHost.empty())
            {
                try
                {
                    const auto clean =
                        TruncateClipboardText(NormalizeWinNewlinesToLf(initialHost));
                    const auto guestResp = m_setGuestClip(clean);
                    m_knownGuestSeq = static_cast<uint64_t>(guestResp.GetNamedNumber(L"seq", 0));
                    m_lastSyncedText = clean;
                    ++m_hostToGuestCount;
                }
                catch (const std::exception& e)
                {
                    m_lastError = e.what();
                }
            }
        }
    }

    std::mutex initMtx;
    std::condition_variable initCv;
    bool msgReady = false;

    m_msgThread = std::thread([this, &initMtx, &initCv, &msgReady] {
        m_msgThreadId = ::GetCurrentThreadId();
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = &ClipboardSync::WndProc;
        wc.hInstance = ::GetModuleHandleW(nullptr);
        wc.lpszClassName = kClipboardWndClass;
        ::RegisterClassExW(&wc);

        HWND hwnd = ::CreateWindowExW(
            0,
            kClipboardWndClass,
            L"WsaClipboardSync",
            0,
            0,
            0,
            0,
            0,
            HWND_MESSAGE,
            nullptr,
            wc.hInstance,
            this);
        if (hwnd)
        {
            ::AddClipboardFormatListener(hwnd);
        }
        {
            std::lock_guard lk(m_opMutex);
            m_hwnd = hwnd;
        }
        {
            std::lock_guard lk(initMtx);
            msgReady = true;
        }
        initCv.notify_all();

        MessageLoop();

        if (hwnd)
        {
            ::RemoveClipboardFormatListener(hwnd);
            ::DestroyWindow(hwnd);
        }
        {
            std::lock_guard lk(m_opMutex);
            m_hwnd = nullptr;
        }
    });

    {
        std::unique_lock lk(initMtx);
        initCv.wait_for(lk, std::chrono::seconds(5), [&] { return msgReady; });
    }

    m_workerThread = std::thread([this] {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        WorkerLoop();
        winrt::uninit_apartment();
    });
}

void ClipboardSync::Stop()
{
    if (!m_running.exchange(false, std::memory_order_acq_rel))
    {
        return;
    }
    m_wakeCv.notify_all();
    if (m_msgThreadId != 0)
    {
        ::PostThreadMessageW(m_msgThreadId, WM_QUIT, 0, 0);
    }
    if (m_workerThread.joinable())
    {
        m_workerThread.join();
    }
    if (m_msgThread.joinable())
    {
        m_msgThread.join();
    }
}

LRESULT CALLBACK ClipboardSync::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    if (msg == WM_NCCREATE)
    {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        ::SetWindowLongPtrW(
            hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return TRUE;
    }
    auto* self = reinterpret_cast<ClipboardSync*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_CLIPBOARDUPDATE && self)
    {
        self->NotifyHostClipboardChanged();
        return 0;
    }
    return ::DefWindowProcW(hwnd, msg, wParam, lParam);
}

void ClipboardSync::MessageLoop()
{
    MSG msg{};
    while (m_running.load(std::memory_order_acquire))
    {
        const BOOL r = ::GetMessageW(&msg, nullptr, 0, 0);
        if (r <= 0)
        {
            break;
        }
        ::TranslateMessage(&msg);
        ::DispatchMessageW(&msg);
    }
}

void ClipboardSync::NotifyHostClipboardChanged()
{
    {
        std::lock_guard lk(m_wakeMutex);
        m_hostClipDirty = true;
    }
    m_wakeCv.notify_one();
}

void ClipboardSync::ScheduleFastGuestPull(uint32_t delayMs)
{
    {
        std::lock_guard lk(m_wakeMutex);
        m_fastPullRequested = true;
        m_fastPullAt = std::chrono::steady_clock::now() + std::chrono::milliseconds(delayMs);
    }
    m_wakeCv.notify_one();
}

void ClipboardSync::WorkerLoop()
{
    auto nextPoll = std::chrono::steady_clock::now() + std::chrono::milliseconds(750);
    while (m_running.load(std::memory_order_acquire))
    {
        bool doHostPush = false;
        bool doGuestPull = false;

        {
            std::unique_lock lk(m_wakeMutex);
            auto waitUntil = nextPoll;
            if (m_fastPullRequested && m_fastPullAt < waitUntil)
            {
                waitUntil = m_fastPullAt;
            }
            m_wakeCv.wait_until(lk, waitUntil, [this] {
                return !m_running.load(std::memory_order_acquire) || m_hostClipDirty;
            });
            if (!m_running.load(std::memory_order_acquire))
            {
                break;
            }
            const auto now = std::chrono::steady_clock::now();
            if (m_hostClipDirty)
            {
                m_hostClipDirty = false;
                doHostPush = true;
            }
            if (m_fastPullRequested && now >= m_fastPullAt)
            {
                m_fastPullRequested = false;
                doGuestPull = true;
            }
            if (now >= nextPoll)
            {
                if (!m_isIdleReclaimed || !m_isIdleReclaimed())
                {
                    doGuestPull = true;
                }
                nextPoll = now + std::chrono::milliseconds(750);
            }
        }

        if (doHostPush)
        {
            PushHostToGuestIfChanged(false);
        }
        if (doGuestPull)
        {
            PullGuestToHostNow();
        }
    }
}

JsonObject ClipboardSync::PushHostToGuestIfChanged(bool force)
{
    std::lock_guard opLk(m_opMutex);
    const DWORD curWinSeq = ::GetClipboardSequenceNumber();
    if (!force)
    {
        if (curWinSeq == m_lastAppliedFromGuestWinSeq || curWinSeq == m_lastObservedWinSeq)
        {
            auto resp = MakeClipOk();
            resp.SetNamedValue(L"pushed", JsonValue::CreateBooleanValue(false));
            return resp;
        }
    }

    std::wstring hostText;
    DWORD readSeq = 0;
    if (!ReadWin32ClipboardText(hostText, readSeq))
    {
        auto resp = MakeClipOk();
        resp.SetNamedValue(L"pushed", JsonValue::CreateBooleanValue(false));
        return resp;
    }
    m_lastObservedWinSeq = readSeq;
    if (!force && readSeq == m_lastAppliedFromGuestWinSeq)
    {
        auto resp = MakeClipOk();
        resp.SetNamedValue(L"pushed", JsonValue::CreateBooleanValue(false));
        return resp;
    }

    const std::wstring normalized = TruncateClipboardText(NormalizeWinNewlinesToLf(hostText));
    if (!force && normalized == m_lastSyncedText)
    {
        auto resp = MakeClipOk();
        resp.SetNamedValue(L"pushed", JsonValue::CreateBooleanValue(false));
        return resp;
    }

    try
    {
        const auto guestResp = m_setGuestClip(normalized);
        m_knownGuestSeq = static_cast<uint64_t>(guestResp.GetNamedNumber(L"seq", 0));
        m_lastSyncedText = normalized;
        ++m_hostToGuestCount;
        m_lastError.clear();

        auto resp = MakeClipOk();
        resp.SetNamedValue(L"pushed", JsonValue::CreateBooleanValue(true));
        resp.SetNamedValue(
            L"seq", JsonValue::CreateNumberValue(static_cast<double>(m_knownGuestSeq)));
        resp.SetNamedValue(
            L"length", JsonValue::CreateNumberValue(static_cast<double>(normalized.size())));
        return resp;
    }
    catch (const std::exception& e)
    {
        m_lastError = e.what();
        return MakeClipErr(m_lastError);
    }
}

JsonObject ClipboardSync::PullGuestToHostNow()
{
    std::lock_guard opLk(m_opMutex);
    // Flush any deferred guest->Win32 clipboard write once Windows desktop unlocks
    if (m_hasPendingWinWrite)
    {
        DWORD deferredSeq = 0;
        if (WriteWin32ClipboardText(m_hwnd, m_pendingWinWriteText, deferredSeq))
        {
            m_lastAppliedFromGuestWinSeq = deferredSeq;
            m_lastObservedWinSeq = deferredSeq;
            m_hasPendingWinWrite = false;
            m_pendingWinWriteText.clear();
        }
    }

    try
    {
        const auto guestResp = m_getGuestClip(m_knownGuestSeq);
        const bool changed = guestResp.GetNamedBoolean(L"changed", false);
        const uint64_t seq = static_cast<uint64_t>(guestResp.GetNamedNumber(L"seq", 0));
        const std::string origin = ToUtf8(guestResp.GetNamedString(L"origin", L"none").c_str());
        const bool hasText = guestResp.GetNamedBoolean(L"hasText", false);
        m_knownGuestSeq = seq;
        m_lastError.clear();

        bool pulled = false;
        bool deferredToUnlock = false;
        if (changed && origin == "guest")
        {
            const std::wstring guestText = hasText
                ? TruncateClipboardText(
                      NormalizeWinNewlinesToLf(guestResp.GetNamedString(L"text", L"").c_str()))
                : std::wstring{};
            if (guestText != m_lastSyncedText)
            {
                const std::wstring winText = NormalizeLfToCrLf(guestText);
                m_lastSyncedText = guestText;
                ++m_guestToHostCount;
                pulled = true;

                DWORD newWinSeq = 0;
                if (WriteWin32ClipboardText(m_hwnd, winText, newWinSeq))
                {
                    m_lastAppliedFromGuestWinSeq = newWinSeq;
                    m_lastObservedWinSeq = newWinSeq;
                    m_hasPendingWinWrite = false;
                    m_pendingWinWriteText.clear();
                }
                else
                {
                    // Workstation locked (LogonUI) or clipboard busy: stage for automatic write on unlock
                    m_hasPendingWinWrite = true;
                    m_pendingWinWriteText = winText;
                    deferredToUnlock = true;
                }
            }
        }

        auto resp = MakeClipOk();
        resp.SetNamedValue(L"pulled", JsonValue::CreateBooleanValue(pulled));
        resp.SetNamedValue(L"deferredToUnlock", JsonValue::CreateBooleanValue(deferredToUnlock));
        resp.SetNamedValue(L"seq", JsonValue::CreateNumberValue(static_cast<double>(m_knownGuestSeq)));
        resp.SetNamedValue(L"origin", JsonValue::CreateStringValue(winrt::to_hstring(origin)));
        resp.SetNamedValue(
            L"text", JsonValue::CreateStringValue(winrt::hstring(m_lastSyncedText)));
        return resp;
    }
    catch (const std::exception& e)
    {
        m_lastError = e.what();
        return MakeClipErr(m_lastError);
    }
}

JsonObject ClipboardSync::SyncNow()
{
    PushHostToGuestIfChanged(false);
    PullGuestToHostNow();
    return GetStatusJson();
}

JsonObject ClipboardSync::SetBothSides(std::wstring_view text)
{
    std::lock_guard opLk(m_opMutex);
    const std::wstring normalized = TruncateClipboardText(NormalizeWinNewlinesToLf(text));
    const std::wstring winText = NormalizeLfToCrLf(normalized);

    DWORD newWinSeq = 0;
    const bool winWritten = WriteWin32ClipboardText(m_hwnd, winText, newWinSeq);
    if (winWritten)
    {
        m_lastAppliedFromGuestWinSeq = newWinSeq;
        m_lastObservedWinSeq = newWinSeq;
        m_hasPendingWinWrite = false;
        m_pendingWinWriteText.clear();
    }
    else
    {
        m_hasPendingWinWrite = true;
        m_pendingWinWriteText = winText;
    }

    try
    {
        const auto guestResp = m_setGuestClip(normalized);
        m_knownGuestSeq = static_cast<uint64_t>(guestResp.GetNamedNumber(L"seq", 0));
        m_lastSyncedText = normalized;
        ++m_hostToGuestCount;
        m_lastError.clear();

        auto resp = MakeClipOk();
        resp.SetNamedValue(
            L"seq", JsonValue::CreateNumberValue(static_cast<double>(m_knownGuestSeq)));
        resp.SetNamedValue(
            L"length", JsonValue::CreateNumberValue(static_cast<double>(normalized.size())));
        resp.SetNamedValue(L"winWritten", JsonValue::CreateBooleanValue(winWritten));
        resp.SetNamedValue(L"text", JsonValue::CreateStringValue(winrt::hstring(normalized)));
        return resp;
    }
    catch (const std::exception& e)
    {
        m_lastError = e.what();
        return MakeClipErr(m_lastError);
    }
}

JsonObject ClipboardSync::GetStatusJson()
{
    std::lock_guard opLk(m_opMutex);
    if (m_hasPendingWinWrite)
    {
        DWORD deferredSeq = 0;
        if (WriteWin32ClipboardText(m_hwnd, m_pendingWinWriteText, deferredSeq))
        {
            m_lastAppliedFromGuestWinSeq = deferredSeq;
            m_lastObservedWinSeq = deferredSeq;
            m_hasPendingWinWrite = false;
            m_pendingWinWriteText.clear();
        }
    }
    std::wstring liveWinText;
    DWORD winSeq = 0;
    const bool winAccessible = ReadWin32ClipboardText(liveWinText, winSeq);
    if (winAccessible)
    {
        liveWinText = TruncateClipboardText(NormalizeWinNewlinesToLf(liveWinText));
    }
    else
    {
        liveWinText = m_lastSyncedText;
        winSeq = ::GetClipboardSequenceNumber();
    }

    auto resp = MakeClipOk();
    resp.SetNamedValue(L"running", JsonValue::CreateBooleanValue(m_running.load()));
    resp.SetNamedValue(L"winClipboardAccessible", JsonValue::CreateBooleanValue(winAccessible));
    resp.SetNamedValue(L"pendingWinWrite", JsonValue::CreateBooleanValue(m_hasPendingWinWrite));
    resp.SetNamedValue(L"winSeq", JsonValue::CreateNumberValue(winSeq));
    resp.SetNamedValue(
        L"knownGuestSeq", JsonValue::CreateNumberValue(static_cast<double>(m_knownGuestSeq)));
    resp.SetNamedValue(
        L"hostToGuestCount",
        JsonValue::CreateNumberValue(static_cast<double>(m_hostToGuestCount)));
    resp.SetNamedValue(
        L"guestToHostCount",
        JsonValue::CreateNumberValue(static_cast<double>(m_guestToHostCount)));
    resp.SetNamedValue(
        L"lastSyncedText", JsonValue::CreateStringValue(winrt::hstring(m_lastSyncedText)));
    resp.SetNamedValue(
        L"winClipboardText", JsonValue::CreateStringValue(winrt::hstring(liveWinText)));
    if (!m_lastError.empty())
    {
        resp.SetNamedValue(
            L"lastError", JsonValue::CreateStringValue(winrt::to_hstring(m_lastError)));
    }
    return resp;
}

bool ClipboardSync::ReadWin32ClipboardText(std::wstring& outText, DWORD& outSeq)
{
    outText.clear();
    outSeq = ::GetClipboardSequenceNumber();
    // Always attempt OpenClipboard FIRST: when Windows Lock Screen (LogonUI.exe) owns the active
    // Winlogon desktop, both IsClipboardFormatAvailable and OpenClipboard fail with
    // ERROR_ACCESS_DENIED (5). Checking IsClipboardFormatAvailable before OpenClipboard would
    // misclassify a locked workstation as an accessible empty clipboard!
    bool opened = false;
    for (int i = 0; i < 6; ++i)
    {
        if (::OpenClipboard(nullptr))
        {
            opened = true;
            break;
        }
        if (::GetLastError() == ERROR_ACCESS_DENIED)
        {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    if (!opened)
    {
        return false;
    }
    outSeq = ::GetClipboardSequenceNumber();
    if (::IsClipboardFormatAvailable(CF_UNICODETEXT))
    {
        HANDLE hData = ::GetClipboardData(CF_UNICODETEXT);
        if (hData)
        {
            const auto* ptr = static_cast<const wchar_t*>(::GlobalLock(hData));
            if (ptr)
            {
                const size_t maxWchars = ::GlobalSize(hData) / sizeof(wchar_t);
                size_t len = 0;
                while (len < maxWchars && ptr[len] != L'\0')
                {
                    ++len;
                }
                outText.assign(ptr, len);
                ::GlobalUnlock(hData);
            }
        }
    }
    ::CloseClipboard();
    return true;
}

bool ClipboardSync::WriteWin32ClipboardText(HWND owner, std::wstring_view text, DWORD& outNewSeq)
{
    bool opened = false;
    for (int i = 0; i < 6; ++i)
    {
        if (::OpenClipboard(owner))
        {
            opened = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    if (!opened)
    {
        return false;
    }
    if (!::EmptyClipboard())
    {
        ::CloseClipboard();
        return false;
    }
    if (!text.empty())
    {
        const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
        HGLOBAL hMem = ::GlobalAlloc(GMEM_MOVEABLE, bytes);
        if (!hMem)
        {
            ::CloseClipboard();
            return false;
        }
        auto* dst = static_cast<wchar_t*>(::GlobalLock(hMem));
        if (!dst)
        {
            ::GlobalFree(hMem);
            ::CloseClipboard();
            return false;
        }
        std::memcpy(dst, text.data(), text.size() * sizeof(wchar_t));
        dst[text.size()] = L'\0';
        ::GlobalUnlock(hMem);
        if (!::SetClipboardData(CF_UNICODETEXT, hMem))
        {
            ::GlobalFree(hMem);
            ::CloseClipboard();
            return false;
        }
    }
    ::CloseClipboard();
    outNewSeq = ::GetClipboardSequenceNumber();
    return true;
}

std::wstring ClipboardSync::TruncateClipboardText(std::wstring_view input)
{
    if (input.empty())
    {
        return {};
    }
    size_t end = std::min(input.size(), kMaxClipboardChars);
    if (end > 0 && end < input.size() && IS_HIGH_SURROGATE(input[end - 1]))
    {
        --end;
    }
    std::wstring s(input.substr(0, end));
    if (ToUtf8(s).size() <= kMaxClipboardUtf8Bytes)
    {
        return s;
    }
    size_t lo = 0;
    size_t hi = s.size();
    while (lo < hi)
    {
        const size_t mid = (lo + hi + 1) / 2;
        size_t adj = mid;
        if (adj > 0 && adj < s.size() && IS_HIGH_SURROGATE(s[adj - 1]))
        {
            --adj;
        }
        if (ToUtf8(std::wstring_view(s).substr(0, adj)).size() <= kMaxClipboardUtf8Bytes)
        {
            lo = mid;
        }
        else
        {
            hi = mid - 1;
        }
    }
    if (lo > 0 && lo < s.size() && IS_HIGH_SURROGATE(s[lo - 1]))
    {
        --lo;
    }
    s.resize(lo);
    return s;
}
