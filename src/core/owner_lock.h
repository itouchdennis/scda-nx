#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>
#include <thread>

// A recursive lock for data one thread uses thousands of times a frame and others hardly ever: taken by its owner again
// it costs a load, taken free one compare-exchange, where a std::recursive_mutex is two library calls each time. Who
// finds it held waits in short sleeps, so it is not for locks threads fight over.
class OwnerLock {
public:
    void lock() {
        const uintptr_t me = Self();
        if (owner_.load(std::memory_order_relaxed) == me) {
            depth_++;
            return;
        }
        uintptr_t none = 0;
        if (!owner_.compare_exchange_strong(none, me, std::memory_order_acquire, std::memory_order_relaxed)) Wait(me);
        depth_ = 1;
    }
    void unlock() {
        if (--depth_ == 0) owner_.store(0, std::memory_order_release);
    }

private:
    static uintptr_t Self() {
        static thread_local char tag;
        return reinterpret_cast<uintptr_t>(&tag);
    }
    [[gnu::noinline, gnu::cold]] void Wait(uintptr_t me) {
        for (int spins = 0;; spins++) {
            uintptr_t none = 0;
            if (owner_.load(std::memory_order_relaxed) == 0 &&
                owner_.compare_exchange_weak(none, me, std::memory_order_acquire, std::memory_order_relaxed))
                return;
            if (spins >= 100) std::this_thread::sleep_for(std::chrono::microseconds(50));
        }
    }
    std::atomic<uintptr_t> owner_{0};
    uint32_t depth_ = 0;  // of the owner
};
