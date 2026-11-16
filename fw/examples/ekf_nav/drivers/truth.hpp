#pragma once
// Ground truth shared by the simulated sensors: the robot drives a circle at constant speed

#include <cmath>
#include <cstdint>
#include <random>

namespace ekf_nav {
struct Truth {
    double x, y, yaw, v, w;
};
inline Truth truth_at(double t, double radius, double speed) {
    const double w = speed / radius, a = w * t;
    return {radius * std::cos(a), radius * std::sin(a), a + M_PI / 2, speed, w};
}
inline double now_s(std::int64_t ns) { return static_cast<double>(ns) * 1e-9; }
}  // namespace ekf_nav
