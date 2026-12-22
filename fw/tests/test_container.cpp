// Container: load-time checks, scheduler semantics and lifecycle with drain.

#include <algorithm>
#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "check.hpp"
#include "fw/fw.hpp"
#include "../src/stats.hpp"

using namespace std::chrono_literals;

namespace {

// ---- recording helpers ----
struct Record {
    std::mutex mu;
    std::vector<int> values;
    std::vector<std::int64_t> stamps;
    std::vector<std::string> events;
    void add(int v, fw::Time t = {}) {
        std::lock_guard<std::mutex> lk(mu);
        values.push_back(v);
        stamps.push_back(t.ns);
    }
    void event(std::string e) {
        std::lock_guard<std::mutex> lk(mu);
        events.push_back(std::move(e));
    }
    void clear() {
        std::lock_guard<std::mutex> lk(mu);
        values.clear();
        stamps.clear();
        events.clear();
    }
    std::vector<int> get() {
        std::lock_guard<std::mutex> lk(mu);
        return values;
    }
};
Record rec;

struct Logs {
    std::mutex mu;
    std::vector<std::string> lines;
    fw::LogSink sink() {
        return [this](fw::Severity, const std::string& m) {
            std::lock_guard<std::mutex> lk(mu);
            lines.push_back(m);
        };
    }
    bool contains(const std::string& s) {
        std::lock_guard<std::mutex> lk(mu);
        for (const auto& l : lines)
            if (l.find(s) != std::string::npos) return true;
        return false;
    }
};

fw::Container::Options opts(Logs& logs) { return {nullptr, logs.sink()}; }

template <class T>
fw::Msg<T> msg(T v, std::int64_t stamp = 0) {
    return fw::make_msg(std::move(v), fw::Time{stamp});
}

// ---- blocks ----
std::atomic<int> drv_count{0};
void counter_drv(fw::DriverContext& ctx) {
    for (int i = 1; i <= drv_count && ctx.ok(); ++i) ctx.emit("out", i, fw::Time{i * 1000});
    while (ctx.sleep_for(5ms)) {}
}

std::atomic<bool> release_stuck{false};
void stuck_drv(fw::DriverContext&) {
    while (!release_stuck) std::this_thread::sleep_for(5ms);
}

void double_it(const int& x, int& y) { y = 2 * x; }
void sink(Msg<int> x) { rec.add(*x, x.stamp()); }
void gated(const int& x, const int& gate, int& y) { y = x + gate; }
void opt_gated(const int& x, fw::Optional<const int&> gate, int& y) { y = gate ? x + *gate : -x; }
void even_only(const int& x, fw::Optional<int>& y) {
    if (x % 2 == 0) y = x;
}
void thrower(const int& x, int& y) {
    if (x == 3) throw std::runtime_error("bad sample");
    y = x;
}

std::atomic<int> active_now{0}, active_max{0};
void track_slow(int ms) {
    int n = ++active_now;
    int m = active_max;
    while (n > m && !active_max.compare_exchange_weak(m, n)) {}
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
    --active_now;
}
void slow_serial(const int& x, int& y) {
    track_slow(20);
    y = x;
}
void slow_reentrant(const int& x, int& y) {
    track_slow(20);
    y = x;
}
void slow_sink(const int& x) {
    std::this_thread::sleep_for(10ms);
    rec.add(x);
}
void stream_src(const int& x, int& y) { y = x; }

struct TwoHandlers {
    void on_a(const int& a, const int& map, int& ra) { ra = a + map; }
    void on_b(const int& b, int& rb) { rb = b; }
};

struct Order {
    void on_p(const int& p) {
        if (p == 0) std::this_thread::sleep_for(50ms);  // hold the block while the others arrive
        rec.add(100 + p);
    }
    void on_q(const int& q) { rec.add(200 + q); }
};

struct Ticker {
    int n = 0;
    void operator()(int& out) { out = ++n; }
};

struct TimedFusion {
    int n = 0;
    void on_meas(const int& m) { n += m; }
    void on_timer(fw::Optional<int>& out) {
        if (n) out = n;
    }
};

struct Life {
    int calls = 0;
    void operator()(const int& x, int& y) {
        y = x + (++calls) * 0;
        rec.event("run " + std::to_string(calls));
    }
    void on_configure() { rec.event("configure"); }
    void on_activate() { rec.event("activate"); }
    void on_deactivate() { rec.event("deactivate"); }
    void on_cleanup() { rec.event("cleanup"); }
};

struct Blocker {
    void on_fast(const int&) {}
    void on_slow(const int&) { std::this_thread::sleep_for(30ms); }
};

// cycle helpers
void fwd(const int& x, int& y) { y = x; }
void fwd_latest(const int& x, const int& fb, int& y) { y = x + fb; }
void fwd_latest_init(const int& x, const int& fb, int& y) { y = x + fb; }
void fwd_latest_opt(const int& x, fw::Optional<const int&> fb, int& y) { y = x + (fb ? *fb : 0); }
void sync_pair(const int& a, const int& b, int& y) { y = a + b; }

struct Split {  // on_in emits out; on_fb consumes feedback and emits nothing
    void on_in(const int& x, int& out) { out = x; }
    void on_fb(const int&) {}
};

std::atomic<int> processed{0};
void count_sink(const int&) { ++processed; }

struct UnboundedPair {
    void on_a(const int&) {}
    void on_b(const int&) {}
};

struct ThrowsOnStop {
    void operator()(const int&) {}
    void on_deactivate() { throw std::runtime_error("cannot release device"); }
};

struct StrictBlocker {
    void on_fast(const int&) {}
    void on_slow(const int&) { std::this_thread::sleep_for(30ms); }
};

struct NeedsParam {
    void operator()(const int& x, const int& p, int& y) { y = x + p; }
    void on_configure(const int&) {}
};

}  // namespace

FW_REGISTER_DRIVER(counter_drv, OUTPUTS(("out", int, STREAM(64))));
FW_REGISTER_DRIVER(stuck_drv, OUTPUTS(("out", int)));
FW_REGISTER_ALGORITHM(double_it, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM(sink, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))));
FW_REGISTER_ALGORITHM(gated, INPUTS(("x", int, trigger, QUEUE(4, drop_oldest)), ("gate", int, latest)),
                      OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM(opt_gated, INPUTS(("x", int, trigger), ("gate", int, latest)), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM(even_only, INPUTS(("x", int, trigger, QUEUE(16, drop_oldest))), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM(thrower, INPUTS(("x", int, trigger, QUEUE(16, drop_oldest))), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM(slow_serial, INPUTS(("x", int, trigger, QUEUE(16, drop_oldest))), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM(slow_reentrant, INPUTS(("x", int, trigger, QUEUE(16, drop_oldest))), OUTPUTS(("y", int)),
                      OPTIONS(FW_REENTRANT));
FW_REGISTER_ALGORITHM(slow_sink, INPUTS(("x", int, trigger, QUEUE(2, drop_newest))));
FW_REGISTER_ALGORITHM(stream_src, INPUTS(("x", int, trigger, QUEUE(128, drop_oldest))),
                      OUTPUTS(("y", int, STREAM(100))));
FW_REGISTER_ALGORITHM_CLASS(TwoHandlers, INPUTS(("map", int, latest)), OUTPUTS(("ra", int), ("rb", int)),
                            ON(("a", int, trigger), &TwoHandlers::on_a, USES("map"), EMITS("ra")),
                            ON(("b", int, trigger), &TwoHandlers::on_b, EMITS("rb")));
FW_REGISTER_ALGORITHM_CLASS(Order, ON(("p", int, trigger, QUEUE(4, drop_oldest)), &Order::on_p),
                            ON(("q", int, trigger, QUEUE(4, drop_oldest)), &Order::on_q));
FW_REGISTER_ALGORITHM_CLASS(Ticker, OUTPUTS(("out", int)), PERIOD(10ms));
FW_REGISTER_ALGORITHM_CLASS(TimedFusion, OUTPUTS(("out", int)),
                            ON(("meas", int, trigger, QUEUE(16, drop_oldest)), &TimedFusion::on_meas),
                            ON_PERIOD(10ms, &TimedFusion::on_timer, EMITS("out")));
FW_REGISTER_ALGORITHM_CLASS(Life, INPUTS(("x", int, trigger)), OUTPUTS(("y", int)), ON_CONFIGURE(&Life::on_configure),
                            ON_ACTIVATE(&Life::on_activate), ON_DEACTIVATE(&Life::on_deactivate),
                            ON_CLEANUP(&Life::on_cleanup));
FW_REGISTER_ALGORITHM_CLASS(Blocker, ON(("fast", int, trigger, QUEUE(64, drop_oldest)), &Blocker::on_fast),
                            ON(("slow", int, trigger), &Blocker::on_slow));
FW_REGISTER_ALGORITHM(fwd, INPUTS(("x", int, trigger)), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM(fwd_latest, INPUTS(("x", int, trigger), ("fb", int, latest)), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM(fwd_latest_init, INPUTS(("x", int, trigger), ("fb", int, latest, INIT(0))), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM(fwd_latest_opt, INPUTS(("x", int, trigger), ("fb", int, latest)), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM(sync_pair, INPUTS(("a", int, sync), ("b", int, sync)), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM_CLASS(Split, OUTPUTS(("out", int)), ON(("in", int, trigger), &Split::on_in, EMITS("out")),
                            ON(("fb", int, trigger), &Split::on_fb));
FW_REGISTER_ALGORITHM(count_sink, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))));
FW_REGISTER_ALGORITHM_CLASS(UnboundedPair, ON(("a", int, trigger, MAX_WAIT(fw::unbounded)), &UnboundedPair::on_a),
                            ON(("b", int, trigger), &UnboundedPair::on_b));
FW_REGISTER_ALGORITHM_CLASS(ThrowsOnStop, INPUTS(("x", int, trigger)), ON_DEACTIVATE(&ThrowsOnStop::on_deactivate));
FW_REGISTER_ALGORITHM_CLASS(StrictBlocker,
                            ON(("fast", int, trigger, QUEUE(64, drop_oldest), MAX_WAIT(5ms)), &StrictBlocker::on_fast),
                            ON(("slow", int, trigger), &StrictBlocker::on_slow));
FW_REGISTER_ALGORITHM_CLASS(NeedsParam, INPUTS(("x", int, trigger), ("p", int, latest)), OUTPUTS(("y", int)),
                            ON_CONFIGURE(&NeedsParam::on_configure, USES("p")));

namespace {

bool has(const std::vector<std::string>& v, const std::string& s) {
    for (const auto& x : v)
        if (x.find(s) != std::string::npos) return true;
    return false;
}

const fw::PortStats* port(const fw::BoxStats& s, const std::string& block, const std::string& name) {
    for (const auto& p : s.ports)
        if (p.block == block && p.port == name) return &p;
    return nullptr;
}

std::uint64_t port_drops(const fw::BoxStats& s, const std::string& block, const std::string& name) {
    auto* p = port(s, block, name);
    return p ? p->dropped : ~0ull;
}

const fw::HandlerStats* handler(const fw::BoxStats& s, const std::string& block, const std::string& h) {
    for (const auto& x : s.handlers)
        if (x.block == block && x.handler == h) return &x;
    return nullptr;
}

}  // namespace

// ---------------- load-time checks ----------------

TEST_CASE(check_r1_trigger_cycle) {
    fw::GraphSpec g;
    g.add("a", "fwd").add("b", "fwd").connect("a.y", "b.x").connect("b.y", "a.x");
    auto r = fw::Container(g).validate();
    CHECK(has(r.errors, "R1: cycle without a latest connection"));
}

// What a rule marks on the graph
static bool marks_edge(const fw::LoadReport& r, const std::string& rule, const std::string& from,
                       const std::string& to) {
    for (const auto& d : r.diagnostics)
        if (d.where.rule == rule)
            for (const auto& e : d.where.edges)
                if (e.first == from && e.second == to) return true;
    std::printf("  %s does not mark %s -> %s\n", rule.c_str(), from.c_str(), to.c_str());
    return false;
}
static bool marks_port(const fw::LoadReport& r, const std::string& rule, const std::string& port) {
    for (const auto& d : r.diagnostics)
        if (d.where.rule == rule && std::find(d.where.ports.begin(), d.where.ports.end(), port) != d.where.ports.end())
            return true;
    std::printf("  %s does not mark %s\n", rule.c_str(), port.c_str());
    return false;
}

TEST_CASE(check_r2_latest_cycle) {
    fw::GraphSpec g;
    g.add("src", "fwd").add("a", "fwd_latest").add("b", "fwd");
    g.connect("src.y", "a.x").connect("a.y", "b.x").connect("b.y", "a.fb");
    auto r = fw::Container(g).validate();
    CHECK(r.errors.size() == 1 && has(r.errors, "R2: latest input 'a.fb' is on a cycle"));
    CHECK(marks_port(r, "R2", "a.fb"));
    CHECK(marks_edge(r, "R2", "b.y", "a.fb"));

    fw::GraphSpec g2 = g;
    g2.blocks[1].type = "fwd_latest_init";
    CHECK(fw::Container(g2).validate().ok());
    g2.blocks[1].type = "fwd_latest_opt";
    CHECK(fw::Container(g2).validate().ok());
}

TEST_CASE(check_cycles_per_handler) {
    // Split.on_fb emits nothing, so split -> b -> split.fb is not a trigger cycle (cycles are looked for per handler)
    fw::GraphSpec g;
    g.add("s", "Split").add("b", "fwd").connect("s.out", "b.x").connect("b.y", "s.fb");
    auto r = fw::Container(g).validate();
    CHECK(r.errors.empty());
}

TEST_CASE(check_edges) {
    fw::GraphSpec g;
    g.add("a", "fwd").add("b", "fwd").add("c", "fwd").add("d", "TwoHandlers");
    g.connect("a.y", "c.x").connect("b.y", "c.x");  // fan-in
    g.connect("a.nope", "b.x");                     // unknown port
    g.connect("a.y", "zz.x");                       // unknown block
    auto r = fw::Container(g).validate();
    CHECK(has(r.errors, "fan-in is not supported"));
    CHECK(has(r.errors, "has no output 'nope'"));
    CHECK(has(r.errors, "unknown block 'zz'"));

    fw::GraphSpec g2;
    g2.add("t", "Ticker").add("s", "sink").add("u", "slow_sink");
    g2.connect("t.out", "s.x");
    auto r2 = fw::Container(g2).validate();
    CHECK(r2.ok());
    CHECK(has(r2.warnings, "input 'u.x' is not connected"));
}

TEST_CASE(check_stream_and_r5_warnings) {
    fw::GraphSpec g;
    g.add("s", "stream_src").add("k", "slow_sink").connect("s.y", "k.x");
    auto r = fw::Container(g).validate();
    CHECK(has(r.warnings, "upstream declares STREAM(100)"));
    CHECK(marks_port(r, "stream_depth", "k.x"));
    CHECK(marks_edge(r, "stream_depth", "s.y", "k.x"));

    fw::GraphSpec g2;
    g2.add("src", "fwd").add("a", "fwd_latest_init").add("b", "fwd");
    g2.connect("src.y", "a.x").connect("a.y", "b.x").connect("b.y", "a.fb");
    auto r2 = fw::Container(g2).validate();
    CHECK(r2.ok() && has(r2.warnings, "R5: trigger input 'b.x' is on a cycle"));
    CHECK(marks_port(r2, "R5", "b.x"));
    CHECK(marks_edge(r2, "R5", "a.y", "b.x"));
}

TEST_CASE(check_m1_scope) {
    fw::GraphSpec g;
    g.add("p", "sync_pair").add("n", "NeedsParam");
    auto r = fw::Container(g).validate();
    CHECK(has(r.errors, "sync input 'a' is not connected"));
    // Unconnected and not a parameter port: no value when it configures
    CHECK(has(r.errors, "block 'n': ON_CONFIGURE (on_configure) uses latest input 'p', which has no value then"));
}

// ---------------- scheduling ----------------

TEST_CASE(driver_pipeline_and_stamps) {
    rec.clear();
    drv_count = 20;
    Logs logs;
    fw::GraphSpec g;
    g.add("drv", "counter_drv").add("dbl", "double_it").add("out", "sink");
    g.connect("drv.out", "dbl.x").connect("dbl.y", "out.x");
    fw::Container c(g, opts(logs));
    CHECK(c.configure() == fw::Result::ok);
    CHECK(c.activate() == fw::Result::ok);
    for (int i = 0; i < 200 && rec.get().size() < 20; ++i) std::this_thread::sleep_for(5ms);
    CHECK(c.deactivate() == fw::Result::ok);
    auto v = rec.get();
    CHECK(v.size() == 20);
    std::sort(v.begin(), v.end());
    CHECK(v.front() == 2 && v.back() == 40);
    std::lock_guard<std::mutex> lk(rec.mu);
    bool stamps_ok = true;
    for (std::size_t i = 0; i < rec.values.size(); ++i) stamps_ok &= rec.stamps[i] == rec.values[i] / 2 * 1000;
    CHECK(stamps_ok);  // outputs inherit the trigger's stamp through the chain
}

TEST_CASE(latest_gating_per_handler) {
    rec.clear();
    Logs logs;
    fw::GraphSpec g;
    g.add("g", "gated")
        .add("o", "opt_gated")
        .add("t", "TwoHandlers")
        .add("s1", "sink")
        .add("s2", "sink")
        .add("s3", "sink")
        .add("s4", "sink");
    g.connect("g.y", "s1.x").connect("o.y", "s2.x").connect("t.ra", "s3.x").connect("t.rb", "s4.x");
    fw::Container c(g, opts(logs));
    CHECK(c.configure() == fw::Result::ok);
    CHECK(c.activate() == fw::Result::ok);
    c.push("g.x", msg(1));
    c.push("o.x", msg(5));
    c.push("t.a", msg(7));
    c.push("t.b", msg(9));
    CHECK(c.wait_quiescent(1s));
    auto v = rec.get();
    std::sort(v.begin(), v.end());
    CHECK((v ==
           std::vector<int>{-5, 9}));  // gated waits; opt_gated runs with an empty value; on_b is not blocked by on_a
    c.push("g.gate", msg(10));
    c.push("t.map", msg(100));
    CHECK(c.wait_quiescent(1s));
    v = rec.get();
    std::sort(v.begin(), v.end());
    CHECK((v == std::vector<int>{-5, 9, 11, 107}));  // blocked items ran once their latest arrived
    CHECK(c.deactivate() == fw::Result::ok);
}

TEST_CASE(fifo_across_ports) {
    rec.clear();
    Logs logs;
    fw::GraphSpec g;
    g.add("o", "Order");
    fw::Container c(g, opts(logs));
    c.configure();
    c.activate();
    c.push("o.p", msg(0));  // holds the block for 50 ms
    std::this_thread::sleep_for(10ms);
    c.push("o.q", msg(1));
    c.push("o.p", msg(2));
    c.push("o.q", msg(3));
    CHECK(c.wait_quiescent(1s));
    CHECK((rec.get() == std::vector<int>{100, 201, 102, 203}));  // arrival order, not port order
    c.deactivate();
}

TEST_CASE(non_reentrant_and_reentrant) {
    Logs logs;
    for (const char* type : {"slow_serial", "slow_reentrant"}) {
        active_now = 0;
        active_max = 0;
        fw::GraphSpec g;
        g.box("box").workers = 4;
        g.add("w", type);
        fw::Container c(g, opts(logs));
        c.configure();
        c.activate();
        for (int i = 0; i < 6; ++i) c.push("w.x", msg(i));
        CHECK(c.wait_quiescent(2s));
        if (std::string(type) == "slow_serial") CHECK(active_max == 1);
        else CHECK(active_max > 1);
        c.deactivate();
    }
}

// Lockstep's wait (Container::wait_for_change, sim-protocol.md): woken when the box turns idle and by wake_waiter,
// not by a deadline; false at its deadline while ready() does not hold
TEST_CASE(wait_for_change_wakes) {
    rec.clear();
    Logs logs;
    fw::GraphSpec g;
    g.add("o", "Order");
    fw::Container c(g, opts(logs));
    CHECK(c.configure() == fw::Result::ok);
    CHECK(c.activate() == fw::Result::ok);
    const auto t0 = std::chrono::steady_clock::now();
    c.push("o.p", msg(0));  // holds the block for 50 ms
    // ready() reads what the handler wrote: what tells the waiter is the box turning idle afterwards
    CHECK(c.wait_for_change([&] { return rec.get().size() == 1; }, t0 + 5s));
    CHECK(std::chrono::steady_clock::now() - t0 < 2s);
    std::atomic<bool> told{false};
    std::thread other([&] {
        std::this_thread::sleep_for(20ms);
        told = true;
        c.wake_waiter();
    });
    const auto t1 = std::chrono::steady_clock::now();
    CHECK(c.wait_for_change([&] { return told.load(); }, t1 + 5s));
    CHECK(std::chrono::steady_clock::now() - t1 < 2s);
    other.join();
    const auto t2 = std::chrono::steady_clock::now();
    CHECK(!c.wait_for_change([] { return false; }, t2 + 30ms));
    CHECK(std::chrono::steady_clock::now() - t2 >= 30ms);
    c.deactivate();
}

TEST_CASE(queue_policy_and_stream) {
    rec.clear();
    Logs logs;
    fw::GraphSpec g;
    g.add("k", "slow_sink");
    fw::Container c(g, opts(logs));
    c.configure();
    c.activate();
    for (int i = 0; i < 6; ++i) c.push("k.x", msg(i));  // 1 running + depth 2, drop_newest
    CHECK(c.wait_quiescent(1s));
    auto s = c.stats();
    CHECK(port_drops(s, "k", "x") == 3);
    CHECK((rec.get() == std::vector<int>{0, 1, 2}));
    c.deactivate();

    rec.clear();
    fw::GraphSpec g2;
    g2.add("s", "stream_src").add("k", "sink");  // sink has no explicit depth here? it does (64); use double_it
    g2.blocks[1].type = "double_it";
    g2.add("o", "sink");
    g2.connect("s.y", "k.x").connect("k.y", "o.x");
    fw::Container c2(g2, opts(logs));
    c2.configure();
    c2.activate();
    for (int i = 0; i < 50; ++i) c2.push("s.x", msg(i));
    CHECK(c2.wait_quiescent(2s));
    CHECK(rec.get().size() == 50);
    CHECK(port_drops(c2.stats(), "k", "x") == 0);
    c2.deactivate();
}

TEST_CASE(stream_sets_default_depth) {
    fw::GraphSpec g;
    g.add("s", "stream_src").add("f", "fwd");  // fwd.x has no QUEUE: takes STREAM(100)
    g.connect("s.y", "f.x");
    Logs logs;
    fw::Container c(g, opts(logs));
    CHECK(c.validate().warnings.empty() || !has(c.validate().warnings, "STREAM"));
}

TEST_CASE(optional_output_and_exceptions) {
    rec.clear();
    Logs logs;
    fw::GraphSpec g;
    g.add("e", "even_only").add("t", "thrower").add("s1", "sink").add("s2", "sink");
    g.connect("e.y", "s1.x").connect("t.y", "s2.x");
    fw::Container c(g, opts(logs));
    c.configure();
    c.activate();
    for (int i = 1; i <= 5; ++i) {
        c.push("e.x", msg(i));
        c.push("t.x", msg(10 * i == 30 ? 3 : i));
    }
    CHECK(c.wait_quiescent(1s));
    auto v = rec.get();
    std::sort(v.begin(), v.end());
    CHECK((v == std::vector<int>{1, 2, 2, 4, 4, 5}));  // evens from e; t skipped the throwing sample
    auto s = c.stats();
    CHECK(handler(s, "t", "thrower")->exceptions == 1);
    CHECK(logs.contains("threw: bad sample"));
    c.deactivate();
}

TEST_CASE(period_handlers) {
    rec.clear();
    Logs logs;
    fw::GraphSpec g;
    g.add("t", "Ticker").add("f", "TimedFusion").add("s1", "sink").add("s2", "sink");
    g.connect("t.out", "s1.x").connect("f.out", "s2.x");
    fw::Container c(g, opts(logs));
    c.configure();
    c.activate();
    c.push("f.meas", msg(5));
    std::this_thread::sleep_for(120ms);
    c.deactivate();
    auto v = rec.get();
    CHECK(std::count(v.begin(), v.end(), 5) >= 3);  // ON_PERIOD output of TimedFusion
    CHECK(std::count(v.begin(), v.end(), 1) == 1);  // the Ticker counts up
    CHECK(v.size() >= 8);
}

// ---------------- lifecycle ----------------

TEST_CASE(deactivate_drains) {
    rec.clear();
    Logs logs;
    fw::GraphSpec g;
    g.add("w", "slow_serial").add("s", "sink").connect("w.y", "s.x");
    fw::Container c(g, opts(logs));
    c.configure();
    c.activate();
    for (int i = 0; i < 5; ++i) CHECK(c.push("w.x", msg(i)) == fw::PushResult::accepted);
    CHECK(c.push("w.nope", msg(1)) == fw::PushResult::no_such_port);
    CHECK(c.push("w.x", msg(1.5)) == fw::PushResult::type_mismatch);
    CHECK(c.deactivate() == fw::Result::ok);  // returns only after everything already in the box was processed
    CHECK(rec.get().size() == 5);
    CHECK(c.state() == fw::LifecycleState::inactive);
    CHECK(c.push("w.x", msg(9)) == fw::PushResult::not_active);
}

TEST_CASE(deactivate_discards_blocked) {
    rec.clear();
    Logs logs;
    fw::GraphSpec g;
    g.add("g", "gated").add("s", "sink").connect("g.y", "s.x");
    fw::Container c(g, opts(logs));
    c.configure();
    c.activate();
    c.push("g.x", msg(1));
    c.push("g.x", msg(2));
    CHECK(c.deactivate() == fw::Result::ok);
    CHECK(c.stats().discarded_blocked == 2);
    CHECK(port(c.stats(), "g", "x")->discarded == 2);  // counted on the port, by reason
    CHECK(logs.contains("discarded 2 blocked item(s)"));
}

TEST_CASE(stop_timeout_requires_restart) {
    Logs logs;
    fw::GraphSpec g;
    g.box("box").stop_timeout = 50ms;
    g.add("d", "stuck_drv").add("s", "sink").connect("d.out", "s.x");
    {
        fw::Container c(g, opts(logs));
        c.configure();
        c.activate();
        CHECK(c.deactivate() == fw::Result::restart_required);
        CHECK(c.state() == fw::LifecycleState::needs_restart);
        CHECK(logs.contains("did not return within stop_timeout"));
        CHECK(c.shutdown() == fw::Result::restart_required);
    }
    release_stuck = true;
}

TEST_CASE(lifecycle_order_and_clean_restart) {
    rec.clear();
    Logs logs;
    fw::GraphSpec g;
    g.add("l", "Life").add("s", "sink").connect("l.y", "s.x");
    fw::Container c(g, opts(logs));
    CHECK(c.configure() == fw::Result::ok);
    CHECK(c.activate() == fw::Result::ok);
    c.push("l.x", msg(1));
    c.push("l.x", msg(1));
    CHECK(c.deactivate() == fw::Result::ok);
    CHECK(c.activate() == fw::Result::ok);  // deactivate -> activate keeps block state
    c.push("l.x", msg(1));
    CHECK(c.deactivate() == fw::Result::ok);
    CHECK(c.cleanup() == fw::Result::ok);
    CHECK(c.configure() == fw::Result::ok);  // clean restart: a new instance
    CHECK(c.activate() == fw::Result::ok);
    c.push("l.x", msg(1));
    CHECK(c.shutdown() == fw::Result::ok);
    CHECK(c.state() == fw::LifecycleState::finalized);
    std::lock_guard<std::mutex> lk(rec.mu);
    const std::vector<std::string> expected = {"configure", "activate", "run 1",      "run 2",   "deactivate",
                                               "activate",  "run 3",    "deactivate", "cleanup", "configure",
                                               "activate",  "run 1",    "deactivate", "cleanup"};
    CHECK(rec.events == expected);
}

TEST_CASE(cross_handler_blocking_warning) {
    Logs logs;
    fw::GraphSpec g;
    g.box("box").stats_window = 300ms;
    g.add("b", "Blocker");
    fw::Container c(g, opts(logs));
    c.configure();
    c.activate();
    const auto end = std::chrono::steady_clock::now() + 1200ms;
    int k = 0;
    while (std::chrono::steady_clock::now() < end) {
        c.push("b.fast", msg(k));
        if (k % 20 == 0) c.push("b.slow", msg(k));
        ++k;
        std::this_thread::sleep_for(2ms);
    }
    c.deactivate();
    CHECK(logs.contains("on_fast(fast)"));
    CHECK(logs.contains("occupied by on_slow"));
    CHECK(handler(c.stats(), "b", "on_fast")->blocking_warnings >= 1);
}

// ---------------- regressions ----------------

TEST_CASE(detection_records_only_where_it_applies) {
    Logs logs;
    fw::GraphSpec g;
    g.box("box").workers = 4;
    g.add("single", "count_sink").add("re", "slow_reentrant").add("blk", "Blocker").add("ub", "UnboundedPair");
    fw::Container c(g, opts(logs));
    c.configure();
    c.activate();
    processed = 0;
    for (int i = 0; i < 20000; ++i) {
        c.push("single.x", msg(i));
        c.push("ub.a", msg(i));
    }
    for (int i = 0; i < 4; ++i) c.push("re.x", msg(i));
    CHECK(c.wait_quiescent(5s));
    auto s = c.stats();
    CHECK(!port(s, "single", "x")->blocking_detection && port(s, "single", "x")->detection_records == 0);
    CHECK(!port(s, "re", "x")->blocking_detection && port(s, "re", "x")->detection_records == 0);
    CHECK(!port(s, "ub", "a")->blocking_detection && port(s, "ub", "a")->detection_records == 0);
    CHECK(port(s, "ub", "b")->blocking_detection && port(s, "blk", "fast")->blocking_detection);
    c.deactivate();
}

TEST_CASE(push_is_synchronised_with_lifecycle) {
    Logs logs;
    fw::GraphSpec g;
    g.add("f", "fwd").add("k", "count_sink").connect("f.y", "k.x");
    g.blocks[0].queue["x"] = {64, fw::QueuePolicy::drop_oldest};
    fw::Container c(g, opts(logs));
    processed = 0;
    std::atomic<bool> stop{false};
    std::atomic<int> accepted{0};
    std::thread pusher([&] {
        int i = 0;
        while (!stop) {
            if (c.push("f.x", msg(i++)) == fw::PushResult::accepted) ++accepted;
            if (i % 64 == 0) std::this_thread::sleep_for(100us);
        }
    });
    std::uint64_t dropped = 0, discarded = 0;
    for (int round = 0; round < 20; ++round) {
        CHECK(c.configure() == fw::Result::ok);
        for (int k = 0; k < 3; ++k) {
            CHECK(c.activate() == fw::Result::ok);
            std::this_thread::sleep_for(2ms);
            CHECK(c.deactivate() == fw::Result::ok);
        }
        auto s = c.stats();  // statistics live until cleanup
        dropped += port(s, "f", "x")->dropped + port(s, "k", "x")->dropped;
        discarded += s.discarded_blocked;
        CHECK(c.cleanup() == fw::Result::ok);
    }
    stop = true;
    pusher.join();
    CHECK(accepted > 0);
    // Every accepted message was either processed or dropped by a full queue (counted); none slipped in
    // after draining began, and none was lost to cleanup.
    CHECK(processed + static_cast<int>(dropped) == accepted);
    CHECK(discarded == 0);
}

TEST_CASE(lifecycle_callback_exception_still_completes) {
    Logs logs;
    fw::GraphSpec g;
    g.add("t", "ThrowsOnStop");
    fw::Container c(g, opts(logs));
    c.configure();
    c.activate();
    CHECK(c.deactivate() == fw::Result::ok);  // cannot be rolled back: completes and reports the error
    CHECK(c.state() == fw::LifecycleState::inactive);
    CHECK(handler(c.stats(), "t", "on_deactivate")->exceptions == 1);
    CHECK(logs.contains("cannot release device"));
}

// ---------------- latency statistics and lock-free reads ----------------

TEST_CASE(histogram_percentiles) {
    fw::internal::Histogram h;
    for (int ms = 1; ms <= 100; ++ms) h.record(ms * 1000000LL);
    auto s = h.snapshot();
    CHECK(s.count == 100);
    CHECK(s.max == 100ms);
    CHECK(s.mean > 49ms && s.mean < 52ms);
    CHECK(s.p95 > 84ms && s.p95 <= 100ms);  // within the 12% bucket resolution of 95 ms
    fw::internal::Histogram one;
    one.record(7000000);
    CHECK(one.snapshot().p95 == one.snapshot().max);  // a single sample: p95 is the maximum
}

TEST_CASE(wait_and_blocked_latency) {
    Logs logs;
    fw::GraphSpec g;
    g.add("o", "Order").add("g", "gated").add("s", "sink").connect("g.y", "s.x");
    fw::Container c(g, opts(logs));
    c.configure();
    c.activate();
    c.push("o.p", msg(0));  // holds the block for 50 ms
    std::this_thread::sleep_for(5ms);
    c.push("o.q", msg(1));  // waits behind it while runnable
    c.push("g.x", msg(1));  // blocked until the gate arrives
    std::this_thread::sleep_for(30ms);
    c.push("g.gate", msg(2));
    CHECK(c.wait_quiescent(1s));
    auto st = c.stats();
    auto* q = port(st, "o", "q");
    CHECK(q->wait.count == 1 && q->wait.max > 30ms && q->blocked.count == 0);
    auto* gx = port(st, "g", "x");
    CHECK(gx->blocked.count == 1 && gx->blocked.max >= 25ms);  // blocked time is separate from the wait
    CHECK(gx->wait.count == 1 && gx->wait.max < 25ms);
    c.deactivate();
}

TEST_CASE(output_data_age) {
    Logs logs;
    fw::GraphSpec g;
    g.add("f", "fwd").add("k", "count_sink").connect("f.y", "k.x");
    g.blocks[0].queue["x"] = {8, fw::QueuePolicy::drop_oldest};
    fw::Container c(g, opts(logs));
    c.configure();
    c.activate();
    const auto now = fw::SystemClock().now().ns;
    c.push("f.x", msg(1, now - 50000000));    // sampled 50 ms ago
    c.push("f.x", msg(2, now + 1000000000));  // stamp from a clock 1 s ahead
    CHECK(c.wait_quiescent(1s));
    const fw::OutputStats* out = nullptr;
    const auto st = c.stats();
    for (const auto& o : st.outputs)
        if (o.block == "f" && o.port == "y") out = &o;
    CHECK(out && out->sent == 2 && out->age.count == 1 && out->stamp_in_future == 1);
    CHECK(out->age.max >= 50ms && out->age.max < 200ms);
    c.deactivate();
}

TEST_CASE(stats_do_not_wait_for_the_scheduler) {
    Logs logs;
    fw::GraphSpec g;
    g.add("w", "slow_serial").add("s", "sink").connect("w.y", "s.x");
    fw::Container c(g, opts(logs));
    c.configure();
    c.activate();
    for (int i = 0; i < 8; ++i) c.push("w.x", msg(i));  // about 160 ms of work to drain
    std::thread stopper([&] { c.deactivate(); });
    std::this_thread::sleep_for(20ms);
    const auto t0 = std::chrono::steady_clock::now();
    auto st = c.stats();  // while deactivate is draining
    const auto dt = std::chrono::steady_clock::now() - t0;
    stopper.join();
    CHECK(dt < 20ms);
    CHECK(!st.handlers.empty());
}

// ---------------- detection minimum samples ----------------

namespace {
// A few fast items arriving while on_slow holds the block, once per round
void few_blocked_samples(fw::Container& c, const char* block, int rounds) {
    for (int r = 0; r < rounds; ++r) {
        c.push(std::string(block) + ".slow", msg(r));
        std::this_thread::sleep_for(5ms);
        for (int k = 0; k < 3; ++k) c.push(std::string(block) + ".fast", msg(k));
        std::this_thread::sleep_for(60ms);
    }
}
}  // namespace

TEST_CASE(default_wait_needs_min_samples) {
    for (std::size_t min_samples : {std::size_t{20}, std::size_t{5}}) {
        Logs logs;
        fw::GraphSpec g;
        g.box("box").stats_window = 50ms;
        g.box("box").detection_min_samples = min_samples;
        g.add("b", "Blocker");
        fw::Container c(g, opts(logs));
        c.configure();
        c.activate();
        few_blocked_samples(c, "b", 4);  // 12 blocked samples in total, a few per window
        std::this_thread::sleep_for(60ms);
        c.deactivate();
        const bool warned = logs.contains("occupied by on_slow");
        if (min_samples == 20) CHECK(!warned);        // too few samples to judge the default allowed wait
        else CHECK(warned && logs.contains("over"));  // accumulated across windows, then judged
    }
}

TEST_CASE(explicit_max_wait_judged_on_any_sample) {
    Logs logs;
    fw::GraphSpec g;
    g.box("box").stats_window = 50ms;  // detection_min_samples stays 20
    g.add("b", "StrictBlocker");
    fw::Container c(g, opts(logs));
    c.configure();
    c.activate();
    few_blocked_samples(c, "b", 1);
    std::this_thread::sleep_for(60ms);
    c.deactivate();
    CHECK(logs.contains("on_fast(fast) MAX_WAIT 5.0 ms"));
}

// ---------------- concurrent external input vs deactivate ----------------

TEST_CASE(many_pushers_do_not_delay_deactivate) {
    Logs logs;
    fw::GraphSpec g;
    g.box("box").workers = 4;
    g.add("f", "fwd").add("k", "count_sink").connect("f.y", "k.x");
    g.blocks[0].queue["x"] = {64, fw::QueuePolicy::drop_oldest};
    fw::Container c(g, opts(logs));
    processed = 0;
    std::atomic<bool> stop{false};
    std::atomic<int> accepted{0};
    std::vector<std::thread> pushers;
    for (int t = 0; t < 8; ++t)
        pushers.emplace_back([&] {
            int i = 0;
            while (!stop)
                if (c.push("f.x", msg(i++)) == fw::PushResult::accepted)
                    ++accepted;  // no pause: as busy as a multi-threaded executor gets
        });
    CHECK(c.configure() == fw::Result::ok);
    std::uint64_t dropped = 0;
    auto slowest = std::chrono::steady_clock::duration::zero();
    for (int round = 0; round < 10; ++round) {
        CHECK(c.activate() == fw::Result::ok);
        std::this_thread::sleep_for(5ms);
        const auto t0 = std::chrono::steady_clock::now();
        CHECK(c.deactivate() == fw::Result::ok);
        slowest = std::max(slowest, std::chrono::steady_clock::now() - t0);
    }
    auto s = c.stats();
    dropped = port(s, "f", "x")->dropped + port(s, "k", "x")->dropped;
    stop = true;
    for (auto& t : pushers) t.join();
    CHECK(slowest < 200ms);  // waits only for pushes already in flight, never for new ones
    CHECK(processed + static_cast<int>(dropped) == accepted);
    CHECK(s.discarded_blocked == 0);
    c.cleanup();
}

// Health written by concurrent handlers while stats() reads it without a lock
namespace {
struct Flapper {
    void operator()(fw::Context& ctx, const int& x) {
        ctx.report(x % 2 ? fw::Health::degraded : fw::Health::ok, x % 2 ? "odd " + std::to_string(x) : std::string());
    }
};
}  // namespace
FW_REGISTER_ALGORITHM_CLASS(Flapper, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))), OPTIONS(FW_REENTRANT));

TEST_CASE(health_written_while_read) {
    fw::GraphSpec g;
    g.box("box").workers = 4;
    g.add("f", "Flapper");
    fw::Container c(g, {nullptr, [](fw::Severity, const std::string&) {}});
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    std::atomic<bool> stop{false};
    std::atomic<int> reads{0};
    bool consistent = true;
    std::thread reader([&] {
        while (!stop) {
            const auto s = c.stats();
            for (const auto& h : s.health)
                if (h.block == "f" && (h.health == fw::Health::ok) != h.message.empty()) consistent = false;
            ++reads;
        }
    });
    // On a busy machine a new thread may not run for a while: the writes could all be done, and the reader told to
    // stop, before its first read (docs/plans/issues/2026-12-19-health-reader-never-ran.md)
    while (reads == 0) std::this_thread::yield();
    for (int k = 0; k < 2000; ++k) c.push("f.x", fw::make_msg(k, fw::Time{k}));
    CHECK(c.wait_quiescent(10s));
    c.push("f.x", fw::make_msg(7, fw::Time{9999}));
    CHECK(c.wait_quiescent(5s));
    stop = true;
    reader.join();
    CHECK(consistent);  // level and message always from the same report
    const auto s = c.stats();
    for (const auto& h : s.health)
        if (h.block == "f") CHECK(h.health == fw::Health::degraded && h.message == "odd 7");
    c.shutdown();
}

int main() { fwtest::exit_leaving_threads(fwtest::run_all()); }
