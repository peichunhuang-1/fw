#pragma once
// Motors (step 11): what the wheels measure and are told, and the simulated motor controller behind the device
// WheelBus.

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "fw/fw.hpp"

namespace ekf_nav {

// Wheel speeds in rad/s, left and right: measured (what WheelBus reads) or wanted (the speed controller)
struct WheelSpeeds {
    double left = 0.0;
    double right = 0.0;
};

// What WheelMotors sends the device: the wheel speeds, and whether to brake
struct MotorCommand {
    WheelSpeeds speed;
    bool brake = false;
};

// The simulated motor controller: each wheel follows its command as a first-order lag with time constant tau; braked
// holds both at 0 until a command comes. On the robot this is the controller at the end of the serial link.
struct Motors {
    WheelSpeeds command;
    WheelSpeeds speed;
    bool braked = false;
    std::int64_t last_ns = 0;  // ROS time of the last advance

    void advance(std::int64_t now_ns, double tau) {
        const double dt = last_ns == 0 ? 0.0 : std::clamp((now_ns - last_ns) * 1e-9, 0.0, 0.1);
        last_ns = now_ns;
        const double k = tau > 0 ? 1.0 - std::exp(-dt / tau) : 1.0;
        const WheelSpeeds want = braked ? WheelSpeeds{} : command;
        speed.left += (want.left - speed.left) * k;
        speed.right += (want.right - speed.right) * k;
    }
};

}  // namespace ekf_nav

// Across boxes and to a simulated world, both are the wheels' sensor_msgs/JointState (their TypeAdapters)
#include "types/wheel_speeds_ros.hpp"
#include "types/motor_command_ros.hpp"
FW_REGISTER_TYPE(ekf_nav::WheelSpeeds, "ekf_nav/WheelSpeeds", sensor_msgs::msg::JointState)
FW_REGISTER_TYPE(ekf_nav::MotorCommand, "ekf_nav/MotorCommand", sensor_msgs::msg::JointState)
