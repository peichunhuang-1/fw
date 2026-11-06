#pragma once

// fw::Empty represents an event with no payload. Its envelope carries the fw timestamp;
// the ROS std_msgs/msg/Empty wire message has no header or timestamp field.

#include <type_traits>

#include <rclcpp/type_adapter.hpp>
#include <std_msgs/msg/empty.hpp>

#include "fw/type_id.hpp"

namespace fw {

struct Empty {};

}  // namespace fw

template <>
struct rclcpp::TypeAdapter<fw::Empty, std_msgs::msg::Empty> {
    using is_specialized = std::true_type;
    using custom_type = fw::Empty;
    using ros_message_type = std_msgs::msg::Empty;
    static void convert_to_ros_message(const custom_type&, ros_message_type&) {}
    static void convert_to_custom(const ros_message_type&, custom_type&) {}
};

FW_REGISTER_TYPE(fw::Empty, "fw/Empty", std_msgs::msg::Empty)