#pragma once
// Goal: written by fw scaffold. It is a port's or a resource's type as ekf_nav/Goal.

#include "fw/fw.hpp"

namespace ekf_nav {

struct Goal {
    double x = 0.0;
    double y = 0.0;
};

}  // namespace ekf_nav

FW_REGISTER_TYPE(ekf_nav::Goal, "ekf_nav/Goal")
