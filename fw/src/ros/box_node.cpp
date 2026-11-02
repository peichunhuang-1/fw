#include "fw/ros/box_node.hpp"

namespace fw::ros {
namespace {

class RosClock final : public Clock {
public:
    explicit RosClock(rclcpp::Clock::SharedPtr clock) : clock_(std::move(clock)) {}
    Time now() const override { return Time{clock_->now().nanoseconds()}; }

private:
    rclcpp::Clock::SharedPtr clock_;
};

Container::Options options_for(rclcpp_lifecycle::LifecycleNode& node) {
    Container::Options o;
    o.clock = std::make_shared<RosClock>(node.get_clock());
    auto logger = node.get_logger();
    o.log = [logger](Severity s, const std::string& m) {
        switch (s) {
            case Severity::info: RCLCPP_INFO(logger, "%s", m.c_str()); break;
            case Severity::warning: RCLCPP_WARN(logger, "%s", m.c_str()); break;
            case Severity::error: RCLCPP_ERROR(logger, "%s", m.c_str()); break;
        }
    };
    return o;
}

std::string node_name(const GraphSpec& g) { return g.box; }

}  // namespace

BoxNode::BoxNode(GraphSpec graph, const rclcpp::NodeOptions& options)
    : rclcpp_lifecycle::LifecycleNode(node_name(graph), options), box_(std::move(graph), options_for(*this)) {}

BoxNode::CallbackReturn BoxNode::result(Result r, const char* transition) {
    switch (r) {
        case Result::ok: return CallbackReturn::SUCCESS;
        case Result::error: return CallbackReturn::FAILURE;
        case Result::restart_required:
            // Threads cannot be stopped in process; fw_agent restarts the box (§5, M4)
            RCLCPP_FATAL(get_logger(), "%s: stop_timeout exceeded, the process must be restarted", transition);
            return CallbackReturn::ERROR;
    }
    return CallbackReturn::ERROR;
}

BoxNode::CallbackReturn BoxNode::on_configure(const rclcpp_lifecycle::State&) { return result(box_.configure(), "configure"); }
BoxNode::CallbackReturn BoxNode::on_activate(const rclcpp_lifecycle::State&) { return result(box_.activate(), "activate"); }
BoxNode::CallbackReturn BoxNode::on_deactivate(const rclcpp_lifecycle::State&) { return result(box_.deactivate(), "deactivate"); }
BoxNode::CallbackReturn BoxNode::on_cleanup(const rclcpp_lifecycle::State&) { return result(box_.cleanup(), "cleanup"); }
BoxNode::CallbackReturn BoxNode::on_shutdown(const rclcpp_lifecycle::State&) { return result(box_.shutdown(), "shutdown"); }

BoxNode::CallbackReturn BoxNode::on_error(const rclcpp_lifecycle::State&) {
    // Recover only when the box is in a state the core can still clean up; otherwise stay finalized
    return box_.state() == LifecycleState::needs_restart ? CallbackReturn::FAILURE : CallbackReturn::SUCCESS;
}

}  // namespace fw::ros
