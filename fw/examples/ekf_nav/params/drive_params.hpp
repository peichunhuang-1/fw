#pragma once
// DriveParams (step 11): the wheels' geometry, the motors' lag and the speed controller's gains.

#include "fw/fw.hpp"

namespace ekf_nav {

struct DriveParams {
    double wheel_radius = 0.1;  // m
    double track = 0.5;         // m between the wheels
    double max_speed = 30.0;    // rad/s at a wheel
    double tau = 0.08;          // s: how fast a motor follows its command
    double kp = 0.6;
    double ki = 4.0;
};

}  // namespace ekf_nav

FW_PARAMS(ekf_nav::DriveParams,
          FIELD(wheel_radius, DEFAULT(0.1), RANGE(0.01, 1)),
          FIELD(track, DEFAULT(0.5), RANGE(0.05, 5)),
          FIELD(max_speed, DEFAULT(30.0), RANGE(0, 200)),
          FIELD(tau, DEFAULT(0.08), RANGE(0, 2)),
          FIELD(kp, DEFAULT(0.6), RANGE(0, 100)),
          FIELD(ki, DEFAULT(4.0), RANGE(0, 100)))
