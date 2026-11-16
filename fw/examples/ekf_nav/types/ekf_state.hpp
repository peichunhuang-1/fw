#pragma once
// EkfState: written by fw scaffold. It is a port's or a resource's type as ekf_nav/EkfState.

#include <cstdint>

#include "fw/fw.hpp"

namespace ekf_nav {

struct EkfState {
    double x = 0.0;
    double y = 0.0;
    double yaw = 0.0;
    double v = 0.0;
    double cov[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};  // of x, y, yaw
    std::uint64_t updates = 0;
};

}  // namespace ekf_nav

FW_REGISTER_TYPE(ekf_nav::EkfState, "ekf_nav/EkfState")
