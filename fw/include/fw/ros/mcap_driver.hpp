#pragma once

// The mcap driver: plays .mcap files into fixed ports. The ports are declared at registration; the files,
// the port -> topic binding and the play settings are in the graph:
//
//   FW_REGISTER_MCAP_DRIVER(slam_bag,
//       OUTPUTS(("left", fw::Image), ("right", fw::Image), ("imu", sensor_msgs::msg::Imu)));
//
//   bag: { driver: slam_bag, file: [bags://lidar.mcap, bags://cam.mcap],
//          topics: { left: /cam/left, right: /cam/right, imu: /imu } }
//   edges: [ config://drivers/slam_bag.yaml -> bag.params ]     # play settings; unconnected: the DEFAULTs
//
// Messages go out in log-time order across all files. The envelope stamp: a fw tap channel's publish_time; else the
// message's header.stamp (types with a header, when not zero), else publish_time, else the log time; a recorded fw
// envelope channel is unwrapped (its content type and stamp). It needs use_sim_time: it publishes /clock at each
// message's log time. Play settings (McapPlay, its PARAMS port): `rate` (default 1.0), `lossless` (default false; true:
// each message waits for the box to be idle). It ends with EOS after the last message.
// Built on the mcap library (mcap_vendor), so .mcap only (`ros2 bag convert` turns .db3 into .mcap).

#include <string>

#include "fw/driver.hpp"
#include "fw/params.hpp"
#include "fw/ros_io.hpp"

namespace fw::ros {

// Play settings, the mcap driver's parameters
struct McapPlay {
    double rate = 1.0;
    bool lossless = false;
};

}  // namespace fw::ros

FW_PARAMS(fw::ros::McapPlay, FIELD(rate, DEFAULT(1.0), RANGE(0.001, 1000), DESC("playback speed (1: as recorded)")),
          FIELD(lossless, DEFAULT(false), DESC("wait for the box to be idle before each message: nothing is dropped")))

namespace fw::ros {

void play_mcap(DriverContext& ctx);
std::string check_mcap(const BlockDescriptor& d, const ReplayBinding& binding);

namespace detail {
inline BlockDescriptor as_mcap_driver(BlockDescriptor d) {
    d.kind = BlockKind::driver;
    d.mcap_player = true;
    d.run = &play_mcap;
    d.check_replay = &check_mcap;
    InputPortDesc p;  // PARAMS(McapPlay)
    p.name = "params";
    p.type = type_id<McapPlay>();
    p.trigger = Trigger::latest;
    p.params = &params_schema<McapPlay>();
    d.inputs.push_back(p);
    return d;
}
}  // namespace detail

}  // namespace fw::ros

// Ports need a .msg form (they come from CDR in the files), like a ROS input's
#define FW_REGISTER_MCAP_DRIVER(name, ...) \
    FW_DETAIL_REGISTER(                    \
        ::fw::ros::detail::as_mcap_driver(::fw::detail::build_ros_input(#name FW_DETAIL_CLAUSES(__VA_ARGS__))))
