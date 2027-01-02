// Block health and on_error: sources kept apart, exceptions, input_timeout, driver and algorithm restarts
// (backoff, limits, failures, a stuck handler, deactivate during the backoff, calls of the old instance), stop_box,
// and the load-time checks.

#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "box_test.hpp"
#include "check.hpp"
#include "fw/fw.hpp"

using namespace std::chrono_literals;

namespace {

using fwtest::Logs;
using fwtest::wait_until;

const fw::BlockHealth* health(const fw::BoxStats& s, const std::string& block) {
    for (const auto& h : s.health)
        if (h.block == block) return &h;
    return nullptr;
}

const fw::HealthEntry* source(const fw::BlockHealth* h, fw::HealthSource src) {
    if (!h) return nullptr;
    for (const auto& e : h->sources)
        if (e.source == src) return &e;
    return nullptr;
}

const fw::CallStats* calls(const fw::BoxStats& s, const std::string& block) {
    for (const auto& c : s.calls)
        if (c.block == block) return &c;
    return nullptr;
}

// ---- blocks ----

// 1: report degraded, 2: throw, 3: report ok
struct Mixed {
    void operator()(fw::Context& ctx, const int& x) {
        if (x == 1) ctx.report(fw::Health::degraded, "slow");
        if (x == 2) throw std::runtime_error("boom");
        if (x == 3) ctx.report(fw::Health::ok, {});
    }
};

// Instances and lifecycle callbacks counted; -1 reports error, -2 reports error and then hangs for a while
std::mutex wmu;
std::vector<std::pair<int, int>> handled;  // (instance, value)
std::atomic<int> instances{0}, configured{0}, activated{0}, deactivated{0}, cleaned{0};
std::atomic<bool> fail_configure{false};

void reset_worker() {
    std::lock_guard<std::mutex> lk(wmu);
    handled.clear();
    instances = configured = activated = deactivated = cleaned = 0;
    fail_configure = false;
}

struct Worker {
    int id = ++instances;
    void on_x(fw::Context& ctx, const int& x) {
        if (x == -1) {
            ctx.report(fw::Health::error, "broken");
            return;
        }
        if (x == -2) {
            ctx.report(fw::Health::error, "stuck");
            std::this_thread::sleep_for(400ms);
            return;
        }
        std::lock_guard<std::mutex> lk(wmu);
        handled.push_back({id, x});
    }
    void on_configure() {
        if (fail_configure) throw std::runtime_error("no device");
        ++configured;
    }
    void on_activate() { ++activated; }
    void on_deactivate() { ++deactivated; }
    void on_cleanup() { ++cleaned; }
};

// Calls: the caller is restarted while its call is out; the provider answers late
struct Svc {
    struct Request {
        int x = 0;
    };
    struct Response {
        int y = 0;
    };
};
std::atomic<int> replies_seen{0};
std::atomic<int> abandoned_seen{0};

struct Caller {
    void on_x(fw::Context& ctx, const int& x) {
        if (x == -1) {
            ctx.report(fw::Health::error, "broken");
            return;
        }
        ctx.call("svc", Svc::Request{x});
    }
    void on_reply(const fw::Reply<Svc>& r) {
        ++replies_seen;
        if (r.status() == fw::CallStatus::abandoned) ++abandoned_seen;
    }
};

struct SlowProvider {
    void serve(const Svc::Request& req, fw::Responder<Svc> res) {
        std::this_thread::sleep_for(150ms);
        res.reply({req.x});
    }
};

// Holds every Responder; -1 reports error (its restart drops them: abandoned)
struct HoldProvider {
    std::vector<fw::Responder<Svc>> held;
    void serve(const Svc::Request&, fw::Responder<Svc> res) { held.push_back(std::move(res)); }
    void on_x(fw::Context& ctx, const int&) { ctx.report(fw::Health::error, "broken"); }
};

std::atomic<int> driver_runs{0};
void quitter(fw::DriverContext&) { ++driver_runs; }  // returns at once: an error while active

void sink(const int&) {}

struct Global {
    void operator()(const int&) {}
};

}  // namespace

// input_timeout after EOS: a driver that ends once let go, one that runs until the box stops
std::atomic<bool> end_gate{false};
void gated_end(fw::DriverContext& ctx) {
    while (!end_gate && ctx.sleep_for(std::chrono::milliseconds(5))) {}
    if (ctx.ok()) ctx.eos();
}
void forever(fw::DriverContext& ctx) {
    while (ctx.sleep_for(std::chrono::milliseconds(50))) {}
}
struct Two {
    void on_x(const int&) {}
    void on_y(const int&) {}
};

// Notes ctx.exceptions() as each value comes. 2: throws; 3: reports error
struct Seen {
    std::uint64_t total, recent;
    bool operator==(const Seen& o) const { return total == o.total && recent == o.recent; }
};
std::mutex smu;
std::vector<Seen> seen;
std::vector<Seen> seen_now() {
    std::lock_guard<std::mutex> lk(smu);
    return std::exchange(seen, {});
}
struct Counted {
    void on_x(fw::Context& ctx, const int& x) { take(ctx, x); }
    void on_y(fw::Context& ctx, const int& y) { take(ctx, y); }
    static void take(fw::Context& ctx, int v) {
        const fw::ExceptionCount n = ctx.exceptions();
        {
            std::lock_guard<std::mutex> lk(smu);
            seen.push_back({n.total, n.recent});
        }
        if (v == 2) throw std::runtime_error("boom");
        if (v == 3) ctx.report(fw::Health::error, "too many");
    }
};
// Runs on several workers at once and throws at every odd value. Each count it reads is one that there was
std::atomic<std::uint64_t> most{0};
std::atomic<bool> wrong_count{false};
void crowd(fw::Context& ctx, const int& x) {
    const auto before = ctx.exceptions(), after = ctx.exceptions();
    if (before.recent > before.total || after.total < before.total) wrong_count = true;
    std::uint64_t m = most.load();
    while (m < after.total && !most.compare_exchange_weak(m, after.total)) {}
    if (x % 2) throw std::runtime_error("odd");
}

FW_REGISTER_TYPE(Svc::Request, "test/HealthSvc_Request")
FW_REGISTER_TYPE(Svc::Response, "test/HealthSvc_Response")
FW_REGISTER_ALGORITHM_CLASS(Mixed, INPUTS(("x", int, trigger, QUEUE(8, drop_oldest))));
FW_REGISTER_ALGORITHM_CLASS(Worker, ON(("x", int, trigger, QUEUE(16, drop_oldest)), &Worker::on_x),
                            ON_CONFIGURE(&Worker::on_configure), ON_ACTIVATE(&Worker::on_activate),
                            ON_DEACTIVATE(&Worker::on_deactivate), ON_CLEANUP(&Worker::on_cleanup));
FW_REGISTER_ALGORITHM_CLASS(Caller, ON(("x", int, trigger, QUEUE(8, drop_oldest)), &Caller::on_x, USES("svc")),
                            CALLS(("svc", Svc, TIMEOUT(2s)), &Caller::on_reply));
FW_REGISTER_ALGORITHM_CLASS(SlowProvider, SERVES(("svc", Svc), &SlowProvider::serve));
FW_REGISTER_ALGORITHM_CLASS(HoldProvider, SERVES(("svc", Svc), &HoldProvider::serve),
                            ON(("x", int, trigger), &HoldProvider::on_x));
FW_REGISTER_DRIVER(quitter, OUTPUTS(("out", int)));
FW_REGISTER_ALGORITHM(sink, INPUTS(("x", int, trigger)), OUTPUTS());
FW_REGISTER_ALGORITHM_CLASS(Global, INPUTS(("x", int, trigger)), OPTIONS(RESTART_PROCESS));
FW_REGISTER_DRIVER(gated_end, OUTPUTS(("out", int)));
FW_REGISTER_DRIVER(forever, OUTPUTS(("out", int)));
FW_REGISTER_ALGORITHM_CLASS(Two, ON(("x", int, trigger), &Two::on_x), ON(("y", int, trigger), &Two::on_y));
FW_REGISTER_ALGORITHM_CLASS(Counted, ON(("x", int, trigger, QUEUE(16, drop_oldest)), &Counted::on_x),
                            ON(("y", int, trigger, QUEUE(16, drop_oldest)), &Counted::on_y));
FW_REGISTER_ALGORITHM(crowd, INPUTS(("x", int, trigger, QUEUE(4096, drop_oldest))), OPTIONS(FW_REENTRANT));

TEST_CASE(sources_are_kept_apart) {
    Logs logs;
    std::atomic<int> changes{0};
    fw::GraphSpec g;
    g.box("box").stats_window = 40ms;
    g.add("m", "Mixed");
    fw::Container::Options o{nullptr, logs.sink()};
    o.health_changed = [&] { ++changes; };
    fw::Container c(g, o);
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    c.push("m.x", fw::make_msg(1, fw::Time{1}));
    c.push("m.x", fw::make_msg(2, fw::Time{2}));
    CHECK(c.wait_quiescent(2s));
    {
        const auto s = c.stats();
        const auto* h = health(s, "m");
        CHECK(h && h->health == fw::Health::degraded && h->sources.size() == 2);
        CHECK(source(h, fw::HealthSource::report) && source(h, fw::HealthSource::report)->message == "slow");
        CHECK(source(h, fw::HealthSource::exceptions) &&
              source(h, fw::HealthSource::exceptions)->message.find("threw: boom") != std::string::npos);
        CHECK(s.box_health == fw::Health::degraded && s.box_message.rfind("block 'm': ", 0) == 0);
    }
    CHECK(logs.has("block 'm' reports degraded: slow"));
    CHECK(logs.has("block 'm' reports degraded (exceptions): operator() threw: boom"));
    // ctx.report(ok) clears only its own source
    c.push("m.x", fw::make_msg(3, fw::Time{3}));
    CHECK(c.wait_quiescent(2s));
    {
        const auto s = c.stats();
        const auto* h = health(s, "m");
        CHECK(h && h->health == fw::Health::degraded && !source(h, fw::HealthSource::report) &&
              source(h, fw::HealthSource::exceptions));
    }
    // A full stats window without exceptions clears that source
    CHECK(wait_until([&] {
        const auto s = c.stats();
        const auto* h = health(s, "m");
        return h && h->health == fw::Health::ok && h->sources.empty();
    }));
    CHECK(changes >= 4);
    c.shutdown();
}

TEST_CASE(a_block_reads_how_many_exceptions_it_threw) {
    using V = std::vector<Seen>;
    seen_now();
    const auto run = [](fw::Container& c, const std::string& port, std::initializer_list<int> values) {
        for (const int v : values) c.push("c." + port, fw::make_msg(v, fw::Time{1}));
        CHECK(c.wait_quiescent(5s));
    };
    {  // All its handlers count, until it is restarted. No window ends here
        Logs logs;
        fw::GraphSpec g;
        g.box("box").stats_window = 1h;
        g.add("c", "Counted");
        g.block("c").on_error = fw::OnError::restart;
        g.block("c").restart_backoff = 1ms;
        fw::Container c(g, {nullptr, logs.sink()});
        CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
        run(c, "x", {1, 2, 2, 1});
        CHECK((seen_now() == V{{0, 0}, {0, 0}, {1, 1}, {2, 2}}));
        run(c, "y", {2, 1});
        CHECK((seen_now() == V{{2, 2}, {3, 3}}));
        run(c, "x", {3});
        run(c, "x", {1, 2, 1});
        CHECK((seen_now() == V{{3, 3}, {0, 0}, {0, 0}, {1, 1}}));
        CHECK(logs.has("block 'c' restarted (1)"));
        c.shutdown();
    }
    {  // The recent ones are over when the block's health is ok again
        fw::GraphSpec g;
        g.box("box").stats_window = 30ms;
        g.add("c", "Counted");
        fw::Container c(g, {nullptr, [](fw::Severity, const std::string&) {}});
        CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
        for (int total = 1; total <= 3; ++total) {
            run(c, "x", {2});
            CHECK(wait_until([&] {
                const auto s = c.stats();
                const auto* h = health(s, "c");
                return h && h->health == fw::Health::ok;
            }));
            seen_now();
            run(c, "x", {1});
            CHECK((seen_now() == V{{static_cast<std::uint64_t>(total), 0}}));
        }
        c.shutdown();
    }
}

TEST_CASE(exceptions_of_several_workers_are_all_counted) {
    most = 0;
    wrong_count = false;
    fw::GraphSpec g;
    g.box("box").workers = 4;
    g.box("box").stats_window = 1ms;  // windows end all the time
    g.add("c", "crowd");
    fw::Container c(g, {nullptr, [](fw::Severity, const std::string&) {}});
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    for (int k = 1; k <= 2000; ++k) c.push("c.x", fw::make_msg(k, fw::Time{k}));
    CHECK(c.wait_quiescent(20s));
    c.push("c.x", fw::make_msg(0, fw::Time{2001}));
    CHECK(c.wait_quiescent(5s));
    CHECK(most == 1000 && !wrong_count);
    c.shutdown();
}

TEST_CASE(algorithm_restart_rebuilds_the_instance) {
    reset_worker();
    Logs logs;
    fw::GraphSpec g;
    g.add("w", "Worker");
    g.block("w").on_error = fw::OnError::restart;
    g.block("w").restart_backoff = 50ms;
    fw::Container c(g, {nullptr, logs.sink()});
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    c.push("w.x", fw::make_msg(10, fw::Time{1}));
    CHECK(c.wait_quiescent(2s));
    c.push("w.x", fw::make_msg(-1, fw::Time{2}));
    c.push("w.x", fw::make_msg(11, fw::Time{3}));  // queued during the backoff
    c.push("w.x", fw::make_msg(12, fw::Time{4}));
    CHECK(c.wait_quiescent(5s));  // the restart is unfinished work
    {
        std::lock_guard<std::mutex> lk(wmu);
        CHECK((handled == std::vector<std::pair<int, int>>{{1, 10}, {2, 11}, {2, 12}}));
    }
    CHECK(instances == 2 && configured == 2 && activated == 2 && deactivated == 1 && cleaned == 1);
    const auto s = c.stats();
    const auto* h = health(s, "w");
    CHECK(h && h->health == fw::Health::ok && h->restarts == 1 && h->restart_time > fw::Duration::zero());
    CHECK(logs.has("block 'w' reports error: broken"));
    CHECK(logs.has("block 'w' restarted (1)"));
    c.shutdown();
}

TEST_CASE(failed_restarts_stop_at_max_restarts) {
    reset_worker();
    Logs logs;
    fw::GraphSpec g;
    g.add("w", "Worker");
    g.block("w").on_error = fw::OnError::restart;
    g.block("w").restart_backoff = 20ms;
    g.block("w").max_restarts = 2;
    g.block("w").restart_window = 10s;
    fw::Container c(g, {nullptr, logs.sink()});
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    fail_configure = true;
    c.push("w.x", fw::make_msg(-1, fw::Time{1}));
    CHECK(c.wait_quiescent(5s));
    CHECK(logs.has("restart failed: on_configure threw: no device; max_restarts reached, not restarted again"));
    CHECK(logs.count("restart failed: on_configure threw: no device") == 2);
    const auto s = c.stats();
    const auto* h = health(s, "w");
    CHECK(h && h->health == fw::Health::error && h->restarts == 0 && source(h, fw::HealthSource::lifecycle));
    // No instance: data stays queued, and draining discards it
    c.push("w.x", fw::make_msg(5, fw::Time{2}));
    CHECK(c.wait_quiescent(1s));
    CHECK(c.deactivate() == fw::Result::ok);
    CHECK(c.stats().discarded_blocked == 1);
    {
        std::lock_guard<std::mutex> lk(wmu);
        CHECK(handled.empty());
    }
    c.shutdown();
}

TEST_CASE(deactivate_skips_the_backoff) {
    reset_worker();
    fw::GraphSpec g;
    g.box("box").stop_timeout = 2s;
    g.add("w", "Worker");
    g.block("w").on_error = fw::OnError::restart;
    g.block("w").restart_backoff = 10s;  // longer than stop_timeout
    fw::Container c(g, {nullptr, [](fw::Severity, const std::string&) {}});
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    c.push("w.x", fw::make_msg(-1, fw::Time{1}));
    c.push("w.x", fw::make_msg(5, fw::Time{2}));
    c.push("w.x", fw::make_msg(6, fw::Time{3}));
    std::this_thread::sleep_for(50ms);
    const auto t0 = std::chrono::steady_clock::now();
    CHECK(c.deactivate() == fw::Result::ok);  // not restart_required
    CHECK(std::chrono::steady_clock::now() - t0 < 1s);
    {
        std::lock_guard<std::mutex> lk(wmu);
        CHECK((handled == std::vector<std::pair<int, int>>{{2, 5}, {2, 6}}));  // drained by the new instance
    }
    c.shutdown();
}

TEST_CASE(stuck_handler_gives_up_the_restart) {
    reset_worker();
    Logs logs;
    fw::GraphSpec g;
    g.box("box").stop_timeout = 100ms;
    g.add("w", "Worker");
    g.block("w").on_error = fw::OnError::restart;
    g.block("w").restart_backoff = 10ms;
    fw::Container c(g, {nullptr, logs.sink()});
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    c.push("w.x", fw::make_msg(-2, fw::Time{1}));  // reports error, then hangs 400 ms
    CHECK(
        wait_until([&] { return logs.count("restart given up: a handler did not return within stop_timeout") == 1; }));
    CHECK(c.wait_quiescent(2s));
    c.push("w.x", fw::make_msg(7, fw::Time{2}));  // the old instance goes on
    CHECK(c.wait_quiescent(2s));
    {
        std::lock_guard<std::mutex> lk(wmu);
        CHECK((handled == std::vector<std::pair<int, int>>{{1, 7}}));
    }
    const auto s = c.stats();
    const auto* h = health(s, "w");
    CHECK(h && h->health == fw::Health::error && h->restarts == 0 && instances == 1);
    c.shutdown();
}

TEST_CASE(calls_of_the_old_instance) {
    // The caller restarts while its call is out: the reply is counted, not delivered to the new instance
    replies_seen = 0;
    fw::GraphSpec g;
    g.add("c", "Caller").add("p", "SlowProvider").connect("c.svc", "p.svc");
    g.block("c").on_error = fw::OnError::restart;
    g.block("c").restart_backoff = 10ms;
    fw::Container c(g, {nullptr, [](fw::Severity, const std::string&) {}});
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    c.push("c.x", fw::make_msg(1, fw::Time{1}));
    c.push("c.x", fw::make_msg(-1, fw::Time{2}));
    CHECK(c.wait_quiescent(5s));
    const auto s = c.stats();
    const auto* cs = calls(s, "c");
    CHECK(cs && cs->ok == 1 && cs->orphaned == 1 && replies_seen == 0);
    CHECK(health(s, "c") && health(s, "c")->restarts == 1);
    c.shutdown();

    // The provider restarts while it holds a request: its Responder ends as abandoned
    replies_seen = 0;
    abandoned_seen = 0;
    fw::GraphSpec g2;
    g2.add("c", "Caller").add("p", "HoldProvider").connect("c.svc", "p.svc");
    g2.block("p").on_error = fw::OnError::restart;
    g2.block("p").restart_backoff = 10ms;
    fw::Container c2(g2, {nullptr, [](fw::Severity, const std::string&) {}});
    CHECK(c2.configure() == fw::Result::ok && c2.activate() == fw::Result::ok);
    c2.push("c.x", fw::make_msg(1, fw::Time{1}));
    CHECK(wait_until([&] { return calls(c2.stats(), "c") && calls(c2.stats(), "c")->sent == 1; }));
    std::this_thread::sleep_for(30ms);
    c2.push("p.x", fw::make_msg(0, fw::Time{2}));
    CHECK(c2.wait_quiescent(5s));
    CHECK(replies_seen == 1 && abandoned_seen == 1);
    CHECK(calls(c2.stats(), "c")->abandoned == 1);
    c2.shutdown();
}

TEST_CASE(driver_restart_and_its_limit) {
    driver_runs = 0;
    Logs logs;
    fw::GraphSpec g;
    g.add("d", "quitter").add("s", "sink").connect("d.out", "s.x");
    g.block("d").on_error = fw::OnError::restart;
    g.block("d").restart_backoff = 30ms;
    g.block("d").max_restarts = 3;
    fw::Container c(g, {nullptr, logs.sink()});
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    CHECK(wait_until([] { return driver_runs == 4; }));  // the first run and three restarts
    CHECK(wait_until([&] { return logs.count("max_restarts reached; it is not restarted again") == 1; }));
    std::this_thread::sleep_for(150ms);
    CHECK(driver_runs == 4);
    const auto s = c.stats();
    const auto* h = health(s, "d");
    CHECK(h && h->health == fw::Health::error && h->restarts == 3 && source(h, fw::HealthSource::driver));
    CHECK(logs.has("block 'd' reports error (driver): run() returned while the box is active"));
    c.shutdown();
}

TEST_CASE(stop_box_stops_normally) {
    reset_worker();
    Logs logs;
    fw::GraphSpec g;
    g.add("w", "Worker");
    g.block("w").on_error = fw::OnError::stop_box;
    fw::Container c(g, {nullptr, logs.sink()});
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    c.push("w.x", fw::make_msg(1, fw::Time{1}));
    c.push("w.x", fw::make_msg(-1, fw::Time{2}));
    c.push("w.x", fw::make_msg(2, fw::Time{3}));  // in the box already: drained
    CHECK(wait_until([&] { return c.state() == fw::LifecycleState::inactive; }));
    {
        std::lock_guard<std::mutex> lk(wmu);
        CHECK((handled == std::vector<std::pair<int, int>>{{1, 1}, {1, 2}}));
    }
    const auto s = c.stats();
    CHECK(s.box_health == fw::Health::error &&
          s.box_message == "stopped: block 'w' entered error (on_error: stop_box)");
    CHECK(logs.has("box 'box' stops: block 'w' entered error (on_error: stop_box)"));
    CHECK(instances == 1 && deactivated == 1);  // a normal stop, the instance kept
    // It can run again
    CHECK(c.activate() == fw::Result::ok);
    CHECK(c.stats().box_message != "stopped: block 'w' entered error (on_error: stop_box)");
    c.shutdown();
}

TEST_CASE(input_timeout_on_the_ros_clock) {
    Logs logs;
    fw::GraphSpec g;
    g.add("s", "sink");
    g.block("s").input_timeout["x"] = 50ms;
    fw::Container c(g, {nullptr, logs.sink()});
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    auto input = [&] {
        const auto s = c.stats();
        return source(health(s, "s"), fw::HealthSource::input) != nullptr;
    };
    CHECK(!input());
    CHECK(wait_until(input, 2000ms));
    CHECK(logs.has("block 's' reports degraded (input): no data on 'x' for more than 50.0 ms"));
    c.push("s.x", fw::make_msg(1, fw::Time{1}));
    CHECK(wait_until([&] { return !input(); }, 2000ms));
    CHECK(wait_until(input, 2000ms));  // and again when it stops
    c.shutdown();
}

TEST_CASE(input_timeout_stops_with_eos) {
    // A port EOS reached is not late any more, and neither is a block that ended: a late one is cleared
    auto message = [](fw::Container& c, const char* block) {
        const auto s = c.stats();
        const auto* e = source(health(s, block), fw::HealthSource::input);
        return e ? e->message : std::string();
    };
    {  // the port: x ends, y stays late
        end_gate = false;
        Logs logs;
        fw::GraphSpec g;
        g.add("dx", "gated_end").add("dy", "forever").add("t", "Two").connect("dx.out", "t.x").connect("dy.out", "t.y");
        g.block("t").input_timeout["x"] = 50ms;
        g.block("t").input_timeout["y"] = 50ms;
        fw::Container c(g, {nullptr, logs.sink()});
        CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
        CHECK(wait_until(
            [&] {
                const auto m = message(c, "t");
                return m.find("'x'") != std::string::npos && m.find("'y'") != std::string::npos;
            },
            2000ms));
        end_gate = true;
        CHECK(wait_until([&] { return message(c, "t") == "no data on 'y' for more than 50.0 ms"; }, 2000ms));
        std::this_thread::sleep_for(200ms);  // and x does not come back
        CHECK(message(c, "t") == "no data on 'y' for more than 50.0 ms");
        c.shutdown();
    }
    {  // the block: it ended, nothing is late
        end_gate = false;
        Logs logs;
        fw::GraphSpec g;
        g.add("d", "gated_end").add("s", "sink").connect("d.out", "s.x");
        g.block("s").input_timeout["x"] = 50ms;
        fw::Container c(g, {nullptr, logs.sink()});
        CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
        CHECK(wait_until([&] { return !message(c, "s").empty(); }, 2000ms));
        end_gate = true;
        CHECK(wait_until([&] { return c.eos_done(); }, 2000ms));
        CHECK(wait_until([&] { return message(c, "s").empty(); }, 2000ms));
        std::this_thread::sleep_for(200ms);
        const auto st = c.stats();
        CHECK(message(c, "s").empty() && health(st, "s")->health == fw::Health::ok);
        c.shutdown();
    }
}

TEST_CASE(on_error_load_checks) {
    auto errors = [](const fw::GraphSpec& g) { return fw::Container(g, {nullptr, {}}).validate().errors; };
    auto has = [](const std::vector<std::string>& v, const std::string& part) {
        for (const auto& s : v)
            if (s.find(part) != std::string::npos) return true;
        std::printf("  missing: %s\n", part.c_str());
        for (const auto& s : v) std::printf("    have: %s\n", s.c_str());
        return false;
    };
    fw::GraphSpec g;
    g.add("w", "Worker").add("gl", "Global").add("m", "Mixed");
    g.block("w").on_error = fw::OnError::restart;  // no backoff
    g.block("gl").on_error = fw::OnError::restart;
    g.block("gl").restart_backoff = 1s;
    g.block("m").restart_backoff = 1s;  // without restart
    g.block("m").input_timeout["y"] = 10ms;
    const auto e = errors(g);
    CHECK(has(e, "block 'w': on_error: restart needs restart_backoff"));
    CHECK(has(e, "block 'gl': on_error: restart cannot rebuild a block that declares RESTART_PROCESS"));
    CHECK(has(e, "block 'm': restart_backoff, max_restarts and restart_window apply with on_error: restart"));
    CHECK(has(e, "block 'm': input_timeout on 'y', which is not a trigger or sync input"));
    fw::GraphSpec c;  // on_crash: the box's backoff is the user's to choose, as for on_error
    c.box("b").restart_on_crash = true;
    c.add("w", "Worker", "b");
    CHECK(has(errors(c), "box 'b': on_crash: restart needs restart_backoff"));
    c.box("b").restart_backoff = 1s;
    CHECK(errors(c).empty());
}

int main() { fwtest::exit_leaving_threads(fwtest::run_all()); }
