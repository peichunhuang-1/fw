// What a control-loop group with a real-time priority has to wait for, on a machine whose CPUs are busy: a lock that a
// normal thread holds passes its priority on; while a worker's handler holds a resource the group needs, the workers
// run just below the group, and as before when it has it; and the wait ends when the resource is given back. Without
// the permission for real-time scheduling there is nothing to test.

#include <sys/syscall.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../src/threads.hpp"
#include "box_test.hpp"
#include "check.hpp"
#include "fw/fw.hpp"

using namespace std::chrono_literals;

namespace {

using fw::internal::Scheduling;
using fwtest::wait_until;
using Steady = std::chrono::steady_clock;

struct Bus {
    int uses = 0;
};

std::mutex mu;
std::vector<Scheduling> held, idle;  // how a worker was scheduled as it let the bus go; with nobody waiting for it
std::atomic<bool> holding{false};
std::atomic<int> cycles{0};
std::atomic<std::int64_t> cycle_began{0}, let_go{0};
std::vector<std::int64_t> waited;  // ns from the bus being let go to the group using it, in the cycles that waited

std::int64_t now_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(Steady::now().time_since_epoch()).count();
}
void reset() {
    std::lock_guard<std::mutex> lk(mu);
    held.clear();
    idle.clear();
    waited.clear();
    holding = false;
    cycles = 0;
    cycle_began = let_go = 0;
}

// The group: the first of its cycle, then what uses the bus
void begin(int& y) {
    cycle_began = now_ns();
    y = 1;
}
void use_bus(const int&, fw::Write<Bus> bus) {
    const std::int64_t began = cycle_began, free = let_go, at = now_ns();
    ++bus->uses;
    ++cycles;
    if (began >= free) return;
    std::lock_guard<std::mutex> lk(mu);
    waited.push_back(at - free);
}

// Outside it, on the box's workers
void hold_bus(const int& us, fw::Write<Bus> bus) {
    ++bus->uses;
    holding = true;
    const auto until = Steady::now() + std::chrono::microseconds(us);
    while (Steady::now() < until)
        if (us > 1000) std::this_thread::sleep_for(1ms);
    {
        std::lock_guard<std::mutex> lk(mu);
        held.push_back(fw::internal::scheduling());
    }
    holding = false;
    let_go = now_ns();
}
void look(const int&) {
    std::lock_guard<std::mutex> lk(mu);
    idle.push_back(fw::internal::scheduling());
}

fw::GraphSpec graph(fw::Duration period, std::size_t workers) {
    fw::GraphSpec g;
    auto& box = g.box("box");
    box.workers = workers;
    box.resources["bus"].type = "rt/Bus";
    g.add("begin", "begin").add("use", "use_bus").add("hold", "hold_bus").add("look", "look");
    g.connect("begin.y", "use.x").connect("bus", "use.bus").connect("bus", "hold.bus");
    fw::GraphSpec::Group loop;
    loop.name = "loop";
    loop.period = period;
    loop.blocks = {"begin", "use"};
    loop.rt_priority = 40;
    loop.jitter_warn = 1e6;
    g.groups.push_back(loop);
    return g;
}

// The priority the kernel runs a thread of this process with now, inherited ones counted: -1 - p for SCHED_FIFO p
int priority_now(pid_t tid) {
    std::ifstream f("/proc/self/task/" + std::to_string(tid) + "/stat");
    const std::string stat{std::istreambuf_iterator<char>(f), {}};
    const auto name_end = stat.rfind(')');
    if (name_end == std::string::npos) return 0;
    const char* at = stat.c_str() + name_end + 1;
    for (int field = 3; field < 18; ++field) at = std::strchr(at + 1, ' ');  // it is the 18th
    return std::atoi(at);
}

// How the box's workers are while the group waits for one of them, and after
void check_workers(fw::BoxPriority own, Scheduling before, Scheduling raised) {
    reset();
    auto g = graph(5ms, 1);
    g.box("box").priority = own;
    fw::Container c(g, fw::Container::Options{});
    CHECK(c.configure() == fw::Result::ok);
    CHECK(c.activate() == fw::Result::ok);
    for (int k = 0; k < 3; ++k) {
        c.push("hold.x", fw::make_msg(30'000, fw::Time{k + 1}));
        CHECK(wait_until([&] { return holding.load(); }));
        CHECK(wait_until([&] { return !holding; }));
        const int at = cycles;
        CHECK(wait_until([&] { return cycles >= at + 2; }));  // the cycle that waited is over
        c.push("look.x", fw::make_msg(k, fw::Time{k + 1}));
        CHECK(c.wait_quiescent(10s));
    }
    c.shutdown();
    CHECK(held.size() == 3 && idle.size() == 3);
    auto are = [](const std::vector<Scheduling>& v, Scheduling want) {
        for (const auto& s : v)
            if (s.policy != want.policy || s.priority != want.priority) {
                std::printf("    policy %d priority %d, not %d %d\n", s.policy, s.priority, want.policy, want.priority);
                return false;
            }
        return true;
    };
    CHECK(are(held, raised));
    CHECK(are(idle, before));
}

}  // namespace

FW_REGISTER_TYPE(Bus, "rt/Bus")
FW_REGISTER_ALGORITHM(begin, OUTPUTS(("y", int)), PERIOD(5ms));
FW_REGISTER_ALGORITHM(use_bus, INPUTS(("x", int, trigger)), RESOURCES(("bus", Bus, write)));
FW_REGISTER_ALGORITHM(hold_bus, INPUTS(("x", int, trigger, QUEUE(8, drop_oldest))), RESOURCES(("bus", Bus, write)));
FW_REGISTER_ALGORITHM(look, INPUTS(("x", int, trigger)));

TEST_CASE(a_lock_passes_on_the_priority_of_who_waits) {
    for (const bool inherits : {true, false}) {
        std::mutex m;
        if (inherits) fw::internal::inherit_priority(m);
        std::atomic<pid_t> holder{0};
        std::atomic<bool> release{false};
        std::thread normal([&] {
            std::lock_guard<std::mutex> lk(m);
            holder = static_cast<pid_t>(syscall(SYS_gettid));
            while (!release) std::this_thread::sleep_for(1ms);
        });
        CHECK(wait_until([&] { return holder != 0; }));
        const int before = priority_now(holder);
        CHECK(before >= 0);
        std::thread rt([&] {
            fw::BoxPriority p;
            p.realtime = 30;
            CHECK(fw::apply_priority(p).empty());
            std::lock_guard<std::mutex> lk(m);
        });
        if (inherits) {
            CHECK(wait_until([&] { return priority_now(holder) == -31; }));
        } else {  // as std::mutex is: this is what the first half would show if it did nothing
            std::this_thread::sleep_for(50ms);
            CHECK(priority_now(holder) == before);
        }
        release = true;
        rt.join();
        normal.join();
    }
}

TEST_CASE(the_workers_a_group_waits_for_run_just_below_it) {
    check_workers({}, {SCHED_OTHER, 0}, {SCHED_FIFO, 39});
    fw::BoxPriority lower, higher;  // the box's own: kept, and never lowered
    lower.realtime = 20;
    check_workers(lower, {SCHED_FIFO, 20}, {SCHED_FIFO, 39});
    higher.realtime = 45;
    check_workers(higher, {SCHED_FIFO, 45}, {SCHED_FIFO, 45});
}

// The bus is often given back while the group is about to wait for it (raising 64 workers takes a while): it goes on
// then, not at its next look a millisecond later
TEST_CASE(a_wait_ends_when_the_resource_is_given_back) {
    reset();
    fw::Container c(graph(1ms, 64), fw::Container::Options{});
    CHECK(c.configure() == fw::Result::ok);
    CHECK(c.activate() == fw::Result::ok);
    for (int k = 0; k < 1500; ++k) {
        c.push("hold.x", fw::make_msg(60, fw::Time{k + 1}));
        std::this_thread::sleep_for(std::chrono::microseconds(400 + k * 37 % 500));  // at any time of the cycle
    }
    CHECK(c.wait_quiescent(10s));
    c.shutdown();
    int late = 0;
    for (const std::int64_t ns : waited) late += ns > 500'000;
    std::printf("    %zu of %d cycles waited, %d of them over 0.5 ms\n", waited.size(), cycles.load(), late);
    CHECK(waited.size() >= 20);
    CHECK(late * 10 <= static_cast<int>(waited.size()));
}

int main() {
    if (!fwtest::realtime_permitted()) {
        std::printf("skipped: real-time scheduling is not permitted here\n");
        return 0;
    }
    return fwtest::run_all();
}
