#include "MemoryGovernor.h"
#include "../core/TextUtil.h"

#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>

#include <algorithm>
#include <iomanip>
#include <iostream>

using winrt::Windows::Data::Json::JsonObject;

namespace
{
uint64_t NowMonotonicMs()
{
    return ::GetTickCount64();
}

uint64_t GetJsonU64(const JsonObject& obj, const wchar_t* key)
{
    if (!obj.HasKey(key))
    {
        return 0;
    }
    const auto val = obj.GetNamedValue(key);
    if (val.ValueType() == winrt::Windows::Data::Json::JsonValueType::Number)
    {
        const double num = val.GetNumber();
        return num > 0.0 ? static_cast<uint64_t>(num) : 0ULL;
    }
    return 0;
}
}  // namespace

MemoryGovernor::MemoryGovernor(
    VmSupervisor& vm,
    ActiveWindowCountFn activeWindowCountFn,
    uint32_t idleReclaimSeconds,
    uint32_t minGuestHeadroomMb)
    : m_vm(vm),
      m_activeWindowCountFn(std::move(activeWindowCountFn)),
      m_idleReclaimSeconds(idleReclaimSeconds),
      m_minGuestHeadroomMb(minGuestHeadroomMb),
      m_lastActivityTickMs(NowMonotonicMs())
{
}

MemoryGovernor::~MemoryGovernor()
{
    Stop();
}

void MemoryGovernor::Start()
{
    m_stop.store(false, std::memory_order_release);
    m_lastActivityTickMs.store(NowMonotonicMs(), std::memory_order_release);
    if (!m_timerThread.joinable())
    {
        m_timerThread = std::thread([this] { TimerLoop(); });
    }
}

void MemoryGovernor::Stop()
{
    m_stop.store(true, std::memory_order_release);
    if (m_timerThread.joinable())
    {
        m_timerThread.join();
    }
}

void MemoryGovernor::NotifyWindowActivity()
{
    m_lastActivityTickMs.store(NowMonotonicMs(), std::memory_order_release);
}

bool MemoryGovernor::ParseBalloonStatsOutput(const std::string& raw, BalloonSnapshot& out)
{
    // crosvm balloon_stats prints a JSON block `{ "BalloonStats": { ... } }` followed by an INFO log line.
    const auto start = raw.find('{');
    if (start == std::string::npos)
    {
        return false;
    }
    int depth = 0;
    size_t end = std::string::npos;
    for (size_t i = start; i < raw.size(); ++i)
    {
        if (raw[i] == '{')
        {
            ++depth;
        }
        else if (raw[i] == '}')
        {
            --depth;
            if (depth == 0)
            {
                end = i;
                break;
            }
        }
    }
    if (end == std::string::npos)
    {
        return false;
    }
    try
    {
        const std::string jsonStr = raw.substr(start, end - start + 1);
        const auto root = JsonObject::Parse(winrt::to_hstring(jsonStr));
        if (!root.HasKey(L"BalloonStats"))
        {
            return false;
        }
        const auto bs = root.GetNamedObject(L"BalloonStats");
        out.balloonActualBytes = GetJsonU64(bs, L"balloon_actual");
        if (bs.HasKey(L"stats"))
        {
            const auto stats = bs.GetNamedObject(L"stats");
            out.guestTotalBytes = GetJsonU64(stats, L"total_memory");
            out.guestFreeBytes = GetJsonU64(stats, L"free_memory");
            out.guestAvailableBytes = GetJsonU64(stats, L"available_memory");
            out.guestDiskCachesBytes = GetJsonU64(stats, L"disk_caches");
        }
        out.available = true;
        return true;
    }
    catch (...)
    {
        return false;
    }
}

BalloonSnapshot MemoryGovernor::QueryStats() const
{
    BalloonSnapshot snap{};
    snap.hostRam = m_vm.QueryCrosvmRam();
    if (!m_vm.IsRunning())
    {
        std::lock_guard lk(m_lastSnapMutex);
        m_lastGoodSnap = BalloonSnapshot{};
        return snap;
    }
    std::string out;
    const std::wstring args = L"balloon_stats \"" + m_vm.VmControlPipe() + L"\"";
    if (m_vm.RunCrosvmSubcommand(args, out, std::chrono::seconds(15)) == 0
        && ParseBalloonStatsOutput(out, snap))
    {
        std::lock_guard lk(m_lastSnapMutex);
        m_lastGoodSnap = snap;
        return snap;
    }
    // Single-instance crosvm control pipe may transiently reject concurrent balloon_stats while
    // ReclaimIdle() is actively polling; return last known good guest/balloon metrics with fresh host RAM.
    std::lock_guard lk(m_lastSnapMutex);
    if (m_lastGoodSnap.available)
    {
        BalloonSnapshot fallback = m_lastGoodSnap;
        fallback.hostRam = snap.hostRam;
        return fallback;
    }
    return snap;
}

BalloonSnapshot MemoryGovernor::ReclaimIdle(uint32_t explicitTargetMb)
{
    if (m_beforeIdleReclaim && m_vm.IsRunning())
    {
        try
        {
            m_beforeIdleReclaim();
        }
        catch (...)
        {
        }
    }
    std::lock_guard lk(m_opMutex);
    auto before = QueryStats();
    if (!m_vm.IsRunning())
    {
        return before;
    }

    uint64_t targetBytes = 0;
    const uint64_t vmMemMb = m_vm.Config().memMb;
    const uint64_t maxSafeBalloonMb =
        vmMemMb > m_minGuestHeadroomMb ? (vmMemMb - m_minGuestHeadroomMb) : 0;

    if (explicitTargetMb > 0)
    {
        targetBytes = std::min<uint64_t>(explicitTargetMb, maxSafeBalloonMb) * 1024ULL * 1024ULL;
    }
    else if (before.available && before.guestAvailableBytes > 0)
    {
        // Reclaim up to (available_memory - 512 MiB), capped at min(maxSafeBalloonMb, 1536 MiB),
        // aligned to 16 MiB so inflate (~10-15s) and deflate (~6-10s) remain responsive on WHPX.
        const uint64_t keepFreeBytes = 512ULL * 1024ULL * 1024ULL;
        const uint64_t reclaimableNow =
            before.guestAvailableBytes > keepFreeBytes
                ? (before.guestAvailableBytes - keepFreeBytes)
                : 0ULL;
        const uint64_t desiredTotal = before.balloonActualBytes + reclaimableNow;
        const uint64_t capMb = std::min<uint64_t>(maxSafeBalloonMb, 1536ULL);
        const uint64_t capBytes = capMb * 1024ULL * 1024ULL;
        const uint64_t clamped = std::min(desiredTotal, capBytes);
        targetBytes = (clamped / (16ULL * 1024ULL * 1024ULL)) * (16ULL * 1024ULL * 1024ULL);
    }
    else
    {
        const uint64_t fallbackMb = std::min<uint64_t>(maxSafeBalloonMb / 2, 1024ULL);
        targetBytes = fallbackMb * 1024ULL * 1024ULL;
    }

    if (targetBytes > 0)
    {
        // Fire non-blocking balloon adjust and poll balloon_stats so WHPX never stalls waiting
        // on exact page equality if guest hits low watermark.
        std::string out;
        const std::wstring args =
            L"balloon " + std::to_wstring(targetBytes) + L" \"" + m_vm.VmControlPipe() + L"\"";
        const int rc = m_vm.RunCrosvmSubcommand(args, out, std::chrono::seconds(15));
        if (rc != 0)
        {
            std::cerr << "daemon_balloon_inflate failed rc=" << rc << " out=" << out << '\n';
        }
        else
        {
            const uint64_t goalBytes = (targetBytes * 95ULL) / 100ULL;
            uint64_t lastActual = before.balloonActualBytes;
            int stallCount = 0;
            for (int poll = 0; poll < 24 && !m_stop.load(std::memory_order_acquire); ++poll)
            {
                std::this_thread::sleep_for(std::chrono::seconds(1));
                const auto cur = QueryStats();
                if (!cur.available)
                {
                    break;
                }
                if (cur.balloonActualBytes >= goalBytes)
                {
                    break;
                }
                if (cur.balloonActualBytes <= lastActual + (16ULL * 1024ULL * 1024ULL))
                {
                    if (++stallCount >= 3 && cur.balloonActualBytes > before.balloonActualBytes)
                    {
                        break;
                    }
                }
                else
                {
                    stallCount = 0;
                }
                lastActual = cur.balloonActualBytes;
            }
        }
    }

    const uint32_t trimmed = m_vm.TrimCrosvmWorkingSets();
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    auto after = QueryStats();
    m_reclaimed.store(after.balloonActualBytes > 0, std::memory_order_release);
    std::cout << "daemon_memory_reclaim target_mb=" << (targetBytes / (1024ULL * 1024ULL))
              << " actual_mb=" << (after.balloonActualBytes / (1024ULL * 1024ULL))
              << " ws_before_mb=" << std::fixed << std::setprecision(1) << before.hostRam.workingSetMb
              << " ws_after_mb=" << after.hostRam.workingSetMb
              << " ws_reclaimed_mb=" << (before.hostRam.workingSetMb - after.hostRam.workingSetMb)
              << " trimmed_procs=" << trimmed << '\n';
    return after;
}

BalloonSnapshot MemoryGovernor::DeflateForActivity()
{
    std::lock_guard lk(m_opMutex);
    m_lastActivityTickMs.store(NowMonotonicMs(), std::memory_order_release);
    if (!m_vm.IsRunning())
    {
        m_reclaimed.store(false, std::memory_order_release);
        return {};
    }
    auto cur = QueryStats();
    if (!m_reclaimed.load(std::memory_order_acquire) && cur.balloonActualBytes == 0)
    {
        return cur;
    }
    std::string out;
    const std::wstring args = L"balloon 0 \"" + m_vm.VmControlPipe() + L"\"";
    const int rc = m_vm.RunCrosvmSubcommand(args, out, std::chrono::seconds(15));
    if (rc != 0)
    {
        std::cerr << "daemon_balloon_deflate failed rc=" << rc << " out=" << out << '\n';
    }
    else
    {
        uint64_t lastActual = cur.balloonActualBytes;
        int stallCount = 0;
        for (int poll = 0; poll < 90; ++poll)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            cur = QueryStats();
            if (!cur.available || cur.balloonActualBytes == 0)
            {
                break;
            }
            if (cur.balloonActualBytes >= lastActual)
            {
                if (++stallCount >= 24)
                {
                    break;
                }
            }
            else
            {
                stallCount = 0;
            }
            lastActual = cur.balloonActualBytes;
        }
    }
    m_reclaimed.store(cur.balloonActualBytes > 0, std::memory_order_release);
    std::cout << "daemon_memory_deflated actual_mb="
              << (cur.balloonActualBytes / (1024ULL * 1024ULL))
              << " ws_mb=" << std::fixed << std::setprecision(1) << cur.hostRam.workingSetMb
              << '\n';
    return cur;
}

void MemoryGovernor::TimerLoop()
{
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    while (!m_stop.load(std::memory_order_acquire))
    {
        std::this_thread::sleep_for(std::chrono::seconds(2));
        if (m_stop.load(std::memory_order_acquire) || !m_vm.IsRunning())
        {
            continue;
        }
        const size_t openCount = m_activeWindowCountFn ? m_activeWindowCountFn() : 0;
        if (openCount > 0)
        {
            m_lastActivityTickMs.store(NowMonotonicMs(), std::memory_order_release);
            continue;
        }
        if (m_reclaimed.load(std::memory_order_acquire))
        {
            continue;
        }
        const uint32_t delaySec = m_idleReclaimSeconds.load(std::memory_order_acquire);
        if (delaySec == 0)
        {
            continue;
        }
        const uint64_t idleMs = NowMonotonicMs() - m_lastActivityTickMs.load(std::memory_order_acquire);
        if (idleMs >= static_cast<uint64_t>(delaySec) * 1000ULL)
        {
            ReclaimIdle(0);
        }
    }
    winrt::uninit_apartment();
}
