// Devices and actuators: registration; an actuator's SAFE_STOP at each of its points (deactivate, a handler that
// threw, watchdog, emergency, EOS, a restart) and the stop values it sends its device; the watchdog and its graph
// override, the emergency latch; a device's writes (at once, on the writer's thread), reads (at its period outside a
// group; one that finds a write running waits for it), a write that throws, and that a device is not opened during a
// job or a replay unless actuate: true; statistics and the load-time checks.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

#include "check.hpp"
#include "fw/fw.hpp"
#include "fw/param_file.hpp"

using namespace std::chrono_literals;

namespace {
struct Hold {  // a service
    struct Request {
        int id = 0;
    };
    struct Response {
        std::string why;
    };
};
}  // namespace
FW_REGISTER_TYPE(Hold::Request, "test_device/HoldRequest")
FW_REGISTER_TYPE(Hold::Response, "test_device/HoldResponse")

namespace {

// What happened, in order: "cmd:<v>", "stop:<reason>", "write:<v>", "deactivate", "open", "close", ...
std::mutex mu;
std::vector<std::string> events;
std::atomic<bool> stop_throws{false};
std::atomic<int> write_throws_on{-100};  // the device throws when it is sent this value
std::atomic<int> reads{0};
std::atomic<std::int64_t> write_stamp{-1};  // the stamp of the device's last write

void note(std::string e) {
    std::lock_guard<std::mutex> lk(mu);
    events.push_back(std::move(e));
}
std::vector<std::string> taken() {
    std::lock_guard<std::mutex> lk(mu);
    return events;
}
int count(const std::string& e) {
    const auto v = taken();
    return static_cast<int>(std::count(v.begin(), v.end(), e));
}
void reset() {
    std::lock_guard<std::mutex> lk(mu);
    events.clear();
    stop_throws = false;
    write_throws_on = -100;
    reads = 0;
    write_stamp = -1;
}

// An actuator: cmd -1 throws, -2 reports error; estop true stops; it sends the command to its device, 0 to stop
struct Wheels {
    void on_cmd(fw::Context& ctx, const int& v, fw::Optional<int>& out) {
        if (v == -1) throw std::runtime_error("motor fault");
        if (v == -2) ctx.report(fw::Health::error, "driver chip error");
        note("cmd:" + std::to_string(v));
        out = v;
    }
    bool on_estop(const bool& e) { return e; }
    void safe_stop(fw::StopReason why, fw::Optional<int>& out) {
        note(std::string("stop:") + fw::to_string(why));
        if (stop_throws) throw std::runtime_error("brake does not answer");
        out = 0;
    }
    void on_deactivate() { note("deactivate"); }
};

// A device that only writes
struct Sink {
    void open() { note("open"); }
    void close() { note("close"); }
    void write(const fw::Msg<int>& m) {
        const int v = *m;
        if (v == write_throws_on) throw std::runtime_error("bus timeout");
        write_stamp = m.stamp().ns;
        note("write:" + std::to_string(v));
    }
};

// A device that reads (at its PERIOD outside a group) and writes
struct Motor {
    int speed = 0;
    void read(fw::ReadContext& ctx) {
        ++reads;
        ctx.emit("speed", speed, ctx.now());
    }
    void write(const int& v) { speed = v; }
};

// Collects what a device read
struct Watch {
    void operator()(const int& v) { note("speed:" + std::to_string(v)); }
};

// The single-handler form: operator() with a latest limit it may read, SAFE_STOP taking it as fw::Optional; it writes
// no device
struct Lamp {
    void operator()(const int& v, const int& limit) { note("lamp:" + std::to_string(std::min(v, limit))); }
    void safe_stop(fw::StopReason why, fw::Optional<const int&> limit) {
        note(std::string("lamp_stop:") + fw::to_string(why) + (limit ? ":" + std::to_string(*limit) : ""));
    }
};

// Parameters as an algorithm takes them: a latest input of a FW_PARAMS type
struct Limits {
    double max_speed = 0;
    std::string brake;
};
struct Limited {
    void on_cmd(const int& v, const Limits& l, fw::Optional<int>& out) {
        out = std::min(v, static_cast<int>(l.max_speed));
        note("limited:" + std::to_string(*out));
    }
    void safe_stop(fw::StopReason, fw::Optional<const Limits&> l, fw::Optional<int>& out) {
        note("limited_stop:" + (l ? l->brake : std::string("none")));
        out = 0;
    }
};

// Two outputs; its SAFE_STOP emits only the first
struct Half {
    void on_cmd(const int& v, fw::Optional<int>& a, fw::Optional<int>& b) {
        a = v;
        b = v;
    }
    void safe_stop(fw::StopReason, fw::Optional<int>& a) { a = 0; }
};

// An actuator that answers its open request when it stops, and a caller of it
struct Gripper {
    std::optional<fw::Responder<Hold>> kept;
    void on_cmd(fw::Context& ctx, const int&) { ctx.report(fw::Health::error, "driver chip error"); }
    void on_hold(const Hold::Request&, fw::Responder<Hold> r) {
        kept.emplace(std::move(r));
        note("held");
    }
    void safe_stop(fw::StopReason why) {
        if (kept && *kept) kept->reply({std::string("stopped:") + fw::to_string(why)});
    }
};
struct Holder {
    void on_go(fw::Context& ctx, const int& id) { ctx.call("hold", Hold::Request{id}); }
    void on_reply(const fw::Reply<Hold>& r) {
        note("reply:" + (r.ok() ? r.response().why : std::string(fw::to_string(r.status()))));
    }
};

std::atomic<int> to_send{0};
void counter(fw::DriverContext& ctx) {  // sends to_send values, then ends
    for (int i = 0; i < to_send && ctx.ok(); ++i) ctx.emit("out", i + 1, fw::Time{i + 1});
    if (ctx.ok()) ctx.eos();
}

}  // namespace

FW_REGISTER_ALGORITHM_CLASS(Wheels, OUTPUTS(("out", int)),
                            ON(("cmd", int, trigger, QUEUE(16, drop_oldest)), &Wheels::on_cmd, EMITS("out")),
                            ON_EMERGENCY(("estop", bool, trigger), &Wheels::on_estop),
                            SAFE_STOP(&Wheels::safe_stop, EMITS("out")), WATCHDOG("cmd", 80ms),
                            ON_DEACTIVATE(&Wheels::on_deactivate));
FW_REGISTER_DEVICE(Sink, ON(("cmd", int, trigger), &Sink::write), ON_CONFIGURE(&Sink::open), ON_CLEANUP(&Sink::close));
FW_REGISTER_DEVICE(Motor, OUTPUTS(("speed", int)), ON_READ(&Motor::read), ON(("cmd", int, trigger), &Motor::write),
                   PERIOD(10ms));
FW_REGISTER_ALGORITHM_CLASS(Watch, INPUTS(("v", int, trigger, QUEUE(64, drop_oldest))));
FW_REGISTER_ALGORITHM_CLASS(Lamp, INPUTS(("v", int, trigger), ("limit", int, latest)),
                            SAFE_STOP(&Lamp::safe_stop, USES("limit")));
FW_REGISTER_ALGORITHM_CLASS(Gripper, ON(("cmd", int, trigger), &Gripper::on_cmd),
                            SERVES(("hold", Hold), &Gripper::on_hold), SAFE_STOP(&Gripper::safe_stop));
FW_REGISTER_ALGORITHM_CLASS(Holder, ON(("go", int, trigger), &Holder::on_go, USES("hold")),
                            CALLS(("hold", Hold, TIMEOUT(2s)), &Holder::on_reply));
FW_REGISTER_DRIVER(counter, OUTPUTS(("out", int)));
FW_PARAMS(Limits, FIELD(max_speed), FIELD(brake, DEFAULT("hold")))
FW_REGISTER_ALGORITHM_CLASS(Limited, INPUTS(("limits", Limits, latest)), OUTPUTS(("out", int)),
                            ON(("cmd", int, trigger, QUEUE(8, drop_oldest)), &Limited::on_cmd, USES("limits"),
                               EMITS("out")),
                            SAFE_STOP(&Limited::safe_stop, USES("limits"), EMITS("out")));
FW_REGISTER_ALGORITHM_CLASS(Half, OUTPUTS(("a", int), ("b", int)),
                            ON(("cmd", int, trigger), &Half::on_cmd, EMITS("a", "b")),
                            SAFE_STOP(&Half::safe_stop, EMITS("a")));

namespace {

bool wait_until(const std::function<bool()>& pred, std::chrono::milliseconds timeout = 3000ms) {
    const auto end = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < end) {
        if (pred()) return true;
        std::this_thread::sleep_for(2ms);
    }
    return pred();
}

// w (Wheels) -> m (Sink)
fw::GraphSpec wheels_graph() {
    fw::GraphSpec g;
    g.add("w", "Wheels").add("m", "Sink").connect("w.out", "m.cmd");
    return g;
}

const fw::ActuatorStats* act(const fw::BoxStats& s, const std::string& block) {
    for (const auto& e : s.actuators)
        if (e.block == block) return &e;
    return nullptr;
}
const fw::DeviceStats* dev(const fw::BoxStats& s, const std::string& block) {
    for (const auto& d : s.devices)
        if (d.block == block) return &d;
    return nullptr;
}

std::string actuator(fw::Container& c, const std::string& block) {
    const auto s = c.stats();
    for (const auto& h : s.health)
        if (h.block == block)
            for (const auto& e : h.sources)
                if (e.source == fw::HealthSource::actuator)
                    return std::string(fw::to_string(e.health)) + ": " + e.message;
    return "ok";
}

void cmd(fw::Container& c, int v) { c.push("w.cmd", fw::make_msg(v, fw::Time{1})); }

bool has(const std::vector<std::string>& v, const std::string& part) {
    for (const auto& s : v)
        if (s.find(part) != std::string::npos) return true;
    std::printf("  missing: %s\n", part.c_str());
    for (const auto& s : v) std::printf("    have: %s\n", s.c_str());
    return false;
}

}  // namespace

TEST_CASE(registration) {
    const auto* d = fw::Registry::instance().find("Wheels");
    CHECK(d && d->kind == fw::BlockKind::algorithm);
    if (!d) return;
    CHECK(d->outputs.size() == 1);
    CHECK(d->inputs.size() == 2 && d->inputs[0].name == "cmd" && d->inputs[1].name == "estop");
    CHECK(d->inputs[0].watchdog && *d->inputs[0].watchdog == fw::Duration(80ms));
    CHECK(!d->inputs[1].watchdog);
    const auto stop = d->safe_stop_handler();
    CHECK(stop && d->handlers[*stop].emits == std::vector<std::size_t>{0});
    int emergency = 0;
    for (const auto& h : d->handlers) emergency += h.emergency;
    CHECK(emergency == 1);
    const auto* l = fw::Registry::instance().find("Lamp");
    CHECK(l && l->kind == fw::BlockKind::algorithm && l->handlers.size() == 2);
    if (l) {
        const auto& ss = l->handlers[1];
        CHECK(ss.kind == fw::HandlerKind::safe_stop && ss.uses.size() == 1 && ss.uses[0].optional);
    }
    const auto* m = fw::Registry::instance().find("Motor");
    CHECK(m && m->kind == fw::BlockKind::device && m->device_reads());
    if (m) {
        CHECK(m->handlers[0].kind == fw::HandlerKind::period && m->handlers[0].period &&
              m->handlers[0].period->period == fw::Duration(10ms));
        CHECK(m->outputs.size() == 1 && m->inputs.size() == 1 && m->inputs[0].trigger == fw::Trigger::trigger);
    }
    const auto* s = fw::Registry::instance().find("Sink");
    CHECK(s && s->kind == fw::BlockKind::device && !s->device_reads());
}

TEST_CASE(commands_and_stop_values_reach_the_device) {
    reset();
    fw::Container c(wheels_graph(), {nullptr, {}});
    CHECK(c.validate().ok());
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    CHECK(count("open") == 1);
    cmd(c, 1);
    CHECK(wait_until([] { return count("write:1") == 1; }));
    CHECK(c.deactivate() == fw::Result::ok);
    // the write runs on the actuator's thread when it sends, before its next step; SAFE_STOP's before ON_DEACTIVATE
    const auto e = taken();
    CHECK(e == (std::vector<std::string>{"open", "cmd:1", "write:1", "stop:deactivate", "write:0", "deactivate"}));
    CHECK(act(c.stats(), "w") &&
          act(c.stats(), "w")->safe_stops[static_cast<std::size_t>(fw::StopReason::deactivate)] == 1);
    CHECK(dev(c.stats(), "m") && dev(c.stats(), "m")->writes == 2 && dev(c.stats(), "m")->drives);
    // A box that never got a command stops all the same: SAFE_STOP is safe to call at any time
    reset();
    CHECK(c.activate() == fw::Result::ok && c.deactivate() == fw::Result::ok);
    CHECK(count("stop:deactivate") == 1 && count("write:0") == 1);
    c.shutdown();
    CHECK(count("close") == 1);
}

TEST_CASE(watchdog_stops_and_the_next_command_resumes) {
    reset();
    fw::Container c(wheels_graph(), {nullptr, {}});
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    std::this_thread::sleep_for(200ms);  // no command yet: not armed
    CHECK(count("stop:watchdog") == 0);
    cmd(c, 1);
    CHECK(wait_until([] { return count("stop:watchdog") == 1 && count("write:0") == 1; }));
    CHECK(actuator(c, "w").find("degraded: no command on 'cmd' for more than 80.0 ms") == 0);
    std::this_thread::sleep_for(200ms);  // stopped: once
    CHECK(count("stop:watchdog") == 1);
    cmd(c, 2);
    CHECK(wait_until([] { return count("write:2") == 1; }));
    CHECK(wait_until([&] { return actuator(c, "w") == "ok"; }));
    CHECK(wait_until([] { return count("stop:watchdog") == 2; }));  // and again
    CHECK(act(c.stats(), "w")->watchdog_trips == 2);
    CHECK(c.deactivate() == fw::Result::ok);
    CHECK(count("stop:deactivate") == 0);  // it had stopped already
    c.shutdown();
}

// A ROS clock the test moves (real time does not): the timer, which wakes on real time when a command's watchdog runs
// out, does not see a jump until long after it
class StepClock final : public fw::Clock {
public:
    fw::Time now() const override { return fw::Time{t.load()}; }
    std::atomic<std::int64_t> t{1'000'000'000};
};

// A command after a gap the timer has not checked yet (the whole process was paused, and this command came first)
// trips the watchdog as the timer would have: SAFE_STOP and its stop value first, then the command
TEST_CASE(a_command_after_a_gap_the_timer_missed_trips_the_watchdog_first) {
    reset();
    auto clock = std::make_shared<StepClock>();
    auto g = wheels_graph();
    g.block("w").watchdog["cmd"] = fw::Duration(500ms);  // the timer looks 500 ms of real time after a command
    fw::Container c(g, fw::Container::Options{clock, {}});
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    cmd(c, 1);
    CHECK(wait_until([] { return count("write:1") == 1; }));
    clock->t += std::chrono::nanoseconds(600ms).count();  // 600 ms on the ROS clock, at once
    cmd(c, 2);
    CHECK(wait_until([] { return count("write:2") == 1; }));
    const auto e = taken();
    const auto at = [&](const std::string& s) { return std::find(e.begin(), e.end(), s) - e.begin(); };
    CHECK(count("stop:watchdog") == 1 && at("stop:watchdog") < at("write:0") && at("write:0") < at("write:2"));
    CHECK(act(c.stats(), "w")->watchdog_trips == 1);
    CHECK(wait_until([&] { return actuator(c, "w") == "ok"; }));  // the command after it recovered it
    clock->t += std::chrono::nanoseconds(100ms).count();          // within the watchdog: nothing
    cmd(c, 3);
    CHECK(wait_until([] { return count("write:3") == 1; }));
    CHECK(count("stop:watchdog") == 1 && act(c.stats(), "w")->watchdog_trips == 1);
    CHECK(c.deactivate() == fw::Result::ok);
    c.shutdown();
}

// The stop value is stamped with the ROS time, but not before the last command the actuator handled since activate:
// in lockstep the clock can be a step behind the data, and what the actuator sends would go back in time
// (docs/plans/issues/2026-12-21-isaac-s7-last-command-unread.md). A new activate starts over.
TEST_CASE(the_stop_value_is_not_stamped_before_the_last_command) {
    reset();
    auto clock = std::make_shared<StepClock>();
    auto g = wheels_graph();
    g.block("w").watchdog["cmd"] = fw::Duration::zero();
    fw::Container c(g, fw::Container::Options{clock, {}});
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    const std::int64_t ahead = clock->t.load() + 2'000'000;  // the data is a step ahead of the clock
    c.push("w.cmd", fw::make_msg(5, fw::Time{ahead}));
    CHECK(wait_until([] { return count("write:5") == 1; }));
    CHECK(write_stamp.load() == ahead);
    CHECK(c.deactivate() == fw::Result::ok);
    CHECK(count("stop:deactivate") == 1 && count("write:0") == 1);
    CHECK(write_stamp.load() == ahead);  // not the clock's, which is behind it
    clock->t = 500'000'000;              // the world started over
    CHECK(c.activate() == fw::Result::ok);
    CHECK(c.deactivate() == fw::Result::ok);
    CHECK(count("stop:deactivate") == 2 && count("write:0") == 2);
    CHECK(write_stamp.load() == 500'000'000);  // the old epoch's command does not count
    c.shutdown();
}

TEST_CASE(graph_overrides_the_watchdog) {
    reset();
    auto g = wheels_graph();
    g.block("w").watchdog["cmd"] = fw::Duration::zero();  // off
    fw::Container c(g, {nullptr, {}});
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    cmd(c, 1);
    std::this_thread::sleep_for(250ms);
    CHECK(count("stop:watchdog") == 0);
    c.shutdown();
    reset();
    auto g2 = wheels_graph();
    g2.block("w").watchdog["cmd"] = fw::Duration(30ms);
    fw::Container c2(g2, {nullptr, {}});
    CHECK(c2.configure() == fw::Result::ok && c2.activate() == fw::Result::ok);
    cmd(c2, 1);
    CHECK(wait_until([] { return count("stop:watchdog") == 1; }));
    CHECK(actuator(c2, "w").find("for more than 30.0 ms") != std::string::npos);
    c2.shutdown();
}

TEST_CASE(emergency_latches_until_activate) {
    reset();
    auto g = wheels_graph();
    g.block("w").watchdog["cmd"] = fw::Duration::zero();
    fw::Container c(g, {nullptr, {}});
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    cmd(c, 1);
    CHECK(wait_until([] { return count("cmd:1") == 1; }));
    c.push("w.estop", fw::make_msg(false, fw::Time{1}));  // not an emergency
    cmd(c, 2);
    CHECK(wait_until([] { return count("cmd:2") == 1; }));
    c.push("w.estop", fw::make_msg(true, fw::Time{1}));
    CHECK(wait_until([] { return count("stop:emergency") == 1 && count("write:0") == 1; }));
    CHECK(actuator(c, "w").find("error: emergency stop on 'estop'") == 0);
    cmd(c, 3);
    c.push("w.estop", fw::make_msg(true, fw::Time{1}));
    CHECK(wait_until([&] { return act(c.stats(), "w")->latched_commands == 1; }));
    std::this_thread::sleep_for(50ms);
    CHECK(count("cmd:3") == 0 && count("write:3") == 0 && count("stop:emergency") == 1);
    CHECK(act(c.stats(), "w")->latched);
    CHECK(c.deactivate() == fw::Result::ok);
    CHECK(count("stop:deactivate") == 0);   // stopped already
    CHECK(c.activate() == fw::Result::ok);  // the latch ends here
    CHECK(actuator(c, "w") == "ok" && !act(c.stats(), "w")->latched);
    cmd(c, 4);
    CHECK(wait_until([] { return count("write:4") == 1; }));
    c.shutdown();
    CHECK(count("stop:deactivate") == 1);
}

TEST_CASE(a_command_that_throws_stops_it) {
    reset();
    auto g = wheels_graph();
    g.block("w").watchdog["cmd"] = fw::Duration::zero();
    fw::Container c(g, {nullptr, {}});
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    cmd(c, 1);
    cmd(c, -1);
    CHECK(wait_until([] { return count("stop:error") == 1; }));
    cmd(c, 2);  // the next command drives again
    CHECK(wait_until([] { return count("write:2") == 1; }));
    const auto e = taken();
    CHECK(e == (std::vector<std::string>{"open", "cmd:1", "write:1", "stop:error", "write:0", "cmd:2", "write:2"}));
    c.shutdown();
    CHECK(count("stop:deactivate") == 1);
}

TEST_CASE(restart_stops_the_old_instance_first) {
    reset();
    auto g = wheels_graph();
    g.block("w").watchdog["cmd"] = fw::Duration::zero();
    g.block("w").on_error = fw::OnError::restart;
    g.block("w").restart_backoff = 20ms;
    fw::Container c(g, {nullptr, {}});
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    cmd(c, -2);  // reports error: rebuilt
    CHECK(wait_until([&] {
        for (const auto& h : c.stats().health)
            if (h.block == "w" && h.restarts == 1) return true;
        return false;
    }));
    const auto e = taken();
    CHECK(e.size() >= 6 && e[1] == "cmd:-2" && e[2] == "write:-2" && e[3] == "stop:error" && e[4] == "write:0" &&
          e[5] == "deactivate");
    c.shutdown();
}

// What SAFE_STOP answers is sent, also when it runs outside the scheduler (a restart, deactivate)
TEST_CASE(a_reply_made_in_safe_stop_reaches_the_caller) {
    reset();
    fw::GraphSpec g;
    g.add("gripper", "Gripper").add("holder", "Holder").connect("holder.hold", "gripper.hold");
    g.block("gripper").on_error = fw::OnError::restart;
    g.block("gripper").restart_backoff = 20ms;
    fw::Container c(g, {nullptr, {}});
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    c.push("holder.go", fw::make_msg(1, fw::Time{1}));
    CHECK(wait_until([] { return count("held") == 1; }));
    c.push("gripper.cmd", fw::make_msg(1, fw::Time{2}));  // reports error: stopped, rebuilt
    CHECK(wait_until([] { return count("reply:stopped:error") == 1; }));
    c.shutdown();
    CHECK(count("reply:timeout") == 0 && count("reply:abandoned") == 0);
}

TEST_CASE(eos_calls_safe_stop) {
    reset();
    to_send = 3;
    fw::GraphSpec g;
    g.add("d", "counter").add("l", "Lamp").connect("d.out", "l.v");
    fw::Container c(g, {nullptr, {}});
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    CHECK(wait_until([&] { return c.eos_done(); }));
    // limit never came: the commands wait for it, and are discarded at the end; SAFE_STOP runs without it
    CHECK(count("lamp_stop:eos") == 1);
    c.shutdown();
    CHECK(count("lamp_stop:eos") == 1 && count("lamp_stop:deactivate") == 0);
}

TEST_CASE(a_write_that_throws_stops_the_actuator) {
    reset();
    auto g = wheels_graph();
    g.block("w").watchdog["cmd"] = fw::Duration::zero();
    fw::Container c(g, {nullptr, {}});
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    write_throws_on = 5;
    cmd(c, 5);
    CHECK(wait_until([] { return count("stop:error") == 1 && count("write:0") == 1; }));
    CHECK(dev(c.stats(), "m")->write_errors == 1);
    // the stop value itself cannot be written: the hardware may not have stopped
    write_throws_on = 0;
    cmd(c, 6);
    CHECK(wait_until([] { return count("write:6") == 1; }));
    c.push("w.estop", fw::make_msg(true, fw::Time{1}));
    CHECK(wait_until([&] {
        return actuator(c, "w").find("error: device 'm' could not write its stop value ('cmd' threw: bus timeout)") ==
               0;
    }));
    c.shutdown();
}

TEST_CASE(a_safe_stop_that_throws_is_an_error) {
    reset();
    stop_throws = true;
    fw::Container c(wheels_graph(), {nullptr, {}});
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    cmd(c, 1);
    CHECK(wait_until([] { return count("stop:watchdog") == 1; }));
    CHECK(wait_until(
        [&] { return actuator(c, "w").find("error: SAFE_STOP (watchdog) threw: brake does not answer") == 0; }));
    CHECK(count("write:0") == 0);
    c.shutdown();
}

TEST_CASE(a_device_reads_at_its_period) {
    reset();
    fw::GraphSpec g;
    g.add("m", "Motor").add("watch", "Watch").connect("m.speed", "watch.v");
    fw::Container c(g, {nullptr, {}});
    CHECK(c.validate().ok());
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    CHECK(wait_until([] { return count("speed:0") >= 5; }));
    c.push("m.cmd", fw::make_msg(7, fw::Time{1}));  // written at once: the next read has it
    CHECK(wait_until([] { return count("speed:7") >= 1; }));
    CHECK(dev(c.stats(), "m")->reads >= 6 && dev(c.stats(), "m")->writes == 1);
    c.shutdown();
    // the graph's period: instead of its PERIOD
    reset();
    auto g2 = g;
    g2.block("m").period = fw::Duration(50ms);
    fw::Container c2(g2, {nullptr, {}});
    CHECK(c2.configure() == fw::Result::ok && c2.activate() == fw::Result::ok);
    std::this_thread::sleep_for(300ms);
    CHECK(reads >= 3 && reads <= 9);
    c2.shutdown();
}

TEST_CASE(a_read_waits_for_a_write_that_ends) {
    // The device is read on its own thread (an implicit group's) while this thread writes to it again and again: a
    // read that finds a write running waits for it, also when the write ends just after the read was refused
    // (docs/plans/issues/2026-12-19-group-read-lost-to-a-write.md). A read given up is merged into the next period's:
    // a coalesced tick. The writes are this close together so that one often ends just then
    reset();
    fw::GraphSpec g;
    g.add("m", "Motor");
    g.block("m").period = fw::Duration(1ms);
    fw::Container c(g, {nullptr, {}});
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    const auto end = std::chrono::steady_clock::now() + 2s;
    for (std::int64_t v = 1; std::chrono::steady_clock::now() < end; ++v) {
        c.push("m.cmd", fw::make_msg(static_cast<int>(v % 1000), fw::Time{v}));
        const auto t = std::chrono::steady_clock::now() + 2us;
        while (std::chrono::steady_clock::now() < t) {}
    }
    std::uint64_t coalesced = 0;
    for (const auto& h : c.stats().handlers)
        if (h.block == "m") coalesced += h.coalesced_ticks;
    std::printf("  %d reads, %llu coalesced\n", reads.load(), static_cast<unsigned long long>(coalesced));
    CHECK(reads >= 100);
    CHECK(coalesced == 0);
    c.shutdown();
}

TEST_CASE(a_device_is_not_opened_in_a_job) {
    reset();
    auto g = wheels_graph();
    g.mode = fw::Mode::job;
    std::vector<std::string> logs;
    std::mutex lmu;
    fw::Container c(g, {nullptr, [&](fw::Severity, const std::string& m) {
                            std::lock_guard<std::mutex> lk(lmu);
                            logs.push_back(m);
                        }});
    CHECK(has(c.validate().notes, "device 'm' is not opened: the graph is a job"));
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    cmd(c, 1);
    CHECK(wait_until([&] { return dev(c.stats(), "m")->suppressed == 1; }));
    CHECK(count("cmd:1") == 1);  // the actuator runs: what it would send is counted, and taps see it
    CHECK(!dev(c.stats(), "m")->drives);
    c.shutdown();
    CHECK(count("open") == 0 && count("close") == 0 && count("write:1") == 0 && count("write:0") == 0);
    {
        std::lock_guard<std::mutex> lk(lmu);
        CHECK(has(logs, "device 'm' is not opened: the graph is a job"));
    }
    reset();
    auto g2 = wheels_graph();
    g2.mode = fw::Mode::job;
    g2.block("m").actuate = true;
    fw::Container c2(g2, {nullptr, {}});
    CHECK(c2.validate().notes.empty());
    CHECK(c2.configure() == fw::Result::ok && c2.activate() == fw::Result::ok);
    cmd(c2, 1);
    CHECK(wait_until([] { return count("write:1") == 1; }));
    CHECK(dev(c2.stats(), "m")->drives);
    c2.shutdown();
    // A device that reads and is not opened has nothing to read: it ends, so the job can
    reset();
    fw::GraphSpec g3;
    g3.mode = fw::Mode::job;
    g3.add("m", "Motor").add("watch", "Watch").connect("m.speed", "watch.v");
    fw::Container c3(g3, {nullptr, {}});
    CHECK(c3.configure() == fw::Result::ok && c3.activate() == fw::Result::ok);
    CHECK(wait_until([&] { return c3.eos_done(); }));
    CHECK(reads == 0);
    c3.shutdown();
}

TEST_CASE(parameters_reach_the_commands_and_safe_stop) {
    reset();
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / ("fw_device_" + std::to_string(::getpid()));
    fs::remove_all(root);
    fs::create_directories(root / "config");
    std::ofstream(root / "config" / "limits.yaml") << "max_speed: 5\n";
    fw::GraphSpec g;
    g.root = root.string();
    g.add("w", "Limited").add("m", "Sink").connect("config://limits.yaml", "w.limits").connect("w.out", "m.cmd");
    fw::Container c(g, {nullptr, {}});
    CHECK(c.validate().ok());
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    c.push("w.cmd", fw::make_msg(9, fw::Time{1}));
    CHECK(wait_until([] { return count("write:5") == 1; }));
    std::ofstream(root / "config" / "limits.yaml") << "max_speed: 3\nbrake: release\n";  // hot reload
    CHECK(wait_until([&] {
        c.push("w.cmd", fw::make_msg(9, fw::Time{1}));
        std::this_thread::sleep_for(20ms);
        return count("write:3") >= 1;
    }));
    c.shutdown();
    CHECK(count("limited_stop:release") == 1);  // SAFE_STOP(deactivate) read them too
    fs::remove_all(root);
}

TEST_CASE(load_checks) {
    auto errors = [](const fw::GraphSpec& g) { return fw::Container(g, {nullptr, {}}).validate().errors; };
    {
        auto g = wheels_graph();
        g.block("w").watchdog["estop"] = 10ms;
        g.block("w").watchdog["nope"] = 10ms;
        g.block("w").watchdog["cmd"] = fw::Duration(-1);
        const auto e = errors(g);
        CHECK(has(e, "block 'w': watchdog on 'estop', which is not a command port of 'Wheels'"));
        CHECK(has(e, "block 'w': watchdog on 'nope', which is not a command port"));
        CHECK(has(e, "block 'w': watchdog on 'cmd' is negative (0: no watchdog)"));
    }
    {
        fw::GraphSpec g;
        g.add("d", "counter");
        g.block("d").watchdog["out"] = 10ms;
        g.block("d").actuate = true;
        g.block("d").period = 10ms;
        const auto e = errors(g);
        CHECK(has(e, "block 'd': watchdog applies to actuators"));
        CHECK(has(e, "block 'd': actuate applies to devices"));
        CHECK(has(e, "block 'd': period applies to devices that read"));
    }
    {
        auto g = wheels_graph();
        g.block("m").kind = "algorithm";
        CHECK(has(errors(g), "block 'm': 'Sink' is a device; write 'device: Sink'"));
    }
    {  // only an actuator writes a device
        fw::GraphSpec g;
        g.add("d", "counter").add("m", "Sink").connect("d.out", "m.cmd");
        CHECK(has(errors(g),
                  "connection 'd.out -> m.cmd': only an actuator writes a device: 'd' (counter) has no SAFE_STOP"));
    }
    {  // ... from an output its SAFE_STOP sends
        fw::GraphSpec g;
        g.add("h", "Half").add("m", "Sink").add("m2", "Sink").connect("h.a", "m.cmd").connect("h.b", "m2.cmd");
        const auto e = errors(g);
        CHECK(has(
            e, "connection 'h.b -> m2.cmd': 'Half' writes device 'm2' from 'b', but its SAFE_STOP does not EMITS it"));
        CHECK(std::none_of(e.begin(), e.end(),
                           [](const std::string& s) { return s.find("'h.a -> m.cmd'") != std::string::npos; }));
    }
    {  // ... from the device's own box
        fw::GraphSpec g;
        g.box("a");
        g.box("b");
        g.add("w", "Wheels", "a").add("m", "Sink", "b").connect("w.out", "m.cmd");
        fw::Container::Options o;
        o.box = "a";
        CHECK(has(fw::Container(g, o).validate().errors,
                  "connection 'w.out -> m.cmd': device 'm' is written from box 'a'"));
    }
    {  // a device that reads, outside a group, needs to know how often
        fw::GraphSpec g;
        g.add("m", "Sink");
        CHECK(errors(g).empty());
    }
}

int main() {
    fw::register_config_source();  // config:// for the parameters test; the graphs here are built in code
    return fwtest::run_all();
}
