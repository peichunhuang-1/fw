// The ROS boundary: ports and types only, names are in the graph
#include <ekf_nav/msg/ekf_status.hpp>
#include <geometry_msgs/msg/pose_with_covariance_stamped.hpp>
#include <geometry_msgs/msg/transform_stamped.hpp>
#include <geometry_msgs/msg/twist.hpp>
#include <nav_msgs/msg/occupancy_grid.hpp>
#include <std_msgs/msg/bool.hpp>
#include <std_srvs/srv/trigger.hpp>

#include "fw/fw.hpp"
#include "fw/ros/service.hpp"
#include "fw/ros/tf.hpp"
#include "fw/ros_io.hpp"

namespace {
void reset_failed(fw::CallStatus, const std::string& error, std_srvs::srv::Trigger::Response& r) {
    r.success = false;
    r.message = error;
}
}  // namespace

FW_REGISTER_ROS_OUTPUT(nav_ros_out,
    INPUTS(("pose", geometry_msgs::msg::PoseWithCovarianceStamped, trigger),
           ("status", ekf_nav::msg::EkfStatus, trigger),
           ("map", nav_msgs::msg::OccupancyGrid, trigger),
           ("cmd", geometry_msgs::msg::Twist, trigger)));
FW_REGISTER_TF_OUTPUT(nav_tf, INPUTS(("base", geometry_msgs::msg::TransformStamped, trigger)));
FW_REGISTER_ROS_SERVICE_IN(nav_reset_in, std_srvs::srv::Trigger, &reset_failed);
FW_REGISTER_ROS_INPUT(estop_in, OUTPUTS(("stop", std_msgs::msg::Bool)));  // step 12: /nav/estop
