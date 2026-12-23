// Block threads: THREADS and the graph's override, fw::parallel_for, the budget check at load, the
// configure-time detection and the process check.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <numeric>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "box_test.hpp"
#include "check.hpp"
#include "fw/fw.hpp"
#include "../src/container_core.hpp"  // WorkerPool, for the stand-in that leaves while the threads are read
#include "../src/threads.hpp"

using namespace std::chrono_literals;

namespace {

using fwtest::Logs;

std::mutex mu;
std::vector<std::size_t> budgets;  // ctx.threads() seen
std::set<std::thread::id> ids;     // threads that ran parallel bodies
std::atomic<long long> sum{0};
std::atomic<int> nested_same{0};

struct NoSvc {
    struct Request {};
    struct Response {};
};

struct Par {
    void operator()(fw::Context& ctx, const int& n) {
        {
            std::lock_guard<std::mutex> lk(mu);
            budgets.push_back(ctx.threads());
        }
        if (n < 0) {  // the first exception reaches the handler
            fw::parallel_for(ctx, 0, 100, [](std::size_t i) {
                if (i == 37) throw std::runtime_error("bad element");
            });
        }
        fw::parallel_for(ctx, 0, static_cast<std::size_t>(n), [&](std::size_t i) {
            sum += static_cast<long long>(i);
            const auto outer = std::this_thread::get_id();
            fw::parallel_for(ctx, 0, 3, [&](std::size_t) {  // nested: sequential, on the same thread
                if (std::this_thread::get_id() == outer) ++nested_same;
            });
            std::this_thread::sleep_for(std::chrono::microseconds(50));
            std::lock_guard<std::mutex> lk(mu);
            ids.insert(std::this_thread::get_id());
        });
    }
};

// ctx.call is not allowed inside a parallel body
struct ParCall {
    void on_x(fw::Context& ctx, const int&) {
        fw::parallel_for(ctx, 0, 4, [&](std::size_t) { ctx.call("svc", NoSvc::Request{}); });
    }
    void on_reply(const fw::Reply<NoSvc>&) {}
};

// Starts n threads in its constructor (configure) or on the first message (later), kept until destroyed
template <int N, bool Lazy>
struct Spawner {
    Spawner() {
        if (!Lazy) start();
    }
    ~Spawner() {
        stop = true;
        for (auto& t : ts) t.join();
    }
    void start() {
        for (int k = 0; k < N; ++k)
            ts.emplace_back([this] {
                while (!stop) std::this_thread::sleep_for(2ms);
            });
    }
    void on_x(const int&) {
        if (Lazy && ts.empty()) start();
    }
    std::vector<std::thread> ts;
    std::atomic<bool> stop{false};
};
using Eager2 = Spawner<2, false>;
using Lazy3 = Spawner<3, true>;

// A reader that holds a resource for a while, and a writer whose ON_EOS has to wait for it (on a worker, with a
// stand-in in its place)
struct Pad {
    int n = 0;
};
std::atomic<bool> slow_reading{false};
struct SlowRead {
    void on_x(const int&, fw::Read<Pad>) {
        slow_reading = true;
        std::this_thread::sleep_for(300ms);
    }
};
struct LastWrite {
    void on_x(const int&) {}
    void on_eos(fw::Write<Pad> pad) { ++pad->n; }
};
void one(fw::DriverContext& ctx) {
    ctx.emit("n", 1, fw::Time{1});
    while (!slow_reading && ctx.ok()) std::this_thread::sleep_for(1ms);  // the reader has the resource
    ctx.eos();
}

}  // namespace

FW_REGISTER_TYPE(NoSvc::Request, "test/NoSvc_Request")
FW_REGISTER_TYPE(NoSvc::Response, "test/NoSvc_Response")
FW_REGISTER_ALGORITHM_CLASS(Par, INPUTS(("x", int, trigger, QUEUE(16, drop_oldest))),
                            OPTIONS(THREADS(4), FW_REENTRANT));
FW_REGISTER_ALGORITHM_CLASS(ParCall, ON(("x", int, trigger), &ParCall::on_x, USES("svc")),
                            CALLS(("svc", NoSvc), &ParCall::on_reply), OPTIONS(THREADS(2)));
FW_REGISTER_ALGORITHM_CLASS(Eager2, ON(("x", int, trigger), &Eager2::on_x));
FW_REGISTER_ALGORITHM_CLASS(Lazy3, ON(("x", int, trigger), &Lazy3::on_x), OPTIONS(THREADS(2)));
FW_REGISTER_TYPE(Pad, "test/Pad")
FW_REGISTER_ALGORITHM_CLASS(SlowRead, RESOURCES(("pad", Pad, read)),
                            ON(("x", int, trigger), &SlowRead::on_x, USES("pad")));
FW_REGISTER_ALGORITHM_CLASS(LastWrite, RESOURCES(("pad", Pad, write)), ON(("x", int, trigger), &LastWrite::on_x),
                            ON_EOS(&LastWrite::on_eos, USES("pad")));
FW_REGISTER_DRIVER(one, OUTPUTS(("n", int)));

namespace {

bool has(const std::vector<std::string>& v, const std::string& part) {
    for (const auto& s : v)
        if (s.find(part) != std::string::npos) return true;
    std::printf("  missing: %s\n", part.c_str());
    for (const auto& s : v) std::printf("    have: %s\n", s.c_str());
    return false;
}

const fw::BlockThreadStats* thread_stats(const fw::BoxStats& s, const std::string& block) {
    for (const auto& t : s.threads)
        if (t.block == block) return &t;
    return nullptr;
}

}  // namespace

TEST_CASE(parallel_for_uses_the_block_budget) {
    budgets.clear();
    ids.clear();
    sum = 0;
    nested_same = 0;
    Logs logs;
    fw::GraphSpec g;
    g.add("p", "Par");
    fw::Container c(g, {nullptr, logs.sink()});
    CHECK(c.configure() == fw::Result::ok);
    CHECK(c.activate() == fw::Result::ok);
    for (int k = 0; k < 3; ++k) c.push("p.x", fw::make_msg(200, fw::Time{k}));  // reentrant: may run together
    CHECK(c.wait_quiescent(5s));
    CHECK(sum == 3LL * (199 * 200 / 2));
    CHECK(nested_same == 3 * 200 * 3);
    {
        std::lock_guard<std::mutex> lk(mu);
        CHECK(budgets.size() == 3 && budgets[0] == 4);
        CHECK(ids.size() > 1);  // the pool took part
    }
    const auto s = c.stats();
    const auto* t = thread_stats(s, "p");
    CHECK(t && t->threads == 4 && t->pool == 3);  // one pool of THREADS - 1, made once
    CHECK(logs.count("exceeds its thread budget") == 0);
    // the first exception reaches the handler
    c.push("p.x", fw::make_msg(-1, fw::Time{9}));
    CHECK(c.wait_quiescent(5s));
    CHECK(logs.count("handler 'operator()' threw: bad element") == 1);
    c.shutdown();
    // ctx.call inside the body is refused
    fw::GraphSpec g2;
    g2.add("pc", "ParCall");
    fw::Container c2(g2, {nullptr, logs.sink()});
    CHECK(c2.configure() == fw::Result::ok && c2.activate() == fw::Result::ok);
    c2.push("pc.x", fw::make_msg(1, fw::Time{1}));
    CHECK(c2.wait_quiescent(5s));
    CHECK(logs.count("handler 'on_x' threw: fw: ctx.call inside fw::parallel_for") == 1);
    c2.shutdown();
}

TEST_CASE(graph_override_and_sequential_budget) {
    budgets.clear();
    ids.clear();
    sum = 0;
    fw::GraphSpec g;
    g.add("p", "Par");
    g.block("p").threads = 1;
    fw::Container c(g);
    CHECK(c.configure() == fw::Result::ok);
    CHECK(c.activate() == fw::Result::ok);
    c.push("p.x", fw::make_msg(50, fw::Time{1}));
    CHECK(c.wait_quiescent(5s));
    {
        std::lock_guard<std::mutex> lk(mu);
        CHECK(budgets.size() == 1 && budgets[0] == 1 && ids.size() == 1);  // THREADS 1: on the calling thread only
    }
    const auto s = c.stats();
    const auto* t = thread_stats(s, "p");
    CHECK(t && t->threads == 1 && t->pool == 0 && sum == 49 * 50 / 2);
    c.shutdown();
}

TEST_CASE(thread_budget_at_load) {
    auto report = [](const fw::GraphSpec& g) { return fw::Container(g, {nullptr, {}, "a"}).validate(); };
    fw::GraphSpec g;
    g.cores = 6;
    g.box("a").workers = 4;
    g.box("b").workers = 2;
    g.add("p", "Par", "a").add("q", "Lazy3", "b");
    const auto r = report(g);
    CHECK(has(
        r.warnings,
        "box 'a' needs 7 threads (workers + THREADS - 1 of its blocks + one per group and per reading device outside one), more than the 6 cores of the target machine"));
    CHECK(has(r.warnings, "the boxes need 10 threads together, more than the 6 cores of the target machine"));
    g.cores = 16;
    for (const auto& w : report(g).warnings) CHECK(w.find("cores") == std::string::npos);
    g.cores.reset();
    g.cores = 1000;
    g.block("q").threads = 0;
    CHECK(has(report(g).errors, "block 'q': threads must be at least 1"));
}

TEST_CASE(threads_created_at_configure_are_named) {
    Logs logs;
    fw::GraphSpec g;
    g.add("e", "Eager2");
    fw::Container c(g, {nullptr, logs.sink()});
    CHECK(c.configure() == fw::Result::ok);
    CHECK(
        logs.count(
            "block 'e' created 2 thread(s) in its constructor / ON_CONFIGURE / ON_ACTIVATE but declares THREADS(1)") ==
        1);
    const auto s = c.stats();
    const auto* t = thread_stats(s, "e");
    CHECK(t && t->configure_created == 2);
    c.shutdown();
    // declared: no warning
    Logs ok;
    g.block("e").threads = 3;
    fw::Container d(g, {nullptr, ok.sink()});
    CHECK(d.configure() == fw::Result::ok);
    CHECK(ok.count("created 2 thread(s)") == 0);
    d.shutdown();
}

TEST_CASE(process_check_catches_later_threads) {
    Logs logs;
    fw::GraphSpec g;
    g.box("box").stats_window = 30ms;
    g.add("l", "Lazy3");  // THREADS(2): one extra allowed, creates 3 on its first message
    fw::Container c(g, {nullptr, logs.sink()});
    CHECK(c.configure() == fw::Result::ok);
    CHECK(c.activate() == fw::Result::ok);
    std::this_thread::sleep_for(100ms);
    CHECK(logs.count("exceeds its thread budget") == 0);
    c.push("l.x", fw::make_msg(1, fw::Time{1}));
    CHECK(c.wait_quiescent(1s));
    for (int k = 0; k < 100 && logs.count("exceeds its thread budget") == 0; ++k) std::this_thread::sleep_for(10ms);
    // The block starts its threads one after the other: a check between two of them sees 2 more (already over)
    CHECK(logs.count("box 'box' exceeds its thread budget: 3 thread(s) more than after activate, 1 declared") +
              logs.count("box 'box' exceeds its thread budget: 2 thread(s) more than after activate, 1 declared") ==
          1);
    std::this_thread::sleep_for(100ms);
    CHECK(logs.count("exceeds its thread budget") == 1);  // once, while it stays over
    auto s = c.stats();
    for (int k = 0; k < 100 && s.process_threads.current - s.process_threads.baseline != 3; ++k) {
        std::this_thread::sleep_for(10ms);
        s = c.stats();
    }
    CHECK(s.process_threads.checked && s.process_threads.allowed == 1 &&
          s.process_threads.current - s.process_threads.baseline == 3);
    if (s.process_threads.current - s.process_threads.baseline != 3)
        std::fprintf(stderr, "  process threads: baseline %lld, current %lld, allowed %lld\n",
                     static_cast<long long>(s.process_threads.baseline),
                     static_cast<long long>(s.process_threads.current),
                     static_cast<long long>(s.process_threads.allowed));
    c.shutdown();
}

TEST_CASE(a_stand_in_is_not_a_thread_over_the_budget) {
    // A worker waiting for a resource (ON_EOS) has a stand-in: the framework's own thread, for as long as the wait
    Logs logs;
    fw::GraphSpec g;
    g.box("box").stats_window = 30ms;
    g.box("box").resources["pad"].type = "test/Pad";
    // Two writers wait, so two stand-ins: the driver's thread, gone with its EOS, makes up for one of them
    g.add("d", "one").add("r", "SlowRead").add("w", "LastWrite").add("v", "LastWrite");
    g.connect("d.n", "r.x").connect("d.n", "w.x").connect("d.n", "v.x");
    g.connect("pad", "r.pad").connect("pad", "w.pad").connect("pad", "v.pad");
    slow_reading = false;
    fw::Container c(g, {nullptr, logs.sink()});
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    for (int k = 0; k < 300 && !c.eos_done(); ++k) std::this_thread::sleep_for(10ms);
    CHECK(c.eos_done());
    const auto s = c.stats();
    CHECK(s.resources.size() == 1 && s.resources[0].writes == 2);
    CHECK(logs.count("exceeds its thread budget") == 0);
    c.shutdown();
}

// The check's two readings, the process's threads and the stand-ins, with a stand-in that ends between them: the
// threads were read while it was alive, then the pool joined it. It is still left out. Step by step here what a
// check on a busy machine meets now and then
TEST_CASE(a_stand_in_that_leaves_while_the_threads_are_read_is_left_out) {
    using fw::internal::process_threads;
    using fw::internal::rt::WorkerPool;
    WorkerPool pool;
    pool.start(1, {}, true, "t:pool");
    const std::int64_t base = process_threads();  // with the pool's worker
    std::atomic<bool> holding{false}, release{false};
    pool.post([&] {
        const auto s = WorkerPool::stand_in();  // this worker waits: a stand-in takes its place until the task ends
        holding = s != nullptr;
        while (!release) std::this_thread::sleep_for(1ms);
    });
    for (int k = 0; k < 2000 && !holding; ++k) std::this_thread::sleep_for(1ms);
    CHECK(holding);
    CHECK(process_threads() == base + 1);
    CHECK(pool.without_stand_ins(process_threads) == base);
    std::int64_t seen = 0, after = 0;
    const std::int64_t now = pool.without_stand_ins([&] {
        seen = process_threads();  // the stand-in among them
        release = true;            // it leaves, and its thread ends before the stand-ins are counted
        for (int k = 0; k < 2000 && (after = process_threads()) != base; ++k) std::this_thread::sleep_for(1ms);
        return seen;
    });
    CHECK(seen == base + 1 && after == base);
    CHECK(now == base);
    if (now != base)
        std::fprintf(stderr, "  threads: %lld before the stand-in, %lld with it, %lld after it, %lld counted\n",
                     static_cast<long long>(base), static_cast<long long>(seen), static_cast<long long>(after),
                     static_cast<long long>(now));
    CHECK(pool.without_stand_ins(process_threads) == base);
    pool.stop();
}

TEST_CASE(process_check_is_off_with_several_boxes) {
    Logs la, lb;
    fw::GraphSpec g;
    g.box("a").stats_window = 30ms;
    g.box("b").stats_window = 30ms;
    g.add("l", "Lazy3", "a").add("m", "Lazy3", "b");
    fw::Container a(g, {nullptr, la.sink(), "a"});
    fw::Container b(g, {nullptr, lb.sink(), "b"});
    CHECK(a.configure() == fw::Result::ok && b.configure() == fw::Result::ok);
    CHECK(a.activate() == fw::Result::ok && b.activate() == fw::Result::ok);
    a.push("l.x", fw::make_msg(1, fw::Time{1}));
    CHECK(a.wait_quiescent(1s));
    std::this_thread::sleep_for(150ms);
    CHECK(la.count("exceeds its thread budget") == 0);
    CHECK(la.count("several boxes run in this process") == 1);
    CHECK(!a.stats().process_threads.checked);
    a.shutdown();
    b.shutdown();
}

TEST_CASE(how_early_a_thread_wakes_follows_from_how_late_it_did) {
    fw::internal::WakeMargin m(50000);
    CHECK(m.ns() == 50000);  // it knows nothing yet: as early as it may
    for (int i = 0; i < 1000; ++i) m.woke(8000);
    CHECK(m.ns() == 10000);  // a quarter more than its wake-ups were late
    m.woke(30000);
    CHECK(m.ns() == 37500);  // one that was later counts at once,
    m.woke(8000);
    CHECK(m.ns() > 36000 && m.ns() < 37500);  // and is forgotten slowly
    m.woke(2000000);
    CHECK(m.ns() == 50000);  // never earlier than allowed
    for (int i = 0; i < 1000; ++i) m.woke(0);
    CHECK(m.ns() == 5000);
    m.lost_cpu();  // others need its CPU: for a while it sleeps to the deadline
    CHECK(m.ns() == 0);
    for (int i = 0; i < 999; ++i) m.woke(100000);
    CHECK(m.ns() == 0);
    m.woke(100000);
    CHECK(m.ns() == 5000);  // then it tries again, as before
    m = fw::internal::WakeMargin(0);
    m.woke(8000);
    CHECK(m.ns() == 0);  // a group of one device waits asleep, up to its time
}

#if defined(__linux__)
TEST_CASE(a_thread_that_waits_awake_notices_who_needs_its_cpu) {
    using fw::internal::wait_awake;
    using Steady = std::chrono::steady_clock;
    bool kept = false;  // an interrupt may take long now and then, not every time
    for (int i = 0; i < 1000 && !kept; ++i) kept = wait_awake(Steady::now() + 20us);
    CHECK(kept);
    cpu_set_t was, one;
    CPU_ZERO(&one);
    CPU_SET(sched_getcpu(), &one);
    CHECK(sched_getaffinity(0, sizeof(was), &was) == 0 && sched_setaffinity(0, sizeof(one), &one) == 0);
    std::atomic<bool> stop{false};
    std::thread other([&] {  // on the same CPU, as a thread starts where its parent may run
        while (!stop) fw::internal::spin_pause();
    });
    const auto until = Steady::now() + 200ms;
    CHECK(!wait_awake(until) && Steady::now() >= until);
    stop = true;
    other.join();
    CHECK(sched_setaffinity(0, sizeof(was), &was) == 0);
}
#endif

int main() { return fwtest::run_all(); }
