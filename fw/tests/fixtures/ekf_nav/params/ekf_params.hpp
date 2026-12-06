#pragma once

#include "fw/fw.hpp"

namespace ekf_nav {

struct EkfParams {
    double q_pos = 0;  // no DEFAULT: the file must give it
    double q_yaw = 0;  // no DEFAULT: the file must give it
    double r_odom = 0;  // no DEFAULT: the file must give it
    double r_gps = 0;  // no DEFAULT: the file must give it
    double corr_gain = 0.2;
};

}  // namespace ekf_nav

FW_PARAMS(ekf_nav::EkfParams,
          FIELD(q_pos, RANGE(0, 10)), FIELD(q_yaw, RANGE(0, 10)),
          FIELD(r_odom, RANGE(0.0001, 100)), FIELD(r_gps, RANGE(0.0001, 1000)),
          FIELD(corr_gain, DEFAULT(0.2), RANGE(0, 1)))
