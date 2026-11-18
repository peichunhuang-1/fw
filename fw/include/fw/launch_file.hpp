#pragma once

// The ROS 2 launch file of a graph (§5 fw launch, §4.9): one fw_container process per box.

#include <string>

#include "fw/graph_file.hpp"

namespace fw {

// The text of a Python launch file to be written at launch_path. It finds fw_container on the PATH and the graph
// relative to its own location, so it holds no absolute path; each box gets its stop_timeout (plus a margin)
// before launch escalates to SIGTERM, and passes the graph's SHA-256 for fw_container to compare. profile: the
// default of its launch argument profile (§4.3 同機快速連線), given to every fw_container.
std::string launch_file(const GraphFile& graph, const std::string& launch_path, Profile profile = Profile::dev);

// Seconds launch waits after SIGINT before SIGTERM, for a box: its stop_timeout plus room for cleanup and shutdown
double launch_stop_seconds(const BoxSpec& box);

}  // namespace fw
