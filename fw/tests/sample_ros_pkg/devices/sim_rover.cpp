// The sim target end to end (check_fw_sim.py, sim-protocol.md): a device whose ports are the world's messages, the
// actuator that writes it, and a driver the world stands in for. Their hardware is never there: under the sim target
// bridges take their place, so each of them aborts if it is ever called.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <thread>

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

// Sends its command on; stops the wheels with zero velocities. FW_SIM_TEST_JITTER=1: each command takes 0-3 ms more,
// as on a slower or busier machine (lockstep's results do not depend on it)
struct JsCmd {
    void on_cmd(const JointState& c, fw::Optional<JointState>& out) {
        static const bool jitter = std::getenv("FW_SIM_TEST_JITTER") != nullptr;
        if (jitter) std::this_thread::sleep_for(std::chrono::microseconds(std::rand() % 3000));
        out = c;
    }
    void safe_stop(fw::StopReason, fw::Optional<JointState>& out) {
        JointState z;
        z.name = {"fl", "fr", "rl", "rr"};
        z.velocity = {0, 0, 0, 0};
        out = z;
    }
};

void imu_serial(fw::DriverContext&) { std::abort(); }
}  // namespace

// The rover's geometry, from its robot.yaml hardware:: the closed loop's wheel radius and track
struct RoverGeometry {
    double wheel_radius = 0;
    double track = 0;
};
FW_HARDWARE(RoverGeometry, FIELD(wheel_radius, UNIT("m")), FIELD(track, UNIT("m")))

namespace {

// The closed loop (check_fw_isaac.py s5): drives the rover 1 m ahead of where it starts, from the world's ground truth,
// by its four wheel speeds (a differential drive: its wheel radius and track are the rover's hardware, 0.06 m and 0.34
// m in its robot.yaml). A P controller on the distance left along the starting heading, and one on the heading. Within
// 2 cm it stops and holds the wheels at 0, until it is more than 8 cm off again (so it does not chatter about the
// goal). check_fw_isaac.py computes the same in Python (s7): keep the two alike.
struct GoAhead {
    static constexpr double kGoal = 1.0;
    static constexpr double kGain = 1.0, kYawGain = 2.0, kMaxSpeed = 0.3, kNear = 0.02, kOff = 0.08;
    bool started = false, holding = false;
    double x0 = 0, y0 = 0, yaw0 = 0;
    static double yaw_of(const nav_msgs::msg::Odometry& m) {
        const auto& q = m.pose.pose.orientation;
        return std::atan2(2 * (q.w * q.z + q.x * q.y), 1 - 2 * (q.y * q.y + q.z * q.z));
    }
    static JointState wheels(double left, double right) {
        JointState c;
        c.name = {"fl", "fr", "rl", "rr"};
        c.velocity = {left, right, left, right};
        return c;
    }
    void on_activate() { started = false, holding = false; }  // a world that starts over: from where the rover is then
    void on_pose(const nav_msgs::msg::Odometry& m, const RoverGeometry& hw, fw::Optional<JointState>& out) {
        const auto& p = m.pose.pose.position;
        if (!started) started = true, x0 = p.x, y0 = p.y, yaw0 = yaw_of(m);
        const double along = (p.x - x0) * std::cos(yaw0) + (p.y - y0) * std::sin(yaw0);
        const double left_to_go = kGoal - along;
        holding = holding ? std::abs(left_to_go) <= kOff : std::abs(left_to_go) < kNear;
        const double v = holding ? 0.0 : std::clamp(kGain * left_to_go, -kMaxSpeed, kMaxSpeed);
        const double yaw_err = std::remainder(yaw0 - yaw_of(m), 2 * M_PI);
        const double w = v == 0.0 ? 0.0 : kYawGain * yaw_err;
        out = wheels((v - w * hw.track / 2) / hw.wheel_radius, (v + w * hw.track / 2) / hw.wheel_radius);
        out->header.stamp = m.header.stamp;  // the truth it answers (check_fw_isaac.py s7 pairs them); a stop has 0
    }
    void safe_stop(fw::StopReason, fw::Optional<JointState>& out) {
        out = wheels(0, 0);
        out->header.frame_id = "stop";  // told from an answer of 0 (check_fw_isaac.py s7)
    }
};

// A command that only depends on how many periods passed: under lockstep the whole loop (this, the actuator, the
// world, the device's reads) gives the same values every run
struct JsWave {
    int n = 0;
    void on_activate() { n = 0; }  // a world that starts over starts the wave over too
    void on_period(fw::Optional<JointState>& out) {
        JointState c;
        c.name = {"fl", "fr", "rl", "rr"};
        const double v = 0.1 * ((n++ % 7) - 3);
        c.velocity = {v, v, v, v};
        out = c;
    }
};
}  // namespace

FW_REGISTER_DEVICE(WheelJs, OUTPUTS(("speeds", JointState)), ON_READ(&WheelJs::read),
                   ON(("cmd", JointState, trigger), &WheelJs::write), PERIOD(std::chrono::milliseconds(10)));
FW_REGISTER_ALGORITHM_CLASS(JsCmd, OUTPUTS(("out", JointState)),
                            ON(("cmd", JointState, trigger), &JsCmd::on_cmd, EMITS("out")),
                            SAFE_STOP(&JsCmd::safe_stop, EMITS("out")));
FW_REGISTER_ALGORITHM_CLASS(JsWave, OUTPUTS(("out", JointState)),
                            ON_PERIOD(std::chrono::milliseconds(20), &JsWave::on_period, EMITS("out")),
                            ON_ACTIVATE(&JsWave::on_activate));
FW_REGISTER_ALGORITHM_CLASS(GoAhead, INPUTS(("hw", RoverGeometry, latest)), OUTPUTS(("out", JointState)),
                            ON(("pose", nav_msgs::msg::Odometry, trigger), &GoAhead::on_pose, USES("hw"), EMITS("out")),
                            SAFE_STOP(&GoAhead::safe_stop, EMITS("out")), ON_ACTIVATE(&GoAhead::on_activate));
FW_REGISTER_DRIVER(imu_serial, OUTPUTS(("imu", sensor_msgs::msg::Imu)));
FW_REGISTER_ROS_INPUT(js_in, OUTPUTS(("js", JointState)));
FW_REGISTER_ROS_OUTPUT(js_out, INPUTS(("js", JointState, trigger)));
FW_REGISTER_ROS_OUTPUT(imu_out, INPUTS(("imu", sensor_msgs::msg::Imu, trigger)));
FW_REGISTER_ROS_OUTPUT(odom_out, INPUTS(("odom", nav_msgs::msg::Odometry, trigger)));
