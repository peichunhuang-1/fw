#pragma once

#include "fw/fw.hpp"

namespace ekf_nav {

struct ChaosParams {
    double crash_after_s = 0;  // 0: never
};

}  // namespace ekf_nav

FW_PARAMS(ekf_nav::ChaosParams, FIELD(crash_after_s, DEFAULT(0.0), RANGE(0, 1000000)))
