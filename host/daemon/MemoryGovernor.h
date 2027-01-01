#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>

#include "VmSupervisor.h"

struct BalloonSnapshot
{
    bool available = false;
    uint64_t balloonActualBytes = 0;
    uint64_t guestTotalBytes = 0;
    uint64_t guestFreeBytes = 0;
    uint64_t guestAvailableBytes = 0;
    uint64_t guestDiskCachesBytes = 0;
    RamSnapshot hostRam{};
};

/**
 * Manages WHP idle memory reclamation via virtio-balloon + WHPX OfferVirtualMemory +
 * EmptyWorkingSet. Automatically inflates when activeWindows == 0 for idleReclaimSeconds,
 * and synchronously deflates back to 0 when any app launches.
 */
class MemoryGovernor
{
public:
    using ActiveWindowCountFn = std::function<size_t()>;

    MemoryGovernor(
        VmSupervisor& vm,
        ActiveWindowCountFn activeWindowCountFn,
        uint32_t idleReclaimSeconds = 60,
        uint32_t minGuestHeadroomMb = 1280);
    ~MemoryGovernor();

    void Start();
    void Stop();

    BalloonSnapshot QueryStats() const;

    /** Inflates virtio-balloon to reclaim idle guest memory + trims offered pages from crosvm WS. */
    BalloonSnapshot ReclaimIdle(uint32_t explicitTargetMb = 0);

    /** Synchronously deflates balloon back to 0 so guest has full RAM before launching an app. */
    BalloonSnapshot DeflateForActivity();

    /** Call whenever window count changes (resets idle timer or deflates immediately). */
    void NotifyWindowActivity();

    /** Optional hook invoked right before idle balloon reclaim (e.g. Stage 2 GMS disable). */
    void SetBeforeIdleReclaimCallback(std::function<void()> cb)
    {
        m_beforeIdleReclaim = std::move(cb);
    }

    void SetIdleReclaimSeconds(uint32_t seconds) noexcept
    {
        m_idleReclaimSeconds.store(seconds, std::memory_order_release);
    }

    uint32_t IdleReclaimSeconds() const noexcept
    {
        return m_idleReclaimSeconds.load(std::memory_order_acquire);
    }

    uint32_t MinGuestHeadroomMb() const noexcept
    {
        return m_minGuestHeadroomMb;
    }

    bool IsIdleReclaimed() const noexcept
    {
        return m_reclaimed.load(std::memory_order_acquire);
    }

private:
    VmSupervisor& m_vm;
    ActiveWindowCountFn m_activeWindowCountFn;
    std::function<void()> m_beforeIdleReclaim;
    std::atomic<uint32_t> m_idleReclaimSeconds;
    uint32_t m_minGuestHeadroomMb;

    mutable std::mutex m_opMutex;
    mutable std::mutex m_lastSnapMutex;
    mutable BalloonSnapshot m_lastGoodSnap{};
    std::atomic<bool> m_stop{false};
    std::atomic<bool> m_reclaimed{false};
    std::atomic<uint64_t> m_lastActivityTickMs{0};
    std::thread m_timerThread;

    void TimerLoop();
    static bool ParseBalloonStatsOutput(const std::string& raw, BalloonSnapshot& out);
};
