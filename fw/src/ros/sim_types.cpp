// The message types of the simulator protocol's sensor kinds (sim-protocol.md): a block that exists only in the
// simulated world (targets: [sim]) has ports of these types, made from its bindings (fw::world_type).

#include <nav_msgs/msg/odometry.hpp>
#include <sensor_msgs/msg/camera_info.hpp>
#include <sensor_msgs/msg/image.hpp>
#include <sensor_msgs/msg/imu.hpp>
#include <sensor_msgs/msg/joint_state.hpp>
#include <sensor_msgs/msg/laser_scan.hpp>
#include <sensor_msgs/msg/nav_sat_fix.hpp>
#include <sensor_msgs/msg/point_cloud2.hpp>

#include "fw/register.hpp"
#include "fw/registry.hpp"

namespace {

template <class T>
void add() {
    fw::OutputPortDesc o;
    const auto t = fw::type_info<T>();
    o.type = t.id;
    o.wire = t.wire;
    o.stamped = t.stamped;
    o.codec = fw::detail::codec_for<T>();
    fw::add_world_type(std::move(o));
}

const bool added = [] {
    add<sensor_msgs::msg::Imu>();
    add<sensor_msgs::msg::Image>();
    add<sensor_msgs::msg::CameraInfo>();
    add<sensor_msgs::msg::PointCloud2>();
    add<sensor_msgs::msg::LaserScan>();
    add<sensor_msgs::msg::JointState>();
    add<nav_msgs::msg::Odometry>();
    add<sensor_msgs::msg::NavSatFix>();  // gps
    return true;
}();

}  // namespace
