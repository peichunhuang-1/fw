// count: how often it was ticked (chapter 07). A BT leaf: it runs in tree files only
#include "fw/fw.hpp"
#include <std_msgs/msg/float64.hpp>

namespace {
fw::bt::Status count(fw::InOut<std::int32_t>& n, std_msgs::msg::Float64& total) {
    if (!n.has_value()) n.emplace(0);
    total.data = ++*n;
    return fw::bt::Status::SUCCESS;
}
}  // namespace

FW_REGISTER_BT_ACTION(count, INPUTS(("n", std::int32_t, inout)), OUTPUTS(("total", std_msgs::msg::Float64)));
