// SineReplay: plays a recording of SineSource in its place (chapter 05)
#include "fw/fw.hpp"
#include "fw/ros/mcap_driver.hpp"
#include <std_msgs/msg/float64.hpp>

// The graph names the file and each output's channel (file:, topics:)
FW_REGISTER_MCAP_DRIVER(SineReplay, OUTPUTS(("out", std_msgs::msg::Float64, STREAM(1000))));
