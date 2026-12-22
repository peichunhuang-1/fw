#pragma once

// fw types for std_msgs. fw::Empty is an event with no payload; ROS Empty has no header, so a message arriving from
// outside is stamped with the ROS clock on reception.

#include <cstdint>
#include <string>
#include <vector>

#include <std_msgs/msg/bool.hpp>
#include <std_msgs/msg/byte.hpp>
#include <std_msgs/msg/byte_multi_array.hpp>
#include <std_msgs/msg/char.hpp>
#include <std_msgs/msg/color_rgba.hpp>
#include <std_msgs/msg/empty.hpp>
#include <std_msgs/msg/float32.hpp>
#include <std_msgs/msg/float32_multi_array.hpp>
#include <std_msgs/msg/float64.hpp>
#include <std_msgs/msg/float64_multi_array.hpp>
#include <std_msgs/msg/header.hpp>
#include <std_msgs/msg/int16.hpp>
#include <std_msgs/msg/int16_multi_array.hpp>
#include <std_msgs/msg/int32.hpp>
#include <std_msgs/msg/int32_multi_array.hpp>
#include <std_msgs/msg/int64.hpp>
#include <std_msgs/msg/int64_multi_array.hpp>
#include <std_msgs/msg/int8.hpp>
#include <std_msgs/msg/int8_multi_array.hpp>
#include <std_msgs/msg/multi_array_dimension.hpp>
#include <std_msgs/msg/multi_array_layout.hpp>
#include <std_msgs/msg/string.hpp>
#include <std_msgs/msg/u_int16.hpp>
#include <std_msgs/msg/u_int16_multi_array.hpp>
#include <std_msgs/msg/u_int32.hpp>
#include <std_msgs/msg/u_int32_multi_array.hpp>
#include <std_msgs/msg/u_int64.hpp>
#include <std_msgs/msg/u_int64_multi_array.hpp>
#include <std_msgs/msg/u_int8.hpp>
#include <std_msgs/msg/u_int8_multi_array.hpp>

#include "fw/ros/msgs/detail.hpp"

namespace fw {

struct Empty {};
// stamp is payload here: see msgs/detail.hpp
struct Header {
    Time stamp;
    std::string frame_id;
};
struct Bool {
    bool data = false;
};
struct Byte {
    std::uint8_t data = 0;
};
struct Char {
    std::uint8_t data = 0;
};
struct Int8 {
    std::int8_t data = 0;
};
struct Int16 {
    std::int16_t data = 0;
};
struct Int32 {
    std::int32_t data = 0;
};
struct Int64 {
    std::int64_t data = 0;
};
struct UInt8 {
    std::uint8_t data = 0;
};
struct UInt16 {
    std::uint16_t data = 0;
};
struct UInt32 {
    std::uint32_t data = 0;
};
struct UInt64 {
    std::uint64_t data = 0;
};
struct Float32 {
    float data = 0;
};
struct Float64 {
    double data = 0;
};
struct String {
    std::string data;
};
struct ColorRGBA {
    float r = 0, g = 0, b = 0, a = 0;
};
struct MultiArrayDimension {
    std::string label;
    std::uint32_t size = 0, stride = 0;
};
struct MultiArrayLayout {
    std::vector<MultiArrayDimension> dim;
    std::uint32_t data_offset = 0;
};
struct ByteMultiArray {
    MultiArrayLayout layout;
    std::vector<std::uint8_t> data;
};
struct Int8MultiArray {
    MultiArrayLayout layout;
    std::vector<std::int8_t> data;
};
struct Int16MultiArray {
    MultiArrayLayout layout;
    std::vector<std::int16_t> data;
};
struct Int32MultiArray {
    MultiArrayLayout layout;
    std::vector<std::int32_t> data;
};
struct Int64MultiArray {
    MultiArrayLayout layout;
    std::vector<std::int64_t> data;
};
struct UInt8MultiArray {
    MultiArrayLayout layout;
    std::vector<std::uint8_t> data;
};
struct UInt16MultiArray {
    MultiArrayLayout layout;
    std::vector<std::uint16_t> data;
};
struct UInt32MultiArray {
    MultiArrayLayout layout;
    std::vector<std::uint32_t> data;
};
struct UInt64MultiArray {
    MultiArrayLayout layout;
    std::vector<std::uint64_t> data;
};
struct Float32MultiArray {
    MultiArrayLayout layout;
    std::vector<float> data;
};
struct Float64MultiArray {
    MultiArrayLayout layout;
    std::vector<double> data;
};

}  // namespace fw

FW_ROS_MESSAGE(Empty, std_msgs::msg::Empty)
FW_ROS_MESSAGE(Header, std_msgs::msg::Header, stamp, frame_id)
FW_ROS_MESSAGE(Bool, std_msgs::msg::Bool, data)
FW_ROS_MESSAGE(Byte, std_msgs::msg::Byte, data)
FW_ROS_MESSAGE(Char, std_msgs::msg::Char, data)
FW_ROS_MESSAGE(Int8, std_msgs::msg::Int8, data)
FW_ROS_MESSAGE(Int16, std_msgs::msg::Int16, data)
FW_ROS_MESSAGE(Int32, std_msgs::msg::Int32, data)
FW_ROS_MESSAGE(Int64, std_msgs::msg::Int64, data)
FW_ROS_MESSAGE(UInt8, std_msgs::msg::UInt8, data)
FW_ROS_MESSAGE(UInt16, std_msgs::msg::UInt16, data)
FW_ROS_MESSAGE(UInt32, std_msgs::msg::UInt32, data)
FW_ROS_MESSAGE(UInt64, std_msgs::msg::UInt64, data)
FW_ROS_MESSAGE(Float32, std_msgs::msg::Float32, data)
FW_ROS_MESSAGE(Float64, std_msgs::msg::Float64, data)
FW_ROS_MESSAGE(String, std_msgs::msg::String, data)
FW_ROS_MESSAGE(ColorRGBA, std_msgs::msg::ColorRGBA, r, g, b, a)
FW_ROS_MESSAGE(MultiArrayDimension, std_msgs::msg::MultiArrayDimension, label, size, stride)
FW_ROS_MESSAGE(MultiArrayLayout, std_msgs::msg::MultiArrayLayout, dim, data_offset)
FW_ROS_MESSAGE(ByteMultiArray, std_msgs::msg::ByteMultiArray, layout, data)
FW_ROS_MESSAGE(Int8MultiArray, std_msgs::msg::Int8MultiArray, layout, data)
FW_ROS_MESSAGE(Int16MultiArray, std_msgs::msg::Int16MultiArray, layout, data)
FW_ROS_MESSAGE(Int32MultiArray, std_msgs::msg::Int32MultiArray, layout, data)
FW_ROS_MESSAGE(Int64MultiArray, std_msgs::msg::Int64MultiArray, layout, data)
FW_ROS_MESSAGE(UInt8MultiArray, std_msgs::msg::UInt8MultiArray, layout, data)
FW_ROS_MESSAGE(UInt16MultiArray, std_msgs::msg::UInt16MultiArray, layout, data)
FW_ROS_MESSAGE(UInt32MultiArray, std_msgs::msg::UInt32MultiArray, layout, data)
FW_ROS_MESSAGE(UInt64MultiArray, std_msgs::msg::UInt64MultiArray, layout, data)
FW_ROS_MESSAGE(Float32MultiArray, std_msgs::msg::Float32MultiArray, layout, data)
FW_ROS_MESSAGE(Float64MultiArray, std_msgs::msg::Float64MultiArray, layout, data)
