#pragma once
// RangeParams: written by fw scaffold. Its FW_PARAMS is the form of its YAML (fw/params.hpp).

#include "fw/fw.hpp"

namespace demo {

struct RangeParams {
    double limit = 1.0;
};

}  // namespace demo

FW_PARAMS(demo::RangeParams,
          FIELD(limit, DEFAULT(1.0), RANGE(0, 1000), DESC("the largest value, and the smallest with a minus")))
