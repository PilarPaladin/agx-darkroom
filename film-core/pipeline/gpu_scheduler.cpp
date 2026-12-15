#include "gpu_scheduler.h"

namespace agx::vk {

void GpuScheduler::setForegroundActive(bool active) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        foregroundActive_ = active;
    }
    cv_.notify_all();
}

bool GpuScheduler::isForegroundActive() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return foregroundActive_;
}

bool GpuScheduler::shouldYieldBackground(GpuPriority priority) const {
    if (priority != GpuPriority::BACKGROUND_AUTODEVELOP) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    return foregroundActive_ || foregroundWaiters_ > 0;
}

bool GpuScheduler::yieldIfNeeded(GpuPriority priority, const std::atomic<bool>& cancelled) {
    if (cancelled.load(std::memory_order_acquire)) {
        return false;
    }
    if (priority == GpuPriority::FOREGROUND_DARKROOM) {
        return true;
    }

    // Abort/yield background work immediately when Darkroom is foreground so any
    // caller-held state mutex is released without deadlocking foreground renders.
    std::lock_guard<std::mutex> lock(mutex_);
    return !foregroundActive_ && foregroundWaiters_ == 0;
}

bool GpuScheduler::acquireQueue(GpuPriority priority, const std::atomic<bool>& cancelled) {
    std::unique_lock<std::mutex> lock(mutex_);
    if (priority == GpuPriority::FOREGROUND_DARKROOM) {
        ++foregroundWaiters_;
        cv_.wait(lock, [&]() {
            return cancelled.load(std::memory_order_acquire) || !queueBusy_;
        });
        --foregroundWaiters_;
        if (cancelled.load(std::memory_order_acquire)) {
            cv_.notify_all();
            return false;
        }
        queueBusy_ = true;
        return true;
    }

    // Background Auto-Develop: yield immediately if foreground is active/waiting;
    // otherwise wait only for an in-flight queue slice to finish.
    cv_.wait(lock, [&]() {
        return cancelled.load(std::memory_order_acquire) ||
               foregroundActive_ || foregroundWaiters_ > 0 || !queueBusy_;
    });
    if (cancelled.load(std::memory_order_acquire) || foregroundActive_ || foregroundWaiters_ > 0) {
        return false;
    }
    queueBusy_ = true;
    return true;
}

void GpuScheduler::releaseQueue() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        queueBusy_ = false;
    }
    cv_.notify_all();
}

void GpuScheduler::notifyAll() {
    cv_.notify_all();
}

} // namespace agx::vk
