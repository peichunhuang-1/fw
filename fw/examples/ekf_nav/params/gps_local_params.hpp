#pragma once
// GpsLocalParams (step 12): how gps_local finds its origin. It is not configured: it is where the first fixes are.

#include "fw/fw.hpp"

namespace ekf_nav {

struct GpsLocalParams {
    int fixes = 5;       // the origin is the mean of this many fixes
    int min_status = 0;  // a fix counts when its status is at least this (NavSatStatus: -1 none, 0 fix, 1 SBAS, 2 GBAS)
};

}  // namespace ekf_nav

FW_PARAMS(ekf_nav::GpsLocalParams,
          FIELD(fixes, DEFAULT(5), RANGE(1, 1000), DESC("fixes averaged into the origin")),
          FIELD(min_status, DEFAULT(0), RANGE(-1, 2), DESC("the lowest NavSatStatus status a fix may have")))
