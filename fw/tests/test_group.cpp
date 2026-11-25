// Samplers and control-loop groups (§4.3 groups): registration; a sampler outside a group (registered PERIOD, the
// graph's period:, ctx.eos()); a group's cycle (samplers first, members in order on the group's own thread, outputs
// to the outside dispatched as usual, latest inputs from anywhere); a member that throws; a sampler's EOS; deactivate;
// a resource the group waits for; overruns; and the load-time checks.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "check.hpp"
#include "fw/fw.hpp"

using namespace std::chrono_literals;

namespace {

std::mutex mu;
std::vector<std::string> events;           // "sample:<n>", "scale:<n>", "motor:<n>", "stop:<reason>", "deactivate", "out:<n>"
std::vector<std::thread::id> threads_of;   // per event
std::atomic<int> samples{0};
std::atomic<int> eos_after{0};             // 0: never
std::atomic<int> throw_at{0};              // scale throws at this value (0: never)
std::atomic<int> slow_ms{0};               // scale sleeps this long

void note(std::string e) {
    std::lock_guard<std::mutex> lk(mu);
    events.push_back(std::move(e));
    threads_of.push_back(std::this_thread::get_id());
}
std::vector<std::string> taken() {
    std::lock_guard<std::mutex> lk(mu);
    return events;
}
int count_prefix(const std::string& p) {
    int n = 0;
    for (const auto& e : taken()) n += e.rfind(p, 0) == 0;
    return n;
}
void reset() {
    std::lock_guard<std::mutex> lk(mu);
    events.clear();
    threads_of.clear();
    samples = 0;
    eos_after = 0;
    throw_at = 0;
    slow_ms = 0;
}

struct Bus {
    int reads = 0;
};

void encoder(fw::SampleContext& ctx, fw::Write<Bus> bus) {
    const int n = ++samples;
    ++bus->reads;
    note("sample:" + std::to_string(n));
    ctx.emit("joints", n, ctx.now());
    if (eos_after && n >= eos_after) ctx.eos();
}

void ticker(fw::SampleContext& ctx) {  // no PERIOD: needs the graph's period or a group
    const int n = ++samples;
    note("tick:" + std::to_string(n));
    ctx.emit("n", n, ctx.now());
    if (eos_after && n >= eos_after) ctx.eos();
}

class Imu {
public:
    void on_configure() { configured = true; }
    void sample(fw::SampleContext& ctx, fw::Optional<const int&> gain) {
        ctx.emit("v", configured ? (gain ? *gain : 1) : -1, ctx.now());
    }

private:
    bool configured = false;
};

void scale(const int& x, fw::Optional<const int&> gain, int& y) {
    if (throw_at && x == throw_at) throw std::runtime_error("diverged");
    if (slow_ms) std::this_thread::sleep_for(std::chrono::milliseconds(slow_ms.load()));
    note("scale:" + std::to_string(x));
    y = x * (gain ? *gain : 1);
}

void outside(const int& x) { note("out:" + std::to_string(x)); }

struct Motor {
    void on_cmd(const int& v) { note("motor:" + std::to_string(v)); }
    void safe_stop(fw::StopReason why) { note(std::string("stop:") + fw::to_string(why)); }
    void on_deactivate() { note("deactivate"); }
};

struct StopMotor {  // an effector with an emergency input, which may come from outside its group (§4.7)
    void on_cmd(const int& v) { note("motor:" + std::to_string(v)); }
    bool on_estop(const bool& e) { return e; }
    void safe_stop(fw::StopReason why) { note(std::string("stop:") + fw::to_string(why)); }
};

void plain_period(int& y) { y = 1; }  // an algorithm with its own timer: not for a group

void holder(const int&, fw::Write<Bus>) { std::this_thread::sleep_for(30ms); }  // holds the bus outside the group

}  // namespace

FW_REGISTER_TYPE(Bus, "test/GroupBus")
FW_REGISTER_SAMPLER(encoder, RESOURCES(("bus", Bus, write)), OUTPUTS(("joints", int)), PERIOD(20ms));
FW_REGISTER_SAMPLER(ticker, OUTPUTS(("n", int)));
FW_REGISTER_SAMPLER_CLASS(Imu, INPUTS(("gain", int, latest)), OUTPUTS(("v", int)), ON_SAMPLE(&Imu::sample, USES("gain")),
                          ON_CONFIGURE(&Imu::on_configure));
FW_REGISTER_ALGORITHM(scale, INPUTS(("x", int, trigger, QUEUE(4, drop_oldest)), ("gain", int, latest)), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM(outside, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))));
FW_REGISTER_EFFECTOR_CLASS(Motor, ON(("cmd", int, trigger, QUEUE(4, drop_oldest)), &Motor::on_cmd),
                           SAFE_STOP(&Motor::safe_stop), ON_DEACTIVATE(&Motor::on_deactivate));
FW_REGISTER_ALGORITHM(plain_period, OUTPUTS(("y", int)), PERIOD(10ms));
FW_REGISTER_ALGORITHM(holder, INPUTS(("x", int, trigger)), RESOURCES(("bus", Bus, write)));
FW_REGISTER_EFFECTOR_CLASS(StopMotor, ON(("cmd", int, trigger, QUEUE(4, drop_oldest)), &StopMotor::on_cmd),
                           ON_EMERGENCY(("estop", bool, trigger), &StopMotor::on_estop), SAFE_STOP(&StopMotor::safe_stop));

namespace {

bool wait_until(const std::function<bool()>& pred, std::chrono::milliseconds timeout = 3000ms) {
    const auto end = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < end) {
        if (pred()) return true;
        std::this_thread::sleep_for(2ms);
    }
    return pred();
}

bool has(const std::vector<std::string>& v, const std::string& part) {
    for (const auto& s : v)
        if (s.find(part) != std::string::npos) return true;
    std::printf("  missing: %s\n", part.c_str());
    for (const auto& s : v) std::printf("    have: %s\n", s.c_str());
    return false;
}

// encoder -> scale -> motor in group loop, at `period`
fw::GraphSpec loop_graph(fw::Duration period = fw::Duration(10ms)) {
    fw::GraphSpec g;
    g.box("box").resources["bus"].type = "test/GroupBus";
    g.add("enc", "encoder").add("pid", "scale").add("m", "Motor");
    g.connect("bus", "enc.bus").connect("enc.joints", "pid.x").connect("pid.y", "m.cmd");
    fw::GraphSpec::Group gr;
    gr.name = "arm_loop";
    gr.period = period;
    gr.blocks = {"m", "pid", "enc"};  // listed in any order: a cycle runs samplers first, then the connections' order
    g.groups.push_back(gr);
    return g;
}

const fw::GroupStats* group(const fw::BoxStats& s, const std::string& name) {
    for (const auto& g : s.groups)
        if (g.name == name) return &g;
    return nullptr;
}

}  // namespace

TEST_CASE(sampler_registration) {
    const auto* e = fw::Registry::instance().find("encoder");
    CHECK(e && e->kind == fw::BlockKind::sampler && e->handlers.size() == 1);
    if (e) {
        CHECK(e->handlers[0].kind == fw::HandlerKind::period && e->handlers[0].period &&
              e->handlers[0].period->period == fw::Duration(20ms));
        CHECK(e->handlers[0].resources.size() == 1 && e->handlers[0].emits == std::vector<std::size_t>{0});
    }
    const auto* t = fw::Registry::instance().find("ticker");
    CHECK(t && t->kind == fw::BlockKind::sampler && !t->handlers[0].period);
    const auto* i = fw::Registry::instance().find("Imu");
    CHECK(i && i->kind == fw::BlockKind::sampler && i->handlers.size() == 2 && i->handlers[0].name == "sample" &&
          i->handlers[0].uses.size() == 1 && i->handlers[0].uses[0].optional &&
          i->handlers[1].kind == fw::HandlerKind::configure);
}

TEST_CASE(a_sampler_outside_a_group_runs_on_its_period) {
    reset();
    fw::GraphSpec g;
    g.box("box").resources["bus"].type = "test/GroupBus";
    g.add("enc", "encoder").add("o", "outside").connect("bus", "enc.bus").connect("enc.joints", "o.x");
    fw::Container c(g, {nullptr, {}});
    CHECK(c.validate().ok());
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    std::this_thread::sleep_for(210ms);  // every 20 ms
    c.deactivate();
    const int n = count_prefix("sample:");
    CHECK(n >= 6 && n <= 12);
    CHECK(count_prefix("out:") >= n - 1);
    {  // on a thread of its own (§4.3 groups): not a worker's, which run the outside block
        std::lock_guard<std::mutex> lk(mu);
        std::thread::id sampler, worker;
        bool one = true;
        for (std::size_t k = 0; k < events.size(); ++k) {
            if (events[k].rfind("sample:", 0) == 0) {
                if (sampler == std::thread::id{}) sampler = threads_of[k];
                one = one && threads_of[k] == sampler;
            }
            if (events[k].rfind("out:", 0) == 0) worker = threads_of[k];
        }
        CHECK(one && sampler != worker && sampler != std::this_thread::get_id());
    }
    CHECK(c.stats().groups.empty());  // a lone sampler is not a group of the statistics
    c.shutdown();

    reset();  // the graph's period: instead of PERIOD
    g.block("enc").period = fw::Duration(5ms);
    fw::Container c2(g, {nullptr, {}});
    CHECK(c2.configure() == fw::Result::ok && c2.activate() == fw::Result::ok);
    std::this_thread::sleep_for(210ms);
    c2.deactivate();
    CHECK(count_prefix("sample:") >= 25);
    c2.shutdown();
}

TEST_CASE(a_sampler_ends_with_eos) {
    reset();
    eos_after = 3;
    fw::GraphSpec g;
    g.add("t", "ticker").add("o", "outside").connect("t.n", "o.x");
    g.block("t").period = fw::Duration(5ms);
    fw::Container c(g, {nullptr, {}});
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    CHECK(wait_until([&] { return c.eos_done(); }));
    std::this_thread::sleep_for(50ms);
    CHECK(count_prefix("tick:") == 3 && count_prefix("out:") == 3);  // its last sample is sent, then nothing
    c.shutdown();
}

TEST_CASE(a_sampler_class_reads_latest_inputs) {
    reset();
    fw::GraphSpec g;
    g.add("i", "Imu").add("o", "outside").connect("i.v", "o.x");
    g.block("i").period = fw::Duration(5ms);
    fw::Container c(g, {nullptr, {}});
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    CHECK(wait_until([] { return count_prefix("out:1") > 0; }));  // configured, no gain yet
    c.push("i.gain", fw::make_msg(7, fw::Time{1}));
    CHECK(wait_until([] { return count_prefix("out:7") > 0; }));
    c.shutdown();
}

TEST_CASE(a_cycle_runs_in_order_on_the_group_thread) {
    reset();
    fw::Container c(loop_graph(), {nullptr, {}});
    CHECK(c.validate().ok());
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    std::this_thread::sleep_for(150ms);
    c.deactivate();
    std::vector<std::string> e;
    std::vector<std::thread::id> th;
    {
        std::lock_guard<std::mutex> lk(mu);
        e = events;
        th = threads_of;
    }
    // sample:k, scale:k, motor:k, one cycle after another, then SAFE_STOP and ON_DEACTIVATE
    const int n = samples;
    CHECK(n >= 8 && n <= 18);
    CHECK(e.size() == static_cast<std::size_t>(3 * n + 2));
    bool in_order = true;
    for (int k = 0; k < n && 3 * k + 2 < static_cast<int>(e.size()); ++k) {
        const std::string v = std::to_string(k + 1);
        in_order = in_order && e[3 * k] == "sample:" + v && e[3 * k + 1] == "scale:" + v && e[3 * k + 2] == "motor:" + v;
    }
    CHECK(in_order);
    CHECK(e.size() >= 2 && e[e.size() - 2] == "stop:deactivate" && e.back() == "deactivate");
    bool one_thread = true;
    for (std::size_t k = 1; k + 2 < th.size(); ++k) one_thread = one_thread && th[k] == th[0];
    CHECK(one_thread && th[0] != std::this_thread::get_id());
    const auto s = c.stats();
    const auto* gs = group(s, "arm_loop");
    CHECK(gs && gs->cycles == static_cast<std::uint64_t>(n) && gs->period == fw::Duration(10ms));
    CHECK(gs && gs->start_delay.count == gs->cycles && gs->aborted == 0);
    c.shutdown();
}

TEST_CASE(outputs_leave_the_group_as_usual_and_latest_comes_from_anywhere) {
    reset();
    auto g = loop_graph();
    g.add("o", "outside").connect("pid.y", "o.x");
    fw::Container c(g, {nullptr, {}});
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    c.push("pid.gain", fw::make_msg(10, fw::Time{1}));  // a latest input from outside the group
    CHECK(wait_until([] { return count_prefix("motor:") >= 3 && count_prefix("out:") >= 3; }));
    CHECK(wait_until([] {
        for (const auto& e : taken())
            if (e.rfind("motor:", 0) == 0 && e.size() > 7 && e.back() == '0') return true;  // x * 10
        return false;
    }));
    std::thread::id group_thread, out_thread;
    {
        std::lock_guard<std::mutex> lk(mu);
        for (std::size_t k = 0; k < events.size(); ++k) {
            if (events[k].rfind("motor:", 0) == 0) group_thread = threads_of[k];
            if (events[k].rfind("out:", 0) == 0) out_thread = threads_of[k];
        }
    }
    CHECK(group_thread != out_thread);  // the outside block ran on a worker
    c.shutdown();
}

TEST_CASE(a_member_that_throws_cuts_the_cycle_and_stops_the_effectors) {
    reset();
    throw_at = 3;
    fw::Container c(loop_graph(), {nullptr, {}});
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    CHECK(wait_until([] { return count_prefix("motor:4") == 1; }));
    c.deactivate();
    const auto e = taken();
    const auto at = std::find(e.begin(), e.end(), "sample:3");
    CHECK(at != e.end() && at + 2 < e.end() && *(at + 1) == "stop:error" && *(at + 2) == "sample:4");
    CHECK(group(c.stats(), "arm_loop")->aborted == 1);
    c.shutdown();
}

TEST_CASE(a_sampler_eos_ends_the_group) {
    reset();
    eos_after = 4;
    fw::Container c(loop_graph(), {nullptr, {}});
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    CHECK(wait_until([&] { return c.eos_done(); }));
    std::this_thread::sleep_for(60ms);
    const auto e = taken();
    CHECK(count_prefix("sample:") == 4 && count_prefix("motor:") == 4);  // its last cycle runs to the end
    CHECK(!e.empty() && e.back() == "stop:eos");
    c.shutdown();
    CHECK(count_prefix("stop:") == 1);  // stopped already: deactivate does not call it again
}

TEST_CASE(the_group_waits_for_a_resource_held_outside) {
    reset();
    auto g = loop_graph(fw::Duration(10ms));
    g.add("h", "holder").connect("bus", "h.bus");
    fw::Container c(g, {nullptr, {}});
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    CHECK(wait_until([] { return samples >= 3; }));
    const int before = samples;
    c.push("h.x", fw::make_msg(1, fw::Time{1}));  // holds the bus for 30 ms
    CHECK(wait_until([&] { return samples >= before + 5; }));  // and the group goes on afterwards
    c.deactivate();
    const auto s = c.stats();
    const auto* gs = group(s, "arm_loop");
    CHECK(gs && (gs->late_starts > 0 || gs->overruns > 0 || gs->skipped > 0));  // the wait shows in its timing
    c.shutdown();
}

TEST_CASE(overruns_are_counted_and_warned_once_a_second) {
    reset();
    slow_ms = 15;  // longer than the period
    std::mutex lmu;
    std::vector<std::string> logs;
    fw::Container c(loop_graph(fw::Duration(10ms)), {nullptr, [&](fw::Severity, const std::string& m) {
                                                         std::lock_guard<std::mutex> lk(lmu);
                                                         logs.push_back(m);
                                                     }});
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    std::this_thread::sleep_for(300ms);
    c.deactivate();
    const auto s = c.stats();
    const auto* gs = group(s, "arm_loop");
    CHECK(gs && gs->overruns >= 5 && gs->skipped >= 5);
    std::lock_guard<std::mutex> lk(lmu);
    int warned = 0;
    for (const auto& l : logs) warned += l.find("group 'arm_loop': a cycle took") != std::string::npos;
    CHECK(warned == 1);
    c.shutdown();
}

TEST_CASE(an_emergency_from_outside_the_group_does_not_wait_for_a_cycle) {
    reset();
    fw::GraphSpec g;
    g.box("box").resources["bus"].type = "test/GroupBus";
    g.add("enc", "encoder").add("m", "StopMotor").connect("bus", "enc.bus").connect("enc.joints", "m.cmd");
    fw::GraphSpec::Group gr;
    gr.name = "slow_loop";
    gr.period = fw::Duration(400ms);  // a cycle long enough to tell
    gr.blocks = {"enc", "m"};
    g.groups.push_back(gr);
    fw::Container c(g, {nullptr, {}});
    CHECK(c.validate().ok());  // the emergency input is not fed by the group: allowed
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    CHECK(wait_until([] { return count_prefix("motor:") >= 1; }));
    const auto t0 = std::chrono::steady_clock::now();
    c.push("m.estop", fw::make_msg(true, fw::Time{1}));
    CHECK(wait_until([] { return count_prefix("stop:emergency") == 1; }, 2000ms));
    CHECK(std::chrono::steady_clock::now() - t0 < 200ms);  // not at the next cycle
    const int motors = count_prefix("motor:");
    std::this_thread::sleep_for(900ms);  // the cycles go on; the latch holds the commands back
    CHECK(count_prefix("motor:") == motors && count_prefix("sample:") >= 3);
    c.shutdown();
}

TEST_CASE(load_checks) {
    auto errors = [](const fw::GraphSpec& g) { return fw::Container(g, {nullptr, {}, "box"}).validate().errors; };
    {  // a sampler outside a group needs a period; period: is for samplers
        fw::GraphSpec g;
        g.add("t", "ticker").add("o", "outside").connect("t.n", "o.x");
        g.block("o").period = fw::Duration(5ms);
        const auto e = errors(g);
        CHECK(has(e, "sampler 't' (ticker) has no period"));
        CHECK(has(e, "block 'o': period applies to samplers"));
    }
    {
        auto g = loop_graph();
        g.block("enc").period = fw::Duration(5ms);
        CHECK(has(errors(g), "block 'enc' runs in group 'arm_loop', at its period; its own period does not apply"));
    }
    {  // members: known, one group each, kinds, own timing, a sampler, one box
        auto g = loop_graph();
        g.add("pp", "plain_period").add("o", "outside").add("i", "Imu");
        g.box("other");
        g.blocks.back().box = "other";
        g.groups[0].blocks.push_back("ghost");
        g.groups[0].blocks.push_back("pp");
        g.groups[0].blocks.push_back("i");
        fw::GraphSpec::Group two;
        two.name = "second";
        two.period = fw::Duration(5ms);
        two.blocks = {"m", "o"};
        g.groups.push_back(two);
        const auto e = errors(g);
        CHECK(has(e, "group 'arm_loop': there is no block 'ghost'"));
        CHECK(has(e, "block 'm' is in group 'arm_loop' and in group 'second'"));
        CHECK(has(e, "group 'arm_loop': 'pp' (plain_period) has PERIOD / ON_PERIOD"));
        CHECK(has(e, "group 'arm_loop' spans boxes"));
        CHECK(has(e, "group 'second' has no sampler"));
    }
    {  // a trigger input from outside the group
        auto g = loop_graph();
        g.add("t", "ticker").add("m2", "Motor").connect("t.n", "m2.cmd");
        g.block("t").period = fw::Duration(5ms);
        g.groups[0].blocks.push_back("m2");
        CHECK(has(errors(g), "connection 't.n -> m2.cmd': 'm2' runs in group 'arm_loop', and its trigger input comes from "
                             "outside it"));
    }
    {  // the group's name
        fw::GraphSpec g;
        g.add("t", "ticker");
        fw::GraphSpec::Group gr;
        gr.name = "bad name!";
        gr.period = fw::Duration(5ms);
        gr.blocks = {"t"};
        g.groups.push_back(gr);
        CHECK(has(errors(g), "its name is not a valid ROS name segment"));
    }
}

int main() { return fwtest::run_all(); }
