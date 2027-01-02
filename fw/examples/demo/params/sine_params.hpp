#pragma once
// SineParams: written by fw scaffold. Its FW_PARAMS is the form of its YAML (fw/params.hpp).

#include "fw/fw.hpp"

namespace demo {

struct SineParams {
    double amplitude = 1.0;
    double frequency = 1.0;  // Hz
    double rate = 100.0;     // Hz
    int samples = 0;
};

}  // namespace demo

FW_PARAMS(demo::SineParams, FIELD(amplitude, DEFAULT(1.0), RANGE(0, 100)),
          FIELD(frequency, DEFAULT(1.0), RANGE(0.01, 100), UNIT("Hz")),
          FIELD(rate, DEFAULT(100.0), RANGE(1, 1000), UNIT("Hz"), DESC("values a second")),
          FIELD(samples, DEFAULT(0), RANGE(0, 1000000), DESC("ends after so many values; 0: until it is stopped")))
