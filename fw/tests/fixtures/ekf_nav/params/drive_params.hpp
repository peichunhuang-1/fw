#pragma once
// DriveParams (step 12): the motors' lag and the speed controller's gains. The wheels' geometry and top speed are
// the robot's hardware (params/drive_geometry.hpp, from robot://).

#include "fw/fw.hpp"

namespace ekf_nav {

struct DriveParams {
    double tau = 0.08;  // s: how fast a motor follows its command
    double kp = 0.6;
    double ki = 4.0;
};

}  // namespace ekf_nav

FW_PARAMS(ekf_nav::DriveParams,
          FIELD(tau, DEFAULT(0.08), RANGE(0, 2)),
          FIELD(kp, DEFAULT(0.6), RANGE(0, 100)),
          FIELD(ki, DEFAULT(4.0), RANGE(0, 100)))
