// M7 S0: cost of runtime fusion (§4.10 A), to decide whether compile-time fusion (`fw freeze`, §4.10 B) is worth it.
//
// Measures, inside one Container (no ROS):
//   chain/N   push -> N fwd blocks -> sink. The downstream of a block continues on the same worker (§4.3), so the
//             slope over N is the cost of one in-box edge and the intercept is the hand-off from push to a worker.
//   fanout    src -> {sink A, sink B}: one downstream continues inline, the other is dispatched to a worker.
//   period    a PERIOD(1ms) block -> chain of 4 -> sink: lateness of each tick and end-to-end latency.
//   baseline  the same chain as plain C++ calls (inlined, and through function pointers with a shared_ptr per hop):
//             the best case compile-time fusion could reach.
//
// Not a ctest: run bench_fusion in a Release build. Prints medians and percentiles in ns.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "fw/fw.hpp"

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

namespace {

std::int64_t now_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
}

// ---- blocks ----
std::atomic<std::int64_t> arrived_ns[2];
std::atomic<std::uint64_t> arrived_count[2];

void fwd(const int& x, int& y) { y = x; }
void sink_a(const int&) {
    arrived_ns[0].store(now_ns(), std::memory_order_relaxed);
    arrived_count[0].fetch_add(1, std::memory_order_release);
}
void sink_b(const int&) {
    arrived_ns[1].store(now_ns(), std::memory_order_relaxed);
    arrived_count[1].fetch_add(1, std::memory_order_release);
}

// Written only by their handlers (a block runs one call at a time); read after deactivate
std::vector<std::int64_t> tick_at;  // when the Ticker's handler ran
std::vector<std::int64_t> tick_e2e;  // Ticker handler -> sink_p, through 4 blocks
std::int64_t tick_sent = 0;
struct Ticker {
    void operator()(std::int64_t& out) {
        const auto t = now_ns();
        tick_at.push_back(t);
        out = t;
    }
};
void fwd64(const std::int64_t& x, std::int64_t& y) { y = x; }
void sink_p(const std::int64_t& sent) { tick_e2e.push_back(now_ns() - sent); }

}  // namespace

FW_REGISTER_ALGORITHM(fwd, INPUTS(("x", int, trigger)), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM(sink_a, INPUTS(("x", int, trigger)));
FW_REGISTER_ALGORITHM(sink_b, INPUTS(("x", int, trigger)));
FW_REGISTER_ALGORITHM_CLASS(Ticker, OUTPUTS(("out", std::int64_t)), PERIOD(1ms));
FW_REGISTER_ALGORITHM(fwd64, INPUTS(("x", std::int64_t, trigger)), OUTPUTS(("y", std::int64_t)));
FW_REGISTER_ALGORITHM(sink_p, INPUTS(("x", std::int64_t, trigger)));

namespace {

struct Summary {
    double p50, p90, p99, max;
};
Summary summarize(std::vector<std::int64_t> v) {
    std::sort(v.begin(), v.end());
    auto at = [&](double q) { return double(v[std::min(v.size() - 1, std::size_t(q * double(v.size())))]); };
    return {at(0.5), at(0.9), at(0.99), double(v.back())};
}
void print(const char* name, const Summary& s) {
    std::printf("%-22s p50 %9.0f  p90 %9.0f  p99 %9.0f  max %10.0f\n", name, s.p50, s.p90, s.p99, s.max);
}

void wait_for(int which, std::uint64_t target) {
    while (arrived_count[which].load(std::memory_order_acquire) < target) {
    }
}

// push -> N fwd -> sink, one message in flight at a time
Summary chain(int n, int rounds) {
    fw::GraphSpec g;
    g.add("b0", "fwd");
    for (int i = 1; i < n; ++i) g.add("b" + std::to_string(i), "fwd").connect("b" + std::to_string(i - 1) + ".y",
                                                                               "b" + std::to_string(i) + ".x");
    g.add("s", "sink_a").connect("b" + std::to_string(n - 1) + ".y", "s.x");
    fw::Container c(g);
    if (c.configure() != fw::Result::ok || c.activate() != fw::Result::ok) std::abort();
    std::vector<std::int64_t> lat;
    lat.reserve(std::size_t(rounds));
    for (int i = 0; i < rounds + 1000; ++i) {
        const auto before = arrived_count[0].load();
        const auto t0 = now_ns();
        c.push("b0.x", fw::make_msg(i, fw::Time{i + 1}));
        wait_for(0, before + 1);
        if (i >= 1000) lat.push_back(arrived_ns[0].load() - t0);  // first 1000 are warm-up
    }
    c.deactivate();
    c.cleanup();
    return summarize(std::move(lat));
}

// src -> {A, B}
void fanout(int rounds) {
    fw::GraphSpec g;
    g.add("src", "fwd").add("a", "sink_a").add("b", "sink_b").connect("src.y", "a.x").connect("src.y", "b.x");
    fw::Container c(g);
    if (c.configure() != fw::Result::ok || c.activate() != fw::Result::ok) std::abort();
    std::vector<std::int64_t> la, lb;
    for (int i = 0; i < rounds + 1000; ++i) {
        const auto ba = arrived_count[0].load(), bb = arrived_count[1].load();
        const auto t0 = now_ns();
        c.push("src.x", fw::make_msg(i, fw::Time{i + 1}));
        wait_for(0, ba + 1);
        wait_for(1, bb + 1);
        if (i >= 1000) {
            la.push_back(arrived_ns[0].load() - t0);
            lb.push_back(arrived_ns[1].load() - t0);
        }
    }
    c.deactivate();
    c.cleanup();
    print("fanout first", summarize(la));
    print("fanout second", summarize(lb));
}

// Jitter: |interval between consecutive wakes - period|. The timer re-bases after a missed tick (next = now +
// period), so lateness against a fixed grid is not defined over a whole run; the interval is.
std::vector<std::int64_t> jitter(const std::vector<std::int64_t>& at, std::int64_t p) {
    std::vector<std::int64_t> j;
    for (std::size_t i = 1; i < at.size(); ++i) j.push_back(std::llabs(at[i] - at[i - 1] - p));
    return j;
}

void period(int seconds) {
    fw::GraphSpec g;
    g.add("t", "Ticker").add("b0", "fwd64").connect("t.out", "b0.x");
    for (int i = 1; i < 4; ++i) g.add("b" + std::to_string(i), "fwd64").connect("b" + std::to_string(i - 1) + ".y",
                                                                                 "b" + std::to_string(i) + ".x");
    g.add("s", "sink_p").connect("b3.y", "s.x");
    tick_at.clear();
    tick_e2e.clear();
    tick_at.reserve(std::size_t(seconds) * 1100);
    tick_e2e.reserve(std::size_t(seconds) * 1100);
    fw::Container c(g);
    if (c.configure() != fw::Result::ok || c.activate() != fw::Result::ok) std::abort();
    std::this_thread::sleep_for(std::chrono::seconds(seconds));  // the main thread sleeps: no core is kept busy
    c.deactivate();
    c.cleanup();
    std::printf("period: %zu ticks in %d s\n", tick_at.size(), seconds);
    print("period jitter", summarize(jitter(tick_at, 1'000'000)));
    print("period tick->sink(4)", summarize(tick_e2e));
}

// The OS alone: one thread waking on the same 1 ms grid with the same primitive (condition_variable::wait_until
// on steady_clock), and with sleep_until
void os_period(int seconds, bool cv) {
    std::vector<std::int64_t> at, late;
    at.reserve(std::size_t(seconds) * 1100);
    late.reserve(std::size_t(seconds) * 1100);
    std::thread th([&] {
        std::mutex mu;
        std::condition_variable cond;
        auto next = Clock::now() + 1ms;
        const auto end = Clock::now() + std::chrono::seconds(seconds);
        std::unique_lock<std::mutex> lk(mu);
        while (next < end) {
            if (cv) cond.wait_until(lk, next, [] { return false; });
            else std::this_thread::sleep_until(next);
            const auto t = Clock::now();
            at.push_back(now_ns());
            late.push_back(std::chrono::duration_cast<std::chrono::nanoseconds>(t - next).count());
            next += 1ms;
            if (next <= Clock::now()) next = Clock::now() + 1ms;  // skip missed ticks, as the timer does
        }
    });
    th.join();
    print(cv ? "os cv jitter" : "os sleep jitter", summarize(jitter(at, 1'000'000)));
    print(cv ? "os cv lateness" : "os sleep lateness", summarize(late));
}

// ---- plain C++ baseline ----
__attribute__((noinline)) void fwd_ptr(const std::shared_ptr<const int>& x, std::shared_ptr<const int>& y) {
    y = std::make_shared<const int>(*x);
}
using Hop = void (*)(const std::shared_ptr<const int>&, std::shared_ptr<const int>&);

void baseline(int n, int rounds) {
    volatile Hop hop = &fwd_ptr;  // keeps the calls indirect, like a type-erased descriptor
    std::vector<std::int64_t> ind, inl;
    for (int r = 0; r < rounds; ++r) {
        auto t0 = now_ns();
        auto m = std::make_shared<const int>(r);
        for (int i = 0; i < n; ++i) {
            std::shared_ptr<const int> y;
            hop(m, y);
            m = std::move(y);
        }
        sink_a(*m);
        ind.push_back(now_ns() - t0);
        t0 = now_ns();
        int v = r;
        for (int i = 0; i < n; ++i) fwd(v, v);
        sink_a(v);
        inl.push_back(now_ns() - t0);
    }
    char name[64];
    std::snprintf(name, sizeof name, "base ptr+alloc/%d", n);
    print(name, summarize(ind));
    std::snprintf(name, sizeof name, "base inline/%d", n);
    print(name, summarize(inl));
}

}  // namespace

int main(int argc, char** argv) {
    const int rounds = argc > 1 ? std::atoi(argv[1]) : 20000;
    std::printf("rounds %d, %u hardware threads; times in ns\n", rounds, std::thread::hardware_concurrency());
    std::vector<std::pair<int, double>> med;
    for (int n : {1, 2, 4, 8, 16, 32}) {
        auto s = chain(n, rounds);
        char name[32];
        std::snprintf(name, sizeof name, "chain/%d", n);
        print(name, s);
        med.push_back({n, s.p50});
    }
    // least-squares fit of the medians: p50 = handoff + n * edge
    double sx = 0, sy = 0, sxx = 0, sxy = 0;
    for (auto [x, y] : med) sx += x, sy += y, sxx += double(x) * x, sxy += x * y;
    const double k = double(med.size());
    const double edge = (k * sxy - sx * sy) / (k * sxx - sx * sx);
    std::printf("fit: per edge %.0f ns, push->first worker %.0f ns\n", edge, (sy - edge * sx) / k);
    fanout(rounds);
    for (int n : {1, 8, 32}) baseline(n, rounds);
    const int secs = argc > 2 ? std::atoi(argv[2]) : 5;
    period(secs);
    os_period(secs, true);
    os_period(secs, false);
}
