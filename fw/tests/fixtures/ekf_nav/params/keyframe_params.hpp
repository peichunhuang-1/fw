#pragma once

#include "fw/fw.hpp"

namespace ekf_nav {

struct KeyframeParams {
    double min_dist = 1.0;
    int loop_every = 40;
};

}  // namespace ekf_nav

FW_PARAMS(ekf_nav::KeyframeParams,
          FIELD(min_dist, DEFAULT(1.0), RANGE(0.01, 100)),
          FIELD(loop_every, DEFAULT(40), RANGE(1, 100000)))
