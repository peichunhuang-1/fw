#pragma once
// A wake-up that the sending side gives without a lock and without waiting (the tap thread): the waiter
// marks itself asleep and looks at its condition once more before it sleeps; a sender that made the condition
// true and then finds the mark posts a semaphore. A full fence on both sides (store then load, Dekker style)
// makes sure one of them sees the other, so no wake-up is lost and the waiter needs no polling timeout.

#include <atomic>
#include <chrono>
#include <optional>

#if defined(__APPLE__)
#include <dispatch/dispatch.h>
#else
#include <semaphore.h>

#include <cerrno>
#include <ctime>
#endif

namespace fw::internal {

class Wake {
public:
    Wake() {
#if defined(__APPLE__)
        sem_ = dispatch_semaphore_create(0);
#else
        sem_init(&sem_, 0, 0);
#endif
    }
    ~Wake() {
#if defined(__APPLE__)
        dispatch_release(sem_);
#else
        sem_destroy(&sem_);
#endif
    }
    Wake(const Wake&) = delete;
    Wake& operator=(const Wake&) = delete;

    // The sender, after it made the condition true: never blocks
    void notify() {
        std::atomic_thread_fence(std::memory_order_seq_cst);
        if (sleeping_.load(std::memory_order_relaxed)) post();
    }
    // Always posts (stop): the waiter wakes even before it marked itself asleep
    void post() {
#if defined(__APPLE__)
        dispatch_semaphore_signal(sem_);
#else
        sem_post(&sem_);
#endif
    }
    // The waiter: returns once ready() holds, after a post, or at `until` (none: no deadline). A post left over
    // from an earlier round only makes it return early: the caller looks at its condition again either way.
    template <class Ready>
    void wait(Ready ready, std::optional<std::chrono::steady_clock::time_point> until) {
        sleeping_.store(true, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_seq_cst);
        if (!ready()) sleep(until);
        sleeping_.store(false, std::memory_order_relaxed);
    }

private:
    void sleep(std::optional<std::chrono::steady_clock::time_point> until) {
#if defined(__APPLE__)
        dispatch_time_t t = DISPATCH_TIME_FOREVER;
        if (until) {
            const auto left = std::chrono::duration_cast<std::chrono::nanoseconds>(*until -
                                                                                   std::chrono::steady_clock::now());
            if (left.count() <= 0) return;
            t = dispatch_time(DISPATCH_TIME_NOW, left.count());
        }
        dispatch_semaphore_wait(sem_, t);
#else
        if (!until) {
            while (sem_wait(&sem_) != 0 && errno == EINTR) {}
            return;
        }
        // CLOCK_MONOTONIC is std::chrono::steady_clock on Linux (libstdc++)
        const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(until->time_since_epoch()).count();
        timespec ts{static_cast<time_t>(ns / 1000000000), static_cast<long>(ns % 1000000000)};
        while (sem_clockwait(&sem_, CLOCK_MONOTONIC, &ts) != 0 && errno == EINTR) {}
#endif
    }

    std::atomic<bool> sleeping_{false};
#if defined(__APPLE__)
    dispatch_semaphore_t sem_;
#else
    sem_t sem_;
#endif
};

}  // namespace fw::internal
