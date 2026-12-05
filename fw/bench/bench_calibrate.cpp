// The benchmark suite's calibration (plan 2026-12-03 benchmark §1, §6.1): before any number about fw is trusted,
// the instruments are checked against what is known, on the machine that will run the suites. Not a ctest (its
// numbers depend on the machine); run_bench.py runs it first and marks the report when a check fails.
//
//   os_baseline   a cyclictest-style loop: clock_nanosleep(TIMER_ABSTIME) at 1 kHz with nothing else, the wake-up
//                 latency this host gives any thread (the lower bound fw's group loops are compared to, G0)
//   inject_2ms    the same loop with exactly 2.0 ms of work every 500th cycle: the histogram must report a cycle
//                 time maximum within 5% of 2.0 ms and count the injections as overruns
//   burst         a thread named fw:calib burns 5 ms of CPU at a known moment: the burst monitor must report an
//                 event on that thread, in the windows of that moment
//
//   bench_calibrate [--seconds S] [--hz N]      (default 3 s at 1000 Hz)

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

#include "bench_common.hpp"

namespace fb = fw::bench;

namespace {

struct Loop {
    fb::LatencyHistogram start_delay;  // how late each cycle woke
    fb::LatencyHistogram cycle_time;   // how long its work took
    fb::LatencyHistogram gap;          // between two cycles' starts
    std::uint64_t overruns = 0;        // work longer than the period
    fb::RusageProbe faults;

    std::string json(std::int64_t period_ns) const {
        return fb::Json::Object()
            .add("period_ns", period_ns)
            .raw("start_delay", start_delay.json())
            .raw("cycle_time", cycle_time.json())
            .raw("inter_cycle_gap", gap.json())
            .add("overruns", overruns)
            .add("late_starts", start_delay.above(period_ns / 10))
            .add("minflt", faults.minflt)
            .add("majflt", faults.majflt)
            .add("nivcsw", faults.nivcsw)
            .str();
    }
};

// Wakes every period at an absolute time; work(i) is the cycle's work
template <class Work>
Loop run_loop(std::int64_t period_ns, std::int64_t cycles, Work work) {
    Loop l;
    const auto r0 = fb::probe_rusage();
    std::int64_t next = fb::mono_ns() + period_ns;
    std::int64_t last_start = 0;
    for (std::int64_t i = 0; i < cycles; ++i) {
        fb::sleep_until_ns(next);
        const std::int64_t start = fb::mono_ns();
        l.start_delay.record(start - next);
        if (last_start) l.gap.record(start - last_start);
        last_start = start;
        work(i);
        const std::int64_t took = fb::mono_ns() - start;
        l.cycle_time.record(took);
        if (took > period_ns) ++l.overruns;
        next += period_ns;
        if (next < fb::mono_ns()) next = fb::mono_ns() + period_ns;  // skipped: start again from now
    }
    l.faults = fb::probe_rusage() - r0;
    return l;
}

void spin_wall(std::int64_t ns) {
    const std::int64_t end = fb::mono_ns() + ns;
    while (fb::mono_ns() < end) {
    }
}

}  // namespace

int main(int argc, char** argv) {
    double seconds = 3;
    int hz = 1000;
    for (int i = 1; i + 1 < argc; i += 2) {
        if (!std::strcmp(argv[i], "--seconds")) seconds = std::atof(argv[i + 1]);
        else if (!std::strcmp(argv[i], "--hz")) hz = std::atoi(argv[i + 1]);
    }
    fb::name_thread("bench:main");
    const std::int64_t period = 1'000'000'000 / hz;
    const auto cycles = static_cast<std::int64_t>(seconds * hz);
    fb::Report rep("bench_calibrate");
    if (!fb::release_build()) rep.note("not a Release build: numbers are not comparable");
    bool ok = true;

    // os_baseline
    {
        const Loop l = run_loop(period, cycles, [](std::int64_t) {});
        std::printf("os_baseline   %d Hz  start_delay %s\n", hz, l.start_delay.line().c_str());
        rep.add_case("os_baseline", l.json(period), "calibration");
    }

    // inject_2ms
    {
        constexpr std::int64_t inject = 2'000'000;
        const std::int64_t every = 500;
        const Loop l = run_loop(period, cycles, [&](std::int64_t i) {
            if (i % every == every - 1) spin_wall(inject);
        });
        const std::uint64_t injected = static_cast<std::uint64_t>(cycles / every);
        const double err = std::abs(double(l.cycle_time.max() - inject)) / double(inject);
        // Overruns: every injection when the period is shorter than 2 ms (and no more than a few others)
        const bool counted = period >= inject || (l.overruns >= injected && l.overruns <= injected + injected / 2 + 2);
        const bool pass = err < 0.05 && counted;
        ok = ok && pass;
        std::printf("inject_2ms    cycle_time max %.3f ms (error %.2f%%), overruns %llu of %llu injected: %s\n",
                    double(l.cycle_time.max()) / 1e6, err * 100, (unsigned long long)l.overruns,
                    (unsigned long long)injected, pass ? "ok" : "FAIL");
        rep.add_case("inject_2ms",
                     fb::Json::Object()
                         .raw("loop", l.json(period))
                         .add("injected", injected)
                         .add("max_error_pct", err * 100)
                         .add("pass", pass)
                         .str(),
                     "calibration");
    }

    // burst
    {
        fb::BurstMonitor::Options o;
        o.window = std::chrono::milliseconds(5);
        fb::BurstMonitor mon(o);
        std::atomic<bool> go{false}, done{false}, release{false};
        std::int64_t burned_at = 0;
        std::thread t([&] {
            fb::name_thread("fw:calib");
            while (!go) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            burned_at = fb::mono_ns();
            fb::burn_cpu(5'000'000);
            done = true;
            // Stays until the monitor has stopped: the CPU of a thread that has ended is no longer sampled, so its
            // last window would be lost
            while (!release) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        });
        mon.start();
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        mon.mark("calib:5ms");
        go = true;
        while (!done) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        mon.stop();
        release = true;
        t.join();
        std::int64_t found = 0, first = 0;
        for (const auto& e : mon.events())
            if (e.thread == "fw:calib") {
                found += e.cpu_ns;
                if (!first) first = e.t_ns;
            }
        // The event's window ends within two windows after the burn began
        const bool timed = first && first >= burned_at && first - burned_at <= 3 * 5'000'000 + 5'000'000;
        const bool pass = found >= 2'500'000 && timed;
        ok = ok && pass;
        std::printf("burst         fw:calib 5.0 ms burned, %.2f ms found in events, first %.1f ms after: %s\n",
                    double(found) / 1e6, first ? double(first - burned_at) / 1e6 : -1.0, pass ? "ok" : "FAIL");
        rep.add_case("burst",
                     fb::Json::Object()
                         .add("burned_ns", std::int64_t(5'000'000))
                         .add("found_ns", found)
                         .add("first_after_ns", first ? first - burned_at : -1)
                         .raw("monitor", mon.json())
                         .add("pass", pass)
                         .str(),
                     "calibration");
    }

    rep.note(ok ? "calibration passed" : "calibration FAILED: the instruments are not trustworthy on this host");
    rep.emit();
    return ok ? 0 : 1;
}
