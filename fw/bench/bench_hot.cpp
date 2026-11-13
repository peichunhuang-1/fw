// Numbers for the review of 2026-11-13 (E7, E9, E10), to decide whether the changes it lists are worth making.
// Inside one Container (no ROS). Not a ctest: run bench_hot in a Release build.
//
//   allocs   heap allocations per handler call: a chain of N blocks, the slope over N (E7). With a `latest` input and
//            with a resource as well, which take other paths.
//   eos      messages per second through 4 chains of 5 blocks on 4 workers, each fed by a driver, with no source
//            ended and with one driver ended (E9: after an EOS every finished handler evaluates EOS for the box).
//   idle     wake-ups and CPU time per second of a box in which nothing happens (E10).

#include <sys/resource.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <string>
#include <thread>
#include <vector>

#include "fw/fw.hpp"

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

namespace {
std::atomic<std::uint64_t> allocations{0};
}

void* operator new(std::size_t n) {
    allocations.fetch_add(1, std::memory_order_relaxed);
    if (void* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

namespace {

std::atomic<std::uint64_t> arrived[4];

void hop(const int& x, int& y) { y = x; }
void hop_latest(const int& x, const int& l, int& y) { y = x + l; }
struct Map {
    int n = 0;
};
void hop_resource(const int& x, fw::Write<Map> m, int& y) { y = x + (m->n++ & 1); }
void end0(const int&) { arrived[0].fetch_add(1, std::memory_order_release); }
void end1(const int&) { arrived[1].fetch_add(1, std::memory_order_release); }
void end2(const int&) { arrived[2].fetch_add(1, std::memory_order_release); }
void end3(const int&) { arrived[3].fetch_add(1, std::memory_order_release); }
void ended(fw::DriverContext& ctx) { ctx.eos(); }  // a source that ends at once
// Sources that go on: each sends pump_count messages as fast as its chain takes them, then waits to be stopped
std::atomic<int> pump_count{0};
void pump(fw::DriverContext& ctx, int k) {
    const int n = pump_count.load();
    for (int i = 0; i < n && ctx.ok(); ++i) {  // at most 32 on their way (the queues hold 64): none lost
        while (std::uint64_t(i) >= arrived[k].load(std::memory_order_acquire) + 32) {
        }
        ctx.emit("out", i, fw::Time{i + 1});
    }
    while (ctx.sleep_for(std::chrono::milliseconds(5))) {
    }
}
void pump0(fw::DriverContext& ctx) { pump(ctx, 0); }
void pump1(fw::DriverContext& ctx) { pump(ctx, 1); }
void pump2(fw::DriverContext& ctx) { pump(ctx, 2); }
void pump3(fw::DriverContext& ctx) { pump(ctx, 3); }
void never(const int&) {}

}  // namespace

FW_REGISTER_TYPE(Map, "bench/Map")
FW_REGISTER_ALGORITHM(hop, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM(hop_latest, INPUTS(("x", int, trigger), ("l", int, latest)), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM(hop_resource, INPUTS(("x", int, trigger)), RESOURCES(("m", Map, write)), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM(end0, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))));
FW_REGISTER_ALGORITHM(end1, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))));
FW_REGISTER_ALGORITHM(end2, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))));
FW_REGISTER_ALGORITHM(end3, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))));
FW_REGISTER_DRIVER(ended, OUTPUTS(("out", int)));
FW_REGISTER_DRIVER(pump0, OUTPUTS(("out", int)));
FW_REGISTER_DRIVER(pump1, OUTPUTS(("out", int)));
FW_REGISTER_DRIVER(pump2, OUTPUTS(("out", int)));
FW_REGISTER_DRIVER(pump3, OUTPUTS(("out", int)));
FW_REGISTER_ALGORITHM(never, INPUTS(("x", int, trigger)));

namespace {

fw::Container::Options quiet() {  // the warnings about inputs that are pushed to, not connected
    fw::Container::Options o;
    o.log = [](fw::Severity, const std::string&) {};
    return o;
}

void must(bool ok, const char* what) {
    if (ok) return;
    std::fprintf(stderr, "bench_hot: %s\n", what);
    std::abort();
}

// push -> N blocks of an algorithm -> end0, one message at a time: allocations and ns per message
struct PerMsg {
    double allocs, ns;
};
PerMsg chain(const std::string& algorithm, int n, int rounds) {
    fw::GraphSpec g;
    for (int i = 0; i < n; ++i) {
        g.add("b" + std::to_string(i), algorithm);
        if (i) g.connect("b" + std::to_string(i - 1) + ".y", "b" + std::to_string(i) + ".x");
        if (algorithm == "hop_resource") {
            g.box("box").resources["m" + std::to_string(i)].type = "bench/Map";
            g.connect("m" + std::to_string(i), "b" + std::to_string(i) + ".m");
        }
    }
    g.add("s", "end0").connect("b" + std::to_string(n - 1) + ".y", "s.x");
    fw::Container c(g, quiet());
    must(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok, "chain: activate");
    if (algorithm == "hop_latest")
        for (int i = 0; i < n; ++i) c.push("b" + std::to_string(i) + ".l", fw::make_msg(1, fw::Time{1}));
    auto one = [&](int i) {
        const auto before = arrived[0].load();
        c.push("b0.x", fw::make_msg(i, fw::Time{i + 1}));
        while (arrived[0].load(std::memory_order_acquire) == before) {
        }
    };
    for (int i = 0; i < 2000; ++i) one(i);
    c.wait_quiescent(2s);
    const auto a0 = allocations.load();
    const auto t0 = Clock::now();
    for (int i = 0; i < rounds; ++i) one(i);
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - t0).count();
    c.wait_quiescent(2s);
    const auto a1 = allocations.load();
    c.deactivate();
    c.cleanup();
    return {double(a1 - a0) / rounds, double(ns) / rounds};
}

void allocs() {
    std::printf("allocs (per message through N blocks; the slope is per handler call)\n");
    for (const char* a : {"hop", "hop_latest", "hop_resource"}) {
        const PerMsg p2 = chain(a, 2, 100000), p10 = chain(a, 10, 100000);
        std::printf("  %-13s N=2: %5.1f allocs %6.0f ns   N=10: %5.1f allocs %6.0f ns   per call: %4.2f allocs %5.0f ns\n", a,
                    p2.allocs, p2.ns, p10.allocs, p10.ns, (p10.allocs - p2.allocs) / 8, (p10.ns - p2.ns) / 8);
    }
}

double eos_rate(bool one_ended, int per_chain) {
    fw::GraphSpec g;
    g.box("box").workers = 4;
    for (int k = 0; k < 4; ++k) {
        const std::string p = "c" + std::to_string(k) + "_";
        g.add(p + "d", "pump" + std::to_string(k));
        for (int i = 0; i < 5; ++i) {
            g.add(p + std::to_string(i), "hop");
            g.connect(i ? p + std::to_string(i - 1) + ".y" : p + "d.out", p + std::to_string(i) + ".x");
        }
        g.add(p + "s", "end" + std::to_string(k)).connect(p + "4.y", p + "s.x");
    }
    if (one_ended) g.add("drv", "ended").add("n", "never").connect("drv.out", "n.x");
    for (auto& a : arrived) a = 0;
    pump_count = per_chain;
    fw::Container c(g, quiet());
    must(c.configure() == fw::Result::ok, "eos: configure");
    const auto t0 = Clock::now();
    must(c.activate() == fw::Result::ok, "eos: activate");
    const auto deadline = t0 + 60s;
    for (int k = 0; k < 4; ++k)
        while (arrived[k].load() < std::uint64_t(per_chain)) {
            must(Clock::now() < deadline, "eos: messages were lost");
            std::this_thread::yield();
        }
    const double s = std::chrono::duration<double>(Clock::now() - t0).count();
    c.deactivate();
    c.cleanup();
    return 4.0 * per_chain / s;
}

void eos() {
    std::printf("eos (4 drivers each into a chain of 5 blocks, 4 workers; messages per second, best of 5)\n");
    double none = 0, one = 0;
    for (int r = 0; r < 5; ++r) {
        none = std::max(none, eos_rate(false, 200000));
        one = std::max(one, eos_rate(true, 200000));
    }
    std::printf("  no source ended: %9.0f /s   one driver ended: %9.0f /s   (%.0f %%)\n", none, one, 100 * one / none);
}

void idle() {
    fw::GraphSpec g;
    g.add("a", "hop").add("s", "end0").connect("a.y", "s.x");
    fw::Container c(g, quiet());
    must(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok, "idle: activate");
    std::this_thread::sleep_for(200ms);
    rusage r0{}, r1{};
    getrusage(RUSAGE_SELF, &r0);
    const int seconds = 5;
    std::this_thread::sleep_for(std::chrono::seconds(seconds));
    getrusage(RUSAGE_SELF, &r1);
    auto us = [](const timeval& t) { return t.tv_sec * 1000000.0 + t.tv_usec; };
    const double cpu = us(r1.ru_utime) + us(r1.ru_stime) - us(r0.ru_utime) - us(r0.ru_stime);
    std::printf("idle (one box, nothing happens, %d s)\n  wake-ups: %.0f /s   CPU: %.2f ms per second (%.3f %% of a core)\n", seconds,
                double(r1.ru_nvcsw - r0.ru_nvcsw) / seconds, cpu / 1000 / seconds, cpu / 10000 / seconds);
    c.deactivate();
    c.cleanup();
}

}  // namespace

int main(int argc, char** argv) {
    const std::string what = argc > 1 ? argv[1] : "all";
    if (what == "all" || what == "allocs") allocs();
    if (what == "all" || what == "eos") eos();
    if (what == "all" || what == "idle") idle();
    return 0;
}
