// beyond: whether a value is above, or below, a limit (chapter 07). A BT leaf: it runs in tree files only
#include "fw/fw.hpp"
#include <std_msgs/msg/float64.hpp>
#include "types/side.hpp"

namespace {
fw::bt::Status beyond(const std_msgs::msg::Float64& value, const double& limit, const demo::Side& side) {
    const bool is = side == demo::Side::ABOVE ? value.data > limit : value.data < limit;
    return is ? fw::bt::Status::SUCCESS : fw::bt::Status::FAILURE;
}
}  // namespace

FW_REGISTER_BT_CONDITION(beyond, INPUTS(("value", std_msgs::msg::Float64, latest), ("limit", double, latest),
                                        ("side", demo::Side, latest)));
