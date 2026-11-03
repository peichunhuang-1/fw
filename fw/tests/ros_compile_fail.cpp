// Compile-fail cases for .msg types (§4.5) and ROS boundary blocks (§4.7 §4.12); built only with ROS 2, each case as its own object target.

#include <std_msgs/msg/header.hpp>
#include <std_msgs/msg/int32.hpp>

#include "fw/fw.hpp"

struct Plain {
    int x = 0;
};

#if defined(CASE_register_msg)
FW_REGISTER_TYPE(std_msgs::msg::Int32, "test/Int32")
#elif defined(CASE_wire_without_adapter)
FW_REGISTER_TYPE(Plain, "test/Plain", std_msgs::msg::Header)
#elif defined(CASE_wire_not_msg)
FW_REGISTER_TYPE(Plain, "test/Plain", Plain)
#elif defined(CASE_ros_input_in_process)
FW_REGISTER_ROS_INPUT(bad_in, OUTPUTS(("p", int)));
#elif defined(CASE_ros_output_latest)
FW_REGISTER_ROS_OUTPUT(bad_out, INPUTS(("p", std_msgs::msg::Int32, latest)));
#elif defined(CASE_ros_input_clauses)
FW_REGISTER_ROS_INPUT(bad_in, OUTPUTS(("p", std_msgs::msg::Int32)), INPUTS(("q", std_msgs::msg::Int32, trigger)));
#elif defined(CASE_view_not_msg)
inline void plain_view(const Plain&, Plain&) {}
FW_REGISTER_TYPE(Plain, "test/Plain", VIEW(Plain, &plain_view))
#elif defined(CASE_view_signature)
inline void bad_view(Plain&, std_msgs::msg::Int32&) {}
FW_REGISTER_TYPE(Plain, "test/Plain", VIEW(std_msgs::msg::Int32, &bad_view))
#endif
