
#include "fw/fw.hpp"

namespace {
fw::bt::Status battery_ok(const double& level, const double& min) {
    return level >= min ? fw::bt::Status::SUCCESS : fw::bt::Status::FAILURE;
}
}  // namespace

FW_REGISTER_BT_CONDITION(battery_ok, INPUTS(("level", double, latest), ("min", double, latest)));
