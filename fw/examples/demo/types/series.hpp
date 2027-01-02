#pragma once
// Series: written by fw scaffold. It is a port's or a resource's type as demo/Series.

#include <vector>

#include "fw/fw.hpp"

namespace demo {

struct Series {
    std::vector<double> values;
};

}  // namespace demo

FW_REGISTER_TYPE(demo::Series, "demo/Series")
