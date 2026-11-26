// The sim target end to end (check_fw_sim.py, sim-protocol.md): a device whose ports are the world's messages, the
// actuator that writes it, and a driver the world stands in for. Their hardware is never there: under the sim target
// bridges take their place, so each of them aborts if it is ever called.

#include <chrono>
#include <cstdlib>

#include <nav_msgs/msg/odometry.hpp>
#include <sensor_msgs/msg/imu.hpp>
#include <sensor_msgs/msg/joint_state.hpp>

#include "fw/fw.hpp"
#include "fw/ros_io.hpp"

namespace {
using JointState = sensor_msgs::msg::JointState;

struct WheelJs {
    void read(fw::ReadContext&) { std::abort(); }
    void write(const JointState&) { std::abort(); }
};

// Sends its command on; stops the wheels with zero velocities
struct JsCmd {
    void on_cmd(const JointState& c, fw::Optional<JointState>& out) { out = c; }
    void safe_stop(fw::StopReason, fw::Optional<JointState>& out) {
        JointState z;
        z.name = {"fl", "fr", "rl", "rr"};
        z.velocity = {0, 0, 0, 0};
        out = z;
    }
};

void imu_serial(fw::DriverContext&) { std::abort(); }
}  // namespace

FW_REGISTER_DEVICE(WheelJs, OUTPUTS(("speeds", JointState)), ON_READ(&WheelJs::read), ON(("cmd", JointState, trigger), &WheelJs::write),
                   PERIOD(std::chrono::milliseconds(10)));
FW_REGISTER_ALGORITHM_CLASS(JsCmd, OUTPUTS(("out", JointState)), ON(("cmd", JointState, trigger), &JsCmd::on_cmd, EMITS("out")),
                            SAFE_STOP(&JsCmd::safe_stop, EMITS("out")));
FW_REGISTER_DRIVER(imu_serial, OUTPUTS(("imu", sensor_msgs::msg::Imu)));
FW_REGISTER_ROS_INPUT(js_in, OUTPUTS(("js", JointState)));
FW_REGISTER_ROS_OUTPUT(js_out, INPUTS(("js", JointState, trigger)));
FW_REGISTER_ROS_OUTPUT(imu_out, INPUTS(("imu", sensor_msgs::msg::Imu, trigger)));
FW_REGISTER_ROS_OUTPUT(odom_out, INPUTS(("odom", nav_msgs::msg::Odometry, trigger)));
