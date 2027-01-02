// stamp_sample: a value with its time, as the project's own message (chapter 09)
#include "fw/fw.hpp"
#include <std_msgs/msg/float64.hpp>
#include <demo/msg/sample.hpp>

namespace {
void stamp_sample(fw::Msg<std_msgs::msg::Float64> value, demo::msg::Sample& sample) {
    sample.header.stamp.sec = static_cast<std::int32_t>(value.stamp().ns / 1'000'000'000);
    sample.header.stamp.nanosec = static_cast<std::uint32_t>(value.stamp().ns % 1'000'000'000);
    sample.value = value->data;
}
}  // namespace

FW_REGISTER_ALGORITHM(stamp_sample, INPUTS(("value", std_msgs::msg::Float64, trigger)),
                      OUTPUTS(("sample", demo::msg::Sample)));
