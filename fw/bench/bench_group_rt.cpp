// Suite 1A: how steadily a control-loop group runs, and what its priority settings
// buy under load. Not a ctest (its numbers are the machine's); bench/run_bench.py runs it.
//
// The loop is the shape of a real one: a device reads (ON_READ) -> an algorithm (the PID) -> an actuator (ON +
// SAFE_STOP) -> the device is written, all members of one group, at 100, 500 and 1000 Hz. Each case runs the matrix
// row it names:
//
//   G0  cyclictest-style OS baseline: clock_nanosleep(TIMER_ABSTIME) on a thread of its own, SCHED_FIFO 80 when
//       permitted (as G4), with the noise
//   G1  default scheduling, no noise
//   G2  default scheduling, with the noise
//   G3  the box's priority: { nice: -10 }, with the noise
//   G4  the group's rt_priority: 80 (SCHED_FIFO), with the noise
//   G5  rt_priority 80 + the group pinned to the last CPU + lock_memory (mlockall), with the noise
//   G6  two groups: this loop at the case's rate with rt_priority 85 (its PID writes a resource), and a second loop at
//       100 Hz with rt_priority 70 and 2 ms of work; a block outside any group, on the box's workers, holds the same
//       resource for 300 us at 500 Hz: the first loop's chain latency shows how long it waits for that holder
//   G7  as G4, every thread of the box on the last CPU; a driver outside the group, of normal priority, sends the
//       loop's PID a setpoint without pause. When the loop takes the CPU from it while it hands one over, the loop
//       needs what the driver holds and the noise wants the CPU: the largest chain latency shows how long that takes
//   G8  as G4, the loop's PID also sends each cycle's output to a block outside the group, on the box's workers (how
//       a loop publishes its state; bench_ros2_control's R2C_G8 does it with realtime_tools::RealtimePublisher)
//
// The noise: one thread per CPU at normal priority, each burning CPU and sweeping 4 MB of memory, and in the box a
// driver that feeds a worker block 150 us of work every 200 us. run_bench.py may add stress-ng outside the process.
//
// Per case (all from the group's own thread, in nanoseconds, HDR-style histograms of bench_common.hpp):
//   start_delay      how late each cycle started against the group's schedule, as the box computes it: ctx.now() is
//                    the cycle's start on the group's clock; the schedule is phase + k * period, its phase read from
//                    Container::next_due() while the box runs; a cycle is due at the first schedule point after the
//                    previous cycle ended (missed periods are skipped, not caught up), so a start later than a whole
//                    period is measured as such. G6's slower loop takes its phase from the samples the faster loop's
//                    phase does not explain. When too few samples give a phase, it is estimated instead: where the
//                    widest empty arc of the starts modulo the period ends; the least late cycle then reads about 0
//                    ("phase": "estimated" rather than "next_due").
//   chain_latency    from the device's read to its write in the same cycle (read -> PID -> actuator -> write)
//   inter_cycle_gap  between two cycles' starts (min / p50 / p99 / max; max is the longest gap)
//   minflt, majflt   page faults of the group's thread over the measured cycles (Linux; RUSAGE_THREAD)
//   fw_stats         the box's own GroupStats for the group (mean / p95 / max of start_delay and cycle_time,
//                    late_starts, overruns, skipped), to compare with
// A case that needs a permission the process does not have (SCHED_FIFO, a negative nice, mlockall, a CPU) is
// reported skipped with the reason, as are G3-G8 off Linux.
//
//   bench_group_rt [--profile quick|standard] [--rates 100,500,1000] [--cases G0,...,G8] [--seconds S]
//                  [--cycles N] [--work-us U]
//
// quick: 3 s per case (27 cases, about 1.7 min); standard: 40 s per case (about 19 min). --cycles N runs N cycles
// per case instead (100,000 for a p99.99 that means something: about 100 s per case at 1 kHz).

#include <sys/mman.h>
#include <sys/resource.h>
#include <unistd.h>
#if defined(__linux__)
#include <sched.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "bench_common.hpp"
#include "fw/fw.hpp"
#include "fw/priority.hpp"

namespace fb = fw::bench;
using namespace std::chrono_literals;

namespace {

// ---- What the loop's members record (each written by one group thread only) ----

struct Slot {
    std::atomic<bool> measuring{false};
    std::atomic<std::uint64_t> measured{0};
    std::int64_t period_ns = 0;
    std::int64_t base_ns = 0;     // the first measured cycle's start on the group's clock
    std::int64_t read_mono = 0;   // this cycle's read, steady clock
    std::int64_t last_start = 0;  // the previous cycle's start on the group's clock
    fb::LatencyHistogram start_delay, chain, gap;
    fb::RusageProbe first_ru, last_ru;
    std::vector<std::int64_t> starts, ends;  // each measured cycle's start and end (start + chain), reserved before
    std::int64_t this_start = 0;
    std::string phase_source;
    void reset(std::int64_t period, std::size_t capacity = 0) {
        measuring = false;
        measured = 0;
        period_ns = period;
        base_ns = read_mono = last_start = 0;
        start_delay.reset();
        chain.reset();
        gap.reset();
        first_ru = last_ru = {};
        this_start = 0;
        phase_source.clear();
        for (auto* v : {&starts, &ends}) {
            v->clear();
            v->reserve(capacity);
            // touched now, not by the group's thread while it is measured (no page faults of ours in its numbers)
            v->resize(capacity);
            v->clear();
        }
    }
    std::int64_t mod(std::int64_t x) const { return (x % period_ns + period_ns) % period_ns; }
    // start_delay from the recorded starts (see the header); phase: the schedule's, from next_due(), if known
    void settle_start_delay(std::optional<std::int64_t> phase) {
        if (starts.empty() || period_ns <= 0) return;
        phase_source = phase ? "next_due" : "estimated";
        if (!phase) {
            std::vector<std::int64_t> r;
            for (std::int64_t x : starts) r.push_back(mod(x));
            std::sort(r.begin(), r.end());
            std::int64_t at = r.front(), widest = r.front() + period_ns - r.back();  // the arc across 0
            for (std::size_t i = 1; i < r.size(); ++i)
                if (r[i] - r[i - 1] > widest) {
                    widest = r[i] - r[i - 1];
                    at = r[i];
                }
            phase = at;
        }
        for (std::size_t i = 0; i < starts.size(); ++i) {
            const std::int64_t x = starts[i];
            std::int64_t late = mod(x - *phase);  // the first one: the schedule point just before it
            if (i > 0 && i - 1 < ends.size()) {
                // due: the first schedule point after the previous cycle ended
                const std::int64_t after = ends[i - 1] - *phase;
                const std::int64_t due = *phase + (after / period_ns + 1) * period_ns;
                if (x >= due) late = x - due;
            }
            start_delay.record(late);
        }
    }
};
Slot slots[2];

std::atomic<std::int64_t> work_ns{20'000};
std::atomic<int> last_state{0};

void spin_wall(std::int64_t ns) {
    const std::int64_t end = fb::mono_ns() + ns;
    while (fb::mono_ns() < end) {}
}

template <int K>
struct ArmT {
    void read(fw::ReadContext& ctx) {
        Slot& s = slots[K];
        s.read_mono = fb::mono_ns();
        const std::int64_t start = ctx.now().ns;
        if (s.measuring.load(std::memory_order_relaxed)) {
            if (!s.base_ns) {
                s.base_ns = start;
                s.first_ru = fb::probe_rusage(true);
            }
            if (s.starts.size() < s.starts.capacity()) s.starts.push_back(start);
            if (s.last_start) s.gap.record(start - s.last_start);
        }
        s.last_start = start;
        s.this_start = start;
        ctx.emit("joints", n_++, ctx.now());
    }
    void write(const int&) {
        Slot& s = slots[K];
        if (!s.measuring.load(std::memory_order_relaxed) || !s.base_ns) return;
        const std::int64_t took = fb::mono_ns() - s.read_mono;
        s.chain.record(took);
        if (s.ends.size() < s.ends.capacity()) s.ends.push_back(s.this_start + took);
        s.last_ru = fb::probe_rusage(true);
        s.measured.fetch_add(1, std::memory_order_release);
    }
    int n_ = 0;
};
using ArmA = ArmT<0>;
using ArmB = ArmT<1>;

struct Bus {
    std::uint64_t uses = 0;
};

void pid(const int& x, int& y) {
    fb::burn_cpu(work_ns.load(std::memory_order_relaxed));
    y = x;
}
void pid_bus(const int& x, fw::Write<Bus> bus, int& y) {
    fb::burn_cpu(work_ns.load(std::memory_order_relaxed));
    ++bus->uses;
    y = x;
}
void pid_setpoint(const int& x, const int& target, int& y) {
    fb::burn_cpu(work_ns.load(std::memory_order_relaxed));
    y = x + target;
}
// G8: what the loop sends out, taken on the box's workers
void state_out(const int& x) { last_state.store(x, std::memory_order_relaxed); }
void pid_slow(const int& x, int& y) {
    fb::burn_cpu(2'000'000);
    y = x;
}

struct Motor {
    void on_cmd(const int& v, fw::Optional<int>& out) { out = v; }
    void safe_stop(fw::StopReason, fw::Optional<int>& out) { out = 0; }
};

// The noise inside the box: a driver that gives the workers 150 us of work every 200 us
void noise_src(fw::DriverContext& ctx) {
    int i = 0;
    while (ctx.sleep_for(std::chrono::microseconds(200))) ctx.emit("out", i++, fw::Time{i});
}
void noise_work(const int&) { fb::burn_cpu(150'000); }

// G7: setpoints for the PID from outside the group
void setpoint_src(fw::DriverContext& ctx) {
    int i = 0;
    while (ctx.ok()) ctx.emit("out", i++, fw::Time{i});
}

// G6: a block outside the groups that holds the bus 300 us at a time, 500 times a second
void holder_src(fw::DriverContext& ctx) {
    int i = 0;
    while (ctx.sleep_for(std::chrono::milliseconds(2))) ctx.emit("out", i++, fw::Time{i});
}
void holder(const int&, fw::Write<Bus> bus) {
    ++bus->uses;
    spin_wall(300'000);
}

}  // namespace

FW_REGISTER_TYPE(Bus, "bench/GroupBus")
FW_REGISTER_DEVICE(ArmA, OUTPUTS(("joints", int)), ON_READ(&ArmA::read), ON(("cmd", int, trigger), &ArmA::write));
FW_REGISTER_DEVICE(ArmB, OUTPUTS(("joints", int)), ON_READ(&ArmB::read), ON(("cmd", int, trigger), &ArmB::write));
FW_REGISTER_ALGORITHM(pid, INPUTS(("x", int, trigger, QUEUE(4, drop_oldest))), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM(pid_bus, INPUTS(("x", int, trigger, QUEUE(4, drop_oldest))), RESOURCES(("bus", Bus, write)),
                      OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM(pid_setpoint,
                      INPUTS(("x", int, trigger, QUEUE(4, drop_oldest)), ("target", int, latest, INIT(0))),
                      OUTPUTS(("y", int)));
FW_REGISTER_DRIVER(setpoint_src, OUTPUTS(("out", int)));
FW_REGISTER_ALGORITHM(state_out, INPUTS(("x", int, trigger, QUEUE(8, drop_oldest))));
FW_REGISTER_ALGORITHM(pid_slow, INPUTS(("x", int, trigger, QUEUE(4, drop_oldest))), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM_CLASS(Motor, OUTPUTS(("out", int)),
                            ON(("cmd", int, trigger, QUEUE(4, drop_oldest)), &Motor::on_cmd, EMITS("out")),
                            SAFE_STOP(&Motor::safe_stop, EMITS("out")));
FW_REGISTER_DRIVER(noise_src, OUTPUTS(("out", int)));
FW_REGISTER_ALGORITHM(noise_work, INPUTS(("x", int, trigger, QUEUE(8, drop_oldest))));
FW_REGISTER_DRIVER(holder_src, OUTPUTS(("out", int)));
FW_REGISTER_ALGORITHM(holder, INPUTS(("x", int, trigger, QUEUE(2, drop_oldest))), RESOURCES(("bus", Bus, write)));

namespace {

// ---- Noise outside the box: one thread per CPU, burning and sweeping memory ----

class Noise {
public:
    void start() {
        stop_ = false;
        const unsigned n = std::max(1u, std::thread::hardware_concurrency());
        for (unsigned i = 0; i < n; ++i)
            threads_.emplace_back([this, i] {
                fb::name_thread("bench:noise-" + std::to_string(i));
                std::vector<char> mem(4u << 20);
                std::size_t at = 0;
                while (!stop_.load(std::memory_order_relaxed)) {
                    fb::burn_cpu(500'000);
                    for (std::size_t k = 0; k < 256; ++k, at = (at + 4096) % mem.size()) mem[at] = char(at);
                }
            });
    }
    void stop() {
        stop_ = true;
        for (auto& t : threads_) t.join();
        threads_.clear();
    }
    ~Noise() {
        if (!threads_.empty()) stop();
    }

private:
    std::atomic<bool> stop_{false};
    std::vector<std::thread> threads_;
};

// ---- The cases ----

struct Options {
    std::vector<int> rates{100, 500, 1000};
    std::vector<std::string> cases{"G0", "G1", "G2", "G3", "G4", "G5", "G6", "G7", "G8"};
    double seconds = 3;
    std::uint64_t cycles = 0;  // instead of seconds when set
    double warmup_s = 0.5;
};

std::uint64_t cycles_for(const Options& o, int hz) {
    return o.cycles ? o.cycles : std::max<std::uint64_t>(10, static_cast<std::uint64_t>(o.seconds * hz));
}

std::string latency_json(const fw::LatencyStats& l) {
    return fb::Json::Object()
        .add("count", l.count)
        .add("mean_ns", std::int64_t(l.mean.count()))
        .add("p95_ns", std::int64_t(l.p95.count()))
        .add("max_ns", std::int64_t(l.max.count()))
        .str();
}

std::string fw_stats_json(const fw::GroupStats& g) {
    return fb::Json::Object()
        .add("cycles", g.cycles)
        .add("late_starts", g.late_starts)
        .add("overruns", g.overruns)
        .add("skipped", g.skipped)
        .raw("start_delay", latency_json(g.start_delay))
        .raw("cycle_time", latency_json(g.cycle_time))
        .add("longest_gap_ns", std::int64_t(g.longest_gap.count()))
        .str();
}

std::string slot_json(const Slot& s) {
    const fb::RusageProbe f = s.last_ru - s.first_ru;
    const std::int64_t cpu_ns = f.user_ns + f.system_ns;
    const std::uint64_t cyc = s.measured.load();
    const double span_s = double(cyc) * double(s.period_ns) / 1e9;
    return fb::Json::Object()
        .add("period_ns", s.period_ns)
        .add("cycles", cyc)
        .raw("start_delay", s.start_delay.json())
        .raw("chain_latency", s.chain.json())
        .raw("inter_cycle_gap", s.gap.json())
        .add("late_starts", s.start_delay.above(s.period_ns / 10))
        .add("thread_cpu_ms_per_s", span_s > 0 ? double(cpu_ns) / 1e6 / span_s : 0.0)
        .add("thread_cpu_us_per_cycle", cyc > 0 ? double(cpu_ns) / 1e3 / double(cyc) : 0.0)
        .add("minflt", f.minflt)
        .add("majflt", f.majflt)
        .add("nivcsw", f.nivcsw)
        .add("p9999_meaningful", cyc >= 10000)
        .add("phase", s.phase_source)
        .str();
}

// Whether this process may use the priority settings p (tried on a short-lived thread; mlockall is not tried, it
// would stay for the cases after: its limit is read instead). Empty when it may.
std::string may_use(const fw::BoxPriority& p) {
#if !defined(__linux__)
    if (p.realtime || !p.cpus.empty() || p.lock_memory) return "realtime, cpus and lock_memory are Linux only";
#endif
    fw::BoxPriority tried = p;
    tried.lock_memory = false;
    if (tried.set()) {
#if defined(__linux__)
        std::string why = fw::prepare_priority(tried);
#else
        // fw's apply_priority sets the whole process's nice off Linux: do not try it on this process
        std::string why = (p.nice && *p.nice < 0 && geteuid() != 0) ? "a negative nice needs root here" : "";
#endif
        if (!why.empty()) return why;
    }
    if (p.lock_memory) {
        rlimit rl{};
        getrlimit(RLIMIT_MEMLOCK, &rl);
        if (rl.rlim_cur != RLIM_INFINITY)
            return "lock_memory needs an unlimited memlock limit (Docker: --ulimit memlock=-1)";
    }
    return {};
}

int last_cpu() {
    const unsigned n = std::thread::hardware_concurrency();
    return n ? int(n) - 1 : 0;
}

std::string g0_delay;  // G0's start_delay line, to print

// G0: the OS's own wake-up latency at this rate, on a thread like the group's
std::string os_baseline(int hz, std::uint64_t cycles, bool rt, std::string& sched) {
    Slot s;
    s.reset(1'000'000'000 / hz);
    sched = "SCHED_OTHER";
    std::thread t([&] {
        fb::name_thread("bench:cyclic");
#if defined(__linux__)
        if (rt) {
            sched_param sp{};
            sp.sched_priority = 80;
            if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp) == 0) sched = "SCHED_FIFO 80";
        }
#else
        (void)rt;
#endif
        const std::int64_t p = s.period_ns;
        std::int64_t next = fb::mono_ns() + p, last = 0;
        const auto warm = static_cast<std::uint64_t>(hz / 2);
        for (std::uint64_t i = 0; i < cycles + warm; ++i) {
            fb::sleep_until_ns(next);
            const std::int64_t start = fb::mono_ns();
            if (i == warm) s.first_ru = fb::probe_rusage(true);
            if (i >= warm) {
                s.start_delay.record(start - next);
                if (last) s.gap.record(start - last);
                fb::burn_cpu(work_ns.load());
                s.chain.record(fb::mono_ns() - start);
                s.measured.fetch_add(1);
            }
            last = start;
            next += p;
            if (next < fb::mono_ns()) next = fb::mono_ns() + p;
        }
        s.last_ru = fb::probe_rusage(true);
    });
    t.join();
    g0_delay = s.start_delay.line();
    return slot_json(s);
}

// The graph of a case: the loop (ArmA -> pid -> MotorA -> ArmA) as group "loop"; with G6 the second loop and the
// holder; with noise the box's noise blocks
fw::GraphSpec loop_graph(const std::string& c, int hz) {
    fw::GraphSpec g;
    auto& box = g.box("box");
    box.workers = 2;
    const bool g6 = c == "G6", g7 = c == "G7";
    if (g6) box.resources["bus"].type = "bench/GroupBus";
    g.add("arm", "ArmA").add("pid", g6 ? "pid_bus" : g7 ? "pid_setpoint" : "pid").add("m", "Motor");
    if (g6) g.connect("bus", "pid.bus");
    g.connect("arm.joints", "pid.x").connect("pid.y", "m.cmd").connect("m.out", "arm.cmd");
    fw::GraphSpec::Group loop;
    loop.name = "loop";
    loop.period = fw::Duration(std::chrono::nanoseconds(1'000'000'000 / hz));
    loop.blocks = {"arm", "pid", "m"};
    loop.jitter_warn = 1e6;  // no late-start warnings from the box: they would only add noise to the output
    if (c == "G4" || c == "G5" || g7 || c == "G8") loop.rt_priority = 80;
    if (c == "G5") {
        loop.cpu = last_cpu();
        box.priority.lock_memory = true;
    }
    if (c == "G3") box.priority.nice = -10;
    if (g7) {
        box.priority.cpus = {last_cpu()};
        loop.cpu = last_cpu();
        g.add("target", "setpoint_src").connect("target.out", "pid.target");
    }
    if (c == "G8") g.add("state", "state_out").connect("pid.y", "state.x");
    if (g6) {
        loop.rt_priority = 85;
        g.add("arm_b", "ArmB").add("pid_b", "pid_slow").add("m_b", "Motor");
        g.connect("arm_b.joints", "pid_b.x").connect("pid_b.y", "m_b.cmd").connect("m_b.out", "arm_b.cmd");
        fw::GraphSpec::Group slow;
        slow.name = "slow";
        slow.period = fw::Duration(10ms);
        slow.blocks = {"arm_b", "pid_b", "m_b"};
        slow.jitter_warn = 1e6;
        slow.rt_priority = 70;
        g.groups.push_back(slow);
        g.add("hsrc", "holder_src").add("hold", "holder");
        g.connect("hsrc.out", "hold.x").connect("bus", "hold.bus");
    }
    g.groups.push_back(loop);
    if (c != "G1") {
        g.add("nsrc", "noise_src").add("nwork", "noise_work");
        g.connect("nsrc.out", "nwork.x");
    }
    return g;
}

fw::BoxPriority needs(const std::string& c) {
    fw::BoxPriority p;
    if (c == "G3") p.nice = -10;
    if (c == "G4" || c == "G6" || c == "G8") p.realtime = 85;
    if (c == "G5" || c == "G7") {
        p.realtime = 80;
        p.cpus = {last_cpu()};
        p.lock_memory = c == "G5";
    }
    return p;
}

const fw::GroupStats* group_of(const fw::BoxStats& s, const std::string& name) {
    for (const auto& g : s.groups)
        if (g.name == name) return &g;
    return nullptr;
}

// Runs a case's box until the loop has measured `cycles` cycles (or twice the time that should take)
std::string run_box(const std::string& c, int hz, const Options& o, std::string& error) {
    const std::uint64_t cycles = cycles_for(o, hz);
    slots[0].reset(1'000'000'000 / hz, cycles + 16);
    slots[1].reset(10'000'000, cycles_for(o, 100) * 2 + 16);
    const fw::GraphSpec g = loop_graph(c, hz);
    fw::Container box(g, {nullptr, {}});
    if (!box.validate().ok()) {
        error = "the graph does not validate";
        return {};
    }
    if (box.configure() != fw::Result::ok || box.activate() != fw::Result::ok) {
        error = "configure / activate failed";
        box.shutdown();
        return {};
    }
    std::this_thread::sleep_for(std::chrono::duration<double>(o.warmup_s));
    slots[0].measuring = true;
    slots[1].measuring = true;
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::duration<double>(2.0 * double(cycles) / hz + 5.0);
    std::vector<std::int64_t> dues;  // the box's soonest cycle, sampled: the loops' schedule phases
    while (slots[0].measured.load(std::memory_order_acquire) < cycles && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(7));  // not a multiple of the periods
        if (const auto due = box.next_due()) dues.push_back(due->ns);
    }
    slots[0].measuring = false;
    slots[1].measuring = false;
    const fw::BoxStats st = box.stats();
    box.deactivate();
    box.shutdown();
    // A loop's phase: the one most samples show (modulo its period), among the samples left after those of the
    // loops before it; at least 3 of them
    auto phase_of = [&](const Slot& s, const std::vector<std::int64_t>& v) -> std::optional<std::int64_t> {
        std::map<std::int64_t, int> n;
        for (std::int64_t x : v) ++n[s.mod(x)];
        std::int64_t at = 0;
        int seen = 0;
        for (const auto& [ph, k] : n)
            if (k > seen) seen = k, at = ph;
        if (seen < 3) return std::nullopt;
        return at;
    };
    const auto phase0 = phase_of(slots[0], dues);
    slots[0].settle_start_delay(phase0);
    if (c == "G6") {
        std::vector<std::int64_t> rest;
        for (std::int64_t x : dues)
            if (!phase0 || slots[0].mod(x) != *phase0) rest.push_back(x);
        slots[1].settle_start_delay(phase_of(slots[1], rest));
    }
#if defined(__linux__)
    if (c == "G5") munlockall();  // the cases after G5 run unlocked again
#endif
    fb::Json::Object m;
    m.add("rate_hz", hz).add("work_ns", work_ns.load()).raw("loop", slot_json(slots[0]));
    if (const auto* gs = group_of(st, "loop")) m.raw("fw_stats", fw_stats_json(*gs));
    if (c == "G6") {
        m.raw("slow_loop", slot_json(slots[1]));
        if (const auto* gs = group_of(st, "slow")) m.raw("slow_fw_stats", fw_stats_json(*gs));
    }
    if (slots[0].measured.load() < cycles)
        error = "measured " + std::to_string(slots[0].measured.load()) + " of " + std::to_string(cycles) + " cycles";
    return m.str();
}

std::vector<std::string> split(const std::string& s) {
    std::vector<std::string> out;
    std::stringstream in(s);
    for (std::string x; std::getline(in, x, ',');)
        if (!x.empty()) out.push_back(x);
    return out;
}

}  // namespace

int main(int argc, char** argv) {
    Options o;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const char* v = i + 1 < argc ? argv[i + 1] : nullptr;
        if (!v) {
            std::fprintf(stderr, "bench_group_rt: %s needs a value\n", a.c_str());
            return 2;
        }
        ++i;
        if (a == "--profile") {
            o.seconds = !std::strcmp(v, "standard") ? 40 : 3;
        } else if (a == "--rates") {
            o.rates.clear();
            for (const auto& r : split(v)) o.rates.push_back(std::atoi(r.c_str()));
        } else if (a == "--cases") {
            o.cases = split(v);
        } else if (a == "--seconds") {
            o.seconds = std::atof(v);
        } else if (a == "--cycles") {
            o.cycles = std::strtoull(v, nullptr, 10);
        } else if (a == "--work-us") {
            work_ns = std::int64_t(std::atof(v) * 1000);
        } else {
            std::fprintf(stderr, "bench_group_rt: unknown option %s\n", a.c_str());
            return 2;
        }
    }
    fb::name_thread("bench:main");
    fb::Report rep("bench_group_rt");
    if (!fb::release_build()) rep.note("not a Release build: numbers are not comparable");
    rep.note(
        "start_delay is measured against the group's schedule from its first measured cycle; fw_stats is the "
        "box's own GroupStats (mean / p95 / max)");
    int failed = 0;
    Noise noise;
    for (int hz : o.rates) {
        if (hz <= 0) continue;
        for (const auto& c : o.cases) {
            const std::string name = c + "_" + std::to_string(hz) + "hz";
            if (c.size() != 2 || c[0] != 'G' || c[1] < '0' || c[1] > '8') {
                std::fprintf(stderr, "bench_group_rt: no case %s (G0 .. G8)\n", c.c_str());
                return 2;
            }
            if (c != "G0" && c != "G1" && c != "G2")
                if (const std::string why = may_use(needs(c)); !why.empty()) {
                    std::printf("%-12s skipped: %s\n", name.c_str(), why.c_str());
                    rep.skip_case(name, why, "group_rt");
                    continue;
                }
            if (c != "G1") noise.start();
            std::string metrics, error;
            if (c == "G0") {
                std::string sched;
                metrics = fb::Json::Object()
                              .add("rate_hz", hz)
                              .add("work_ns", work_ns.load())
                              .raw("loop", os_baseline(hz, cycles_for(o, hz), may_use(needs("G4")).empty(), sched))
                              .add("sched", sched)
                              .str();
                std::printf("%-12s %s\n", name.c_str(), sched.c_str());
                std::printf("%-12s start_delay %s\n", name.c_str(), g0_delay.c_str());
            } else {
                metrics = run_box(c, hz, o, error);
            }
            if (c != "G1") noise.stop();
            if (metrics.empty()) {
                ++failed;
                std::printf("%-12s FAILED: %s\n", name.c_str(), error.c_str());
                rep.skip_case(name, "failed: " + error, "group_rt");
                continue;
            }
            if (!error.empty()) rep.note(name + ": " + error);
            if (c != "G0") {
                std::printf("%-12s start_delay %s\n%-12s chain       %s\n", name.c_str(),
                            slots[0].start_delay.line().c_str(), "", slots[0].chain.line().c_str());
            }
            rep.add_case(name, metrics, "group_rt");
        }
    }
    rep.emit();
    return failed ? 1 : 0;
}
