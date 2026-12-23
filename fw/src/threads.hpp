#pragma once

// This process's threads: the count that configure's thread budget check and the process check read, and waiting for a
// moment precisely.

#include <algorithm>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

namespace fw::internal {

// Threads of this process now; 0 when the platform cannot tell
std::int64_t process_threads();

// Boxes active in this process (a process check cannot tell several apart)
int active_boxes();
void box_activated();
void box_deactivated();

// Containers alive in this process: with several, a thread added during one box's configure may be another's
int containers();
void container_created();
void container_destroyed();

// Names the calling thread for perf, top -H and /proc/<pid>/task/*/comm (the benchmarks' burst attribution): the
// framework's own threads are "fw:<role>". Linux keeps 15 characters, the rest is cut. Costs nothing after start.
void set_thread_name(const std::string& name);

// The calling thread's timed waits, and those of the threads it starts, end on time. The kernel may end a normal
// thread's 50 us late, to wake the CPU less often (its timer slack); a real-time one's never
void precise_timers();

// From now on the thread that holds m runs with the priority of the highest one that waits for it. Otherwise a normal
// thread that loses its CPU while it holds m keeps a real-time one waiting until it runs again, which takes
// milliseconds on a busy machine. Call it before anything uses m. Linux; elsewhere it does nothing.
void inherit_priority(std::mutex& m);

// Once per turn of a loop that waits, awake, for something that comes in a moment
inline void spin_pause() {
#if defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#elif defined(__aarch64__) || defined(__arm__)
    __asm__ __volatile__("yield");
#endif
}

// Locks m, held elsewhere for well under a microsecond at a time: waits awake that long before it sleeps for it
inline std::unique_lock<std::mutex> lock_soon(std::mutex& m) {
    for (int i = 0; i < 100; ++i) {
        if (m.try_lock()) return {m, std::adopt_lock};
        spin_pause();
    }
    return std::unique_lock<std::mutex>(m);
}

// How a thread is scheduled: its policy, and its real-time priority (0: none, a normal thread)
struct Scheduling {
    int policy = 0;
    int priority = 0;
};
Scheduling scheduling();  // the calling thread's
// Changes another thread's; without the permission, or off Linux, it stays as it is
void set_scheduling(std::thread& t, Scheduling s);
Scheduling realtime(int priority);  // SCHED_FIFO

// How long before a deadline a thread wakes, so that it is running when the deadline comes: a little more than its
// wake-ups were late, which it forgets slowly. The rest of the time it waits awake, so `most` bounds what that costs.
class WakeMargin {
public:
    explicit WakeMargin(std::int64_t most_ns) : most_(most_ns), ns_(most_ns) {}
    std::int64_t ns() const { return ns_; }
    void woke(std::int64_t late_ns) {
        constexpr std::int64_t least = 5000;
        ns_ = std::min(std::max({late_ns + late_ns / 4, ns_ - ns_ / 64, least}), most_);
    }

private:
    std::int64_t most_, ns_;
};

}  // namespace fw::internal
