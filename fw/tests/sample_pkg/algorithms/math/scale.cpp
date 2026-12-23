#include "fw/fw.hpp"

namespace {
void scale(const int& x, const double& gain, double& y) { y = x * gain; }
}  // namespace

FW_REGISTER_ALGORITHM(scale, INPUTS(("x", int, trigger, QUEUE(4, drop_newest)), ("gain", double, latest, INIT(2.0))),
                      OUTPUTS(("y", double, STREAM(8))), OPTIONS(THREADS(2), MAX_WAIT(fw::unbounded)));
