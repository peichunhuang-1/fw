// Sync groups: the approximate rule, exact, SYNC_SLOP, stamps that do not increase, groups waiting for a latest
// input, SYNC_TIMEOUT on the ROS clock, the drain and EOS; the load checks (R3: a sync port on a cycle).

#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "check.hpp"
#include "fw/fw.hpp"
#include "../src/sync_match.hpp"

using namespace std::chrono_literals;

namespace {

std::mutex mu;
std::vector<std::string> events;

void ev(const std::string& e) {
    std::lock_guard<std::mutex> lk(mu);
    events.push_back(e);
}
std::vector<std::string> take() {
    std::lock_guard<std::mutex> lk(mu);
    auto v = std::move(events);
    events.clear();
    return v;
}
using Events = std::vector<std::string>;

std::string st(const fw::Msg<int>& m) { return std::to_string(m.stamp().ns); }
std::string opt(fw::Optional<const int&> v) { return v ? std::to_string(*v) : "-"; }

class TestClock final : public fw::Clock {
public:
    fw::Time now() const override { return fw::Time{t.load()}; }
    bool simulated() const override { return true; }
    std::atomic<std::int64_t> t{1};
};

// The value of a pushed message is its stamp
struct Pair {
    void on_pair(fw::Msg<int> a, fw::Msg<int> b, int& out) {
        ev("P " + st(a) + " " + st(b));
        out = 0;
    }
};
void stamp_sink(const fw::Msg<int>& m) { ev("out@" + st(m)); }

struct Slop {
    void on_pair(fw::Msg<int> a, fw::Msg<int> b) { ev("P " + st(a) + " " + st(b)); }
};
struct Exact {
    void on_pair(fw::Msg<int> a, fw::Msg<int> b) { ev("P " + st(a) + " " + st(b)); }
};
struct Three {
    void on_group(fw::Msg<int> a, fw::Msg<int> b, fw::Msg<int> c) { ev("P " + st(a) + " " + st(b) + " " + st(c)); }
};
void shorthand(const fw::Msg<int>& a, const fw::Msg<int>& b) { ev("S " + st(a) + " " + st(b)); }

struct WithLatest {
    void on_pair(fw::Msg<int> a, fw::Msg<int> b, const int& k) { ev("P " + st(a) + " " + st(b) + " k" + std::to_string(k)); }
};

struct Timed {
    void on_pair(fw::Msg<int> a, fw::Msg<int> b, int& out) {
        ev("P " + st(a) + " " + st(b));
        out = 0;
    }
    void on_timeout(fw::Optional<const int&> a, fw::Optional<const int&> b, int& out) {
        ev("T " + opt(a) + " " + opt(b));
        out = 1;
    }
    void on_eos() { ev("eos"); }
};
struct TimedExact {
    void on_pair(fw::Msg<int> a, fw::Msg<int> b) { ev("P " + st(a) + " " + st(b)); }
    void on_timeout(fw::Optional<const int&> a, fw::Optional<const int&> b) { ev("T " + opt(a) + " " + opt(b)); }
};
struct TimedLatest {
    void on_pair(fw::Msg<int> a, fw::Msg<int> b, const int&) { ev("P " + st(a) + " " + st(b)); }
    void on_timeout(fw::Optional<const int&> a, fw::Optional<const int&> b, const int& k) {
        ev("T " + opt(a) + " " + opt(b) + " k" + std::to_string(k));
    }
};

// A slow handler beside the group: the group's wait is what the detection judges
struct Waits {
    void on_pair(const int&, const int&) {}
    void on_slow(const int&) { std::this_thread::sleep_for(40ms); }
};
struct Depth {
    void on_pair(const int&, const int&) {}
};

// One thread, so the arrival order is the script's
void pair_script(fw::DriverContext& ctx) {
    auto a = [&](int t) { ctx.emit("a", t, fw::Time{t}); };
    auto b = [&](int t) { ctx.emit("b", t, fw::Time{t}); };
    a(10), b(11), a(20), b(21), a(30), b(31);  // the last pair has no next item to confirm it
    ctx.eos();
}
void leftover_script(fw::DriverContext& ctx) {
    auto a = [&](int t) { ctx.emit("a", t, fw::Time{t}); };
    auto b = [&](int t) { ctx.emit("b", t, fw::Time{t}); };
    a(10), b(11), a(100), a(200);
    ctx.eos();
}
void relay_int(const int& x, int& y) { y = x; }

// A sync port on a cycle (R3)
struct CycleSync {
    void on_pair(const int&, const int&, int& out) { out = 0; }
};
void loop_back(const int& x, int& y) { y = x; }
struct LoopLatest {
    void on_x(const int&, const int&, int& y) { y = 0; }
};
struct SyncOnly {
    void on_x(const int&) {}
};

fw::Msg<int> at(int t) { return fw::make_msg(t, fw::Time{t}); }

struct Logs {
    std::mutex m;
    std::vector<std::string> lines;
    fw::LogSink sink() {
        return [this](fw::Severity, const std::string& s) {
            std::lock_guard<std::mutex> lk(m);
            lines.push_back(s);
        };
    }
    int count(const std::string& part) {
        std::lock_guard<std::mutex> lk(m);
        int n = 0;
        for (const auto& l : lines) n += l.find(part) != std::string::npos;
        return n;
    }
};

struct Box {
    std::shared_ptr<TestClock> clock = std::make_shared<TestClock>();
    Logs logs;
    std::unique_ptr<fw::Container> c;
    explicit Box(const fw::GraphSpec& g) {
        take();
        c = std::make_unique<fw::Container>(g, fw::Container::Options{clock, logs.sink()});
    }
    // Through the port's relay, one at a time: the arrival order is the test's
    void in(const std::string& port, int t) {
        c->push("r_" + port + ".x", at(t));
        c->wait_quiescent(2s);
    }
    void value(const std::string& port, int v) {
        c->push("r_" + port + ".x", fw::make_msg(v, fw::Time{0}));
        c->wait_quiescent(2s);
    }
    bool start() { return c->configure() == fw::Result::ok && c->activate() == fw::Result::ok; }
    void set(std::int64_t ns) {
        clock->t = ns;
        c->clock_changed();
    }
    // Waits for a timer-driven change: real time passes, the box goes quiet
    void settle() {
        std::this_thread::sleep_for(30ms);
        c->wait_quiescent(2s);
    }
    std::uint64_t unmatched(const std::string& port) const {
        for (const auto& p : c->stats().ports)
            if (p.port == port) return p.sync_unmatched;
        return ~std::uint64_t{0};
    }
    fw::SyncStats sync(const std::string& block) const {
        for (const auto& s : c->stats().syncs)
            if (s.block == block) return s;
        return {};
    }
};

// Block p of the type, each named port fed by its own relay r_<port> (a sync port needs an upstream)
fw::GraphSpec fed(const std::string& type, const std::vector<std::string>& ports = {"a", "b"}) {
    fw::GraphSpec g;
    g.add("p", type);
    for (const auto& q : ports) {
        g.add("r_" + q, "relay_int");
        g.connect("r_" + q + ".y", "p." + q);
    }
    return g;
}

bool load_error(const fw::GraphSpec& g, const std::string& part) {
    const auto e = fw::Container(g).validate().errors;
    for (const auto& x : e)
        if (x.find(part) != std::string::npos) return true;
    std::printf("  no such load error: %s\n", part.c_str());
    for (const auto& x : e) std::printf("    have: %s\n", x.c_str());
    return false;
}

}  // namespace

FW_REGISTER_ALGORITHM_CLASS(Pair, OUTPUTS(("out", int)),
                            ON_SYNC((("a", int), ("b", int)), &Pair::on_pair, EMITS("out")));
FW_REGISTER_ALGORITHM(stamp_sink, INPUTS(("x", int, trigger, QUEUE(16, drop_oldest))));
FW_REGISTER_ALGORITHM_CLASS(Slop, ON_SYNC((("a", int), ("b", int)), &Slop::on_pair), OPTIONS(SYNC_SLOP(std::chrono::nanoseconds(50))));
FW_REGISTER_ALGORITHM_CLASS(Exact, ON_SYNC((("a", int), ("b", int)), &Exact::on_pair), OPTIONS(SYNC_EXACT));
FW_REGISTER_ALGORITHM_CLASS(Three, ON_SYNC((("a", int), ("b", int), ("c", int)), &Three::on_group));
FW_REGISTER_ALGORITHM(shorthand, INPUTS(("a", int, sync), ("b", int, sync)));
FW_REGISTER_ALGORITHM_CLASS(WithLatest, INPUTS(("k", int, latest)),
                            ON_SYNC((("a", int), ("b", int)), &WithLatest::on_pair, USES("k")));
FW_REGISTER_ALGORITHM_CLASS(Timed, OUTPUTS(("out", int)),
                            ON_SYNC((("a", int), ("b", int)), &Timed::on_pair, EMITS("out")),
                            SYNC_TIMEOUT(200ms, &Timed::on_timeout, EMITS("out")), ON_EOS(&Timed::on_eos));
FW_REGISTER_ALGORITHM_CLASS(TimedExact, ON_SYNC((("a", int), ("b", int)), &TimedExact::on_pair),
                            SYNC_TIMEOUT(200ms, &TimedExact::on_timeout), OPTIONS(SYNC_EXACT));
FW_REGISTER_ALGORITHM_CLASS(TimedLatest, INPUTS(("k", int, latest)),
                            ON_SYNC((("a", int), ("b", int)), &TimedLatest::on_pair, USES("k")),
                            SYNC_TIMEOUT(200ms, &TimedLatest::on_timeout, USES("k")));
FW_REGISTER_ALGORITHM_CLASS(Waits, ON_SYNC((("a", int), ("b", int)), &Waits::on_pair, MAX_WAIT(1ms)),
                            ON(("slow", int, trigger), &Waits::on_slow));
FW_REGISTER_ALGORITHM_CLASS(Depth, ON_SYNC((("a", int, QUEUE(2, drop_newest)), ("b", int)), &Depth::on_pair));
FW_REGISTER_DRIVER(pair_script, OUTPUTS(("a", int), ("b", int)));
FW_REGISTER_DRIVER(leftover_script, OUTPUTS(("a", int), ("b", int)));
FW_REGISTER_ALGORITHM(relay_int, INPUTS(("x", int, trigger)), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM_CLASS(CycleSync, OUTPUTS(("out", int)),
                            ON_SYNC((("a", int), ("b", int)), &CycleSync::on_pair, EMITS("out")));
FW_REGISTER_ALGORITHM(loop_back, INPUTS(("x", int, trigger)), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM_CLASS(LoopLatest, INPUTS(("k", int, latest)), OUTPUTS(("y", int)),
                            ON(("x", int, trigger), &LoopLatest::on_x, USES("k"), EMITS("y")));
FW_REGISTER_ALGORITHM_CLASS(SyncOnly, ON(("x", int, trigger), &SyncOnly::on_x), OPTIONS(SYNC_EXACT));

// ---- the rule alone ----

namespace {
// One step over literal queues
fw::internal::SyncStep step(const std::vector<std::vector<std::int64_t>>& q, std::optional<std::int64_t> slop = {},
                            const std::vector<bool>& ended = {}) {
    return fw::internal::approximate_step(
        q.size(), slop, [&](std::size_t p) { return q[p].size(); }, [&](std::size_t p, std::size_t i) { return q[p][i]; },
        [&](std::size_t p) { return !ended.empty() && ended[p]; });
}
}  // namespace

TEST_CASE(the_distance_growing_settles_the_group) {
    using S = fw::internal::SyncStep;
    CHECK(step({{}, {}}).kind == S::Kind::wait);
    CHECK(step({{5}, {}}).kind == S::Kind::wait);
    CHECK(step({{99}, {100}}).kind == S::Kind::wait);                                   // no next item on the oldest port
    CHECK(step({{99, 132}, {100}}).kind == S::Kind::emit);                              // farther: this is the best
    auto s = step({{66, 99}, {100}});                                             // closer: skip the oldest
    CHECK(s.kind == S::Kind::skip && s.port == 0);
    s = step({{100}, {66, 99}});
    CHECK(s.kind == S::Kind::skip && s.port == 1);
    CHECK(step({{7}, {7}}).kind == S::Kind::emit);                                      // no span: nothing can be better
    CHECK(step({{99}, {100}}, {}, {true, false}).kind == S::Kind::emit);                // an ended port has no next item
    CHECK(step({{99}, {100}}, {}, {false, true}).kind == S::Kind::wait);                // only the oldest port's next matters
    CHECK(step({{0}, {100}}, 50).kind == S::Kind::skip);                                // beyond the slop
    CHECK(step({{0}, {}, {100}}, 50).kind == S::Kind::skip);                            // even with a port still empty
    CHECK(step({{0, 40}, {30}}, 50).kind == S::Kind::skip);                             // 30 -> 10
    CHECK(step({{10, 40}, {11}}, 50).kind == S::Kind::emit);
}

// ---- in the box ----

TEST_CASE(different_rates_pair_each_slow_item_with_its_nearest) {
    Box b(fed("Pair"));
    CHECK(b.start());
    for (int t : {0, 33, 66, 99}) b.in("a", t);
    b.in("b", 100);
    b.c->wait_quiescent(2s);
    CHECK(take().empty());  // 99 may still be beaten by the next item
    b.in("a", 132);
    b.c->wait_quiescent(2s);
    CHECK((take() == Events{"P 99 100"}));
    CHECK(b.unmatched("a") == 3);
    CHECK(b.sync("p").groups == 1);
    CHECK(b.sync("p").span.count == 1);
    b.c->shutdown();
}

TEST_CASE(the_shorthand_and_three_ports) {
    {
        Box b(fed("shorthand"));
        CHECK(b.start());
        b.in("a", 5);
        b.in("b", 5);
        b.c->wait_quiescent(2s);
        CHECK((take() == Events{"S 5 5"}));  // same stamp: at once
        b.c->shutdown();
    }
    Box b(fed("Three", {"a", "b", "c"}));
    CHECK(b.start());
    b.in("a", 10);
    b.in("b", 12);
    b.in("c", 11);
    b.c->wait_quiescent(2s);
    CHECK(take().empty());
    b.in("a", 40);  // a's next moves away
    b.c->wait_quiescent(2s);
    CHECK((take() == Events{"P 10 12 11"}));
    b.c->shutdown();
}

TEST_CASE(the_output_takes_the_first_ports_stamp) {
    auto g = fed("Pair");
    g.add("s", "stamp_sink");
    g.connect("p.out", "s.x");
    Box b(g);
    CHECK(b.start());
    b.in("a", 20);
    b.in("b", 10);
    b.in("b", 50);  // b was the oldest; its next is farther
    b.c->wait_quiescent(2s);
    CHECK((take() == Events{"P 20 10", "out@20"}));
    b.c->shutdown();
}

TEST_CASE(slop_drops_what_can_never_pair) {
    Box b(fed("Slop"));
    CHECK(b.start());
    b.in("a", 0);
    b.in("b", 100);
    b.c->wait_quiescent(2s);
    CHECK(b.unmatched("a") == 1);
    b.in("a", 90);
    b.in("a", 180);
    b.c->wait_quiescent(2s);
    CHECK((take() == Events{"P 90 100"}));
    b.c->shutdown();
}

TEST_CASE(exact_takes_equal_stamps_and_drops_older_ones) {
    Box b(fed("Exact"));
    CHECK(b.start());
    for (int t : {1, 2, 3}) b.in("a", t);
    b.in("b", 3);
    b.c->wait_quiescent(2s);
    CHECK((take() == Events{"P 3 3"}));  // at once, no next item needed
    CHECK(b.unmatched("a") == 2);
    b.in("b", 4);
    b.in("a", 5);
    b.c->wait_quiescent(2s);
    CHECK(take().empty());
    b.c->shutdown();
}

TEST_CASE(losing_items_before_any_group_warns_once) {
    constexpr const char* kWarning = "no group has formed yet";
    {   // Exact: stamps that never meet overflow the queues
        Box b(fed("Exact"));
        CHECK(b.start());
        for (int i = 1; i <= 15; ++i) {
            b.in("a", 2 * i);
            b.in("b", 2 * i + 1);
        }
        b.c->wait_quiescent(2s);
        CHECK(b.logs.count(kWarning) == 1);
        b.c->shutdown();
    }
    {   // SYNC_SLOP: items too far apart are unmatched at once
        Box b(fed("Slop"));
        CHECK(b.start());
        b.in("a", 1000);
        b.in("b", 2000);
        b.in("a", 3000);
        b.c->wait_quiescent(2s);
        CHECK(b.logs.count(kWarning) == 1);
        b.c->shutdown();
    }
    {   // Different rates: items are skipped, but groups form first
        Box b(fed("Exact"));
        CHECK(b.start());
        b.in("a", 1);
        b.in("b", 1);
        for (int i = 2; i <= 15; ++i) b.in("a", i);
        b.in("b", 15);
        b.c->wait_quiescent(2s);
        CHECK(b.logs.count(kWarning) == 0);
        b.c->shutdown();
    }
    {   // SYNC_TIMEOUT takes what does not pair
        Box b(fed("TimedExact"));
        CHECK(b.start());
        for (int i = 1; i <= 15; ++i) {
            b.in("a", 2 * i);
            b.in("b", 2 * i + 1);
        }
        b.c->wait_quiescent(2s);
        CHECK(b.logs.count(kWarning) == 0);
        b.c->shutdown();
    }
}

TEST_CASE(stamps_that_do_not_increase_are_dropped) {
    Box b(fed("Pair"));
    CHECK(b.start());
    b.in("a", 10);
    b.in("a", 10);
    b.in("a", 5);
    for (const auto& p : b.c->stats().ports)
        if (p.port == "a") CHECK(p.sync_out_of_order == 2);
    CHECK(b.logs.count("a stamp did not increase") == 1);
    b.c->shutdown();
}

TEST_CASE(a_full_queue_counts_and_keeps_matching) {
    Box b(fed("Pair"));  // depth 10 by default
    CHECK(b.start());
    for (int t = 1; t <= 15; ++t) b.in("a", t);
    bool seen = false;
    for (const auto& p : b.c->stats().ports)
        if (p.port == "a") seen = p.dropped == 5;
    CHECK(seen);
    b.c->shutdown();
}

TEST_CASE(a_port_keeps_its_queue_options) {
    Box b(fed("Depth"));
    CHECK(b.start());
    for (int t : {1, 2, 3}) b.in("a", t);
    bool seen = false;
    for (const auto& p : b.c->stats().ports)
        if (p.port == "a") seen = p.dropped == 1 && p.received == 3;
    CHECK(seen);
    b.c->shutdown();
}

TEST_CASE(max_wait_judges_the_group) {
    auto g = fed("Waits", {"a", "b", "slow"});
    g.box("box").stats_window = 20ms;
    Box b(g);
    CHECK(b.start());
    b.c->push("r_slow.x", at(1));
    std::this_thread::sleep_for(5ms);  // on_slow runs
    b.c->push("r_a.x", at(5));
    b.c->push("r_b.x", at(5));
    b.c->wait_quiescent(2s);
    const auto end = std::chrono::steady_clock::now() + 2s;
    while (b.logs.count("on_pair(a)") == 0 && std::chrono::steady_clock::now() < end) std::this_thread::sleep_for(2ms);
    CHECK(b.logs.count("on_pair(a)") >= 1);
    b.c->shutdown();
}

TEST_CASE(a_group_waits_for_its_latest_input) {
    Box b(fed("WithLatest", {"a", "b", "k"}));
    CHECK(b.start());
    b.in("a", 5);
    b.in("b", 5);
    b.c->wait_quiescent(2s);
    CHECK(take().empty());
    CHECK(b.sync("p").groups == 1);
    b.value("k", 7);
    b.c->wait_quiescent(2s);
    CHECK((take() == Events{"P 5 5 k7"}));
    b.c->shutdown();
}

TEST_CASE(timeout_hands_over_what_arrived) {
    auto g = fed("Timed");
    g.add("s", "stamp_sink");
    g.connect("p.out", "s.x");
    Box b(g);
    CHECK(b.start());
    b.set(1000);
    b.in("a", 70);
    b.c->wait_quiescent(2s);
    b.set(1000 + 199'000'000);
    b.settle();
    CHECK(take().empty());
    b.set(1000 + 200'000'000);
    b.settle();
    CHECK((take() == Events{"T 70 -", "out@70"}));
    CHECK(b.sync("p").timeouts == 1);
    b.c->shutdown();
}

TEST_CASE(timeout_with_every_port_present_is_a_group) {
    Box b(fed("Timed"));
    CHECK(b.start());
    b.set(1000);
    b.in("a", 10);
    b.in("b", 11);  // complete, only the next item to confirm is missing
    b.c->wait_quiescent(2s);
    CHECK(take().empty());
    b.set(1000 + 200'000'000);
    b.settle();
    CHECK((take() == Events{"P 10 11"}));
    CHECK(b.sync("p").timeouts == 0);
    b.c->shutdown();
}

TEST_CASE(timeout_runs_group_by_group_and_exact_takes_its_stamp) {
    Box b(fed("TimedExact"));
    CHECK(b.start());
    b.set(1000);
    b.in("a", 1);
    b.in("b", 2);
    b.c->wait_quiescent(2s);
    b.set(1000 + 300'000'000);
    b.settle();
    CHECK((take() == Events{"T 1 -", "T - 2"}));
    b.c->shutdown();
}

TEST_CASE(skipped_items_do_not_go_to_timeout) {
    Box b(fed("Timed"));
    CHECK(b.start());
    b.set(1000);
    for (int t : {0, 33, 66, 99, 132}) b.in("a", t);
    b.in("b", 100);
    b.c->wait_quiescent(2s);
    CHECK((take() == Events{"P 99 100"}));
    CHECK(b.unmatched("a") == 3);
    b.set(1000 + 200'000'000);
    b.settle();
    CHECK((take() == Events{"T 132 -"}));  // the one left over
    b.c->shutdown();
}

TEST_CASE(a_blocked_timeout_group_waits_for_its_latest) {
    Box b(fed("TimedLatest", {"a", "b", "k"}));
    CHECK(b.start());
    b.set(1000);
    b.in("a", 3);
    b.c->wait_quiescent(2s);
    b.set(1000 + 200'000'000);
    b.settle();
    CHECK(take().empty());
    b.value("k", 9);
    b.c->wait_quiescent(2s);
    CHECK((take() == Events{"T 3 - k9"}));
    b.c->shutdown();
}

TEST_CASE(the_clock_going_back_starts_over) {
    Box b(fed("Pair"));
    CHECK(b.start());
    b.set(1000);
    b.settle();
    b.in("a", 500);
    b.set(10);
    b.settle();
    CHECK(b.unmatched("a") == 1);
    b.in("a", 5);  // not out of order any more
    b.in("b", 5);
    b.c->wait_quiescent(2s);
    CHECK((take() == Events{"P 5 5"}));
    b.c->shutdown();
}

TEST_CASE(deactivate_settles_complete_groups_then_times_out_the_rest) {
    Box b(fed("Timed"));
    CHECK(b.start());
    b.in("a", 10);
    b.in("b", 11);
    b.in("b", 50);
    b.c->wait_quiescent(2s);
    CHECK((take() == Events{}));  // a is the oldest and has no next item
    CHECK(b.c->deactivate() == fw::Result::ok);
    CHECK((take() == Events{"P 10 11", "T - 50"}));
    CHECK(b.c->activate() == fw::Result::ok);  // a new round: stamps start over, no leftovers
    b.in("a", 1);
    b.in("b", 1);
    b.c->wait_quiescent(2s);
    CHECK((take() == Events{"P 1 1"}));
    b.c->shutdown();
}

TEST_CASE(deactivate_without_timeout_discards_the_rest) {
    Box b(fed("Pair"));
    CHECK(b.start());
    b.in("a", 10);
    b.in("b", 11);
    b.in("b", 50);
    CHECK(b.c->deactivate() == fw::Result::ok);
    CHECK((take() == Events{"P 10 11"}));
    CHECK(b.c->stats().discarded_blocked == 1);
    b.c->shutdown();
}

TEST_CASE(deactivate_with_a_timeout_that_cannot_run_discards) {
    Box b(fed("TimedLatest", {"a", "b", "k"}));
    CHECK(b.start());
    b.in("a", 10);
    CHECK(b.c->deactivate() == fw::Result::ok);
    CHECK(take().empty());
    CHECK(b.c->stats().discarded_blocked == 1);
    b.c->shutdown();
}

TEST_CASE(eos_keeps_the_last_group) {
    fw::GraphSpec g;
    g.add("d", "pair_script").add("p", "Timed");
    g.connect("d.a", "p.a").connect("d.b", "p.b");
    Box b(g);
    CHECK(b.start());
    const auto end = std::chrono::steady_clock::now() + 5s;
    while (!b.c->eos_done() && std::chrono::steady_clock::now() < end) std::this_thread::sleep_for(2ms);
    CHECK(b.c->eos_done());
    CHECK((take() == Events{"P 10 11", "P 20 21", "P 30 31", "eos"}));
    b.c->shutdown();
}

TEST_CASE(eos_gives_the_leftovers_to_timeout_before_on_eos) {
    fw::GraphSpec g;
    g.add("d", "leftover_script").add("p", "Timed");
    g.connect("d.a", "p.a").connect("d.b", "p.b");
    Box b(g);
    CHECK(b.start());
    const auto end = std::chrono::steady_clock::now() + 5s;
    while (!b.c->eos_done() && std::chrono::steady_clock::now() < end) std::this_thread::sleep_for(2ms);
    CHECK(b.c->eos_done());
    CHECK((take() == Events{"P 10 11", "T 100 -", "T 200 -", "eos"}));
    b.c->shutdown();
}

// ---- load checks ----

TEST_CASE(r3_rejects_sync_on_a_cycle) {
    fw::GraphSpec g;
    g.add("p", "CycleSync").add("r", "loop_back").add("rb", "relay_int");
    g.connect("p.out", "r.x").connect("r.y", "p.a").connect("rb.y", "p.b");
    CHECK(load_error(g, "R3: sync input 'p.a'"));
    // What it marks on the graph: the port and the cycle's connections, not the other input's
    const auto report = fw::Container(g).validate();
    for (const auto& d : report.diagnostics) {
        if (d.where.rule != "R3") continue;
        CHECK(d.where.ports == std::vector<std::string>{"p.a"});
        const std::vector<std::pair<std::string, std::string>> cycle{{"r.y", "p.a"}, {"p.out", "r.x"}};
        CHECK(d.where.edges == cycle);
    }
}

TEST_CASE(r3_counts_latest_connections) {
    fw::GraphSpec g;
    g.add("p", "CycleSync").add("r", "LoopLatest").add("up", "relay_int").add("rb", "relay_int");
    g.connect("p.out", "r.k").connect("up.y", "r.x").connect("r.y", "p.a").connect("rb.y", "p.b");
    CHECK(load_error(g, "R3: sync input 'p.a'"));
}

TEST_CASE(a_sync_port_needs_an_upstream) {
    auto g = fed("Pair", {"a"});
    CHECK(load_error(g, "sync input 'b' is not connected"));
}

TEST_CASE(sync_options_need_sync_ports) {
    fw::GraphSpec g;
    g.add("p", "SyncOnly");
    CHECK(load_error(g, "SYNC_EXACT / SYNC_SLOP need sync ports"));
}

int main() { return fwtest::run_all(); }
