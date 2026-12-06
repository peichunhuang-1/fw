#pragma once
// The TypeAdapter of ekf_nav/WheelSpeeds: written by fw scaffold --kind adapter.
// types/motors.hpp includes it after the struct, before its FW_REGISTER_TYPE (which names sensor_msgs::msg::JointState):
// it needs ekf_nav::WheelSpeeds declared, and does not include its header.

#include <array>
#include <stdexcept>
#include <string>
#include <type_traits>

#include <sensor_msgs/msg/joint_state.hpp>
#include <rclcpp/type_adapter.hpp>

// ekf_nav/WheelSpeeds <-> sensor_msgs/msg/JointState (REP 2007):
// ekf_nav/WheelSpeeds crosses boxes and the sim bridges as this message.
// The four wheels' velocities (rad/s): left to fl and rl, right to fr and rr; back, the mean of each side. A message
// without one of the joints, or without their velocities, throws std::invalid_argument.
// header.stamp is not set here: fw writes the envelope's stamp into it when sent (§4.3) and reads it back
// when received.
namespace ekf_nav::wheel_joints {
// The wheels' joints, in the order a JointState of the robot names them: the left ones are fl and rl, the right ones
// fr and rr. A TypeAdapter is static (it cannot read the graph's parameters), so they are here: they must be the
// joints of the robot's wheels (robot.yaml's joints: and wheels:).
inline const std::array<std::string, 4> kNames = {"fl", "fr", "rl", "rr"};
inline constexpr std::array<bool, 4> kLeft = {true, false, true, false};

// A message of the four wheels' velocities (rad/s): left to fl and rl, right to fr and rr
inline void to_ros(double left, double right, sensor_msgs::msg::JointState& dst) {
    dst.name.assign(kNames.begin(), kNames.end());
    dst.velocity.resize(kNames.size());
    for (std::size_t i = 0; i < kNames.size(); ++i) dst.velocity[i] = kLeft[i] ? left : right;
    dst.position.clear();
    dst.effort.clear();
}

// The mean velocity of each side; throws std::invalid_argument when a joint is missing or has no velocity
inline void from_ros(const sensor_msgs::msg::JointState& src, double& left, double& right) {
    if (src.velocity.size() != src.name.size())
        throw std::invalid_argument("JointState: " + std::to_string(src.name.size()) + " names and " +
                                    std::to_string(src.velocity.size()) + " velocities");
    double sum[2] = {0, 0};
    for (std::size_t j = 0; j < kNames.size(); ++j) {
        std::size_t i = 0;
        while (i < src.name.size() && src.name[i] != kNames[j]) ++i;
        if (i == src.name.size()) throw std::invalid_argument("JointState: no joint " + kNames[j]);
        sum[kLeft[j] ? 0 : 1] += src.velocity[i];
    }
    left = sum[0] / 2;
    right = sum[1] / 2;
}
}  // namespace ekf_nav::wheel_joints

template <>
struct rclcpp::TypeAdapter<ekf_nav::WheelSpeeds, sensor_msgs::msg::JointState> {
    using is_specialized = std::true_type;
    using custom_type = ekf_nav::WheelSpeeds;
    using ros_message_type = sensor_msgs::msg::JointState;
    static void convert_to_ros_message(const custom_type& src, ros_message_type& dst) {
        ekf_nav::wheel_joints::to_ros(src.left, src.right, dst);
    }
    static void convert_to_custom(const ros_message_type& src, custom_type& dst) {
        ekf_nav::wheel_joints::from_ros(src, dst.left, dst.right);
    }
};
