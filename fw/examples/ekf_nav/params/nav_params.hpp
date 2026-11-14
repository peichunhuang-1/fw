#pragma once

#include <string>

#include "fw/fw.hpp"

namespace nav {

struct SimParams {
    double rate = 100;         // samples per second
    double radius = 10;        // the robot drives a circle of this radius
    double speed = 1;          // m/s
    double noise = 0.01;
    int points = 0;            // lidar only
    double dropout_every = 0;  // gps only: seconds between 3 s outages (0: never)
};

struct EkfParams {
    double q_pos = 0.01;
    double q_yaw = 0.001;
    double r_odom = 0.05;
    double r_gps = 1.0;
    double corr_gain = 0.2;
};

struct KeyframeParams {
    double min_dist = 1.0;
    int loop_every = 40;
};

struct MissionParams {
    double drain_per_s = 0.5;
    double charge_per_s = 5.0;
};

struct ChaosParams {
    double crash_after_s = 0;  // 0: never
};

}  // namespace nav

FW_PARAMS(nav::SimParams,
          FIELD(rate, RANGE(0.1, 2000), DESC("samples per second")),
          FIELD(radius, DEFAULT(10.0), RANGE(1, 1000)),
          FIELD(speed, DEFAULT(1.0), RANGE(0, 10)),
          FIELD(noise, DEFAULT(0.01), RANGE(0, 1)),
          FIELD(points, DEFAULT(0), RANGE(0, 200000)),
          FIELD(dropout_every, DEFAULT(0.0), RANGE(0, 100000)))
FW_PARAMS(nav::EkfParams,
          FIELD(q_pos, RANGE(0, 10)), FIELD(q_yaw, RANGE(0, 10)),
          FIELD(r_odom, RANGE(0.0001, 100)), FIELD(r_gps, RANGE(0.0001, 1000)),
          FIELD(corr_gain, DEFAULT(0.2), RANGE(0, 1)))
FW_PARAMS(nav::KeyframeParams,
          FIELD(min_dist, DEFAULT(1.0), RANGE(0.01, 100)),
          FIELD(loop_every, DEFAULT(40), RANGE(1, 100000)))
FW_PARAMS(nav::MissionParams,
          FIELD(drain_per_s, RANGE(0, 100)),
          FIELD(charge_per_s, RANGE(0, 100)))
FW_PARAMS(nav::ChaosParams, FIELD(crash_after_s, DEFAULT(0.0), RANGE(0, 1000000)))
