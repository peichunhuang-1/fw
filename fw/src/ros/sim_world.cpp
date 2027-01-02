#include "fw/ros/sim_world.hpp"

#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <map>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>
#include <tuple>

#include <rclcpp/rclcpp.hpp>
#include <rosgraph_msgs/msg/clock.hpp>
#include <std_msgs/msg/string.hpp>

#include "fw/robot_file.hpp"
#include "fw/robot_hardware.hpp"
#include "fw/sim_protocol.hpp"
#include "../json.hpp"
#include "../robot_compare.hpp"
#include "../robots_root.hpp"
#include "../text.hpp"

#ifndef FW_VERSION
#define FW_VERSION "0.0.0"
#endif
#ifndef FW_ROS_DISTRO
#define FW_ROS_DISTRO "humble"
#endif

namespace fw::ros {

namespace {

using internal::json_string;

constexpr int kProto = sim_protocol::proto;

// A topic's QoS, as the protocol has it
rclcpp::QoS qos(const sim_protocol::Topic& t) {
    rclcpp::QoS q(t.depth);
    q.reliable();
    if (t.latched) q.transient_local();
    return q;
}

// What a box and fw sim world both read from the world: its message (/fw_sim/world) and its time (/clock, in ns)
struct WorldSubscriptions {
    rclcpp::Subscription<std_msgs::msg::String>::SharedPtr world;
    rclcpp::Subscription<rosgraph_msgs::msg::Clock>::SharedPtr clock;
};
WorldSubscriptions subscribe_world(rclcpp::Node& node, std::function<void(const std::string&)> on_world,
                                   std::function<void(std::int64_t)> on_clock) {
    WorldSubscriptions s;
    s.world = node.create_subscription<std_msgs::msg::String>(
        sim_protocol::world.name, qos(sim_protocol::world),
        [f = std::move(on_world)](const std_msgs::msg::String& m) { f(m.data); });
    s.clock = node.create_subscription<rosgraph_msgs::msg::Clock>(
        sim_protocol::clock.name, qos(sim_protocol::clock),
        [f = std::move(on_clock)](const rosgraph_msgs::msg::Clock& c) {
            f(static_cast<std::int64_t>(c.clock.sec) * 1000000000 + c.clock.nanosec);
        });
    return s;
}

using internal::Json;
using internal::list_of;
using internal::member;
using internal::need_num;
using internal::parse_json;

// A member as a text: a string as it is, a number as JSON writes it, else empty
std::string str(const Json& j, const char* key) { return internal::text_of(j, key); }

std::string list(const std::vector<std::string>& v) {
    std::string s;
    for (const auto& x : v) s += (s.empty() ? "" : ", ") + x;
    return s.empty() ? "none" : s;
}

// The robot the world loaded: robot_text and model_sha256 (proto_minor 3). An older world says only which folder of
// the robots root it read, whose files are the next best: they may have changed since. None when it says neither.
std::optional<internal::RobotContent> content_in_world(const Json& instance) {
    if (const Json& text = member(instance, "robot_text"); text.is_string())
        return internal::RobotContent{text.get<std::string>(), {}, str(instance, "model_sha256")};
    const std::string dir = str(instance, "robot_dir");
    if (dir.empty()) return std::nullopt;
    std::string why;
    return internal::read_robot_content(internal::resolve_robots_root().dir / std::filesystem::path(dir).filename(),
                                        why);
}

// Why the graph's robot, when the graph names its robot.yaml, is not the one of this instance; empty when it is
std::string another_robot(const GraphSpec::Robot& robot, const Json& instance) {
    if (robot.file.empty()) return {};
    const auto theirs = content_in_world(instance);
    if (!theirs) return {};
    std::string why;
    const auto ours = internal::read_robot_content(std::filesystem::path(robot.file).parent_path(), why);
    if (!ours) return why;
    const auto differences = internal::robot_differences(*ours, *theirs, why);
    const std::string its = "the world's '" + robot.instance + "'";
    if (!why.empty()) return its + " cannot be compared with " + robot.file + ": " + why;
    if (differences.empty()) return {};
    // The shared robot is the graph's already: only the world has not read it since
    const auto shared = internal::read_robot_content(internal::resolve_robots_root().dir / robot.kind, why);
    const bool stale = shared && internal::robot_differences(*ours, *shared, why).empty() && why.empty();
    return its + " is not the robot of " + robot.file + ": " +
           internal::differences_text(differences, "the file", "the world") +
           (stale ? ". The world loaded it before its robot.yaml changed: reload the robot in fw sim"
                  : ". Make them the same: fw robots sync " + robot.kind +
                        " --to-shared (then reload the robot in fw sim) or --from-shared, or the robot's card on the "
                        "canvas; another robot has another name:");
}

}  // namespace

std::string check_world(const std::string& world_json, GraphSpec& g) {
    std::string not_json;
    const auto parsed = parse_json(world_json, &not_json);
    if (!parsed) return "the world's /fw_sim/world is not JSON: " + not_json;
    const Json& w = *parsed;
    if (!w.is_object() || str(w, "op") != "world")
        return "the world's /fw_sim/world is not a world message (op: world)";
    if (str(w, "proto") != std::to_string(kProto))
        return "the world speaks protocol proto " +
               (str(w, "proto").empty() ? std::string("(none)") : str(w, "proto")) + " and this fw speaks proto " +
               std::to_string(kProto) + " (sim-protocol.md)";
    if (str(w, "ros_distro") != FW_ROS_DISTRO)
        return "the world runs on ROS " +
               (str(w, "ros_distro").empty() ? std::string("(none)") : str(w, "ros_distro")) +
               " and this fw is built for ROS " FW_ROS_DISTRO ": start the world with ROS " FW_ROS_DISTRO
               "'s libraries (sim-protocol.md, the ROS distribution)";
    if (!g.sim) return "the graph has no sim target (sim:, or a block bound to the world)";
    if (!g.sim_robot()) return "the graph names no robot to drive (robots: <name>: { kind, path })";
    GraphSpec::Robot& robot = *g.sim_robot();
    // The mode is not checked here: the world takes the graph's from the box's hello (SimWorld::mode_taken)

    // The robot it drives: the one the graph or --instance names, else the world's only one of its kind
    const Json* found = nullptr;
    std::vector<std::string> all, same;
    for (const auto& i : list_of(w, "instances")) {
        const std::string ns = str(i, "ns");
        all.push_back(ns + " (" + str(i, "robot") + ")");
        if (str(i, "robot") == robot.kind) same.push_back(ns);
        if (!robot.instance.empty() && ns == robot.instance) found = &i;
    }
    if (!robot.instance.empty()) {
        if (!found) return "the world has no robot '" + robot.instance + "' (it has " + list(all) + ")";
        if (str(*found, "robot") != robot.kind)
            return "the world's '" + robot.instance + "' is a " + str(*found, "robot") + ", and the graph drives a " +
                   robot.kind;
    } else {
        if (same.empty()) return "the world has no " + robot.kind + " (it has " + list(all) + ")";
        if (same.size() > 1)
            return "the world has several " + robot.kind + ": " + list(same) + "; name one (robots: " + robot.name +
                   ": { instance } in the graph, or fw launch --instance)";
        robot.instance = same[0];
        for (const auto& i : list_of(w, "instances"))
            if (str(i, "ns") == robot.instance) found = &i;
    }
    const Json& chosen = *found;  // one of w's instances: same[0] is one
    const auto version = internal::num_or<int>(chosen, "fw_robot", 0);
    if (version < sim_protocol::fw_robot_oldest || version > sim_protocol::fw_robot)
        return "the world's '" + robot.instance + "' is described with fw_robot " + str(chosen, "fw_robot") +
               "; this fw reads fw_robot " + std::to_string(sim_protocol::fw_robot_oldest) + " to " +
               std::to_string(sim_protocol::fw_robot);
    if (const auto why = another_robot(robot, chosen); !why.empty()) return why;
    // Its hardware: as its robot.yaml writes it; none and {} are the same. Read as robot.yaml is: a robot file whose
    // hardware is the world's JSON, which YAML reads as it is (a flow mapping; strings in double quotes)
    {
        std::string text = "fw_robot: " + std::to_string(sim_protocol::fw_robot) +
                           "\nname: " + json_string(robot.kind.empty() ? std::string("robot") : robot.kind) + "\n";
        if (member(chosen, "hardware").is_object()) text += "hardware: " + member(chosen, "hardware").dump() + "\n";
        auto r = parse_robot_text(text, "the world's '" + robot.instance + "'");
        if (!r.robot)
            return "the world's '" + robot.instance +
                   "' hardware: " + (r.errors.empty() ? std::string("cannot be read") : r.errors[0]);
        set_world_hardware(robot.name, r.robot->hardware);
        if (!robot.described) robot.hardware = r.robot->hardware;
    }
    if (!robot.described) {  // the graph names the robot only: what it has is what the world built (with its types)
        const std::string prefix = "/" + robot.instance + "/";
        auto rel = [&](const std::string& t, const std::string& fallback) {
            return t.rfind(prefix, 0) == 0 ? t.substr(prefix.size()) : fallback;
        };
        // The members of an object member of the instance (sensors, actuators, truth); none when it is not one
        auto each = [&](const char* group, auto&& f) {
            const Json& o = member(chosen, group);
            if (o.is_object())
                for (auto kv = o.begin(); kv != o.end(); ++kv) f(kv.key(), kv.value());
        };
        each("sensors", [&](const std::string& n, const Json& v) {
            const std::string kind = str(v, "kind");
            robot.resources[n] = {kind, str(v, "type"), rel(str(v, "topic"), n), false};
            if (kind == "camera" || kind == "depth")
                robot.resources[n + "/camera_info"] = {"camera_info", "sensor_msgs/msg/CameraInfo", n + "/camera_info",
                                                       false};
        });
        each("actuators", [&](const std::string& n, const Json& v) {
            robot.resources[n] = {str(v, "kind"), str(v, "type"), rel(str(v, "topic"), n + "/cmd"), true};
        });
        each("truth", [&](const std::string& n, const Json& v) {
            const std::string topic = v.is_string() ? v.get<std::string>() : std::string();
            robot.resources["truth/" + n] = {"truth", "nav_msgs/msg/Odometry", rel(topic, "truth/" + n), false};
        });
        robot.described = true;
        std::set<std::string> unknown;
        for (const auto& b : g.blocks)
            if (b.targets.empty() || std::find(b.targets.begin(), b.targets.end(), Target::sim) != b.targets.end())
                for (const auto& [port, res] : b.sim)
                    if (!robot.resources.count(res)) unknown.insert("'" + res + "' (block '" + b.name + "')");
        if (!unknown.empty()) {
            std::vector<std::string> v(unknown.begin(), unknown.end());
            return "the world's '" + robot.instance + "' has no " + list(v) +
                   " (it has not built them yet, or the graph "
                   "was written for another robot)";
        }
    }

    // What the graph binds is what the world built
    auto kind_in = [&](const char* group, const std::string& name) -> std::string {
        return str(member(member(chosen, group), name), "kind");
    };
    std::set<std::string> missing;
    for (const auto& b : g.blocks) {
        if (b.sim.empty()) continue;
        if (!b.targets.empty() && std::find(b.targets.begin(), b.targets.end(), Target::sim) == b.targets.end())
            continue;
        for (const auto& [port, res] : b.sim) {
            auto it = robot.resources.find(res);
            if (it == robot.resources.end()) continue;  // reported when the graph was read
            const auto& r = it->second;
            std::string have;
            if (r.kind == "truth") {
                if (!internal::has(member(chosen, "truth"), res.substr(6)))
                    missing.insert("'" + res + "' (block '" + b.name + "')");
                continue;
            }
            if (r.kind == "camera_info") {
                const std::string cam = res.substr(0, res.find('/'));
                have = kind_in("sensors", cam);
                if (have != "camera" && have != "depth") missing.insert("'" + res + "' (block '" + b.name + "')");
                continue;
            }
            have = kind_in(r.actuator ? "actuators" : "sensors", res);
            if (have.empty()) missing.insert("'" + res + "' (block '" + b.name + "')");
            else if (have != r.kind)
                return "the world's '" + robot.instance + "' has '" + res + "' as a " + have +
                       ", and the robot.yaml the graph "
                       "was written for says " +
                       r.kind;
        }
    }
    if (!missing.empty()) {
        std::vector<std::string> v(missing.begin(), missing.end());
        return "the world's '" + robot.instance + "' has no " + list(v) +
               ": the world has not built them (yet), or built its robot from another robot.yaml";
    }
    return {};
}

struct SimWorld::Impl {
    // "sent" of reset and step: how many messages the world published on each topic since the epoch began
    using Sent = std::map<std::string, std::uint64_t>;
    // Throws (std::runtime_error) on a count that is not one: the message is not read
    static std::optional<Sent> sent_of(const Json& m) {
        const Json& sent = member(m, "sent");
        if (!sent.is_object()) return std::nullopt;
        Sent out;
        for (auto kv = sent.begin(); kv != sent.end(); ++kv) {
            if (!internal::fits<std::uint64_t>(kv.value()))
                throw std::runtime_error("sent: '" + kv.key() + "' is not a count");
            out[kv.key()] = kv.value().get<std::uint64_t>();
        }
        return out;
    }

    std::string box, launch;
    std::vector<std::string> boxes;
    std::string mode, ns;
    rclcpp::Node::SharedPtr node;
    rclcpp::executors::SingleThreadedExecutor exec;
    std::thread spin;
    rclcpp::Subscription<std_msgs::msg::String>::SharedPtr world_sub;
    rclcpp::Subscription<rosgraph_msgs::msg::Clock>::SharedPtr clock_sub;
    rclcpp::Publisher<std_msgs::msg::String>::SharedPtr hello_pub, status_pub;
    rclcpp::Subscription<std_msgs::msg::String>::SharedPtr control_sub;
    std::int64_t epoch = 0;  // the world's, from connect; a reset moves it on
    bool resetting = false;  // a reset of epoch is waiting for its start
    // The newest reset: its epoch, the one that ends with it, and what the world had sent in that one (lockstep; a
    // world of proto_minor 1 does not say it)
    struct Reset {
        std::int64_t epoch = -1, ended = -1;
        std::optional<Sent> sent;
    };
    Reset reset;
    std::int64_t stopped_for = -1;  // the reset the box stopped for (ready): the stepping thread answers it
    std::deque<Control> controls;
    std::function<void()> wake;
    // Lockstep: the world's newest step, and the thread that answers it
    struct Step {
        std::int64_t epoch = -1, k = -1, t_ns = 0;
        Sent sent;
    };
    std::optional<Step> step;
    std::uint64_t steps = 0;  // how many arrived
    rclcpp::Subscription<std_msgs::msg::String>::SharedPtr step_sub;
    rclcpp::Publisher<std_msgs::msg::String>::SharedPtr done_pub;
    std::thread stepper;
    std::atomic<bool> stepping{false};
    // The box the stepping thread waits on (Container::wait_for_change): a step and stop_lockstep wake it
    Container* waiting = nullptr;

    void on_step(const std::string& text) {
        const auto parsed = parse_json(text);
        if (!parsed) return;
        const Json& m = *parsed;
        if (str(m, "proto") != std::to_string(kProto) || str(m, "op") != "step") return;
        Step st;
        try {
            st.epoch = need_num<std::int64_t>(m, "epoch");
            st.k = need_num<std::int64_t>(m, "k");
            st.t_ns = need_num<std::int64_t>(m, "t_ns");
            st.sent = sent_of(m).value_or(Sent{});
        } catch (const std::runtime_error&) { return; }
        std::lock_guard<std::mutex> l(mu);
        step = std::move(st);
        ++steps;
        cv.notify_all();
        if (waiting) waiting->wake_waiter();
    }

    class Stepper;  // what the stepping thread runs
    std::mutex mu;
    std::condition_variable cv;
    std::string world;
    std::optional<std::int64_t> first_clock, last_clock;
    std::string node_name;
    bool said_hello = false;

    std::string hello_json(const char* op) const {
        std::string b = "[";
        for (std::size_t i = 0; i < boxes.size(); ++i) b += (i ? "," : "") + json_string(boxes[i]);
        return "{\"proto\":" + std::to_string(kProto) + ",\"op\":\"" + op + "\",\"launch\":" + json_string(launch) +
               ",\"box\":" + json_string(box) + ",\"boxes\":" + b + "],\"node\":" + json_string(node_name) +
               ",\"ns\":" + json_string(ns) + ",\"mode\":" + json_string(mode) +
               ",\"fw_version\":\"" FW_VERSION "\",\"ros_distro\":\"" FW_ROS_DISTRO "\"}";
    }
    // counts: what lockstep adds, ",\"cmds\":{...},\"links\":{...}"
    void say_ready(std::int64_t for_epoch, const std::string& counts = {}) {
        std_msgs::msg::String m;
        m.data = "{\"proto\":" + std::to_string(kProto) + ",\"op\":\"ready\",\"launch\":" + json_string(launch) +
                 ",\"box\":" + json_string(box) + ",\"epoch\":" + std::to_string(for_epoch) + counts + "}";
        status_pub->publish(m);
    }
    void publish(const std::string& text) {
        std_msgs::msg::String m;
        m.data = text;
        hello_pub->publish(m);
    }
    void control(const std::string& text) {
        const auto parsed = parse_json(text);
        if (!parsed) return;
        const Json& c = *parsed;
        if (str(c, "proto") != std::to_string(kProto) || !internal::has(c, "epoch")) return;
        std::int64_t e = 0;
        std::optional<Sent> sent;
        try {
            e = need_num<std::int64_t>(c, "epoch");
            sent = sent_of(c);
        } catch (const std::runtime_error&) { return; }
        const std::string op = str(c, "op");
        std::function<void()> w;
        {
            std::lock_guard<std::mutex> l(mu);
            if (op == "reset" && e > epoch) {
                reset = {e, epoch, std::move(sent)};
                epoch = e;
                resetting = true;
                controls.push_back({Control::Op::reset, e});
            } else if (op == "start" && e == epoch && resetting) {
                resetting = false;
                controls.push_back({Control::Op::start, e});
            } else {
                return;  // an old epoch, or a start without its reset
            }
            w = wake;
        }
        if (w) w();
    }
};

SimWorld::SimWorld(const GraphSpec& g, std::string box) : impl_(std::make_unique<Impl>()) {
    auto& im = *impl_;
    im.box = std::move(box);
    for (const auto& [name, spec] : g.boxes) im.boxes.push_back(name);
    // One launch: its session (fw launch sets FW_SESSION for every box); run alone, this process
    const char* session = std::getenv("FW_SESSION");
    im.launch = session && *session ? session : "pid-" + std::to_string(::getpid());
    im.mode = g.sim && g.sim->mode == SimSpec::Mode::lockstep ? "lockstep" : "realtime";
    rclcpp::NodeOptions o;
    o.use_global_arguments(false);  // not the box's namespace: the control topics are global
    o.start_parameter_services(false);
    im.node = std::make_shared<rclcpp::Node>("fw_sim_" + im.box, o);
    auto subs = subscribe_world(
        *im.node,
        [&im](const std::string& world) {
            std::lock_guard<std::mutex> l(im.mu);
            im.world = world;
            im.cv.notify_all();
        },
        [&im](std::int64_t t) {
            std::lock_guard<std::mutex> l(im.mu);
            if (!im.first_clock) im.first_clock = t;
            im.last_clock = t;
            im.cv.notify_all();
        });
    im.world_sub = subs.world;
    im.clock_sub = subs.clock;
    namespace sp = sim_protocol;
    im.hello_pub = im.node->create_publisher<std_msgs::msg::String>(sp::hello.name, qos(sp::hello));
    im.status_pub = im.node->create_publisher<std_msgs::msg::String>(sp::status.name, qos(sp::status));
    im.control_sub = im.node->create_subscription<std_msgs::msg::String>(
        sp::control.name, qos(sp::control), [&im](const std_msgs::msg::String& m) { im.control(m.data); });
    if (g.sim && g.sim->mode == SimSpec::Mode::lockstep) {
        im.step_sub = im.node->create_subscription<std_msgs::msg::String>(
            sp::step.name, qos(sp::step), [&im](const std_msgs::msg::String& m) { im.on_step(m.data); });
        im.done_pub = im.node->create_publisher<std_msgs::msg::String>(sp::done.name, qos(sp::done));
    }
    im.exec.add_node(im.node);
    im.spin = std::thread([&im] { im.exec.spin(); });
}

SimWorld::~SimWorld() {
    auto& im = *impl_;
    stop_lockstep();
    if (im.said_hello) {
        im.publish(im.hello_json("bye"));
        // let it go out before the node is gone
        for (int i = 0; i < 20 && im.hello_pub->get_subscription_count() > 0; ++i) {
            if (im.hello_pub->wait_for_all_acked(std::chrono::milliseconds(50))) break;
        }
    }
    im.exec.cancel();
    if (im.spin.joinable()) im.spin.join();
}

std::string SimWorld::connect(GraphSpec& g, std::chrono::milliseconds timeout) {
    auto& im = *impl_;
    std::string w;
    {
        std::unique_lock<std::mutex> l(im.mu);
        if (!im.cv.wait_for(l, timeout, [&] { return !im.world.empty(); }))
            return "no simulated world within " + std::to_string(timeout.count() / 1000) +
                   " s (nothing on /fw_sim/world): the world is not open, or its ROS_DOMAIN_ID or RMW differ from this "
                   "process's, or it runs on another ROS distribution than this fw's (" FW_ROS_DISTRO
                   "), whose messages may not reach it";
        w = im.world;
    }
    auto why = check_world(w, g);
    if (why.empty()) {
        im.ns = g.sim_robot()->instance;  // check_world: there is one, and it chose the instance
        // check_world read it: it is JSON
        if (const auto n = parse_json(w); n && internal::fits<std::int64_t>(member(*n, "epoch"))) {
            std::lock_guard<std::mutex> l(im.mu);
            im.epoch = std::max(im.epoch, member(*n, "epoch").get<std::int64_t>());
        }
    }
    return why;
}

void SimWorld::hello(const std::string& node) {
    auto& im = *impl_;
    im.node_name = node;
    im.publish(im.hello_json("hello"));
    im.said_hello = true;
}

std::string SimWorld::mode_taken(std::chrono::milliseconds timeout) {
    auto& im = *impl_;
    std::unique_lock<std::mutex> l(im.mu);
    std::string runs;
    const bool ok = im.cv.wait_for(l, timeout, [&] {  // the world's message is kept current (subscribe_world)
        const auto w = parse_json(im.world);
        if (!w) return false;
        runs = str(*w, "mode");
        if (runs != im.mode) return false;
        if (internal::fits<std::int64_t>(member(*w, "epoch")))  // into lockstep: a new one
            im.epoch = std::max(im.epoch, member(*w, "epoch").get<std::int64_t>());
        return true;
    });
    if (ok) return "";
    return "the world runs " + (runs.empty() ? std::string("(no mode)") : runs) + " and did not take the graph's " +
           im.mode + " (sim: mode) within " + std::to_string(timeout.count() / 1000) + " s: another fw launch in " +
           (runs.empty() ? std::string("another mode") : runs) +
           " is connected to it (the world shows why it refused this box)";
}

std::string SimWorld::clock_moves(std::chrono::milliseconds timeout) {
    auto& im = *impl_;
    std::unique_lock<std::mutex> l(im.mu);
    const auto start = im.last_clock;
    if (im.cv.wait_for(l, timeout, [&] { return im.last_clock && (!start || *im.last_clock != *start); })) return {};
    return "the world's /clock has not moved for " + std::to_string(timeout.count() / 1000) +
           " s: the world is paused, or does not publish /clock";
}

// A ROS thread replaces impl_->world at any time: a reference to it is never handed out
const std::string& SimWorld::world() const {
    thread_local std::string snapshot;
    snapshot = world_json();
    return snapshot;
}

std::string SimWorld::world_json() const {
    std::lock_guard<std::mutex> l(impl_->mu);
    return impl_->world;
}

std::optional<SimWorld::Control> SimWorld::next_control() {
    std::lock_guard<std::mutex> l(impl_->mu);
    if (impl_->controls.empty()) return std::nullopt;
    auto c = impl_->controls.front();
    impl_->controls.pop_front();
    return c;
}

void SimWorld::on_control(std::function<void()> wake) {
    std::lock_guard<std::mutex> l(impl_->mu);
    impl_->wake = std::move(wake);
}

void SimWorld::ready(std::int64_t epoch) {
    auto& im = *impl_;
    if (!im.stepping) return im.say_ready(epoch);
    // Lockstep: the stepping thread says it, once what the world sent this box has arrived
    std::lock_guard<std::mutex> l(im.mu);
    im.stopped_for = epoch;
    if (im.waiting) im.waiting->wake_waiter();
}

std::int64_t SimWorld::epoch() const {
    std::lock_guard<std::mutex> l(impl_->mu);
    return impl_->epoch;
}

}  // namespace fw::ros

namespace fw::ros {

// Answers the world for the box, on the stepping thread. For each step it waits until the step's data arrived, moves
// the box's clock to the step's time, waits until the box settled, and says done; for a reset it says ready once the
// box stopped and all the world had sent it arrived. fw/tests/model/lockstep.tla has the rules both sides follow, and
// docker/check_model.sh tries them in every order
class SimWorld::Impl::Stepper {
public:
    Stepper(Impl& world, Container& box, std::shared_ptr<StepClock> clock, std::set<std::string> bridges,
            Duration timeout, std::function<std::string()> links_missing,
            std::function<std::size_t(std::size_t)> input_publishers)
        : im(world),
          box(box),
          clock(std::move(clock)),
          bridges(std::move(bridges)),
          timeout(timeout),
          links_missing(std::move(links_missing)),
          input_publishers(std::move(input_publishers)) {}

    void run() {  // until stop_lockstep
        {
            std::lock_guard<std::mutex> l(im.mu);
            im.waiting = &box;
        }
        while (im.stepping) {
            // The box wakes this thread when what something_to_do reads changes (Container::wait_for_change), a step
            // and stop_lockstep too. The deadline is only so that a change no one told of cannot hold the world forever
            box.wait_for_change([&] { return something_to_do(); }, now() + std::chrono::milliseconds(100));
            if (!im.stepping) return;
            const auto st = newest_step();
            if (box.state() != LifecycleState::active) {
                stopped();
                continue;
            }
            if (!st) continue;
            if (st->epoch == done_epoch && st->k == done_k) {
                // Done already: say it again when what crossed the boundary changed, once the box settled again
                const auto f = box.settled_counts(Time{st->t_ns});
                if (f && moved_since_done(*f)) say_done(*st, *f, {});
                continue;
            }
            if (fresh || st->epoch != counted) count_from(*st);
            if (!matched) wait_matched();
            const auto lost = wait_arrived(st->sent, "step " + std::to_string(st->k),
                                           "going on without them (this run is not deterministic)");
            if (const auto f = settle(*st)) say_done(*st, *f, lost);
        }
    }

private:
    using Counts = Container::FlowCounts;
    // A topic of the world the box takes, with the counts those of this epoch start from (sim-protocol.md: the first
    // step it sees in it): what had arrived, and what the world had sent
    struct In {
        std::size_t index;  // in ros_inputs()
        std::string topic;
        std::uint64_t arrived0 = 0, sent0 = 0;
    };
    struct Out {            // a command topic of the box
        std::size_t index;  // in ros_outputs()
        std::string topic;
    };

    static std::chrono::steady_clock::time_point now() { return std::chrono::steady_clock::now(); }
    static std::uint64_t at(const std::vector<std::uint64_t>& counts, std::size_t i) {
        return i < counts.size() ? counts[i] : 0;
    }
    static std::uint64_t of(const Sent& sent, const std::string& topic) {
        const auto it = sent.find(topic);
        return it == sent.end() ? 0 : it->second;
    }
    void log(const std::string& m) const { std::fprintf(stderr, "[fw:%s] %s\n", im.box.c_str(), m.c_str()); }
    std::string absolute(const std::string& topic) const {
        return topic.empty() || topic[0] == '/' ? topic : "/" + im.ns + "/" + topic;
    }

    std::optional<Step> newest_step() const {
        std::lock_guard<std::mutex> l(im.mu);
        return im.step && im.step->epoch == im.epoch ? im.step : std::nullopt;
    }
    bool something_to_do() {
        if (!im.stepping) return true;
        if (box.state() != LifecycleState::active) return !fresh || owes_ready();
        {
            std::lock_guard<std::mutex> l(im.mu);
            if (im.step && im.step->epoch == im.epoch && (im.step->epoch != done_epoch || im.step->k != done_k))
                return true;
        }
        return moved_since_done(box.flow_counts()) && box.settled(Time{done_t_ns});
    }
    // What crossed the box's boundary changed since it said done
    bool moved_since_done(const Counts& f) const {
        return at_done && (f.remote_in != at_done->remote_in || f.remote_out != at_done->remote_out ||
                           f.ros_out != at_done->ros_out);
    }

    // The box's ends: the world's topics it takes, its commands to the world, its connections to other boxes
    void find_ends() {
        remote_in = box.remote_inputs();
        remote_out = box.remote_outputs();
        ins.clear();
        outs.clear();
        const auto ri = box.ros_inputs();
        const auto ro = box.ros_outputs();
        for (std::size_t i = 0; i < ri.size(); ++i)
            if (bridges.count(ri[i].block)) ins.push_back({i, absolute(ri[i].topic)});
        for (std::size_t i = 0; i < ro.size(); ++i)
            if (bridges.count(ro[i].block)) outs.push_back({i, absolute(ro[i].topic)});
    }

    // The first step this box sees in an epoch, or since it started again: it counts from here what the world sends
    void count_from(const Step& st) {
        fresh = false;
        counted = st.epoch;
        ins_k = st.k;
        find_ends();
        const auto f = box.flow_counts();
        for (auto& in : ins) in.arrived0 = at(f.ros_in, in.index), in.sent0 = of(st.sent, in.topic);
    }

    // The box stopped. For a reset it says ready, once all the world had sent it arrived: what came later would be
    // taken for the next epoch's. And again when more arrived of what the other boxes had sent it: the world starts the
    // next epoch once nothing of this one is on its way (sim-protocol.md, reset and start)
    void stopped() {
        fresh = true;
        at_done.reset();
        if (!owes_ready()) return;
        Reset r;
        {
            std::lock_guard<std::mutex> l(im.mu);
            r = im.reset;
        }
        const bool again = ready_for == r.epoch;
        if (!again) {
            if (r.sent && counted == r.ended) wait_arrived(*r.sent, "the reset", "starting over without them");
            find_ends();
        }
        const auto f = box.flow_counts();
        if (!again) {
            ready_cmds = cmds_json(f);
            for (const auto& o : outs) cmds0[o.index] = at(f.ros_out, o.index);  // the next epoch's start here
            if (r.sent)
                for (const auto& in : ins) box.ros_input_drained(in.index);
        }
        ready_for = r.epoch;
        at_ready = f;
        im.say_ready(r.epoch, ",\"cmds\":{" + ready_cmds + "},\"links\":{" + links_json(f) + "}");
    }
    // It stopped for a reset, and has not said ready, or has not said what arrived since
    bool owes_ready() const {
        {
            std::lock_guard<std::mutex> l(im.mu);
            if (!im.resetting || im.stopped_for != im.epoch) return false;
            if (ready_for != im.epoch) return true;
        }
        const auto f = box.flow_counts();
        return f.remote_in != at_ready.remote_in || f.remote_out != at_ready.remote_out;
    }

    // Before the first done: the world's publishers are known, so no data of the next step is lost; the world hears
    // this box; and the other boxes take what this one sends them. At most the step timeout in all
    void wait_matched() {
        const auto end = now() + timeout;
        const auto wait = [&](auto known) {  // false: not within the time
            while (im.stepping && !known() && now() < end) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return known();
        };
        // Matched by the box's own subscription, not only known to the ROS graph: the graph can show a publisher
        // before DDS matched it with the subscription, and what it sends meanwhile is lost (the world's first
        // data). The world, for its part, waits for its publishers to match (sim-protocol.md)
        for (const auto& in : ins)
            if (!wait([&] {
                    return im.node->count_publishers(in.topic) > 0 &&
                           (!input_publishers || input_publishers(in.index) > 0);
                }))
                log("lockstep: the world does not publish " + in.topic + " (or it has not matched)");
        // The world hears this box: its done and its commands. They are volatile, so one published before DDS
        // matched the world's subscription is lost, and a lost done holds the world at its step for good (a box
        // knowing the world's publishers does not yet know its subscriptions: DDS announces them apart). Any
        // subscription counts as the world's, as in fw sim world: the protocol does not name the world's nodes.
        // done: matched by its publisher; a command: known to the ROS graph (its publisher is the box node's),
        // and the first one goes out only after this done and the world's next step
        if (!wait([&] { return im.done_pub->get_subscription_count() > 0; }))
            log(std::string("lockstep: the world does not subscribe to ") + sim_protocol::done.name);
        for (const auto& o : outs)
            if (!wait([&] { return im.node->count_subscribers(o.topic) > 0; }))
                log("lockstep: the world does not subscribe to " + o.topic);
        // A message to another box sent before discovery matched the two is lost, and the step that waits for it with
        // it (this run would not be deterministic)
        if (links_missing) {
            std::string missing;
            if (!wait([&] { return (missing = links_missing()).empty(); }))
                log("lockstep: not connected yet: " + missing);
        }
        matched = true;
    }

    // Waits until what the world sent has arrived. What has not within the step timeout is lost: by topic, how many
    Sent wait_arrived(const Sent& sent, const std::string& when, const char* then) {
        const auto missing = [&](const In& in, const Counts& f) {
            const std::uint64_t want = of(sent, in.topic) - in.sent0, got = at(f.ros_in, in.index) - in.arrived0;
            return want > got ? want - got : 0;
        };
        const auto arrived = [&] {
            const auto f = box.flow_counts();
            return std::none_of(ins.begin(), ins.end(), [&](const In& in) { return missing(in, f) > 0; });
        };
        Sent lost;
        if (box.wait_for_change([&] { return !im.stepping || arrived(); }, now() + timeout)) return lost;
        const auto f = box.flow_counts();
        for (auto& in : ins) {
            const auto n = missing(in, f);
            if (n == 0) continue;
            lost[in.topic] += n;
            in.arrived0 -= n;  // counted as arrived from now on
            log("warning: lockstep: " + when + ": " + std::to_string(n) + " message(s) on " + in.topic +
                " did not arrive within " +
                std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(timeout).count()) + " ms; " +
                then);
        }
        return lost;
    }

    // The box's time moves to the step's, and what is due by then runs. The box's counts then; none: it stopped
    std::optional<Counts> settle(const Step& st) {
        clock->set(Time{st.t_ns});
        box.clock_changed();
        auto warn_at = now() + std::chrono::seconds(5);
        std::optional<Counts> counts;
        const auto settled = [&] {
            if (!im.stepping || box.state() != LifecycleState::active) return true;
            counts = box.settled_counts(Time{st.t_ns});
            return counts.has_value();
        };
        while (!box.wait_for_change(settled, now() + std::chrono::milliseconds(2))) {
            if (now() >= warn_at) {
                log("lockstep: step " + std::to_string(st.k) + " is still running after 5 s");
                warn_at = now() + std::chrono::seconds(5);
            }
            box.clock_changed();  // every 2 ms until it settled: a wake the timer or a group may have missed
        }
        return counts;
    }

    void say_done(const Step& st, const Counts& f, const Sent& lost) {
        at_done = f;
        done_epoch = st.epoch;
        done_k = st.k;
        done_t_ns = st.t_ns;
        std_msgs::msg::String m;
        m.data = done_json(st, f, lost);
        im.done_pub->publish(m);
    }
    std::string done_json(const Step& st, const Counts& f, const Sent& lost) {
        std::string lo, in_topics;
        for (const auto& [t, n] : lost) add(lo, json_string(t) + ":" + std::to_string(n));
        // The first step's done names the world's topics the box subscribes to: the world sends the epoch's first
        // data once its publishers matched that many subscriptions (sim-protocol.md, lockstep)
        if (st.k == ins_k)
            for (const auto& in : ins) add(in_topics, json_string(in.topic));
        const auto next = box.next_due();
        return "{\"proto\":" + std::to_string(kProto) + ",\"op\":\"done\",\"launch\":" + json_string(im.launch) +
               ",\"box\":" + json_string(im.box) + ",\"epoch\":" + std::to_string(st.epoch) +
               ",\"k\":" + std::to_string(st.k) + ",\"links\":{" + links_json(f) + "},\"cmds\":{" + cmds_json(f) +
               "},\"next_ns\":" + (next ? std::to_string(next->ns) : std::string("null")) +
               (lo.empty() ? "" : ",\"lost\":{" + lo + "}") +
               (st.k == ins_k ? ",\"ins\":[" + in_topics + "]" : std::string()) + "}";
    }
    static void add(std::string& to, const std::string& item) { to += (to.empty() ? "" : ",") + item; }
    // Its connections to other boxes: [sent, null] of those it sends on, [null, received] of those it receives on
    std::string links_json(const Counts& f) const {
        std::string out;
        for (std::size_t j = 0; j < remote_out.size() && j < f.remote_out.size(); ++j)
            for (const auto& rb : remote_out[j].to_boxes)
                add(out,
                    json_string(remote_out[j].topic + ">" + rb) + ":[" + std::to_string(f.remote_out[j]) + ",null]");
        for (std::size_t j = 0; j < remote_in.size() && j < f.remote_in.size(); ++j)
            add(out, json_string(remote_in[j].topic + ">" + im.box) + ":[null," + std::to_string(f.remote_in[j]) + "]");
        return out;
    }
    // The commands it sent the world in this epoch
    std::string cmds_json(const Counts& f) {
        std::string out;
        for (const auto& o : outs) {
            const auto n = at(f.ros_out, o.index);
            auto& before = cmds0[o.index];
            if (n < before) before = 0;  // the box was configured again: its counts started over
            add(out, json_string(o.topic) + ":" + std::to_string(n - before));
        }
        return out;
    }

    Impl& im;
    Container& box;
    const std::shared_ptr<StepClock> clock;
    const std::set<std::string> bridges;
    const Duration timeout;
    const std::function<std::string()> links_missing;
    const std::function<std::size_t(std::size_t)> input_publishers;

    std::vector<In> ins;
    std::vector<Out> outs;
    std::vector<RemoteEndpoint> remote_in, remote_out;
    bool fresh = true;          // the next step is the first since the box started
    std::int64_t counted = -1;  // the epoch the ins' counts are of
    std::int64_t ins_k = -1;    // the step they start at: its done names the world's topics the box takes (ins)
    bool matched = false;       // the world's publishers of its topics are known
    std::map<std::size_t, std::uint64_t> cmds0;  // by Out::index, what it had sent when it said ready for this epoch
    // The last step it said done for, and what had crossed its boundary by then
    std::int64_t done_epoch = -1, done_k = -1, done_t_ns = 0;
    std::optional<Counts> at_done;
    // The last reset it said ready for, with the commands of the epoch it ended, and its counts then
    std::int64_t ready_for = -1;
    std::string ready_cmds;
    Counts at_ready;
};

void SimWorld::start_lockstep(Container& box, std::shared_ptr<StepClock> clock, std::set<std::string> bridges,
                              Duration step_timeout, std::function<std::string()> links_missing) {
    start_lockstep(box, std::move(clock), std::move(bridges), step_timeout, std::move(links_missing), {});
}

void SimWorld::start_lockstep(Container& box, std::shared_ptr<StepClock> clock, std::set<std::string> bridges,
                              Duration step_timeout, std::function<std::string()> links_missing,
                              std::function<std::size_t(std::size_t)> input_publishers) {
    auto& im = *impl_;
    stop_lockstep();
    im.stepping = true;
    im.stepper = std::thread(
        [s = std::make_shared<Impl::Stepper>(im, box, std::move(clock), std::move(bridges), step_timeout,
                                             std::move(links_missing), std::move(input_publishers))] { s->run(); });
}

void SimWorld::stop_lockstep() {
    auto& im = *impl_;
    if (!im.stepper.joinable()) return;
    im.stepping = false;
    {
        std::lock_guard<std::mutex> l(im.mu);
        im.cv.notify_all();
        if (im.waiting) im.waiting->wake_waiter();
    }
    im.stepper.join();
    std::lock_guard<std::mutex> l(im.mu);
    im.waiting = nullptr;  // the box goes
}

bool SimWorld::has_step(std::chrono::milliseconds timeout) {
    auto& im = *impl_;
    std::unique_lock<std::mutex> l(im.mu);
    return im.cv.wait_for(l, timeout, [&] { return im.step.has_value(); });
}

}  // namespace fw::ros

namespace fw::ros {

WorldProbe probe_world(GraphSpec* g, std::chrono::milliseconds timeout, std::chrono::milliseconds watch) {
    using namespace std::chrono;
    WorldProbe out;
    rclcpp::NodeOptions o;
    o.use_global_arguments(false);
    o.start_parameter_services(false);
    auto node = std::make_shared<rclcpp::Node>("fw_sim_probe_" + std::to_string(::getpid()), o);
    std::mutex mu;
    std::vector<std::pair<steady_clock::time_point, std::int64_t>> clocks;
    // The same subscriptions as a box's (its QoS too), so a world a box would not hear is not heard here either
    const auto subs = subscribe_world(
        *node,
        [&](const std::string& world) {
            std::lock_guard<std::mutex> l(mu);
            out.world = world;
        },
        [&](std::int64_t t) {
            std::lock_guard<std::mutex> l(mu);
            clocks.emplace_back(steady_clock::now(), t);
        });
    rclcpp::executors::SingleThreadedExecutor exec;
    exec.add_node(node);
    auto spin_until = [&](steady_clock::time_point end, const std::function<bool()>& done) {
        while (steady_clock::now() < end && rclcpp::ok()) {
            exec.spin_some(milliseconds(20));
            std::lock_guard<std::mutex> l(mu);
            if (done && done()) return;
        }
    };
    spin_until(steady_clock::now() + timeout, [&] { return !out.world.empty(); });
    if (out.world.empty()) return out;
    {
        std::lock_guard<std::mutex> l(mu);
        clocks.clear();
    }
    const auto t0 = steady_clock::now();
    spin_until(t0 + watch, nullptr);
    {
        std::lock_guard<std::mutex> l(mu);
        out.clocks = clocks.size();
        const double wall = duration<double>(steady_clock::now() - t0).count();
        out.clock_rate = wall > 0 ? clocks.size() / wall : 0;
        if (clocks.size() >= 2) {
            const double sim = (clocks.back().second - clocks.front().second) / 1e9;
            const double w = duration<double>(clocks.back().first - clocks.front().first).count();
            out.rtf = w > 0 ? sim / w : 0;
        }
    }
    if (!g || !g->sim) return out;
    out.problem = check_world(out.world, *g);
    out.instance = g->sim_robot() ? g->sim_robot()->instance : std::string();
    if (out.instance.empty()) return out;
    std::set<std::string> bound;
    for (const auto& b : g->blocks)
        if (b.targets.empty() || std::find(b.targets.begin(), b.targets.end(), Target::sim) != b.targets.end())
            for (const auto& [port, res] : b.sim) bound.insert(res);
    for (const auto& res : bound) {
        auto it = g->sim_robot()->resources.find(res);  // out.instance is set: there is a robot
        if (it == g->sim_robot()->resources.end()) continue;
        WorldProbe::Topic t{res, "/" + out.instance + "/" + it->second.topic, it->second.actuator, 0};
        t.peers = t.actuator ? node->count_subscribers(t.topic) : node->count_publishers(t.topic);
        out.topics.push_back(std::move(t));
    }
    return out;
}

}  // namespace fw::ros
