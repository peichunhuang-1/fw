// ROS services in the graph (§4.7): ros_service_in / ros_service_out against external rclcpp clients and servers.
// Built only with ROS 2.

#include <atomic>
#include <chrono>
#include <functional>
#include <future>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <lifecycle_msgs/msg/state.hpp>
#include <rclcpp/rclcpp.hpp>
#include <std_msgs/msg/int32.hpp>
#include <std_srvs/srv/trigger.hpp>

#include "check.hpp"
#include "fw/fw.hpp"
#include "fw/ros/box_node.hpp"
#include "fw/ros/service.hpp"

using namespace std::chrono_literals;
using Trigger = std_srvs::srv::Trigger;
using Int32 = std_msgs::msg::Int32;

namespace {

// Answers "done #n"; every third request fails
struct Worker {
    void serve(const Trigger::Request&, fw::Responder<Trigger> res) {
        if (++n_ % 3 == 0) return res.fail("third request");
        Trigger::Response r;
        r.success = true;
        r.message = "done #" + std::to_string(n_);
        res.reply(r);
    }
    int n_ = 0;
};

std::mutex replies_mu;
std::vector<std::pair<fw::CallStatus, std::string>> replies;  // status, message or error
struct Asker {
    void on_go(fw::Context& ctx, const Int32&) { ctx.call("svc", Trigger::Request()); }
    void on_reply(const fw::Reply<Trigger>& r) {
        std::lock_guard<std::mutex> lk(replies_mu);
        replies.push_back({r.status(), r.ok() ? r.response().message : r.error()});
    }
};

void fill_error(fw::CallStatus s, const std::string& error, Trigger::Response& r) {
    r.success = false;
    r.message = std::string(fw::to_string(s)) + ": " + error;
}

}  // namespace

FW_REGISTER_ALGORITHM_CLASS(Worker, SERVES(("svc", Trigger), &Worker::serve));
FW_REGISTER_ALGORITHM_CLASS(Asker, ON(("go", Int32, trigger, QUEUE(8, drop_oldest)), &Asker::on_go, USES("svc")),
                            CALLS(("svc", Trigger, TIMEOUT(500ms)), &Asker::on_reply));
FW_REGISTER_ROS_SERVICE_IN(trigger_in, Trigger, &fill_error);
FW_REGISTER_ROS_SERVICE_IN(trigger_in_bare, Trigger);
FW_REGISTER_ROS_SERVICE_OUT(trigger_out, Trigger);

namespace {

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

// Calls and waits; empty optional: no response within the time
std::optional<Trigger::Response> ask(const rclcpp::Client<Trigger>::SharedPtr& cl, std::chrono::milliseconds wait = 3000ms) {
    auto f = cl->async_send_request(std::make_shared<Trigger::Request>());
    if (f.wait_for(wait) != std::future_status::ready) {
        cl->remove_pending_request(f.request_id);
        return std::nullopt;
    }
    return *f.get();
}

const fw::RosServiceStats* srv(const fw::BoxStats& s, const std::string& block) {
    for (const auto& r : s.ros_services)
        if (r.block == block) return &r;
    return nullptr;
}

fw::Health health_of(const fw::BoxStats& s, const std::string& block) {
    for (const auto& h : s.health)
        if (h.block == block) return h.health;
    return fw::Health::error;
}

}  // namespace

TEST_CASE(service_in_answers_external_clients) {
    fw::GraphSpec g;
    g.add("svc", "trigger_in").add("w", "Worker").connect("svc.call", "w.svc");
    g.block("svc").service = {"/fwt/trigger", 1s, std::nullopt};
    auto box = std::make_shared<fw::ros::BoxNode>(g, "", rclcpp::NodeOptions());
    auto ext = std::make_shared<rclcpp::Node>("srv_ext");
    auto cl = ext->create_client<Trigger>("/fwt/trigger");
    Spinner spin({box}, {ext});
    CHECK(up(box));
    CHECK(cl->wait_for_service(10s));
    const auto r1 = ask(cl), r2 = ask(cl), r3 = ask(cl);
    CHECK(r1 && r1->success && r1->message == "done #1");
    CHECK(r2 && r2->success && r2->message == "done #2");
    CHECK(r3 && !r3->success && r3->message == "failed: third request");  // through on_error
    // deactivated: new requests are answered (unavailable, through on_error)
    CHECK(box->deactivate().id() == lifecycle_msgs::msg::State::PRIMARY_STATE_INACTIVE);
    const auto r4 = ask(cl);
    CHECK(r4 && !r4->success && r4->message.find("unavailable: box 'box' is not active") == 0);
    const auto s = box->box().stats();
    const auto* st = srv(s, "svc");
    CHECK(st && st->service == "/fwt/trigger" && st->requests == 3 && st->unanswered == 0);
    box->shutdown();
}

TEST_CASE(service_in_without_on_error_leaves_failures_unanswered) {
    fw::GraphSpec g;
    g.add("svc", "trigger_in_bare").add("w", "Worker").connect("svc.call", "w.svc");
    g.block("svc").service = {"/fwt/bare", 1s, std::nullopt};
    auto box = std::make_shared<fw::ros::BoxNode>(g, "", rclcpp::NodeOptions());
    auto ext = std::make_shared<rclcpp::Node>("bare_ext");
    auto cl = ext->create_client<Trigger>("/fwt/bare");
    Spinner spin({box}, {ext});
    CHECK(up(box));
    CHECK(cl->wait_for_service(10s));
    CHECK(ask(cl) && ask(cl));
    CHECK(!ask(cl, 800ms));  // the third fails: no response
    const auto s = box->box().stats();
    const auto* st = srv(s, "svc");
    CHECK(st && st->requests == 3 && st->unanswered == 1);
    box->shutdown();
}

TEST_CASE(service_out_calls_external_servers) {
    replies.clear();
    fw::GraphSpec g;
    g.add("a", "Asker").add("out", "trigger_out").connect("a.svc", "out.serve");
    g.block("out").service.name = "/fwt/ext";
    auto box = std::make_shared<fw::ros::BoxNode>(g, "", rclcpp::NodeOptions());
    auto ext = std::make_shared<rclcpp::Node>("server_ext");
    std::atomic<bool> slow{false};
    Spinner spin({box}, {ext});
    CHECK(up(box));
    auto go = [&] {
        Int32 i;
        return box->box().push("a.go", fw::make_msg(i, fw::Time{1}));
    };
    auto count = [] {
        std::lock_guard<std::mutex> lk(replies_mu);
        return replies.size();
    };
    CHECK(go() == fw::PushResult::accepted);  // no server yet: unavailable, degraded
    CHECK(wait_until([&] { return count() == 1; }));
    CHECK(health_of(box->box().stats(), "out") == fw::Health::degraded);
    auto server = ext->create_service<Trigger>("/fwt/ext", [&](const std::shared_ptr<Trigger::Request>,
                                                               std::shared_ptr<Trigger::Response> res) {
        if (slow) std::this_thread::sleep_for(1500ms);  // longer than the caller's TIMEOUT(500ms)
        res->success = true;
        res->message = "ext";
    });
    auto client = box->create_client<Trigger>("/fwt/ext");  // only to wait for discovery
    CHECK(client->wait_for_service(10s));
    CHECK(go() == fw::PushResult::accepted);
    CHECK(wait_until([&] { return count() == 2; }));
    CHECK(health_of(box->box().stats(), "out") == fw::Health::ok);
    slow = true;
    CHECK(go() == fw::PushResult::accepted);
    CHECK(wait_until([&] { return count() == 3; }));
    {
        std::lock_guard<std::mutex> lk(replies_mu);
        CHECK(replies.size() == 3);
        if (replies.size() == 3) {
            CHECK(replies[0].first == fw::CallStatus::unavailable && replies[0].second.find("/fwt/ext is not available") != std::string::npos);
            CHECK(replies[1].first == fw::CallStatus::ok && replies[1].second == "ext");
            CHECK(replies[2].first == fw::CallStatus::timeout);
        }
    }
    std::this_thread::sleep_for(1500ms);  // the slow reply arrives after the timeout: forgotten, so not even late
    const auto s = box->box().stats();
    for (const auto& c : s.calls)
        if (c.block == "a") CHECK(c.ok == 1 && c.timeouts == 1 && c.unavailable == 0 && c.late == 0);
    const auto* st = srv(s, "out");
    CHECK(st && st->requests == 3 && st->unavailable == 1);
    box->shutdown();
}

TEST_CASE(service_in_to_service_out_proxy) {
    // An external client -> ros_service_in -> ros_service_out -> an external server
    fw::GraphSpec g;
    g.add("in", "trigger_in").add("out", "trigger_out").connect("in.call", "out.serve");
    g.block("in").service = {"/fwt/proxy", 2s, std::nullopt};
    g.block("out").service.name = "/fwt/backend";
    auto box = std::make_shared<fw::ros::BoxNode>(g, "", rclcpp::NodeOptions());
    auto ext = std::make_shared<rclcpp::Node>("proxy_ext");
    auto server = ext->create_service<Trigger>("/fwt/backend", [](const std::shared_ptr<Trigger::Request>,
                                                                   std::shared_ptr<Trigger::Response> res) {
        res->success = true;
        res->message = "backend";
    });
    auto cl = ext->create_client<Trigger>("/fwt/proxy");
    Spinner spin({box}, {ext});
    CHECK(up(box));
    CHECK(cl->wait_for_service(10s));
    auto probe = box->create_client<Trigger>("/fwt/backend");
    CHECK(probe->wait_for_service(10s));
    const auto r = ask(cl);
    CHECK(r && r->success && r->message == "backend");
    box->shutdown();
}

int main(int argc, char** argv) {
    rclcpp::init(argc, argv);
    const int r = fwtest::run_all();
    rclcpp::shutdown();
    return r;
}
