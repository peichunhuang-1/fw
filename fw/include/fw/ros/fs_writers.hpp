#pragma once

// Built-in writer plugins out:// and state:// (§4.8). BoxNode registers them; a program that runs a Container
// without the ROS boundary calls this first (the linker may drop fw_ros when nothing else in it is used).

namespace fw::ros {

void register_fs_writers();

}  // namespace fw::ros
