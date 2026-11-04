#include "fw/priority.hpp"

#include <cerrno>
#include <cstring>
#include <thread>

#include <pthread.h>
#include <sys/resource.h>
#if defined(__linux__)
#include <sched.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace fw {
#if defined(__linux__)
namespace {

const char* kHowToGrant =
    "grant it with an rtprio limit (/etc/security/limits.conf: '@realtime - rtprio 98', and add the user to "
    "group realtime) or CAP_SYS_NICE (Docker: --cap-add SYS_NICE --ulimit rtprio=99)";

}  // namespace
#endif

std::string apply_priority(const BoxPriority& p) {
#if defined(__linux__)
    if (p.nice) {
        // Linux nice values are per thread
        const auto tid = static_cast<id_t>(syscall(SYS_gettid));
        if (setpriority(PRIO_PROCESS, tid, *p.nice) != 0)
            return "cannot set nice " + std::to_string(*p.nice) + ": " + std::strerror(errno) +
                   (*p.nice < 0 ? std::string("; negative values need permission: ") + kHowToGrant : std::string());
    }
    if (p.realtime) {
        sched_param sp{};
        sp.sched_priority = *p.realtime;
        if (const int e = pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp); e != 0)
            return "cannot use realtime scheduling (SCHED_FIFO " + std::to_string(*p.realtime) + "): " +
                   std::strerror(e) + "; " + kHowToGrant;
    }
    if (!p.cpus.empty()) {
        cpu_set_t set;
        CPU_ZERO(&set);
        for (int c : p.cpus) CPU_SET(c, &set);
        if (const int e = pthread_setaffinity_np(pthread_self(), sizeof set, &set); e != 0)
            return std::string("cannot bind to cpus: ") + std::strerror(e);
    }
    return {};
#else
    if (p.realtime || !p.cpus.empty() || p.lock_memory)
        return "realtime, cpus and lock_memory are supported on Linux only";
    // nice applies to the whole process here (macOS has no per-thread nice); a box runs alone in its process
    if (p.nice && setpriority(PRIO_PROCESS, 0, *p.nice) != 0)
        return "cannot set nice " + std::to_string(*p.nice) + ": " + std::strerror(errno);
    return {};
#endif
}

std::string prepare_priority(const BoxPriority& p) {
    if (!p.set()) return {};
#if defined(__linux__)
    const unsigned n = std::thread::hardware_concurrency();
    for (int c : p.cpus)
        if (n && static_cast<unsigned>(c) >= n)
            return "priority: cpu " + std::to_string(c) + " does not exist (this machine has " + std::to_string(n) +
                   ")";
    // Try it on a short-lived thread: the calling thread keeps its scheduling
    std::string why;
    std::thread([&] { why = apply_priority(p); }).join();
    if (!why.empty()) return "priority: " + why;
    if (p.lock_memory && mlockall(MCL_CURRENT | MCL_FUTURE) != 0)
        return std::string("priority: cannot lock memory (mlockall): ") + std::strerror(errno) +
               "; raise the memlock limit (/etc/security/limits.conf, Docker: --ulimit memlock=-1)";
    return {};
#else
    const std::string why = apply_priority(p);
    return why.empty() ? std::string() : "priority: " + why;
#endif
}

}  // namespace fw
