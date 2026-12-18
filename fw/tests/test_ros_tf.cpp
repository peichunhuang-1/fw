// TF (§4.7 §4.12): fw::TfBuffer lookups, tf_in -> tf_buffer against an external node, and tf_out on /tf and
// /tf_static. Built only with ROS 2.

#include <cmath>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <geometry_msgs/msg/transform_stamped.hpp>
#include <lifecycle_msgs/msg/state.hpp>
#include <rclcpp/rclcpp.hpp>
#include <tf2_msgs/msg/tf_message.hpp>

#include "check.hpp"
#include "fw/fw.hpp"
#include "fw/ros/box_node.hpp"
#include "fw/ros/tf.hpp"

using namespace std::chrono_literals;
using TransformStamped = geometry_msgs::msg::TransformStamped;
using TFMessage = tf2_msgs::msg::TFMessage;

namespace {

std::mutex probe_mu;
std::vector<fw::Msg<fw::TfBuffer>> probed;
void tf_probe(fw::Msg<fw::TfBuffer> b) {
    std::lock_guard<std::mutex> lk(probe_mu);
    probed.push_back(std::move(b));
}

}  // namespace

FW_REGISTER_ALGORITHM(tf_probe, INPUTS(("b", fw::TfBuffer, trigger, QUEUE(64, drop_oldest))));
FW_REGISTER_ROS_INPUT(ts_in, OUTPUTS(("dyn", TransformStamped), ("s1", TransformStamped), ("s2", TransformStamped)));
FW_REGISTER_TF_OUTPUT(tf_pub, INPUTS(("dyn", TransformStamped, trigger), ("s1", TransformStamped, trigger),
                                     ("s2", TransformStamped, trigger)));

namespace {

constexpr double kPi = 3.14159265358979323846;

TransformStamped tf(const std::string& parent, const std::string& child, double sec, double x, double yaw = 0) {
    TransformStamped t;
    t.header.frame_id = parent;
    t.child_frame_id = child;
    const auto ns = static_cast<std::int64_t>(std::llround(sec * 1e9));
    t.header.stamp.sec = static_cast<std::int32_t>(ns / 1000000000);
    t.header.stamp.nanosec = static_cast<std::uint32_t>(ns % 1000000000);
    t.transform.translation.x = x;
    t.transform.rotation.z = std::sin(yaw / 2);
    t.transform.rotation.w = std::cos(yaw / 2);
    return t;
}

fw::Time at(double sec) { return fw::Time{static_cast<std::int64_t>(std::llround(sec * 1e9))}; }

bool near(double a, double b) { return std::fabs(a - b) < 1e-9; }

double yaw_of(const TransformStamped& t) { return 2 * std::atan2(t.transform.rotation.z, t.transform.rotation.w); }

bool has(const std::string& s, const std::string& part) {
    if (s.find(part) != std::string::npos) return true;
    std::printf("  missing '%s' in '%s'\n", part.c_str(), s.c_str());
    return false;
}

bool wait_until(const std::function<bool()>& pred, std::chrono::milliseconds timeout = 10000ms) {
    const auto end = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < end) {
        if (pred()) return true;
        std::this_thread::sleep_for(5ms);
    }
    return pred();
}

using Node = std::shared_ptr<fw::ros::BoxNode>;

struct Spinner {
    rclcpp::executors::MultiThreadedExecutor exec{rclcpp::ExecutorOptions(), 4};
    std::thread th;
    Spinner(const std::vector<Node>& nodes, const std::vector<rclcpp::Node::SharedPtr>& others) {
        for (const auto& n : nodes) exec.add_node(n->get_node_base_interface());
        for (const auto& n : others) exec.add_node(n);
        th = std::thread([this] { exec.spin(); });
    }
    ~Spinner() {
        exec.cancel();
        th.join();
    }
};

bool up(const Node& n) {
    return n->configure().id() == lifecycle_msgs::msg::State::PRIMARY_STATE_INACTIVE &&
           n->activate().id() == lifecycle_msgs::msg::State::PRIMARY_STATE_ACTIVE;
}

}  // namespace

TEST_CASE(tf_buffer_lookups) {
    // map -(static, x 1)-> odom -(dynamic)-> base -(static, x 0.5)-> laser
    fw::TfBuffer b0;
    auto b = b0.with({tf("map", "odom", 0, 1.0), tf("base", "laser", 0, 0.5)}, true)
                 .with({tf("odom", "base", 1, 0.0, 0), tf("odom", "base", 3, 2.0, kPi / 2)}, false);
    {  // at 2 s: base at x 1, yaw 45 deg (slerp); laser 0.5 ahead of base
        const auto r = b.lookup("map", "laser", at(2));
        CHECK(r.ok);
        const double c = 0.5 * std::cos(kPi / 4);
        CHECK(near(r.transform.transform.translation.x, 1 + 1 + c) && near(r.transform.transform.translation.y, c));
        CHECK(near(yaw_of(r.transform), kPi / 4));
        CHECK(r.transform.header.frame_id == "map" && r.transform.child_frame_id == "laser");
        CHECK(r.transform.header.stamp.sec == 2);
        // the inverse direction composes to the identity
        const auto inv = b.lookup("laser", "map", at(2));
        CHECK(inv.ok && near(yaw_of(inv.transform), -kPi / 4));
        const double x = inv.transform.transform.translation.x, y = inv.transform.transform.translation.y;
        CHECK(near(std::hypot(x, y), std::hypot(2 + c, c)));
    }
    {  // between two frames under a common ancestor that is not the root
        const auto r = b.lookup("base", "laser", at(2));
        CHECK(r.ok && near(r.transform.transform.translation.x, 0.5) && near(yaw_of(r.transform), 0));
        CHECK(b.lookup("odom", "odom", fw::Time{0}).ok);
    }
    {  // time 0: the latest time every dynamic edge has (3 s)
        const auto r = b.lookup("map", "base", fw::Time{0});
        CHECK(r.ok && near(r.transform.transform.translation.x, 3.0) && r.transform.header.stamp.sec == 3);
    }
    CHECK(has(b.lookup("map", "base", at(4)).error, "extrapolation into the future: requested 4.000000 s, the latest data of 'odom' -> 'base' is at 3.000000 s"));
    CHECK(has(b.lookup("map", "base", at(0.5)).error, "extrapolation into the past"));
    CHECK(has(b.lookup("map", "nowhere", at(2)).error, "frame 'nowhere' does not exist"));
    const auto b2 = b.with({tf("world", "robot2", 1, 0)}, false);
    CHECK(has(b2.lookup("map", "robot2", at(1)).error, "are not connected"));
    // Values are immutable: the earlier buffers did not change
    CHECK(!b0.lookup("map", "odom", fw::Time{0}).ok);
    CHECK(!b.lookup("world", "robot2", at(1)).ok);
    {  // out of order samples go into place; equal times replace
        const auto b3 = b.with({tf("odom", "base", 2, 5.0)}, false);
        CHECK(near(b3.lookup("odom", "base", at(2)).transform.transform.translation.x, 5.0));
        CHECK(near(b.lookup("odom", "base", at(2)).transform.transform.translation.x, 1.0));
        const auto b4 = b3.with({tf("odom", "base", 2, 6.0)}, false);
        CHECK(near(b4.lookup("odom", "base", at(2)).transform.transform.translation.x, 6.0));
    }
    {  // a new parent starts a new history
        const auto b5 = b.with({tf("map", "base", 5, 7.0)}, false);
        const auto r = b5.lookup("map", "base", fw::Time{0});
        CHECK(r.ok && near(r.transform.transform.translation.x, 7.0));
        CHECK(!b5.lookup("map", "base", at(2)).ok);
    }
}

TEST_CASE(tf_buffer_history_is_bounded) {
    fw::TfBuffer b(1s);
    std::vector<TransformStamped> v;
    for (int k = 0; k <= 400; ++k) v.push_back(tf("odom", "base", k * 0.025, k));  // 10 s at 40 Hz
    // one update at a time, as tf_buffer does
    for (const auto& t : v) b = b.with({t}, false);
    CHECK(b.lookup("odom", "base", at(9.5)).ok);
    CHECK(near(b.lookup("odom", "base", at(9.0125)).transform.transform.translation.x, 360.5));
    CHECK(has(b.lookup("odom", "base", at(5)).error, "extrapolation into the past"));
    const auto frames = b.frames();
    CHECK((frames == std::vector<std::string>{"base", "odom"}));
}

TEST_CASE(tf_in_to_tf_buffer) {
    probed.clear();
    fw::GraphSpec g;
    g.add("tf", "tf_in").add("tfb", "tf_buffer").add("probe", "tf_probe");
    g.connect("tf.tf", "tfb.tf").connect("tf.tf_static", "tfb.tf_static").connect("tfb.buffer", "probe.b");
    auto ext = std::make_shared<rclcpp::Node>("tf_ext");
    // /tf_static is latched: published before the box exists, it still arrives
    auto st = ext->create_publisher<TFMessage>("/tf_static", rclcpp::QoS(1).reliable().transient_local());
    TFMessage s;
    s.transforms = {tf("map", "odom", 0, 1.0)};
    st->publish(s);
    auto dyn = ext->create_publisher<TFMessage>("/tf", rclcpp::QoS(100));
    auto box = std::make_shared<fw::ros::BoxNode>(g, "", rclcpp::NodeOptions());
    Spinner spin({box}, {ext});
    // Configured, and activated only later, as a lifecycle manager may do: the latched value is not refused in
    // between (CI 2026-12-18: it arrived between configure and activate, was refused and never came again). Had
    // /tf_static been subscribed now, it would have matched by the time /tf has; then it gets a second to arrive
    CHECK(box->configure().id() == lifecycle_msgs::msg::State::PRIMARY_STATE_INACTIVE);
    CHECK(wait_until([&] { return dyn->get_subscription_count() >= 1; }));
    const auto refused = [&] {
        const auto s = box->box().stats();
        return s.ros_in.size() == 2 ? s.ros_in[1].not_active : 0;
    };
    wait_until([&] { return refused() > 0; }, 1000ms);
    CHECK(refused() == 0);
    CHECK(box->activate().id() == lifecycle_msgs::msg::State::PRIMARY_STATE_ACTIVE);
    const auto eps = box->box().ros_inputs();
    CHECK(eps.size() == 2 && eps[0].topic == "/tf" && eps[1].topic == "/tf_static" &&
          eps[1].durability == fw::Durability::transient_local && eps[0].depth == 100);
    CHECK(wait_until([&] {
        std::lock_guard<std::mutex> lk(probe_mu);
        return !probed.empty();
    }));
    TFMessage d;
    d.transforms = {tf("odom", "base", 1, 0.0), tf("base", "laser", 0.5, 0.2)};
    dyn->publish(d);
    d.transforms = {tf("odom", "base", 2, 2.0)};
    dyn->publish(d);
    CHECK(wait_until([&] {
        std::lock_guard<std::mutex> lk(probe_mu);
        return !probed.empty() && probed.back()->lookup("map", "base", fw::Time{0}).ok &&
               probed.back().stamp() == at(2);
    }));
    std::lock_guard<std::mutex> lk(probe_mu);
    const auto& last = probed.back();
    const auto r = last->lookup("map", "base", at(1.5));
    CHECK(r.ok && near(r.transform.transform.translation.x, 2.0));
    box->shutdown();
}

TEST_CASE(tf_out_publishes_tf_and_tf_static) {
    fw::GraphSpec g;
    g.add("src", "ts_in").add("out", "tf_pub");
    g.block("src").ros["dyn"] = {"/tfsrc/dyn", {}, {}};
    g.block("src").ros["s1"] = {"/tfsrc/s1", {}, {}};
    g.block("src").ros["s2"] = {"/tfsrc/s2", {}, {}};
    g.block("out").ros["s1"].static_ = true;
    g.block("out").ros["s2"].static_ = true;
    g.connect("src.dyn", "out.dyn").connect("src.s1", "out.s1").connect("src.s2", "out.s2");
    auto box = std::make_shared<fw::ros::BoxNode>(g, "", rclcpp::NodeOptions());
    auto ext = std::make_shared<rclcpp::Node>("tfout_ext");
    std::mutex mu;
    std::vector<TFMessage> got_tf, got_static;
    auto sub_tf = ext->create_subscription<TFMessage>("/tf", rclcpp::QoS(100), [&](TFMessage::ConstSharedPtr m) {
        std::lock_guard<std::mutex> lk(mu);
        got_tf.push_back(*m);
    });
    auto sub_st = ext->create_subscription<TFMessage>("/tf_static", rclcpp::QoS(1).reliable().transient_local(),
                                                      [&](TFMessage::ConstSharedPtr m) {
                                                          std::lock_guard<std::mutex> lk(mu);
                                                          got_static.push_back(*m);
                                                      });
    auto p_dyn = ext->create_publisher<TransformStamped>("/tfsrc/dyn", 10);
    auto p_s1 = ext->create_publisher<TransformStamped>("/tfsrc/s1", 10);
    auto p_s2 = ext->create_publisher<TransformStamped>("/tfsrc/s2", 10);
    Spinner spin({box}, {ext});
    CHECK(up(box));
    const auto outs = box->box().ros_outputs();
    CHECK(outs.size() == 3 && outs[0].topic == "/tf" && outs[1].topic == "/tf_static" && outs[0].tf);
    CHECK(wait_until([&] {
        return p_dyn->get_subscription_count() == 1 && p_s1->get_subscription_count() == 1 &&
               p_s2->get_subscription_count() == 1 && sub_tf->get_publisher_count() >= 1 &&
               sub_st->get_publisher_count() >= 1;
    }));
    p_dyn->publish(tf("odom", "base", 5, 1.0));
    p_s1->publish(tf("base", "laser", 1, 0.5));
    CHECK(wait_until([&] {
        std::lock_guard<std::mutex> lk(mu);
        return !got_static.empty();
    }));
    p_s2->publish(tf("base", "camera", 1, 0.1));
    CHECK(wait_until([&] {
        std::lock_guard<std::mutex> lk(mu);
        return !got_tf.empty() && !got_static.empty() && got_static.back().transforms.size() == 2;
    }));
    {
        std::lock_guard<std::mutex> lk(mu);
        CHECK(got_tf.size() == 1 && got_tf[0].transforms.size() == 1 && got_tf[0].transforms[0].child_frame_id == "base" &&
              got_tf[0].transforms[0].header.stamp.sec == 5);
        const auto& all = got_static.back().transforms;
        CHECK(all.size() == 2 && all[0].child_frame_id == "camera" && all[1].child_frame_id == "laser");
    }
    // A late subscriber gets the full static set at once (transient_local, depth 1)
    std::vector<TFMessage> late;
    auto late_sub = ext->create_subscription<TFMessage>("/tf_static", rclcpp::QoS(1).reliable().transient_local(),
                                                        [&](TFMessage::ConstSharedPtr m) {
                                                            std::lock_guard<std::mutex> lk(mu);
                                                            late.push_back(*m);
                                                        });
    CHECK(wait_until([&] {
        std::lock_guard<std::mutex> lk(mu);
        return !late.empty();
    }));
    {
        std::lock_guard<std::mutex> lk(mu);
        CHECK(late.size() == 1 && late[0].transforms.size() == 2);
    }
    box->shutdown();
}

int main(int argc, char** argv) {
    rclcpp::init(argc, argv);
    const int r = fwtest::run_all();
    rclcpp::shutdown();
    return r;
}
