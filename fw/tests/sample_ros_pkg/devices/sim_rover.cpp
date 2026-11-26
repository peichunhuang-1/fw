// The sim target end to end (check_fw_sim.py, sim-protocol.md): a device whose ports are the world's messages, the
// actuator that writes it, and a driver the world stands in for. Their hardware is never there: under the sim target
// bridges take their place, so each of them aborts if it is ever called.

#include <chrono>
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

FW_REGISTER_DEVICE(WheelJs, OUTPUTS(("speeds", JointState)), ON_READ(&WheelJs::read), ON(("cmd", JointState, trigger), &WheelJs::write),
                   PERIOD(std::chrono::milliseconds(10)));
FW_REGISTER_ALGORITHM_CLASS(JsCmd, OUTPUTS(("out", JointState)), ON(("cmd", JointState, trigger), &JsCmd::on_cmd, EMITS("out")),
                            SAFE_STOP(&JsCmd::safe_stop, EMITS("out")));
FW_REGISTER_ALGORITHM_CLASS(JsWave, OUTPUTS(("out", JointState)), ON_PERIOD(std::chrono::milliseconds(20), &JsWave::on_period, EMITS("out")),
                            ON_ACTIVATE(&JsWave::on_activate));
FW_REGISTER_DRIVER(imu_serial, OUTPUTS(("imu", sensor_msgs::msg::Imu)));
FW_REGISTER_ROS_INPUT(js_in, OUTPUTS(("js", JointState)));
FW_REGISTER_ROS_OUTPUT(js_out, INPUTS(("js", JointState, trigger)));
FW_REGISTER_ROS_OUTPUT(imu_out, INPUTS(("imu", sensor_msgs::msg::Imu, trigger)));
FW_REGISTER_ROS_OUTPUT(odom_out, INPUTS(("odom", nav_msgs::msg::Odometry, trigger)));
