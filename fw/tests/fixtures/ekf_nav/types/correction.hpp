#pragma once
// Correction: written by fw scaffold. It is a port's or a resource's type as ekf_nav/Correction.

#include "fw/fw.hpp"

namespace ekf_nav {

struct Correction {
    double dx = 0.0;
    double dy = 0.0;
    double dyaw = 0.0;
    int hits = 0;
};

}  // namespace ekf_nav

FW_REGISTER_TYPE(ekf_nav::Correction, "ekf_nav/Correction")
