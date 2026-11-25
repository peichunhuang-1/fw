// Effectors (§4.7): registration, SAFE_STOP at each of its points (deactivate, a handler that threw, watchdog,
// emergency, EOS, a restart), the watchdog and its graph override, the emergency latch, no driving during a job or a
// replay unless actuate: true, a SAFE_STOP that throws, statistics and the load-time checks.

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <unistd.h>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "check.hpp"
#include "fw/fw.hpp"
#include "fw/param_file.hpp"

using namespace std::chrono_literals;

namespace {

struct Bus {
    std::vector<std::string> writes;  // what reached the "hardware", in order
};

// What happened, in order: "cmd:<v>", "stop:<reason>", "deactivate"
std::mutex mu;
std::vector<std::string> events;
std::atomic<bool> stop_throws{false};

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
}

// cmd -1 throws, -2 reports error; estop true stops
struct Wheels {
    void on_cmd(fw::Context& ctx, const int& v, fw::Write<Bus> bus) {
        if (v == -1) throw std::runtime_error("motor fault");
        if (v == -2) ctx.report(fw::Health::error, "driver chip error");
        bus->writes.push_back("cmd " + std::to_string(v));
        note("cmd:" + std::to_string(v));
    }
    bool on_estop(const bool& e) { return e; }
    void safe_stop(fw::StopReason why, fw::Write<Bus> bus) {
        bus->writes.push_back("zero");
        note(std::string("stop:") + fw::to_string(why));
        if (stop_throws) throw std::runtime_error("brake does not answer");
    }
    void on_deactivate() { note("deactivate"); }
};

// The single-handler form: operator() with a latest limit it may read, SAFE_STOP taking it as fw::Optional
struct Lamp {
    void operator()(const int& v, const int& limit) { note("lamp:" + std::to_string(std::min(v, limit))); }
    void safe_stop(fw::StopReason why, fw::Optional<const int&> limit) {
        note(std::string("lamp_stop:") + fw::to_string(why) + (limit ? ":" + std::to_string(*limit) : ""));
    }
};

// Parameters as an algorithm takes them: a latest input of a FW_PARAMS type (§4.8)
struct Limits {
    double max_speed = 0;
    std::string brake;
};
struct Limited {
    void on_cmd(const int& v, const Limits& l) {
        note("limited:" + std::to_string(std::min(v, static_cast<int>(l.max_speed))));
    }
    void safe_stop(fw::StopReason, fw::Optional<const Limits&> l) { note("limited_stop:" + (l ? l->brake : std::string("none"))); }
};

std::atomic<int> to_send{0};
void counter(fw::DriverContext& ctx) {  // sends to_send values, then ends
    for (int i = 0; i < to_send && ctx.ok(); ++i) ctx.emit("out", i + 1, fw::Time{i + 1});
    if (ctx.ok()) ctx.eos();
}

}  // namespace

FW_REGISTER_TYPE(Bus, "test/EffBus")
FW_REGISTER_EFFECTOR_CLASS(Wheels, RESOURCES(("bus", Bus, write)),
                           ON(("cmd", int, trigger, QUEUE(16, drop_oldest)), &Wheels::on_cmd, USES("bus")),
                           ON_EMERGENCY(("estop", bool, trigger), &Wheels::on_estop),
                           SAFE_STOP(&Wheels::safe_stop, USES("bus")), WATCHDOG("cmd", 80ms),
                           ON_DEACTIVATE(&Wheels::on_deactivate));
FW_REGISTER_EFFECTOR_CLASS(Lamp, INPUTS(("v", int, trigger), ("limit", int, latest)),
                           SAFE_STOP(&Lamp::safe_stop, USES("limit")));
FW_REGISTER_DRIVER(counter, OUTPUTS(("out", int)));
FW_PARAMS(Limits, FIELD(max_speed), FIELD(brake, DEFAULT("hold")))
FW_REGISTER_EFFECTOR_CLASS(Limited, INPUTS(("limits", Limits, latest)),
                           ON(("cmd", int, trigger, QUEUE(8, drop_oldest)), &Limited::on_cmd, USES("limits")),
                           SAFE_STOP(&Limited::safe_stop, USES("limits")));

namespace {

bool wait_until(const std::function<bool()>& pred, std::chrono::milliseconds timeout = 3000ms) {
    const auto end = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < end) {
        if (pred()) return true;
        std::this_thread::sleep_for(2ms);
    }
    return pred();
}

fw::GraphSpec wheels_graph() {
    fw::GraphSpec g;
    g.box("box").resources["bus"].type = "test/EffBus";
    g.add("w", "Wheels").connect("bus", "w.bus");
    return g;
}

const fw::EffectorStats* eff(const fw::BoxStats& s, const std::string& block) {
    for (const auto& e : s.effectors)
        if (e.block == block) return &e;
    return nullptr;
}

std::string actuator(fw::Container& c, const std::string& block) {
    const auto s = c.stats();
    for (const auto& h : s.health)
        if (h.block == block)
            for (const auto& e : h.sources)
                if (e.source == fw::HealthSource::actuator) return std::string(fw::to_string(e.health)) + ": " + e.message;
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
    CHECK(d && d->kind == fw::BlockKind::effector);
    if (!d) return;
    CHECK(d->outputs.empty());
    CHECK(d->inputs.size() == 2 && d->inputs[0].name == "cmd" && d->inputs[1].name == "estop");
    CHECK(d->inputs[0].watchdog && *d->inputs[0].watchdog == fw::Duration(80ms));
    CHECK(!d->inputs[1].watchdog);
    int safe = 0, emergency = 0;
    for (const auto& h : d->handlers) {
        safe += h.kind == fw::HandlerKind::safe_stop;
        emergency += h.emergency;
        if (h.kind == fw::HandlerKind::safe_stop) CHECK(h.resources.size() == 1);
    }
    CHECK(safe == 1 && emergency == 1);
    const auto* l = fw::Registry::instance().find("Lamp");
    CHECK(l && l->kind == fw::BlockKind::effector && l->handlers.size() == 2);
    if (l) {
        const auto& ss = l->handlers[1];
        CHECK(ss.kind == fw::HandlerKind::safe_stop && ss.uses.size() == 1 && ss.uses[0].optional);
    }
}

TEST_CASE(safe_stop_at_deactivate_before_on_deactivate) {
    reset();
    fw::Container c(wheels_graph(), {nullptr, {}});
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    cmd(c, 1);
    CHECK(wait_until([] { return count("cmd:1") == 1; }));
    CHECK(c.deactivate() == fw::Result::ok);
    const auto e = taken();
    CHECK(e.size() == 3 && e[1] == "stop:deactivate" && e[2] == "deactivate");
    CHECK(eff(c.stats(), "w") && eff(c.stats(), "w")->safe_stops[static_cast<std::size_t>(fw::StopReason::deactivate)] == 1);
    // A box that never got a command stops all the same: SAFE_STOP is safe to call at any time
    reset();
    CHECK(c.activate() == fw::Result::ok && c.deactivate() == fw::Result::ok);
    CHECK(count("stop:deactivate") == 1);
    c.shutdown();
}

TEST_CASE(watchdog_stops_and_the_next_command_resumes) {
    reset();
    fw::Container c(wheels_graph(), {nullptr, {}});
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    std::this_thread::sleep_for(200ms);  // no command yet: not armed
    CHECK(count("stop:watchdog") == 0);
    cmd(c, 1);
    CHECK(wait_until([] { return count("stop:watchdog") == 1; }));
    CHECK(actuator(c, "w").find("degraded: no command on 'cmd' for more than 80.0 ms") == 0);
    std::this_thread::sleep_for(200ms);  // stopped: once
    CHECK(count("stop:watchdog") == 1);
    cmd(c, 2);
    CHECK(wait_until([] { return count("cmd:2") == 1; }));
    CHECK(wait_until([&] { return actuator(c, "w") == "ok"; }));
    CHECK(wait_until([] { return count("stop:watchdog") == 2; }));  // and again
    CHECK(eff(c.stats(), "w")->watchdog_trips == 2);
    CHECK(c.deactivate() == fw::Result::ok);
    CHECK(count("stop:deactivate") == 0);  // it had stopped already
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
    CHECK(wait_until([] { return count("stop:emergency") == 1; }));
    CHECK(actuator(c, "w").find("error: emergency stop on 'estop'") == 0);
    cmd(c, 3);
    c.push("w.estop", fw::make_msg(true, fw::Time{1}));
    CHECK(wait_until([&] { return eff(c.stats(), "w")->suppressed == 1; }));
    std::this_thread::sleep_for(50ms);
    CHECK(count("cmd:3") == 0 && count("stop:emergency") == 1);
    CHECK(eff(c.stats(), "w")->latched);
    CHECK(c.deactivate() == fw::Result::ok);
    CHECK(count("stop:deactivate") == 0);  // stopped already
    CHECK(c.activate() == fw::Result::ok);  // the latch ends here
    CHECK(actuator(c, "w") == "ok" && !eff(c.stats(), "w")->latched);
    cmd(c, 4);
    CHECK(wait_until([] { return count("cmd:4") == 1; }));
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
    CHECK(wait_until([] { return count("cmd:2") == 1; }));
    const auto e = taken();
    CHECK(e.size() == 3 && e[0] == "cmd:1" && e[1] == "stop:error" && e[2] == "cmd:2");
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
    CHECK(e.size() >= 3 && e[0] == "cmd:-2" && e[1] == "stop:error" && e[2] == "deactivate");
    c.shutdown();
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

TEST_CASE(no_driving_in_a_job) {
    reset();
    auto g = wheels_graph();
    g.mode = fw::Mode::job;
    std::vector<std::string> logs;
    std::mutex lmu;
    fw::Container c(g, {nullptr, [&](fw::Severity, const std::string& m) {
                            std::lock_guard<std::mutex> lk(lmu);
                            logs.push_back(m);
                        }});
    CHECK(has(c.validate().notes, "effector 'w' does not drive: the graph is a job"));
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    cmd(c, 1);
    c.push("w.estop", fw::make_msg(true, fw::Time{1}));
    CHECK(wait_until([&] { return eff(c.stats(), "w")->suppressed == 1; }));
    std::this_thread::sleep_for(150ms);  // past the watchdog
    c.shutdown();
    CHECK(taken().size() == 1 && taken()[0] == "deactivate");  // no command, no SAFE_STOP
    {
        std::lock_guard<std::mutex> lk(lmu);
        CHECK(has(logs, "effector 'w' does not drive: the graph is a job"));
    }
    reset();
    auto g2 = wheels_graph();
    g2.mode = fw::Mode::job;
    g2.block("w").actuate = true;
    fw::Container c2(g2, {nullptr, {}});
    CHECK(c2.validate().notes.empty());
    CHECK(c2.configure() == fw::Result::ok && c2.activate() == fw::Result::ok);
    cmd(c2, 1);
    CHECK(wait_until([] { return count("cmd:1") == 1; }));
    CHECK(eff(c2.stats(), "w")->drives);
    c2.shutdown();
}

TEST_CASE(a_safe_stop_that_throws_is_an_error) {
    reset();
    stop_throws = true;
    fw::Container c(wheels_graph(), {nullptr, {}});
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    cmd(c, 1);
    CHECK(wait_until([] { return count("stop:watchdog") == 1; }));
    CHECK(wait_until([&] {
        return actuator(c, "w").find("error: SAFE_STOP (watchdog) threw: brake does not answer") == 0;
    }));
    c.shutdown();
}

TEST_CASE(parameters_reach_the_commands_and_safe_stop) {
    reset();
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / ("fw_effector_" + std::to_string(::getpid()));
    fs::remove_all(root);
    fs::create_directories(root / "config");
    std::ofstream(root / "config" / "limits.yaml") << "max_speed: 5\n";
    fw::GraphSpec g;
    g.root = root.string();
    g.add("w", "Limited").connect("config://limits.yaml", "w.limits");
    fw::Container c(g, {nullptr, {}});
    CHECK(c.validate().ok());
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    c.push("w.cmd", fw::make_msg(9, fw::Time{1}));
    CHECK(wait_until([] { return count("limited:5") == 1; }));
    std::ofstream(root / "config" / "limits.yaml") << "max_speed: 3\nbrake: release\n";  // hot reload (§4.8)
    CHECK(wait_until([&] {
        c.push("w.cmd", fw::make_msg(9, fw::Time{1}));
        std::this_thread::sleep_for(20ms);
        return count("limited:3") >= 1;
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
        const auto e = errors(g);
        CHECK(has(e, "block 'd': watchdog applies to effectors"));
        CHECK(has(e, "block 'd': actuate applies to effectors"));
    }
    {
        auto g = wheels_graph();
        g.block("w").kind = "algorithm";
        CHECK(has(errors(g), "block 'w': 'Wheels' is an effector; write 'effector: Wheels'"));
    }
}

int main() {
    fw::register_config_source();  // config:// for the parameters test; the graphs here are built in code (§4.8)
    return fwtest::run_all();
}
