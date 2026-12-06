#pragma once
// The TypeAdapter of ekf_nav/MotorCommand: written by fw scaffold --kind adapter.
// types/motors.hpp includes it after the struct, before its FW_REGISTER_TYPE (which names sensor_msgs::msg::JointState):
// it needs ekf_nav::MotorCommand declared, and does not include its header.

#include <stdexcept>
#include <type_traits>

#include <sensor_msgs/msg/joint_state.hpp>
#include <rclcpp/type_adapter.hpp>

#include "types/wheel_speeds_ros.hpp"

// ekf_nav/MotorCommand <-> sensor_msgs/msg/JointState (REP 2007):
// ekf_nav/MotorCommand crosses boxes and the sim bridges as this message.
// To the world: the wheels' velocities, and 0 on all four when braked. From it (a JointState has no brake): the
// velocities, not braked. The joints are wheel_speeds_ros.hpp's.
// header.stamp is not set here: fw writes the envelope's stamp into it when sent (§4.3) and reads it back
// when received.
template <>
struct rclcpp::TypeAdapter<ekf_nav::MotorCommand, sensor_msgs::msg::JointState> {
    using is_specialized = std::true_type;
    using custom_type = ekf_nav::MotorCommand;
    using ros_message_type = sensor_msgs::msg::JointState;
    static void convert_to_ros_message(const custom_type& src, ros_message_type& dst) {
        if (src.brake) ekf_nav::wheel_joints::to_ros(0.0, 0.0, dst);
        else ekf_nav::wheel_joints::to_ros(src.speed.left, src.speed.right, dst);
    }
    static void convert_to_custom(const ros_message_type& src, custom_type& dst) {
        ekf_nav::wheel_joints::from_ros(src, dst.speed.left, dst.speed.right);
        dst.brake = false;
    }
};
