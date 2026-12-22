// Behavior blocks in the container: ticks from trigger / sync / wake inputs, latest inputs, outputs
// sent as leaves return, stamps, status; framework ticks and timers (real and simulated clocks, the clock jumping
// back); resources per tick (versioned published per leaf, writer_pref locked for the whole tick); lifecycle,
// deactivate's halt, EOS, restart, queue overflow; statistics, trace and key taps; the behavior messages' CDR.

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

#include "check.hpp"
#include "fw/fw.hpp"
#include "fw/graph_file.hpp"
#include "fw/tree_file.hpp"

#include <mcap/writer.hpp>

#include "../src/rec.hpp"

using namespace std::chrono_literals;
using fw::bt::Status;

namespace {

std::mutex mu;
std::vector<std::string> events;

void ev(const std::string& e) {
    std::lock_guard<std::mutex> lk(mu);
    events.push_back(e);
}
std::vector<std::string> all(const std::string& prefix = {}) {
    std::lock_guard<std::mutex> lk(mu);
    std::vector<std::string> r;
    for (const auto& e : events)
        if (e.compare(0, prefix.size(), prefix) == 0) r.push_back(e);
    return r;
}
void reset() {
    std::lock_guard<std::mutex> lk(mu);
    events.clear();
}
std::string joined(const std::string& prefix = {}) {
    std::string r;
    for (const auto& e : all(prefix)) r += (r.empty() ? "" : " ") + e;
    return r;
}
bool is(const std::string& prefix, const std::string& want) {
    const auto got = joined(prefix);
    if (got == want) return true;
    std::printf("    %s*: '%s', want '%s'\n", prefix.c_str(), got.c_str(), want.c_str());
    return false;
}
bool wait_until(const std::function<bool()>& pred, std::chrono::milliseconds timeout = 5000ms) {
    const auto end = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < end) {
        if (pred()) return true;
        std::this_thread::sleep_for(2ms);
    }
    return pred();
}
std::size_t count(const std::string& prefix) { return all(prefix).size(); }

struct Logs {
    std::mutex m;
    std::vector<std::string> lines;
    fw::LogSink sink() {
        return [this](fw::Severity, const std::string& s) {
            std::lock_guard<std::mutex> lk(m);
            lines.push_back(s);
        };
    }
    bool has(const std::string& part) {
        std::lock_guard<std::mutex> lk(m);
        for (const auto& l : lines)
            if (l.find(part) != std::string::npos) return true;
        std::printf("  missing log: %s\n", part.c_str());
        for (const auto& l : lines) std::printf("    have: %s\n", l.c_str());
        return false;
    }
};

std::string opt(fw::Optional<const int&> v) { return v ? std::to_string(*v) : std::string("-"); }

// ---- leaves ----
Status see(fw::Optional<const int&> a, fw::Optional<const int&> b, fw::Optional<const int&> c) {
    ev("see " + opt(a) + "," + opt(b) + "," + opt(c));
    return Status::SUCCESS;
}
Status twice(fw::Msg<int> x, int& y) {
    ev("twice " + std::to_string(*x) + "@" + std::to_string(x.stamp().ns));
    y = *x * 2;
    return Status::SUCCESS;
}
Status nonzero(fw::Optional<const int&> x) { return x && *x != 0 ? Status::SUCCESS : Status::FAILURE; }
std::atomic<int> slow_ms{0};
Status slow(fw::Optional<const int&> x) {
    std::this_thread::sleep_for(std::chrono::milliseconds(slow_ms.load()));
    ev("slow " + opt(x));
    return Status::SUCCESS;
}
Status boom() { throw std::runtime_error("boom"); }
Status mkstat(const int& x, fw::BtStatus& s) {
    s = fw::BtStatus{Status::SUCCESS, static_cast<std::uint64_t>(x), 0};
    return Status::SUCCESS;
}

struct Hold {  // RUNNING until `done` is true; halted sends cmd = -1
    Status start() {
        ev("start");
        return Status::RUNNING;
    }
    Status running(fw::Optional<const bool&> done) {
        ev(std::string("running ") + (done ? (*done ? "1" : "0") : "-"));
        return done && *done ? Status::SUCCESS : Status::RUNNING;
    }
    void halted(fw::Optional<int>& cmd) {
        ev("halted");
        cmd = -1;
    }
};

std::atomic<int> life_errors{0};
struct Life {  // lifecycle in order; reports error on the ticks while life_errors > 0
    void configure() { ev("life configure"); }
    void activate() { ev("life activate"); }
    void deactivate() { ev("life deactivate"); }
    void cleanup() { ev("life cleanup"); }
    Status tick(fw::Context& ctx) {
        ev("life tick");
        if (life_errors.load() > 0) {
            --life_errors;
            ctx.report(fw::Health::error, "lost the device");
        }
        return Status::SUCCESS;
    }
};

// Resources: a COW type (versioned) and a plain one (writer_pref)
using Tiles = fw::TiledMap<int, std::array<int, 4>>;
struct VMap {
    int writes = 0;
    Tiles tiles;
};
struct PMap {
    int writes = 0;
};

Status vwrite(fw::Write<VMap> m) {
    ++m->writes;
    m->tiles.edit(m->writes)[0] = m->writes;
    ev("vwrite " + std::to_string(m->writes));
    return Status::SUCCESS;
}
Status vread(fw::Read<VMap> m) {
    ev("vread " + std::to_string(m->writes));
    return Status::SUCCESS;
}
Status pwrite(fw::Write<PMap> m) {
    ev("tw start");
    std::this_thread::sleep_for(60ms);
    ++m->writes;
    ev("tw end");
    return Status::SUCCESS;
}

// ---- ordinary blocks ----
void ksink(fw::Msg<int> x) { ev("sink " + std::to_string(*x) + "@" + std::to_string(x.stamp().ns)); }
void ssink(fw::Msg<fw::BtStatus> s) {
    ev("status " + std::to_string(static_cast<int>(s->result)) + ":" + std::to_string(s->tick_seq) + ":" +
       std::to_string(s->root_ticks) + "@" + std::to_string(s.stamp().ns));
}
void pass(const int& x, int& y) { y = x; }
void outside(const int&, fw::Write<PMap> m) {
    ++m->writes;
    ev("outside");
}

}  // namespace

FW_REGISTER_TYPE(VMap, "bhv/VMap")
FW_COW_TYPE(VMap, writes, tiles);
FW_REGISTER_TYPE(PMap, "bhv/PMap")

FW_REGISTER_BT_ACTION(see, INPUTS(("a", int, latest), ("b", int, latest), ("c", int, latest)));
FW_REGISTER_BT_ACTION(twice, INPUTS(("x", int, latest)), OUTPUTS(("y", int)));
FW_REGISTER_BT_CONDITION(nonzero, INPUTS(("x", int, latest)));
FW_REGISTER_BT_ACTION(slow, INPUTS(("x", int, latest)));
FW_REGISTER_BT_ACTION(boom);
FW_REGISTER_BT_ACTION(mkstat, INPUTS(("x", int, latest)), OUTPUTS(("s", fw::BtStatus)));
FW_REGISTER_BT_ACTION_CLASS(Hold, INPUTS(("done", bool, latest)), OUTPUTS(("cmd", int)), ON_START(&Hold::start),
                            ON_RUNNING(&Hold::running, USES("done")), ON_HALTED(&Hold::halted, EMITS("cmd")));
FW_REGISTER_BT_ACTION_CLASS(Life, ON_TICK(&Life::tick), ON_CONFIGURE(&Life::configure), ON_ACTIVATE(&Life::activate),
                            ON_DEACTIVATE(&Life::deactivate), ON_CLEANUP(&Life::cleanup));
FW_REGISTER_BT_ACTION(vwrite, RESOURCES(("map", VMap, write)));
FW_REGISTER_BT_ACTION(vread, RESOURCES(("map", VMap, read)));
FW_REGISTER_BT_ACTION(pwrite, RESOURCES(("map", PMap, write)));
FW_REGISTER_ALGORITHM(ksink, INPUTS(("x", int, trigger)));
FW_REGISTER_ALGORITHM(ssink, INPUTS(("s", fw::BtStatus, trigger)));
FW_REGISTER_ALGORITHM(pass, INPUTS(("x", int, trigger)), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM(outside, INPUTS(("x", int, trigger)), RESOURCES(("map", PMap, write)));

namespace {

const char* kQ = "queue: { depth: 16, policy: drop_oldest }";

std::shared_ptr<const fw::TreeSpec> tree(const std::string& head, const std::string& root) {
    const std::string text = "version: 1\n" + head + "root:\n  " + root + "\n";
    auto r = fw::parse_tree_text(text, "/nonexistent", "trees/t.tree.yaml");
    for (const auto& e : r.errors) std::printf("    tree: %s\n", e.c_str());
    if (!r.tree) ++fwtest::failures();
    return r.tree;
}

// The tree as block "nav"; its outputs y / cmd / status go to sinks when it has them
fw::GraphSpec graph(const std::shared_ptr<const fw::TreeSpec>& t, bool y = true, bool cmd = false) {
    fw::GraphSpec g;
    g.box("box").workers = 4;
    g.add_tree("nav", t);
    g.add("st", "ssink").connect("nav.status", "st.s");
    if (y) g.add("k", "ksink").connect("nav.y", "k.x");
    if (cmd) g.add("kc", "ksink").connect("nav.cmd", "kc.x");
    return g;
}

struct Box {
    Logs logs;
    std::unique_ptr<fw::Container> c;
    explicit Box(fw::GraphSpec g, fw::Container::Options o = {}) {
        reset();
        o.log = logs.sink();
        c = std::make_unique<fw::Container>(std::move(g), std::move(o));
        const auto r = c->validate();
        for (const auto& e : r.errors) std::printf("    validate: %s\n", e.c_str());
        CHECK(r.ok());
        CHECK(c->configure() == fw::Result::ok);
        CHECK(c->activate() == fw::Result::ok);
    }
    ~Box() {
        if (c->state() == fw::LifecycleState::active) c->deactivate();
        if (c->state() == fw::LifecycleState::inactive) c->cleanup();
    }
    void push(const std::string& port, int v, std::int64_t stamp) { c->push(port, fw::make_msg(v, fw::Time{stamp})); }
    void push_bool(const std::string& port, bool v, std::int64_t stamp) {
        c->push(port, fw::make_msg(v, fw::Time{stamp}));
    }
    bool idle() { return c->wait_idle(5s); }
};

const fw::TreeStats* tree_stats(const fw::BoxStats& s, const std::string& b) {
    for (const auto& t : s.trees)
        if (t.block == b) return &t;
    return nullptr;
}
const fw::BlockHealth* health(const fw::BoxStats& s, const std::string& b) {
    for (const auto& h : s.health)
        if (h.block == b) return &h;
    return nullptr;
}

}  // namespace

TEST_CASE(trigger_ticks_send_outputs_with_the_data_stamp) {
    auto t = tree(
        std::string("inputs:\n  a: { type: fw/int32, mode: trigger, ") + kQ +
            " }\n  c: { type: fw/int32 }\n"
            "outputs:\n  y: { type: fw/int32 }\n",
        "Sequence: { children: [ { see: { a: \"{a}\", c: \"{c}\" } }, { twice: { x: \"{a}\", y: \"{y}\" } } ] }");
    Box b(graph(t));
    b.push("nav.c", 5, 1);  // latest: no tick
    b.push("nav.a", 1, 10);
    b.push("nav.a", 2, 20);
    CHECK(b.idle());
    CHECK(is("see", "see 1,-,5 see 2,-,5"));
    CHECK(is("sink", "sink 2@10 sink 4@20"));                // the leaf's output: the triggering data's stamp
    CHECK(is("status", "status 2:1:1@10 status 2:2:1@20"));  // SUCCESS once per round, tick 1 and 2
}

TEST_CASE(latest_inputs_count_once_per_tick) {
    auto t = tree(std::string("inputs:\n  a: { type: fw/int32, mode: trigger, ") + kQ + " }\n  c: { type: fw/int32 }\n",
                  "SkipUnlessUpdated: { entry: c, child: { see: { c: \"{c}\" } } }");
    Box b(graph(t, false));
    b.push("nav.c", 1, 1);
    b.push("nav.c", 2, 2);
    CHECK(b.idle());
    b.push("nav.a", 0, 3);  // c changed (twice): its child runs once, with the last value
    CHECK(b.idle());
    b.push("nav.a", 0, 4);  // no change: skipped, so no status
    CHECK(b.idle());
    b.push("nav.c", 3, 5);
    CHECK(b.idle());
    b.push("nav.a", 0, 6);
    CHECK(b.idle());
    CHECK(is("see", "see -,-,2 see -,-,3"));
    CHECK(is("status", "status 2:1:1@3 status 2:3:1@6"));
}

TEST_CASE(sync_groups_tick_once) {
    auto t = tree(
        "inputs:\n  l: { type: fw/int32, mode: sync }\n  r: { type: fw/int32, mode: sync }\nsync: { exact: true }\n",
        "see: { a: \"{l}\", b: \"{r}\" }");
    auto g = graph(t, false);
    g.add("pl", "pass").connect("pl.y", "nav.l");
    g.add("pr", "pass").connect("pr.y", "nav.r");
    Box b(std::move(g));
    b.push("pl.x", 1, 100);
    b.push("pr.x", 2, 100);
    b.push("pl.x", 3, 200);
    b.push("pr.x", 4, 200);
    CHECK(b.idle());
    CHECK(is("see", "see 1,2,- see 3,4,-"));
    CHECK(is("status", "status 2:1:1@100 status 2:2:1@200"));
}

TEST_CASE(framework_ticks_and_wake_inputs) {
    {  // AsyncSequence gives the flow back after each child: the framework ticks it again (now as stamp)
        auto t = tree(std::string("inputs:\n  a: { type: fw/int32, mode: trigger, ") + kQ + " }\n",
                      "AsyncSequence: { children: [ { see: { a: \"{a}\" } }, { see: { b: \"{a}\" } } ] }");
        Box b(graph(t, false));
        b.push("nav.a", 7, 10);
        CHECK(wait_until([] { return count("status") == 1; }));
        CHECK(b.idle());
        CHECK(is("see", "see 7,-,- see -,7,-"));
        const auto s = all("status");
        CHECK(s.size() == 1 && s[0].compare(0, 13, "status 2:2:2@") == 0 && s[0] != "status 2:2:2@10");
    }
    {  // a wake input ticks the tree: the result of what the tree started
        auto t = tree(std::string("inputs:\n  go: { type: fw/int32, mode: trigger, ") + kQ +
                          " }\n"
                          "  done: { type: fw/bool, mode: wake, " +
                          kQ + " }\noutputs:\n  cmd: { type: fw/int32 }\n",
                      "Hold: { done: \"{done}\", cmd: \"{cmd}\" }");
        Box b(graph(t, false, true));
        b.push("nav.go", 1, 10);
        CHECK(b.idle());
        CHECK(is("start", "start"));
        b.push_bool("nav.done", false, 20);
        CHECK(b.idle());
        b.push_bool("nav.done", true, 30);
        CHECK(b.idle());
        CHECK(is("running", "running 0 running 1"));
        CHECK(is("status", "status 2:3:3@30"));
    }
}

TEST_CASE(timers_on_the_system_clock) {
    auto t = tree(std::string("inputs:\n  a: { type: fw/int32, mode: trigger, ") + kQ + " }\n",
                  "Sequence: { children: [ { Delay: { delay: 80ms, child: { see: { a: \"{a}\" } } } }, "
                  "{ Sleep: { duration: 50ms } } ] }");
    Box b(graph(t, false));
    const auto t0 = std::chrono::steady_clock::now();
    b.push("nav.a", 1, 10);
    CHECK(wait_until([] { return count("status") == 1; }, 3000ms));
    const auto took = std::chrono::steady_clock::now() - t0;
    CHECK(took >= 130ms);  // the Delay, then the Sleep: each ended by a timer's framework tick
    CHECK(is("see", "see 1,-,-"));
    CHECK(all("status")[0].compare(0, 13, "status 2:3:3@") == 0);
}

namespace {
class TestClock final : public fw::Clock {
public:
    fw::Time now() const override { return fw::Time{t.load()}; }
    bool simulated() const override { return true; }
    std::atomic<std::int64_t> t{1'000'000'000};
};
}  // namespace

TEST_CASE(timers_on_a_simulated_clock_and_the_clock_jumping_back) {
    auto clk = std::make_shared<TestClock>();
    auto t = tree(std::string("inputs:\n  a: { type: fw/int32, mode: trigger, ") + kQ + " }\n",
                  "Delay: { delay: 100ms, child: { see: { a: \"{a}\" } } }");
    fw::Container::Options o;
    o.clock = clk;
    Box b(graph(t, false), o);
    b.push("nav.a", 1, 10);
    CHECK(b.idle());
    auto move = [&](std::int64_t t) {  // the timer thread sees the new time, and what it posts runs
        clk->t = t;
        b.c->clock_changed();
        std::this_thread::sleep_for(40ms);
        CHECK(b.idle());
    };
    move(1'050'000'000);
    CHECK(count("see") == 0);
    move(500'000'000);  // back: the Delay starts over from 0.5 s (one framework tick)
    move(550'000'000);
    CHECK(count("see") == 0);
    move(600'000'000);
    CHECK(wait_until([] { return count("see") == 1; }));
    CHECK(is("status", "status 2:3:3@600000000"));
}

TEST_CASE(versioned_resources_are_published_per_leaf) {
    auto t = tree(
        "resources:\n  map: { type: bhv/VMap }\ninputs:\n  a: { type: fw/int32, mode: trigger, queue: { depth: 4, policy: drop_oldest } }\n",
        "Sequence: { children: [ { vread: {} }, { vwrite: {} }, { vread: { name: after } }, { vwrite: { name: w2 } }, "
        "{ vread: { name: last } } ] }");
    auto g = graph(t, false);
    g.box("box").resources["grid"].type = "bhv/VMap";
    g.box("box").resources["grid"].versioned = true;
    g.connect("grid", "nav.map");
    Box b(std::move(g));
    b.push("nav.a", 1, 10);
    CHECK(b.idle());
    CHECK(is("v", "vread 0 vwrite 1 vread 1 vwrite 2 vread 2"));  // the tick sees its own writes
    const auto s = b.c->stats();
    CHECK(s.resources.size() == 1 && s.resources[0].version == 2);  // one version per writing leaf
}

TEST_CASE(writer_pref_resources_are_locked_for_the_whole_tick) {
    auto t = tree(
        "resources:\n  map: { type: bhv/PMap }\ninputs:\n  a: { type: fw/int32, mode: trigger, queue: { depth: 4, policy: drop_oldest } }\n",
        "Sequence: { children: [ { pwrite: {} }, { slow: { x: \"{a}\" } }, { pwrite: { name: again } } ] }");
    auto g = graph(t, false);
    g.box("box").resources["grid"].type = "bhv/PMap";
    g.connect("grid", "nav.map");
    g.add("o", "outside").connect("grid", "o.map");
    slow_ms = 40;
    Box b(std::move(g));
    b.push("nav.a", 1, 10);
    std::this_thread::sleep_for(20ms);
    b.push("o.x", 1, 11);  // waits for the tree's whole tick, not for one leaf
    CHECK(b.idle());
    slow_ms = 0;
    CHECK(is("", "tw start tw end slow 1 tw start tw end status 2:1:1@10 outside") ||
          is("", "tw start tw end slow 1 tw start tw end outside status 2:1:1@10"));
}

TEST_CASE(lifecycle_and_deactivate_halts_the_tree) {
    auto t = tree(std::string("inputs:\n  go: { type: fw/int32, mode: trigger, ") + kQ +
                      " }\n  c: { type: fw/int32 }\n"
                      "outputs:\n  cmd: { type: fw/int32 }\n",
                  "Sequence: { children: [ { Life: {} }, { see: { c: \"{c}\" } }, { Hold: { cmd: \"{cmd}\" } } ] }");
    Box b(graph(t, false, true));
    CHECK(is("life", "life configure life activate"));
    b.push("nav.c", 4, 1);
    b.push("nav.go", 1, 10);
    CHECK(b.idle());
    CHECK(b.c->deactivate() == fw::Result::ok);
    // halted's output reached its sink before the box stopped; then the leaves' ON_DEACTIVATE
    const auto e = all();
    std::string order;
    for (const auto& x : e)
        order += (order.empty() ? "" : " ") + (x.compare(0, 8, "sink -1@") == 0 ? std::string("sink") : x);
    CHECK(order == "life configure life activate life tick see -,-,4 start halted sink life deactivate");
    if (order != "life configure life activate life tick see -,-,4 start halted sink life deactivate")
        std::printf("    order: %s\n", order.c_str());
    reset();
    CHECK(b.c->activate() == fw::Result::ok);  // a new blackboard: the latest value the block holds comes back
    b.push("nav.go", 1, 20);
    CHECK(b.idle());
    CHECK(is("", "life activate life tick see -,-,4 start"));
}

namespace {
void three(fw::DriverContext& ctx) {  // 1..3, then EOS
    for (int k = 1; k <= 3; ++k) ctx.emit("out", k, fw::Time{k * 10});
    ctx.eos();
}
}  // namespace
FW_REGISTER_DRIVER(three, OUTPUTS(("out", int)));

TEST_CASE(eos_runs_queued_ticks_then_halts) {
    {
        auto t = tree(
            std::string("inputs:\n  a: { type: fw/int32, mode: trigger, ") + kQ +
                " }\noutputs:\n"
                "  y: { type: fw/int32 }\n  cmd: { type: fw/int32 }\n",
            "Sequence: { children: [ { twice: { x: \"{a}\", y: \"{y}\" } }, { Hold: { cmd: \"{cmd}\" } } ] }");
        auto g = graph(t, true, true);
        g.add("src", "three").connect("src.out", "nav.a");
        std::atomic<bool> done{false};
        fw::Container::Options o;
        o.eos_done = [&] { done = true; };
        Box b(std::move(g), o);
        CHECK(wait_until([&] { return done.load(); }));
        CHECK(count("twice") == 1);  // the Sequence waits on Hold: the later ticks resume it
        CHECK(count("running") == 2);
        CHECK(is("halted", "halted"));
        CHECK(count("sink -1@") == 1);  // halted's output, before the end
    }
    {  // a Delay that has not expired is cut short; a framework tick is not waited for
        auto t = tree(std::string("inputs:\n  a: { type: fw/int32, mode: trigger, ") + kQ + " }\n",
                      "Delay: { delay: 10s, child: { see: { a: \"{a}\" } } }");
        auto g = graph(t, false);
        g.add("src", "three").connect("src.out", "nav.a");
        std::atomic<bool> done{false};
        fw::Container::Options o;
        o.eos_done = [&] { done = true; };
        Box b(std::move(g), o);
        CHECK(wait_until([&] { return done.load(); }, 2000ms));
        CHECK(count("see") == 0);
    }
    {  // Repeat(-1) keeps asking for framework ticks: EOS still ends it
        auto t = tree(std::string("inputs:\n  a: { type: fw/int32, mode: trigger, ") + kQ + " }\n",
                      "Repeat: { num_cycles: -1, child: { see: { a: \"{a}\" } } }");
        auto g = graph(t, false);
        g.add("src", "three").connect("src.out", "nav.a");
        std::atomic<bool> done{false};
        fw::Container::Options o;
        o.eos_done = [&] { done = true; };
        Box b(std::move(g), o);
        CHECK(wait_until([&] { return done.load(); }, 3000ms));
        CHECK(count("see") >= 3);
    }
    {  // tick: period: never ends
        auto t = tree(
            std::string("inputs:\n  a: { type: fw/int32, mode: trigger, ") + kQ + " }\ntick: { period: 20ms }\n",
            "see: { a: \"{a}\" }");
        auto g = graph(t, false);
        g.add("src", "three").connect("src.out", "nav.a");
        std::atomic<bool> done{false};
        fw::Container::Options o;
        o.eos_done = [&] { done = true; };
        Box b(std::move(g), o);
        std::this_thread::sleep_for(300ms);
        CHECK(!done.load());
        CHECK(count("see") >= 5);  // three data ticks and the period's
    }
}

namespace {
// A leaf that reads the resource and forwards its input; algorithms that write it
Status fwd_p(const int& x, fw::Read<PMap> m, int& y) {
    (void)m->writes;
    y = x;
    return Status::SUCCESS;
}
Status fwd_v(const int& x, fw::Read<VMap> m, int& y) {
    (void)m->writes;
    y = x;
    return Status::SUCCESS;
}
void vacc(const int&, fw::Write<VMap> m) {
    ++m->writes;
    ev("outside");
}
void pacc(const int&, fw::Write<PMap> m) {
    ++m->writes;
    ev("outside");
}
}  // namespace
FW_REGISTER_BT_ACTION(fwd_p, INPUTS(("x", int, latest)), RESOURCES(("map", PMap, read)), OUTPUTS(("y", int)));
FW_REGISTER_BT_ACTION(fwd_v, INPUTS(("x", int, latest)), RESOURCES(("map", VMap, read)), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM(vacc, INPUTS(("x", int, trigger, QUEUE(16, drop_oldest))), RESOURCES(("map", VMap, write)));
FW_REGISTER_ALGORITHM(pacc, INPUTS(("x", int, trigger, QUEUE(16, drop_oldest))), RESOURCES(("map", PMap, write)));

// A tree reads R and feeds R's writer through a trigger: the job still ends, the leaf still declares read, writer_pref
// and versioned alike (docs/plans/issues/2026-11-20-tree-eos-reader-hang.md)
TEST_CASE(eos_tree_reads_writer_downstream) {
    for (const bool versioned : {false, true}) {
        auto t = tree(std::string("resources:\n  map: { type: ") + (versioned ? "bhv/VMap" : "bhv/PMap") +
                          " }\ninputs:\n  a: { type: fw/int32, mode: trigger, " + kQ +
                          " }\noutputs:\n  y: { type: fw/int32 }\n",
                      std::string(versioned ? "fwd_v" : "fwd_p") + ": { x: \"{a}\", y: \"{y}\" }");
        fw::GraphSpec g;
        g.box("box").workers = 4;
        g.box("box").resources["grid"].type = versioned ? "bhv/VMap" : "bhv/PMap";
        g.box("box").resources["grid"].versioned = versioned;
        g.add_tree("nav", t);
        g.add("st", "ssink").connect("nav.status", "st.s");
        g.add("src", "three").connect("src.out", "nav.a");
        g.add("w", versioned ? "vacc" : "pacc").connect("nav.y", "w.x");
        g.connect("grid", "nav.map");
        g.connect("grid", "w.map");
        std::atomic<bool> done{false};
        fw::Container::Options o;
        o.eos_done = [&] { done = true; };
        Box b(std::move(g), o);
        CHECK(wait_until([&] { return done.load(); }, 2000ms));
        CHECK(count("outside") == 3);
        if (!done.load()) std::printf("    versioned=%d: no EOS\n", versioned ? 1 : 0);
    }
}

namespace {
Status fwd_w(const int& x, fw::Write<PMap> m, int& y) {
    (void)m->writes;
    y = x;
    return Status::SUCCESS;
}
void rd(const int& x, fw::Read<PMap> m, int& y) {
    (void)m->writes;
    y = x;
}
Status slowy(fw::Optional<const int&> x, fw::Optional<const int&> w, int& y) {
    std::this_thread::sleep_for(std::chrono::milliseconds(slow_ms.load()));
    ev("slowy " + opt(x) + "," + opt(w));
    y = x ? *x : -2;
    return Status::SUCCESS;
}
void lag(const int& x, int& y) {
    std::this_thread::sleep_for(30ms);
    y = x;
}
struct Quick {  // RUNNING once for x == 1; halted sends cmd = -1
    Status start(const int& x) { return x == 1 ? Status::RUNNING : Status::SUCCESS; }
    Status running() { return Status::SUCCESS; }
    void halted(fw::Optional<int>& cmd) {
        ev("halted");
        cmd = -1;
    }
};
}  // namespace
FW_REGISTER_BT_ACTION(fwd_w, INPUTS(("x", int, latest)), RESOURCES(("map", PMap, write)), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM(rd, INPUTS(("x", int, trigger, QUEUE(16, drop_oldest))), RESOURCES(("map", PMap, read)),
                      OUTPUTS(("y", int)));
FW_REGISTER_BT_ACTION(slowy, INPUTS(("x", int, latest), ("w", int, latest)), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM(lag, INPUTS(("x", int, trigger, QUEUE(16, drop_oldest))), OUTPUTS(("y", int)));
FW_REGISTER_BT_ACTION_CLASS(Quick, INPUTS(("x", int, latest)), OUTPUTS(("cmd", int)),
                            ON_START(&Quick::start, USES("x")), ON_RUNNING(&Quick::running),
                            ON_HALTED(&Quick::halted, EMITS("cmd")));

// Its controls: the leaf declaring write, an algorithm as the reader
TEST_CASE(eos_tree_reader_controls) {
    for (const bool algorithm : {false, true}) {
        fw::GraphSpec g;
        g.box("box").workers = 4;
        g.box("box").resources["grid"].type = "bhv/PMap";
        g.add("src", "three");
        if (algorithm) {
            g.add("nav", "rd");
            g.connect("src.out", "nav.x");
        } else {
            auto t = tree(
                std::string("resources:\n  map: { type: bhv/PMap }\ninputs:\n  a: { type: fw/int32, mode: trigger, ") +
                    kQ + " }\noutputs:\n  y: { type: fw/int32 }\n",
                "fwd_w: { x: \"{a}\", y: \"{y}\" }");
            g.add_tree("nav", t);
            g.connect("src.out", "nav.a");
        }
        g.add("w", "pacc").connect("nav.y", "w.x");
        g.connect("grid", "nav.map");
        g.connect("grid", "w.map");
        std::atomic<bool> done{false};
        fw::Container::Options o;
        o.eos_done = [&] { done = true; };
        Box b(std::move(g), o);
        CHECK(wait_until([&] { return done.load(); }, 2000ms));
        CHECK(count("outside") == 3);
    }
}

// A wake tick still runs when the trigger input ends: the output ends after it, so what it sent is before its end
TEST_CASE(eos_waits_for_a_running_wake_tick) {
    auto t = tree(std::string("inputs:\n  a: { type: fw/int32, mode: trigger, ") + kQ +
                      " }\n  wk: { type: fw/int32, mode: wake, " + kQ + " }\noutputs:\n  y: { type: fw/int32 }\n",
                  "slowy: { x: \"{a}\", w: \"{wk}\", y: \"{y}\" }");
    auto g = graph(t);
    g.add("src", "three").connect("src.out", "nav.a");
    g.add("lg", "lag").connect("lg.y", "nav.wk");
    g.connect("src.out", "lg.x");
    slow_ms = 40;
    std::atomic<bool> done{false};
    std::atomic<std::size_t> ticks_at_end{0}, sinks_at_end{0};
    fw::Container::Options o;
    o.eos_done = [&] {
        ticks_at_end = count("slowy");
        sinks_at_end = count("sink");
        done = true;
    };
    Box b(std::move(g), o);
    CHECK(wait_until([&] { return done.load(); }, 3000ms));
    slow_ms = 0;
    CHECK(ticks_at_end.load() >= 3 && sinks_at_end.load() == ticks_at_end.load());  // every tick's y, before the end
    CHECK(count("slowy") == ticks_at_end.load());                                   // and nothing after it
}

// The tree RUNNING at EOS halts; its halted output ends after the halt, without waiting for what the tree reads
TEST_CASE(eos_halts_a_running_tree) {
    {  // (a) halted's cmd to a sink: it gets the value; the other outputs ended before
        auto t = tree(
            std::string("inputs:\n  a: { type: fw/int32, mode: trigger, ") + kQ +
                " }\noutputs:\n"
                "  y: { type: fw/int32 }\n  cmd: { type: fw/int32 }\n",
            "Sequence: { children: [ { twice: { x: \"{a}\", y: \"{y}\" } }, { Hold: { cmd: \"{cmd}\" } } ] }");
        auto g = graph(t, true, true);
        g.add("src", "three").connect("src.out", "nav.a");
        std::atomic<bool> done{false};
        fw::Container::Options o;
        o.eos_done = [&] { done = true; };
        Box b(std::move(g), o);
        CHECK(wait_until([&] { return done.load(); }, 2000ms));
        CHECK(is("halted", "halted"));
        CHECK(count("sink -1@") == 1);
    }
    {  // (b) cmd to the writer of a resource the tree reads: the halt does not wait for it, so all of it ends
        auto t = tree(
            std::string("resources:\n  map: { type: bhv/PMap }\ninputs:\n  a: { type: fw/int32, mode: trigger, ") + kQ +
                " }\noutputs:\n  y: { type: fw/int32 }\n  cmd: { type: fw/int32 }\n",
            "Sequence: { children: [ { fwd_p: { x: \"{a}\", y: \"{y}\" } }, { Hold: { cmd: \"{cmd}\" } } ] }");
        fw::GraphSpec g;
        g.box("box").workers = 4;
        g.box("box").resources["grid"].type = "bhv/PMap";
        g.add_tree("nav", t);
        g.add("src", "three").connect("src.out", "nav.a");
        g.add("w", "outside").connect("nav.cmd", "w.x");
        g.connect("grid", "nav.map");
        g.connect("grid", "w.map");
        std::atomic<bool> done{false};
        fw::Container::Options o;
        o.eos_done = [&] { done = true; };
        Box b(std::move(g), o);
        CHECK(wait_until([&] { return done.load(); }, 2000ms));
        CHECK(is("halted", "halted"));
        CHECK(count("outside") == 1);  // the halted value, written before R ended
    }
    {  // (c) not RUNNING at EOS: no halt; every output ends with the draining, cmd too
        auto t = tree(std::string("inputs:\n  a: { type: fw/int32, mode: trigger, ") + kQ +
                          " }\noutputs:\n  cmd: { type: fw/int32 }\n",
                      "Quick: { x: \"{a}\", cmd: \"{cmd}\" }");
        auto g = graph(t, false, true);
        g.add("src", "three").connect("src.out", "nav.a");
        std::atomic<bool> done{false};
        fw::Container::Options o;
        o.eos_done = [&] { done = true; };
        Box b(std::move(g), o);
        CHECK(wait_until([&] { return done.load(); }, 2000ms));
        CHECK(count("halted") == 0 && count("sink") == 0);
    }
}

namespace {
struct ELoop {  // ON_EOS sends y: it ends only with the block
    void on_z(const int&) {}
    void on_eos(int& y) { y = 1; }
};
}  // namespace
FW_REGISTER_ALGORITHM_CLASS(ELoop, ON(("z", int, trigger, QUEUE(16, drop_oldest)), &ELoop::on_z),
                            ON_EOS(&ELoop::on_eos, EMITS("y")), OUTPUTS(("y", int)));

// The EOS cycle check (R6) knows what a halt can send: a tree that only reads passes `fw check` with nothing to say; a
// real cycle through a tree's halted output is still an error
TEST_CASE(r6_models_the_tree_halt) {
    {
        auto t = tree(
            std::string("resources:\n  map: { type: bhv/PMap }\ninputs:\n  a: { type: fw/int32, mode: trigger, ") + kQ +
                " }\noutputs:\n  y: { type: fw/int32 }\n  cmd: { type: fw/int32 }\n",
            "Sequence: { children: [ { fwd_p: { x: \"{a}\", y: \"{y}\" } }, { Hold: { cmd: \"{cmd}\" } } ] }");
        fw::GraphSpec g;
        g.box("box").resources["grid"].type = "bhv/PMap";
        g.add_tree("nav", t);
        g.add("src", "three").connect("src.out", "nav.a");
        g.add("w", "pacc").connect("nav.y", "w.x");
        g.add("w2", "pacc").connect("nav.cmd", "w2.x");
        g.connect("grid", "nav.map").connect("grid", "w.map").connect("grid", "w2.map");
        const auto r = fw::Container(g).validate();
        for (const auto& e : r.errors) std::printf("    error: %s\n", e.c_str());
        for (const auto& e : r.warnings) std::printf("    warning: %s\n", e.c_str());
        CHECK(r.errors.empty() && r.warnings.empty());
    }
    {  // halted's cmd -> a block whose ON_EOS output is the tree's trigger: each waits for the other
        auto t = tree(std::string("inputs:\n  a: { type: fw/int32, mode: trigger, ") + kQ +
                          " }\noutputs:\n  cmd: { type: fw/int32 }\n",
                      "Hold: { cmd: \"{cmd}\" }");
        fw::GraphSpec g;
        g.add_tree("nav", t);
        g.add("e", "ELoop").connect("nav.cmd", "e.z").connect("e.y", "nav.a");
        const auto r = fw::Container(g).validate();
        bool found = false;
        for (const auto& e : r.errors)
            if (e.find("R6: EOS could never complete: ") != std::string::npos && e.find("nav") != std::string::npos)
                found = true;
        if (!found)
            for (const auto& e : r.errors) std::printf("    error: %s\n", e.c_str());
        CHECK(found);
    }
}

TEST_CASE(leaf_exceptions_and_restart) {
    {
        auto t = tree(std::string("inputs:\n  a: { type: fw/int32, mode: trigger, ") + kQ + " }\n",
                      "Fallback: { children: [ { boom: {} }, { see: { a: \"{a}\" } } ] }");
        Box b(graph(t, false));
        b.push("nav.a", 1, 10);
        CHECK(b.idle());
        CHECK(is("see", "see 1,-,-"));  // boom failed: the Fallback goes on
        CHECK(b.logs.has("block 'nav' leaf 'boom' (boom) threw: boom"));
        const auto s = b.c->stats();
        const auto* h = health(s, "nav");
        CHECK(h && h->health == fw::Health::degraded);
        const auto* ts = tree_stats(s, "nav");
        CHECK(ts && ts->nodes.size() == 3 && ts->nodes[1].path == "boom");
    }
    {  // on_error: restart: the leaves go and come back (configure, activate)
        auto t = tree(std::string("inputs:\n  a: { type: fw/int32, mode: trigger, ") + kQ + " }\n", "Life: {}");
        auto g = graph(t, false);
        g.block("nav").on_error = fw::OnError::restart;
        g.block("nav").restart_backoff = 20ms;
        life_errors = 1;
        Box b(std::move(g));
        b.push("nav.a", 1, 10);
        CHECK(wait_until([&] { return count("life activate") == 2; }));
        CHECK(b.idle());
        CHECK(is("life",
                 "life configure life activate life tick life deactivate life cleanup life configure life activate"));
        life_errors = 0;
    }
}

TEST_CASE(queue_overflow_makes_the_block_degraded) {
    auto t = tree("inputs:\n  a: { type: fw/int32, mode: trigger, queue: { depth: 1, policy: drop_oldest } }\n",
                  "slow: { x: \"{a}\" }");
    slow_ms = 30;
    Box b(graph(t, false));
    for (int k = 0; k < 6; ++k) b.push("nav.a", k, k + 1);
    CHECK(b.idle());
    slow_ms = 0;
    CHECK(b.logs.has("the tree does not keep up with its ticks: input 'a' dropped data"));
    const auto s = b.c->stats();
    const auto* h = health(s, "nav");
    CHECK(h && h->health == fw::Health::degraded);
    CHECK(b.c->deactivate() == fw::Result::ok && b.c->activate() == fw::Result::ok);
    const auto* h2 = health(b.c->stats(), "nav");
    CHECK(h2 && h2->health == fw::Health::ok);  // cleared at activate
}

TEST_CASE(statistics_trace_and_key_taps) {
    auto t = tree(
        std::string("inputs:\n  a: { type: fw/int32, mode: trigger, ") + kQ + " }\noutputs:\n  y: { type: fw/int32 }\n",
        "Sequence: { name: main, children: [ { nonzero: { x: \"{a}\" } }, { twice: { x: \"{a}\", y: \"{y}\" } }, "
        "{ mkstat: { x: \"{a}\", s: \"{s}\" } } ] }");
    auto g = graph(t);
    g.taps.push_back({"", false, true, "", std::nullopt, "nav", "", std::nullopt});
    g.taps.push_back(
        {"", false, true, "", std::nullopt, "", "nav/s", std::nullopt});  // fw::BtStatus: encoded in any build
    std::mutex tm;
    std::vector<std::pair<std::string, std::vector<std::uint8_t>>> tapped;
    fw::Container::Options o;
    o.tap_sink = [&](std::size_t, const fw::TapEndpoint& ep, const fw::AnyMsg&, const std::uint8_t* d, std::size_t n) {
        std::lock_guard<std::mutex> lk(tm);
        tapped.push_back({ep.topic, std::vector<std::uint8_t>(d, d + n)});
    };
    Box b(std::move(g), o);
    CHECK(b.idle());
    {
        std::lock_guard<std::mutex> lk(tm);  // BtTreeInfo and a checkpoint at activate
        CHECK(tapped.size() == 2 && tapped[0].first == "/fw/tap/box/nav/_tree_info" &&
              tapped[1].first == "/fw/tap/box/nav/_checkpoint");
        if (!tapped.empty()) {
            auto info = std::static_pointer_cast<fw::BtTreeInfo>(
                fw::detail::bt_tree_info_codec()->from_cdr(tapped[0].second.data(), tapped[0].second.size(), nullptr));
            CHECK(info->block == "nav" && info->tree == "trees/t.tree.yaml" && info->sha256.size() == 64);
            CHECK((info->path == std::vector<std::string>{"main", "nonzero", "twice", "mkstat"}));
            CHECK((info->kind == std::vector<std::string>{"Sequence", "nonzero", "twice", "mkstat"}));
            CHECK((info->parent == std::vector<std::int32_t>{-1, 0, 0, 0}));
        }
        tapped.clear();
    }
    b.push("nav.a", 3, 10);
    CHECK(b.idle());
    (void)b.c->stats();  // asks for a snapshot: the tree is idle, so a work item makes it
    CHECK(b.idle());
    const auto s = b.c->stats();
    const auto* ts = tree_stats(s, "nav");
    CHECK(ts && ts->tree == "trees/t.tree.yaml" && ts->snapshot_tick == 1 && ts->tick_seq == 1);
    if (ts) {
        CHECK(ts->nodes.size() == 4 && ts->nodes[2].path == "twice" && ts->nodes[2].ticks == 1 &&
              ts->nodes[2].last_result == Status::SUCCESS && ts->nodes[2].last_tick == 1);
        bool y = false;
        for (const auto& k : ts->keys)
            if (k.name == "y") y = k.has_value && k.writes == 1 && k.value == "6" && k.stamp.ns == 10;
        CHECK(y);
    }
    b.push("nav.a", 0, 20);  // nonzero fails: no write to y
    CHECK(b.idle());
    {
        std::lock_guard<std::mutex> lk(tm);
        std::vector<std::string> topics;
        for (const auto& [topic, bytes] : tapped) topics.push_back(topic);
        CHECK((topics ==
               std::vector<std::string>{"/fw/tap/box/nav/_key/s", "/fw/tap/box/nav/_trace", "/fw/tap/box/nav/_trace"}));
        if (topics.size() == 3) {
            auto tr = std::static_pointer_cast<fw::BtTrace>(
                fw::detail::bt_trace_codec()->from_cdr(tapped[1].second.data(), tapped[1].second.size(), nullptr));
            CHECK(tr->tick_seq == 1 && tr->stamp.ns == 10);
            // main RUNNING, its children SUCCESS, reset when it completes; main SUCCESS, then IDLE: the round ended
            CHECK((tr->node == std::vector<std::uint32_t>{0, 1, 2, 3, 1, 2, 3, 0, 0}));
            CHECK((tr->status == std::vector<Status>{Status::RUNNING, Status::SUCCESS, Status::SUCCESS, Status::SUCCESS,
                                                     Status::IDLE, Status::IDLE, Status::IDLE, Status::SUCCESS,
                                                     Status::IDLE}));
            CHECK((tr->ticked == std::vector<std::uint32_t>{0, 1, 2, 3}));
            auto tr2 = std::static_pointer_cast<fw::BtTrace>(
                fw::detail::bt_trace_codec()->from_cdr(tapped[2].second.data(), tapped[2].second.size(), nullptr));
            CHECK((tr2->ticked == std::vector<std::uint32_t>{0, 1}));  // nonzero failed: the Sequence stopped
        }
    }
    (void)b.c->stats();
    CHECK(b.idle());
    const auto s2 = b.c->stats();
    const auto* ts2 = tree_stats(s2, "nav");
    CHECK(ts2 && ts2->snapshot_tick == 2 && ts2->nodes.size() == 4 && ts2->nodes[1].last_result == Status::FAILURE &&
          ts2->nodes[2].ticks == 1);
    CHECK(b.c->set_key_tap("nav/zz", false, true).find("no such key") != std::string::npos);
    CHECK(b.c->set_trace_tap("k", false, true).find("not a behavior block") != std::string::npos);
    CHECK(b.c->set_trace_tap("nav", false, false).empty());
}

// Checkpoints at activate, by period (the clock going back starts it over), when the trace tap turns on and
// after dropped data; key taps resend their value when turned on, stamped with the tick that wrote them
TEST_CASE(checkpoints_and_key_resends) {
    auto t = tree(
        std::string("inputs:\n  a: { type: fw/int32, mode: trigger, ") + kQ + " }\noutputs:\n  y: { type: fw/int32 }\n",
        "Sequence: { name: main, children: [ { nonzero: { x: \"{a}\" } }, { twice: { x: \"{a}\", y: \"{y}\" } }, "
        "{ mkstat: { x: \"{a}\", s: \"{s}\" } } ] }");
    auto g = graph(t);
    g.box("box").tap_queue = 2;
    g.taps.push_back({"", false, true, "", std::nullopt, "nav", "", std::chrono::nanoseconds(5)});
    struct Item {
        std::string port;
        std::int64_t stamp;
        std::vector<std::uint8_t> bytes;
    };
    std::mutex tm;
    std::condition_variable gate_cv;
    bool gate = true;  // false: the tap thread waits in the sink, so the queue fills
    std::vector<Item> tapped;
    fw::Container::Options o;
    o.tap_sink = [&](std::size_t, const fw::TapEndpoint& ep, const fw::AnyMsg& m, const std::uint8_t* d,
                     std::size_t n) {
        std::unique_lock<std::mutex> lk(tm);
        gate_cv.wait(lk, [&] { return gate; });
        tapped.push_back({ep.port, m.stamp.ns, std::vector<std::uint8_t>(d, d + n)});
    };
    auto checkpoint = [](const Item& i) {
        return std::static_pointer_cast<fw::BtCheckpoint>(
            fw::detail::bt_checkpoint_codec()->from_cdr(i.bytes.data(), i.bytes.size(), nullptr));
    };
    auto take = [&] {
        std::lock_guard<std::mutex> lk(tm);
        return std::exchange(tapped, {});
    };
    auto ports = [](const std::vector<Item>& v) {
        std::vector<std::string> r;
        for (const auto& i : v) r.push_back(i.port);
        return r;
    };
    using Reason = fw::BtCheckpoint::Reason;
    Box b(std::move(g), o);
    CHECK(b.idle());
    auto v = take();
    CHECK((ports(v) == std::vector<std::string>{"_tree_info", "_checkpoint"}));
    if (v.size() == 2) {
        auto cp = checkpoint(v[1]);
        CHECK(cp->reason == Reason::activate && cp->tick_seq == 0 && cp->status.size() == 4 && cp->root_since == 0);
        CHECK(cp->status[0] == Status::IDLE && cp->last_tick[0] == 0 && cp->result[0] == Status::IDLE);
    }
    // The data stamps are before activate's (system clock): the first tick starts the period over, the next is due
    b.push("nav.a", 3, 10);
    CHECK(b.idle());
    CHECK((ports(take()) == std::vector<std::string>{"_trace"}));
    b.push("nav.a", 3, 20);
    CHECK(b.idle());
    v = take();
    CHECK((ports(v) == std::vector<std::string>{"_trace", "_checkpoint"}));
    if (v.size() == 2) {
        auto cp = checkpoint(v[1]);
        CHECK(cp->reason == Reason::period && cp->tick_seq == 2 && cp->stamp.ns == 20 && v[1].stamp == 20);
        CHECK(cp->last_tick[2] == 2 && cp->result[2] == Status::SUCCESS && cp->status[0] == Status::IDLE);
    }
    b.push("nav.a", 3, 22);  // within the period
    CHECK(b.idle());
    CHECK((ports(take()) == std::vector<std::string>{"_trace"}));
    // Turned off and on: tree info and a checkpoint from the idle tree, without a tick
    CHECK(b.c->set_trace_tap("nav", false, false).empty());
    CHECK(b.c->set_trace_tap("nav", false, true).empty());
    CHECK(b.idle());
    v = take();
    CHECK((ports(v) == std::vector<std::string>{"_tree_info", "_checkpoint"}));
    if (v.size() == 2) CHECK(checkpoint(v[1])->reason == Reason::tap_on && checkpoint(v[1])->tick_seq == 3);
    // A key tap turned on sends the key's current value, stamped with when it was sent; writes with the tick's stamp
    CHECK(b.c->set_key_tap("nav/s", false, true).empty());
    CHECK(b.idle());
    v = take();
    CHECK(v.size() == 1 && v[0].port == "_key/s" && v[0].stamp > 22);
    b.push("nav.a", 4, 30);
    CHECK(b.idle());
    v = take();
    // (the tap-on checkpoint had the system clock's stamp: this one is earlier, so the period starts over)
    CHECK((ports(v) == std::vector<std::string>{"_key/s", "_trace"}) && v[0].stamp == 30);
    // Dropped trace data: the next tick sends a checkpoint (RESYNC)
    {
        std::lock_guard<std::mutex> lk(tm);
        gate = false;
    }
    auto dropped = [&] {
        for (const auto& ts : b.c->stats().taps)
            if (ts.port == "_trace" && ts.dropped > 0) return true;
        return false;
    };
    bool any = false;
    for (int k = 0; k < 500 && !any; ++k) {  // the queue of 2 overflows
        b.push("nav.a", 5, 31 + k);
        std::this_thread::sleep_for(2ms);
        any = dropped();
    }
    CHECK(any);
    {
        std::lock_guard<std::mutex> lk(tm);
        gate = true;
    }
    gate_cv.notify_all();
    CHECK(b.idle());
    // The key tap goes off: a tick then sends its trace and the checkpoint it owes, which fit the queue of 2. With
    // the key's value as a third item the checkpoint was queued only when the tap thread took one in between, and
    // 50 ticks were sometimes not enough.
    CHECK(b.c->set_key_tap("nav/s", false, false).empty());
    CHECK(b.idle());
    // The next ticks owe a checkpoint until one is queued
    bool resync = false;
    for (int k = 0; k < 50 && !resync; ++k) {
        b.push("nav.a", 5, 1000 + k);
        CHECK(b.idle());
        std::this_thread::sleep_for(5ms);
        for (const auto& i : take())
            if (i.port == "_checkpoint" && checkpoint(i)->reason == Reason::resync) resync = true;
    }
    CHECK(resync);
}

// Activated on simulated time before the first /clock, the tree info, activate checkpoint and keys wait
// for the clock to have a time, so a recording does not begin the segment at log time 0
TEST_CASE(activate_taps_wait_for_the_first_clock) {
    auto t = tree(
        std::string("inputs:\n  a: { type: fw/int32, mode: trigger, ") + kQ + " }\noutputs:\n  y: { type: fw/int32 }\n",
        "Sequence: { name: main, children: [ { nonzero: { x: \"{a}\" } }, { twice: { x: \"{a}\", y: \"{y}\" } }, "
        "{ mkstat: { x: \"{a}\", s: \"{s}\" } } ] }");
    auto g = graph(t);
    g.taps.push_back({"", false, true, "", std::nullopt, "nav", "", std::chrono::nanoseconds(5)});
    std::mutex tm;
    std::vector<std::pair<std::string, std::int64_t>> tapped;  // port, stamp
    auto clk = std::make_shared<TestClock>();
    clk->t = 0;
    fw::Container::Options o;
    o.clock = clk;
    o.tap_sink = [&](std::size_t, const fw::TapEndpoint& ep, const fw::AnyMsg& m, const std::uint8_t*, std::size_t) {
        std::lock_guard<std::mutex> lk(tm);
        tapped.emplace_back(ep.port, m.stamp.ns);
    };
    auto take = [&] {
        std::lock_guard<std::mutex> lk(tm);
        return std::exchange(tapped, {});
    };
    Box b(std::move(g), o);
    CHECK(b.idle());
    CHECK(take().empty());                                   // no time yet
    CHECK(b.c->set_trace_tap("nav", false, false).empty());  // turned off and on: still held, and nothing loops
    CHECK(b.c->set_trace_tap("nav", false, true).empty());
    CHECK(b.idle());
    CHECK(take().empty());
    clk->t = 2'000'000'000;
    b.c->clock_changed();
    CHECK(wait_until([&] {
        std::lock_guard<std::mutex> lk(tm);
        return tapped.size() >= 2;
    }));
    CHECK(b.idle());
    const auto v = take();
    CHECK(v.size() == 2 && v[0].first == "_tree_info" && v[1].first == "_checkpoint");
    for (const auto& i : v) CHECK(i.second == 2'000'000'000);
    clk->t = 2'100'000'000;  // sent once
    b.c->clock_changed();
    std::this_thread::sleep_for(40ms);
    CHECK(b.idle());
    CHECK(take().empty());
}

// A stream is a tap's third destination: it goes only to the stream sink, begins with tree info
// and a checkpoint (or a key's value), and a watcher that needs a new beginning gets one
TEST_CASE(streams_begin_whole_and_reach_only_the_stream_sink) {
    auto t = tree(
        std::string("inputs:\n  a: { type: fw/int32, mode: trigger, ") + kQ + " }\noutputs:\n  y: { type: fw/int32 }\n",
        "Sequence: { name: main, children: [ { nonzero: { x: \"{a}\" } }, { twice: { x: \"{a}\", y: \"{y}\" } }, "
        "{ mkstat: { x: \"{a}\", s: \"{s}\" } } ] }");
    struct Item {
        std::string port, name;
        fw::Container::StreamKind kind;
        bool trace;
        std::int64_t log_time;
        std::vector<std::uint8_t> bytes;
    };
    std::mutex tm;
    std::vector<Item> streamed;
    int tapped = 0;
    fw::Container::Options o;
    o.tap_sink = [&](std::size_t, const fw::TapEndpoint&, const fw::AnyMsg&, const std::uint8_t*, std::size_t) {
        std::lock_guard<std::mutex> lk(tm);
        ++tapped;
    };
    Box b(graph(t), o);
    CHECK(b.idle());
    b.c->set_stream_sink([&](const fw::Container::StreamItem& it) {
        std::lock_guard<std::mutex> lk(tm);
        CHECK(it.ep->stream && !it.ep->record && !it.ep->publish);
        streamed.push_back({it.ep->port, *it.name, it.kind, it.trace, it.log_time,
                            std::vector<std::uint8_t>(it.data, it.data + it.size)});
    });
    auto take = [&] {
        std::lock_guard<std::mutex> lk(tm);
        return std::exchange(streamed, {});
    };
    auto ports = [](const std::vector<Item>& v) {
        std::vector<std::string> r;
        for (const auto& i : v) r.push_back(i.port);
        return r;
    };
    auto reason = [](const Item& i) {
        return std::static_pointer_cast<fw::BtCheckpoint>(
                   fw::detail::bt_checkpoint_codec()->from_cdr(i.bytes.data(), i.bytes.size(), nullptr))
            ->reason;
    };
    using K = fw::Container::StreamKind;
    using Reason = fw::BtCheckpoint::Reason;

    // What can be streamed: the trace and the keys whose type can be written (fw::BtStatus in any build)
    bool trace = false, key = false;
    for (const auto& x : b.c->tappables()) {
        trace = trace || (x.kind == K::trace && x.name == "nav" && x.topic == "/fw/tap/box/nav/_trace");
        key = key || (x.kind == K::key && x.name == "nav/s" && x.topic == "/fw/tap/box/nav/_key/s");
    }
    CHECK(trace && key);

    CHECK(b.c->set_stream(K::trace, "nav", true).empty());
    CHECK(b.idle());
    auto v = take();
    CHECK((ports(v) == std::vector<std::string>{"_tree_info", "_checkpoint"}));
    if (v.size() == 2)
        CHECK(reason(v[1]) == Reason::tap_on && v[1].trace && v[1].kind == K::trace && v[1].name == "nav" &&
              v[1].log_time > 0);
    b.push("nav.a", 3, 10);
    CHECK(b.idle());
    CHECK((ports(take()) == std::vector<std::string>{"_trace"}));
    // A new watcher (or a trace that lost messages on the way): tree info and a RESYNC checkpoint, from the idle tree
    b.c->stream_resend(K::trace, "nav");
    CHECK(b.idle());
    v = take();
    CHECK((ports(v) == std::vector<std::string>{"_tree_info", "_checkpoint"}));
    if (v.size() == 2) CHECK(reason(v[1]) == Reason::resync);
    CHECK(b.c->set_stream(K::key, "nav/s", true).empty());
    CHECK(b.idle());
    v = take();
    CHECK(v.size() == 1 && v[0].port == "_key/s" && !v[0].trace && v[0].kind == K::key && v[0].name == "nav/s");
    bool flagged = false;
    for (const auto& ts : b.c->stats().taps) flagged = flagged || (ts.port == "_trace" && ts.stream && !ts.publish);
    CHECK(flagged);
    {
        std::lock_guard<std::mutex> lk(tm);
        CHECK(tapped == 0);  // nothing was recorded or published
    }
    CHECK(b.c->set_stream(K::trace, "zz", true).find("not in box") != std::string::npos);
    CHECK(b.c->set_stream(K::key, "nav/zz", true).find("no such key") != std::string::npos);
    CHECK(b.c->set_stream(K::output, "nav", true).find("block.port") != std::string::npos);
    // Nobody watches any more: nothing is sent
    b.c->clear_streams();
    b.push("nav.a", 3, 20);
    CHECK(b.idle());
    CHECK(take().empty());
    b.c->set_stream_sink(nullptr);
}

// fw bt trace rebuilds what the executor kept: recorded as the recorder does, with a checkpoint
// after every tick, the state rebuilt from the traces equals each checkpoint; two activates are two segments
TEST_CASE(replay_matches_the_checkpoints) {
    auto t = tree(
        std::string("inputs:\n  a: { type: fw/int32, mode: trigger, ") + kQ +
            " }\n  done: { type: fw/bool }\noutputs:\n  cmd: { type: fw/int32 }\n",
        "Fallback: { name: main, children: [ { ReactiveSequence: { children: [ { nonzero: { x: \"{a}\" } }, "
        "{ Inverter: { child: { AlwaysFailure: {} } } }, { Hold: { done: \"{done}\", cmd: \"{cmd}\" } } ] } }, "
        "{ Repeat: { num_cycles: 2, child: { see: { a: \"{a}\" } } } } ] }");
    auto g = graph(t, false, true);
    g.taps.push_back({"", false, true, "", std::nullopt, "nav", "", std::chrono::nanoseconds(5)});
    const std::string path =
        (std::filesystem::temp_directory_path() / ("fw_replay_" + std::to_string(::getpid()) + ".mcap")).string();
    std::mutex wm;
    mcap::McapWriter w;
    mcap::McapWriterOptions wo("ros2");
    wo.chunkSize = 512;  // many chunks, as an hour of recording has
    CHECK(w.open(path, wo).ok());
    std::map<std::string, mcap::ChannelId> chans;
    std::uint32_t seq = 0;
    std::vector<std::int64_t> stamps;  // of the data ticks
    fw::Container::Options o;
    o.tap_sink = [&](std::size_t, const fw::TapEndpoint& ep, const fw::AnyMsg& m, const std::uint8_t* d,
                     std::size_t n) {
        std::lock_guard<std::mutex> lk(wm);
        auto c = chans.find(ep.topic);
        if (c == chans.end()) {
            mcap::Schema sc(std::string(ep.schema), "ros2msg", "");
            w.addSchema(sc);
            mcap::Channel ch(ep.topic, "cdr", sc.id, {{"fw_box", "box"}, {"fw_block", ep.block}, {"fw_port", ep.port}});
            w.addChannel(ch);
            c = chans.emplace(ep.topic, ch.id).first;
        }
        mcap::Message msg;
        msg.channelId = c->second;
        msg.sequence = ++seq;
        msg.logTime = static_cast<mcap::Timestamp>(m.stamp.ns);
        msg.publishTime = static_cast<mcap::Timestamp>(m.stamp.ns);
        msg.data = reinterpret_cast<const std::byte*>(d);
        msg.dataSize = n;
        CHECK(w.write(msg).ok());
    };
    {
        Box b(std::move(g), o);
        // a, done: RUNNING, halted by the condition, the fallback's Repeat, completed by done
        // Stamped with the system clock, as the framework ticks the Repeat asks for are
        const std::vector<std::pair<int, int>> steps{{1, 0}, {1, 0}, {0, 0}, {2, 0}, {2, 1}, {3, 0}, {3, 1}, {0, 1}};
        auto now = [] {
            return std::chrono::duration_cast<std::chrono::nanoseconds>(
                       std::chrono::system_clock::now().time_since_epoch())
                .count();
        };
        for (int round = 0; round < 2; ++round) {
            for (const auto& [a, done] : steps) {
                const std::int64_t stamp = now();
                stamps.push_back(stamp);
                b.push_bool("nav.done", done != 0, stamp);
                b.push("nav.a", a, stamp);
                CHECK(b.idle());
            }
            if (round == 0) {
                const std::int64_t stamp = now();
                stamps.push_back(stamp);
                b.push_bool("nav.done", false, stamp);
                b.push("nav.a", 1, stamp);  // RUNNING when deactivated: the halt is traced
                CHECK(b.idle());
                CHECK(b.c->deactivate() == fw::Result::ok);
                CHECK(b.c->activate() == fw::Result::ok);
                CHECK(b.idle());
            }
        }
    }
    {
        std::lock_guard<std::mutex> lk(wm);
        w.close();
    }
    std::string err;
    auto end = fw::rec::trace_at(path, "", std::nullopt, &err);
    CHECK(err.empty() && end.size() == 1);
    if (end.size() == 1) {
        const auto& s = end[0];
        CHECK(s.block == "nav" && s.segments == 2 && s.segment == 2 && s.known && s.mismatched == 0);
        CHECK(s.checked >= 8);
        if (s.mismatched || s.checked < 8)
            std::printf("    checked %llu, mismatched %llu\n", static_cast<unsigned long long>(s.checked),
                        static_cast<unsigned long long>(s.mismatched));
        CHECK(s.path.size() == s.status.size() && !s.path.empty() && s.parent[0] == -1);
    }
    auto at = [&](std::size_t k) { return (stamps[k] - stamps[0] + 0.5) / 1e9; };  // the k-th data tick
    // In the first segment: its third data tick (a = 0: the condition fails, the Repeat starts)
    auto mid = fw::rec::trace_at(path, "nav", at(2), &err);
    CHECK(mid.size() == 1 && mid[0].segment == 1 && mid[0].tick_seq == 3 && mid[0].known && mid[0].root_since == 1);
    // Its last data tick, before the halt: every checkpoint of the segment checked
    auto first = fw::rec::trace_at(path, "nav", at(8), &err);
    CHECK(first.size() == 1 && first[0].segment == 1 && first[0].mismatched == 0 && first[0].checked >= 8);
    if (first.size() == 1 && (first[0].mismatched || first[0].checked < 8))
        std::printf("    first segment: checked %llu, mismatched %llu\n",
                    static_cast<unsigned long long>(first[0].checked),
                    static_cast<unsigned long long>(first[0].mismatched));
    // The second segment's first data tick
    auto second = fw::rec::trace_at(path, "nav", at(9), &err);
    CHECK(second.size() == 1 && second[0].segment == 2 && second[0].tick_seq == 1);
    std::filesystem::remove(path);
}

// A tree that stopped ticking still gets a new snapshot; one in a tick makes it
// at the end of that tick
TEST_CASE(snapshots_of_idle_and_busy_trees) {
    {  // EOS: the tree is done, and the statistics still show its last round
        auto t = tree(std::string("inputs:\n  a: { type: fw/int32, mode: trigger, ") + kQ +
                          " }\noutputs:\n  y: { type: fw/int32 }\n",
                      "twice: { x: \"{a}\", y: \"{y}\" }");
        auto g = graph(t);
        g.add("src", "three").connect("src.out", "nav.a");
        std::atomic<bool> done{false};
        fw::Container::Options o;
        o.eos_done = [&] { done = true; };
        Box b(std::move(g), o);
        CHECK(wait_until([&] { return done.load(); }));
        CHECK(b.idle());
        (void)b.c->stats();
        CHECK(b.idle());
        const auto s = b.c->stats();
        const auto* ts = tree_stats(s, "nav");
        CHECK(ts && ts->tick_seq == 3 && ts->snapshot_tick == 3 && ts->nodes.size() == 1 &&
              ts->nodes[0].last_result == Status::SUCCESS && ts->nodes[0].last_tick == 3 && ts->nodes[0].ticks == 3);
        bool a = false;
        if (ts)
            for (const auto& k : ts->keys)
                if (k.name == "a") a = k.writes == 3 && k.value == "3";
        CHECK(a);
    }
    {  // asked during a tick: that tick's end makes it, and no work item waits for the block
        slow_ms = 200;
        auto t = tree(std::string("inputs:\n  a: { type: fw/int32, mode: trigger, ") + kQ + " }\n",
                      "slow: { x: \"{a}\" }");
        Box b(graph(t, false));
        (void)b.c->stats();
        CHECK(b.idle());  // the activate snapshot, again
        b.push("nav.a", 1, 10);
        std::this_thread::sleep_for(50ms);  // in the tick: slow sleeps 200 ms
        CHECK(count("slow") == 0);
        (void)b.c->stats();
        CHECK(b.idle());
        slow_ms = 0;
        const auto s = b.c->stats();
        const auto* ts = tree_stats(s, "nav");
        CHECK(ts && ts->snapshot_tick == 1 && ts->nodes.size() == 1 && ts->nodes[0].ticks == 1);
    }
}

// A SubTree's interface keys remapped to the parent's: the statistics name them, key taps take them
TEST_CASE(subtree_keys_have_aliases) {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / ("fw_behavior_alias_" + std::to_string(::getpid()));
    fs::create_directories(root / "graphs" / "trees");
    std::ofstream(root / "graphs" / "trees" / "sub.tree.yaml")
        << "version: 1\ninputs:\n  x: { type: fw/int32 }\noutputs:\n  y: { type: fw/int32 }\nroot:\n"
           "  twice: { x: \"{x}\", y: \"{y}\" }\n";
    const std::string text = std::string("version: 1\ninputs:\n  a: { type: fw/int32, mode: trigger, ") + kQ +
                             " }\noutputs:\n  y: { type: fw/int32 }\nroot:\n"
                             "  SubTree: { tree: trees/sub.tree.yaml, name: s, x: \"{a}\", y: \"{y}\" }\n";
    auto r = fw::parse_tree_text(text, (root / "graphs").string(), "trees/t.tree.yaml");
    for (const auto& e : r.errors) std::printf("    tree: %s\n", e.c_str());
    CHECK(r.tree != nullptr);
    if (!r.tree) {
        fs::remove_all(root);
        return;
    }
    {
        auto g = graph(r.tree);
        g.taps.push_back({"", false, true, "", std::nullopt, "", "nav/s/x", std::nullopt});
        // Found by its alias; fw/int32 can be tapped only in a build with ROS 2
        for (const auto& e : fw::Container(g).validate().errors) {
            std::printf("    validate: %s\n", e.c_str());
            CHECK(e.find("has no key") == std::string::npos);
        }
    }
    Box b(graph(r.tree));
    const auto why = b.c->set_key_tap("nav/s/y", false, true);
    CHECK(why.empty() || why.find("in-process type") != std::string::npos);
    CHECK(b.c->set_key_tap("nav/s/zz", false, true).find("no such key") != std::string::npos);
    b.push("nav.a", 3, 10);
    CHECK(b.idle());
    (void)b.c->stats();  // asks for a snapshot: the tree is idle, so a work item makes it
    CHECK(b.idle());
    const auto s = b.c->stats();
    const auto* ts = tree_stats(s, "nav");
    CHECK(ts != nullptr);
    if (ts) {
        std::vector<std::string> a, y;
        for (const auto& k : ts->keys) {
            if (k.name == "a") a = k.aliases;
            if (k.name == "y") y = k.aliases;
        }
        CHECK((a == std::vector<std::string>{"s/x"}) && (y == std::vector<std::string>{"s/y"}));
        CHECK(ts->files.size() == 2 && ts->files[0].path == "trees/t.tree.yaml" && ts->files[0].sha256 == ts->sha256 &&
              ts->files[1].path == "trees/sub.tree.yaml" && ts->files[1].sha256.size() == 64);
    }
    fs::remove_all(root);
}

TEST_CASE(behavior_messages_cdr) {
    std::vector<std::uint8_t> out;
    auto sink = [](void* c, const std::uint8_t* d, std::size_t n) {
        static_cast<std::vector<std::uint8_t>*>(c)->assign(d, d + n);
    };
    fw::BtStatus st{Status::FAILURE, 7, 3};
    fw::detail::bt_status_codec()->to_cdr(&st, nullptr, sink, &out);
    const std::vector<std::uint8_t> want{0, 1, 0, 0, 3, 0, 0, 0, 0, 0, 0, 0, 7, 0,
                                         0, 0, 0, 0, 0, 0, 3, 0, 0, 0, 0, 0, 0, 0};
    CHECK(out == want);  // uint8, then uint64s aligned to 8 (after the encapsulation header)
    auto back = std::static_pointer_cast<fw::BtStatus>(
        fw::detail::bt_status_codec()->from_cdr(out.data(), out.size(), nullptr));
    CHECK(back->result == Status::FAILURE && back->tick_seq == 7 && back->root_ticks == 3);
    CHECK(fw::type_info<fw::BtStatus>().wire == fw::TypeId("fw_msgs/msg/BtStatus"));
    CHECK(fw::detail::codec_for<fw::BtStatus>() == fw::detail::bt_status_codec());
    bool threw = false;
    try {
        fw::detail::bt_status_codec()->from_cdr(out.data(), 10, nullptr);
    } catch (const std::exception&) { threw = true; }
    CHECK(threw);
}

TEST_CASE(trace_and_key_taps_are_checked) {
    {  // the graph file: one of output / resource / trace / key per tap
        namespace fs = std::filesystem;
        const fs::path root = fs::temp_directory_path() / ("fw_behavior_test_" + std::to_string(::getpid()));
        fs::create_directories(root / "graphs");
        std::ofstream(root / "package.xml") << "<package/>";
        const std::string head =
            "version: 1\nros_distro: humble\nboxes:\n  box:\n    blocks:\n      k: { algorithm: ksink }\ntaps:\n";
        const std::string path = (root / "graphs" / "g.graph.yaml").string();
        const auto r = fw::parse_graph_text(head + "  - { trace: nav, key: nav/x }\n", path);
        bool both = false;
        for (const auto& e : r.errors)
            both = both || e.find("a tap names one of output, resource, trace, key and probe") != std::string::npos;
        CHECK(both);
        const auto ok = fw::parse_graph_text(
            head + "  - { trace: nav, publish: true }\n  - { key: nav/approach/x, record: true }\n", path);
        for (const auto& e : ok.errors) std::printf("    graph: %s\n", e.c_str());
        CHECK(ok.graph && ok.graph->spec.taps.size() == 2 && ok.graph->spec.taps[0].trace == "nav" &&
              ok.graph->spec.taps[0].publish && ok.graph->spec.taps[1].key == "nav/approach/x" &&
              ok.graph->spec.taps[1].record);
        fs::remove_all(root);
    }
    auto t = tree(
        std::string("inputs:\n  a: { type: fw/int32, mode: trigger, ") + kQ + " }\noutputs:\n  y: { type: fw/int32 }\n",
        "twice: { x: \"{a}\", y: \"{y}\" }");
    auto errors = [&](const fw::TapSpec& ts) {
        auto g = graph(t);
        g.taps.push_back(ts);
        return fw::Container(g).validate().errors;
    };
    auto has = [](const std::vector<std::string>& v, const std::string& part) {
        for (const auto& s : v)
            if (s.find(part) != std::string::npos) return true;
        std::printf("  missing: %s\n", part.c_str());
        for (const auto& s : v) std::printf("    have: %s\n", s.c_str());
        return false;
    };
    CHECK(errors({"", false, true, "", std::nullopt, "nav", "", std::nullopt}).empty());
    CHECK(has(errors({"", false, true, "", std::nullopt, "k", "", std::nullopt}), "'k' is not a behavior block"));
    CHECK(has(errors({"", false, true, "", std::nullopt, "", "nav/yy", std::nullopt}),
              "has no key 'yy'; did you mean 'y'?"));
    CHECK(
        has(errors({"", true, false, "", std::nullopt, "nav", "", std::nullopt}), "recording needs tap_record: true"));
    CHECK(has(errors({"", false, true, "", 1s, "nav", "", std::nullopt}), "period applies to a resource tap"));
    CHECK(errors({"", false, true, "", std::nullopt, "nav", "", 1s}).empty());
    CHECK(has(errors({"", false, true, "", std::nullopt, "", "nav/s", 1s}), "checkpoint applies to a trace tap"));
    CHECK(has(errors({"", false, true, "", std::nullopt, "nav", "", 0s}), "checkpoint must be greater than 0"));
    CHECK(has(errors({"nav.y", false, true, "", std::nullopt, "", "", 1s}), "checkpoint applies to a trace tap"));
}

int main() { return fwtest::run_all(); }
