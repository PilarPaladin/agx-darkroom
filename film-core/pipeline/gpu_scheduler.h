#pragma once

#include <agx/stock_types.h>

#include <atomic>
#include <condition_variable>
#include <mutex>

namespace agx::vk {

// Priority GPU arbiter ensuring BACKGROUND_AUTODEVELOP tasks pause/yield cleanly
// between compute passes and 128x128 Monte Carlo tiles whenever FOREGROUND_DARKROOM
// is active.
class GpuScheduler {
public:
    GpuScheduler() = default;

    void setForegroundActive(bool active);
    bool isForegroundActive() const;
    bool shouldYieldBackground(GpuPriority priority) const;

    // Called between passes/tiles to yield background jobs immediately while Darkroom is foreground.
    // Returns false if cancelled or yielded to foreground (never blocks indefinitely under caller locks).
    bool yieldIfNeeded(GpuPriority priority, const std::atomic<bool>& cancelled);

    // Acquires exclusive Vulkan queue access with priority preference for foreground work.
    // Returns false if cancelled before acquiring.
    bool acquireQueue(GpuPriority priority, const std::atomic<bool>& cancelled);
    void releaseQueue();

    // Wake any sleeping background workers (e.g. on cancel or shutdown).
    void notifyAll();

private:
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    bool foregroundActive_ = false;
    bool queueBusy_ = false;
    int foregroundWaiters_ = 0;
};

class ScopedQueueSlice {
public:
    ScopedQueueSlice(GpuScheduler& scheduler, GpuPriority priority, const std::atomic<bool>& cancelled)
        : scheduler_(scheduler) {
        acquired_ = scheduler_.acquireQueue(priority, cancelled);
    }

    ~ScopedQueueSlice() {
        if (acquired_) {
            scheduler_.releaseQueue();
        }
    }

    ScopedQueueSlice(const ScopedQueueSlice&) = delete;
    ScopedQueueSlice& operator=(const ScopedQueueSlice&) = delete;

    bool acquired() const { return acquired_; }

private:
    GpuScheduler& scheduler_;
    bool acquired_ = false;
};

} // namespace agx::vk
