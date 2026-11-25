#pragma once
// Motors and WheelSpeeds (step 11): a simulated motor controller on a shared serial link, and what it measures.

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "fw/fw.hpp"

namespace ekf_nav {

// Wheel speeds in rad/s, left and right: measured (the encoder) or wanted (the speed controller)
struct WheelSpeeds {
    double left = 0.0;
    double right = 0.0;
};

// The motor controller as a resource: the encoder reads it, the motors write it. Each wheel follows its command as a
// first-order lag with time constant tau; braked holds both at 0 until a command comes.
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

FW_REGISTER_TYPE(ekf_nav::WheelSpeeds, "ekf_nav/WheelSpeeds")
FW_REGISTER_TYPE(ekf_nav::Motors, "ekf_nav/Motors")
