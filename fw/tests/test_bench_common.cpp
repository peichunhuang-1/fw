// The benchmark suite's own instruments (plan 2026-12-03 benchmark §6.1): the latency histogram's percentiles, the
// report's JSON, fw's thread names as /proc and the Mach thread list show them, and a known CPU burst on a named
// thread found by the burst monitor with that name.

#include <algorithm>
#include <atomic>
#include <cmath>
#include <chrono>
#include <cstdint>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "../bench/bench_common.hpp"
#include "check.hpp"
#include "fw/fw.hpp"

using namespace std::chrono_literals;
namespace fb = fw::bench;

namespace {
void sink(const int&) {}
}  // namespace

FW_REGISTER_ALGORITHM(sink, INPUTS(("x", int, trigger)));

namespace {

bool within(std::int64_t got, std::int64_t want, double rel) {
    const double e = std::abs(double(got - want)) / double(std::max<std::int64_t>(want, 1));
    if (e > rel) std::printf("  %lld vs %lld: %.2f%% off (at most %.2f%%)\n", (long long)got, (long long)want, e * 100, rel * 100);
    return e <= rel;
}

// Whether the sample has a thread of that name, quietly (has_thread says what it saw instead)
bool named(const std::vector<fb::ThreadSample>& ts, const std::string& name) {
    return std::any_of(ts.begin(), ts.end(), [&](const fb::ThreadSample& t) { return t.name == name; });
}

bool has_thread(const std::vector<fb::ThreadSample>& ts, const std::string& name) {
    for (const auto& t : ts)
        if (t.name == name) return true;
    std::printf("  no thread named %s; have:", name.c_str());
    for (const auto& t : ts) std::printf(" [%s]", t.name.c_str());
    std::printf("\n");
    return false;
}

}  // namespace

TEST_CASE(histogram_percentiles_are_within_their_precision) {
    fb::LatencyHistogram h;
    CHECK(h.count() == 0 && h.percentile(0.5) == 0 && h.max() == 0);
    for (std::int64_t v = 1; v <= 100000; ++v) h.record(v * 1000);  // 1 us .. 100 ms, uniform
    CHECK(h.count() == 100000);
    CHECK(h.min() == 1000 && h.max() == 100'000'000);
    CHECK(within(h.percentile(0.50), 50'000'000, 0.016));
    CHECK(within(h.percentile(0.99), 99'000'000, 0.016));
    CHECK(within(h.percentile(0.999), 99'900'000, 0.016));
    CHECK(within(h.percentile(0.9999), 99'990'000, 0.016));
    CHECK(h.percentile(1.0) == h.max());
    CHECK(within(static_cast<std::int64_t>(h.mean()), 50'000'500, 0.0001));
    // Small values are exact
    fb::LatencyHistogram s;
    for (int v : {3, 3, 3, 7, 100}) s.record(v);
    CHECK(s.percentile(0.5) == 3 && s.percentile(0.8) == 7 && s.max() == 100);
    // One outlier among many: p99.99 of 100k samples sees it only when it is in the top 0.01%
    fb::LatencyHistogram o;
    for (int i = 0; i < 99999; ++i) o.record(10'000);
    o.record(2'000'000);
    CHECK(within(o.percentile(0.99), 10'000, 0.016));
    CHECK(o.max() == 2'000'000);
    CHECK(o.above(1'000'000) == 1);
    // merge
    fb::LatencyHistogram m;
    m.merge(o);
    m.merge(s);
    CHECK(m.count() == o.count() + s.count() && m.min() == 3 && m.max() == 2'000'000);
    // Random values against the exact sorted percentile
    std::mt19937_64 rng(42);
    std::lognormal_distribution<double> dist(11.0, 1.5);  // around 60 us with a long tail
    std::vector<std::int64_t> vals;
    fb::LatencyHistogram r;
    for (int i = 0; i < 200000; ++i) {
        const auto v = static_cast<std::int64_t>(dist(rng));
        vals.push_back(v);
        r.record(v);
    }
    std::sort(vals.begin(), vals.end());
    for (double q : {0.5, 0.95, 0.99, 0.999}) {
        const auto exact = vals[static_cast<std::size_t>(std::ceil(q * double(vals.size()))) - 1];
        CHECK(within(r.percentile(q), exact, 0.016));
    }
}

TEST_CASE(report_json_has_the_schema_run_bench_reads) {
    fb::LatencyHistogram h;
    h.record(1500);
    fb::Report rep("bench_x");
    rep.add_case("one \"quoted\"", fb::Json::Object().raw("latency", h.json()).add("cpu_pct", 1.5).str(), "g1");
    rep.skip_case("rt", "missing CAP_SYS_NICE");
    rep.note("a\nb");
    const std::string j = rep.json();
    CHECK(j.find("\"bench\":\"bench_x\"") != std::string::npos);
    CHECK(j.find("\"name\":\"one \\\"quoted\\\"\"") != std::string::npos);
    CHECK(j.find("\"group\":\"g1\"") != std::string::npos);
    CHECK(j.find("\"p99_99_ns\":1500") != std::string::npos);
    CHECK(j.find("\"skipped\":\"missing CAP_SYS_NICE\"") != std::string::npos);
    CHECK(j.find("\"a\\nb\"") != std::string::npos);
    CHECK(fb::Json::num(std::nan("")) == "null");
}

TEST_CASE(fw_threads_carry_their_role_names) {
    fw::GraphSpec g;
    g.add("s", "sink");
    fw::Container c(g);
    CHECK(c.configure() == fw::Result::ok);
    CHECK(c.activate() == fw::Result::ok);
    c.push("s.x", fw::make_msg(1, fw::Time{1}));
    CHECK(c.wait_quiescent(5s));
#if defined(__linux__) || defined(__APPLE__)
    // Each of fw's threads names itself when it first runs. On a busy machine the timer, or the worker that did not
    // take the message, may not have run yet when activate() and the message are done: wait for the names, at most 5 s
    // (docs/plans/issues/2026-12-19-thread-names-checked-before-they-run.md)
    auto ts = fb::sample_threads();
    const auto end = std::chrono::steady_clock::now() + 5s;
    while (!(named(ts, "fw:worker-0") && named(ts, "fw:timer")) && std::chrono::steady_clock::now() < end) {
        std::this_thread::sleep_for(1ms);
        ts = fb::sample_threads();
    }
    CHECK(has_thread(ts, "fw:worker-0"));
    CHECK(has_thread(ts, "fw:timer"));
    CHECK(fb::thread_role("fw:worker-1") == "fw:worker");
    CHECK(fb::thread_role("fw:grp-loop") == "fw:grp-loop");
#endif
    c.shutdown();
}

TEST_CASE(burst_monitor_names_the_thread_that_burned) {
#if defined(__linux__) || defined(__APPLE__)
    fb::BurstMonitor::Options o;
    o.window = 5ms;
    o.abs_threshold_ns = 1'000'000;
    o.warmup = 10;
    fb::BurstMonitor mon(o);
    std::atomic<bool> go{false}, done{false};
    std::thread t([&] {
        fb::name_thread("fw:calib");
        while (!go) std::this_thread::sleep_for(1ms);
        fb::burn_cpu(20'000'000);  // 20 ms of CPU
        done = true;
    });
    mon.start();
    std::this_thread::sleep_for(150ms);  // the baseline: an idle thread
    mon.mark("injected");
    go = true;
    while (!done) std::this_thread::sleep_for(1ms);
    std::this_thread::sleep_for(30ms);
    mon.stop();
    t.join();
    std::int64_t burned = 0;
    for (const auto& e : mon.events())
        if (e.thread == "fw:calib") {
            burned += e.cpu_ns;
            CHECK(e.label == "injected");
        }
    // The windows that saw the burn: at least half of it (a window's share under the threshold is not an event)
    if (burned < 10'000'000) std::printf("  burned in events: %lld ns\n", (long long)burned);
    CHECK(burned >= 10'000'000);
    CHECK(mon.windows() > 20);
    CHECK(mon.json().find("\"fw:calib\"") != std::string::npos);
#endif
}

TEST_CASE(memory_probe_reads_this_process) {
    const auto m = fb::probe_memory();
#if defined(__linux__) || defined(__APPLE__)
    CHECK(m.rss_kb > 0);
    CHECK(m.threads >= 1);
    CHECK(m.fds > 0);
#endif
#if defined(__linux__)
    // Touched pages are private dirty memory; an untouched allocation is not (the zero-page trap, plan §3.1)
    const auto before = fb::probe_memory();
    std::vector<unsigned char> buf(64u << 20);
    for (std::size_t i = 0; i < buf.size(); i += 4096) buf[i] = static_cast<unsigned char>(i >> 12 | 1);
    const auto after = fb::probe_memory();
    CHECK(after.private_dirty_kb - before.private_dirty_kb >= 60 * 1024);
    CHECK(after.pss_kb > 0);
#endif
    const auto r0 = fb::probe_rusage();
    fb::burn_cpu(5'000'000);
    const auto d = fb::probe_rusage() - r0;
    CHECK(d.user_ns + d.system_ns >= 4'000'000);
}

int main() { return fwtest::run_all(); }
