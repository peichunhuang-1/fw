#pragma once

#include "fw/fw.hpp"

namespace ekf_nav {

struct MissionParams {
    double drain_per_s = 0;  // no DEFAULT: the file must give it
    double charge_per_s = 0;  // no DEFAULT: the file must give it
};

}  // namespace ekf_nav

FW_PARAMS(ekf_nav::MissionParams,
          FIELD(drain_per_s, RANGE(0, 100)),
          FIELD(charge_per_s, RANGE(0, 100)))
