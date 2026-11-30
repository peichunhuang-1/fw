// A planar EKF: IMU yaw rate predicts, wheel odometry and GPS update, scan matching corrects.
#include <algorithm>
#include <cmath>
#include <cstdio>

#include <ekf_nav/msg/ekf_status.hpp>
#include <geometry_msgs/msg/pose_with_covariance_stamped.hpp>
#include <nav_msgs/msg/odometry.hpp>
#include <sensor_msgs/msg/imu.hpp>
#include <sensor_msgs/msg/nav_sat_fix.hpp>
#include <std_srvs/srv/trigger.hpp>

#include "fw/fw.hpp"
#include "params/ekf_params.hpp"
#include "types/correction.hpp"
#include "types/ekf_state.hpp"

namespace {
using ekf_nav::msg::EkfStatus;
using geometry_msgs::msg::PoseWithCovarianceStamped;

class Ekf {
  public:
    // Every start (and a world that starts over, plan isaac-sim D6) begins at the local frame's origin, where the
    // first GPS fixes are (GpsLocal), heading as the first IMU message says
    void on_activate() {
        s_ = ekf_nav::EkfState{};
        last_t_ = 0;
        have_yaw_ = false;
        gps_ = corr_ = 0;
    }
    void on_imu(fw::Msg<sensor_msgs::msg::Imu> m, const ekf_nav::EkfParams& p) {
        if (!have_yaw_) {
            const auto& q = m->orientation;
            s_.yaw = std::atan2(2 * (q.w * q.z + q.x * q.y), 1 - 2 * (q.y * q.y + q.z * q.z));
            have_yaw_ = true;
        }
        const double t = static_cast<double>(m.stamp().ns) * 1e-9;
        if (last_t_ > 0 && t > last_t_) {
            const double dt = std::min(t - last_t_, 0.1);
            s_.yaw += m->angular_velocity.z * dt;
            s_.x += s_.v * std::cos(s_.yaw) * dt;
            s_.y += s_.v * std::sin(s_.yaw) * dt;
            s_.cov[0] += p.q_pos * dt;
            s_.cov[4] += p.q_pos * dt;
            s_.cov[8] += p.q_yaw * dt;
        }
        last_t_ = t;
    }
    void on_odom(const nav_msgs::msg::Odometry& o, const ekf_nav::EkfParams& p) {
        const double k = s_.cov[0] / (s_.cov[0] + p.r_odom);
        s_.v += k * (o.twist.twist.linear.x - s_.v);
        ++s_.updates;
    }
    void on_gps(const sensor_msgs::msg::NavSatFix& f, const ekf_nav::EkfParams& p) {
        for (int i : {0, 1}) {
            const double z = i == 0 ? f.latitude : f.longitude;
            double& xi = i == 0 ? s_.x : s_.y;
            double& c = s_.cov[i * 4];
            const double k = c / (c + p.r_gps);
            xi += k * (z - xi);
            c *= (1 - k);
        }
        ++gps_;
        ++s_.updates;
    }
    void on_corr(const ekf_nav::Correction& c, const ekf_nav::EkfParams& p) {
        s_.x += p.corr_gain * c.dx;
        s_.y += p.corr_gain * c.dy;
        s_.yaw += p.corr_gain * c.dyaw;
        ++corr_;
    }
    void on_period(ekf_nav::EkfState& state, PoseWithCovarianceStamped& pose, EkfStatus& status) {
        state = s_;
        pose.header.frame_id = "map";
        pose.pose.pose.position.x = s_.x;
        pose.pose.pose.position.y = s_.y;
        pose.pose.pose.orientation.z = std::sin(s_.yaw / 2);
        pose.pose.pose.orientation.w = std::cos(s_.yaw / 2);
        pose.pose.covariance[0] = s_.cov[0];
        pose.pose.covariance[7] = s_.cov[4];
        pose.pose.covariance[35] = s_.cov[8];
        status.x = s_.x;
        status.y = s_.y;
        status.yaw = s_.yaw;
        status.cov_trace = s_.cov[0] + s_.cov[4] + s_.cov[8];
        status.updates = s_.updates;
        status.gps_updates = gps_;
        status.corrections = corr_;
    }
    // End of data (replay): the final counts, so an evaluation can compare them with the bag
    void on_eos(EkfStatus& status) {
        ekf_nav::EkfState st;
        PoseWithCovarianceStamped pose;
        on_period(st, pose, status);
        std::printf("ekf: end of data, %llu update(s), %llu gps, %llu correction(s), at %.9f %.9f %.9f\n",
                    static_cast<unsigned long long>(s_.updates), static_cast<unsigned long long>(gps_),
                    static_cast<unsigned long long>(corr_), s_.x, s_.y, s_.yaw);
        std::fflush(stdout);
    }
    void on_reset(const std_srvs::srv::Trigger::Request&, fw::Responder<std_srvs::srv::Trigger> r) {
        s_ = ekf_nav::EkfState{};  // back to the local origin; the heading from the next IMU message
        have_yaw_ = false;
        std_srvs::srv::Trigger::Response res;
        res.success = true;
        res.message = "ekf reset";
        r.reply(std::move(res));
    }

  private:
    ekf_nav::EkfState s_;
    double last_t_ = 0;
    bool have_yaw_ = false;
    std::uint64_t gps_ = 0, corr_ = 0;
};
}  // namespace

FW_REGISTER_ALGORITHM_CLASS(Ekf,
    INPUTS(("params", ekf_nav::EkfParams, latest)),
    OUTPUTS(("state", ekf_nav::EkfState), ("pose", PoseWithCovarianceStamped), ("status", EkfStatus)),
    ON_ACTIVATE(&Ekf::on_activate),
    ON(("imu", sensor_msgs::msg::Imu, trigger), &Ekf::on_imu, USES("params"), MAX_WAIT(fw::unbounded)),
    ON(("odom", nav_msgs::msg::Odometry, trigger), &Ekf::on_odom, USES("params")),
    ON(("gps", sensor_msgs::msg::NavSatFix, trigger, QUEUE(16, drop_oldest)), &Ekf::on_gps, USES("params")),
    ON(("corr", ekf_nav::Correction, trigger, QUEUE(8, drop_oldest)), &Ekf::on_corr, USES("params")),
    ON_PERIOD(20ms, &Ekf::on_period, EMITS("state", "pose", "status")),
    ON_EOS(&Ekf::on_eos, EMITS("status")),
    SERVES(("reset", std_srvs::srv::Trigger), &Ekf::on_reset));
