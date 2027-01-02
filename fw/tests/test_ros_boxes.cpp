// Cross-box connections over ROS 2: BoxNodes in one process (through DDS) and in two processes.
// Built only with ROS 2 and fw_msgs; run with fw_msgs sourced.

#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <fw_msgs/msg/bt_checkpoint.hpp>
#include <fw_msgs/msg/bt_status.hpp>
#include <fw_msgs/msg/bt_trace.hpp>
#include <fw_msgs/msg/bt_tree_info.hpp>
#include <fw_msgs/msg/envelope.hpp>
#include <fw_msgs/msg/flow.hpp>
#include <geometry_msgs/msg/pose_stamped.hpp>
#include <lifecycle_msgs/msg/state.hpp>
#include <rclcpp/rclcpp.hpp>
#include <rclcpp/serialization.hpp>
#include <sensor_msgs/msg/image.hpp>
#include <std_msgs/msg/int32.hpp>

#ifdef FW_TEST_IMAGE
#include <opencv2/core.hpp>

#include "fw/ros/msgs/image.hpp"
#endif

#include "../src/text.hpp"
#include "box_test.hpp"
#include "check.hpp"
#include "fw/fw.hpp"
#include "fw/ros/box_node.hpp"
#include "fw/ros/envelope.hpp"
#include "fw/ros/sim_world.hpp"
#include "ros_test.hpp"

extern char** environ;

using namespace std::chrono_literals;
using Int32 = std_msgs::msg::Int32;
using PoseStamped = geometry_msgs::msg::PoseStamped;
using RosImage = sensor_msgs::msg::Image;

namespace {

using fwtest::Node;
using fwtest::Spinner;
using fwtest::up;
using fwtest::wait_until;

struct Got {
    std::string sink;
    int value;
    std::int64_t stamp;
};
std::mutex got_mu;
std::vector<Got> got;

void record(const std::string& sink, int v, std::int64_t stamp) {
    std::lock_guard<std::mutex> lk(got_mu);
    got.push_back({sink, v, stamp});
}
std::vector<Got> got_of(const std::string& sink) {
    std::lock_guard<std::mutex> lk(got_mu);
    std::vector<Got> r;
    for (const auto& g : got)
        if (g.sink == sink) r.push_back(g);
    return r;
}
void clear_got() {
    std::lock_guard<std::mutex> lk(got_mu);
    got.clear();
}

void relay(const Int32& x, Int32& y) { y.data = x.data + 1; }
void collect(fw::Msg<Int32> x) { record("collect", x->data, x.stamp().ns); }
void collect2(fw::Msg<Int32> x) { record("collect2", x->data, x.stamp().ns); }

// Header stamps are content: a deliberately zero stamp (TF "latest") must survive the crossing
void pose_fwd(const PoseStamped& p, PoseStamped& out) { out = p; }
void pose_sink(fw::Msg<PoseStamped> p) {
    record("pose_header", static_cast<int>(p->header.stamp.sec * 1000 + p->header.stamp.nanosec), p.stamp().ns);
}

void big_fwd(const RosImage& in, RosImage& out) { out = in; }
void big_sink(const RosImage& img) { record("big", static_cast<int>(img.data.size()), 0); }

// Cross-box cycle with a latest connection (R1 allows it): ping adds pong's feedback
void ping(const Int32& tick, const Int32& fb, Int32& out) { out.data = tick.data + fb.data; }
void pong(const Int32& x, Int32& y) { y.data = x.data * 10; }
void ping_sink(fw::Msg<Int32> x) { record("ping", x->data, x.stamp().ns); }

// EOS across boxes
std::atomic<bool> eos_gate{true};  // eos_five waits for it
void eos_five(fw::DriverContext& ctx) {
    while (!eos_gate && ctx.ok()) std::this_thread::sleep_for(1ms);
    if (!ctx.ok()) return;
    for (int k = 1; k <= 5; ++k) {
        Int32 m;
        m.data = k;
        ctx.emit("out", m, fw::Time{k});
    }
    ctx.eos();
}
void live_feed(fw::DriverContext& ctx) {  // a live source: never ends
    for (int k = 1; ctx.sleep_for(std::chrono::milliseconds(20)); ++k) {
        Int32 m;
        m.data = k;
        ctx.emit("out", m, fw::Time{k});
    }
}
struct TickEos {  // only PERIOD: ends with its box's trigger sources
    void on_tick() {}
    void on_eos() { record("tick_eos", 1, 0); }
};
struct EosSink {
    int n = 0;
    void on_x(const Int32& x) {
        ++n;
        record("eos_sink", x.data, 0);
    }
    void on_eos() { record("eos_sink_end", n, 0); }
};

#ifdef FW_TEST_IMAGE
void img_fwd(const fw::Image& in, fw::Image& out) { out = in; }
std::mutex img_mu;
fw::Image img_got;
void img_sink(const fw::Image& img) {
    std::lock_guard<std::mutex> lk(img_mu);
    img_got = {img.mat.clone(), img.encoding, img.frame_id};
}
#endif

}  // namespace

FW_REGISTER_ALGORITHM(relay, INPUTS(("x", Int32, trigger, QUEUE(64, drop_oldest))), OUTPUTS(("y", Int32, STREAM(64))));
FW_REGISTER_ALGORITHM(collect, INPUTS(("x", Int32, trigger, QUEUE(256, drop_oldest))));
FW_REGISTER_ALGORITHM(collect2, INPUTS(("x", Int32, trigger, QUEUE(256, drop_oldest))));
FW_REGISTER_ALGORITHM(pose_fwd, INPUTS(("p", PoseStamped, trigger)), OUTPUTS(("out", PoseStamped, STREAM(4))));
FW_REGISTER_ALGORITHM(pose_sink, INPUTS(("p", PoseStamped, trigger, QUEUE(4, drop_oldest))));
FW_REGISTER_ALGORITHM(big_fwd, INPUTS(("img", RosImage, trigger, QUEUE(8, drop_oldest))),
                      OUTPUTS(("out", RosImage, STREAM(8))));
FW_REGISTER_ALGORITHM(big_sink, INPUTS(("img", RosImage, trigger, QUEUE(8, drop_oldest))));
FW_REGISTER_ALGORITHM(ping,
                      INPUTS(("tick", Int32, trigger, QUEUE(16, drop_oldest)), ("fb", Int32, latest, INIT(Int32()))),
                      OUTPUTS(("out", Int32, STREAM(16))));
FW_REGISTER_ALGORITHM(pong, INPUTS(("x", Int32, trigger, QUEUE(16, drop_oldest))), OUTPUTS(("y", Int32)));
FW_REGISTER_ALGORITHM(ping_sink, INPUTS(("x", Int32, trigger, QUEUE(64, drop_oldest))));
FW_REGISTER_DRIVER(eos_five, OUTPUTS(("out", Int32)));
FW_REGISTER_DRIVER(live_feed, OUTPUTS(("out", Int32)));
FW_REGISTER_ALGORITHM_CLASS(TickEos, ON_PERIOD(10ms, &TickEos::on_tick), ON_EOS(&TickEos::on_eos));
FW_REGISTER_ALGORITHM_CLASS(EosSink, ON(("x", Int32, trigger, QUEUE(64, drop_oldest)), &EosSink::on_x),
                            ON_EOS(&EosSink::on_eos));
#ifdef FW_TEST_IMAGE
FW_REGISTER_ALGORITHM(img_fwd, INPUTS(("img", fw::Image, trigger)), OUTPUTS(("out", fw::Image, STREAM(2))));
FW_REGISTER_ALGORITHM(img_sink, INPUTS(("img", fw::Image, trigger, QUEUE(2, drop_oldest))));
#endif

namespace {

// FW_TEST_PROFILE=prod runs every case over the shared memory link (ctest ros_boxes_shm), except
// those whose sender is a raw DDS publisher of the test (dds_box)
fw::Profile test_profile() {
    const char* p = std::getenv("FW_TEST_PROFILE");
    return p && std::string(p) == "prod" ? fw::Profile::prod : fw::Profile::dev;
}
bool over_shm() { return test_profile() == fw::Profile::prod; }
std::shared_ptr<fw::ros::BoxNode> make_box(fw::GraphSpec g, const std::string& box) {
    g.profile = test_profile();
    return std::make_shared<fw::ros::BoxNode>(std::move(g), box);
}
std::shared_ptr<fw::ros::BoxNode> dds_box(fw::GraphSpec g, const std::string& box) {
    g.profile = fw::Profile::dev;
    return std::make_shared<fw::ros::BoxNode>(std::move(g), box);
}

template <class T>
fw::Msg<T> msg(T v, std::int64_t stamp = 0) {
    return fw::make_msg(std::move(v), fw::Time{stamp});
}

Int32 i32(int v) {
    Int32 m;
    m.data = v;
    return m;
}

void down(const std::vector<Node>& nodes) {
    for (const auto& n : nodes) n->shutdown();
}

// Waits until every cross-box topic of the nodes has its publisher and subscriptions matched (or its ring attached)
bool matched(const std::vector<Node>& nodes) {
    return wait_until([&] {
        for (const auto& n : nodes) {
            if (!n->links_attached()) return false;  // the shared memory link
            for (const auto& o : n->box().remote_outputs())
                if (o.over_ros && n->count_subscribers(o.topic) == 0) return false;
            for (const auto& i : n->box().remote_inputs())
                if (i.link == fw::Link::ros && n->count_publishers(i.topic) == 0) return false;
        }
        return true;
    });
}

const fw::RemoteInStats* rin(const fw::BoxStats& s, const std::string& topic) {
    for (const auto& r : s.remote_in)
        if (r.topic == topic) return &r;
    return nullptr;
}

// Whether the box comes to count n messages from the topic. The thread that delivers a message counts it after it has
// posted its work: a handler may have run, and the test have seen that, before the count says so.
bool counted(const Node& box, const std::string& topic, std::uint64_t n) {
    return wait_until([&] {
        const auto s = box->box().stats();
        const auto* r = rin(s, topic);
        return r && r->received >= n;
    });
}

fw::GraphSpec chain_graph() {
    // a.r1 -> b.r2 -> c.s ; a.r1 -> c.s2 (one output to two boxes)
    fw::GraphSpec g;
    g.box("a");
    g.box("b");
    g.box("c");
    g.add("r1", "relay", "a").add("r2", "relay", "b").add("s", "collect", "c").add("s2", "collect2", "c");
    g.connect("r1.y", "r2.x").connect("r2.y", "s.x").connect("r1.y", "s2.x");
    return g;
}

}  // namespace

TEST_CASE(sim_world_of_another_ros_distribution_says_what_to_do) {
    // A world on another ROS distribution (a Jazzy one, say) is refused before anything of the graph is looked at,
    // with what to start it with; one that sends no ros_distro, too
    fw::GraphSpec g;
    const auto why = fw::ros::check_world(R"({"proto": 1, "op": "world", "ros_distro": "not_a_distro"})", g);
    CHECK(why.find("the world runs on ROS not_a_distro and this fw is built for ROS ") == 0);
    CHECK(why.find(": start the world with ROS ") != std::string::npos);
    const auto none = fw::ros::check_world(R"({"proto": 1, "op": "world"})", g);
    CHECK(none.find("the world runs on ROS (none)") == 0);
}

// The robot the graph was written for and the one the world loaded are the same one, or the box does not start
TEST_CASE(sim_world_with_another_robot_of_the_same_name_is_refused) {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / ("fw_same_robot_" + std::to_string(::getpid()));
    const fs::path mine = dir / "project" / "rover", shared = dir / "assets" / "robots" / "rover";
    fs::remove_all(dir);
    fs::create_directories(mine);
    fs::create_directories(shared);
    auto write = [](const fs::path& p, const std::string& text) { std::ofstream(p / "robot.yaml") << text; };
    auto rover = [](const std::string& rate) {
        return "fw_robot: 1\nname: rover\nsensors:\n  imu: { kind: imu, frame: imu_link, rate: " + rate + " }\n";
    };
    const char* ros = std::getenv("ROS_DISTRO");  // what fw is built for, in the shell its tests run in
    const std::string distro = ros ? ros : "";
    // The world's message: what it loaded as proto_minor 3 says it, or the folder it read it from, or neither
    auto world = [&](const std::string& more) {
        return R"({"proto": 1, "op": "world", "ros_distro": ")" + distro +
               R"(", "instances": [{"ns": "r1", "robot": "rover", "fw_robot": 1, "sensors": {"imu": {"kind": "imu"}})" +
               more + "}]}";
    };
    auto text = [](const std::string& yaml) { return ", \"robot_text\": " + fw::internal::json_string(yaml); };
    const std::string folder = R"(, "robot_dir": "/robots/rover")";
    auto graph = [&](bool with_path) {
        fw::GraphSpec g;
        g.sim = fw::SimSpec{};
        fw::GraphSpec::Robot r;
        r.name = r.kind = "rover";
        r.described = true;
        if (with_path) r.file = (mine / "robot.yaml").string();
        g.robots.push_back(r);
        return g;
    };
    auto check = [&](const std::string& message, bool with_path = true) {
        auto g = graph(with_path);
        return fw::ros::check_world(message, g);
    };
    ::setenv("FW_ASSETS_DIR", (dir / "assets").c_str(), 1);
    write(mine, rover("50"));
    write(shared, rover("200"));

    const std::string why = check(world(text(rover("200"))));
    CHECK(why.find("the world's 'r1' is not the robot of " + (mine / "robot.yaml").string() +
                   ": sensors.imu.rate is 50 in the file, 200 in the world. Make them the same: fw robots sync rover "
                   "--to-shared") == 0);
    CHECK(check(world(text("# the same\n" + rover("50.0")))).empty());
    CHECK(check(world(text("a: [")) + "").find("cannot be compared with") != std::string::npos);
    // An older world: the file it read
    CHECK(check(world(folder)).find("sensors.imu.rate is 50 in the file, 200 in the world") != std::string::npos);
    CHECK(check(world("")).empty());                         // neither: nothing to compare
    CHECK(check(world(text(rover("200"))), false).empty());  // named only: the world says what the robot is

    // The shared robot is the graph's by now, and the world has the one from before
    write(shared, rover("50"));
    CHECK(check(world(folder)).empty());
    CHECK(check(world(text(rover("200")) + folder)).find("The world loaded it before its robot.yaml changed: reload") !=
          std::string::npos);
    ::unsetenv("FW_ASSETS_DIR");
    fs::remove_all(dir);
}

TEST_CASE(envelope_layout_matches_rosidl) {
    const std::vector<std::uint8_t> payload = {0x00, 0x01, 0x00, 0x00, 7, 0, 0, 0};
    for (const std::string type : {"std_msgs/msg/Int32", "a/msg/Bc", "abc/msg/Defg"}) {  // every padding
        rclcpp::SerializedMessage m;
        fw::ros::encode_envelope(m, -123456789012345, 0x0123456789abcdefULL, type, payload.data(), payload.size());
        fw::ros::set_envelope_seq(m, 42);
        fw_msgs::msg::Envelope e;
        rclcpp::Serialization<fw_msgs::msg::Envelope>().deserialize_message(&m, &e);
        CHECK(e.stamp == -123456789012345 && e.seq == 42 && e.run == 0x0123456789abcdefULL && e.type == type &&
              e.payload == payload);
        // and the other way: what the rosidl type support writes, we read
        rclcpp::SerializedMessage back;
        rclcpp::Serialization<fw_msgs::msg::Envelope>().serialize_message(&e, &back);
        fw::ros::EnvelopeView v;
        CHECK(fw::ros::decode_envelope(back, v));
        CHECK(v.stamp == e.stamp && v.seq == 42 && v.run == e.run && v.type == type && v.size == payload.size() &&
              std::equal(payload.begin(), payload.end(), v.payload));
    }
}

TEST_CASE(flow_layout_matches_rosidl) {
    std::vector<fw::ros::FlowOutputState> outs = {
        {"/_fw/a/b/c", true, 5, 9, true, ""}, {"/_fw/a/bb/cc", false, 0, 9, true, ""}, {"/x", true, 77, 1, true, ""}};
    rclcpp::SerializedMessage m;
    fw::ros::encode_flow(m, "box1", outs);
    fw_msgs::msg::Flow f;
    rclcpp::Serialization<fw_msgs::msg::Flow>().deserialize_message(&m, &f);
    CHECK(f.box == "box1" && f.outputs.size() == 3 && f.outputs[0].topic == "/_fw/a/b/c" && f.outputs[0].ended &&
          f.outputs[0].sent == 5 && f.outputs[0].run == 9 && !f.outputs[1].ended && f.outputs[2].sent == 77 &&
          f.outputs[2].run == 1);
    rclcpp::SerializedMessage back;
    rclcpp::Serialization<fw_msgs::msg::Flow>().serialize_message(&f, &back);
    std::string box;
    std::vector<fw::ros::FlowOutputState> got;
    CHECK(fw::ros::decode_flow(back, box, got));
    CHECK(box == "box1" && got.size() == 3 && got[1].topic == "/_fw/a/bb/cc" && !got[1].ended && got[2].sent == 77 &&
          got[2].run == 1 && got[0].run == 9);
}

// fw's own CDR of the behavior messages is what rmw writes and reads
namespace {
template <class Fw, class Ros>
bool same_bytes(const Fw& value, const fw::WireCodec* codec, Ros& ros) {
    const std::vector<std::uint8_t> ours = fw::to_cdr(*codec, &value);
    rclcpp::SerializedMessage m(ours.size());
    std::memcpy(m.get_rcl_serialized_message().buffer, ours.data(), ours.size());
    m.get_rcl_serialized_message().buffer_length = ours.size();
    rclcpp::Serialization<Ros>().deserialize_message(&m, &ros);
    rclcpp::SerializedMessage back;
    rclcpp::Serialization<Ros>().serialize_message(&ros, &back);
    const auto& b = back.get_rcl_serialized_message();
    // rmw leaves alignment padding uninitialized: compare what fw reads back from rmw's bytes, encoded again
    std::vector<std::uint8_t> again;
    if (b.buffer_length == ours.size())
        again = fw::to_cdr(*codec, codec->from_cdr(b.buffer, b.buffer_length, nullptr).get());
    const bool same = again == ours;
    if (!same) {
        std::printf("    %zu bytes from fw, %zu from rmw\n", ours.size(), b.buffer_length);
        for (std::size_t i = 0; i < ours.size() && i < b.buffer_length; ++i)
            if (i < again.size() && ours[i] != again[i])
                std::printf("    byte %zu: fw %u, read back %u\n", i, unsigned{ours[i]}, unsigned{again[i]});
    }
    return same;
}
}  // namespace

TEST_CASE(behavior_messages_match_rosidl) {
    fw_msgs::msg::BtStatus s;
    CHECK(same_bytes(fw::BtStatus{fw::bt::Status::FAILURE, 7, 3}, fw::detail::bt_status_codec(), s));
    CHECK(s.result == fw_msgs::msg::BtStatus::FAILURE && s.tick_seq == 7 && s.root_ticks == 3);
    fw::BtTrace t;
    t.tick_seq = 9;
    t.stamp = fw::Time{-5};
    t.node = {0, 4, 2};
    t.status = {fw::bt::Status::RUNNING, fw::bt::Status::SKIPPED, fw::bt::Status::IDLE};
    t.ticked = {0, 4};
    fw_msgs::msg::BtTrace rt;
    CHECK(same_bytes(t, fw::detail::bt_trace_codec(), rt));
    CHECK(rt.tick_seq == 9 && rt.stamp == -5 && (rt.node == std::vector<std::uint32_t>{0, 4, 2}) &&
          (rt.status == std::vector<std::uint8_t>{1, 4, 0}) && (rt.ticked == std::vector<std::uint32_t>{0, 4}));
    fw::BtCheckpoint cp;
    cp.tick_seq = 12;
    cp.stamp = fw::Time{77};
    cp.reason = fw::BtCheckpoint::Reason::resync;
    cp.status = {fw::bt::Status::RUNNING, fw::bt::Status::IDLE, fw::bt::Status::SUCCESS};
    cp.result = {fw::bt::Status::RUNNING, fw::bt::Status::FAILURE, fw::bt::Status::SUCCESS};
    cp.last_tick = {12, 3, 12};
    cp.root_since = 10;
    fw_msgs::msg::BtCheckpoint rc;
    CHECK(same_bytes(cp, fw::detail::bt_checkpoint_codec(), rc));
    CHECK(rc.tick_seq == 12 && rc.stamp == 77 && rc.reason == fw_msgs::msg::BtCheckpoint::RESYNC &&
          (rc.status == std::vector<std::uint8_t>{1, 0, 2}) && (rc.result == std::vector<std::uint8_t>{1, 3, 2}) &&
          (rc.last_tick == std::vector<std::uint64_t>{12, 3, 12}) && rc.root_since == 10);
    fw::BtCheckpoint cp0;
    fw_msgs::msg::BtCheckpoint rc0;
    CHECK(same_bytes(cp0, fw::detail::bt_checkpoint_codec(), rc0));
    fw::BtTrace empty;
    fw_msgs::msg::BtTrace re;
    CHECK(same_bytes(empty, fw::detail::bt_trace_codec(), re));
    fw::BtTreeInfo i;
    i.block = "nav";
    i.tree = "trees/a.tree.yaml";
    i.sha256 = std::string(64, 'f');
    i.path = {"main", "approach/MoveTo", "x"};
    i.kind = {"Sequence", "MoveTo", "AlwaysSuccess"};
    i.parent = {-1, 0, 0};
    fw_msgs::msg::BtTreeInfo ri;
    CHECK(same_bytes(i, fw::detail::bt_tree_info_codec(), ri));
    CHECK(ri.block == "nav" && ri.path.size() == 3 && ri.path[1] == "approach/MoveTo" &&
          ri.kind[2] == "AlwaysSuccess" && (ri.parent == std::vector<std::int32_t>{-1, 0, 0}));
}

namespace {
fw::GraphSpec eos_graph(const std::string& a, const std::string& b) {
    fw::GraphSpec g;
    g.box(a);
    g.box(b).eos_timeout = 300ms;
    g.add("d", "eos_five", a).add("r", "relay", a).add("k", "EosSink", b);
    g.connect("d.out", "r.x").connect("r.y", "k.x");
    return g;
}
}  // namespace

TEST_CASE(eos_crosses_boxes) {
    clear_got();
    eos_gate = true;
    const auto g = eos_graph("ea", "eb");
    auto a = make_box(g, "ea");
    auto b = make_box(g, "eb");
    Spinner spin({a, b});
    eos_gate = false;  // b first, then the data
    CHECK(up({b}) && up({a}));
    CHECK(matched({a, b}));
    eos_gate = true;
    CHECK(wait_until([&] { return a->box().eos_done() && b->box().eos_done(); }));
    const auto r = got_of("eos_sink"), e = got_of("eos_sink_end");
    CHECK(r.size() == 5 && e.size() == 1 && e[0].value == 5);  // every message, then its end
    down({a, b});
}

TEST_CASE(eos_late_receiver_gets_the_current_state) {
    // The sender ended before the receiver existed: the receiver learns it from the latched state, and as its
    // volatile subscription missed the data, it ends at eos_timeout with the messages counted lost
    clear_got();
    eos_gate = true;
    const auto g = eos_graph("la2", "lb2");
    auto a = make_box(g, "la2");
    Spinner spin_a({a});
    CHECK(up({a}));
    CHECK(wait_until([&] { return a->box().eos_done(); }));
    auto b = make_box(g, "lb2");
    Spinner spin_b({b});
    CHECK(up({b}));
    CHECK(wait_until([&] { return b->box().eos_done(); }, 3000ms));
    const auto e = got_of("eos_sink_end");
    CHECK(e.size() == 1 && e[0].value == 0);
    const auto st = b->box().stats();
    CHECK(!st.remote_in.empty() && st.remote_in[0].lost == 5);
    down({a, b});
}

TEST_CASE(eos_no_stale_state_from_an_earlier_round) {
    // The sender ended a round, then starts a new one (deactivate / activate): a receiver created now must not take
    // the earlier round's end; it ends with the new round's data
    clear_got();
    eos_gate = true;
    const auto g = eos_graph("sa", "sb");
    auto a = make_box(g, "sa");
    Spinner spin_a({a});
    CHECK(up({a}));
    CHECK(wait_until([&] { return a->box().eos_done(); }));
    eos_gate = false;
    CHECK(a->deactivate().id() == lifecycle_msgs::msg::State::PRIMARY_STATE_INACTIVE);
    CHECK(a->activate().id() == lifecycle_msgs::msg::State::PRIMARY_STATE_ACTIVE);  // a new round, held back
    auto b = make_box(g, "sb");
    Spinner spin_b({b});
    CHECK(up({b}));
    CHECK(matched({a, b}));
    std::this_thread::sleep_for(600ms);  // past eos_timeout: an earlier round's end would have shown by now
    CHECK(!b->box().eos_done() && got_of("eos_sink_end").empty());
    eos_gate = true;
    CHECK(wait_until([&] { return b->box().eos_done(); }));
    const auto e = got_of("eos_sink_end");
    CHECK(e.size() == 1 && e[0].value == 5);
    const auto st = b->box().stats();
    CHECK(!st.remote_in.empty() && st.remote_in[0].lost == 0);
    down({a, b});
}

TEST_CASE(eos_after_the_sender_restarted) {
    // The sender's process restarted (a new run id, numbers from 1 again) and reports its end before this round's
    // data arrived, at exactly the number seen of the earlier process: that must not end the input, nor the
    // earlier process's late messages. Only the new run's last message does
    clear_got();
    fw::GraphSpec g;
    g.box("xa");
    g.box("xb").eos_timeout = 3s;
    g.add("r", "relay", "xa").add("k", "EosSink", "xb").connect("r.y", "k.x");
    auto b = dds_box(g, "xb");  // its sender is a raw DDS publisher
    auto raw = rclcpp::Node::make_shared("restarted_sender");
    auto pub = raw->create_generic_publisher("/_fw/xa/r/y", fw::ros::kEnvelopeType, rclcpp::QoS(64).reliable());
    rclcpp::QoS fq{rclcpp::KeepLast(1)};
    fq.reliable().transient_local();
    auto flow = raw->create_generic_publisher("/_fw/xa/flow", fw::ros::kFlowType, fq);
    rclcpp::executors::MultiThreadedExecutor exec;
    exec.add_node(b->get_node_base_interface());
    exec.add_node(raw);
    std::thread th([&] { exec.spin(); });
    CHECK(b->configure().id() == lifecycle_msgs::msg::State::PRIMARY_STATE_INACTIVE);
    CHECK(b->activate().id() == lifecycle_msgs::msg::State::PRIMARY_STATE_ACTIVE);
    CHECK(wait_until([&] { return pub->get_subscription_count() == 1 && flow->get_subscription_count() == 1; }));
    auto send = [&](std::uint64_t run, std::uint64_t seq) {
        rclcpp::SerializedMessage content;
        Int32 v = i32(int(seq));
        rclcpp::Serialization<Int32>().serialize_message(&v, &content);
        const auto& c = content.get_rcl_serialized_message();
        rclcpp::SerializedMessage m;
        fw::ros::encode_envelope(m, 5, run, "std_msgs/msg/Int32", c.buffer, c.buffer_length);
        fw::ros::set_envelope_seq(m, seq);
        pub->publish(m);
    };
    for (std::uint64_t k = 1; k <= 3; ++k) send(111, k);  // the earlier process, which then crashed
    CHECK(wait_until([&] { return got_of("eos_sink").size() == 3; }));
    rclcpp::SerializedMessage f;
    fw::ros::encode_flow(f, "xa", {{"/_fw/xa/r/y", true, 3, 222, true, ""}});  // the new process: ended after 3
    flow->publish(f);
    std::this_thread::sleep_for(300ms);
    CHECK(!b->box().eos_done());
    send(111, 4);  // a late message of the earlier process
    std::this_thread::sleep_for(300ms);
    CHECK(!b->box().eos_done());
    for (std::uint64_t k = 1; k <= 3; ++k) send(222, k);  // the new process's data
    CHECK(wait_until([&] { return b->box().eos_done(); }));
    const auto e = got_of("eos_sink_end");
    CHECK(e.size() == 1 && e[0].value == 7);
    const auto st = b->box().stats();
    CHECK(!st.remote_in.empty() && st.remote_in[0].lost == 0);  // a new run counts afresh: no loss
    exec.cancel();
    th.join();
    b->shutdown();
}

TEST_CASE(what_never_arrives_counts_as_lost) {
    // The sender's flow state says how many it sent: those after the last one that arrived, which no later message
    // shows as a gap, are lost too. Over best_effort a large message whose UDP fragment was dropped never arrives,
    // and when none does there is no gap at all
    // (docs/plans/issues/2026-12-30-best-effort-large-messages-lost-silently.md)
    clear_got();
    fw::GraphSpec g;
    g.box("na");
    g.box("nb").eos_timeout = 1s;
    g.add("r", "relay", "na").add("k", "EosSink", "nb").connect("r.y", "k.x");
    auto b = dds_box(g, "nb");  // its sender is a raw DDS publisher
    auto raw = rclcpp::Node::make_shared("unarrived_sender");
    auto pub = raw->create_generic_publisher("/_fw/na/r/y", fw::ros::kEnvelopeType, rclcpp::QoS(64).reliable());
    rclcpp::QoS fq{rclcpp::KeepLast(1)};
    fq.reliable().transient_local();
    auto flow = raw->create_generic_publisher("/_fw/na/flow", fw::ros::kFlowType, fq);
    rclcpp::executors::MultiThreadedExecutor exec;
    exec.add_node(b->get_node_base_interface());
    exec.add_node(raw);
    std::thread th([&] { exec.spin(); });
    CHECK(b->configure().id() == lifecycle_msgs::msg::State::PRIMARY_STATE_INACTIVE);
    CHECK(b->activate().id() == lifecycle_msgs::msg::State::PRIMARY_STATE_ACTIVE);
    CHECK(wait_until([&] { return pub->get_subscription_count() == 1 && flow->get_subscription_count() == 1; }));
    constexpr std::uint64_t run = 7;
    auto send = [&](std::uint64_t seq) {
        rclcpp::SerializedMessage content;
        Int32 v = i32(int(seq));
        rclcpp::Serialization<Int32>().serialize_message(&v, &content);
        const auto& c = content.get_rcl_serialized_message();
        rclcpp::SerializedMessage m;
        fw::ros::encode_envelope(m, 5, run, "std_msgs/msg/Int32", c.buffer, c.buffer_length);
        fw::ros::set_envelope_seq(m, seq);
        pub->publish(m);
    };
    auto state = [&](std::uint64_t sent, bool ended = false) {
        rclcpp::SerializedMessage f;
        fw::ros::encode_flow(f, "na", {{"/_fw/na/r/y", ended, sent, run, true, ""}});
        flow->publish(f);
        std::this_thread::sleep_for(700ms);  // longer than a message is given to arrive
    };
    auto lost = [&] {
        const auto st = b->box().stats();
        return st.remote_in.empty() ? std::uint64_t(99) : st.remote_in[0].lost;
    };
    state(2);  // the first state: the 2 sent before it are not counted
    for (std::uint64_t k = 3; k <= 5; ++k) send(k);
    CHECK(wait_until([&] { return got_of("eos_sink").size() == 3; }));
    state(12);
    CHECK(lost() == 0);  // 12 was said just now: those may still come
    state(12);
    CHECK(wait_until([&] { return lost() == 7; }));  // 6 to 12 never arrived
    send(13);                                        // the gap from 5 to 13 is the 7 counted already
    CHECK(wait_until([&] { return got_of("eos_sink").size() == 4; }));
    CHECK(lost() == 7);
    state(14, true);  // ended after 14, which never comes: the end counts it, once
    CHECK(wait_until([&] { return b->box().eos_done(); }, 5000ms));
    CHECK(lost() == 8);
    exec.cancel();
    th.join();
    b->shutdown();
}

TEST_CASE(what_was_sent_before_the_first_state_counts_at_the_end) {
    // The sender ended before this box subscribed, and its first flow state comes once the box is active: what it sent
    // before is not counted as never arriving, but the end still counts it as lost, once
    // (docs/plans/issues/2026-12-30-best-effort-large-messages-lost-silently.md, found under stress)
    clear_got();
    fw::GraphSpec g;
    g.box("pa");
    g.box("pb").eos_timeout = 1s;
    g.add("r", "relay", "pa").add("k", "EosSink", "pb").connect("r.y", "k.x");
    auto b = dds_box(g, "pb");
    auto raw = rclcpp::Node::make_shared("ended_sender");
    rclcpp::QoS fq{rclcpp::KeepLast(1)};
    fq.reliable().transient_local();
    auto flow = raw->create_generic_publisher("/_fw/pa/flow", fw::ros::kFlowType, fq);
    rclcpp::executors::MultiThreadedExecutor exec;
    exec.add_node(b->get_node_base_interface());
    exec.add_node(raw);
    std::thread th([&] { exec.spin(); });
    CHECK(b->configure().id() == lifecycle_msgs::msg::State::PRIMARY_STATE_INACTIVE);
    CHECK(b->activate().id() == lifecycle_msgs::msg::State::PRIMARY_STATE_ACTIVE);
    CHECK(wait_until([&] { return flow->get_subscription_count() == 1; }));
    rclcpp::SerializedMessage f;
    fw::ros::encode_flow(f, "pa", {{"/_fw/pa/r/y", true, 5, 9, true, ""}});  // ended after 5, none of them here
    flow->publish(f);
    CHECK(wait_until([&] { return b->box().eos_done(); }, 5000ms));
    const auto st = b->box().stats();
    CHECK(!st.remote_in.empty() && st.remote_in[0].lost == 5);
    exec.cancel();
    th.join();
    b->shutdown();
}

// The data executor reads the box's inputs while a transition takes them away
// (docs/plans/issues/2026-12-23-cleanup-while-senders-speak.md)
TEST_CASE(a_box_is_cleaned_up_while_its_senders_speak) {
    constexpr int kInputs = 40;
    fw::GraphSpec g;
    g.box("ua");
    g.box("ub");
    for (int i = 0; i < kInputs; ++i) {
        const std::string k = std::to_string(i);
        g.add("r" + k, "relay", "ua").add("k" + k, "collect", "ub").connect("r" + k + ".y", "k" + k + ".x");
    }
    auto raw = rclcpp::Node::make_shared("speaking_sender");
    rclcpp::QoS q{rclcpp::KeepLast(1)};
    q.reliable().transient_local();
    auto flow = raw->create_generic_publisher("/_fw/ua/flow", fw::ros::kFlowType, q);
    std::atomic<bool> stop{false};
    std::thread speaker([&] {  // every output ended after 3 messages that never come, each time in a new run
        for (std::uint64_t run = 1; !stop; ++run) {
            const std::string ring = over_shm() ? "/fw_no_ring_" + std::to_string(run) : "";
            std::vector<fw::ros::FlowOutputState> outs;
            for (int i = 0; i < kInputs; ++i)
                outs.push_back({"/_fw/ua/r" + std::to_string(i) + "/y", true, 3, run, true, ring});
            rclcpp::SerializedMessage m;
            fw::ros::encode_flow(m, "ua", outs);
            flow->publish(m);
            std::this_thread::sleep_for(200us);
        }
    });
    for (int round = 0; round < 10; ++round) {
        auto b = make_box(g, "ub");
        Spinner spin({b});
        CHECK(up({b}));
        CHECK(wait_until([&] { return flow->get_subscription_count() == 1; }));
        std::this_thread::sleep_for(std::chrono::milliseconds(5 + 7 * round));
        if (round % 2 == 0) {
            CHECK(b->deactivate().id() == lifecycle_msgs::msg::State::PRIMARY_STATE_INACTIVE);
            CHECK(b->cleanup().id() == lifecycle_msgs::msg::State::PRIMARY_STATE_UNCONFIGURED);
        }
        CHECK(b->shutdown().id() == lifecycle_msgs::msg::State::PRIMARY_STATE_FINALIZED);
    }
    stop = true;
    speaker.join();
}

TEST_CASE(eos_source_into_another_box_latest_only) {
    // A never-ending source that feeds only latest inputs of another box is not a trigger source of its own box,
    // as inside a box: the box ends with its other sources, and nothing warns
    clear_got();
    eos_gate = true;
    fw::GraphSpec g;
    g.box("la");
    g.box("lb");
    g.add("d", "eos_five", "la").add("k", "EosSink", "la").add("f", "live_feed", "la").add("p", "ping", "lb");
    g.add("t", "TickEos", "la");
    g.connect("d.out", "k.x").connect("f.out", "p.fb");
    {
        fw::Container::Options o;
        o.box = "la";
        const auto r = fw::Container(g, o).validate();
        CHECK(r.ok());
        for (const auto& w : r.warnings) CHECK(w.find("ON_EOS is never called") == std::string::npos);
    }
    auto a = make_box(g, "la");
    Spinner spin({a});
    CHECK(up({a}));
    CHECK(wait_until([&] { return a->box().eos_done(); }));
    const auto e = got_of("eos_sink_end");
    CHECK(e.size() == 1 && e[0].value == 5);
    CHECK(got_of("tick_eos").size() == 1);
    down({a});
}

TEST_CASE(three_boxes_in_one_process) {
    clear_got();
    auto a = make_box(chain_graph(), "a");
    auto b = make_box(chain_graph(), "b");
    auto c = make_box(chain_graph(), "c");
    const std::vector<Node> nodes{a, b, c};
    Spinner spin(nodes);
    CHECK(up(nodes));
    CHECK(matched(nodes));
    for (int i = 0; i < 50; ++i) CHECK(a->box().push("r1.x", msg(i32(i), 1000 + i)) == fw::PushResult::accepted);
    CHECK(wait_until([] { return got_of("collect").size() == 50 && got_of("collect2").size() == 50; }));
    const auto s = got_of("collect"), s2 = got_of("collect2");
    bool ordered = s.size() == 50 && s2.size() == 50;
    for (std::size_t i = 0; ordered && i < 50; ++i)
        ordered = s[i].value == int(i) + 2 && s[i].stamp == 1000 + int(i) && s2[i].value == int(i) + 1 &&
                  s2[i].stamp == 1000 + int(i);
    CHECK(ordered);  // STREAM: reliable, every item, in order, the envelope stamp preserved over two boxes
    CHECK(counted(c, "/_fw/b/r2/y", 50) && counted(c, "/_fw/a/r1/y", 50));
    const auto cs = c->box().stats();
    CHECK(rin(cs, "/_fw/b/r2/y") && rin(cs, "/_fw/b/r2/y")->received == 50 && rin(cs, "/_fw/b/r2/y")->lost == 0);
    CHECK(rin(cs, "/_fw/a/r1/y") && rin(cs, "/_fw/a/r1/y")->received == 50);
    CHECK(a->box().wait_quiescent(1s));  // the sender, too, counts after it has sent
    const auto as = a->box().stats();
    CHECK(as.remote_out.size() == 1 && as.remote_out[0].sent == 50);  // one publisher for two boxes
    down(nodes);
}

// A small message is delivered where it was received, a large one on a worker, later than that: neither overtakes the
// other
TEST_CASE(small_and_large_messages_stay_in_order) {
    clear_got();
    fw::GraphSpec g;
    g.box("a");
    g.box("b");
    g.add("f", "big_fwd", "a").add("s", "big_sink", "b").connect("f.out", "s.img");
    auto a = make_box(g, "a");
    auto b = make_box(g, "b");
    const std::vector<Node> nodes{a, b};
    Spinner spin(nodes);
    CHECK(up(nodes));
    CHECK(matched(nodes));
    std::vector<int> sizes;
    for (int round = 0; round < 10; ++round) {
        for (int i = 0; i < 8; ++i) {  // what the queues hold
            RosImage img;
            img.data.resize(static_cast<std::size_t>(sizes.size() + (i % 4 ? 0 : 2 << 20)));
            sizes.push_back(static_cast<int>(img.data.size()));
            a->box().push("f.img", msg(std::move(img)));
        }
        CHECK(wait_until([&] { return got_of("big").size() == sizes.size(); }));
    }
    std::vector<int> came;
    for (const auto& r : got_of("big")) came.push_back(r.value);
    CHECK(came == sizes);
    down(nodes);
}

TEST_CASE(a_gate_crosses_boxes) {  // its T brings the wire form and the codec, its STREAM the reliable connection
    clear_got();
    fw::GraphSpec g;
    g.box("a");
    g.box("b");
    g.add("r1", "relay", "a").add("g", "fw/Gate", "a").add("c", "collect", "b");
    g.blocks[1].init["when"] = true;
    g.connect("r1.y", "g.in").connect("g.out", "c.x");
    auto a = make_box(g, "a");
    auto b = make_box(g, "b");
    const std::vector<Node> nodes{a, b};
    Spinner spin(nodes);
    CHECK(up(nodes));
    CHECK(matched(nodes));
    for (int i = 0; i < 50; ++i) CHECK(a->box().push("r1.x", msg(i32(i), 1000 + i)) == fw::PushResult::accepted);
    CHECK(wait_until([] { return got_of("collect").size() == 50; }));
    const auto s = got_of("collect");
    bool ordered = s.size() == 50;
    for (std::size_t i = 0; ordered && i < 50; ++i) ordered = s[i].value == int(i) + 1 && s[i].stamp == 1000 + int(i);
    CHECK(ordered);
    down(nodes);
}

TEST_CASE(header_is_content_not_the_envelope) {
    clear_got();
    fw::GraphSpec g;
    g.box("a");
    g.box("b");
    g.add("f", "pose_fwd", "a").add("p", "pose_sink", "b").connect("f.out", "p.p");
    auto a = make_box(g, "a");
    auto b = make_box(g, "b");
    const std::vector<Node> nodes{a, b};
    Spinner spin(nodes);
    CHECK(up(nodes));
    CHECK(matched(nodes));
    PoseStamped zero;  // header.stamp 0: "use the latest transform"
    PoseStamped hw;    // header in a sensor clock: 7.5 s
    hw.header.stamp.sec = 7;
    hw.header.stamp.nanosec = 500;
    a->box().push("f.p", msg(zero, 123456));
    CHECK(wait_until([] { return got_of("pose_header").size() == 1; }));
    a->box().push("f.p", msg(hw, 999));
    CHECK(wait_until([] { return got_of("pose_header").size() == 2; }));
    const auto r = got_of("pose_header");
    CHECK(r.size() == 2 && r[0].value == 0 && r[0].stamp == 123456);  // header untouched, envelope crossed
    CHECK(r.size() == 2 && r[1].value == 7500 && r[1].stamp == 999);
    down(nodes);
}

TEST_CASE(large_messages_stream_without_loss) {
    clear_got();
    fw::GraphSpec g;
    g.box("a");
    g.box("b");
    g.add("f", "big_fwd", "a").add("s", "big_sink", "b").connect("f.out", "s.img");
    auto a = make_box(g, "a");
    auto b = make_box(g, "b");
    const std::vector<Node> nodes{a, b};
    Spinner spin(nodes);
    CHECK(up(nodes));
    CHECK(matched(nodes));
    RosImage img;
    img.width = 1920;
    img.height = 1080;
    img.encoding = "bgr8";
    img.step = 1920 * 3;
    img.data.assign(1920 * 1080 * 3, 0x5a);
    constexpr int n = 20;
    for (int i = 0; i < n; ++i) {
        CHECK(a->box().push("f.img", msg(img, i)) == fw::PushResult::accepted);
        // STREAM(8) holds the backlog; pace so the sender's input queue (8) does not overflow
        wait_until([i] { return got_of("big").size() + 8 > std::size_t(i + 1); }, 2000ms);
    }
    CHECK(wait_until([] { return got_of("big").size() == n; }, 10000ms));
    const auto r = got_of("big");
    CHECK(std::all_of(r.begin(), r.end(), [](const Got& x) { return x.value == 1920 * 1080 * 3; }));
    CHECK(counted(b, "/_fw/a/f/out", n));
    const auto bs = b->box().stats();
    CHECK(bs.remote_in.size() == 1 && bs.remote_in[0].lost == 0 && bs.remote_in[0].received == std::uint64_t(n));
    down(nodes);
}

TEST_CASE(cross_box_cycle_through_latest) {
    clear_got();
    fw::GraphSpec g;
    g.box("a");
    g.box("b");
    g.add("ping", "ping", "a").add("ps", "ping_sink", "a").add("pong", "pong", "b");
    g.connect("ping.out", "pong.x").connect("pong.y", "ping.fb").connect("ping.out", "ps.x");
    auto a = make_box(g, "a");
    auto b = make_box(g, "b");
    const std::vector<Node> nodes{a, b};
    Spinner spin(nodes);
    CHECK(a->box().validate().ok());
    CHECK(up(nodes));
    CHECK(matched(nodes));
    a->box().push("ping.tick", msg(i32(1)));  // fb = 0 (INIT): out 1, pong -> 10
    CHECK(wait_until([] { return got_of("ping").size() == 1; }));
    CHECK(wait_until([&] {
        const auto st = a->box().stats();
        return rin(st, "/_fw/b/pong/y") && rin(st, "/_fw/b/pong/y")->received == 1;
    }));
    a->box().push("ping.tick", msg(i32(2)));  // fb = 10: out 12
    CHECK(wait_until([] { return got_of("ping").size() == 2; }));
    const auto r = got_of("ping");
    CHECK(r.size() == 2 && r[0].value == 1 && r[1].value == 12);
    down(nodes);
}

#ifdef FW_TEST_IMAGE
TEST_CASE(type_adapter_crosses_boxes) {
    fw::GraphSpec g;
    g.box("a");
    g.box("b");
    g.add("f", "img_fwd", "a").add("s", "img_sink", "b").connect("f.out", "s.img");
    auto a = make_box(g, "a");
    auto b = make_box(g, "b");
    const std::vector<Node> nodes{a, b};
    Spinner spin(nodes);
    CHECK(up(nodes));
    CHECK(matched(nodes));
    fw::Image img{cv::Mat(48, 64, CV_8UC3), "bgr8", "cam0"};
    cv::randu(img.mat, cv::Scalar::all(0), cv::Scalar::all(255));
    a->box().push("f.img", msg(img, 77));
    CHECK(wait_until([] {
        std::lock_guard<std::mutex> lk(img_mu);
        return !img_got.mat.empty();
    }));
    std::lock_guard<std::mutex> lk(img_mu);
    CHECK(img_got.encoding == "bgr8" && img_got.frame_id == "cam0" && img_got.mat.size() == img.mat.size() &&
          cv::norm(img_got.mat, img.mat, cv::NORM_INF) == 0);
    down(nodes);
}
#endif

TEST_CASE(receiver_lifecycle) {
    clear_got();
    fw::GraphSpec g;
    g.box("la");
    g.box("lb");
    g.add("r", "relay", "la").add("s", "collect", "lb").connect("r.y", "s.x");
    auto a = make_box(g, "la");
    auto b = make_box(g, "lb");
    const std::vector<Node> nodes{a, b};
    Spinner spin(nodes);
    CHECK(up(nodes));
    CHECK(matched(nodes));
    a->box().push("r.x", msg(i32(1)));
    CHECK(wait_until([] { return got_of("collect").size() == 1; }));

    b->deactivate();  // the sender keeps sending; the receiver turns it away and counts it
    for (int i = 0; i < 5; ++i) a->box().push("r.x", msg(i32(10 + i)));
    CHECK(wait_until([&] {
        const auto st = b->box().stats();
        return !st.remote_in.empty() && st.remote_in[0].not_active == 5;
    }));
    b->activate();
    a->box().push("r.x", msg(i32(20)));
    CHECK(wait_until([] { return got_of("collect").size() == 2; }));

    b->deactivate();  // cleanup and configure again: the subscription is rebuilt
    b->cleanup();
    // cleanup drops the subscription: none is left on the topic (one its own callback held lived on, taking messages)
    CHECK(wait_until([&] { return a->count_subscribers(a->box().remote_outputs().at(0).topic) == 0; }));
    CHECK(b->configure().id() == lifecycle_msgs::msg::State::PRIMARY_STATE_INACTIVE);
    b->activate();
    // The new subscription matches the publisher asynchronously; until then messages are not delivered
    // (volatile), so probe until one arrives
    for (int k = 0; k < 50 && got_of("collect").size() < 3; ++k) {
        a->box().push("r.x", msg(i32(30 + k)));
        wait_until([] { return got_of("collect").size() >= 3; }, 100ms);
    }
    const auto r = got_of("collect");
    CHECK(r.size() >= 3 && r[0].value == 2 && r[1].value == 21 && r[2].value >= 31);
    CHECK(counted(b, "/_fw/la/r/y", 1));
    const auto st = b->box().stats();  // stats start again at configure; the sender's sequence went on: no loss
    CHECK(!st.remote_in.empty() && st.remote_in[0].received >= 1 && st.remote_in[0].lost == 0);
    down(nodes);
}

TEST_CASE(latest_reaches_late_receivers) {
    // A cross-box latest input gets the source's last message even when its box starts later, and again after
    // deactivate / activate (transient_local, subscribed while active). The same output also feeds a trigger input
    // there: that subscription is volatile, so the old message never triggers it.
    clear_got();
    fw::GraphSpec g;
    g.box("xa");
    g.box("xb");
    g.add("r", "relay", "xa").add("p", "ping", "xb").add("s", "ping_sink", "xb").add("c", "collect", "xb");
    g.connect("r.y", "p.fb").connect("r.y", "c.x").connect("p.out", "s.x");
    auto a = make_box(g, "xa");
    auto b = make_box(g, "xb");
    Spinner spin({a, b});
    CHECK(up({a}));
    a->box().push("r.x", msg(i32(6)));  // r.y = 7, sent before box xb exists
    CHECK(a->box().wait_quiescent(1s));
    CHECK(up({b}));
    auto ping_until = [&](int want) {
        return wait_until([&] {
            b->box().push("p.tick", msg(i32(100)));
            std::this_thread::sleep_for(20ms);
            for (const auto& r : got_of("ping"))
                if (r.value == want) return true;
            return false;
        });
    };
    CHECK(ping_until(107));  // tick 100 + the last value 7
    std::this_thread::sleep_for(200ms);
    CHECK(got_of("collect").empty());  // the old message did not trigger collect

    CHECK(b->deactivate().id() == lifecycle_msgs::msg::State::PRIMARY_STATE_INACTIVE);
    a->box().push("r.x", msg(i32(8)));  // 9, sent while xb is inactive: turned away there
    CHECK(a->box().wait_quiescent(1s));
    std::this_thread::sleep_for(200ms);
    CHECK(b->activate().id() == lifecycle_msgs::msg::State::PRIMARY_STATE_ACTIVE);
    CHECK(ping_until(109));  // picked up again on activate
    CHECK(got_of("collect").empty());
    CHECK(wait_until([&] {  // counted after the value is there, as counted() says
        for (const auto& r : b->box().stats().remote_in)
            if (r.latest) return r.received >= 1 && r.lost == 0;
        return false;
    }));
    down({a, b});
}

TEST_CASE(latest_skips_are_not_loss) {
    // A burst into a latest input whose box's executor is stopped: the depth-1 DDS reader keeps only the newest, and
    // the skipped ones are not counted as loss. Over shared memory the box's own thread reads: it may skip none
    clear_got();
    fw::GraphSpec g;
    g.box("ya");
    g.box("yb");
    g.add("r", "relay", "ya").add("p", "ping", "yb").add("s", "ping_sink", "yb");
    g.connect("r.y", "p.fb").connect("p.out", "s.x");
    auto a = make_box(g, "ya");
    auto b = make_box(g, "yb");
    Spinner spin_a({a});
    auto ping_until = [&](int want) {
        return wait_until([&] {
            b->box().push("p.tick", msg(i32(1000)));
            std::this_thread::sleep_for(20ms);
            for (const auto& r : got_of("ping"))
                if (r.value == want) return true;
            return false;
        });
    };
    {
        Spinner spin_b({b});
        CHECK(up({a, b}));
        CHECK(matched({a, b}));
        a->box().push("r.x", msg(i32(0)));  // 1
        CHECK(ping_until(1001));
    }
    for (int k = 1; k < 100; ++k) a->box().push("r.x", msg(i32(k)));  // 2 .. 100
    CHECK(a->box().wait_quiescent(2s));
    std::this_thread::sleep_for(300ms);
    {
        Spinner spin_b({b});
        CHECK(ping_until(1100));
        const auto st = b->box().stats();
        bool seen = false;
        for (const auto& r : st.remote_in) {
            if (!r.latest) continue;
            seen = r.received >= 2 && (r.received < 100 || over_shm()) && r.lost == 0;
            if (!seen) std::printf("    received %zu, lost %zu\n", std::size_t(r.received), std::size_t(r.lost));
        }
        CHECK(seen);
        down({a, b});
    }
}

TEST_CASE(sequence_gaps_types_and_garbage) {
    fw::GraphSpec g;
    g.box("qa");
    g.box("qb");
    g.add("q", "relay", "qa").add("s", "collect", "qb").connect("q.y", "s.x");
    auto b = dds_box(g, "qb");  // its sender is a raw DDS publisher
    auto raw = rclcpp::Node::make_shared("raw_sender");
    auto pub = raw->create_generic_publisher("/_fw/qa/q/y", fw::ros::kEnvelopeType, rclcpp::QoS(16).reliable());
    rclcpp::executors::MultiThreadedExecutor exec;
    exec.add_node(b->get_node_base_interface());
    exec.add_node(raw);
    std::thread th([&] { exec.spin(); });
    CHECK(b->configure().id() == lifecycle_msgs::msg::State::PRIMARY_STATE_INACTIVE);
    CHECK(b->activate().id() == lifecycle_msgs::msg::State::PRIMARY_STATE_ACTIVE);
    CHECK(wait_until([&] { return pub->get_subscription_count() == 1; }));

    auto send = [&](std::uint64_t seq, const std::string& type) {
        rclcpp::SerializedMessage content;
        Int32 v = i32(int(seq));
        rclcpp::Serialization<Int32>().serialize_message(&v, &content);
        const auto& c = content.get_rcl_serialized_message();
        rclcpp::SerializedMessage m;
        fw::ros::encode_envelope(m, 5, 1, type, c.buffer, c.buffer_length);
        fw::ros::set_envelope_seq(m, seq);
        pub->publish(m);
    };
    send(1, "std_msgs/msg/Int32");
    send(2, "std_msgs/msg/Int32");
    send(5, "std_msgs/msg/Int32");    // 3 and 4 lost
    send(1, "std_msgs/msg/Int32");    // the sender restarted: no loss
    send(2, "std_msgs/msg/Float64");  // a different block version
    rclcpp::SerializedMessage garbage(8);
    garbage.get_rcl_serialized_message().buffer_length = 3;
    pub->publish(garbage);
    CHECK(wait_until([&] {
        const auto st = b->box().stats();
        return !st.remote_in.empty() && st.remote_in[0].received == 4 && st.remote_in[0].type_mismatch == 1 &&
               st.remote_in[0].malformed == 1;
    }));
    const auto st = b->box().stats();
    CHECK(!st.remote_in.empty() && st.remote_in[0].lost == 2);
    b->shutdown();
    exec.cancel();
    th.join();
}

// a (this process) -> b (child process) -> c (this process)
fw::GraphSpec process_graph() {
    fw::GraphSpec g;
    g.box("pa");
    g.box("pb");
    g.box("pc");
    g.add("x1", "relay", "pa").add("x2", "relay", "pb").add("x3", "collect", "pc");
    g.connect("x1.y", "x2.x").connect("x2.y", "x3.x");
    return g;
}

int run_child() {
    auto b = make_box(process_graph(), "pb");
    b->configure();
    b->activate();
    rclcpp::executors::SingleThreadedExecutor exec;
    exec.add_node(b->get_node_base_interface());
    const auto end = std::chrono::steady_clock::now() + 30s;  // the parent ends it sooner
    while (rclcpp::ok() && std::chrono::steady_clock::now() < end) exec.spin_some(50ms);
    b->shutdown();
    return 0;
}

char** g_argv = nullptr;

// prod sends over the shared memory ring only (no DDS publisher), a link: ros connection stays
// on DDS, and boxes of different profiles put the receiving block in error instead of silently getting nothing
std::shared_ptr<fw::ros::BoxNode> box_in(fw::GraphSpec g, const std::string& box, fw::Profile profile) {
    g.profile = profile;
    return std::make_shared<fw::ros::BoxNode>(std::move(g), box);
}

fw::GraphSpec link_graph(const std::string& a, const std::string& b, std::optional<fw::Link> link = {}) {
    fw::GraphSpec g;
    g.box(a);
    g.box(b);
    g.add("r", "relay", a).add("s", "collect", b).connect("r.y", "s.x");
    g.edges.back().link = link;
    return g;
}

// One graph runs once per robot, each in the robot's namespace (--target sim): a box's hidden services keep apart, and
// what the caller gave the node stays
TEST_CASE(a_box_hides_what_rclcpp_adds_in_its_namespace) {
    auto g = link_graph("nsa", "nsb");
    rclcpp::NodeOptions o;
    o.arguments({"--ros-args", "-r", "__ns:=/r1"});
    o.parameter_overrides({rclcpp::Parameter("use_sim_time", true)});
    auto n = std::make_shared<fw::ros::BoxNode>(g, "nsa", o);
    CHECK(std::string(n->get_node_base_interface()->get_fully_qualified_name()) == "/r1/nsa");
    CHECK(n->get_parameter("use_sim_time").as_bool());
    std::set<std::string> mine;
    CHECK(wait_until([&] {
        mine.clear();
        for (const auto& [name, types] : n->get_service_names_and_types_by_node("nsa", "/r1")) mine.insert(name);
        return mine.size() >= 5;
    }));
    CHECK((mine == std::set<std::string>{"/r1/nsa/_fw/get_available_states", "/r1/nsa/_fw/get_transition_graph",
                                         "/r1/nsa/change_state", "/r1/nsa/get_available_transitions",
                                         "/r1/nsa/get_state"}));
}

TEST_CASE(prod_sends_over_the_ring_only) {
    for (const auto pinned : {false, true}) {
        clear_got();
        const auto g = link_graph("ma", "mb", pinned ? std::optional<fw::Link>(fw::Link::ros) : std::nullopt);
        auto a = box_in(g, "ma", fw::Profile::prod);
        auto b = box_in(g, "mb", fw::Profile::prod);
        const std::vector<Node> nodes{a, b};
        Spinner spin(nodes);
        CHECK(up(nodes));
        CHECK(matched(nodes));
        for (int i = 0; i < 20; ++i) CHECK(a->box().push("r.x", msg(i32(i), 100 + i)) == fw::PushResult::accepted);
        CHECK(wait_until([] { return got_of("collect").size() == 20; }));
        const auto r = got_of("collect");
        CHECK(r.size() == 20 && r.front().value == 1 && r.front().stamp == 100 && r.back().value == 20);
        // The data topic has a DDS publisher only when the connection is pinned to ros
        CHECK((b->count_publishers("/_fw/ma/r/y") > 0) == pinned);
        CHECK(counted(b, "/_fw/ma/r/y", 20));
        const auto st = b->box().stats();
        CHECK(st.remote_in.size() == 1 && st.remote_in[0].lost == 0 && st.remote_in[0].received == 20);
        down(nodes);
    }
}

TEST_CASE(boxes_of_different_profiles_are_an_error) {
    for (const auto sender_prod : {true, false}) {
        const auto g = link_graph(sender_prod ? "pa1" : "pa2", sender_prod ? "pb1" : "pb2");
        auto a = box_in(g, sender_prod ? "pa1" : "pa2", sender_prod ? fw::Profile::prod : fw::Profile::dev);
        auto b = box_in(g, sender_prod ? "pb1" : "pb2", sender_prod ? fw::Profile::dev : fw::Profile::prod);
        const std::vector<Node> nodes{a, b};
        Spinner spin(nodes);
        CHECK(up(nodes));
        CHECK(wait_until([&] {
            for (const auto& h : b->box().stats().health)
                if (h.block == "s" && h.health == fw::Health::error &&
                    h.message.find("different profiles") != std::string::npos)
                    return true;
            return false;
        }));
        down(nodes);
    }
}

TEST_CASE(two_processes) {
    clear_got();
    pid_t child = 0;
    char* args[] = {g_argv[0], const_cast<char*>("--child"), nullptr};
    CHECK(posix_spawn(&child, "/proc/self/exe", nullptr, nullptr, args, environ) == 0);
    auto a = make_box(process_graph(), "pa");
    auto c = make_box(process_graph(), "pc");
    const std::vector<Node> nodes{a, c};
    Spinner spin(nodes);
    CHECK(up(nodes));
    CHECK(matched(nodes));  // includes the child's publisher and subscription
    // The child's topics exist from its configure, but it accepts data only once active: warm up until one message
    // made it through all three boxes
    CHECK(wait_until(
        [&] {
            a->box().push("x1.x", msg(i32(-100), 1));
            std::this_thread::sleep_for(20ms);
            return !got_of("collect").empty();
        },
        10000ms));
    std::this_thread::sleep_for(100ms);
    clear_got();
    for (int i = 0; i < 10; ++i) a->box().push("x1.x", msg(i32(i), 500 + i));
    CHECK(wait_until([] { return got_of("collect").size() == 10; }, 10000ms));
    const auto r = got_of("collect");
    CHECK(r.size() == 10 && r.front().value == 2 && r.front().stamp == 500 && r.back().value == 11);
    down(nodes);
    kill(child, SIGTERM);
    int status = 0;
    waitpid(child, &status, 0);
}

int main(int argc, char** argv) {
    g_argv = argv;
    rclcpp::init(argc, argv);
    int rc = 0;
    if (argc > 1 && std::string(argv[1]) == "--child") rc = run_child();
    else rc = fwtest::run_all();
    rclcpp::shutdown();
    return rc;
}
