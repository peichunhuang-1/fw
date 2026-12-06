
#include "fw/fw.hpp"
#include "types/goal.hpp"

namespace {
// The next waypoint of a square patrol
fw::bt::Status next_goal(fw::InOut<int>& index, ekf_nav::Goal& goal) {
    if (!index.has_value()) index.emplace(0);
    static const double wp[4][2] = {{10, 0}, {0, 10}, {-10, 0}, {0, -10}};
    *index = (*index + 1) % 4;
    goal = ekf_nav::Goal{wp[*index][0], wp[*index][1]};
    return fw::bt::Status::SUCCESS;
}
}  // namespace

FW_REGISTER_BT_ACTION(next_goal, INPUTS(("index", int, inout)), OUTPUTS(("goal", ekf_nav::Goal)));
