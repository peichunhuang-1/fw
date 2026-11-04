#pragma once

// Box priority (§5): nice or SCHED_FIFO, CPU affinity and locked memory for a box's threads. The container applies
// it to its workers, drivers and timer; fw_container also to the executor's threads (started from a thread that
// applied it, so they inherit it).

#include <string>

#include "fw/container.hpp"

namespace fw {

// Applies the priority to the calling thread (nice, realtime, cpus). Empty on success, otherwise why not.
std::string apply_priority(const BoxPriority& p);

// Checks at configure that the priority can be applied here (platform, permission, CPUs) by trying it on a
// short-lived thread, and locks memory when asked. Empty on success, otherwise the error with how to fix it.
std::string prepare_priority(const BoxPriority& p);

}  // namespace fw
