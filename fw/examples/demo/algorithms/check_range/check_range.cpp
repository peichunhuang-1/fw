// check_range: reports when a value is outside its limits (chapter 10)
#include <cmath>

#include "fw/fw.hpp"
#include "params/range_params.hpp"
#include <std_msgs/msg/float64.hpp>

namespace {
void check_range(fw::Context& ctx, const std_msgs::msg::Float64& value, const demo::RangeParams& p) {
    if (std::abs(value.data) > p.limit) ctx.report(fw::Health::degraded, "the value is outside its limits");
    else ctx.report(fw::Health::ok, "");
}
}  // namespace

FW_REGISTER_ALGORITHM(check_range,
                      INPUTS(("value", std_msgs::msg::Float64, trigger), ("params", demo::RangeParams, latest)));
