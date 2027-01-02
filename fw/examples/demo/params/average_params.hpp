#pragma once
// AverageParams: written by fw scaffold. Its FW_PARAMS is the form of its YAML (fw/params.hpp).

#include "fw/fw.hpp"

namespace demo {

struct AverageParams {
    int window = 5;
};

}  // namespace demo

FW_PARAMS(demo::AverageParams, FIELD(window, DEFAULT(5), RANGE(1, 1000), DESC("how many values the average is of")))
