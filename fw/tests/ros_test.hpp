#pragma once

// What the tests of boxes as ROS nodes share: spinning them in the background, bringing them up.

#include <memory>
#include <thread>
#include <vector>

#include <lifecycle_msgs/msg/state.hpp>
#include <rclcpp/rclcpp.hpp>

#include "fw/ros/box_node.hpp"

#ifdef __SANITIZE_THREAD__
// Spinner has several threads. rclcpp runs an input's callbacks one after the other all the same (its group is
// MutuallyExclusive), but by an atomic that ThreadSanitizer does not see in a library not built with it
extern "C" const char* __tsan_default_suppressions() { return "race:fw::ros::BoxNode::receive("; }
#endif

namespace fwtest {

using Node = std::shared_ptr<fw::ros::BoxNode>;

// Spins the boxes, and what else the test has of nodes, in a background executor for the life of the object
struct Spinner {
    rclcpp::executors::MultiThreadedExecutor exec{rclcpp::ExecutorOptions(), 4};
    std::thread th;
    explicit Spinner(const std::vector<Node>& boxes, const std::vector<rclcpp::Node::SharedPtr>& others = {}) {
        for (const auto& b : boxes) exec.add_node(b->get_node_base_interface());
        for (const auto& n : others) exec.add_node(n);
        th = std::thread([this] { exec.spin(); });
    }
    ~Spinner() {
        exec.cancel();
        th.join();
    }
};

// Every box configured, then every box activated; whether all of it worked
inline bool up(const std::vector<Node>& boxes) {
    for (const auto& b : boxes)
        if (b->configure().id() != lifecycle_msgs::msg::State::PRIMARY_STATE_INACTIVE) return false;
    for (const auto& b : boxes)
        if (b->activate().id() != lifecycle_msgs::msg::State::PRIMARY_STATE_ACTIVE) return false;
    return true;
}
inline bool up(const Node& box) { return up(std::vector<Node>{box}); }

}  // namespace fwtest
