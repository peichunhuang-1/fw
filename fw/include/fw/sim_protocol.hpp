#pragma once

// The simulator protocol's constants (sim-protocol.md): its versions, its topics with their QoS, and where the robot
// repositories are. A box's connection to the world (fw/ros/sim_world.hpp), fw sim world and the graph file reader
// use these. The mock world (tools/fw_sim_mock.py) has the same values, and tests/check_sim_protocol.py compares the
// two with the table of sim-protocol.md (zh and en).

#include <cstddef>

namespace fw::sim_protocol {

inline constexpr int proto = 1;  // "proto" in every control message
// The format of a robot description (robot.yaml's fw_robot:): the newest, and the oldest that is read too. From 2 on a
// reader skips an entry whose kind it does not know, with a warning, so a new kind does not raise it.
inline constexpr int fw_robot = 2;
inline constexpr int fw_robot_oldest = 1;

// A topic of the protocol. All are reliable; a latched one is transient_local, the others volatile.
struct Topic {
    const char* name;
    bool latched;
    std::size_t depth;
};
inline constexpr Topic world{"/fw_sim/world", true, 1};        // world -> fw: what the world is (op world)
inline constexpr Topic hello{"/fw_sim/hello", true, 100};      // fw -> world: hello, bye
inline constexpr Topic control{"/fw_sim/control", false, 10};  // world -> fw: reset, start
inline constexpr Topic status{"/fw_sim/status", false, 100};   // fw -> world: ready
inline constexpr Topic step{"/fw_sim/step", true, 1};          // world -> fw: step (lockstep)
inline constexpr Topic done{"/fw_sim/done", false, 100};       // fw -> world: done (lockstep)
inline constexpr Topic clock{"/clock", false, 1};              // world -> fw: rosgraph_msgs/msg/Clock

// The robots root: the folder of every robot repository, mounted read-only here
// on both sides, each robot at <robots_root>/<its robot.yaml's name>. On the host, shared robots and worlds live under
// $HOME/<host_assets_rel>/{robots,worlds}, managed by fw_sim.
inline constexpr const char* robots_root = "/robots";
inline constexpr const char* host_assets_rel = ".local/share/fw/assets";
inline constexpr const char* host_robots_rel = ".local/share/fw/assets/robots";
inline constexpr const char* host_worlds_rel = ".local/share/fw/assets/worlds";

}  // namespace fw::sim_protocol
