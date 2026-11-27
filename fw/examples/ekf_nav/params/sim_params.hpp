#pragma once

#include "fw/fw.hpp"

namespace ekf_nav {

struct SimParams {
    double rate = 0;  // no DEFAULT: the file must give it
    double radius = 10;        // the robot drives a circle of this radius
    double speed = 1;          // m/s
    double noise = 0.01;
    int points = 0;            // lidar only
    double dropout_every = 0;  // gps only: seconds between 3 s outages (0: never)
    double site_lat = 47.3977;  // gps only: where on Earth the simulated circle's centre is (WGS84 degrees)
    double site_lon = 8.5456;
};

}  // namespace ekf_nav

FW_PARAMS(ekf_nav::SimParams,
          FIELD(rate, RANGE(0.1, 2000), DESC("samples per second")),
          FIELD(radius, DEFAULT(10.0), RANGE(1, 1000)),
          FIELD(speed, DEFAULT(1.0), RANGE(0, 10)),
          FIELD(noise, DEFAULT(0.01), RANGE(0, 1)),
          FIELD(points, DEFAULT(0), RANGE(0, 200000)),
          FIELD(dropout_every, DEFAULT(0.0), RANGE(0, 100000)),
          FIELD(site_lat, DEFAULT(47.3977), RANGE(-89, 89), DESC("gps: the simulated site's latitude, degrees")),
          FIELD(site_lon, DEFAULT(8.5456), RANGE(-180, 180), DESC("gps: the simulated site's longitude, degrees")))
