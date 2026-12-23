// Multi-box graphs: load-time checks over the whole graph, the part each box runs, and cross-box
// routing through the egress / push_remote interface the ROS boundary uses. Runs without ROS: the .msg form
// and codec of an int port are faked by copying registered descriptors.

#include <algorithm>
#include <cstdlib>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "box_test.hpp"
#include "check.hpp"
#include "fw/fw.hpp"

using namespace std::chrono_literals;

namespace {

using fwtest::Logs;

std::mutex got_mu;
std::vector<std::pair<std::string, int>> got;  // sink name, value
std::vector<std::int64_t> got_stamps;

void relay(const int& x, int& y) { y = x + 1; }
void relay_stream(const int& x, int& y) { y = x + 1; }
void collect(fw::Msg<int> x) {
    std::lock_guard<std::mutex> lk(got_mu);
    got.push_back({"collect", *x});
    got_stamps.push_back(x.stamp().ns);
}

std::atomic<int> drv_count{0};
void counter_drv(fw::DriverContext& ctx) {
    for (int i = 1; i <= drv_count && ctx.ok(); ++i) ctx.emit("out", i, fw::Time{i * 1000});
    while (ctx.sleep_for(5ms)) {}
}

// Sends three and ends (EOS)
void ending_drv(fw::DriverContext& ctx) {
    for (int i = 1; i <= 3 && ctx.ok(); ++i) ctx.emit("out", i, fw::Time{i * 1000});
}

struct Svc {
    struct Request {
        int x = 0;
    };
    struct Response {
        int y = 0;
    };
};

struct Caller {
    void on_go(fw::Context& ctx, const int& x) { ctx.call("svc", Svc::Request{x}); }
    void on_reply(const fw::Reply<Svc>&) {}
};
struct Provider {
    void serve(const Svc::Request& r, fw::Responder<Svc> res) { res.reply({r.x}); }
};

void bad_name(const int&, int&) {}

// Holds the box's only worker until opened, so what arrives meanwhile queues up (and is dropped when full)
std::atomic<bool> gate_entered{false}, gate_open{false};
void gate(const int&) {
    gate_entered = true;
    while (!gate_open) std::this_thread::sleep_for(1ms);
}
void latest_sum(const int& tick, const int& fb, int& y) { y = tick + fb; }

// One handler fed from another box, one from a driver of its own box that never ends: the block stays alive once
// the cross-box input ended, so a message that came after that end could still reach on_x
std::atomic<int> late_x_calls{0};
struct LateTwo {
    void on_x(const int& x, int& y) {
        ++late_x_calls;
        y = x;
    }
    void on_k(const int&) {}
};

}  // namespace

FW_REGISTER_TYPE(Svc::Request, "test/BoxSvc_Request")
FW_REGISTER_TYPE(Svc::Response, "test/BoxSvc_Response")

FW_REGISTER_ALGORITHM(relay, INPUTS(("x", int, trigger)), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM(relay_stream, INPUTS(("x", int, trigger)), OUTPUTS(("y", int, STREAM(4))));
FW_REGISTER_ALGORITHM(collect, INPUTS(("x", int, trigger, QUEUE(16, drop_oldest))));
FW_REGISTER_DRIVER(counter_drv, OUTPUTS(("out", int)));
FW_REGISTER_DRIVER(ending_drv, OUTPUTS(("out", int)));
FW_REGISTER_ALGORITHM_CLASS(Caller, ON(("go", int, trigger), &Caller::on_go, USES("svc")),
                            CALLS(("svc", Svc), &Caller::on_reply));
FW_REGISTER_ALGORITHM_CLASS(Provider, SERVES(("svc", Svc), &Provider::serve));
FW_REGISTER_ALGORITHM(latest_sum, INPUTS(("tick", int, trigger), ("fb", int, latest, INIT(0))), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM(gate, INPUTS(("x", int, trigger, QUEUE(1, drop_oldest))));
FW_REGISTER_ALGORITHM_CLASS(LateTwo, ON(("x", int, trigger, QUEUE(16, drop_oldest)), &LateTwo::on_x, EMITS("y")),
                            ON(("k", int, trigger, QUEUE(16, drop_oldest)), &LateTwo::on_k), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM(bad_name, INPUTS(("in-x", int, trigger)), OUTPUTS(("y", int)));

namespace {

// ---- a fake .msg form for int ports: 4 raw bytes ----
void int_to_cdr(const void* p, const fw::Time*, fw::WireCodec::Sink sink, void* ctx) {
    sink(ctx, static_cast<const std::uint8_t*>(p), sizeof(int));
}
std::shared_ptr<void> int_from_cdr(const std::uint8_t* d, std::size_t n, fw::Time*) {
    if (n != sizeof(int)) throw std::runtime_error("bad size");
    auto v = std::make_shared<int>();
    std::memcpy(v.get(), d, sizeof(int));
    return v;
}
const fw::WireCodec int_codec{&int_to_cdr, &int_from_cdr};

// Registers "<name>_w": a copy of a registered block whose int ports have the fake .msg form
void register_wired(const std::string& name, bool with_codec = true) {
    auto d = *fw::Registry::instance().find(name);
    d.name = name + (with_codec ? "_w" : "_nocodec");
    for (auto& p : d.inputs) {
        p.wire = "test_msgs/msg/Int";
        if (with_codec) p.codec = &int_codec;
    }
    for (auto& p : d.outputs) {
        p.wire = "test_msgs/msg/Int";
        if (with_codec) p.codec = &int_codec;
    }
    fw::Registry::instance().add(std::move(d));
}

struct Wired {
    Wired() {
        register_wired("relay");
        register_wired("relay_stream");
        register_wired("collect");
        register_wired("counter_drv");
        register_wired("ending_drv");
        register_wired("latest_sum");
        register_wired("gate");
        register_wired("LateTwo");
        register_wired("relay", false);
    }
};

bool has(const std::vector<std::string>& v, const std::string& s) {
    for (const auto& x : v)
        if (x.find(s) != std::string::npos) return true;
    return false;
}

template <class T>
fw::Msg<T> msg(T v, std::int64_t stamp = 0) {
    return fw::make_msg(std::move(v), fw::Time{stamp});
}

// Connects one box's egress to another box's push_remote by topic, through the codecs (what the ROS
// boundary does over DDS)
struct Bridge {
    std::mutex mu;
    std::vector<std::pair<fw::Container*, std::size_t>> by_out;  // filled after configure
    std::vector<fw::RemoteEndpoint> outs;
    fw::Container* from = nullptr;
    fw::Container* to = nullptr;

    std::function<std::size_t(std::size_t, const fw::AnyMsg&)> egress() {
        return [this](std::size_t i, const fw::AnyMsg& m) {
            const auto out = from->remote_outputs()[i];
            std::vector<std::uint8_t> bytes;
            out.codec->to_cdr(
                m.data.get(), nullptr,
                [](void* ctx, const std::uint8_t* d, std::size_t n) {
                    static_cast<std::vector<std::uint8_t>*>(ctx)->assign(d, d + n);
                },
                &bytes);
            const auto ins = to->remote_inputs();
            for (std::size_t k = 0; k < ins.size(); ++k) {
                if (ins[k].topic != out.topic) continue;
                fw::AnyMsg r{ins[k].type, m.stamp, nullptr,
                             ins[k].codec->from_cdr(bytes.data(), bytes.size(), nullptr)};
                to->push_remote(k, r);
            }
            return bytes.size();
        };
    }
};

fw::GraphSpec two_boxes() {
    fw::GraphSpec g;
    g.box("a");
    g.box("b").workers = 1;
    g.add("r1", "relay_w", "a").add("sa", "collect_w", "a");
    g.add("r2", "relay_w", "b").add("s", "collect_w", "b");
    g.connect("r1.y", "r2.x").connect("r1.y", "sa.x").connect("r2.y", "s.x");
    return g;
}

}  // namespace

static Wired wired;

TEST_CASE(each_box_runs_its_part) {
    got.clear();
    got_stamps.clear();
    Logs logs;
    Bridge br;
    fw::Container a(two_boxes(), {nullptr, logs.sink(), "a", br.egress()});
    fw::Container b(two_boxes(), {nullptr, logs.sink(), "b"});
    br.from = &a;
    br.to = &b;
    CHECK(a.box() == "a" && b.box() == "b");
    CHECK(a.configure() == fw::Result::ok);
    CHECK(b.configure() == fw::Result::ok);
    const auto outs = a.remote_outputs();
    const auto ins = b.remote_inputs();
    CHECK(outs.size() == 1 && outs[0].topic == "/fw/a/r1/y" && outs[0].wire == "test_msgs/msg/Int");
    CHECK(outs.size() == 1 && outs[0].reliability == fw::Reliability::best_effort && outs[0].depth == 1);
    CHECK(ins.size() == 1 && ins[0].topic == "/fw/a/r1/y" && ins[0].type == "fw/int32");
    CHECK(b.remote_outputs().empty() && a.remote_inputs().empty());
    CHECK(a.activate() == fw::Result::ok);
    CHECK(b.activate() == fw::Result::ok);
    CHECK(a.push("r1.x", msg(5, 42)) == fw::PushResult::accepted);
    CHECK(b.push("r1.x", msg(5, 42)) == fw::PushResult::no_such_port);  // r1 runs in box a only
    CHECK(a.wait_quiescent(1s) && b.wait_quiescent(1s));
    {
        std::lock_guard<std::mutex> lk(got_mu);
        std::sort(got.begin(), got.end());
        CHECK((got == std::vector<std::pair<std::string, int>>{{"collect", 6}, {"collect", 7}}));  // sa (a), s (b)
        CHECK((got_stamps == std::vector<std::int64_t>{42, 42}));  // the envelope stamp crosses with the message
    }
    const auto sa = a.stats(), sb = b.stats();
    CHECK(sa.remote_out.size() == 1 && sa.remote_out[0].sent == 1 && sa.remote_out[0].serialize.count == 1);
    CHECK(sa.remote_out.size() == 1 && sa.remote_out[0].bytes == sizeof(int) &&
          sa.remote_out[0].max_bytes == sizeof(int));
    CHECK(sb.remote_in.size() == 1 && sb.remote_in[0].received == 1);
    a.shutdown();
    b.shutdown();
}

TEST_CASE(a_launched_box_repeats_only_its_own_warnings) {
    // fw launch printed the whole graph's warnings before it started the boxes (it sets FW_LAUNCH_PID)
    const std::string mine = "input 'r1.x' is not connected";  // r1 is in box a
    {
        Logs la, lb;
        fw::Container a(two_boxes(), {nullptr, la.sink(), "a"});
        fw::Container b(two_boxes(), {nullptr, lb.sink(), "b"});
        CHECK(a.configure() == fw::Result::ok && b.configure() == fw::Result::ok);
        CHECK(la.contains(mine) && lb.contains(mine));  // started alone: each says them all
        CHECK(has(b.validate().warnings, mine));
    }
    setenv("FW_LAUNCH_PID", "1", 1);
    {
        Logs la, lb;
        fw::Container a(two_boxes(), {nullptr, la.sink(), "a"});
        fw::Container b(two_boxes(), {nullptr, lb.sink(), "b"});
        CHECK(a.configure() == fw::Result::ok && b.configure() == fw::Result::ok);
        CHECK(la.contains(mine) && !lb.contains(mine));
        CHECK(has(b.validate().warnings, mine));  // the report itself is whole
    }
    unsetenv("FW_LAUNCH_PID");
}

TEST_CASE(remote_input_rejections_are_counted) {
    Logs logs;
    fw::Container b(two_boxes(), {nullptr, logs.sink(), "b"});
    CHECK(b.configure() == fw::Result::ok);
    fw::AnyMsg m{"fw/int32", fw::Time{1}, nullptr, std::make_shared<int>(1)};
    CHECK(b.push_remote(0, m) == fw::PushResult::not_active);  // configured, not active
    CHECK(b.activate() == fw::Result::ok);
    fw::AnyMsg wrong{"fw/float64", fw::Time{1}, nullptr, std::make_shared<double>(1)};
    CHECK(b.push_remote(0, wrong) == fw::PushResult::type_mismatch);
    CHECK(b.push_remote(7, m) == fw::PushResult::no_such_port);
    b.note_remote(0, fw::RemoteEvent::lost, 3);
    b.note_remote(0, fw::RemoteEvent::malformed);
    CHECK(b.deactivate() == fw::Result::ok);
    CHECK(b.push_remote(0, m) == fw::PushResult::not_active);
    const auto s = b.stats();
    CHECK(s.remote_in.size() == 1);
    if (s.remote_in.size() == 1) {
        const auto& r = s.remote_in[0];
        CHECK(r.not_active == 2 && r.type_mismatch == 1 && r.lost == 3 && r.malformed == 1 && r.received == 0);
    }
    b.shutdown();
}

TEST_CASE(a_remote_arrival_is_counted_once_its_work_is_seen) {
    // Lockstep says done once what arrived is counted and the box is quiescent (SimWorld's lockstep). A cross-box
    // message counted before its work was posted made both true at once while that work had not run: box ctl said
    // done with plan's command received and its own to the world not yet sent, the world stepped, and the command
    // acted a step late (docs/plans/issues/2026-12-19-sim-reset-readings-shifted.md). Whenever quiescence follows a
    // count, the work of every message in it has run: here, each collected.
    {
        std::lock_guard<std::mutex> lk(got_mu);
        got.clear();
        got_stamps.clear();
    }
    fw::Container b(two_boxes(), {nullptr, {}, "b"});
    CHECK(b.configure() == fw::Result::ok && b.activate() == fw::Result::ok);
    auto collected = [] {
        std::lock_guard<std::mutex> lk(got_mu);
        return got.size();
    };
    std::atomic<bool> done{false};
    std::atomic<int> early{0}, looks{0};
    std::thread watch([&] {
        while (!done) {
            const auto before = b.flow_counts();
            const bool quiet = b.wait_quiescent(0ms);
            const auto after = collected();
            ++looks;
            if (quiet && before.remote_in.size() == 1 && after < before.remote_in[0]) ++early;
        }
    });
    const auto end = std::chrono::steady_clock::now() + 2s;
    int n = 0;
    bool pushed = true;
    while (std::chrono::steady_clock::now() < end && early == 0 && pushed && n < 200000) {
        ++n;
        pushed = b.push_remote(0, {"fw/int32", fw::Time{n}, nullptr, std::make_shared<int>(n)}) ==
                 fw::PushResult::accepted;
        CHECK(b.wait_quiescent(1s));
    }
    done = true;
    watch.join();
    CHECK(pushed);
    CHECK(early == 0);
    CHECK(n > 1000 && looks > 1000);
    std::printf("%d messages, %d looks, %d counted before their work was seen\n", n, looks.load(), early.load());
    b.shutdown();
}

// A cross-box input that ends says what of it the receiving box lost, by cause, once; lossless replay
// waits for the driver's own box only, so this is where a loss across boxes shows. Nothing lost: nothing said.
TEST_CASE(an_ended_remote_input_says_what_it_lost) {
    fw::GraphSpec g;
    g.box("a");
    g.box("b").workers = 1;
    g.add("r1", "relay_w", "a").add("g", "gate_w", "b");
    g.connect("r1.y", "g.x");
    Logs logs;
    fw::Container b(g, {nullptr, logs.sink(), "b"});
    CHECK(b.configure() == fw::Result::ok);
    fw::AnyMsg m{"fw/int32", fw::Time{1}, nullptr, std::make_shared<int>(1)};
    CHECK(b.push_remote(0, m) == fw::PushResult::not_active);  // turned away: 1
    CHECK(b.activate() == fw::Result::ok);
    gate_entered = false;
    gate_open = false;
    CHECK(b.push_remote(0, m) == fw::PushResult::accepted);
    for (int i = 0; i < 2000 && !gate_entered; ++i) std::this_thread::sleep_for(1ms);
    CHECK(gate_entered.load());
    for (int i = 0; i < 3; ++i) CHECK(b.push_remote(0, m) == fw::PushResult::accepted);  // queue of 1: 2 dropped
    b.note_remote(0, fw::RemoteEvent::lost, 3);                                          // sequence gaps: 3
    gate_open = true;
    CHECK(b.wait_quiescent(2s));
    CHECK(!logs.contains("ended; box"));
    b.remote_input_ended(0);
    b.remote_input_ended(0);  // once
    int said = 0;
    {
        std::lock_guard<std::mutex> lk(logs.mu);
        for (const auto& l : logs.lines) {
            if (l.find("ended; box") == std::string::npos) continue;
            ++said;
            CHECK(l.find("input /fw/a/r1/y ended; box 'b' lost 6 of its message(s) (received 4): ") !=
                  std::string::npos);
            CHECK(l.find("3 lost on the way") != std::string::npos);
            CHECK(l.find("1 turned away") != std::string::npos);
            CHECK(l.find("2 dropped by full input queues (g.x 2)") != std::string::npos);
        }
    }
    CHECK(said == 1);
    b.shutdown();

    Logs quiet;
    fw::Container c(g, {nullptr, quiet.sink(), "b"});
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    CHECK(c.push_remote(0, m) == fw::PushResult::accepted);
    CHECK(c.wait_quiescent(2s));
    c.remote_input_ended(0);
    CHECK(!quiet.contains("ended; box"));
    c.shutdown();
}

// A cross-box input ends once its sender's last message is in, or when eos_timeout passes without it. A
// message that comes after that end (late, past eos_timeout) is turned away: the handlers it would trigger are
// done and their outputs may have ended, so running it would send after the end (FW_EOS_CHECK aborts on that).
// Counted (after_end) and said once per round; a new round takes the input again.
TEST_CASE(a_message_after_a_remote_input_ended_triggers_nothing) {
    fw::GraphSpec g;
    g.box("a");
    g.box("b");
    g.add("r1", "relay_w", "a").add("t", "LateTwo_w", "b").add("d", "counter_drv_w", "b").add("s", "collect_w", "b");
    g.connect("r1.y", "t.x").connect("d.out", "t.k").connect("t.y", "s.x");
    Logs logs;
    setenv("FW_EOS_CHECK", "1", 1);  // read when the box is made: a send after an end aborts
    fw::Container b(g, {nullptr, logs.sink(), "b"});
    unsetenv("FW_EOS_CHECK");
    drv_count = 0;  // d sends nothing and never ends: t cannot end
    late_x_calls = 0;
    {
        std::lock_guard<std::mutex> lk(got_mu);
        got.clear();
    }
    auto m = [](int v) { return fw::AnyMsg{"fw/int32", fw::Time{v}, nullptr, std::make_shared<int>(v)}; };
    auto after_end = [&b] {
        const auto s = b.stats();
        return s.remote_in.empty() ? std::uint64_t{0} : s.remote_in[0].after_end;
    };
    auto said = [&logs] {
        int n = 0;
        std::lock_guard<std::mutex> lk(logs.mu);
        for (const auto& l : logs.lines) n += l.find("came after its end") != std::string::npos ? 1 : 0;
        return n;
    };
    CHECK(b.configure() == fw::Result::ok && b.activate() == fw::Result::ok);
    CHECK(b.push_remote(0, m(1)) == fw::PushResult::accepted);
    CHECK(b.wait_quiescent(2s));
    CHECK(late_x_calls == 1);
    b.remote_input_ended(0);  // as eos_timeout passing does
    CHECK(b.wait_quiescent(2s));
    for (int i = 0; i < 3; ++i) CHECK(b.push_remote(0, m(10 + i)) == fw::PushResult::ended);
    CHECK(b.wait_quiescent(2s));
    std::this_thread::sleep_for(20ms);
    CHECK(late_x_calls == 1);
    {
        std::lock_guard<std::mutex> lk(got_mu);
        CHECK(got.size() == 1 && got[0].second == 1);
    }
    CHECK(after_end() == 3);
    CHECK(said() == 1);
    CHECK(std::string(fw::to_string(fw::PushResult::ended)) == "ended");
    // a new round: the input runs again, and is said again once it ends again
    CHECK(b.deactivate() == fw::Result::ok && b.activate() == fw::Result::ok);
    CHECK(b.push_remote(0, m(20)) == fw::PushResult::accepted);
    CHECK(b.wait_quiescent(2s));
    CHECK(late_x_calls == 2);
    b.remote_input_ended(0);
    CHECK(b.push_remote(0, m(21)) == fw::PushResult::ended);
    CHECK(b.wait_quiescent(2s));
    CHECK(late_x_calls == 2 && said() == 2);
    b.shutdown();
}

// The same for a latest input: a value that comes after its end is not taken (it could make blocked items runnable
// once the block took them as given up)
TEST_CASE(a_latest_value_after_a_remote_input_ended_is_turned_away) {
    fw::GraphSpec g;
    g.box("a");
    g.box("b");
    g.add("p", "relay_w", "a").add("d", "counter_drv_w", "b").add("l", "latest_sum_w", "b").add("s", "collect_w", "b");
    g.connect("p.y", "l.fb").connect("d.out", "l.tick").connect("l.y", "s.x");
    Logs logs;
    fw::Container b(g, {nullptr, logs.sink(), "b"});
    drv_count = 0;
    CHECK(b.configure() == fw::Result::ok && b.activate() == fw::Result::ok);
    CHECK(b.remote_inputs().size() == 1 && b.remote_inputs()[0].latest);
    fw::AnyMsg v{"fw/int32", fw::Time{1}, nullptr, std::make_shared<int>(5)};
    CHECK(b.push_remote(0, v) == fw::PushResult::accepted);
    b.remote_input_ended(0);
    CHECK(b.push_remote(0, v) == fw::PushResult::ended);
    CHECK(b.wait_quiescent(2s));
    const auto s = b.stats();
    CHECK(s.remote_in.size() == 1 && s.remote_in[0].after_end == 1 && s.remote_in[0].received == 1);
    b.shutdown();
}

TEST_CASE(settled_counts_are_of_work_that_ran) {
    // Lockstep says done with these: what the box received and sent, once it settled. Box b sends one message on for
    // each it receives, so it has sent at least as many as they say it received (one more while a message that was
    // handled is not counted yet: the world waits for that count). Read after the box was seen settled, they also had
    // a message that came in between, whose work had not run: the world stepped on without what it would send
    // (docs/plans/issues/2026-12-23-lockstep-reset-holes.md)
    fw::GraphSpec g;
    g.box("a");
    g.box("b").workers = 1;
    g.box("c");
    g.add("r1", "relay_w", "a").add("r2", "relay_w", "b").add("s", "collect_w", "c");
    g.connect("r1.y", "r2.x").connect("r2.y", "s.x");
    struct StoppedClock final : fw::Clock {
        fw::Time now() const override { return fw::Time{0}; }
        bool simulated() const override { return true; }
    };
    fw::Container b(
        g, {std::make_shared<StoppedClock>(), {}, "b", [](std::size_t, const fw::AnyMsg&) { return sizeof(int); }});
    CHECK(b.configure() == fw::Result::ok && b.activate() == fw::Result::ok);
    b.clock_changed();
    CHECK(fwtest::wait_until([&] { return b.settled(fw::Time{0}); }));
    std::atomic<bool> done{false};
    std::atomic<int> settled{0}, early{0};
    std::thread watch([&] {
        while (!done) {
            const auto f = b.settled_counts(fw::Time{0});
            if (!f) continue;
            ++settled;
            if (f->remote_in.at(0) > f->remote_out.at(0)) ++early;
        }
    });
    const auto end = std::chrono::steady_clock::now() + 2s;
    int n = 0;
    while (std::chrono::steady_clock::now() < end && early == 0) {
        ++n;
        CHECK(b.push_remote(0, {"fw/int32", fw::Time{0}, nullptr, std::make_shared<int>(n)}) ==
              fw::PushResult::accepted);
        CHECK(b.wait_quiescent(1s));
    }
    done = true;
    watch.join();
    CHECK(early == 0);
    CHECK(n > 1000 && settled > 1000);
    std::printf("%d messages, settled %d times, %d counted before their work ran\n", n, settled.load(), early.load());
    b.shutdown();
}

TEST_CASE(egress_failures_are_counted_and_logged_once) {
    Logs logs;
    fw::Container a(two_boxes(), {nullptr, logs.sink(), "a", [](std::size_t, const fw::AnyMsg&) -> std::size_t {
                                      throw std::runtime_error("no route");
                                  }});
    CHECK(a.configure() == fw::Result::ok);
    CHECK(a.activate() == fw::Result::ok);
    for (int i = 0; i < 3; ++i) {
        a.push("r1.x", msg(i));
        CHECK(a.wait_quiescent(1s));  // r1.x holds one item
    }
    const auto s = a.stats();
    CHECK(s.remote_out.size() == 1 && s.remote_out[0].failed == 3 && s.remote_out[0].sent == 0);
    int logged = 0;
    for (const auto& l : logs.lines)
        if (l.find("cross-box output 'r1.y' (/fw/a/r1/y) failed: no route") != std::string::npos) ++logged;
    CHECK(logged == 1);
    a.shutdown();
}

TEST_CASE(outputs_keep_execution_order) {
    // The first output's send is slow; the block's next execution must not overtake it (non-reentrant
    // blocks deliver their outputs in execution order, locally and across boxes)
    got.clear();
    got_stamps.clear();
    Logs logs;
    std::atomic<int> sends{0};
    fw::Container a(two_boxes(), {nullptr, logs.sink(), "a", [&](std::size_t, const fw::AnyMsg&) -> std::size_t {
                                      if (sends++ == 0) std::this_thread::sleep_for(50ms);
                                      return 0;
                                  }});
    CHECK(a.configure() == fw::Result::ok);
    CHECK(a.activate() == fw::Result::ok);
    a.push("r1.x", msg(1, 1));
    std::this_thread::sleep_for(10ms);  // r1(1) is sending
    a.push("r1.x", msg(2, 2));
    CHECK(a.wait_quiescent(1s));
    {
        std::lock_guard<std::mutex> lk(got_mu);
        CHECK((got_stamps == std::vector<std::int64_t>{1, 2}));
    }
    a.shutdown();
}

TEST_CASE(driver_outputs_cross_boxes) {
    got.clear();
    got_stamps.clear();
    drv_count = 3;
    Logs logs;
    fw::GraphSpec g;
    g.box("io");
    g.box("work");
    g.add("d", "counter_drv_w", "io").add("s", "collect_w", "work");
    g.connect("d.out", "s.x");
    Bridge br;
    fw::Container a(g, {nullptr, logs.sink(), "io", br.egress()});
    fw::Container b(g, {nullptr, logs.sink(), "work"});
    br.from = &a;
    br.to = &b;
    CHECK(a.configure() == fw::Result::ok && b.configure() == fw::Result::ok);
    CHECK(b.activate() == fw::Result::ok);
    CHECK(a.activate() == fw::Result::ok);
    for (int i = 0; i < 200; ++i) {
        {
            std::lock_guard<std::mutex> lk(got_mu);
            if (got.size() == 3) break;
        }
        std::this_thread::sleep_for(5ms);
    }
    CHECK(a.deactivate() == fw::Result::ok);
    CHECK(b.deactivate() == fw::Result::ok);
    std::lock_guard<std::mutex> lk(got_mu);
    CHECK((got_stamps == std::vector<std::int64_t>{1000, 2000, 3000}));
}

// eos_done only once every cross-box output's end was handed on: a process that stops at eos_done would
// otherwise close before the receiver is told the last output ended (fw_job hung so)
TEST_CASE(eos_done_waits_for_the_cross_box_ends) {
    Logs logs;
    fw::GraphSpec g;
    g.box("a");
    g.box("b");
    g.add("d", "ending_drv_w", "a").add("r", "relay_w", "a").add("s", "collect_w", "b");
    g.connect("d.out", "r.x").connect("r.y", "s.x");
    std::atomic<int> handed{0};
    std::atomic<bool> early{false};
    fw::Container* box = nullptr;
    fw::Container::Options o{nullptr, logs.sink(), "a",
                             [](std::size_t, const fw::AnyMsg&) -> std::size_t { return 0; }};
    o.remote_output_ended = [&](std::size_t) {
        std::this_thread::sleep_for(100ms);  // slow to hand on: eos_done polled meanwhile must still say no
        if (box->eos_done()) early = true;
        ++handed;
    };
    fw::Container a(g, o);
    box = &a;
    CHECK(a.configure() == fw::Result::ok && a.activate() == fw::Result::ok);
    bool done = false, seen_early = false;
    for (int i = 0; i < 1000 && !done; ++i) {
        if ((done = a.eos_done())) seen_early = handed == 0;
        else std::this_thread::sleep_for(2ms);
    }
    CHECK(done && !seen_early && !early && handed == 1);
    a.shutdown();
}

TEST_CASE(cross_box_qos) {
    {  // STREAM(4) upstream: reliable, depth 4; a strengthening override on the other connection is kept
        fw::GraphSpec g;
        g.box("a");
        g.box("b");
        g.add("r", "relay_stream_w", "a")
            .add("p", "relay_w", "a")
            .add("s1", "collect_w", "b")
            .add("s2", "collect_w", "b");
        g.connect("r.y", "s1.x").connect("p.y", "s2.x", fw::QosOverride{fw::Reliability::reliable, 8});
        fw::Container a(g, {nullptr, [](fw::Severity, const std::string&) {}, "a"});
        CHECK(a.validate().ok());
        CHECK(a.configure() == fw::Result::ok);
        const auto outs = a.remote_outputs();
        CHECK(outs.size() == 2);
        for (const auto& o : outs) {
            if (o.topic == "/fw/a/r/y") CHECK(o.reliability == fw::Reliability::reliable && o.depth == 4);
            if (o.topic == "/fw/a/p/y") CHECK(o.reliability == fw::Reliability::reliable && o.depth == 8);
        }
        fw::Container b(g, {nullptr, [](fw::Severity, const std::string&) {}, "b"});
        CHECK(b.configure() == fw::Result::ok);
        for (const auto& i : b.remote_inputs()) {
            if (i.topic == "/fw/a/r/y") CHECK(i.reliability == fw::Reliability::reliable && i.depth == 4);
        }
    }
    {  // one output to two boxes: one publisher, the strongest QoS of its connections
        fw::GraphSpec g;
        g.box("a");
        g.box("b");
        g.box("c");
        g.add("p", "relay_w", "a").add("s1", "collect_w", "b").add("s2", "collect_w", "c");
        g.connect("p.y", "s1.x").connect("p.y", "s2.x", fw::QosOverride{std::nullopt, 32});
        fw::Container a(g, {nullptr, [](fw::Severity, const std::string&) {}, "a"});
        CHECK(a.configure() == fw::Result::ok);
        const auto outs = a.remote_outputs();
        CHECK(outs.size() == 1 && outs[0].depth == 32 && outs[0].reliability == fw::Reliability::best_effort);
        fw::Container b(g, {nullptr, [](fw::Severity, const std::string&) {}, "b"});
        CHECK(b.configure() == fw::Result::ok);
        CHECK(b.remote_inputs().size() == 1 && b.remote_inputs()[0].depth == 16);  // the receiving queue's depth
    }
    {  // into a latest input: reliable, transient_local, depth 1; a box with both kinds gets two subscriptions
        fw::GraphSpec g;
        g.box("a");
        g.box("b");
        g.add("p", "relay_w", "a")
            .add("q", "relay_stream_w", "a")
            .add("l", "latest_sum_w", "b")
            .add("s", "collect_w", "b");
        g.connect("p.y", "l.fb").connect("p.y", "s.x").connect("q.y", "l.tick");
        fw::Container a(g, {nullptr, [](fw::Severity, const std::string&) {}, "a"});
        CHECK(a.configure() == fw::Result::ok);
        for (const auto& o : a.remote_outputs()) {
            if (o.topic == "/fw/a/p/y")  // the strongest: reliable and transient_local from the latest connection
                CHECK(o.reliability == fw::Reliability::reliable && o.durability == fw::Durability::transient_local &&
                      o.depth == 16);
            if (o.topic == "/fw/a/q/y") CHECK(o.durability == fw::Durability::volatile_);
        }
        fw::Container b(g, {nullptr, [](fw::Severity, const std::string&) {}, "b"});
        CHECK(b.configure() == fw::Result::ok);
        int latest = 0, trig = 0;
        for (const auto& i : b.remote_inputs()) {
            if (i.topic != "/fw/a/p/y") continue;
            if (i.latest) {
                ++latest;
                CHECK(i.reliability == fw::Reliability::reliable && i.durability == fw::Durability::transient_local &&
                      i.depth == 1);
            } else {
                ++trig;
                CHECK(i.reliability == fw::Reliability::best_effort && i.durability == fw::Durability::volatile_ &&
                      i.depth == 16);
            }
        }
        CHECK(latest == 1 && trig == 1);
        // each delivers to its own inputs only
        CHECK(b.activate() == fw::Result::ok);
        std::size_t li = 0, ti = 0;
        const auto ins = b.remote_inputs();
        for (std::size_t k = 0; k < ins.size(); ++k)
            if (ins[k].topic == "/fw/a/p/y") (ins[k].latest ? li : ti) = k;
        got.clear();
        CHECK(b.push_remote(li, {"fw/int32", fw::Time{5}, nullptr, std::make_shared<int>(40)}) ==
              fw::PushResult::accepted);
        CHECK(b.wait_quiescent(1s));
        {
            std::lock_guard<std::mutex> lk(got_mu);
            CHECK(got.empty());  // the latest subscription does not trigger collect
        }
        CHECK(b.push_remote(ti, {"fw/int32", fw::Time{6}, nullptr, std::make_shared<int>(41)}) ==
              fw::PushResult::accepted);
        CHECK(b.wait_quiescent(1s));
        {
            std::lock_guard<std::mutex> lk(got_mu);
            CHECK(got.size() == 1 && got[0].second == 41);
        }
        const auto st = b.stats();
        int latest_stats = 0;
        for (const auto& r : st.remote_in) latest_stats += r.latest ? 1 : 0;
        CHECK(latest_stats == 1);
        b.shutdown();
        // STREAM(n) into a latest input is not weakened by depth 1: a latest input keeps only the last value
        fw::GraphSpec gs;
        gs.box("a");
        gs.box("b");
        gs.add("q", "relay_stream_w", "a").add("p", "relay_w", "b").add("l", "latest_sum_w", "b");
        gs.connect("q.y", "l.fb").connect("p.y", "l.tick");
        CHECK(fw::Container(gs, {nullptr, {}, "a"}).validate().ok());
        // weakening the latest connection to best_effort is a warning
        g.edges[0].qos = fw::QosOverride{fw::Reliability::best_effort, std::nullopt};
        CHECK(has(fw::Container(g, {nullptr, {}, "a"}).validate().warnings,
                  "a best_effort override on a connection into a latest input"));
    }
    {  // weakening STREAM(4) is an error
        fw::GraphSpec g;
        g.box("a");
        g.box("b");
        g.add("r", "relay_stream_w", "a").add("s", "collect_w", "b");
        g.connect("r.y", "s.x", fw::QosOverride{fw::Reliability::best_effort, std::nullopt});
        CHECK(has(fw::Container(g, {nullptr, {}, "a"}).validate().errors, "weakens the output's STREAM(4)"));
        fw::GraphSpec g2 = g;
        g2.edges[0].qos = fw::QosOverride{std::nullopt, 2};
        CHECK(has(fw::Container(g2, {nullptr, {}, "a"}).validate().errors, "needs reliable with depth >= 4"));
    }
}

TEST_CASE(box_load_checks) {
    auto errors = [](const fw::GraphSpec& g, const std::string& box = "a") {
        return fw::Container(g, {nullptr, {}, box}).validate().errors;
    };
    {  // in-process type across boxes
        fw::GraphSpec g;
        g.box("a");
        g.box("b");
        g.add("r", "relay", "a").add("s", "collect", "b").connect("r.y", "s.x");
        CHECK(has(errors(g), "carries the in-process type 'fw/int32' (no .msg form), which cannot cross boxes"));
        CHECK(has(errors(g, "b"), "carries the in-process type"));  // every box reports the same
    }
    {  // a .msg form but no codec: built without ROS 2
        fw::GraphSpec g;
        g.box("a");
        g.box("b");
        g.add("r", "relay_nocodec", "a").add("s", "collect_w", "b").connect("r.y", "s.x");
        CHECK(has(errors(g), "block type 'relay_nocodec' was built without ROS 2"));
    }
    {  // call connections stay within a box
        fw::GraphSpec g;
        g.box("a");
        g.box("b");
        g.add("c", "Caller", "a").add("p", "Provider", "b").connect("c.svc", "p.svc");
        CHECK(has(errors(g), "call connection 'c.svc -> p.svc' crosses boxes"));
    }
    {  // names
        fw::GraphSpec g;
        g.box("my-box");
        g.add("my block", "relay", "my-box").add("b2", "bad_name", "my-box");
        auto e = errors(g, "my-box");
        CHECK(has(e, "box name 'my-box' is not a valid ROS name segment"));
        CHECK(has(e, "block name 'my block' is not a valid ROS name segment"));
        CHECK(has(e, "port name 'in-x' is not a valid ROS name segment"));
    }
    {  // boxes
        fw::GraphSpec g;
        g.box("a");
        g.box("b");
        g.add("r", "relay", "a").add("s", "collect", "x").add("t", "collect");
        auto e = errors(g);
        CHECK(has(e, "block 's' is in box 'x', which is not declared"));
        CHECK(has(
            e, "block 't' is in box 'box', which is not declared (a block without a box is in the default box 'box')"));
        CHECK(has(fw::Container(g).validate().errors, "the graph has 2 boxes; choose the one this container runs"));
        CHECK(has(errors(g, "zzz"), "box 'zzz' is not declared in the graph"));
    }
    {  // a QoS override inside a box has no effect
        fw::GraphSpec g;
        g.add("r", "relay").add("s", "collect").connect("r.y", "s.x", fw::QosOverride{fw::Reliability::reliable, {}});
        CHECK(has(fw::Container(g).validate().warnings, "a QoS override applies to cross-box connections only"));
    }
}

// The profile decides the transport of connections without a link; one output can have both
TEST_CASE(cross_box_link) {
    const auto quiet = [](fw::Severity, const std::string&) {};
    auto graph = [](fw::Profile profile) {
        fw::GraphSpec g;
        g.profile = profile;
        g.box("a");
        g.box("b");
        g.box("c");
        g.add("p", "relay_w", "a").add("s", "collect_w", "b").add("l", "latest_sum_w", "b").add("q", "relay_w", "a");
        g.add("t", "collect_w", "c");
        g.connect("p.y", "s.x").connect("p.y", "l.fb").connect("q.y", "l.tick").connect("q.y", "t.x");
        g.edges.back().link = fw::Link::ros;  // q.y -> t.x stays on DDS in either profile
        return g;
    };
    for (const auto profile : {fw::Profile::dev, fw::Profile::prod}) {
        const bool prod = profile == fw::Profile::prod;
        const auto g = graph(profile);
        fw::Container a(g, {nullptr, quiet, "a"});
        CHECK(a.validate().ok());
        CHECK(a.configure() == fw::Result::ok);
        for (const auto& o : a.remote_outputs()) {
            if (o.topic == "/fw/a/p/y") {  // to b twice: a trigger input and a latest one, two readers
                CHECK(o.over_ros == !prod);
                CHECK(prod ? (o.shm_readers == std::vector<std::string>{"b#stream", "b#latest"})
                           : o.shm_readers.empty());
            }
            if (o.topic == "/fw/a/q/y") {  // to b (the profile's) and to c (link: ros)
                CHECK(o.over_ros);
                CHECK(prod ? (o.shm_readers == std::vector<std::string>{"b#stream"}) : o.shm_readers.empty());
            }
        }
        fw::Container b(g, {nullptr, quiet, "b"});
        CHECK(b.configure() == fw::Result::ok);
        CHECK(b.remote_inputs().size() == 3);
        for (const auto& i : b.remote_inputs()) CHECK(i.link == (prod ? fw::Link::shm : fw::Link::ros));
        fw::Container c(g, {nullptr, quiet, "c"});
        CHECK(c.configure() == fw::Result::ok);
        CHECK(c.remote_inputs().size() == 1 && c.remote_inputs()[0].link == fw::Link::ros);
    }
    // A link inside a box, and two links for one subscription, are load errors
    auto two_boxes = [] {
        fw::GraphSpec g;
        g.box("a");
        g.box("b");
        g.add("p", "relay_w", "a").add("r", "relay_w", "a").add("s1", "collect_w", "b").add("s2", "collect_w", "b");
        g.connect("p.y", "r.x").connect("p.y", "s1.x").connect("p.y", "s2.x");
        return g;
    };
    {
        auto g = two_boxes();
        g.edges[0].link = fw::Link::shm;
        CHECK(has(fw::Container(g, {nullptr, {}, "a"}).validate().errors,
                  "link applies to connections between boxes; this one is inside box 'a'"));
    }
    {
        auto g = two_boxes();
        g.edges[2].link = fw::Link::ros;  // s1.x has none: one subscription of box b, two ways to travel
        CHECK(has(fw::Container(g, {nullptr, {}, "a"}).validate().errors,
                  "through one subscription, so they travel alike"));
        g.edges[1].link = fw::Link::ros;
        CHECK(fw::Container(g, {nullptr, {}, "a"}).validate().ok());
    }
}

int main() { return fwtest::run_all(); }
