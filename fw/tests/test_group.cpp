// Devices that read and control-loop groups: a device outside a group (registered PERIOD, the
// graph's period:, ctx.eos(), latest inputs); a group's cycle (its devices read first, PERIOD handlers once a cycle,
// members in order on the group's own thread, writes to its device in the same cycle, outputs to the outside
// dispatched as usual, latest inputs from anywhere); an open loop of PERIOD alone; a member that throws; a device's
// EOS; deactivate; a resource the group waits for; overruns; an emergency from outside; and the load-time checks.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "box_test.hpp"
#include "check.hpp"
#include "fw/fw.hpp"

using namespace std::chrono_literals;

namespace {

using fwtest::wait_until;

std::mutex mu;
std::vector<std::string>
    events;  // "sample:<n>", "scale:<n>", "cmd:<n>", "write:<n>", "stop:<reason>", "deactivate", ...
std::vector<std::thread::id> threads_of;  // per event
std::atomic<int> samples{0};
std::atomic<int> eos_after{0};  // 0: never
std::atomic<int> throw_at{0};   // scale throws at this value (0: never)
std::atomic<int> slow_ms{0};    // scale sleeps this long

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
    int uses = 0;
};

// The arm's controller: it reads the joints and is written the command
struct Arm {
    void read(fw::ReadContext& ctx) {
        const int n = ++samples;
        note("sample:" + std::to_string(n));
        ctx.emit("joints", n, ctx.now());
        if (eos_after && n >= eos_after) ctx.eos();
    }
    void write(const int& v) { note("write:" + std::to_string(v)); }
};

struct Ticker {  // no PERIOD: needs the graph's period or a group
    void read(fw::ReadContext& ctx) {
        const int n = ++samples;
        note("tick:" + std::to_string(n));
        ctx.emit("n", n, ctx.now());
        if (eos_after && n >= eos_after) ctx.eos();
    }
};

class Imu {
public:
    void on_configure() { configured = true; }
    void read(fw::ReadContext& ctx, fw::Optional<const int&> gain) {
        ctx.emit("v", configured ? (gain ? *gain : 1) : -1, ctx.now());
    }

private:
    bool configured = false;
};

void scale(const int& x, fw::Optional<const int&> gain, fw::Write<Bus> bus, int& y) {
    if (throw_at && x == throw_at) throw std::runtime_error("diverged");
    if (slow_ms) std::this_thread::sleep_for(std::chrono::milliseconds(slow_ms.load()));
    ++bus->uses;
    note("scale:" + std::to_string(x));
    y = x * (gain ? *gain : 1);
}

void outside(const int& x) { note("out:" + std::to_string(x)); }

struct Motor {  // the actuator: it sends the arm what it is told, 0 to stop
    void on_cmd(const int& v, fw::Optional<int>& out) {
        note("cmd:" + std::to_string(v));
        out = v;
    }
    void safe_stop(fw::StopReason why, fw::Optional<int>& out) {
        note(std::string("stop:") + fw::to_string(why));
        out = 0;
    }
    void on_deactivate() { note("deactivate"); }
};

struct StopMotor {  // an actuator with an emergency input, which may come from outside its group
    void on_cmd(const int& v, fw::Optional<int>& out) {
        note("cmd:" + std::to_string(v));
        out = v;
    }
    bool on_estop(const bool& e) { return e; }
    void safe_stop(fw::StopReason why, fw::Optional<int>& out) {
        note(std::string("stop:") + fw::to_string(why));
        out = 0;
    }
};

struct PacedMotor {  // an actuator that also has something to do every cycle
    void every_cycle() { note("paced"); }
    void on_cmd(const int& v, fw::Optional<int>& out) { out = v; }
    bool on_estop(const bool& e) { return e; }
    void safe_stop(fw::StopReason why, fw::Optional<int>& out) {
        note(std::string("stop:") + fw::to_string(why));
        out = 0;
    }
};

void slow_start(int& y) {  // the first of its group's cycle: the others wait for it
    note("slow");
    std::this_thread::sleep_for(std::chrono::milliseconds(slow_ms.load()));
    y = 1;
}

void trajectory(int& y) {  // its own timer outside a group; once a cycle in one
    const int n = ++samples;
    note("traj:" + std::to_string(n));
    y = n;
}

void holder(const int&, fw::Write<Bus>) { std::this_thread::sleep_for(30ms); }  // holds the bus outside the group

void counter(fw::DriverContext& ctx) {
    while (ctx.sleep_for(std::chrono::milliseconds(5))) ctx.emit("out", 1, fw::Time{1});
}

}  // namespace

FW_REGISTER_TYPE(Bus, "test/GroupBus")
FW_REGISTER_DEVICE(Arm, OUTPUTS(("joints", int)), ON_READ(&Arm::read), ON(("cmd", int, trigger), &Arm::write),
                   PERIOD(20ms));
FW_REGISTER_DEVICE(Ticker, OUTPUTS(("n", int)), ON_READ(&Ticker::read));
FW_REGISTER_DEVICE(Imu, INPUTS(("gain", int, latest)), OUTPUTS(("v", int)), ON_READ(&Imu::read, USES("gain")),
                   ON_CONFIGURE(&Imu::on_configure));
FW_REGISTER_ALGORITHM(scale, INPUTS(("x", int, trigger, QUEUE(4, drop_oldest)), ("gain", int, latest)),
                      RESOURCES(("bus", Bus, write)), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM(outside, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))));
FW_REGISTER_ALGORITHM_CLASS(Motor, OUTPUTS(("out", int)),
                            ON(("cmd", int, trigger, QUEUE(4, drop_oldest)), &Motor::on_cmd, EMITS("out")),
                            SAFE_STOP(&Motor::safe_stop, EMITS("out")), ON_DEACTIVATE(&Motor::on_deactivate));
FW_REGISTER_ALGORITHM(trajectory, OUTPUTS(("y", int)), PERIOD(5ms));
FW_REGISTER_ALGORITHM(holder, INPUTS(("x", int, trigger)), RESOURCES(("bus", Bus, write)));
FW_REGISTER_ALGORITHM_CLASS(StopMotor, OUTPUTS(("out", int)),
                            ON(("cmd", int, trigger, QUEUE(4, drop_oldest)), &StopMotor::on_cmd, EMITS("out")),
                            ON_EMERGENCY(("estop", bool, trigger), &StopMotor::on_estop),
                            SAFE_STOP(&StopMotor::safe_stop, EMITS("out")));
FW_REGISTER_ALGORITHM_CLASS(PacedMotor, OUTPUTS(("out", int)), ON_PERIOD(5ms, &PacedMotor::every_cycle),
                            ON(("cmd", int, trigger, QUEUE(4, drop_oldest)), &PacedMotor::on_cmd, EMITS("out")),
                            ON_EMERGENCY(("estop", bool, trigger), &PacedMotor::on_estop),
                            SAFE_STOP(&PacedMotor::safe_stop, EMITS("out")));
FW_REGISTER_ALGORITHM(slow_start, OUTPUTS(("y", int)), PERIOD(5ms));
FW_REGISTER_DRIVER(counter, OUTPUTS(("out", int)));

namespace {

bool has(const std::vector<std::string>& v, const std::string& part) {
    for (const auto& s : v)
        if (s.find(part) != std::string::npos) return true;
    std::printf("  missing: %s\n", part.c_str());
    for (const auto& s : v) std::printf("    have: %s\n", s.c_str());
    return false;
}

// arm (reads) -> pid -> m (actuator) -> arm (writes), in group loop, at `period`
fw::GraphSpec loop_graph(fw::Duration period = fw::Duration(10ms)) {
    fw::GraphSpec g;
    g.box("box").resources["bus"].type = "test/GroupBus";
    g.add("arm", "Arm").add("pid", "scale").add("m", "Motor");
    g.connect("bus", "pid.bus").connect("arm.joints", "pid.x").connect("pid.y", "m.cmd").connect("m.out", "arm.cmd");
    fw::GraphSpec::Group gr;
    gr.name = "arm_loop";
    gr.period = period;
    gr.blocks = {"m", "pid",
                 "arm"};  // listed in any order: a cycle reads its devices first, then the connections' order
    g.groups.push_back(gr);
    return g;
}

const fw::GroupStats* group(const fw::BoxStats& s, const std::string& name) {
    for (const auto& g : s.groups)
        if (g.name == name) return &g;
    return nullptr;
}

}  // namespace

TEST_CASE(device_registration) {
    const auto* a = fw::Registry::instance().find("Arm");
    CHECK(a && a->kind == fw::BlockKind::device && a->device_reads() && a->handlers.size() == 2);
    if (a) {
        CHECK(a->handlers[0].kind == fw::HandlerKind::period && a->handlers[0].period &&
              a->handlers[0].period->period == fw::Duration(20ms));
        CHECK(a->handlers[0].emits == std::vector<std::size_t>{0});
        CHECK(a->handlers[1].kind == fw::HandlerKind::data &&
              a->handlers[1].trigger_ports == std::vector<std::size_t>{0});
    }
    const auto* t = fw::Registry::instance().find("Ticker");
    CHECK(t && t->kind == fw::BlockKind::device && !t->handlers[0].period);
    const auto* i = fw::Registry::instance().find("Imu");
    CHECK(i && i->kind == fw::BlockKind::device && i->handlers.size() == 2 && i->handlers[0].name == "read" &&
          i->handlers[0].uses.size() == 1 && i->handlers[0].uses[0].optional &&
          i->handlers[1].kind == fw::HandlerKind::configure);
}

TEST_CASE(a_device_outside_a_group_reads_on_its_period) {
    reset();
    fw::GraphSpec g;
    g.add("arm", "Arm").add("o", "outside").connect("arm.joints", "o.x");
    fw::Container c(g, {nullptr, {}});
    CHECK(c.validate().ok());
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    std::this_thread::sleep_for(210ms);  // every 20 ms
    c.deactivate();
    const int n = count_prefix("sample:");
    CHECK(n >= 6 && n <= 12);
    CHECK(count_prefix("out:") >= n - 1);
    {  // on a thread of its own: not a worker's, which run the outside block
        std::lock_guard<std::mutex> lk(mu);
        std::thread::id reader, worker;
        bool one = true;
        for (std::size_t k = 0; k < events.size(); ++k) {
            if (events[k].rfind("sample:", 0) == 0) {
                if (reader == std::thread::id{}) reader = threads_of[k];
                one = one && threads_of[k] == reader;
            }
            if (events[k].rfind("out:", 0) == 0) worker = threads_of[k];
        }
        CHECK(one && reader != worker && reader != std::this_thread::get_id());
    }
    CHECK(c.stats().groups.empty());  // a lone device is not a group of the statistics
    c.shutdown();

    reset();  // the graph's period: instead of PERIOD
    g.block("arm").period = fw::Duration(5ms);
    fw::Container c2(g, {nullptr, {}});
    CHECK(c2.configure() == fw::Result::ok && c2.activate() == fw::Result::ok);
    std::this_thread::sleep_for(210ms);
    c2.deactivate();
    CHECK(count_prefix("sample:") >= 25);
    c2.shutdown();
}

TEST_CASE(a_device_ends_with_eos) {
    reset();
    eos_after = 3;
    fw::GraphSpec g;
    g.add("t", "Ticker").add("o", "outside").connect("t.n", "o.x");
    g.block("t").period = fw::Duration(5ms);
    fw::Container c(g, {nullptr, {}});
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    CHECK(wait_until([&] { return c.eos_done(); }));
    std::this_thread::sleep_for(50ms);
    CHECK(count_prefix("tick:") == 3 && count_prefix("out:") == 3);  // its last reading is sent, then nothing
    c.shutdown();
}

TEST_CASE(a_device_reads_its_latest_inputs) {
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

TEST_CASE(a_cycle_reads_computes_and_writes_in_order_on_the_group_thread) {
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
    // sample:k, scale:k, cmd:k, write:k, one cycle after another, then SAFE_STOP, its stop value and ON_DEACTIVATE
    const int n = samples;
    CHECK(n >= 8 && n <= 18);
    CHECK(e.size() == static_cast<std::size_t>(4 * n + 3));
    bool in_order = true;
    for (int k = 0; k < n && 4 * k + 3 < static_cast<int>(e.size()); ++k) {
        const std::string v = std::to_string(k + 1);
        in_order = in_order && e[4 * k] == "sample:" + v && e[4 * k + 1] == "scale:" + v &&
                   e[4 * k + 2] == "cmd:" + v && e[4 * k + 3] == "write:" + v;
    }
    CHECK(in_order);
    CHECK(e.size() >= 3 && e[e.size() - 3] == "stop:deactivate" && e[e.size() - 2] == "write:0" &&
          e.back() == "deactivate");
    bool one_thread = true;
    for (std::size_t k = 1; k + 3 < th.size(); ++k) one_thread = one_thread && th[k] == th[0];
    CHECK(one_thread && th[0] != std::this_thread::get_id());
    const auto s = c.stats();
    const auto* gs = group(s, "arm_loop");
    CHECK(gs && gs->cycles == static_cast<std::uint64_t>(n) && gs->period == fw::Duration(10ms));
    CHECK(gs && gs->start_delay.count == gs->cycles && gs->aborted == 0);
    CHECK(gs && gs->longest_gap >= fw::Duration(5ms));  // about a period between cycle starts
    c.shutdown();
}

TEST_CASE(an_open_loop_runs_its_period_once_a_cycle) {
    reset();
    fw::GraphSpec g;
    g.add("traj", "trajectory").add("m", "Motor").add("arm", "Arm");
    g.connect("traj.y", "m.cmd").connect("m.out", "arm.cmd");
    fw::GraphSpec::Group gr;
    gr.name = "open";
    gr.period = fw::Duration(20ms);  // not trajectory's 5 ms
    gr.blocks = {"traj", "m"};
    g.groups.push_back(gr);
    fw::Container c(g, {nullptr, {}});
    CHECK(c.validate().ok());
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    std::this_thread::sleep_for(210ms);
    c.deactivate();
    const int n = count_prefix("traj:");
    CHECK(n >= 6 && n <= 12);
    CHECK(count_prefix("cmd:") == n);
    c.shutdown();
}

TEST_CASE(outputs_leave_the_group_as_usual_and_latest_comes_from_anywhere) {
    reset();
    auto g = loop_graph();
    g.add("o", "outside").connect("pid.y", "o.x");
    fw::Container c(g, {nullptr, {}});
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    c.push("pid.gain", fw::make_msg(10, fw::Time{1}));  // a latest input from outside the group
    CHECK(wait_until([] { return count_prefix("cmd:") >= 3 && count_prefix("out:") >= 3; }));
    CHECK(wait_until([] {
        for (const auto& e : taken())
            if (e.rfind("cmd:", 0) == 0 && e.size() > 5 && e.back() == '0') return true;  // x * 10
        return false;
    }));
    std::thread::id group_thread, out_thread;
    {
        std::lock_guard<std::mutex> lk(mu);
        for (std::size_t k = 0; k < events.size(); ++k) {
            if (events[k].rfind("cmd:", 0) == 0) group_thread = threads_of[k];
            if (events[k].rfind("out:", 0) == 0) out_thread = threads_of[k];
        }
    }
    CHECK(group_thread != out_thread);  // the outside block ran on a worker
    c.shutdown();
}

TEST_CASE(a_member_that_throws_cuts_the_cycle_and_stops_the_actuators) {
    reset();
    throw_at = 3;
    fw::Container c(loop_graph(), {nullptr, {}});
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    CHECK(wait_until([] { return count_prefix("write:4") == 1; }));
    c.deactivate();
    const auto e = taken();
    const auto at = std::find(e.begin(), e.end(), "sample:3");
    CHECK(at != e.end() && at + 3 < e.end() && *(at + 1) == "stop:error" && *(at + 2) == "write:0" &&
          *(at + 3) == "sample:4");
    CHECK(group(c.stats(), "arm_loop")->aborted == 1);
    c.shutdown();
}

TEST_CASE(a_device_eos_ends_the_group) {
    reset();
    eos_after = 4;
    fw::Container c(loop_graph(), {nullptr, {}});
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    CHECK(wait_until([&] { return c.eos_done(); }));
    std::this_thread::sleep_for(60ms);
    const auto e = taken();
    CHECK(count_prefix("sample:") == 4 && count_prefix("cmd:") == 4);  // its last cycle runs to the end
    CHECK(e.size() >= 2 && e[e.size() - 2] == "stop:eos" && e.back() == "write:0");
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
    c.push("h.x", fw::make_msg(1, fw::Time{1}));               // holds the bus for 30 ms
    CHECK(wait_until([&] { return samples >= before + 5; }));  // and the group goes on afterwards
    c.deactivate();
    const auto s = c.stats();
    const auto* gs = group(s, "arm_loop");
    CHECK(gs && (gs->late_starts > 0 || gs->overruns > 0 || gs->skipped > 0));  // the wait shows in its timing
    CHECK(gs && gs->longest_gap >= fw::Duration(15ms));  // and in the gap between two cycle starts (held 30 ms)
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
    g.add("arm", "Arm").add("m", "StopMotor").connect("arm.joints", "m.cmd").connect("m.out", "arm.cmd");
    fw::GraphSpec::Group gr;
    gr.name = "slow_loop";
    gr.period = fw::Duration(400ms);  // a cycle long enough to tell
    gr.blocks = {"arm", "m"};
    g.groups.push_back(gr);
    fw::Container c(g, {nullptr, {}});
    CHECK(c.validate().ok());  // the emergency input is not fed by the group: allowed
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    CHECK(wait_until([] { return count_prefix("write:") >= 1; }));
    const auto t0 = std::chrono::steady_clock::now();
    c.push("m.estop", fw::make_msg(true, fw::Time{1}));
    CHECK(wait_until([] { return count_prefix("stop:emergency") == 1 && count_prefix("write:0") == 1; }, 2000ms));
    CHECK(std::chrono::steady_clock::now() - t0 < 200ms);  // not at the next cycle: its stop value neither
    const int cmds = count_prefix("cmd:");
    std::this_thread::sleep_for(900ms);  // the cycles go on; the latch holds the commands back
    CHECK(count_prefix("cmd:") == cmds && count_prefix("sample:") >= 3);
    c.shutdown();
}

TEST_CASE(an_emergency_from_outside_leaves_the_cycles_work_to_the_group) {
    // The emergency comes while the cycle is at its first member: a worker handles it at once, and the actuator's own
    // work of this cycle, which waits for its turn, still runs on the group's thread
    reset();
    slow_ms = 100;
    fw::GraphSpec g;
    g.add("arm", "Arm").add("first", "slow_start").add("m", "PacedMotor");
    g.connect("first.y", "m.cmd").connect("m.out", "arm.cmd");
    fw::GraphSpec::Group gr;
    gr.name = "loop";
    gr.period = fw::Duration(150ms);
    gr.blocks = {"arm", "first", "m"};
    g.groups.push_back(gr);
    fw::Container c(g, {nullptr, {}});
    CHECK(c.validate().ok());
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    CHECK(wait_until([] { return count_prefix("slow") >= 1; }));
    CHECK(c.push("m.estop", fw::make_msg(true, fw::Time{1})) == fw::PushResult::accepted);
    CHECK(wait_until([] { return count_prefix("stop:emergency") == 1; }, 60ms));  // before the first member is done
    CHECK(wait_until([] { return count_prefix("paced") >= 2; }, 2000ms));
    c.shutdown();
    std::lock_guard<std::mutex> lk(mu);
    std::thread::id cycle;
    bool own_thread = true;
    for (std::size_t k = 0; k < events.size(); ++k) {
        if (events[k] == "slow") cycle = threads_of[k];
        if (events[k] == "paced") own_thread = own_thread && threads_of[k] == cycle;
    }
    CHECK(own_thread);
}

TEST_CASE(load_checks) {
    auto errors = [](const fw::GraphSpec& g) { return fw::Container(g, {nullptr, {}, "box"}).validate().errors; };
    {  // a device outside a group needs a period; period: is for devices that read
        fw::GraphSpec g;
        g.add("t", "Ticker").add("o", "outside").connect("t.n", "o.x");
        g.block("o").period = fw::Duration(5ms);
        const auto e = errors(g);
        CHECK(has(e, "device 't' (Ticker) has no period"));
        CHECK(has(e, "block 'o': period applies to devices that read"));
    }
    {
        auto g = loop_graph();
        g.block("arm").period = fw::Duration(5ms);
        CHECK(has(errors(g), "block 'arm' runs in group 'arm_loop', at its period; its own period does not apply"));
    }
    {  // members: known, one group each, kinds, something to run every cycle, one box
        auto g = loop_graph();
        g.add("d", "counter").add("o", "outside").add("i", "Imu");
        g.box("other");
        g.blocks.back().box = "other";
        g.groups[0].blocks.push_back("ghost");
        g.groups[0].blocks.push_back("d");
        g.groups[0].blocks.push_back("i");
        fw::GraphSpec::Group two;
        two.name = "second";
        two.period = fw::Duration(5ms);
        two.blocks = {"m", "o"};
        g.groups.push_back(two);
        const auto e = errors(g);
        CHECK(has(e, "group 'arm_loop': there is no block 'ghost'"));
        CHECK(has(e, "block 'm' is in group 'arm_loop' and in group 'second'"));
        CHECK(has(e, "group 'arm_loop': 'd' is a driver; a driver runs its own loop"));
        CHECK(has(e, "group 'arm_loop' spans boxes"));
        CHECK(has(e, "group 'second' has nothing that runs every cycle"));
    }
    {  // a trigger input from outside the group: also a device in a group written from outside it
        fw::GraphSpec g;
        g.add("arm", "Arm").add("o", "outside").add("t", "Ticker").add("m2", "Motor");
        g.connect("arm.joints", "o.x").connect("t.n", "m2.cmd").connect("m2.out", "arm.cmd");
        g.block("t").period = fw::Duration(5ms);
        fw::GraphSpec::Group gr;
        gr.name = "arm_loop";
        gr.period = fw::Duration(10ms);
        gr.blocks = {"arm", "o"};
        g.groups.push_back(gr);
        CHECK(has(errors(g),
                  "connection 'm2.out -> arm.cmd': 'arm' runs in group 'arm_loop', and its trigger input comes "
                  "from outside it"));
    }
    {  // the group's name
        fw::GraphSpec g;
        g.add("t", "Ticker");
        fw::GraphSpec::Group gr;
        gr.name = "bad name!";
        gr.period = fw::Duration(5ms);
        gr.blocks = {"t"};
        g.groups.push_back(gr);
        CHECK(has(errors(g), "its name is not a valid ROS name segment"));
    }
}

int main() { return fwtest::run_all(); }
