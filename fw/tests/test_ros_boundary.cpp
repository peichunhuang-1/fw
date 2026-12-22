// ROS boundary blocks over ROS 2: the header.stamp position probe of stamp: envelope, and
// ROS inputs / outputs against an external rclcpp node. Built only with ROS 2, fw_msgs and fw_test_msgs.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <diagnostic_msgs/msg/diagnostic_array.hpp>
#include <fw_test_msgs/msg/fixed_header.hpp>
#include <fw_test_msgs/msg/late_header.hpp>
#include <geometry_msgs/msg/pose_stamped.hpp>
#include <lifecycle_msgs/msg/state.hpp>
#include <rclcpp/rclcpp.hpp>
#include <rclcpp/serialization.hpp>
#include <rosgraph_msgs/msg/clock.hpp>
#include <std_msgs/msg/int32.hpp>

#ifdef FW_TEST_IMAGE
#include <opencv2/core.hpp>
#include <sensor_msgs/msg/image.hpp>

#include "fw/ros/msgs/image.hpp"
#endif

#include "check.hpp"
#include "fw/fw.hpp"
#include "fw/ros/box_node.hpp"

using namespace std::chrono_literals;
using Int32 = std_msgs::msg::Int32;
using PoseStamped = geometry_msgs::msg::PoseStamped;
using LateHeader = fw_test_msgs::msg::LateHeader;
using FixedHeader = fw_test_msgs::msg::FixedHeader;

namespace {

// Zeroes header.stamp on purpose (content): stamp: envelope restores the envelope stamp on the way out
void pose_zero(const PoseStamped& p, PoseStamped& out) {
    out = p;
    out.header.stamp.sec = 0;
    out.header.stamp.nanosec = 0;
    out.pose.position.x += 1;
}

}  // namespace

// A message slow to deserialize, as a large image is: its TypeAdapter takes 1.5 s
struct SlowInt {
    int v = 0;
};
namespace {
std::atomic<bool> slow_converting{false}, slow_done{false};
std::atomic<int> fast_got{0}, fast_before_slow{0};
}  // namespace
template <>
struct rclcpp::TypeAdapter<SlowInt, std_msgs::msg::Int32> {
    using is_specialized = std::true_type;
    using custom_type = SlowInt;
    using ros_message_type = std_msgs::msg::Int32;
    static void convert_to_ros_message(const custom_type& s, ros_message_type& d) { d.data = s.v; }
    static void convert_to_custom(const ros_message_type& s, custom_type& d) {
        slow_converting = true;
        std::this_thread::sleep_for(1500ms);
        d.v = s.data;
        slow_done = true;
    }
};
FW_REGISTER_TYPE(SlowInt, "test/SlowInt", std_msgs::msg::Int32)
namespace {
void slow_sink(const SlowInt&) {}
void fast_sink(const Int32&) {
    if (!slow_done) fast_before_slow.fetch_add(1);
    fast_got.fetch_add(1);
}
}  // namespace
FW_REGISTER_ROS_INPUT(slow_in, OUTPUTS(("slow", SlowInt), ("fast", Int32)));
FW_REGISTER_ALGORITHM(slow_sink, INPUTS(("x", SlowInt, trigger)));
FW_REGISTER_ALGORITHM(fast_sink, INPUTS(("x", Int32, trigger, QUEUE(16, drop_oldest))));

FW_REGISTER_ROS_INPUT(pose_in, OUTPUTS(("pose", PoseStamped), ("plain", Int32)));
FW_REGISTER_ROS_OUTPUT(pose_out,
                       INPUTS(("env", PoseStamped, trigger), ("msg", PoseStamped, trigger), ("plain", Int32, trigger)));
FW_REGISTER_ALGORITHM(pose_zero, INPUTS(("p", PoseStamped, trigger, QUEUE(8, drop_oldest))),
                      OUTPUTS(("out", PoseStamped)));

namespace {

bool wait_until(const std::function<bool()>& pred, std::chrono::milliseconds timeout = 10000ms) {
    const auto end = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < end) {
        if (pred()) return true;
        std::this_thread::sleep_for(5ms);
    }
    return pred();
}

template <class W>
std::vector<std::uint8_t> to_bytes(const W& v, const fw::Time* stamp) {
    std::vector<std::uint8_t> b;
    fw::detail::codec_for<W>()->to_cdr(
        &v, stamp,
        [](void* c, const std::uint8_t* d, std::size_t n) {
            static_cast<std::vector<std::uint8_t>*>(c)->assign(d, d + n);
        },
        &b);
    return b;
}

template <class W>
W from_bytes(const std::vector<std::uint8_t>& b) {
    rclcpp::SerializedMessage m(b.size());
    std::memcpy(m.get_rcl_serialized_message().buffer, b.data(), b.size());
    m.get_rcl_serialized_message().buffer_length = b.size();
    W w;
    rclcpp::Serialization<W>().deserialize_message(&m, &w);
    return w;
}

template <class W>
bool stamp_is(const W& w, std::int32_t sec, std::uint32_t nanosec) {
    return w.header.stamp.sec == sec && w.header.stamp.nanosec == nanosec;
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

bool up(const std::vector<Node>& nodes) {
    for (const auto& n : nodes)
        if (n->configure().id() != lifecycle_msgs::msg::State::PRIMARY_STATE_INACTIVE) return false;
    for (const auto& n : nodes)
        if (n->activate().id() != lifecycle_msgs::msg::State::PRIMARY_STATE_ACTIVE) return false;
    return true;
}

// The external side of a test: publishers to the box's ROS inputs, subscriptions to its ROS outputs
struct External {
    rclcpp::Node::SharedPtr node;
    std::mutex mu;
    std::vector<std::pair<std::string, PoseStamped>> poses;  // topic, message
    std::vector<int> ints;
    std::vector<rclcpp::SubscriptionBase::SharedPtr> subs;

    explicit External(const std::string& name) : node(std::make_shared<rclcpp::Node>(name)) {}
    void listen_pose(const std::string& topic) {
        subs.push_back(node->create_subscription<PoseStamped>(topic, 10, [this, topic](PoseStamped::ConstSharedPtr m) {
            std::lock_guard<std::mutex> lk(mu);
            poses.push_back({topic, *m});
        }));
    }
    void listen_int(const std::string& topic) {
        subs.push_back(node->create_subscription<Int32>(topic, 10, [this](Int32::ConstSharedPtr m) {
            std::lock_guard<std::mutex> lk(mu);
            ints.push_back(m->data);
        }));
    }
    std::vector<PoseStamped> poses_on(const std::string& topic) {
        std::lock_guard<std::mutex> lk(mu);
        std::vector<PoseStamped> r;
        for (const auto& [t, p] : poses)
            if (t == topic) r.push_back(p);
        return r;
    }
};

PoseStamped pose(std::int32_t sec, std::uint32_t nanosec, double x) {
    PoseStamped p;
    p.header.stamp.sec = sec;
    p.header.stamp.nanosec = nanosec;
    p.header.frame_id = "map";
    p.pose.position.x = x;
    return p;
}

void bind(fw::GraphSpec& g, const std::string& block, const std::string& port, const std::string& topic,
          std::optional<fw::RosStamp> stamp = {}) {
    g.block(block).ros[port] = {topic, stamp, {}};
}

const fw::RosInStats* ros_in(const fw::BoxStats& s, const std::string& port) {
    for (const auto& r : s.ros_in)
        if (r.port == port) return &r;
    return nullptr;
}

fw::Health health_of(const fw::BoxStats& s, const std::string& block) {
    for (const auto& h : s.health)
        if (h.block == block) return h.health;
    return fw::Health::error;
}

}  // namespace

TEST_CASE(stamp_position_probe) {
    // Patched in place where every top-level field before header has a fixed size; copied otherwise
    CHECK(fw::detail::header_position_fixed<PoseStamped>());
    CHECK(fw::detail::header_position_fixed<FixedHeader>());
    CHECK(!fw::detail::header_position_fixed<LateHeader>());
    const auto pl = fw::detail::Codec<PoseStamped>::probe(pose(1, 2, 3));
    CHECK(pl.patch && pl.offset == 4 && pl.little);  // right after the CDR encapsulation header
    FixedHeader f;
    f.tail = "abc";
    const auto fl = fw::detail::Codec<FixedHeader>::probe(f);
    CHECK(fl.patch && fl.offset > 4);
    LateHeader l;
    l.name = "x";
    CHECK(!fw::detail::Codec<LateHeader>::probe(l).patch);
}

TEST_CASE(envelope_stamp_on_the_serialized_form) {
    const fw::Time t{5'000'000'123};
    {  // patched: the payload itself is never modified
        const auto p = pose(1, 2, 3.5);
        const auto w = from_bytes<PoseStamped>(to_bytes(p, &t));
        CHECK(stamp_is(w, 5, 123) && w.header.frame_id == "map" && w.pose.position.x == 3.5);
        CHECK(stamp_is(p, 1, 2));
        CHECK(stamp_is(from_bytes<PoseStamped>(to_bytes(p, nullptr)), 1, 2));  // stamp: message
    }
    for (const char* tail : {"", "a much longer tail than before"}) {  // patched at a later fixed position
        FixedHeader f;
        f.a = 7;
        f.b = {1.0, 2.0, 3.0};
        f.header.stamp.sec = 9;
        f.header.frame_id = "odom";
        f.tail = tail;
        const auto w = from_bytes<FixedHeader>(to_bytes(f, &t));
        CHECK(stamp_is(w, 5, 123) && w.a == 7 && w.b[2] == 3.0 && w.header.frame_id == "odom" && w.tail == tail);
    }
    for (const char* name : {"a", "a name long enough to move the header"}) {  // copied: the position varies
        LateHeader l;
        l.name = name;
        l.header.stamp.sec = 9;
        l.value = 42;
        const auto w = from_bytes<LateHeader>(to_bytes(l, &t));
        CHECK(stamp_is(w, 5, 123) && w.name == name && w.value == 42 && stamp_is(l, 9, 0));
    }
    {  // header.stamp on receive
        const auto b = to_bytes(pose(8, 9, 0), nullptr);
        fw::Time h{};
        auto v = fw::detail::codec_for<PoseStamped>()->from_cdr(b.data(), b.size(), &h);
        CHECK(v && h.ns == 8'000'000'009);
    }
    bool threw = false;
    try {
        const fw::Time neg{-1};
        to_bytes(pose(1, 2, 3), &neg);
    } catch (const std::runtime_error& e) { threw = std::string(e.what()).find("negative stamp") != std::string::npos; }
    CHECK(threw);
#ifdef FW_TEST_IMAGE
    {  // TypeAdapter types: written on the converted message
        fw::Image img{cv::Mat(2, 3, CV_8UC1, cv::Scalar(7)), "mono8", "cam"};
        const auto w = from_bytes<sensor_msgs::msg::Image>(to_bytes(img, &t));
        CHECK(stamp_is(w, 5, 123) && w.header.frame_id == "cam" && w.width == 3 && w.data[0] == 7);
    }
#endif
}

TEST_CASE(external_topics_end_to_end) {
    fw::GraphSpec g;
    g.add("in", "pose_in").add("z", "pose_zero").add("out", "pose_out");
    bind(g, "in", "pose", "/e2e/pose");
    bind(g, "in", "plain", "/e2e/plain");
    bind(g, "out", "env", "/e2e/env");
    bind(g, "out", "msg", "/e2e/msg", fw::RosStamp::message);
    bind(g, "out", "plain", "/e2e/plain_out");
    g.connect("in.pose", "z.p")
        .connect("z.out", "out.env")
        .connect("z.out", "out.msg")
        .connect("in.plain", "out.plain");
    auto box = std::make_shared<fw::ros::BoxNode>(g, "", rclcpp::NodeOptions());
    External ext("e2e_ext");
    ext.listen_pose("/e2e/env");
    ext.listen_pose("/e2e/msg");
    ext.listen_int("/e2e/plain_out");
    auto pub = ext.node->create_publisher<PoseStamped>("/e2e/pose", 10);
    auto ipub = ext.node->create_publisher<Int32>("/e2e/plain", 10);
    Spinner spin({box}, {ext.node});
    CHECK(up({box}));
    CHECK(wait_until([&] {
        return pub->get_subscription_count() == 1 && ipub->get_subscription_count() == 1 &&
               box->count_subscribers("/e2e/env") >= 1 && box->count_subscribers("/e2e/msg") >= 1 &&
               box->count_subscribers("/e2e/plain_out") >= 1;
    }));
    pub->publish(pose(7, 500, 1.0));
    pub->publish(pose(0, 0, 9.0));  // stamp: header drops a zero header.stamp
    Int32 i;
    i.data = 5;
    ipub->publish(i);
    CHECK(wait_until([&] { return ext.poses_on("/e2e/env").size() == 1 && ext.poses_on("/e2e/msg").size() == 1; }));
    CHECK(wait_until([&] {
        std::lock_guard<std::mutex> lk(ext.mu);
        return ext.ints.size() == 1;
    }));
    const auto env = ext.poses_on("/e2e/env"), msg = ext.poses_on("/e2e/msg");
    CHECK(env.size() == 1 && stamp_is(env[0], 7, 500) && env[0].pose.position.x == 2.0 &&
          env[0].header.frame_id == "map");
    CHECK(msg.size() == 1 && stamp_is(msg[0], 0, 0) && msg[0].pose.position.x == 2.0);  // as the handler wrote it
    {
        std::lock_guard<std::mutex> lk(ext.mu);
        CHECK(ext.ints.size() == 1 && ext.ints[0] == 5);
    }
    const auto s = box->box().stats();
    const auto* rp = ros_in(s, "pose");
    CHECK(rp && rp->topic == "/e2e/pose" && rp->received == 1 && rp->zero_stamp == 1);
    CHECK(health_of(s, "in") == fw::Health::degraded);
    std::uint64_t sent = 0;
    for (const auto& o : s.ros_out) sent += o.sent;
    CHECK(sent == 3);
    box->shutdown();
    // Its ROS subscriptions go with it (one its own callback held lived on: with it the rmw node and the DDS
    // participant, whose teardown at exit then crashed)
    CHECK(wait_until([&] { return pub->get_subscription_count() == 0 && ipub->get_subscription_count() == 0; }));
}

// The ROS boundary's ingress: with one executor thread, as fw_container's data thread, a
// message slow to deserialize does not hold up another topic of the box: the callback hands the bytes to a worker
TEST_CASE(a_slow_message_does_not_hold_up_other_topics) {
    fw::GraphSpec g;
    g.add("in", "slow_in").add("s", "slow_sink").add("f", "fast_sink");  // 2 workers
    bind(g, "in", "slow", "/ingress/slow");
    bind(g, "in", "fast", "/ingress/fast");
    g.connect("in.slow", "s.x").connect("in.fast", "f.x");
    auto box = std::make_shared<fw::ros::BoxNode>(g, "", rclcpp::NodeOptions());
    External ext("ingress_ext");
    auto slow = ext.node->create_publisher<Int32>("/ingress/slow", 10);
    auto fast = ext.node->create_publisher<Int32>("/ingress/fast", 10);
    rclcpp::executors::SingleThreadedExecutor exec;
    exec.add_node(box->get_node_base_interface());
    exec.add_node(ext.node);
    std::thread th([&] { exec.spin(); });
    CHECK(up({box}));
    CHECK(wait_until([&] { return slow->get_subscription_count() == 1 && fast->get_subscription_count() == 1; }));
    Int32 m;
    m.data = 1;
    slow->publish(m);
    CHECK(wait_until([&] { return slow_converting.load(); }, 5000ms));
    for (int i = 0; i < 5; ++i) fast->publish(m);
    CHECK(wait_until([&] { return fast_got.load() == 5 || slow_done.load(); }, 5000ms));
    if (fast_before_slow != 5)
        std::printf("  fast delivered %d, %d of them before the slow one was deserialized\n", fast_got.load(),
                    fast_before_slow.load());
    CHECK(fast_before_slow == 5);  // all of them while the slow one was still being deserialized
    CHECK(wait_until([&] { return slow_done.load(); }, 5000ms));
    CHECK(box->box().wait_quiescent(5s));
    box->shutdown();
    exec.cancel();
    th.join();
}

TEST_CASE(qos_mismatch_is_reported) {
    // A best_effort publisher cannot serve the default reliable subscription: reported, not silently empty
    fw::GraphSpec g;
    g.add("in", "pose_in").add("z", "pose_zero");
    bind(g, "in", "pose", "/qos/pose");
    bind(g, "in", "plain", "/qos/plain");
    g.connect("in.pose", "z.p");
    auto box = std::make_shared<fw::ros::BoxNode>(g, "", rclcpp::NodeOptions());
    External ext("qos_ext");
    auto pub = ext.node->create_publisher<PoseStamped>("/qos/pose", rclcpp::SensorDataQoS());
    Spinner spin({box}, {ext.node});
    CHECK(up({box}));
    CHECK(wait_until([&] {
        const auto s = box->box().stats();
        const auto* r = ros_in(s, "pose");
        return r && r->qos_incompatible >= 1;
    }));
    CHECK(health_of(box->box().stats(), "in") == fw::Health::degraded);
    box->shutdown();
}

TEST_CASE(boundary_across_boxes) {
    // ROS input in box a, ROS output in box b: the envelope stamp (from header.stamp) crosses, so stamp: envelope
    // writes the input's sensor time even though the handler in b zeroed header.stamp
    fw::GraphSpec g;
    g.box("xa");
    g.box("xb");
    g.add("in", "pose_in", "xa").add("z", "pose_zero", "xb").add("out", "pose_out", "xb");
    bind(g, "in", "pose", "/xb/pose");
    bind(g, "in", "plain", "/xb/plain");
    bind(g, "out", "env", "/xb/env");
    bind(g, "out", "msg", "/xb/msg");
    bind(g, "out", "plain", "/xb/plain_out");
    g.connect("in.pose", "z.p").connect("z.out", "out.env");
    auto a = std::make_shared<fw::ros::BoxNode>(g, "xa", rclcpp::NodeOptions());
    auto b = std::make_shared<fw::ros::BoxNode>(g, "xb", rclcpp::NodeOptions());
    External ext("xb_ext");
    ext.listen_pose("/xb/env");
    auto pub = ext.node->create_publisher<PoseStamped>("/xb/pose", 10);
    Spinner spin({a, b}, {ext.node});
    CHECK(up({a, b}));
    CHECK(wait_until([&] {
        return pub->get_subscription_count() == 1 && b->count_subscribers("/xb/env") >= 1 &&
               a->count_subscribers("/fw/xa/in/pose") >= 1;
    }));
    pub->publish(pose(11, 22, 0.5));
    CHECK(wait_until([&] { return ext.poses_on("/xb/env").size() == 1; }));
    const auto env = ext.poses_on("/xb/env");
    CHECK(env.size() == 1 && stamp_is(env[0], 11, 22) && env[0].pose.position.x == 1.5);
    a->shutdown();
    b->shutdown();
}

namespace {
// 1: degraded, 2: error (its box stops: on_error stop_box)
void health_flip(fw::Context& ctx, const int& x) {
    if (x == 1) ctx.report(fw::Health::degraded, "imu late");
    if (x == 2) ctx.report(fw::Health::error, "imu gone");
}
}  // namespace
FW_REGISTER_ALGORITHM(health_flip, INPUTS(("x", int, trigger, QUEUE(4, drop_oldest))));

TEST_CASE(health_on_diagnostics_and_stop_box) {
    // Block health reaches /diagnostics; on_error: stop_box takes the lifecycle node to inactive
    fw::GraphSpec g;
    g.box("hb");
    g.add("r", "health_flip", "hb");
    g.block("r").on_error = fw::OnError::stop_box;
    auto box = std::make_shared<fw::ros::BoxNode>(g, "hb", rclcpp::NodeOptions());
    auto ext = std::make_shared<rclcpp::Node>("diag_ext");
    std::mutex mu;
    std::vector<diagnostic_msgs::msg::DiagnosticStatus> seen;
    auto sub = ext->create_subscription<diagnostic_msgs::msg::DiagnosticArray>(
        "/diagnostics", 10, [&](diagnostic_msgs::msg::DiagnosticArray::ConstSharedPtr m) {
            std::lock_guard<std::mutex> lk(mu);
            for (const auto& st : m->status) seen.push_back(st);
        });
    Spinner spin({box}, {ext});
    CHECK(up({box}));
    auto saw = [&](const std::string& name, std::uint8_t level, const std::string& part) {
        return wait_until([&] {
            std::lock_guard<std::mutex> lk(mu);
            for (const auto& st : seen)
                if (st.name == name && st.level == level && st.message.find(part) != std::string::npos) return true;
            return false;
        });
    };
    CHECK(saw("fw/hb/r", diagnostic_msgs::msg::DiagnosticStatus::OK, "ok"));  // once a second
    box->box().push("r.x", fw::make_msg(1, fw::Time{1}));
    CHECK(saw("fw/hb/r", diagnostic_msgs::msg::DiagnosticStatus::WARN, "imu late"));
    {
        std::lock_guard<std::mutex> lk(mu);
        bool has_source = false;
        for (const auto& st : seen)
            for (const auto& kv : st.values)
                if (st.name == "fw/hb/r" && kv.key == "report" && kv.value == "degraded: imu late") has_source = true;
        CHECK(has_source);
    }
    box->box().push("r.x", fw::make_msg(2, fw::Time{2}));
    CHECK(wait_until(
        [&] { return box->get_current_state().id() == lifecycle_msgs::msg::State::PRIMARY_STATE_INACTIVE; }));
    CHECK(saw("fw/hb", diagnostic_msgs::msg::DiagnosticStatus::ERROR,
              "stopped: block 'r' entered error (on_error: stop_box)"));
    box->shutdown();
}

namespace {
std::mutex tick_mu;
std::vector<std::int64_t> tick_stamps;
void sim_tick(fw::Context&, int& out) { out = 0; }
void sim_sink(fw::Msg<int> x) {
    std::lock_guard<std::mutex> lk(tick_mu);
    tick_stamps.push_back(x.stamp().ns);
}
std::size_t ticks() {
    std::lock_guard<std::mutex> lk(tick_mu);
    return tick_stamps.size();
}
}  // namespace
FW_REGISTER_ALGORITHM(sim_tick, OUTPUTS(("out", int)), PERIOD(10ms));
FW_REGISTER_ALGORITHM(sim_sink, INPUTS(("x", int, trigger, QUEUE(256, drop_oldest))));

TEST_CASE(period_follows_clock) {
    // use_sim_time: PERIOD ticks on /clock and stops while it pauses
    fw::GraphSpec g;
    g.box("sim");
    g.add("t", "sim_tick", "sim").add("s", "sim_sink", "sim").connect("t.out", "s.x");
    rclcpp::NodeOptions o;
    o.parameter_overrides({rclcpp::Parameter("use_sim_time", true)});
    auto box = std::make_shared<fw::ros::BoxNode>(g, "sim", o);
    auto ext = std::make_shared<rclcpp::Node>("clock_ext");
    auto pub = ext->create_publisher<rosgraph_msgs::msg::Clock>("/clock", rclcpp::ClockQoS());
    Spinner spin({box}, {ext});
    CHECK(up({box}));
    std::this_thread::sleep_for(200ms);
    CHECK(ticks() == 0);  // no /clock yet
    auto publish = [&](std::int64_t ns) {
        rosgraph_msgs::msg::Clock c;
        c.clock = rclcpp::Time(ns);
        pub->publish(c);
    };
    const std::int64_t t0 = 100'000'000'000;
    CHECK(wait_until([&] {
        publish(t0);
        std::this_thread::sleep_for(20ms);
        return box->get_clock()->now().nanoseconds() == t0;
    }));
    for (int k = 1; k <= 30; ++k) {  // 300 ms of simulated time
        publish(t0 + k * 10'000'000);
        std::this_thread::sleep_for(5ms);
    }
    CHECK(wait_until([&] { return ticks() >= 25; }));
    std::this_thread::sleep_for(300ms);
    const auto n = ticks();
    CHECK(n <= 30);
    {
        std::lock_guard<std::mutex> lk(tick_mu);
        bool on_sim = true;
        for (auto s : tick_stamps) on_sim = on_sim && s > t0 && s <= t0 + 300'000'000 && (s - t0) % 10'000'000 == 0;
        CHECK(on_sim);  // stamped on the simulated clock
    }
    std::this_thread::sleep_for(300ms);
    CHECK(ticks() == n);  // paused
    box->shutdown();
}

int main(int argc, char** argv) {
    rclcpp::init(argc, argv);
    const int r = fwtest::run_all();
    rclcpp::shutdown();
    return r;
}
