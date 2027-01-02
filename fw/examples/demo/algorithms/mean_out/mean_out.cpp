// mean_out: the average, for everyone outside the graph (chapter 08). The graph names the topic
#include "fw/fw.hpp"
#include "fw/ros_io.hpp"
#include <std_msgs/msg/float64.hpp>

FW_REGISTER_ROS_OUTPUT(mean_out, INPUTS(("mean", std_msgs::msg::Float64, trigger)));
