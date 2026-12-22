// The IMU example's box as a ROS 2 LifecycleNode. Drive it with the standard lifecycle services:
//   ros2 lifecycle set /demo configure
//   ros2 lifecycle set /demo activate
//   ros2 lifecycle set /demo deactivate

#include <rclcpp/rclcpp.hpp>

#include "fw/ros/box_node.hpp"
#include "imu_blocks.hpp"

int main(int argc, char** argv) {
    rclcpp::init(argc, argv);
    auto node = std::make_shared<fw::ros::BoxNode>(imu_graph());
    rclcpp::spin(node->get_node_base_interface());
    rclcpp::shutdown();
    return 0;
}
