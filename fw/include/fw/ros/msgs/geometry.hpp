#pragma once

// fw types for geometry_msgs. Covariances are row-major 6x6: (x, y, z, rotation about x, y, z).

#include <array>
#include <string>
#include <vector>

#include <geometry_msgs/msg/accel.hpp>
#include <geometry_msgs/msg/accel_stamped.hpp>
#include <geometry_msgs/msg/accel_with_covariance.hpp>
#include <geometry_msgs/msg/accel_with_covariance_stamped.hpp>
#include <geometry_msgs/msg/inertia.hpp>
#include <geometry_msgs/msg/inertia_stamped.hpp>
#include <geometry_msgs/msg/point.hpp>
#include <geometry_msgs/msg/point32.hpp>
#include <geometry_msgs/msg/point_stamped.hpp>
#include <geometry_msgs/msg/polygon.hpp>
#include <geometry_msgs/msg/polygon_stamped.hpp>
#include <geometry_msgs/msg/pose.hpp>
#include <geometry_msgs/msg/pose2_d.hpp>
#include <geometry_msgs/msg/pose_array.hpp>
#include <geometry_msgs/msg/pose_stamped.hpp>
#include <geometry_msgs/msg/pose_with_covariance.hpp>
#include <geometry_msgs/msg/pose_with_covariance_stamped.hpp>
#include <geometry_msgs/msg/quaternion.hpp>
#include <geometry_msgs/msg/quaternion_stamped.hpp>
#include <geometry_msgs/msg/transform.hpp>
#include <geometry_msgs/msg/transform_stamped.hpp>
#include <geometry_msgs/msg/twist.hpp>
#include <geometry_msgs/msg/twist_stamped.hpp>
#include <geometry_msgs/msg/twist_with_covariance.hpp>
#include <geometry_msgs/msg/twist_with_covariance_stamped.hpp>
#include <geometry_msgs/msg/vector3.hpp>
#include <geometry_msgs/msg/vector3_stamped.hpp>
#include <geometry_msgs/msg/wrench.hpp>
#include <geometry_msgs/msg/wrench_stamped.hpp>

#include "fw/ros/msgs/detail.hpp"

namespace fw {

using Covariance6 = std::array<double, 36>;

struct Vector3 {
    double x = 0, y = 0, z = 0;
};
struct Vector3Stamped {
    std::string frame_id;
    Vector3 vector;
};
struct Point {
    double x = 0, y = 0, z = 0;
};
struct Point32 {
    float x = 0, y = 0, z = 0;
};
struct PointStamped {
    std::string frame_id;
    Point point;
};
struct Quaternion {
    double x = 0, y = 0, z = 0, w = 1;
};
struct QuaternionStamped {
    std::string frame_id;
    Quaternion quaternion;
};
struct Polygon {
    std::vector<Point32> points;
};
struct PolygonStamped {
    std::string frame_id;
    Polygon polygon;
};
struct Pose {
    Point position;
    Quaternion orientation;
};
struct Pose2D {
    double x = 0, y = 0, theta = 0;
};
struct PoseArray {
    std::string frame_id;
    std::vector<Pose> poses;
};
struct PoseStamped {
    std::string frame_id;
    Pose pose;
};
struct PoseWithCovariance {
    Pose pose;
    Covariance6 covariance{};
};
struct PoseWithCovarianceStamped {
    std::string frame_id;
    PoseWithCovariance pose;
};
struct Transform {
    Vector3 translation;
    Quaternion rotation;
};
struct TransformStamped {
    std::string frame_id;
    std::string child_frame_id;
    Transform transform;
};
struct Twist {
    Vector3 linear, angular;
};
struct TwistStamped {
    std::string frame_id;
    Twist twist;
};
struct TwistWithCovariance {
    Twist twist;
    Covariance6 covariance{};
};
struct TwistWithCovarianceStamped {
    std::string frame_id;
    TwistWithCovariance twist;
};
struct Accel {
    Vector3 linear, angular;
};
struct AccelStamped {
    std::string frame_id;
    Accel accel;
};
struct AccelWithCovariance {
    Accel accel;
    Covariance6 covariance{};
};
struct AccelWithCovarianceStamped {
    std::string frame_id;
    AccelWithCovariance accel;
};
struct Wrench {
    Vector3 force, torque;
};
struct WrenchStamped {
    std::string frame_id;
    Wrench wrench;
};
struct Inertia {
    double m = 0;
    Vector3 com;
    double ixx = 0, ixy = 0, ixz = 0, iyy = 0, iyz = 0, izz = 0;
};
struct InertiaStamped {
    std::string frame_id;
    Inertia inertia;
};

}  // namespace fw

FW_ROS_MESSAGE(Vector3, geometry_msgs::msg::Vector3, x, y, z)
FW_ROS_STAMPED_MESSAGE(Vector3Stamped, geometry_msgs::msg::Vector3Stamped, vector)
FW_ROS_MESSAGE(Point, geometry_msgs::msg::Point, x, y, z)
FW_ROS_MESSAGE(Point32, geometry_msgs::msg::Point32, x, y, z)
FW_ROS_STAMPED_MESSAGE(PointStamped, geometry_msgs::msg::PointStamped, point)
FW_ROS_MESSAGE(Quaternion, geometry_msgs::msg::Quaternion, x, y, z, w)
FW_ROS_STAMPED_MESSAGE(QuaternionStamped, geometry_msgs::msg::QuaternionStamped, quaternion)
FW_ROS_MESSAGE(Polygon, geometry_msgs::msg::Polygon, points)
FW_ROS_STAMPED_MESSAGE(PolygonStamped, geometry_msgs::msg::PolygonStamped, polygon)
FW_ROS_MESSAGE(Pose, geometry_msgs::msg::Pose, position, orientation)
FW_ROS_MESSAGE(Pose2D, geometry_msgs::msg::Pose2D, x, y, theta)
FW_ROS_STAMPED_MESSAGE(PoseArray, geometry_msgs::msg::PoseArray, poses)
FW_ROS_STAMPED_MESSAGE(PoseStamped, geometry_msgs::msg::PoseStamped, pose)
FW_ROS_MESSAGE(PoseWithCovariance, geometry_msgs::msg::PoseWithCovariance, pose, covariance)
FW_ROS_STAMPED_MESSAGE(PoseWithCovarianceStamped, geometry_msgs::msg::PoseWithCovarianceStamped, pose)
FW_ROS_MESSAGE(Transform, geometry_msgs::msg::Transform, translation, rotation)
FW_ROS_STAMPED_MESSAGE(TransformStamped, geometry_msgs::msg::TransformStamped, child_frame_id, transform)
FW_ROS_MESSAGE(Twist, geometry_msgs::msg::Twist, linear, angular)
FW_ROS_STAMPED_MESSAGE(TwistStamped, geometry_msgs::msg::TwistStamped, twist)
FW_ROS_MESSAGE(TwistWithCovariance, geometry_msgs::msg::TwistWithCovariance, twist, covariance)
FW_ROS_STAMPED_MESSAGE(TwistWithCovarianceStamped, geometry_msgs::msg::TwistWithCovarianceStamped, twist)
FW_ROS_MESSAGE(Accel, geometry_msgs::msg::Accel, linear, angular)
FW_ROS_STAMPED_MESSAGE(AccelStamped, geometry_msgs::msg::AccelStamped, accel)
FW_ROS_MESSAGE(AccelWithCovariance, geometry_msgs::msg::AccelWithCovariance, accel, covariance)
FW_ROS_STAMPED_MESSAGE(AccelWithCovarianceStamped, geometry_msgs::msg::AccelWithCovarianceStamped, accel)
FW_ROS_MESSAGE(Wrench, geometry_msgs::msg::Wrench, force, torque)
FW_ROS_STAMPED_MESSAGE(WrenchStamped, geometry_msgs::msg::WrenchStamped, wrench)
FW_ROS_MESSAGE(Inertia, geometry_msgs::msg::Inertia, m, com, ixx, ixy, ixz, iyy, iyz, izz)
FW_ROS_STAMPED_MESSAGE(InertiaStamped, geometry_msgs::msg::InertiaStamped, inertia)
