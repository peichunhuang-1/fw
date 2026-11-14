#include <nav_msgs/msg/odometry.hpp>
#include <sensor_msgs/msg/imu.hpp>
#include <sensor_msgs/msg/nav_sat_fix.hpp>
#include <sensor_msgs/msg/point_cloud2.hpp>

#include "fw/ros/mcap_driver.hpp"

// The same ports, types and STREAM as the four simulated sensors
FW_REGISTER_MCAP_DRIVER(sense_bag,
    OUTPUTS(("imu", sensor_msgs::msg::Imu, STREAM(800)),
            ("odom", nav_msgs::msg::Odometry, STREAM(200)),
            ("fix", sensor_msgs::msg::NavSatFix, STREAM(16)),
            ("cloud", sensor_msgs::msg::PointCloud2)));
