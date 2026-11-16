#pragma once
// A lidar scan in the map frame, with the pose it was placed by

#include <vector>

#include "fw/fw.hpp"
#include "types/ekf_state.hpp"

namespace ekf_nav {

struct Scan {
    std::vector<float> xy;  // x0 y0 x1 y1 ...
    EkfState at;
};

}  // namespace ekf_nav

FW_REGISTER_TYPE(ekf_nav::Scan, "ekf_nav/Scan")
