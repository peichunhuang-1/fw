// The mission's BT algorithms
#include <cmath>

#include <geometry_msgs/msg/pose_with_covariance_stamped.hpp>
#include <geometry_msgs/msg/twist.hpp>

#include "fw/fw.hpp"
#include "types/nav_types.hpp"

namespace {
using geometry_msgs::msg::PoseWithCovarianceStamped;
using geometry_msgs::msg::Twist;

fw::bt::Status battery_ok(const double& level, const double& min) {
    return level >= min ? fw::bt::Status::SUCCESS : fw::bt::Status::FAILURE;
}

// The next waypoint of a square patrol
fw::bt::Status next_goal(fw::InOut<int>& index, nav::Goal& goal) {
    if (!index.has_value()) index.emplace(0);
    static const double wp[4][2] = {{10, 0}, {0, 10}, {-10, 0}, {0, -10}};
    *index = (*index + 1) % 4;
    goal = nav::Goal{wp[*index][0], wp[*index][1]};
    return fw::bt::Status::SUCCESS;
}

struct GoTo {
    fw::bt::Status start(const PoseWithCovarianceStamped& pose, const nav::Goal& goal, Twist& cmd) {
        return step(pose, goal, cmd);
    }
    fw::bt::Status running(const PoseWithCovarianceStamped& pose, const nav::Goal& goal, fw::Optional<Twist>& cmd) {
        Twist t;
        const auto s = step(pose, goal, t);
        cmd = t;
        return s;
    }
    void halted(fw::Optional<Twist>& cmd) { cmd = Twist{}; }

    static fw::bt::Status step(const PoseWithCovarianceStamped& pose, const nav::Goal& goal, Twist& cmd) {
        const double dx = goal.x - pose.pose.pose.position.x, dy = goal.y - pose.pose.pose.position.y;
        if (std::hypot(dx, dy) < 4.0) return fw::bt::Status::SUCCESS;  // the robot circles: "near" is enough
        cmd.linear.x = 1.0;
        cmd.angular.z = 0.1;
        return fw::bt::Status::RUNNING;
    }
};

struct Charge {
    fw::bt::Status start(const double& level, bool& charging) {
        charging = true;
        return level >= 95 ? fw::bt::Status::SUCCESS : fw::bt::Status::RUNNING;
    }
    fw::bt::Status running(const double& level, fw::Optional<bool>& charging) {
        if (level < 95) return fw::bt::Status::RUNNING;
        charging = false;
        return fw::bt::Status::SUCCESS;
    }
    void halted(fw::Optional<bool>& charging) { charging = false; }
};
}  // namespace

FW_REGISTER_BT_CONDITION(battery_ok, INPUTS(("level", double, latest), ("min", double, latest)));
FW_REGISTER_BT_ACTION(next_goal, INPUTS(("index", int, inout)), OUTPUTS(("goal", nav::Goal)));
FW_REGISTER_BT_ACTION_CLASS(GoTo,
    INPUTS(("pose", PoseWithCovarianceStamped, latest), ("goal", nav::Goal, latest)),
    OUTPUTS(("cmd", Twist)),
    ON_START(&GoTo::start, USES("pose", "goal"), EMITS("cmd")),
    ON_RUNNING(&GoTo::running, USES("pose", "goal"), EMITS("cmd")),
    ON_HALTED(&GoTo::halted, EMITS("cmd")));
FW_REGISTER_BT_ACTION_CLASS(Charge,
    INPUTS(("level", double, latest)),
    OUTPUTS(("charging", bool)),
    ON_START(&Charge::start, USES("level"), EMITS("charging")),
    ON_RUNNING(&Charge::running, USES("level"), EMITS("charging")),
    ON_HALTED(&Charge::halted, EMITS("charging")));
