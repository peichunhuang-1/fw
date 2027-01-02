#include <geometry_msgs/msg/point.hpp>
#include <geometry_msgs/msg/pose_stamped.hpp>
#include <geometry_msgs/msg/transform_stamped.hpp>
#include <sensor_msgs/msg/laser_scan.hpp>
#include <std_srvs/srv/trigger.hpp>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

#include "fw/fw.hpp"
#include "fw/ros/service.hpp"
#include "fw/ros_io.hpp"

namespace sample {
struct Pose2 {
    double x = 0, y = 0;
};
inline void pose2_view(const Pose2& p, geometry_msgs::msg::Point& out) {
    out.x = p.x;
    out.y = p.y;
}
// fw params end to end: a parameter changed through fw_agent reaches a running fw_container
struct Offset {
    double dz = 0;
};
}  // namespace sample

FW_PARAMS(sample::Offset, FIELD(dz))
FW_REGISTER_TYPE(sample::Pose2, "sample/Pose2", VIEW(geometry_msgs::msg::Point, &sample::pose2_view))

namespace {
void flatten(const geometry_msgs::msg::PoseStamped& in, sample::Pose2& out) {
    out = {in.pose.position.x, in.pose.position.y};
}
void pose_relay(const geometry_msgs::msg::PoseStamped& in, geometry_msgs::msg::PoseStamped& out) {
    out = in;
    out.pose.position.z += 1;
}
// 1.5 s per message: a box holding a few of them needs more than launch's default 5 s to drain (fw launch test)
void slow_relay(const geometry_msgs::msg::PoseStamped& in, geometry_msgs::msg::PoseStamped& out) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    out = in;
}
// fw_container's outer process: z = -1 crashes the process, z = -2 holds the handler for 30 s (a deactivate
// cannot stop in stop_timeout); other poses are relayed with z + 1
void pose_crash(const geometry_msgs::msg::PoseStamped& in, geometry_msgs::msg::PoseStamped& out) {
    if (in.pose.position.z == -1) std::abort();
    if (in.pose.position.z == -2) std::this_thread::sleep_for(std::chrono::seconds(30));
    out = in;
    out.pose.position.z += 1;
}
void pose_offset(const geometry_msgs::msg::PoseStamped& in, const sample::Offset& o,
                 geometry_msgs::msg::PoseStamped& out) {
    out = in;
    out.pose.position.z += o.dz;
}
// Keeps the last position in a resource, for what reads or taps one
void pose_mark(const geometry_msgs::msg::PoseStamped& in, fw::Write<sample::Pose2> spot) {
    *spot = {in.pose.position.x, in.pose.position.y};
}
// Stands for a block with global state (RESTART_PROCESS): a cleanup of its box restarts the process
struct PoseGlobal {
    void on_pose(const geometry_msgs::msg::PoseStamped&) {}
};
// mode: job (fw launch test): 20 poses, then EOS
void pose_burst(fw::DriverContext& ctx) {
    for (int k = 1; k <= 20; ++k) {
        geometry_msgs::msg::PoseStamped m;
        m.header.stamp.sec = k;
        m.pose.position.x = k;
        ctx.emit("pose", m, fw::Time{std::int64_t{k} * 1000000000});
    }
    ctx.eos();
}
// A live stream to watch: 80 poses 50 ms apart, then EOS
void pose_drip(fw::DriverContext& ctx) {
    for (int k = 1; k <= 80 && ctx.ok(); ++k) {
        geometry_msgs::msg::PoseStamped m;
        m.header.stamp.sec = k;
        m.pose.position.x = k;
        ctx.emit("pose", m, fw::Time{std::int64_t{k} * 1000000000});
        if (!ctx.sleep_for(std::chrono::milliseconds(50))) return;
    }
    ctx.eos();
}
// Counts poses; its ON_EOS needs a latest value that never comes: the job ends in error (exit code 4)
struct PoseCount {
    int n = 0;
    void on_pose(const geometry_msgs::msg::PoseStamped&) { ++n; }
    void on_eos(const geometry_msgs::msg::PoseStamped&) {}
};
// Says how many poses reached it (fw launch test: a job loses nothing across boxes)
struct PoseTally {
    int n = 0;
    void on_pose(const geometry_msgs::msg::PoseStamped&) { ++n; }
    void on_eos() { std::fprintf(stderr, "tallied %d poses\n", n); }
};
// A behavior block's leaf: a pose with x > 0 succeeds; and the count of its tree's results, across boxes
fw::bt::Status pose_ok(const geometry_msgs::msg::PoseStamped& p) {
    return p.pose.position.x > 0 ? fw::bt::Status::SUCCESS : fw::bt::Status::FAILURE;
}
struct StatusTally {
    int n = 0;
    std::uint64_t last = 0;
    void on_status(const fw::BtStatus& s) {
        if (s.result == fw::bt::Status::SUCCESS) ++n;
        last = s.tick_seq;
    }
    void on_eos() {
        std::fprintf(stderr, "tallied %d tree results, last tick %llu\n", n, static_cast<unsigned long long>(last));
    }
};
void fill_error(fw::CallStatus, const std::string& error, std_srvs::srv::Trigger::Response& r) {
    r.success = false;
    r.message = error;
}
}  // namespace

FW_REGISTER_ALGORITHM(flatten, INPUTS(("pose", geometry_msgs::msg::PoseStamped, trigger)),
                      OUTPUTS(("flat", sample::Pose2)));
FW_REGISTER_ALGORITHM(pose_relay, INPUTS(("pose", geometry_msgs::msg::PoseStamped, trigger, QUEUE(8, drop_oldest))),
                      OUTPUTS(("out", geometry_msgs::msg::PoseStamped)));
FW_REGISTER_ALGORITHM(slow_relay, INPUTS(("pose", geometry_msgs::msg::PoseStamped, trigger, QUEUE(4, drop_oldest))),
                      OUTPUTS(("out", geometry_msgs::msg::PoseStamped)));
FW_REGISTER_ALGORITHM(pose_crash, INPUTS(("pose", geometry_msgs::msg::PoseStamped, trigger, QUEUE(8, drop_oldest))),
                      OUTPUTS(("out", geometry_msgs::msg::PoseStamped)));
FW_REGISTER_ALGORITHM(pose_offset,
                      INPUTS(("pose", geometry_msgs::msg::PoseStamped, trigger, QUEUE(8, drop_oldest)),
                             ("offset", sample::Offset, latest)),
                      OUTPUTS(("out", geometry_msgs::msg::PoseStamped)));
FW_REGISTER_ALGORITHM(pose_mark, INPUTS(("pose", geometry_msgs::msg::PoseStamped, trigger, QUEUE(8, drop_oldest))),
                      RESOURCES(("spot", sample::Pose2, write)));
FW_REGISTER_ALGORITHM_CLASS(PoseGlobal,
                            ON(("pose", geometry_msgs::msg::PoseStamped, trigger, QUEUE(8, drop_oldest)),
                               &PoseGlobal::on_pose),
                            OPTIONS(RESTART_PROCESS));
FW_REGISTER_DRIVER(pose_burst, OUTPUTS(("pose", geometry_msgs::msg::PoseStamped)));
FW_REGISTER_DRIVER(pose_drip, OUTPUTS(("pose", geometry_msgs::msg::PoseStamped)));
FW_REGISTER_ALGORITHM_CLASS(PoseCount, INPUTS(("ref", geometry_msgs::msg::PoseStamped, latest)),
                            ON(("pose", geometry_msgs::msg::PoseStamped, trigger, QUEUE(32, drop_oldest)),
                               &PoseCount::on_pose),
                            ON_EOS(&PoseCount::on_eos, USES("ref")));
FW_REGISTER_ALGORITHM_CLASS(PoseTally,
                            ON(("pose", geometry_msgs::msg::PoseStamped, trigger, QUEUE(64, drop_oldest)),
                               &PoseTally::on_pose),
                            ON_EOS(&PoseTally::on_eos));
FW_REGISTER_BT_CONDITION(pose_ok, INPUTS(("pose", geometry_msgs::msg::PoseStamped, latest)));
FW_REGISTER_ALGORITHM_CLASS(StatusTally,
                            ON(("s", fw::BtStatus, trigger, QUEUE(64, drop_oldest)), &StatusTally::on_status),
                            ON_EOS(&StatusTally::on_eos));
FW_REGISTER_ROS_INPUT(pose_in, OUTPUTS(("pose", geometry_msgs::msg::PoseStamped)));
FW_REGISTER_ROS_INPUT(scan_in, OUTPUTS(("scan", sensor_msgs::msg::LaserScan)));
FW_REGISTER_ROS_OUTPUT(pose_out, INPUTS(("pose", geometry_msgs::msg::PoseStamped, trigger)));
FW_REGISTER_TF_OUTPUT(tf_pub, INPUTS(("odom", geometry_msgs::msg::TransformStamped, trigger)));
FW_REGISTER_ROS_SERVICE_IN(trigger_in, std_srvs::srv::Trigger, &fill_error);
FW_REGISTER_ROS_SERVICE_OUT(trigger_out, std_srvs::srv::Trigger);
