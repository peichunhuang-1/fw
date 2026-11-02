#pragma once

// A process box as a ROS 2 LifecycleNode (§4.10 A, §5): the standard lifecycle services drive the box,
// and the box's clock is the node's ROS clock (use_sim_time supported).
//
// M1 builds the graph in code; from M3 fw_container builds it from the graph file.

#include <rclcpp_lifecycle/lifecycle_node.hpp>

#include "fw/container.hpp"

namespace fw::ros {

class BoxNode : public rclcpp_lifecycle::LifecycleNode {
public:
    using CallbackReturn = rclcpp_lifecycle::node_interfaces::LifecycleNodeInterface::CallbackReturn;

    explicit BoxNode(GraphSpec graph, const rclcpp::NodeOptions& options = rclcpp::NodeOptions());

    CallbackReturn on_configure(const rclcpp_lifecycle::State&) override;
    CallbackReturn on_activate(const rclcpp_lifecycle::State&) override;
    CallbackReturn on_deactivate(const rclcpp_lifecycle::State&) override;
    CallbackReturn on_cleanup(const rclcpp_lifecycle::State&) override;
    CallbackReturn on_shutdown(const rclcpp_lifecycle::State&) override;
    CallbackReturn on_error(const rclcpp_lifecycle::State&) override;

    Container& box() { return box_; }

private:
    CallbackReturn result(Result r, const char* transition);

    Container box_;
};

}  // namespace fw::ros
