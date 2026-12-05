#include "threads.hpp"

#include <atomic>
#include <fstream>
#include <pthread.h>
#include <string>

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
    std::ifstream f("/proc/self/status");
    std::string line;
    while (std::getline(f, line))
        if (line.rfind("Threads:", 0) == 0) return std::stoll(line.substr(8));
    return 0;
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

}  // namespace fw::internal
