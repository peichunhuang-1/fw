#include "fw/ros/sim_world.hpp"

#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>

#include <rclcpp/rclcpp.hpp>
#include <rosgraph_msgs/msg/clock.hpp>
#include <std_msgs/msg/string.hpp>
#include <yaml-cpp/yaml.h>


#ifndef FW_VERSION
#define FW_VERSION "0.0.0"
#endif
#ifndef FW_ROS_DISTRO
#define FW_ROS_DISTRO "humble"
#endif

namespace fw::ros {

namespace {

constexpr int kProto = 1;

std::string json_string(const std::string& v) {
    std::string o = "\"";
    for (const char c : v) {
        if (c == '"' || c == '\\') o += '\\', o += c;
        else if (static_cast<unsigned char>(c) < 0x20) {
            char b[8];
            std::snprintf(b, sizeof b, "\\u%04x", c);
            o += b;
        } else o += c;
    }
    return o + "\"";
}

std::string str(const YAML::Node& n) { return n && n.IsScalar() ? n.Scalar() : std::string(); }

std::string list(const std::vector<std::string>& v) {
    std::string s;
    for (const auto& x : v) s += (s.empty() ? "" : ", ") + x;
    return s.empty() ? "none" : s;
}

}  // namespace

std::string check_world(const std::string& world_json, GraphSpec& g) {
    YAML::Node w;
    try {
        w = YAML::Load(world_json);
    } catch (const YAML::Exception& e) {
        return std::string("the world's /fw_sim/world is not JSON: ") + e.what();
    }
    if (!w.IsMap() || str(w["op"]) != "world") return "the world's /fw_sim/world is not a world message (op: world)";
    if (str(w["proto"]) != std::to_string(kProto))
        return "the world speaks protocol proto " + (str(w["proto"]).empty() ? std::string("(none)") : str(w["proto"])) +
               " and this fw speaks proto " + std::to_string(kProto) + " (sim-protocol.md)";
    if (str(w["ros_distro"]) != FW_ROS_DISTRO)
        return "the world uses ROS " + str(w["ros_distro"]) + " and this fw " FW_ROS_DISTRO;
    auto& sim = *g.sim;
    const std::string mode = str(w["mode"]);
    const std::string want = sim.mode == SimSpec::Mode::lockstep ? "lockstep" : "realtime";
    if (mode != want) return "the world runs " + mode + " and the graph's sim: mode is " + want;
    if (mode == "lockstep") return "lockstep is not supported by this fw yet; run the world realtime";

    // The robot it drives: the one the graph or --instance names, else the world's only one of its kind
    YAML::Node chosen;
    bool found = false;
    std::vector<std::string> all, same;
    if (w["instances"] && w["instances"].IsSequence())
        for (const auto& i : w["instances"]) {
            const std::string ns = str(i["ns"]);
            all.push_back(ns + " (" + str(i["robot"]) + ")");
            if (str(i["robot"]) == sim.robot_name) same.push_back(ns);
            if (!sim.instance.empty() && ns == sim.instance) chosen.reset(i), found = true;
        }
    if (!sim.instance.empty()) {
        if (!found) return "the world has no robot '" + sim.instance + "' (it has " + list(all) + ")";
        if (str(chosen["robot"]) != sim.robot_name)
            return "the world's '" + sim.instance + "' is a " + str(chosen["robot"]) + ", and the graph drives a " + sim.robot_name;
    } else {
        if (same.empty()) return "the world has no " + sim.robot_name + " (it has " + list(all) + ")";
        if (same.size() > 1)
            return "the world has several " + sim.robot_name + ": " + list(same) + "; name one (sim: instance: in the graph, or "
                   "fw launch --instance)";
        sim.instance = same[0];
        for (const auto& i : w["instances"])
            if (str(i["ns"]) == sim.instance) chosen.reset(i);
    }
    if (str(chosen["fw_robot"]) != "1")
        return "the world's '" + sim.instance + "' is described with fw_robot " + str(chosen["fw_robot"]) + "; this fw reads fw_robot 1";

    // What the graph binds is what the world built
    auto kind_in = [&](const char* group, const std::string& name) -> std::string {
        const auto n = chosen[group];
        return n && n.IsMap() && n[name] ? str(n[name]["kind"]) : std::string();
    };
    std::set<std::string> missing;
    for (const auto& b : g.blocks) {
        if (b.sim.empty()) continue;
        if (!b.targets.empty() && std::find(b.targets.begin(), b.targets.end(), Target::sim) == b.targets.end()) continue;
        for (const auto& [port, res] : b.sim) {
            auto it = sim.resources.find(res);
            if (it == sim.resources.end()) continue;  // reported when the graph was read
            const auto& r = it->second;
            std::string have;
            if (r.kind == "truth") {
                const auto t = chosen["truth"];
                if (!t || !t.IsMap() || !t[res.substr(6)]) missing.insert("'" + res + "' (block '" + b.name + "')");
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
                return "the world's '" + sim.instance + "' has '" + res + "' as a " + have + ", and the robot.yaml the graph "
                       "was written for says " + r.kind;
        }
    }
    if (!missing.empty()) {
        std::vector<std::string> v(missing.begin(), missing.end());
        return "the world's '" + sim.instance + "' has no " + list(v) + "; it built its robot from another robot.yaml";
    }
    return {};
}

struct SimWorld::Impl {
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
    std::int64_t epoch = 0;     // the world's, from connect; a reset moves it on
    bool resetting = false;     // a reset of epoch is waiting for its start
    std::deque<Control> controls;
    std::function<void()> wake;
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
               ",\"ns\":" + json_string(ns) + ",\"mode\":" + json_string(mode) + ",\"fw_version\":\"" FW_VERSION
               "\",\"ros_distro\":\"" FW_ROS_DISTRO "\"}";
    }
    void publish(const std::string& text) {
        std_msgs::msg::String m;
        m.data = text;
        hello_pub->publish(m);
    }
    void control(const std::string& text) {
        YAML::Node c;
        try {
            c = YAML::Load(text);
        } catch (const YAML::Exception&) {
            return;
        }
        if (!c.IsMap() || str(c["proto"]) != std::to_string(kProto) || !c["epoch"]) return;
        std::int64_t e = 0;
        try {
            e = c["epoch"].as<std::int64_t>();
        } catch (const YAML::Exception&) {
            return;
        }
        const std::string op = str(c["op"]);
        std::function<void()> w;
        {
            std::lock_guard<std::mutex> l(mu);
            if (op == "reset" && e > epoch) {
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
    rclcpp::QoS latched(1);
    latched.reliable().transient_local();
    im.world_sub = im.node->create_subscription<std_msgs::msg::String>(
        "/fw_sim/world", latched, [&im](const std_msgs::msg::String& m) {
            std::lock_guard<std::mutex> l(im.mu);
            im.world = m.data;
            im.cv.notify_all();
        });
    im.clock_sub = im.node->create_subscription<rosgraph_msgs::msg::Clock>(
        "/clock", rclcpp::QoS(1).reliable(), [&im](const rosgraph_msgs::msg::Clock& c) {
            const std::int64_t t = static_cast<std::int64_t>(c.clock.sec) * 1000000000 + c.clock.nanosec;
            std::lock_guard<std::mutex> l(im.mu);
            if (!im.first_clock) im.first_clock = t;
            im.last_clock = t;
            im.cv.notify_all();
        });
    rclcpp::QoS hq(100);
    hq.reliable().transient_local();
    im.hello_pub = im.node->create_publisher<std_msgs::msg::String>("/fw_sim/hello", hq);
    im.status_pub = im.node->create_publisher<std_msgs::msg::String>("/fw_sim/status", rclcpp::QoS(100).reliable());
    im.control_sub = im.node->create_subscription<std_msgs::msg::String>(
        "/fw_sim/control", rclcpp::QoS(10).reliable(), [&im](const std_msgs::msg::String& m) { im.control(m.data); });
    im.exec.add_node(im.node);
    im.spin = std::thread([&im] { im.exec.spin(); });
}

SimWorld::~SimWorld() {
    auto& im = *impl_;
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
                   "process's";
        w = im.world;
    }
    auto why = check_world(w, g);
    if (why.empty()) {
        im.ns = g.sim->instance;
        try {
            const auto n = YAML::Load(w)["epoch"];
            std::lock_guard<std::mutex> l(im.mu);
            if (n) im.epoch = std::max(im.epoch, n.as<std::int64_t>());
        } catch (const YAML::Exception&) {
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

std::string SimWorld::clock_moves(std::chrono::milliseconds timeout) {
    auto& im = *impl_;
    std::unique_lock<std::mutex> l(im.mu);
    const auto start = im.last_clock;
    if (im.cv.wait_for(l, timeout, [&] { return im.last_clock && (!start || *im.last_clock != *start); })) return {};
    return "the world's /clock has not moved for " + std::to_string(timeout.count() / 1000) +
           " s: the world is paused, or does not publish /clock";
}

const std::string& SimWorld::world() const { return impl_->world; }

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
    std_msgs::msg::String m;
    m.data = "{\"proto\":" + std::to_string(kProto) + ",\"op\":\"ready\",\"launch\":" + json_string(im.launch) +
             ",\"box\":" + json_string(im.box) + ",\"epoch\":" + std::to_string(epoch) + "}";
    im.status_pub->publish(m);
}

std::int64_t SimWorld::epoch() const {
    std::lock_guard<std::mutex> l(impl_->mu);
    return impl_->epoch;
}

}  // namespace fw::ros
