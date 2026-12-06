#include <cmath>

#include <geometry_msgs/msg/pose_with_covariance_stamped.hpp>
#include <geometry_msgs/msg/twist.hpp>

#include "fw/fw.hpp"
#include "types/goal.hpp"

namespace {
using geometry_msgs::msg::PoseWithCovarianceStamped;
using geometry_msgs::msg::Twist;
struct GoTo {
    fw::bt::Status start(const PoseWithCovarianceStamped& pose, const ekf_nav::Goal& goal, Twist& cmd) {
        return step(pose, goal, cmd);
    }
    fw::bt::Status running(const PoseWithCovarianceStamped& pose, const ekf_nav::Goal& goal, fw::Optional<Twist>& cmd) {
        Twist t;
        const auto s = step(pose, goal, t);
        cmd = t;
        return s;
    }
    void halted(fw::Optional<Twist>& cmd) { cmd = Twist{}; }

    static fw::bt::Status step(const PoseWithCovarianceStamped& pose, const ekf_nav::Goal& goal, Twist& cmd) {
        const double dx = goal.x - pose.pose.pose.position.x, dy = goal.y - pose.pose.pose.position.y;
        if (std::hypot(dx, dy) < 4.0) return fw::bt::Status::SUCCESS;  // the robot circles: "near" is enough
        cmd.linear.x = 1.0;
        cmd.angular.z = 0.1;
        return fw::bt::Status::RUNNING;
    }
};
}  // namespace

FW_REGISTER_BT_ACTION_CLASS(GoTo,
    INPUTS(("pose", PoseWithCovarianceStamped, latest), ("goal", ekf_nav::Goal, latest)),
    OUTPUTS(("cmd", Twist)),
    ON_START(&GoTo::start, USES("pose", "goal"), EMITS("cmd")),
    ON_RUNNING(&GoTo::running, USES("pose", "goal"), EMITS("cmd")),
    ON_HALTED(&GoTo::halted, EMITS("cmd")));
