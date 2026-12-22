#include "threads.hpp"

#include <atomic>
#include <fstream>
#include <pthread.h>
#include <sstream>
#include <string>

#if defined(__linux__)
#include <dirent.h>
#include <sys/prctl.h>
#endif

#if defined(__APPLE__)
#include <mach/mach.h>
#endif

namespace fw::internal {
namespace {
std::atomic<int> active{0};
std::atomic<int> alive{0};
}  // namespace

std::int64_t process_threads() {
#if defined(__linux__)
    // Not /proc/self/status's "Threads:": a thread that has ended stays in it a moment after join() returns (the
    // kernel releases it later), so a count taken then has one thread more. Ending, it is marked PF_EXITING first.
    DIR* dir = opendir("/proc/self/task");
    if (!dir) return 0;
    std::int64_t n = 0;
    while (const dirent* e = readdir(dir)) {
        if (e->d_name[0] == '.') continue;
        std::ifstream f(std::string("/proc/self/task/") + e->d_name + "/stat");
        std::string stat;
        if (!std::getline(f, stat)) continue;   // gone meanwhile
        const auto name_end = stat.rfind(')');  // the name may hold spaces and parentheses
        if (name_end == std::string::npos || name_end + 2 > stat.size()) continue;
        std::istringstream fields(stat.substr(name_end + 2));
        std::string state, skip;
        unsigned long flags = 0;
        fields >> state >> skip >> skip >> skip >> skip >> skip >>
            flags;  // state, ppid, pgrp, session, tty, tpgid, flags
        constexpr unsigned long pf_exiting = 0x4;
        if (state == "Z" || state == "X" || (flags & pf_exiting)) continue;
        ++n;
    }
    closedir(dir);
    return n;
#elif defined(__APPLE__)
    thread_act_array_t list = nullptr;
    mach_msg_type_number_t n = 0;
    if (task_threads(mach_task_self(), &list, &n) != KERN_SUCCESS) return 0;
    for (mach_msg_type_number_t i = 0; i < n; ++i) mach_port_deallocate(mach_task_self(), list[i]);
    vm_deallocate(mach_task_self(), reinterpret_cast<vm_address_t>(list), n * sizeof(thread_act_t));
    return n;
#else
    return 0;
#endif
}

int active_boxes() { return active.load(); }
void box_activated() { ++active; }
void box_deactivated() { --active; }
int containers() { return alive.load(); }
void container_created() { ++alive; }
void container_destroyed() { --alive; }

void set_thread_name(const std::string& name) {
#if defined(__linux__)
    pthread_setname_np(pthread_self(), name.substr(0, 15).c_str());
#elif defined(__APPLE__)
    pthread_setname_np(name.substr(0, 63).c_str());
#else
    (void)name;
#endif
}

void precise_timers() {
#if defined(__linux__)
    prctl(PR_SET_TIMERSLACK, 1UL);
#endif
}

}  // namespace fw::internal
