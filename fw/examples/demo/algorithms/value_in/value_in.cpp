// value_in: values from outside the graph (chapter 08). The graph names the topic (topics: { value: <topic> })
#include "fw/fw.hpp"
#include "fw/ros_io.hpp"
#include <std_msgs/msg/float64.hpp>

FW_REGISTER_ROS_INPUT(value_in, OUTPUTS(("value", std_msgs::msg::Float64)));
