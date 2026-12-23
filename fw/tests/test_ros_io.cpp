// ROS boundary blocks in the core: the envelope stamp of ROS input ports, routing to ROS
// outputs through ros_egress, statistics, health and load-time checks. Runs without ROS: the boundary
// descriptors are built by hand with a fake .msg form for int ports.

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

#include "box_test.hpp"
#include "check.hpp"
#include "fw/fw.hpp"

using namespace std::chrono_literals;

namespace {

using fwtest::Logs;

std::mutex got_mu;
std::vector<std::pair<int, std::int64_t>> got;  // value, envelope stamp

void sink(fw::Msg<int> x) {
    std::lock_guard<std::mutex> lk(got_mu);
    got.push_back({*x, x.stamp().ns});
}
void inc(const int& x, int& y) { y = x + 1; }

}  // namespace

namespace {

struct Svc {
    struct Request {
        int x = 0;
    };
    struct Response {
        int y = 0;
    };
};

// Provider: x < 0 fails, x == 0 keeps the request unanswered (held), otherwise replies x * 10
std::mutex held_mu;
std::vector<fw::Responder<Svc>> held;
struct Provider {
    void serve(const Svc::Request& r, fw::Responder<Svc> res) {
        if (r.x < 0) return res.fail("negative");
        if (r.x == 0) {
            std::lock_guard<std::mutex> lk(held_mu);
            held.push_back(std::move(res));
            return;
        }
        res.reply({r.x * 10});
    }
};

std::mutex replies_mu;
std::vector<std::pair<fw::CallStatus, int>> replies;  // status, response y (or -1)
// Serves by calling on: its own call has TIMEOUT(100ms) (nested call timeouts)
struct Middle {
    void serve(fw::Context& ctx, const Svc::Request& r, fw::Responder<Svc> res) {
        ctx.call("down", r);
        res.reply({r.x});
    }
    void on_down(const fw::Reply<Svc>&) {}
};

struct Caller {
    void on_go(fw::Context& ctx, const int& x) { ctx.call("svc", Svc::Request{x}); }
    void on_reply(const fw::Reply<Svc>& r) {
        std::lock_guard<std::mutex> lk(replies_mu);
        replies.push_back({r.status(), r.ok() ? r.response().y : -1});
    }
};

}  // namespace

FW_REGISTER_TYPE(Svc::Request, "test/IoSvc_Request")
FW_REGISTER_TYPE(Svc::Response, "test/IoSvc_Response")
FW_REGISTER_ALGORITHM(sink, INPUTS(("x", int, trigger, QUEUE(16, drop_oldest))));
FW_REGISTER_ALGORITHM(inc, INPUTS(("x", int, trigger)), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM_CLASS(Provider, SERVES(("svc", Svc), &Provider::serve));
FW_REGISTER_ALGORITHM_CLASS(Middle, SERVES(("svc", Svc), &Middle::serve, USES("down")),
                            CALLS(("down", Svc, TIMEOUT(100ms)), &Middle::on_down));
FW_REGISTER_ALGORITHM_CLASS(Caller, ON(("go", int, trigger, QUEUE(8, drop_oldest)), &Caller::on_go, USES("svc")),
                            CALLS(("svc", Svc, MAX_INFLIGHT(4), TIMEOUT(100ms)), &Caller::on_reply));

// ON_EOS behind a source that never ends: a provider that finishes at the end, a sink that counts
struct Finisher {
    void serve(const Svc::Request&, fw::Responder<Svc> res) { res.reply(Svc::Response{}); }
    void on_eos() {}
};
struct EosCount {
    void on_x(const int&) {}
    void on_eos() {}
};
struct PeriodEos {  // only PERIOD: it ends with its box's trigger sources
    void on_tick() {}
    void on_eos() {}
};
void ends_at_once(fw::DriverContext& ctx) { ctx.eos(); }
FW_REGISTER_ALGORITHM_CLASS(Finisher, SERVES(("svc", Svc), &Finisher::serve), ON_EOS(&Finisher::on_eos));
FW_REGISTER_ALGORITHM_CLASS(EosCount, ON(("x", int, trigger), &EosCount::on_x), ON_EOS(&EosCount::on_eos));
FW_REGISTER_DRIVER(ends_at_once, OUTPUTS(("n", int)));
FW_REGISTER_ALGORITHM_CLASS(PeriodEos, ON_PERIOD(1s, &PeriodEos::on_tick), ON_EOS(&PeriodEos::on_eos));

namespace {

std::size_t int_to_cdr(const void* p, const fw::Time*, fw::WireCodec::Place place, void* ctx) {
    return fw::place_bytes(place, ctx, p, sizeof(int));
}
std::shared_ptr<void> int_from_cdr(const std::uint8_t* d, std::size_t, fw::Time*) {
    auto v = std::make_shared<int>();
    std::memcpy(v.get(), d, sizeof(int));
    return v;
}
const fw::WireCodec int_codec{&int_to_cdr, &int_from_cdr};

template <class P>
P port(const char* name) {
    P p;
    p.name = name;
    p.type = "fw/int32";
    return p;
}

template <class P>
void wire(P& p, bool stamped, bool codec = true) {
    p.wire = stamped ? "test_msgs/msg/StampedInt" : "test_msgs/msg/Int";
    p.stamped = stamped;
    p.codec = codec ? &int_codec : nullptr;
}

// ros_in: outputs "s" (with a header) and "u" (without); ros_out: inputs "s" and "u"; *_nocodec: built without ROS
struct Boundary {
    Boundary() {
        auto& reg = fw::Registry::instance();
        for (bool codec : {true, false}) {
            const std::string suffix = codec ? "" : "_nocodec";
            fw::BlockDescriptor in;
            in.name = "ros_in" + suffix;
            in.kind = fw::BlockKind::ros_input;
            in.outputs = {port<fw::OutputPortDesc>("s"), port<fw::OutputPortDesc>("u")};
            wire(in.outputs[0], true, codec);
            wire(in.outputs[1], false, codec);
            reg.add(in);
            fw::BlockDescriptor out;
            out.name = "ros_out" + suffix;
            out.kind = fw::BlockKind::ros_output;
            out.inputs = {port<fw::InputPortDesc>("s"), port<fw::InputPortDesc>("u")};
            wire(out.inputs[0], true, codec);
            wire(out.inputs[1], false, codec);
            reg.add(out);
        }
        fw::BlockDescriptor tfo;  // a TF output: TransformStamped ports, and one of another type
        tfo.name = "tf_fake";
        tfo.kind = fw::BlockKind::ros_output;
        tfo.tf_output = true;
        tfo.inputs = {port<fw::InputPortDesc>("a"), port<fw::InputPortDesc>("b"), port<fw::InputPortDesc>("bad")};
        for (auto& p : tfo.inputs) wire(p, true);
        tfo.inputs[0].wire = tfo.inputs[1].wire = "geometry_msgs/msg/TransformStamped";
        reg.add(tfo);
        fw::BlockDescriptor def;  // a ROS input with built-in topic defaults (as tf_in)
        def.name = "ros_in_defaults";
        def.kind = fw::BlockKind::ros_input;
        def.outputs = {port<fw::OutputPortDesc>("u")};
        wire(def.outputs[0], false);
        fw::RosPort d;
        d.topic = "/default";
        d.qos.depth = 100;
        d.qos.durability = fw::Durability::transient_local;
        def.ros_defaults = {{"u", d}};
        reg.add(def);
        // ROS service blocks; the core only carries their ops, so any non-null pointer stands in
        static const int fake_ops = 0;
        for (int v = 0; v < 3; ++v) {
            fw::BlockDescriptor si;
            si.name = v == 0 ? "srv_in" : v == 1 ? "srv_in_err" : "srv_in_noros";
            si.kind = fw::BlockKind::ros_service_in;
            fw::CallPortDesc c;
            c.name = "call";
            c.request = "test/IoSvc_Request";
            c.response = "test/IoSvc_Response";
            si.calls = {c};
            si.ros_service = v == 2 ? nullptr : &fake_ops;
            si.service_error_reply = v == 1;
            reg.add(si);
        }
        fw::BlockDescriptor so;
        so.name = "srv_out";
        so.kind = fw::BlockKind::ros_service_out;
        fw::ServePortDesc sv;
        sv.name = "serve";
        sv.request = "test/IoSvc_Request";
        sv.response = "test/IoSvc_Response";
        so.serves = {sv};
        so.ros_service = &fake_ops;
        reg.add(so);
        fw::BlockDescriptor plain;  // a ROS input whose port has no .msg form
        plain.name = "ros_in_plain";
        plain.kind = fw::BlockKind::ros_input;
        plain.outputs = {port<fw::OutputPortDesc>("s")};
        reg.add(plain);
    }
};
Boundary boundary;

class FakeClock final : public fw::Clock {
public:
    fw::Time now() const override { return fw::Time{t.load()}; }
    std::atomic<std::int64_t> t{1000};
};

bool has(const std::vector<std::string>& v, const std::string& part) {
    for (const auto& s : v)
        if (s.find(part) != std::string::npos) return true;
    std::printf("  missing: %s\n", part.c_str());
    for (const auto& s : v) std::printf("    have: %s\n", s.c_str());
    return false;
}

std::shared_ptr<void> payload(int v) { return std::make_shared<int>(v); }

bool wait_for(const std::function<bool()>& pred, std::chrono::milliseconds timeout = 2000ms) {
    const auto end = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < end) {
        if (pred()) return true;
        std::this_thread::sleep_for(2ms);
    }
    return pred();
}

fw::GraphSpec input_graph() {
    fw::GraphSpec g;
    g.add("cam", "ros_in").add("a", "sink").add("b", "sink");
    g.block("cam").ros["s"] = {"/cam/stamped", {}, {}};
    g.block("cam").ros["u"] = {"/cam/plain", {}, {}};
    g.connect("cam.s", "a.x").connect("cam.u", "b.x");
    return g;
}

}  // namespace

TEST_CASE(ros_input_stamps) {
    // header (default with a header): header.stamp; zero is dropped, counted, logged once, degraded
    // receive (the only choice without a header): the ROS clock on receipt
    got.clear();
    auto clock = std::make_shared<FakeClock>();
    Logs logs;
    fw::Container c(input_graph(), {clock, logs.sink()});
    CHECK(c.configure() == fw::Result::ok);
    const auto eps = c.ros_inputs();
    CHECK(eps.size() == 2 && eps[0].topic == "/cam/stamped" && eps[0].stamp == fw::RosStamp::header);
    CHECK(eps.size() == 2 && eps[1].topic == "/cam/plain" && eps[1].stamp == fw::RosStamp::receive);
    CHECK(eps.size() == 2 && eps[0].reliability == fw::Reliability::reliable && eps[0].depth == 10 &&
          eps[0].durability == fw::Durability::volatile_);
    CHECK(c.push_ros(0, payload(1), fw::Time{5}) == fw::PushResult::not_active);
    CHECK(c.activate() == fw::Result::ok);
    CHECK(c.push_ros(0, payload(1), fw::Time{77}) == fw::PushResult::accepted);
    CHECK(c.push_ros(0, payload(2), fw::Time{0}) == fw::PushResult::zero_stamp);
    CHECK(c.push_ros(0, payload(3), fw::Time{0}) == fw::PushResult::zero_stamp);
    clock->t = 5000;
    CHECK(c.push_ros(1, payload(4), std::nullopt) == fw::PushResult::accepted);
    CHECK(c.push_ros(9, payload(4), std::nullopt) == fw::PushResult::no_such_port);
    CHECK(c.wait_quiescent(1s));
    {
        std::lock_guard<std::mutex> lk(got_mu);
        std::sort(got.begin(), got.end());
        CHECK((got == std::vector<std::pair<int, std::int64_t>>{{1, 77}, {4, 5000}}));
    }
    CHECK(logs.count("received header.stamp 0 and dropped it (stamp: header); use stamp: header_or_receive") == 1);
    const auto s = c.stats();
    CHECK(s.ros_in.size() == 2);
    if (s.ros_in.size() == 2) {
        CHECK(s.ros_in[0].block == "cam" && s.ros_in[0].port == "s" && s.ros_in[0].topic == "/cam/stamped");
        CHECK(s.ros_in[0].received == 1 && s.ros_in[0].zero_stamp == 2 && s.ros_in[0].not_active == 1);
        CHECK(s.ros_in[1].received == 1);
    }
    for (const auto& h : s.health)
        if (h.block == "cam") CHECK(h.health == fw::Health::degraded);
    for (const auto& o : s.outputs)
        if (o.block == "cam" && o.port == "s") CHECK(o.sent == 1);
    c.shutdown();
}

TEST_CASE(ros_input_header_or_receive) {
    got.clear();
    auto clock = std::make_shared<FakeClock>();
    clock->t = 9000;
    auto g = input_graph();
    g.block("cam").ros["s"].stamp = fw::RosStamp::header_or_receive;
    g.block("cam").ros["s"].qos = {fw::Reliability::best_effort, 3, fw::Durability::transient_local};
    fw::Container c(g, {clock, {}});
    CHECK(c.configure() == fw::Result::ok);
    const auto eps = c.ros_inputs();
    CHECK(eps.size() == 2 && eps[0].reliability == fw::Reliability::best_effort && eps[0].depth == 3 &&
          eps[0].durability == fw::Durability::transient_local);
    CHECK(c.activate() == fw::Result::ok);
    CHECK(c.push_ros(0, payload(1), fw::Time{0}) == fw::PushResult::accepted);
    CHECK(c.push_ros(0, payload(2), fw::Time{33}) == fw::PushResult::accepted);
    CHECK(c.wait_quiescent(1s));
    {
        std::lock_guard<std::mutex> lk(got_mu);
        std::sort(got.begin(), got.end());
        CHECK((got == std::vector<std::pair<int, std::int64_t>>{{1, 9000}, {2, 33}}));
    }
    for (const auto& h : c.stats().health)
        if (h.block == "cam") CHECK(h.health == fw::Health::ok);
    c.shutdown();
}

// The ROS boundary's ingress: a lane runs its items in order, one at a time; lanes run in
// parallel on the box's workers; queued items keep the box from being quiescent; refused while not active
TEST_CASE(ingress_lanes_keep_order_and_run_in_parallel) {
    fw::Container c(input_graph(), {std::make_shared<FakeClock>(), {}});  // 2 workers
    CHECK(c.configure() == fw::Result::ok);
    auto a = c.ingress_lane(1000), b = c.ingress_lane(1000);
    CHECK(!c.post_ingress(*a, [] {}, [] {}));  // inactive: nothing queued
    CHECK(c.activate() == fw::Result::ok);

    std::mutex mu;
    std::vector<int> ran;
    std::atomic<bool> release{false}, a_done{false};
    std::atomic<int> in_b{0}, b_overlap{0};
    // b's first item holds its worker until a's items all ran: that needs the other worker
    CHECK(c.post_ingress(
        *b,
        [&] {
            if (in_b.fetch_add(1) != 0) b_overlap.fetch_add(1);
            wait_for([&] { return release.load(); }, 5000ms);
            in_b.fetch_sub(1);
        },
        [] {}));
    for (int i = 0; i < 200; ++i)
        CHECK(c.post_ingress(
            *a,
            [&, i] {
                std::lock_guard<std::mutex> lk(mu);
                ran.push_back(i);
                if (i == 199) a_done = true;
            },
            [] {}));
    for (int i = 0; i < 50; ++i)  // behind the held one, in order, never two at a time
        CHECK(c.post_ingress(
            *b,
            [&, i] {
                if (in_b.fetch_add(1) != 0) b_overlap.fetch_add(1);
                {
                    std::lock_guard<std::mutex> lk(mu);
                    ran.push_back(1000 + i);
                }
                in_b.fetch_sub(1);
            },
            [] {}));
    CHECK(wait_for([&] { return a_done.load(); }));  // ran while b's worker was held
    CHECK(!c.wait_quiescent(50ms));                  // b's items are unfinished work
    release = true;
    CHECK(c.wait_quiescent(2s));
    {
        std::lock_guard<std::mutex> lk(mu);
        std::vector<int> ra, rb;
        for (int v : ran) (v < 1000 ? ra : rb).push_back(v);
        CHECK(ra.size() == 200 && std::is_sorted(ra.begin(), ra.end()));
        CHECK(rb.size() == 50 && std::is_sorted(rb.begin(), rb.end()));
    }
    CHECK(b_overlap == 0);
    CHECK(c.deactivate() == fw::Result::ok);
    CHECK(!c.post_ingress(*a, [] {}, [] {}));
    c.shutdown();
}

// Over its depth a lane gives up the oldest waiting item (its dropped runs instead); the running one is not
// counted, so depth items wait behind it
TEST_CASE(ingress_lane_drops_the_oldest_over_its_depth) {
    fw::Container c(input_graph(), {std::make_shared<FakeClock>(), {}});
    CHECK(c.configure() == fw::Result::ok);
    CHECK(c.activate() == fw::Result::ok);
    auto l = c.ingress_lane(2);
    std::mutex mu;
    std::vector<int> ran, dropped;
    std::atomic<bool> started{false}, release{false};
    CHECK(c.post_ingress(
        *l,
        [&] {
            started = true;
            wait_for([&] { return release.load(); }, 5000ms);
        },
        [] {}));
    CHECK(wait_for([&] { return started.load(); }));
    for (int i = 1; i <= 4; ++i)
        CHECK(c.post_ingress(
            *l,
            [&, i] {
                std::lock_guard<std::mutex> lk(mu);
                ran.push_back(i);
            },
            [&, i] {
                std::lock_guard<std::mutex> lk(mu);
                dropped.push_back(i);
            }));
    release = true;
    CHECK(c.wait_quiescent(2s));
    {
        std::lock_guard<std::mutex> lk(mu);
        CHECK((ran == std::vector<int>{3, 4}));
        CHECK((dropped == std::vector<int>{1, 2}));
    }
    c.shutdown();
}

// A thread that enters a lane is its worker until it leaves: one at a time, what is posted meanwhile waits, and the box
// is not quiescent
TEST_CASE(ingress_lane_entered_by_a_thread) {
    fw::Container c(input_graph(), {std::make_shared<FakeClock>(), {}});
    CHECK(c.configure() == fw::Result::ok);
    auto l = c.ingress_lane(10);
    CHECK(!c.enter_ingress(*l));  // inactive
    CHECK(c.activate() == fw::Result::ok);
    CHECK(c.enter_ingress(*l));
    CHECK(!c.enter_ingress(*l));
    std::mutex mu;
    std::vector<int> ran;
    std::atomic<bool> started{false}, release{false};
    CHECK(c.post_ingress(
        *l,
        [&] {
            started = true;
            wait_for([&] { return release.load(); }, 5000ms);
        },
        [] {}));
    for (int i = 0; i < 5; ++i)
        CHECK(c.post_ingress(
            *l,
            [&, i] {
                std::lock_guard<std::mutex> lk(mu);
                ran.push_back(i);
            },
            [] {}));
    std::this_thread::sleep_for(50ms);
    CHECK(!started);
    c.leave_ingress(*l);
    CHECK(wait_for([&] { return started.load(); }));
    CHECK(!c.enter_ingress(*l));  // a worker is at it, and items wait
    release = true;
    CHECK(c.wait_quiescent(2s));
    {
        std::lock_guard<std::mutex> lk(mu);
        CHECK((ran == std::vector<int>{0, 1, 2, 3, 4}));
    }
    CHECK(wait_for([&] { return c.enter_ingress(*l); }));  // the worker leaves just after its last item
    CHECK(!c.wait_quiescent(50ms));                        // nothing waits, but the thread that entered is at work
    c.leave_ingress(*l);
    CHECK(c.wait_quiescent(2s));
    CHECK(c.deactivate() == fw::Result::ok);
    CHECK(!c.enter_ingress(*l));
    c.shutdown();
}

// stamp: receive takes the time the ROS layer passes (taken when it arrived, before it waited for a worker)
TEST_CASE(ros_input_receive_time_given) {
    got.clear();
    auto clock = std::make_shared<FakeClock>();
    clock->t = 9000;
    fw::Container c(input_graph(), {clock, {}});
    CHECK(c.configure() == fw::Result::ok);
    CHECK(c.activate() == fw::Result::ok);
    CHECK(c.push_ros(1, payload(5), std::nullopt, fw::Time{4242}) == fw::PushResult::accepted);
    CHECK(c.push_ros(1, payload(6), std::nullopt) == fw::PushResult::accepted);
    CHECK(c.wait_quiescent(1s));
    {
        std::lock_guard<std::mutex> lk(got_mu);
        std::sort(got.begin(), got.end());
        CHECK((got == std::vector<std::pair<int, std::int64_t>>{{5, 4242}, {6, 9000}}));
    }
    CHECK(c.now().ns == 9000);
    c.shutdown();
}

TEST_CASE(ros_outputs_publish_where_delivered) {
    // inc.y -> out.s on the worker after the handler; cam.u -> out.u directly (a relay on the receiving thread)
    fw::GraphSpec g;
    g.add("cam", "ros_in").add("i", "inc").add("out", "ros_out");
    g.block("cam").ros["s"] = {"/in/s", {}, {}};
    g.block("cam").ros["u"] = {"/in/u", {}, {}};
    g.block("out").ros["s"] = {"/out/s", {}, {}};
    g.block("out").ros["u"] = {"/out/u", {}, {}};
    g.connect("cam.s", "i.x").connect("i.y", "out.s").connect("cam.u", "out.u");
    std::mutex mu;
    std::vector<std::tuple<std::size_t, int, std::int64_t>> sent;
    Logs logs;
    fw::Container c(g, {nullptr, logs.sink(), {}, {}, [&](std::size_t i, const fw::AnyMsg& m) {
                            std::lock_guard<std::mutex> lk(mu);
                            sent.emplace_back(i, *static_cast<const int*>(m.data.get()), m.stamp.ns);
                        }});
    CHECK(c.configure() == fw::Result::ok);
    const auto outs = c.ros_outputs();
    CHECK(outs.size() == 2 && outs[0].topic == "/out/s" && outs[0].stamp == fw::RosStamp::envelope);
    CHECK(outs.size() == 2 && outs[1].topic == "/out/u" && outs[1].stamp == fw::RosStamp::message);
    CHECK(c.activate() == fw::Result::ok);
    CHECK(c.push_ros(0, payload(10), fw::Time{100}) == fw::PushResult::accepted);
    CHECK(c.push_ros(1, payload(20), std::nullopt) == fw::PushResult::accepted);
    CHECK(c.wait_quiescent(1s));
    {
        std::lock_guard<std::mutex> lk(mu);
        std::sort(sent.begin(), sent.end());
        CHECK(sent.size() == 2);
        if (sent.size() == 2) {
            CHECK(std::get<0>(sent[0]) == 0 && std::get<1>(sent[0]) == 11 && std::get<2>(sent[0]) == 100);
            CHECK(std::get<0>(sent[1]) == 1 && std::get<1>(sent[1]) == 20);
        }
    }
    const auto s = c.stats();
    CHECK(s.ros_out.size() == 2 && s.ros_out[0].sent == 1 && s.ros_out[0].serialize.count == 1 &&
          s.ros_out[1].sent == 1);
    c.note_ros_out(1, fw::RosEvent::qos_incompatible, "reliability");
    const auto s2 = c.stats();
    CHECK(s2.ros_out.size() == 2 && s2.ros_out[1].qos_incompatible == 1);
    for (const auto& h : s2.health)
        if (h.block == "out")
            CHECK(h.health == fw::Health::degraded && h.message.find("(reliability)") != std::string::npos);
    CHECK(logs.count("ROS output 'out.u' (/out/u): a subscriber's QoS is incompatible") == 1);
    c.shutdown();
}

TEST_CASE(ros_output_failures_are_counted_and_logged_once) {
    fw::GraphSpec g;
    g.add("i", "inc").add("out", "ros_out");
    g.block("out").ros["s"] = {"/out/s", {}, {}};
    g.block("out").ros["u"] = {"/out/u", {}, {}};
    g.connect("i.y", "out.s");
    Logs logs;
    fw::Container c(g, {nullptr, logs.sink(), {}, {}, [](std::size_t, const fw::AnyMsg&) {
                            throw std::runtime_error("negative stamp");
                        }});
    CHECK(c.configure() == fw::Result::ok);
    CHECK(c.activate() == fw::Result::ok);
    for (int k = 0; k < 3; ++k) {
        CHECK(c.push("i.x", fw::make_msg(k, fw::Time{k})) == fw::PushResult::accepted);
        CHECK(c.wait_quiescent(1s));
    }
    const auto s = c.stats();
    CHECK(s.ros_out.size() == 2 && s.ros_out[0].failed == 3 && s.ros_out[0].sent == 0);
    CHECK(logs.count("ROS output 'out.s' (/out/s) failed: negative stamp") == 1);
    c.shutdown();
}

TEST_CASE(ros_output_in_another_box) {
    // A cross-box message for a ROS output is published on the receiving thread of the box that runs it
    fw::GraphSpec g;
    g.box("a");
    g.box("b");
    g.add("cam", "ros_in", "a").add("out", "ros_out", "b");
    g.block("cam").ros["s"] = {"/in/s", {}, {}};
    g.block("cam").ros["u"] = {"/in/u", {}, {}};
    g.block("out").ros["s"] = {"/out/s", {}, {}};
    g.block("out").ros["u"] = {"/out/u", {}, {}};
    g.connect("cam.s", "out.s");
    std::atomic<int> published{0};
    fw::Container b(g, {nullptr, {}, "b", {}, [&](std::size_t i, const fw::AnyMsg& m) {
                            if (i == 0 && m.stamp.ns == 7) ++published;
                        }});
    CHECK(b.configure() == fw::Result::ok);
    CHECK(b.activate() == fw::Result::ok);
    CHECK(b.ros_inputs().empty() && b.remote_inputs().size() == 1);
    CHECK(b.push_remote(0, {"fw/int32", fw::Time{7}, nullptr, payload(1)}) == fw::PushResult::accepted);
    CHECK(published == 1);
    b.shutdown();
}

TEST_CASE(a_ros_arrival_is_counted_once_its_work_is_seen) {
    // Lockstep says done once what arrived is counted and the box is quiescent (SimWorld's lockstep). An arrival
    // counted before its work was posted made both true at once while that work had not run: the box said done with
    // the message received and what it makes of it not yet sent, and the world stepped without it
    // (docs/plans/issues/2026-12-19-sim-reset-readings-shifted.md). Whenever quiescence follows a count, the work of
    // every message in it has run: here, each published once.
    fw::GraphSpec g;
    g.add("cam", "ros_in").add("i", "inc").add("out", "ros_out");
    g.block("cam").ros["s"] = {"/in/s", {}, {}};
    g.block("cam").ros["u"] = {"/in/u", {}, {}};
    g.block("out").ros["s"] = {"/out/s", {}, {}};
    g.block("out").ros["u"] = {"/out/u", {}, {}};
    g.connect("cam.s", "i.x").connect("i.y", "out.s");
    fw::Container c(g, {nullptr, {}, {}, {}, [](std::size_t, const fw::AnyMsg&) {}});
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    std::atomic<bool> done{false};
    std::atomic<int> early{0}, looks{0};
    std::thread watch([&] {
        while (!done) {
            const auto before = c.flow_counts();
            const bool quiet = c.wait_quiescent(0ms);
            const auto after = c.flow_counts();
            ++looks;
            if (quiet && !before.ros_in.empty() && !after.ros_out.empty() && after.ros_out[0] < before.ros_in[0])
                ++early;
        }
    });
    const auto end = std::chrono::steady_clock::now() + 2s;
    int n = 0;
    bool pushed = true;
    while (std::chrono::steady_clock::now() < end && early == 0 && pushed) {
        ++n;
        pushed = c.push_ros(0, payload(n), fw::Time{n}) == fw::PushResult::accepted;
        CHECK(c.wait_quiescent(1s));
    }
    done = true;
    watch.join();
    CHECK(pushed);
    CHECK(early == 0);
    CHECK(n > 1000 && looks > 1000);
    std::printf("%d messages, %d looks, %d counted before their work was seen\n", n, looks.load(), early.load());
    c.shutdown();
}

TEST_CASE(ros_qos_events_degrade_inputs) {
    Logs logs;
    fw::Container c(input_graph(), {nullptr, logs.sink()});
    CHECK(c.configure() == fw::Result::ok);
    c.note_ros_in(0, fw::RosEvent::qos_incompatible, "reliability");
    c.note_ros_in(0, fw::RosEvent::malformed);
    const auto s = c.stats();
    CHECK(s.ros_in.size() == 2 && s.ros_in[0].qos_incompatible == 1 && s.ros_in[0].malformed == 1);
    CHECK(logs.count("ROS input 'cam.s' (/cam/stamped): a publisher's QoS is incompatible with the subscription "
                     "(reliability)") == 1);
    c.shutdown();
}

TEST_CASE(ros_boundary_load_checks) {
    auto report = [](const fw::GraphSpec& g) { return fw::Container(g).validate(); };
    auto base = [] {
        fw::GraphSpec g;
        g.add("cam", "ros_in").add("a", "sink").add("out", "ros_out").add("i", "inc");
        g.block("cam").ros["s"] = {"/s", {}, {}};
        g.block("cam").ros["u"] = {"/u", {}, {}};
        g.block("out").ros["s"] = {"/o/s", {}, {}};
        g.block("out").ros["u"] = {"/o/u", {}, {}};
        g.connect("cam.s", "a.x").connect("i.y", "out.s").connect("cam.u", "out.u");
        return g;
    };
    CHECK(report(base()).ok());
    {
        auto g = base();
        g.block("cam").ros.erase("u");
        g.block("cam").ros["nope"] = {"/x", {}, {}};
        g.block("a").ros["x"] = {"/y", {}, {}};
        const auto e = report(g).errors;
        CHECK(has(e, "ROS input port 'cam.u' is not bound to a topic"));
        CHECK(has(e, "ROS input 'cam': topic binding for unknown port 'nope'"));
        CHECK(has(e, "block 'a': topic bindings (ros) apply to ROS input / output blocks only"));
    }
    {
        auto g = base();
        g.block("cam").ros["u"].stamp = fw::RosStamp::header;
        g.block("cam").ros["s"].stamp = fw::RosStamp::envelope;
        g.block("out").ros["u"].stamp = fw::RosStamp::envelope;
        g.block("out").ros["s"].stamp = fw::RosStamp::receive;
        g.block("out").ros["s"].qos.depth = 0;
        const auto e = report(g).errors;
        CHECK(has(
            e, "ROS input port 'cam.u': test_msgs/msg/Int has no top-level header, so stamp 'header' is impossible"));
        CHECK(has(e, "ROS input port 'cam.s': stamp 'envelope' is for ROS outputs"));
        CHECK(has(e,
                  "ROS output port 'out.u': test_msgs/msg/Int has no top-level header to write the envelope stamp to"));
        CHECK(has(e, "ROS output port 'out.s': stamp 'receive' is for ROS inputs"));
        CHECK(has(e, "ROS output port 'out.s': QoS depth must be at least 1"));
    }
    {
        auto g = base();
        g.block("out").queue["s"] = {4, fw::QueuePolicy::drop_oldest};
        CHECK(has(report(g).errors, "ROS output 'out': queue and MAX_WAIT settings do not apply"));
    }
    {
        fw::GraphSpec g;
        g.add("p", "ros_in_plain").add("n", "ros_in_nocodec").add("a", "sink").add("b", "sink");
        g.block("p").ros["s"] = {"/p", {}, {}};
        g.block("n").ros["s"] = {"/n", {}, {}};
        g.block("n").ros["u"] = {"/n2", {}, {}};
        g.connect("p.s", "a.x").connect("n.s", "b.x");
        const auto e = report(g).errors;
        CHECK(has(e, "ROS input port 'p.s' has the in-process type 'fw/int32' (no .msg form)"));
        CHECK(has(e, "ROS input port 'n.s': block type 'ros_in_nocodec' was built without ROS 2"));
    }
    {
        fw::GraphSpec g;
        g.add("out", "ros_out").add("a", "sink").add("i", "inc");
        g.block("out").ros["s"] = {"/o/s", {}, {}};
        g.block("out").ros["u"] = {"/o/u", {}, {}};
        g.connect("i.y", "out.s");
        CHECK(has(report(g).warnings, "ROS output 'out.u' is not connected; nothing is published"));
        g.connect("out.s", "a.x");
        CHECK(has(report(g).errors, "block 'out' has no output 's'"));
    }
    {
        fw::GraphSpec g;
        g.add("cam", "ros_in").add("i", "inc");
        g.block("cam").ros["s"] = {"/s", {}, {}};
        g.block("cam").ros["u"] = {"/u", {}, {}};
        g.connect("i.y", "cam.s");
        CHECK(has(report(g).errors, "block 'cam' has no input 's' (ROS inputs have outputs only)"));
    }
}

TEST_CASE(tf_output_ports_and_builtin_defaults) {
    fw::GraphSpec g;
    g.add("i", "inc").add("tfo", "tf_fake").add("d", "ros_in_defaults").add("a", "sink");
    g.block("tfo").ros["b"].static_ = true;
    g.connect("i.y", "tfo.a").connect("i.y", "tfo.b").connect("d.u", "a.x");
    {
        auto bad = g;
        bad.block("tfo").ros["a"].topic = "/odom_tf";
        bad.block("tfo").ros["b"].qos.depth = 5;
        bad.block("d").ros["u"].static_ = true;
        const auto e = fw::Container(bad).validate().errors;
        CHECK(has(e, "TF output 'tfo.a': tf_out ports publish on /tf, or /tf_static with static_; they take no topic"));
        CHECK(has(e, "TF output 'tfo.b': the QoS of /tf and /tf_static is fixed"));
        CHECK(has(e, "port 'd.u': static_ applies to tf_out ports only"));
        CHECK(has(
            e,
            "TF output type 'tf_fake': port 'bad' has type fw/int32; tf_out ports take geometry_msgs/msg/TransformStamped"));
    }
    // Without the bad port's type error the endpoints resolve: /tf, /tf_static (latched), and the defaults
    auto ok_graph = g;
    fw::Container c(ok_graph);
    const auto r = c.validate();
    CHECK(r.errors.size() == 1);  // only the 'bad' port type
    fw::BlockDescriptor good = *fw::Registry::instance().find("tf_fake");
    good.name = "tf_fake_ok";
    good.inputs.pop_back();
    fw::Registry::instance().add(good);
    for (auto& b : ok_graph.blocks)
        if (b.name == "tfo") b.type = "tf_fake_ok";
    fw::Container c2(ok_graph);
    CHECK(c2.configure() == fw::Result::ok);
    const auto outs = c2.ros_outputs();
    CHECK(outs.size() == 2 && outs[0].tf && outs[0].topic == "/tf" && outs[0].depth == 100 &&
          outs[0].durability == fw::Durability::volatile_ && outs[0].stamp == fw::RosStamp::envelope);
    CHECK(outs.size() == 2 && outs[1].topic == "/tf_static" && outs[1].depth == 1 &&
          outs[1].durability == fw::Durability::transient_local);
    const auto ins = c2.ros_inputs();
    CHECK(ins.size() == 1 && ins[0].topic == "/default" && ins[0].depth == 100 &&
          ins[0].durability == fw::Durability::transient_local);
    c2.shutdown();
}

namespace {

struct Outcome {
    std::mutex mu;
    std::vector<std::tuple<fw::CallStatus, int, std::string>> got;  // status, y, error
    fw::RosCallDone done() {
        return [this](fw::CallStatus s, fw::AnyMsg r, std::string e) {
            std::lock_guard<std::mutex> lk(mu);
            got.emplace_back(s, r ? static_cast<const Svc::Response*>(r.data.get())->y : -1, std::move(e));
        };
    }
    std::size_t size() {
        std::lock_guard<std::mutex> lk(mu);
        return got.size();
    }
};

std::shared_ptr<void> req(int x) { return std::make_shared<Svc::Request>(Svc::Request{x}); }

fw::GraphSpec service_in_graph(const std::string& type, fw::Duration timeout = 100ms) {
    fw::GraphSpec g;
    g.add("init", type).add("p", "Provider").connect("init.call", "p.svc");
    g.block("init").service = {"/init", timeout, 1};
    return g;
}

const fw::RosServiceStats* srv_stats(const fw::BoxStats& s, const std::string& block) {
    for (const auto& r : s.ros_services)
        if (r.block == block) return &r;
    return nullptr;
}

}  // namespace

TEST_CASE(ros_service_in_calls_for_external_clients) {
    held.clear();
    Outcome o;
    fw::Container c(service_in_graph("srv_in"));
    CHECK(c.configure() == fw::Result::ok);
    const auto eps = c.ros_services_in();
    CHECK(eps.size() == 1 && eps[0].service == "/init" && eps[0].request == "test/IoSvc_Request" && eps[0].ops);
    CHECK(c.call_ros(0, req(1), o.done()) == fw::PushResult::not_active);  // answered unavailable
    CHECK(c.activate() == fw::Result::ok);
    CHECK(c.call_ros(0, req(2), o.done()) == fw::PushResult::accepted);
    CHECK(c.wait_quiescent(1s));
    CHECK(c.call_ros(0, req(-1), o.done()) == fw::PushResult::accepted);  // the provider fails
    CHECK(c.wait_quiescent(1s));
    CHECK(c.call_ros(0, req(0), o.done()) == fw::PushResult::accepted);  // held: MAX_INFLIGHT(1) is taken
    CHECK(wait_for([&] {
        std::lock_guard<std::mutex> lk(held_mu);
        return held.size() == 1;
    }));
    CHECK(c.call_ros(0, req(3), o.done()) == fw::PushResult::accepted);  // busy
    CHECK(wait_for([&] { return o.size() == 5; }));                      // ... and the held one times out after 100 ms
    {
        std::lock_guard<std::mutex> lk(o.mu);
        CHECK(o.got.size() == 5);
        if (o.got.size() == 5) {
            CHECK(std::get<0>(o.got[0]) == fw::CallStatus::unavailable &&
                  has({std::get<2>(o.got[0])}, "is not active"));
            CHECK(std::get<0>(o.got[1]) == fw::CallStatus::ok && std::get<1>(o.got[1]) == 20);
            CHECK(std::get<0>(o.got[2]) == fw::CallStatus::failed && std::get<2>(o.got[2]) == "negative");
            CHECK(std::get<0>(o.got[3]) == fw::CallStatus::busy);
            CHECK(std::get<0>(o.got[4]) == fw::CallStatus::timeout);
        }
    }
    const auto s = c.stats();
    const auto* st = srv_stats(s, "init");
    CHECK(st && st->service == "/init" && st->requests == 4 && st->unanswered == 3);  // failed, busy, timeout
    for (const auto& cs : s.calls)
        if (cs.block == "init") CHECK(cs.sent == 4 && cs.ok == 1 && cs.failed == 1 && cs.busy == 1 && cs.timeouts == 1);
    held.clear();
    c.shutdown();
}

TEST_CASE(ros_service_in_with_on_error_is_answered) {
    Outcome o;
    fw::Container c(service_in_graph("srv_in_err"));
    CHECK(c.configure() == fw::Result::ok);
    CHECK(c.activate() == fw::Result::ok);
    c.call_ros(0, req(-1), o.done());
    CHECK(c.wait_quiescent(1s));
    CHECK(o.size() == 1);
    const auto ss = c.stats();
    const auto* st = srv_stats(ss, "init");
    CHECK(st && st->requests == 1 && st->unanswered == 0);
    c.shutdown();
}

TEST_CASE(ros_service_out_forwards_calls) {
    replies.clear();
    fw::GraphSpec g;
    g.add("c", "Caller").add("out", "srv_out").connect("c.svc", "out.serve");
    g.block("out").service.name = "/global_loc";
    std::mutex mu;
    std::vector<fw::RosCallDone> pending;
    std::atomic<int> cancelled{0};
    std::atomic<bool> available{false};
    Logs logs;
    fw::Container::Options opt{nullptr, logs.sink()};
    opt.ros_call = [&](std::size_t i, const fw::AnyMsg& m, fw::RosCallDone done) -> std::function<void()> {
        CHECK(i == 0 && m.type == "test/IoSvc_Request");
        if (!available) {
            done(fw::CallStatus::unavailable, {}, "external service /global_loc is not available");
            return {};
        }
        std::lock_guard<std::mutex> lk(mu);
        pending.push_back(std::move(done));
        return [&cancelled] { ++cancelled; };
    };
    fw::Container c(g, opt);
    CHECK(c.configure() == fw::Result::ok);
    CHECK(c.ros_services_out().size() == 1 && c.ros_services_out()[0].service == "/global_loc");
    CHECK(c.activate() == fw::Result::ok);
    auto reply_count = [&] {
        std::lock_guard<std::mutex> lk(replies_mu);
        return replies.size();
    };
    CHECK(c.push("c.go", fw::make_msg(1, fw::Time{5})) == fw::PushResult::accepted);  // not available
    CHECK(wait_for([&] { return reply_count() == 1; }));
    for (const auto& h : c.stats().health)
        if (h.block == "out")
            CHECK(h.health == fw::Health::degraded && has({h.message}, "/global_loc is not available"));
    available = true;
    CHECK(c.push("c.go", fw::make_msg(2, fw::Time{6})) == fw::PushResult::accepted);
    CHECK(wait_for([&] {
        std::lock_guard<std::mutex> lk(mu);
        return pending.size() == 1;
    }));
    CHECK(!c.wait_quiescent(30ms));  // the external service holds the call
    {
        std::lock_guard<std::mutex> lk(mu);
        pending[0](fw::CallStatus::ok,
                   {"test/IoSvc_Response", fw::Time{6}, nullptr, std::make_shared<Svc::Response>(Svc::Response{77})},
                   {});
    }
    CHECK(c.wait_quiescent(1s));
    CHECK(c.push("c.go", fw::make_msg(3, fw::Time{7})) == fw::PushResult::accepted);  // never answered: times out
    CHECK(wait_for([&] { return reply_count() == 3; }));
    CHECK(cancelled == 1);  // the pending ROS request is forgotten
    {
        std::lock_guard<std::mutex> lk(mu);
        pending[1](fw::CallStatus::ok,
                   {"test/IoSvc_Response", fw::Time{7}, nullptr, std::make_shared<Svc::Response>(Svc::Response{1})},
                   {});
    }
    {
        std::lock_guard<std::mutex> lk(replies_mu);
        CHECK(replies.size() == 3);
        if (replies.size() == 3) {
            CHECK(replies[0].first == fw::CallStatus::unavailable);
            CHECK(replies[1].first == fw::CallStatus::ok && replies[1].second == 77);
            CHECK(replies[2].first == fw::CallStatus::timeout);
        }
    }
    const auto s = c.stats();
    for (const auto& h : s.health)
        if (h.block == "out") CHECK(h.health == fw::Health::ok);
    for (const auto& cs : s.calls)
        if (cs.block == "c") CHECK(cs.unavailable == 0 && cs.ok == 1 && cs.timeouts == 1 && cs.late == 1);
    const auto* st = srv_stats(s, "out");
    CHECK(st && st->requests == 3 && st->unavailable == 1);
    c.shutdown();
}

TEST_CASE(ros_service_out_without_ros_boundary) {
    replies.clear();
    fw::GraphSpec g;
    g.add("c", "Caller").add("out", "srv_out").connect("c.svc", "out.serve");
    g.block("out").service.name = "/x";
    fw::Container c(g);
    CHECK(c.configure() == fw::Result::ok);
    CHECK(c.activate() == fw::Result::ok);
    c.push("c.go", fw::make_msg(1, fw::Time{1}));
    CHECK(wait_for([&] {
        std::lock_guard<std::mutex> lk(replies_mu);
        return replies.size() == 1 && replies[0].first == fw::CallStatus::unavailable;
    }));
    CHECK(c.wait_quiescent(1s));
    c.shutdown();
}

TEST_CASE(on_eos_never_called_warning) {
    auto warnings = [](const fw::GraphSpec& g, const std::string& box = "") {
        fw::Container::Options o;
        o.box = box;
        const auto r = fw::Container(g, o).validate();
        for (const auto& e : r.errors) std::printf("  error: %s\n", e.c_str());
        CHECK(r.ok());
        return r.warnings;
    };
    auto count = [](const std::vector<std::string>& v) {
        return std::count_if(v.begin(), v.end(), [](const std::string& s) {
            return s.find("ON_EOS is never called") != std::string::npos;
        });
    };
    {  // a provider called by ros_service_in, in any mode
        for (auto mode : {fw::Mode::service, fw::Mode::job}) {
            auto g = service_in_graph("srv_in_err");
            g.blocks[1].type = "Finisher";
            g.mode = mode;
            const auto w = warnings(g);
            CHECK(has(w,
                      "'p' (Finisher): ON_EOS is never called: p (ends) waits for p.serve waits for init.call (calls), "
                      "which never ends"));
            CHECK(count(w) == 1);
        }
    }
    {  // behind a ROS input, also through another block
        fw::GraphSpec g;
        g.add("r", "ros_in").add("i", "inc").add("k", "EosCount").connect("r.u", "i.x").connect("i.y", "k.x");
        g.block("r").ros["s"].topic = "/s";
        g.block("r").ros["u"].topic = "/u";
        const auto w = warnings(g);
        CHECK(has(w,
                  "'k' (EosCount): ON_EOS is never called: k (ends) waits for k.on_x waits for i.y waits for i.inc "
                  "waits for r.u, which never ends"));
        CHECK(count(w) == 1);  // inc has no ON_EOS
    }
    {  // a driver may end: no warning
        fw::GraphSpec g;
        g.add("d", "ends_at_once").add("k", "EosCount").connect("d.n", "k.x");
        CHECK(count(warnings(g)) == 0);
    }
    {  // only PERIOD: it waits for its box's trigger sources, a ROS input feeding another block among them
        fw::GraphSpec g;
        g.add("r", "ros_in").add("i", "inc").add("t", "PeriodEos").connect("r.u", "i.x");
        g.block("r").ros["s"].topic = "/s";
        g.block("r").ros["u"].topic = "/u";
        const auto w = warnings(g);
        CHECK(has(w, "'t' (PeriodEos): ON_EOS is never called: t (ends) waits for r (ends), which never ends"));
        CHECK(count(w) == 1);
    }
    {  // ... a driver that may end: no warning
        fw::GraphSpec g;
        g.add("d", "ends_at_once").add("k", "EosCount").add("t", "PeriodEos").connect("d.n", "k.x");
        CHECK(count(warnings(g)) == 0);
    }
    {  // ... a box without any trigger source: never
        fw::GraphSpec g;
        g.add("t", "PeriodEos");
        const auto w = warnings(g);
        CHECK(has(w,
                  "'t' (PeriodEos): ON_EOS is never called: t (ends) waits for box 'box' (it has no trigger source), "
                  "which never ends"));
    }
    {  // ... a source in another box does not count; a trigger input from another box does
        fw::GraphSpec g;
        g.box("a");
        g.box("b");
        g.add("r", "ros_in", "a").add("i", "inc", "a").add("t", "PeriodEos", "b").connect("r.u", "i.x");
        g.block("r").ros["s"].topic = "/s";
        g.block("r").ros["u"].topic = "/u";
        CHECK(has(warnings(g, "b"), "t (ends) waits for box 'b' (it has no trigger source)"));
        g.add("o", "ros_out", "b").connect("r.s", "o.s");  // r triggers box b now
        g.block("o").ros["s"].topic = "/os";
        g.block("o").ros["u"].topic = "/ou";
        CHECK(
            has(warnings(g, "b"), "'t' (PeriodEos): ON_EOS is never called: t (ends) waits for r.s, which never ends"));
    }
}

TEST_CASE(ros_service_load_checks) {
    auto report = [](const fw::GraphSpec& g) { return fw::Container(g).validate(); };
    {
        auto g = service_in_graph("srv_in");
        CHECK(report(g).ok());
        CHECK(has(
            report(g).warnings,
            "ros_service_in 'init' (/init) has no on_error: when a call fails, the external client gets no response"));
        CHECK(report(service_in_graph("srv_in_err")).warnings.empty());
    }
    {
        auto g = service_in_graph("srv_in");
        g.block("init").service = {"", std::nullopt, std::nullopt};
        g.block("p").service.name = "/p";
        const auto e = report(g).errors;
        CHECK(has(e, "ros_service_in 'init' is not bound to a valid service name"));
        CHECK(has(e, "ros_service_in 'init' needs a timeout (service.timeout)"));
        CHECK(has(e, "block 'p': a service binding applies to ros_service_in / ros_service_out only"));
    }
    CHECK(has(report(service_in_graph("srv_in_noros")).errors, "block type 'srv_in_noros' was built without ROS 2"));
    {
        fw::GraphSpec g;
        g.add("c", "Caller").add("out", "srv_out").connect("c.svc", "out.serve");
        g.block("out").service = {"/x", 1s, std::nullopt};
        CHECK(has(report(g).errors, "ros_service_out 'out': timeout and max_inflight belong to the caller"));
    }
    {  // the nested timeout check covers ros_service_in: its 50 ms is not longer than the provider's own call
        fw::GraphSpec g;
        g.add("init", "srv_in").add("m", "Middle").add("p", "Provider");
        g.block("init").service = {"/init", 50ms, std::nullopt};
        g.connect("init.call", "m.svc").connect("m.down", "p.svc");
        const auto r = report(g);
        CHECK(r.ok() &&
              has(r.warnings,
                  "call timeout chain: 'init.call' (50 ms) is not longer than the nested call 'm.down' (100 ms)"));
    }
}

int main() { return fwtest::run_all(); }
