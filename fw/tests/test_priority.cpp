// Box priority (§5): realtime / nice applied to workers, drivers and the timer, inherited by fw::parallel_for
// pools; the calling thread keeps its scheduling; missing permission is a configure error, never a silent fallback.
//
//   test_priority          realtime is tested when this process may use it, otherwise only the error
//   test_priority denied   run without the permission (CTest wraps it with prlimit / setpriv): expects the error

#include <pthread.h>
#include <sched.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "check.hpp"
#include "fw/fw.hpp"
#include "fw/priority.hpp"

using namespace std::chrono_literals;

namespace {

std::mutex mu;
std::set<std::pair<int, int>> seen;  // (policy, priority) of handler and parallel_for threads

void record_self() {
    int policy = 0;
    sched_param sp{};
    pthread_getschedparam(pthread_self(), &policy, &sp);
    std::lock_guard<std::mutex> lk(mu);
    seen.insert({policy, sp.sched_priority});
}

struct Busy {
    void operator()(fw::Context& ctx, const int&) {
        record_self();
        fw::parallel_for(ctx, 0, 64, [](std::size_t) {
            record_self();
            std::this_thread::sleep_for(1ms);
        });
    }
};

void tick_driver(fw::DriverContext& ctx) {
    record_self();
    while (ctx.sleep_for(5ms)) {
    }
}

struct Logs {
    std::mutex mu;
    std::vector<std::string> lines;
    fw::LogSink sink() {
        return [this](fw::Severity, const std::string& m) {
            std::lock_guard<std::mutex> lk(mu);
            lines.push_back(m);
        };
    }
    bool has(const std::string& part) {
        std::lock_guard<std::mutex> lk(mu);
        for (const auto& l : lines)
            if (l.find(part) != std::string::npos) return true;
        for (const auto& l : lines) std::printf("    log: %s\n", l.c_str());
        return false;
    }
};

bool realtime_permitted() {
#if defined(__linux__)
    fw::BoxPriority p;
    p.realtime = 10;
    std::string why;
    std::thread([&] { why = fw::apply_priority(p); }).join();
    return why.empty();
#else
    return false;
#endif
}

fw::GraphSpec graph(const fw::BoxPriority& p) {
    fw::GraphSpec g;
    g.box("rt").priority = p;
    g.box("rt").workers = 2;
    g.add("busy", "Busy", "rt").add("drv", "tick_driver", "rt");
    return g;
}

bool denied_mode = false;

}  // namespace

FW_REGISTER_ALGORITHM_CLASS(Busy, INPUTS(("x", int, trigger, QUEUE(8, drop_oldest))), OPTIONS(THREADS(3)));
FW_REGISTER_DRIVER(tick_driver, OUTPUTS(("out", int)));

TEST_CASE(realtime_box) {
    fw::BoxPriority p;
    p.realtime = 42;
    Logs logs;
    fw::Container c(graph(p), {nullptr, logs.sink(), "rt"});
    if (denied_mode || !realtime_permitted()) {
#if defined(__linux__)
        CHECK(c.configure() == fw::Result::error);
        CHECK(logs.has("box 'rt': priority: cannot use realtime scheduling (SCHED_FIFO 42)"));
        CHECK(logs.has("CAP_SYS_NICE"));
#else
        CHECK(c.configure() == fw::Result::error);
        CHECK(logs.has("box 'rt': priority: realtime, cpus and lock_memory are supported on Linux only"));
#endif
        if (!denied_mode) std::printf("  (realtime not permitted here: only the error was tested)\n");
        return;
    }
    seen.clear();
    CHECK(c.configure() == fw::Result::ok);
    CHECK(c.activate() == fw::Result::ok);
    for (int k = 0; k < 4; ++k) c.push("busy.x", fw::make_msg(k, fw::Time{k}));
    CHECK(c.wait_quiescent(5s));
    {
        std::lock_guard<std::mutex> lk(mu);
        const std::set<std::pair<int, int>> want = {{SCHED_FIFO, 42}};
        CHECK(seen == want);  // handler, pool and driver threads
    }
    int policy = 0;
    sched_param sp{};
    pthread_getschedparam(pthread_self(), &policy, &sp);
    CHECK(policy == SCHED_OTHER);  // the calling thread keeps its scheduling
    c.shutdown();
}

TEST_CASE(priority_values_are_checked_at_load) {
    fw::BoxPriority p;
    p.nice = 3;
    p.realtime = 120;
    p.cpus = {1, 1, -2};
    const auto r = fw::Container(graph(p), {nullptr, {}, "rt"}).validate();
    auto has = [&](const std::string& s) {
        for (const auto& e : r.errors)
            if (e.find(s) != std::string::npos) return true;
        std::printf("  missing: %s\n", s.c_str());
        return false;
    };
    CHECK(has("box 'rt': priority sets both nice and realtime; choose one"));
    CHECK(has("box 'rt': priority realtime must be 1 .. 99"));
    CHECK(has("box 'rt': priority cpus must be distinct CPU numbers"));
}

TEST_CASE(nice_box) {
    if (denied_mode) return;
#if defined(__linux__)
    fw::BoxPriority p;
    p.nice = 7;
    seen.clear();
    Logs logs;
    fw::Container c(graph(p), {nullptr, logs.sink(), "rt"});
    CHECK(c.configure() == fw::Result::ok);
    CHECK(c.activate() == fw::Result::ok);
    c.push("busy.x", fw::make_msg(1, fw::Time{1}));
    CHECK(c.wait_quiescent(5s));
    // Workers and the driver run at nice 7: count this process's threads at 7
    int at7 = 0;
    for (const auto& e : std::filesystem::directory_iterator("/proc/self/task")) {
        std::FILE* f = std::fopen((e.path() / "stat").c_str(), "r");
        if (!f) continue;
        char buf[1024] = {};
        const std::size_t n = std::fread(buf, 1, sizeof buf - 1, f);
        std::fclose(f);
        if (n == 0) continue;
        // fields after the ')' of comm: state is field 3, nice is field 19
        const char* s = std::strrchr(buf, ')');
        int field = 2, value = 0;
        for (const char* q = s + 1; *q && field < 19; ++q)
            if (*q == ' ') {
                ++field;
                if (field == 19) value = std::atoi(q + 1);
            }
        if (value == 7) ++at7;
    }
    CHECK(at7 >= 4);  // 2 workers, timer, driver (and the pool, inherited)
    c.shutdown();
#endif
}

int main(int argc, char** argv) {
    denied_mode = argc > 1 && std::strcmp(argv[1], "denied") == 0;
    return fwtest::run_all();
}
