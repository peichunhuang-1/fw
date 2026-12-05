#pragma once

// Process threads (§4.3 thread budget): the count the configure-time detection and the process check read.

#include <cstdint>
#include <string>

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

}  // namespace fw::internal
