// PERIOD on the ROS clock (§4.3): simulated time that runs, pauses, jumps forward (once, or every tick with catchup,
// at its own time) and back (starts again); no ticks before the clock has a time; the warning without /clock.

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

// A simulated clock the test moves by hand
class TestClock final : public fw::Clock {
public:
    fw::Time now() const override { return fw::Time{t.load()}; }
    bool simulated() const override { return true; }
    std::atomic<std::int64_t> t{0};
};

std::mutex mu;
std::vector<std::int64_t> plain, caught;  // tick stamps

// Stamps are read through the output
void plain_tick(int& out) { out = 0; }
struct Catch {
    void on_tick(int& out) { out = 1; }
};
void stamp_sink(fw::Msg<int> x) {
    std::lock_guard<std::mutex> lk(mu);
    (*x == 0 ? plain : caught).push_back(x.stamp().ns);
}
struct SlowTick {  // takes long: later ticks are coalesced
    void on_tick() { std::this_thread::sleep_for(30ms); }
};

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

std::vector<std::int64_t> got(const std::vector<std::int64_t>& v) {
    std::lock_guard<std::mutex> lk(mu);
    return v;
}
void clear() {
    std::lock_guard<std::mutex> lk(mu);
    plain.clear();
    caught.clear();
}

constexpr std::int64_t ms_ns = 1000000;

}  // namespace

FW_REGISTER_ALGORITHM(plain_tick, OUTPUTS(("out", int)), PERIOD(10ms));
FW_REGISTER_ALGORITHM_CLASS(Catch, OUTPUTS(("out", int)), ON_PERIOD(100ms, &Catch::on_tick, catchup, EMITS("out")));
FW_REGISTER_ALGORITHM(stamp_sink, INPUTS(("x", int, trigger, QUEUE(256, drop_oldest))));
FW_REGISTER_ALGORITHM_CLASS(SlowTick, ON_PERIOD(10ms, &SlowTick::on_tick));

namespace {

struct Box {
    std::shared_ptr<TestClock> clock = std::make_shared<TestClock>();
    Logs logs;
    std::unique_ptr<fw::Container> c;
    explicit Box(const fw::GraphSpec& g) { c = std::make_unique<fw::Container>(g, fw::Container::Options{clock, logs.sink()}); }
    // Moves simulated time and tells the box, as BoxNode does on /clock
    void set(std::int64_t ns) {
        clock->t = ns;
        c->clock_changed();
    }
    void settle() {
        std::this_thread::sleep_for(30ms);
        c->wait_quiescent(2s);
    }
};

fw::GraphSpec graph() {
    fw::GraphSpec g;
    g.add("p", "plain_tick").add("k", "Catch").add("s", "stamp_sink").add("s2", "stamp_sink");
    g.connect("p.out", "s.x").connect("k.out", "s2.x");
    return g;
}

}  // namespace

TEST_CASE(no_ticks_before_the_clock_has_a_time) {
    clear();
    Box b(graph());
    CHECK(b.c->configure() == fw::Result::ok && b.c->activate() == fw::Result::ok);
    std::this_thread::sleep_for(100ms);
    CHECK(got(plain).empty() && got(caught).empty());  // time 0: simulated time not received yet
    b.c->shutdown();
}

TEST_CASE(simulated_time_runs_and_pauses) {
    clear();
    Box b(graph());
    CHECK(b.c->configure() == fw::Result::ok && b.c->activate() == fw::Result::ok);
    const std::int64_t t0 = 1000 * ms_ns;
    b.set(t0);  // the first time: ticks start one period later
    b.settle();
    for (int k = 1; k <= 100; ++k) {  // 100 ms of simulated time in 1 ms steps
        b.set(t0 + k * ms_ns);
        std::this_thread::sleep_for(1ms);
    }
    b.settle();
    const auto p = got(plain);
    CHECK(p.size() == 10);  // a 10 ms PERIOD
    // A tick's stamp is the clock when the timer thread looks (§4.3): the step that made it due, or a later one
    // of its period when the clock went on before the thread ran (it is not waited for here)
    for (std::size_t i = 0; i < p.size(); ++i) {
        const std::int64_t due = t0 + static_cast<std::int64_t>(i + 1) * 10 * ms_ns;
        CHECK(p[i] >= due && p[i] < due + 10 * ms_ns);
    }
    CHECK(got(caught).size() == 1 && got(caught)[0] == t0 + 100 * ms_ns);
    // Paused: no ticks however long it stays
    std::this_thread::sleep_for(200ms);
    CHECK(got(plain).size() == 10);
    b.c->shutdown();
}

TEST_CASE(forward_jump_ticks_once_or_catches_up) {
    clear();
    Box b(graph());
    CHECK(b.c->configure() == fw::Result::ok && b.c->activate() == fw::Result::ok);
    const std::int64_t t0 = 5000 * ms_ns;
    b.set(t0);
    b.settle();
    b.set(t0 + 1000 * ms_ns);  // one second at once (fast replay)
    b.settle();
    std::this_thread::sleep_for(100ms);
    b.c->wait_quiescent(2s);
    const auto p = got(plain), k = got(caught);
    CHECK(p.size() == 1 && p[0] == t0 + 1000 * ms_ns);  // once, now, the missed ones skipped
    CHECK(k.size() == 10);                               // catchup: every missed tick
    for (std::size_t i = 0; i < k.size(); ++i) CHECK(k[i] == t0 + static_cast<std::int64_t>(i + 1) * 100 * ms_ns);
    // and on from there: the next plain tick 10 ms after the jump
    b.set(t0 + 1010 * ms_ns);
    b.settle();
    CHECK(got(plain).size() == 2 && got(plain)[1] == t0 + 1010 * ms_ns);
    const auto st = b.c->stats();
    for (const auto& h : st.handlers) CHECK(h.coalesced_ticks == 0);
    b.c->shutdown();
}

TEST_CASE(backward_jump_starts_again) {
    clear();
    Box b(graph());
    CHECK(b.c->configure() == fw::Result::ok && b.c->activate() == fw::Result::ok);
    const std::int64_t t0 = 10000 * ms_ns;
    b.set(t0);
    b.settle();
    b.set(t0 + 20 * ms_ns);
    b.settle();
    CHECK(got(plain).size() == 1);
    const std::int64_t back = 2000 * ms_ns;  // a bag played again from the start
    b.set(back);
    b.settle();
    CHECK(got(plain).size() == 1 && got(caught).empty());  // nothing caught up
    CHECK(b.logs.count("the ROS clock jumped back by 8020.0 ms; PERIOD starts again from the new time") == 1);
    b.set(back + 10 * ms_ns);
    b.settle();
    CHECK(got(plain).size() == 2 && got(plain)[1] == back + 10 * ms_ns);
    b.c->shutdown();
}

TEST_CASE(coalesced_while_a_tick_still_runs) {
    fw::GraphSpec g;
    g.add("t", "SlowTick");
    Box b(g);
    CHECK(b.c->configure() == fw::Result::ok && b.c->activate() == fw::Result::ok);
    const std::int64_t t0 = 1000 * ms_ns;
    b.set(t0);
    for (int k = 1; k <= 10; ++k) {  // a tick every 10 ms of simulated time, but each takes 30 ms of real time
        b.set(t0 + k * 10 * ms_ns);
        std::this_thread::sleep_for(5ms);
    }
    b.settle();
    const auto st = b.c->stats();
    bool coalesced = false;
    for (const auto& h : st.handlers)
        if (h.block == "t") coalesced = h.coalesced_ticks > 0 && h.calls < 10;
    CHECK(coalesced);
    b.c->shutdown();
}

TEST_CASE(warns_without_clock) {
    Box b(graph());
    CHECK(b.c->configure() == fw::Result::ok && b.c->activate() == fw::Result::ok);
    std::this_thread::sleep_for(5500ms);  // the clock stays at 0
    CHECK(b.logs.count("use_sim_time is on but /clock has not been received for 5 s") == 1);
    std::this_thread::sleep_for(1200ms);
    CHECK(b.logs.count("use_sim_time is on but /clock has not been received") == 1);  // once
    b.c->shutdown();
}

int main() { return fwtest::run_all(); }
