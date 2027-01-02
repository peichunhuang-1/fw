// The rule fixtures' ROS boundary blocks (tests/fixtures/rules): a type with a header at the top, and one without, each
// way
#include <sensor_msgs/msg/joint_state.hpp>
#include <std_msgs/msg/bool.hpp>

#include "fw/fw.hpp"
#include "fw/ros_io.hpp"

FW_REGISTER_ROS_INPUT(rules_in, OUTPUTS(("joints", sensor_msgs::msg::JointState), ("flag", std_msgs::msg::Bool)));
FW_REGISTER_ROS_OUTPUT(rules_out, INPUTS(("joints", sensor_msgs::msg::JointState, trigger),
                                         ("flag", std_msgs::msg::Bool, trigger)));
