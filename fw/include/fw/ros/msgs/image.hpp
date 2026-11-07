#pragma once

// fw::Image (§4.5): a cv::Mat with the fields sensor_msgs/Image needs. Inside a box it is passed as is
// (zero copy); across boxes it travels as sensor_msgs/msg/Image through a rclcpp::TypeAdapter (REP 2007),
// converted by cv_bridge. The envelope stamp goes into header.stamp when sent (§4.3), not stored here.

#include <string>
#include <type_traits>

#include <opencv2/core/mat.hpp>
#include <rclcpp/type_adapter.hpp>
#include <sensor_msgs/msg/image.hpp>

#include "fw/type_id.hpp"

namespace fw {

struct Image {
    cv::Mat mat;
    std::string encoding;  // sensor_msgs/image_encodings, e.g. "bgr8", "mono16"; must match mat's type
    std::string frame_id;
};

namespace detail {
// Throw std::invalid_argument when the encoding is unknown or does not match the pixel type
void image_to_ros(const Image& src, sensor_msgs::msg::Image& dst);
void image_from_ros(const sensor_msgs::msg::Image& src, Image& dst);
}  // namespace detail

}  // namespace fw

template <>
struct rclcpp::TypeAdapter<fw::Image, sensor_msgs::msg::Image> {
    using is_specialized = std::true_type;
    using custom_type = fw::Image;
    using ros_message_type = sensor_msgs::msg::Image;
    static void convert_to_ros_message(const custom_type& src, ros_message_type& dst) { fw::detail::image_to_ros(src, dst); }
    static void convert_to_custom(const ros_message_type& src, custom_type& dst) { fw::detail::image_from_ros(src, dst); }
};

FW_REGISTER_TYPE(fw::Image, "fw/Image", sensor_msgs::msg::Image)
