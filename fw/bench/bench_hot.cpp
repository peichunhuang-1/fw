// Costs on the hot paths of one box, to decide whether a change to them is worth making.
// Inside one Container (no ROS). Not a ctest: run bench_hot in a Release build.
//
//   allocs   heap allocations per handler call: a chain of N blocks, the slope over N (E7). With a `latest` input and
//            with a resource as well, which take other paths.
//   eos      messages per second through 4 chains of 5 blocks on 4 workers, each fed by a driver, with no source
//            ended and with one driver ended (E9: after an EOS every finished handler evaluates EOS for the box).
//            The middle block of each chain is also swapped for one that still evaluates after E9's first step:
//            a fusion block whose other input has ended, one with a resource, one that calls a service. Then with
//            more ended (4 inputs of the fusion block, 8 other drivers), and the same box over 10 rounds of
//            activate / deactivate, to see that neither adds up.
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
}  // namespace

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
void hop_res64(const int& x, fw::Write<Map> m, int& y) { y = x + (m->n++ & 1); }  // eos: holds what pump has on its way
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
        while (std::uint64_t(i) >= arrived[k].load(std::memory_order_acquire) + 32) {}
        ctx.emit("out", i, fw::Time{i + 1});
    }
    while (ctx.sleep_for(std::chrono::milliseconds(5))) {}
}
void pump0(fw::DriverContext& ctx) { pump(ctx, 0); }
void pump1(fw::DriverContext& ctx) { pump(ctx, 1); }
void pump2(fw::DriverContext& ctx) { pump(ctx, 2); }
void pump3(fw::DriverContext& ctx) { pump(ctx, 3); }
void never(const int&) {}
void stay(fw::DriverContext& ctx) {  // a source that never sends and never ends
    while (ctx.sleep_for(std::chrono::milliseconds(5))) {}
}
// A fusion block: x goes on down the chain, e comes from a source that ends (or stays)
struct Fuse2 {
    void on_x(const int& x, int& y) { y = x; }
    void on_e(const int&) {}
};
struct Fuse5 {  // four other inputs
    void on_x(const int& x, int& y) { y = x; }
    void on_e(const int&) {}
};
// A block that calls a service for each message, and the block that serves it
struct Svc {
    struct Request {
        int x = 0;
    };
    struct Response {
        int y = 0;
    };
};
std::atomic<std::uint64_t> call_failed{0};
struct Asker {
    void on_x(fw::Context& ctx, const int& x) { ctx.call("svc", Svc::Request{x}); }
    void on_reply(const fw::Reply<Svc>& r, int& y) {
        if (!r.ok()) call_failed.fetch_add(1, std::memory_order_relaxed);
        y = r.ok() ? r.response().y : 0;  // sent on either way, so the count stays right; failures are printed
    }
};
struct Answer {
    void serve(const Svc::Request& q, fw::Responder<Svc> res) { res.reply({q.x}); }
};

}  // namespace

FW_REGISTER_TYPE(Map, "bench/Map")
FW_REGISTER_ALGORITHM(hop, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM(hop_latest, INPUTS(("x", int, trigger), ("l", int, latest)), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM(hop_resource, INPUTS(("x", int, trigger)), RESOURCES(("m", Map, write)), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM(hop_res64, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))), RESOURCES(("m", Map, write)),
                      OUTPUTS(("y", int)));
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
FW_REGISTER_DRIVER(stay, OUTPUTS(("out", int)));
FW_REGISTER_ALGORITHM_CLASS(Fuse2, ON(("x", int, trigger, QUEUE(64, drop_oldest)), &Fuse2::on_x, EMITS("y")),
                            ON(("e", int, trigger), &Fuse2::on_e), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM_CLASS(Fuse5, ON(("x", int, trigger, QUEUE(64, drop_oldest)), &Fuse5::on_x, EMITS("y")),
                            ON(("e1", int, trigger), &Fuse5::on_e), ON(("e2", int, trigger), &Fuse5::on_e),
                            ON(("e3", int, trigger), &Fuse5::on_e), ON(("e4", int, trigger), &Fuse5::on_e),
                            OUTPUTS(("y", int)));
FW_REGISTER_TYPE(Svc::Request, "bench/Svc_Request")
FW_REGISTER_TYPE(Svc::Response, "bench/Svc_Response")
FW_REGISTER_ALGORITHM_CLASS(Asker, ON(("x", int, trigger, QUEUE(64, drop_oldest)), &Asker::on_x, USES("svc")),
                            CALLS(("svc", Svc, MAX_INFLIGHT(64), TIMEOUT(10s)), &Asker::on_reply, EMITS("y")),
                            OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM_CLASS(Answer, SERVES(("svc", Svc), &Answer::serve));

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
        while (arrived[0].load(std::memory_order_acquire) == before) {}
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
        std::printf(
            "  %-13s N=2: %5.1f allocs %6.0f ns   N=10: %5.1f allocs %6.0f ns   per call: %4.2f allocs %5.0f ns\n", a,
            p2.allocs, p2.ns, p10.allocs, p10.ns, (p10.allocs - p2.allocs) / 8, (p10.ns - p2.ns) / 8);
    }
}

// middle: the algorithm of block 2 of each chain ("hop", "fuse", "fuse5", "resource", "call"). ended: how many
// sources have ended: inputs of the fusion block (the others stay), or other drivers
fw::GraphSpec eos_graph(const std::string& middle, int ended) {
    fw::GraphSpec g;
    g.box("box").workers = 4;
    for (int k = 0; k < 4; ++k) {
        const std::string p = "c" + std::to_string(k) + "_";
        g.add(p + "d", "pump" + std::to_string(k));
        for (int i = 0; i < 5; ++i) {
            const std::string b = p + std::to_string(i);
            const std::string in = i ? p + std::to_string(i - 1) + ".y" : p + "d.out";
            if (i != 2 || middle == "hop") {
                g.add(b, "hop");
            } else if (middle == "fuse") {
                g.add(b, "Fuse2");  // e: below
            } else if (middle == "fuse5") {
                g.add(b, "Fuse5");  // e1..e4: below
            } else if (middle == "resource") {
                g.add(b, "hop_res64");
                g.box("box").resources["m" + std::to_string(k)].type = "bench/Map";
                g.connect("m" + std::to_string(k), b + ".m");
            } else {
                g.add(b, "Asker").add(p + "srv", "Answer").connect(b + ".svc", p + "srv.svc");
            }
            g.connect(in, b + ".x");
        }
        g.add(p + "s", "end" + std::to_string(k)).connect(p + "4.y", p + "s.x");
    }
    if (middle == "fuse" || middle == "fuse5") {  // the same graph either way: only which of its sources end differs
        const int inputs = middle == "fuse" ? 1 : 4;
        for (int e = 0; e < inputs; ++e) {
            const std::string d = "drv" + std::to_string(e);
            g.add(d, e < ended ? "ended" : "stay");
            for (int k = 0; k < 4; ++k)
                g.connect(d + ".out",
                          "c" + std::to_string(k) + "_2." + (inputs == 1 ? "e" : "e" + std::to_string(e + 1)));
        }
    } else {
        for (int e = 0; e < ended; ++e) {
            const std::string d = "drv" + std::to_string(e), n = "n" + std::to_string(e);
            g.add(d, "ended").add(n, "never").connect(d + ".out", n + ".x");
        }
    }
    return g;
}

// One round of an activated box: until every chain has passed per_chain messages
double eos_round(fw::Container& c, int per_chain) {
    for (auto& a : arrived) a = 0;
    pump_count = per_chain;
    const auto t0 = Clock::now();
    must(c.activate() == fw::Result::ok, "eos: activate");
    const auto deadline = t0 + 60s;
    for (int k = 0; k < 4; ++k)
        while (arrived[k].load() < std::uint64_t(per_chain)) {
            must(Clock::now() < deadline, "eos: messages were lost");
            std::this_thread::yield();
        }
    const double s = std::chrono::duration<double>(Clock::now() - t0).count();
    must(c.deactivate() == fw::Result::ok, "eos: deactivate");
    return 4.0 * per_chain / s;
}

double eos_rate(const std::string& middle, int ended, int per_chain) {
    fw::Container c(eos_graph(middle, ended), quiet());
    must(c.configure() == fw::Result::ok, "eos: configure");
    const double rate = eos_round(c, per_chain);
    c.cleanup();
    return rate;
}

void eos() {
    std::printf("eos (4 drivers each into a chain of 5 blocks, 4 workers; messages per second, best of 5)\n");
    struct Row {
        const char* middle;
        int ended;
        const char* what;
    };
    const Row rows[] = {
        {"hop", 1, "plain chains, another driver ended"},
        {"fuse", 1, "block 2 a fusion block, its other input ended"},
        {"resource", 1, "block 2 with a resource, another driver ended"},
        {"call", 1, "block 2 calls a service, another driver ended"},
        {"fuse5", 1, "fusion block with 5 inputs, 1 other ended"},
        {"fuse5", 4, "fusion block with 5 inputs, 4 others ended"},
        {"call", 8, "block 2 calls a service, 8 other drivers ended"},
    };
    for (const Row& row : rows) {
        double none = 0, one = 0;
        call_failed = 0;
        for (int r = 0; r < 5; ++r) {
            none = std::max(none, eos_rate(row.middle, 0, 200000));
            one = std::max(one, eos_rate(row.middle, row.ended, 200000));
        }
        std::printf("  %-47s  none ended: %9.0f /s   ended: %9.0f /s   (%.0f %%)", row.what, none, one,
                    100 * one / none);
        if (call_failed) std::printf("   calls failed: %llu", static_cast<unsigned long long>(call_failed.load()));
        std::printf("\n");
        std::fflush(stdout);
    }
    // The same box, activated and deactivated again and again; in each round the source ends anew
    std::printf(
        "eos rounds (one box, 10 rounds of activate / deactivate; messages per second in rounds 1, 2, 5, 10)\n");
    for (const char* middle : {"fuse", "call"}) {
        for (int ended : {0, 1}) {
            fw::Container c(eos_graph(middle, ended), quiet());
            must(c.configure() == fw::Result::ok, "eos: configure");
            double rate[11] = {};
            for (int r = 1; r <= 10; ++r) rate[r] = eos_round(c, 200000);
            c.cleanup();
            std::printf("  %-5s %-11s  %9.0f  %9.0f  %9.0f  %9.0f   (round 10 / round 1: %.0f %%)\n", middle,
                        ended ? "one ended" : "none ended", rate[1], rate[2], rate[5], rate[10],
                        100 * rate[10] / rate[1]);
            std::fflush(stdout);
        }
    }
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
    std::printf(
        "idle (one box, nothing happens, %d s)\n  wake-ups: %.0f /s   CPU: %.2f ms per second (%.3f %% of a core)\n",
        seconds, double(r1.ru_nvcsw - r0.ru_nvcsw) / seconds, cpu / 1000 / seconds, cpu / 10000 / seconds);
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
