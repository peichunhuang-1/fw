// Call connections and the handler context: exactly one reply per call, calls sent after the handler
// returns, MAX_INFLIGHT, real-time timeouts, draining, load-time checks.

#include <algorithm>
#include <atomic>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "check.hpp"
#include "fw/fw.hpp"

using namespace std::chrono_literals;

struct Align {
    struct Request {
        int x = 0;
    };
    struct Response {
        int y = 0;
    };
};
FW_REGISTER_TYPE(Align::Request, "test/Align_Request")
FW_REGISTER_TYPE(Align::Response, "test/Align_Response")

struct Other {
    struct Request {
        double x = 0;
    };
    struct Response {
        double y = 0;
    };
};
FW_REGISTER_TYPE(Other::Request, "test/Other_Request")
FW_REGISTER_TYPE(Other::Response, "test/Other_Response")

namespace {

struct Seen {
    std::mutex mu;
    std::vector<std::pair<int, fw::CallStatus>> replies;  // request x, status
    std::vector<int> results;
    std::vector<std::int64_t> stamps;
    void clear() {
        std::lock_guard<std::mutex> lk(mu);
        replies.clear();
        results.clear();
        stamps.clear();
    }
    std::vector<std::pair<int, fw::CallStatus>> get() {
        std::lock_guard<std::mutex> lk(mu);
        return replies;
    }
};
Seen seen;

struct Logs {
    std::mutex mu;
    std::vector<std::string> lines;
    fw::LogSink sink() {
        return [this](fw::Severity, const std::string& m) {
            std::lock_guard<std::mutex> lk(mu);
            lines.push_back(m);
        };
    }
    bool contains(const std::string& s) {
        std::lock_guard<std::mutex> lk(mu);
        for (const auto& l : lines)
            if (l.find(s) != std::string::npos) return true;
        return false;
    }
};

// ---- caller ----
struct Caller {
    void on_go(fw::Context& ctx, const int& x) { ctx.call("align", Align::Request{x}); }
    void on_reply(const fw::Reply<Align>& r, fw::Optional<Msg<int>>& result) {
        {
            std::lock_guard<std::mutex> lk(seen.mu);
            seen.replies.push_back({r.request().x, r.status()});
        }
        if (r.ok()) result = fw::make_msg(r.response().y, r.stamp());
    }
    void on_rogue(fw::Context& ctx, const int& x) { ctx.call("align", Align::Request{x}); }  // no USES
};

// A caller with a long timeout, sharing a provider with Caller (TIMEOUT(100ms))
struct SlowCaller {
    void on_go(fw::Context& ctx, const int& x) { ctx.call("align", Align::Request{x}); }
    void on_reply(const fw::Reply<Align>& r) {
        std::lock_guard<std::mutex> lk(seen.mu);
        seen.replies.push_back({r.request().x, r.status()});
    }
};

// Emits on every reply, abandoned included: another block waits for it as a latest input
struct Notifier {
    void on_go(fw::Context& ctx, const int& x) { ctx.call("align", Align::Request{x}); }
    void on_reply(const fw::Reply<Align>& r, Msg<int>& done) { done = fw::make_msg(r.request().x, r.stamp()); }
};
std::mutex jobs_mu;
std::vector<int> jobs;
void waiter(const int& job, const int&) {
    std::lock_guard<std::mutex> lk(jobs_mu);
    jobs.push_back(job);
}

// Retries every failed call, abandoned included (what a reply handler should not do)
struct Retrier {
    void on_go(fw::Context& ctx, const int& x) { ctx.call("align", Align::Request{x}); }
    void on_reply(fw::Context& ctx, const fw::Reply<Align>& r) {
        if (!r.ok()) ctx.call("align", r.request());
    }
};

// ---- provider ----
std::optional<fw::Responder<Align>> held_outside;
std::mutex held_mu;

struct Provider {
    std::vector<fw::Responder<Align>> held;
    void serve(const Align::Request& req, fw::Responder<Align> res) {
        if (req.x == 0) held.push_back(std::move(res));  // answered later by on_release
        else if (req.x == -1) return;                    // dropped: abandoned
        else if (req.x == -2) res.fail("cannot align");
        else if (req.x == -3) {  // answered from another thread
            std::lock_guard<std::mutex> lk(held_mu);
            held_outside.emplace(std::move(res));
        } else res.reply({req.x * 10});
    }
    void on_release(const int& y) {
        for (auto& r : held) r.reply({y});
        held.clear();
    }
};

struct GatedProvider {
    void serve(const Align::Request& req, fw::Responder<Align> res, const int& gate) { res.reply({req.x + gate}); }
};

void result_sink(Msg<int> r) {
    std::lock_guard<std::mutex> lk(seen.mu);
    seen.results.push_back(*r);
    seen.stamps.push_back(r.stamp().ns);
}

struct Reporter {
    std::size_t threads = 0;
    void operator()(fw::Context& ctx, const int& level) {
        threads = ctx.threads();
        ctx.report(level == 0 ? fw::Health::ok : fw::Health::degraded, "threads " + std::to_string(threads));
    }
};

// ---- cycle helpers ----
struct PingA {
    void on_x(const int&) {}
    void serve(const Align::Request&, fw::Responder<Align>) {}
    void on_reply(const fw::Reply<Align>&) {}
};
struct PingB {
    void serve(const Align::Request&, fw::Responder<Align>) {}
    void on_reply(const fw::Reply<Align>&) {}
};
struct Middle {  // serves "in" and calls "out" while serving
    void serve(const Align::Request&, fw::Responder<Align>) {}
    void on_reply(const fw::Reply<Align>&) {}
};
struct OtherProvider {
    void serve(const Other::Request&, fw::Responder<Other>) {}
};

}  // namespace

FW_REGISTER_ALGORITHM_CLASS(Caller, OUTPUTS(("result", int)),
                            ON(("go", int, trigger, QUEUE(8, drop_oldest)), &Caller::on_go, USES("align")),
                            ON(("rogue", int, trigger), &Caller::on_rogue),
                            CALLS(("align", Align, MAX_INFLIGHT(2), TIMEOUT(100ms)), &Caller::on_reply,
                                  EMITS("result")));
FW_REGISTER_ALGORITHM_CLASS(SlowCaller, ON(("go", int, trigger), &SlowCaller::on_go, USES("align")),
                            CALLS(("align", Align, TIMEOUT(2s)), &SlowCaller::on_reply));
FW_REGISTER_ALGORITHM_CLASS(Notifier, OUTPUTS(("done", int)), ON(("go", int, trigger), &Notifier::on_go, USES("align")),
                            CALLS(("align", Align, TIMEOUT(2s)), &Notifier::on_reply, EMITS("done")));
FW_REGISTER_ALGORITHM(waiter, INPUTS(("job", int, trigger), ("done", int, latest)));
FW_REGISTER_ALGORITHM_CLASS(Retrier, ON(("go", int, trigger), &Retrier::on_go, USES("align")),
                            CALLS(("align", Align, TIMEOUT(2s)), &Retrier::on_reply, USES("align")));
FW_REGISTER_ALGORITHM_CLASS(Provider, SERVES(("align", Align), &Provider::serve),
                            ON(("release", int, trigger), &Provider::on_release));
FW_REGISTER_ALGORITHM_CLASS(GatedProvider, INPUTS(("gate", int, latest)),
                            SERVES(("align", Align), &GatedProvider::serve, USES("gate")));
FW_REGISTER_ALGORITHM(result_sink, INPUTS(("r", int, trigger, QUEUE(16, drop_oldest))));
FW_REGISTER_ALGORITHM_CLASS(Reporter, INPUTS(("level", int, trigger)), OPTIONS(THREADS(3)));
FW_REGISTER_ALGORITHM_CLASS(PingA, ON(("x", int, trigger), &PingA::on_x, USES("call")),
                            SERVES(("svc", Align), &PingA::serve, USES("call")),
                            CALLS(("call", Align), &PingA::on_reply));
FW_REGISTER_ALGORITHM_CLASS(PingB, SERVES(("svc", Align), &PingB::serve, USES("call")),
                            CALLS(("call", Align), &PingB::on_reply));
FW_REGISTER_ALGORITHM_CLASS(Middle, SERVES(("in", Align), &Middle::serve, USES("out")),
                            CALLS(("out", Align, TIMEOUT(2s)), &Middle::on_reply));
FW_REGISTER_ALGORITHM_CLASS(OtherProvider, SERVES(("align", Other), &OtherProvider::serve));

namespace {

fw::GraphSpec call_graph(const char* provider = "Provider") {
    fw::GraphSpec g;
    g.add("c", "Caller").add("p", provider).add("s", "result_sink");
    g.connect("c.align", "p.align").connect("c.result", "s.r");
    return g;
}

template <class T>
fw::Msg<T> msg(T v, std::int64_t stamp = 0) {
    return fw::make_msg(std::move(v), fw::Time{stamp});
}

const fw::PortStats* port_stats(const fw::BoxStats& s, const std::string& block, const std::string& port) {
    for (const auto& p : s.ports)
        if (p.block == block && p.port == port) return &p;
    return nullptr;
}

const fw::CallStats* call_stats(const fw::BoxStats& s, const std::string& block, const std::string& port) {
    for (const auto& c : s.calls)
        if (c.block == block && c.port == port) return &c;
    return nullptr;
}

bool has(const std::vector<std::string>& v, const std::string& s) {
    for (const auto& x : v)
        if (x.find(s) != std::string::npos) return true;
    return false;
}

}  // namespace

TEST_CASE(call_ok_and_stamps) {
    seen.clear();
    Logs logs;
    fw::Container c(call_graph(), {nullptr, logs.sink()});
    CHECK(c.configure() == fw::Result::ok);
    CHECK(c.activate() == fw::Result::ok);
    c.push("c.go", msg(3, 777));
    CHECK(c.wait_quiescent(1s));
    {
        std::lock_guard<std::mutex> lk(seen.mu);
        CHECK(seen.results == std::vector<int>{30});
        CHECK(seen.stamps ==
              std::vector<std::int64_t>{777});  // request inherits the trigger's stamp, reply the request's
    }
    const auto stats = c.stats();
    auto* st = call_stats(stats, "c", "align");
    CHECK(st && st->sent == 1 && st->ok == 1);
    c.shutdown();
}

TEST_CASE(call_failed_abandoned_unavailable) {
    seen.clear();
    Logs logs;
    fw::Container c(call_graph(), {nullptr, logs.sink()});
    c.configure();
    c.activate();
    c.push("c.go", msg(-1));
    c.push("c.go", msg(-2));
    CHECK(c.wait_quiescent(1s));
    auto r = seen.get();
    CHECK(r.size() == 2);
    CHECK((r[0] == std::pair<int, fw::CallStatus>{-1, fw::CallStatus::abandoned}));
    CHECK((r[1] == std::pair<int, fw::CallStatus>{-2, fw::CallStatus::failed}));
    c.shutdown();

    seen.clear();
    fw::GraphSpec g;
    g.add("c", "Caller");  // nothing connected to align
    fw::Container c2(g, {nullptr, logs.sink()});
    CHECK(has(c2.validate().warnings, "CALLS port 'c.align' is not connected"));
    c2.configure();
    c2.activate();
    c2.push("c.go", msg(5));
    CHECK(c2.wait_quiescent(1s));
    CHECK((seen.get() == std::vector<std::pair<int, fw::CallStatus>>{{5, fw::CallStatus::unavailable}}));
    c2.shutdown();
}

TEST_CASE(call_timeout_late_and_busy) {
    seen.clear();
    Logs logs;
    fw::Container c(call_graph(), {nullptr, logs.sink()});
    c.configure();
    c.activate();
    c.push("c.go", msg(0));  // held by the provider
    c.push("c.go", msg(0));  // held: MAX_INFLIGHT(2) reached
    c.push("c.go", msg(7));  // busy
    std::this_thread::sleep_for(30ms);
    {
        auto r = seen.get();
        CHECK((r == std::vector<std::pair<int, fw::CallStatus>>{{7, fw::CallStatus::busy}}));
    }
    std::this_thread::sleep_for(120ms);  // past TIMEOUT(100ms)
    CHECK(seen.get().size() == 3);
    c.push("p.release", msg(1));  // replies after the timeout: late
    CHECK(c.wait_quiescent(1s));
    const auto stats = c.stats();
    auto* st = call_stats(stats, "c", "align");
    CHECK(st && st->busy == 1 && st->timeouts == 2 && st->late == 2);
    CHECK(seen.get().size() == 3);  // exactly one reply per call
    c.shutdown();
}

TEST_CASE(reply_from_another_thread) {
    seen.clear();
    Logs logs;
    fw::Container c(call_graph(), {nullptr, logs.sink()});
    c.configure();
    c.activate();
    c.push("c.go", msg(-3));
    for (int i = 0; i < 100; ++i) {
        {
            std::lock_guard<std::mutex> lk(held_mu);
            if (held_outside) break;
        }
        std::this_thread::sleep_for(1ms);  // not while holding the lock the provider needs
    }
    std::thread([] {
        std::lock_guard<std::mutex> lk(held_mu);
        held_outside->reply({42});  // outside a handler: sent immediately
        held_outside.reset();
    }).join();
    CHECK(c.wait_quiescent(1s));
    std::lock_guard<std::mutex> lk(seen.mu);
    CHECK(seen.results == std::vector<int>{42});
    c.shutdown();
}

TEST_CASE(call_requires_uses) {
    seen.clear();
    Logs logs;
    fw::Container c(call_graph(), {nullptr, logs.sink()});
    c.configure();
    c.activate();
    c.push("c.rogue", msg(1));
    CHECK(c.wait_quiescent(1s));
    CHECK(logs.contains("calls 'align' without listing it in its USES"));
    CHECK(seen.get().empty());  // nothing was sent
    c.shutdown();
}

TEST_CASE(drain_waits_for_calls) {
    seen.clear();
    Logs logs;
    fw::Container c(call_graph(), {nullptr, logs.sink()});
    c.configure();
    c.activate();
    c.push("c.go", msg(0));  // the provider holds it; only the timeout ends it
    std::this_thread::sleep_for(10ms);
    const auto t0 = std::chrono::steady_clock::now();
    CHECK(c.deactivate() == fw::Result::ok);
    CHECK(std::chrono::steady_clock::now() - t0 >= 60ms);  // waited for the call's timeout, not dropped
    CHECK((seen.get() == std::vector<std::pair<int, fw::CallStatus>>{{0, fw::CallStatus::timeout}}));
    c.cleanup();  // the held responder is destroyed with the provider: ignored, no crash
}

TEST_CASE(blocked_request_abandoned_when_draining) {
    seen.clear();
    Logs logs;
    fw::Container c(call_graph("GatedProvider"), {nullptr, logs.sink()});
    c.configure();
    c.activate();
    c.push("c.go", msg(4));  // the provider's serve waits for its gate, which never arrives
    std::this_thread::sleep_for(10ms);
    CHECK(c.deactivate() == fw::Result::ok);
    CHECK((seen.get() == std::vector<std::pair<int, fw::CallStatus>>{{4, fw::CallStatus::abandoned}}));
    c.shutdown();
}

TEST_CASE(expired_requests_leave_the_queue) {
    // The provider queue holds 3 (MAX_INFLIGHT 2 + 1). Requests that timed out while queued must neither be
    // served nor push a live request out of the queue.
    seen.clear();
    Logs logs;
    fw::GraphSpec g;
    g.add("c", "Caller").add("slow", "SlowCaller").add("p", "GatedProvider").add("s", "result_sink");
    g.connect("c.align", "p.align").connect("slow.align", "p.align").connect("c.result", "s.r");
    fw::Container c(g, {nullptr, logs.sink()});
    CHECK(c.configure() == fw::Result::ok);
    CHECK(c.activate() == fw::Result::ok);
    c.push("slow.go", msg(1));  // live for 2 s
    c.push("c.go", msg(2));
    c.push("c.go", msg(3));
    std::this_thread::sleep_for(150ms);  // 2 and 3 time out while still queued behind the closed gate
    c.push("c.go", msg(4));
    c.push("c.go", msg(5));       // without the purge, this overflow would push out request 1
    CHECK(c.wait_quiescent(1s));  // pushes are asynchronous: 4 and 5 must be queued before the gate opens
    c.push("p.gate", msg(100));
    CHECK(c.wait_quiescent(1s));
    auto r = seen.get();
    std::sort(r.begin(), r.end());
    CHECK((r == std::vector<std::pair<int, fw::CallStatus>>{{1, fw::CallStatus::ok},
                                                            {2, fw::CallStatus::timeout},
                                                            {3, fw::CallStatus::timeout},
                                                            {4, fw::CallStatus::ok},
                                                            {5, fw::CallStatus::ok}}));
    const auto stats = c.stats();
    auto* ps = port_stats(stats, "p", "align (requests)");
    CHECK(ps && ps->expired == 2 && ps->dropped == 0);
    auto* st = call_stats(stats, "c", "align");
    CHECK(st && st->timeouts == 2 && st->ok == 2 && st->late == 0);  // never served, so no late replies
    c.shutdown();
}

TEST_CASE(abandoned_replies_drain_before_discarding) {
    // The abandoned reply makes the notifier emit 'done', which the waiter's blocked job waits for: the job
    // must run, not be discarded together with the request (draining runs what is queued before it drops requests).
    Logs logs;
    fw::GraphSpec g;
    g.add("n", "Notifier").add("p", "GatedProvider").add("w", "waiter");
    g.connect("n.align", "p.align").connect("n.done", "w.done");
    fw::Container c(g, {nullptr, logs.sink()});
    CHECK(c.configure() == fw::Result::ok);
    CHECK(c.activate() == fw::Result::ok);
    c.push("n.go", msg(4));   // blocked: the provider's gate never arrives
    c.push("w.job", msg(7));  // blocked: 'done' has no value yet
    CHECK(c.wait_quiescent(1s));
    CHECK(c.deactivate() == fw::Result::ok);
    {
        std::lock_guard<std::mutex> lk(jobs_mu);
        CHECK(jobs == std::vector<int>{7});
    }
    const auto stats = c.stats();
    auto* ps = port_stats(stats, "w", "job");
    CHECK(ps && ps->discarded == 0);
    c.shutdown();
}

TEST_CASE(retry_on_abandoned_is_reported) {
    static Logs logs;  // the core outlives the container when a restart is required
    fw::GraphSpec g;
    g.add("r", "Retrier").add("p", "GatedProvider");
    g.connect("r.align", "p.align");
    g.box("box").stop_timeout = 200ms;
    fw::Container c(g, {nullptr, logs.sink()});
    CHECK(c.configure() == fw::Result::ok);
    CHECK(c.activate() == fw::Result::ok);
    c.push("r.go", msg(1));
    CHECK(c.wait_quiescent(1s));
    CHECK(c.deactivate() == fw::Result::restart_required);
    CHECK(logs.contains("'r.align' kept calling again after abandoned replies"));
}

TEST_CASE(context_report_and_threads) {
    Logs logs;
    fw::GraphSpec g;
    g.add("r", "Reporter");
    fw::Container c(g, {nullptr, logs.sink()});
    c.configure();
    c.activate();
    c.push("r.level", msg(1));
    CHECK(c.wait_quiescent(1s));
    CHECK(logs.contains("block 'r' reports degraded: threads 3"));
    bool found = false;
    for (const auto& h : c.stats().health)
        if (h.block == "r") found = h.health == fw::Health::degraded && h.message == "threads 3";
    CHECK(found);
    c.shutdown();
}

TEST_CASE(call_load_checks) {
    {  // a call cycle: A.on_x calls B, B.serve calls A
        fw::GraphSpec g;
        g.add("a", "PingA").add("b", "PingB").connect("a.call", "b.svc").connect("b.call", "a.svc");
        auto r = fw::Container(g).validate();
        CHECK(has(r.errors, "R1: cycle without a latest connection"));
    }
    {  // self call, type mismatch, two providers, data edge into a SERVES port
        fw::GraphSpec g;
        g.add("a", "PingA")
            .add("p1", "Provider")
            .add("p2", "Provider")
            .add("o", "OtherProvider")
            .add("c", "Caller")
            .add("c2", "Caller")
            .add("s", "result_sink");
        g.connect("a.call", "a.svc")
            .connect("c.align", "p1.align")
            .connect("c.align", "p2.align")
            .connect("c2.align", "o.align")
            .connect("c.result", "p1.align");
        auto r = fw::Container(g).validate();
        CHECK(has(r.errors, "a block cannot call itself"));
        CHECK(has(r.errors, "already has a provider"));
        CHECK(has(r.errors, "service types differ"));
        CHECK(has(r.errors, "is a SERVES port; only a CALLS port connects to it"));
    }
    {  // nested timeouts: outer 100 ms is not longer than inner 2 s
        fw::GraphSpec g;
        g.add("c", "Caller")
            .add("m", "Middle")
            .add("p", "Provider")
            .connect("c.align", "m.in")
            .connect("m.out", "p.align");
        auto r = fw::Container(g).validate();
        CHECK(r.ok() && has(r.warnings, "call timeout chain: 'c.align' (100 ms)"));
        for (const auto& d : r.diagnostics) {  // What it marks on the graph: both connections
            if (d.where.rule != "call_chain") continue;
            const std::vector<std::pair<std::string, std::string>> edges{{"c.align", "m.in"}, {"m.out", "p.align"}};
            CHECK(d.where.edges == edges);
            CHECK(d.where.blocks == (std::vector<std::string>{"c", "m"}));
        }
    }
}

int main() { fwtest::exit_leaving_threads(fwtest::run_all()); }
