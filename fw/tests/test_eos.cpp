// EOS: per output, through chains, branches, several triggers, PERIOD, latest, cycles and calls; data still
// queued or blocked; ON_EOS without its latest or throwing; drivers that end badly; deactivate and a second round;
// restarts; the wait graph of the EOS cycle check (R6).

#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "check.hpp"
#include "fw/fw.hpp"
#include "../src/handler_graph.hpp"
#include "../src/model.hpp"

using namespace std::chrono_literals;

namespace {

std::mutex mu;
std::vector<std::string> events;  // in order

void ev(const std::string& e) {
    std::lock_guard<std::mutex> lk(mu);
    events.push_back(e);
}
std::vector<std::string> all() {
    std::lock_guard<std::mutex> lk(mu);
    return events;
}
int count(const std::string& e) {
    int n = 0;
    for (const auto& x : all()) n += x == e;
    return n;
}
// Index of the first event equal to e, or -1
int at(const std::string& e) {
    const auto v = all();
    for (std::size_t i = 0; i < v.size(); ++i)
        if (v[i] == e) return static_cast<int>(i);
    return -1;
}
void reset() {
    std::lock_guard<std::mutex> lk(mu);
    events.clear();
}

bool wait_until(const std::function<bool()>& pred, std::chrono::milliseconds timeout = 5000ms) {
    const auto end = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < end) {
        if (pred()) return true;
        std::this_thread::sleep_for(2ms);
    }
    return pred();
}

struct Logs {
    std::mutex m;
    std::vector<std::string> lines;
    fw::LogSink sink() {
        return [this](fw::Severity, const std::string& s) {
            std::lock_guard<std::mutex> lk(m);
            lines.push_back(s);
        };
    }
    bool has(const std::string& part) {
        std::lock_guard<std::mutex> lk(m);
        for (const auto& l : lines)
            if (l.find(part) != std::string::npos) return true;
        std::printf("  missing log: %s\n", part.c_str());
        for (const auto& l : lines) std::printf("    have: %s\n", l.c_str());
        return false;
    }
};

const fw::BlockHealth* health(const fw::BoxStats& s, const std::string& b) {
    for (const auto& h : s.health)
        if (h.block == b) return &h;
    return nullptr;
}

// ---- drivers ----
std::atomic<bool> go_late{false};  // late_drv waits for it

void five(fw::DriverContext& ctx) {  // 1..5, then EOS
    for (int k = 1; k <= 5; ++k) ctx.emit("out", k, fw::Time{k});
    ctx.eos();
}
void three(fw::DriverContext& ctx) {  // 10..12 after a moment, then EOS
    std::this_thread::sleep_for(30ms);
    for (int k = 10; k <= 12; ++k) ctx.emit("out", k, fw::Time{k});
    ctx.eos();
}
void late_drv(fw::DriverContext& ctx) {  // 100 once go_late is set, then EOS
    while (!go_late && ctx.ok()) std::this_thread::sleep_for(1ms);
    if (!ctx.ok()) return;
    ctx.emit("out", 100, fw::Time{100});
    ctx.eos();
}
void forever(fw::DriverContext& ctx) {  // never ends
    for (int k = 0; ctx.sleep_for(5ms); ++k) ctx.emit("out", k, fw::Time{k});
}
std::atomic<bool> stop_stream{false};  // stream ends once it is set
void stream(fw::DriverContext& ctx) {  // every 2 ms until stop_stream, then EOS
    for (int k = 1000; !stop_stream && ctx.sleep_for(2ms); ++k) ctx.emit("out", k, fw::Time{k});
    if (ctx.ok()) ctx.eos();
}
void silent_end(fw::DriverContext& ctx) { ctx.eos(); }                     // EOS without any data
void bad_end(fw::DriverContext& ctx) { ctx.emit("out", 1, fw::Time{1}); }  // returns without EOS: an error
void emit_after(fw::DriverContext& ctx) {
    ctx.eos();
    ctx.emit("out", 1, fw::Time{1});  // throws
}

// ---- algorithms ----
void relay(const int& x, int& y) { y = x; }
struct Slow {  // takes its time
    void operator()(const int& x, int& y) {
        std::this_thread::sleep_for(5ms);
        y = x;
    }
};
// Records what it gets; ON_EOS records and emits how many it got
struct Counter {
    int n = 0;
    void on_x(const int& x) {
        ++n;
        ev("C:" + std::to_string(x));
    }
    void on_eos(int& total) {
        ev("C.eos");
        total = n;
    }
};
struct Mid {  // a relay with an ON_EOS
    void on_x(const int& x, int& y) { y = x; }
    void on_eos() { ev("M.eos"); }
};
void sink(const int& x) { ev("S:" + std::to_string(x)); }
std::atomic<int> quiet_n{0};
void quiet(const int&) { ++quiet_n; }  // a sink that only counts
void sink2(const int& x) { ev("T:" + std::to_string(x)); }

struct Two {  // two trigger ports
    void on_a(const int& x) { ev("A:" + std::to_string(x)); }
    void on_b(const int& x) { ev("B:" + std::to_string(x)); }
    void on_eos() { ev("Two.eos"); }
};

struct Ticker {  // a trigger and a PERIOD
    void on_x(const int&) {}
    void on_tick() { ev("tick"); }
    void on_eos() { ev("Ticker.eos"); }
};
struct OnlyPeriod {
    void on_tick() {}
    void on_eos() { ev("OnlyPeriod.eos"); }
};
struct OnlyLatest {
    void operator()(const int&) {}  // PERIOD shorthand below
    void on_eos() { ev("OnlyLatest.eos"); }
};

// Blocked data: uses a latest value
struct NeedsL {
    void on_x(const int& x, const int& l) { ev("N:" + std::to_string(x) + "/" + std::to_string(l)); }
    void on_eos() { ev("N.eos"); }
};
// ON_EOS needs a latest value
struct EosNeedsL {
    void on_x(const int&) {}
    void on_eos(const int& l) { ev("E.eos:" + std::to_string(l)); }
};
struct EosThrows {
    void on_x(const int&) {}
    void on_eos() { throw std::runtime_error("disk full"); }
};

// The fusion feedback (handler level): on_imu emits pose; on_corr is triggered by the correction
struct Fuse {
    void on_imu(const int& x, int& pose) { pose = x; }
    void on_corr(const int& c) { ev("corr:" + std::to_string(c)); }
    void on_eos() { ev("Fuse.eos"); }
};
void correct(const int& pose, int& corr) { corr = pose * 10; }

// R6: ON_EOS emits into a trigger loop back to the same block
struct EosLoop {
    void on_z(const int&) {}
    void on_eos(int& y) { y = 1; }
};

// Fails on the last item of five: after its restart nothing is queued
struct FlakyLast {
    void on_x(fw::Context& ctx, const int& x, int& y) {
        if (x == 5) ctx.report(fw::Health::error, "glitch");
        y = x;
    }
    void on_eos() { ev("FlakyLast.eos"); }
};

// Calls
struct Svc {
    struct Request {
        int x = 0;
    };
    struct Response {
        int y = 0;
    };
};
struct Caller {
    void on_x(fw::Context& ctx, const int& x) { ctx.call("svc", Svc::Request{x}); }
    void on_reply(const fw::Reply<Svc>& r, fw::Optional<int>& y) {
        ev("reply:" + std::string(fw::to_string(r.status())));
        if (r.ok()) y = r.response().y;
    }
    void on_eos() { ev("Caller.eos"); }
};
struct SlowProvider {
    void serve(const Svc::Request& q, fw::Responder<Svc> res) {
        std::this_thread::sleep_for(60ms);
        res.reply({q.x + 1});
    }
    void on_eos() { ev("P.eos"); }
};
struct HoldProvider {  // answers when told
    std::vector<fw::Responder<Svc>> held;
    void serve(const Svc::Request&, fw::Responder<Svc> res) { held.push_back(std::move(res)); }
    void on_release(const int&) {
        for (auto& r : held) r.reply({7});
        held.clear();
    }
    void on_eos() { ev("H.eos:" + std::to_string(held.size())); }
};
struct Retrier {  // calls again from its reply handler while not ok
    int tries = 0;
    void on_x(fw::Context& ctx, const int& x) { ctx.call("svc", Svc::Request{x}); }
    void on_reply(fw::Context& ctx, const fw::Reply<Svc>& r) {
        ev("retry:" + std::string(fw::to_string(r.status())));
        if (!r.ok() && ++tries < 3) ctx.call("svc", r.request());
    }
    void on_eos() { ev("R.eos"); }
};
struct Never {  // drops every request: the caller gets abandoned
    void serve(const Svc::Request&, fw::Responder<Svc> res) { (void)res; }
};

// Restart during the stream
struct Flaky {
    void on_x(fw::Context& ctx, const int& x, int& y) {
        if (x == 3) ctx.report(fw::Health::error, "glitch");
        y = x;
    }
    void on_eos() { ev("Flaky.eos"); }
};

// Blocked data with an output: what it emits once its latest value comes must reach the downstream before its EOS
struct NeedsLOut {
    void on_x(const int& x, const int& l, int& y) { y = x + l; }
    void on_eos() { ev("NO.eos"); }
};
// The same for a reply, a request and a sync group that wait for a latest value
struct QuickProvider {
    void serve(const Svc::Request& q, fw::Responder<Svc> res) { res.reply({q.x}); }
};
struct LateReply {
    void on_x(fw::Context& ctx, const int& x) { ctx.call("svc", Svc::Request{x}); }
    void on_reply(const fw::Reply<Svc>& r, const int& l, int& y) { y = (r.ok() ? r.response().y : -1000) + l; }
    void on_eos() { ev("LateReply.eos"); }
};
struct GatedProvider {
    void serve(const Svc::Request& q, fw::Responder<Svc> res, const int& gate) { res.reply({q.x + gate}); }
    void on_eos() { ev("GatedProvider.eos"); }
};
struct LatePair {
    void on_pair(const int& a, const int& b, const int& k, int& out) { out = a + b + k; }
    void on_eos() { ev("LatePair.eos"); }
};
// Reports an error on 1; no second instance can be made, so its restart fails
std::atomic<int> once_made{0};
struct Once {
    Once() {
        if (once_made++ > 0) throw std::runtime_error("no second instance");
    }
    void on_x(fw::Context& ctx, const int& x, int& y) {
        if (x == 1) ctx.report(fw::Health::error, "glitch");
        y = x;
    }
    void on_eos() { ev("Once.eos"); }
};
// A provider like Once: after its failed restart the requests queued for it can never be answered
struct OnceProvider {
    OnceProvider() {
        if (once_made++ > 0) throw std::runtime_error("no second instance");
    }
    void serve(fw::Context& ctx, const Svc::Request& q, fw::Responder<Svc> res) {
        if (q.x == 1) ctx.report(fw::Health::error, "glitch");
        res.reply({q.x});
    }
    void on_eos() { ev("OnceProvider.eos"); }
};
// A resource held for a while; a provider that needs it; a caller that does not wait that long
struct EosMap {
    int n = 0;
};
std::atomic<bool> holding{false};
void after_hold(fw::DriverContext& ctx) {  // one item once Holder has the resource, then EOS
    while (!holding && ctx.ok()) std::this_thread::sleep_for(1ms);
    if (!ctx.ok()) return;
    ctx.emit("out", 1, fw::Time{1});
    ctx.eos();
}
void one(fw::DriverContext& ctx) {
    ctx.emit("out", 1, fw::Time{1});
    ctx.eos();
}
struct Holder {
    void on_x(const int&, fw::Write<EosMap> m) {
        holding = true;
        std::this_thread::sleep_for(200ms);
        ++m->n;
    }
    void on_eos() { ev("Holder.eos"); }
};
struct MapProvider {
    void serve(const Svc::Request& q, fw::Responder<Svc> res, fw::Write<EosMap> m) {
        ev("MapProvider.serve");
        res.reply({q.x + m->n});
    }
    void on_eos() { ev("MapProvider.eos"); }
};
struct Impatient {
    void on_x(fw::Context& ctx, const int& x) { ctx.call("svc", Svc::Request{x}); }
    void on_reply(const fw::Reply<Svc>& r) { ev("impatient:" + std::string(fw::to_string(r.status()))); }
    void on_eos() { ev("Impatient.eos"); }
};

}  // namespace

FW_REGISTER_TYPE(Svc::Request, "test/EosSvc_Request")
FW_REGISTER_TYPE(Svc::Response, "test/EosSvc_Response")
FW_REGISTER_DRIVER(five, OUTPUTS(("out", int)));
FW_REGISTER_DRIVER(three, OUTPUTS(("out", int)));
FW_REGISTER_DRIVER(late_drv, OUTPUTS(("out", int)));
FW_REGISTER_DRIVER(forever, OUTPUTS(("out", int)));
FW_REGISTER_DRIVER(stream, OUTPUTS(("out", int)));
FW_REGISTER_DRIVER(silent_end, OUTPUTS(("out", int)));
FW_REGISTER_DRIVER(bad_end, OUTPUTS(("out", int)));
FW_REGISTER_DRIVER(emit_after, OUTPUTS(("out", int)));
FW_REGISTER_ALGORITHM(relay, INPUTS(("x", int, trigger, QUEUE(32, drop_oldest))), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM_CLASS(Slow, INPUTS(("x", int, trigger, QUEUE(32, drop_oldest))), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM_CLASS(Counter, ON(("x", int, trigger, QUEUE(32, drop_oldest)), &Counter::on_x),
                            ON_EOS(&Counter::on_eos, EMITS("n")), OUTPUTS(("n", int)));
FW_REGISTER_ALGORITHM_CLASS(Mid, ON(("x", int, trigger, QUEUE(32, drop_oldest)), &Mid::on_x, EMITS("y")),
                            ON_EOS(&Mid::on_eos), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM(sink, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))));
FW_REGISTER_ALGORITHM(quiet, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))));
FW_REGISTER_ALGORITHM(sink2, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))));
FW_REGISTER_ALGORITHM_CLASS(Two, ON(("a", int, trigger, QUEUE(32, drop_oldest)), &Two::on_a),
                            ON(("b", int, trigger, QUEUE(32, drop_oldest)), &Two::on_b), ON_EOS(&Two::on_eos));
FW_REGISTER_ALGORITHM_CLASS(Ticker, ON(("x", int, trigger, QUEUE(32, drop_oldest)), &Ticker::on_x),
                            ON_PERIOD(5ms, &Ticker::on_tick), ON_EOS(&Ticker::on_eos));
FW_REGISTER_ALGORITHM_CLASS(OnlyPeriod, ON_PERIOD(5ms, &OnlyPeriod::on_tick), ON_EOS(&OnlyPeriod::on_eos));
FW_REGISTER_ALGORITHM_CLASS(OnlyLatest, INPUTS(("l", int, latest)), PERIOD(5ms), ON_EOS(&OnlyLatest::on_eos));
FW_REGISTER_ALGORITHM_CLASS(NeedsL, INPUTS(("l", int, latest)),
                            ON(("x", int, trigger, QUEUE(32, drop_oldest)), &NeedsL::on_x, USES("l")),
                            ON_EOS(&NeedsL::on_eos));
FW_REGISTER_ALGORITHM_CLASS(EosNeedsL, INPUTS(("l", int, latest)), ON(("x", int, trigger), &EosNeedsL::on_x),
                            ON_EOS(&EosNeedsL::on_eos, USES("l")));
FW_REGISTER_ALGORITHM_CLASS(EosThrows, ON(("x", int, trigger), &EosThrows::on_x), ON_EOS(&EosThrows::on_eos));
FW_REGISTER_ALGORITHM_CLASS(Fuse, ON(("imu", int, trigger, QUEUE(32, drop_oldest)), &Fuse::on_imu, EMITS("pose")),
                            ON(("corr", int, trigger, QUEUE(32, drop_oldest)), &Fuse::on_corr), ON_EOS(&Fuse::on_eos),
                            OUTPUTS(("pose", int)));
FW_REGISTER_ALGORITHM(correct, INPUTS(("pose", int, trigger, QUEUE(32, drop_oldest))), OUTPUTS(("corr", int)));
FW_REGISTER_ALGORITHM_CLASS(EosLoop, ON(("z", int, trigger), &EosLoop::on_z), ON_EOS(&EosLoop::on_eos, EMITS("y")),
                            OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM_CLASS(Caller, ON(("x", int, trigger, QUEUE(32, drop_oldest)), &Caller::on_x, USES("svc")),
                            CALLS(("svc", Svc, MAX_INFLIGHT(8), TIMEOUT(2s)), &Caller::on_reply, EMITS("y")),
                            ON_EOS(&Caller::on_eos), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM_CLASS(SlowProvider, SERVES(("svc", Svc), &SlowProvider::serve), ON_EOS(&SlowProvider::on_eos));
FW_REGISTER_ALGORITHM_CLASS(HoldProvider, SERVES(("svc", Svc), &HoldProvider::serve),
                            ON(("release", int, trigger), &HoldProvider::on_release), ON_EOS(&HoldProvider::on_eos));
FW_REGISTER_ALGORITHM_CLASS(Retrier, ON(("x", int, trigger, QUEUE(8, drop_oldest)), &Retrier::on_x, USES("svc")),
                            CALLS(("svc", Svc, MAX_INFLIGHT(8), TIMEOUT(30ms)), &Retrier::on_reply, USES("svc")),
                            ON_EOS(&Retrier::on_eos));
FW_REGISTER_ALGORITHM_CLASS(Never, SERVES(("svc", Svc), &Never::serve));
FW_REGISTER_ALGORITHM_CLASS(FlakyLast, ON(("x", int, trigger, QUEUE(32, drop_oldest)), &FlakyLast::on_x, EMITS("y")),
                            ON_EOS(&FlakyLast::on_eos), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM_CLASS(Flaky, ON(("x", int, trigger, QUEUE(32, drop_oldest)), &Flaky::on_x, EMITS("y")),
                            ON_EOS(&Flaky::on_eos), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM_CLASS(NeedsLOut, INPUTS(("l", int, latest)),
                            ON(("x", int, trigger, QUEUE(32, drop_oldest)), &NeedsLOut::on_x, USES("l"), EMITS("y")),
                            ON_EOS(&NeedsLOut::on_eos), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM_CLASS(Once, ON(("x", int, trigger, QUEUE(32, drop_oldest)), &Once::on_x, EMITS("y")),
                            ON_EOS(&Once::on_eos), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM_CLASS(QuickProvider, SERVES(("svc", Svc), &QuickProvider::serve));
FW_REGISTER_ALGORITHM_CLASS(LateReply, INPUTS(("l", int, latest)),
                            ON(("x", int, trigger, QUEUE(32, drop_oldest)), &LateReply::on_x, USES("svc")),
                            CALLS(("svc", Svc, MAX_INFLIGHT(8), TIMEOUT(2s)), &LateReply::on_reply, USES("l"),
                                  EMITS("y")),
                            ON_EOS(&LateReply::on_eos), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM_CLASS(GatedProvider, INPUTS(("gate", int, latest)),
                            SERVES(("svc", Svc), &GatedProvider::serve, USES("gate")), ON_EOS(&GatedProvider::on_eos));
FW_REGISTER_ALGORITHM_CLASS(LatePair, INPUTS(("k", int, latest)), OUTPUTS(("out", int)),
                            ON_SYNC((("a", int), ("b", int)), &LatePair::on_pair, USES("k"), EMITS("out")),
                            ON_EOS(&LatePair::on_eos));
FW_REGISTER_ALGORITHM_CLASS(OnceProvider, SERVES(("svc", Svc), &OnceProvider::serve), ON_EOS(&OnceProvider::on_eos));
FW_REGISTER_TYPE(EosMap, "test/EosMap")
FW_REGISTER_DRIVER(after_hold, OUTPUTS(("out", int)));
FW_REGISTER_DRIVER(one, OUTPUTS(("out", int)));
FW_REGISTER_ALGORITHM_CLASS(Holder, RESOURCES(("m", EosMap, write)),
                            ON(("x", int, trigger, QUEUE(32, drop_oldest)), &Holder::on_x, USES("m")),
                            ON_EOS(&Holder::on_eos));
FW_REGISTER_ALGORITHM_CLASS(MapProvider, RESOURCES(("m", EosMap, write)),
                            SERVES(("svc", Svc), &MapProvider::serve, USES("m")), ON_EOS(&MapProvider::on_eos));
FW_REGISTER_ALGORITHM_CLASS(Impatient, ON(("x", int, trigger, QUEUE(32, drop_oldest)), &Impatient::on_x, USES("svc")),
                            CALLS(("svc", Svc, MAX_INFLIGHT(8), TIMEOUT(40ms)), &Impatient::on_reply),
                            ON_EOS(&Impatient::on_eos));

namespace {

// Runs the graph until every block ended; returns the container's final stats
struct Run {
    Logs logs;
    std::atomic<int> done_calls{0};
    std::unique_ptr<fw::Container> c;
    explicit Run(const fw::GraphSpec& g) {
        fw::Container::Options o{nullptr, logs.sink()};
        o.eos_done = [this] { ++done_calls; };
        c = std::make_unique<fw::Container>(g, o);
    }
    bool start() { return c->configure() == fw::Result::ok && c->activate() == fw::Result::ok; }
    bool finish(std::chrono::milliseconds t = 5000ms) {
        return wait_until([&] { return c->eos_done(); }, t) && c->wait_idle(2s);
    }
};

// A chain that never ends (forever -> relay -> quiet) beside the part under test: the box stays busy, so EOS is
// evaluated after a partial end while other handlers keep finishing
void add_live_chain(fw::GraphSpec& g) {
    g.add("lv", "forever").add("lr", "relay").add("lq", "quiet");
    g.connect("lv.out", "lr.x").connect("lr.y", "lq.x");
}
bool seen(const std::string& e, std::chrono::milliseconds t = 5000ms) {
    return wait_until([&] { return count(e) > 0; }, t);
}

}  // namespace

// ---- in the box ----

TEST_CASE(chain_ends_in_order) {
    reset();
    fw::GraphSpec g;
    g.add("d", "five").add("m", "Mid").add("c", "Counter").add("s", "sink");
    g.connect("d.out", "m.x").connect("m.y", "c.x").connect("c.n", "s.x");
    Run r(g);
    CHECK(r.start());
    CHECK(r.finish());
    // Per output: M.y ends when M's data handler is done, so C may end before M's ON_EOS runs; what ON_EOS emits
    // (C.n) is always before its downstream's end
    CHECK(count("M.eos") == 1 && count("C.eos") == 1 && at("C.eos") > at("C:5") && at("S:5") > at("C.eos"));
    CHECK(r.done_calls == 1 && r.c->eos_done());
    CHECK(r.logs.has("box 'box': every block has ended (EOS)"));
    r.c->shutdown();
}

TEST_CASE(branch_and_two_triggers) {
    reset();
    fw::GraphSpec g;
    g.add("d1", "five").add("d2", "three").add("t", "Two").add("s", "sink").add("s2", "sink2");
    g.connect("d1.out", "t.a").connect("d2.out", "t.b").connect("d1.out", "s.x").connect("d2.out", "s2.x");
    Run r(g);
    CHECK(r.start());
    CHECK(r.finish());
    CHECK(count("Two.eos") == 1 && at("Two.eos") > at("B:12") && at("Two.eos") > at("A:5"));  // after both
    CHECK(at("S:5") >= 0 && at("T:12") >= 0);
    r.c->shutdown();
}

TEST_CASE(queued_data_is_processed_first) {
    reset();
    fw::GraphSpec g;
    g.add("d", "five").add("w", "Slow").add("c", "Counter");
    g.connect("d.out", "w.x").connect("w.y", "c.x");
    Run r(g);
    CHECK(r.start());
    CHECK(r.finish());
    CHECK(count("C.eos") == 1 && at("C.eos") > at("C:5"));
    r.c->shutdown();
}

TEST_CASE(period_stops_after_the_end) {
    reset();
    fw::GraphSpec g;
    g.add("d", "three").add("t", "Ticker").connect("d.out", "t.x");
    Run r(g);
    CHECK(r.start());
    CHECK(r.finish());
    CHECK(count("Ticker.eos") == 1);
    const int ticks = count("tick");
    std::this_thread::sleep_for(50ms);
    CHECK(count("tick") == ticks);  // no more ticks
    r.c->shutdown();
}

TEST_CASE(sources_rule_blocks) {
    // Blocks without upstream end once every source ended and the box is quiescent
    reset();
    fw::GraphSpec g;
    g.add("d", "five").add("s", "sink").add("p", "OnlyPeriod").add("l", "OnlyLatest");
    g.connect("d.out", "s.x").connect("d.out", "l.l");
    Run r(g);
    CHECK(r.start());
    CHECK(r.finish());
    CHECK(count("OnlyPeriod.eos") == 1 && count("OnlyLatest.eos") == 1);
    r.c->shutdown();
    // Without any source they never end (a heartbeat runs until stopped)
    reset();
    fw::GraphSpec h;
    h.add("p", "OnlyPeriod");
    Run r2(h);
    CHECK(r2.start());
    std::this_thread::sleep_for(100ms);
    CHECK(!r2.c->eos_done() && count("OnlyPeriod.eos") == 0);
    r2.c->shutdown();
}

TEST_CASE(latest_sources_do_not_count) {
    // A driver feeding only latest inputs never ends, and does not keep the box from ending
    reset();
    fw::GraphSpec g;
    g.add("d", "five").add("f", "forever").add("n", "NeedsL");
    g.connect("d.out", "n.x").connect("f.out", "n.l");
    Run r(g);
    CHECK(r.start());
    CHECK(r.finish());
    CHECK(count("N.eos") == 1);
    r.c->shutdown();
}

TEST_CASE(cycle_through_latest_and_the_fusion_feedback) {
    // pose -> correct -> corr goes back to Fuse's other handler (R1 allows it); per-output EOS ends it
    reset();
    fw::GraphSpec g;
    g.add("d", "five").add("f", "Fuse").add("k", "correct");
    g.connect("d.out", "f.imu").connect("f.pose", "k.pose").connect("k.corr", "f.corr");
    Run r(g);
    CHECK(r.c->validate().ok());
    CHECK(r.start());
    CHECK(r.finish());
    CHECK(count("Fuse.eos") == 1 && count("corr:50") == 1);
    r.c->shutdown();
}

TEST_CASE(blocked_data_waits_for_a_later_latest) {
    // N's items wait for l, which comes from a source that is still running: processed, not discarded
    reset();
    go_late = false;
    fw::GraphSpec g;
    g.add("d", "five").add("lt", "late_drv").add("n", "NeedsL");
    g.connect("d.out", "n.x").connect("lt.out", "n.l");
    Run r(g);
    CHECK(r.start());
    std::this_thread::sleep_for(50ms);
    CHECK(count("N.eos") == 0);  // waiting
    go_late = true;
    CHECK(r.finish());
    CHECK(count("N:5/100") == 1 && count("N.eos") == 1);
    r.c->shutdown();
}

TEST_CASE(blocked_data_whose_latest_never_comes) {
    // l's upstream ended without sending: the blocked items are discarded at once (warned), then ON_EOS
    reset();
    fw::GraphSpec g;
    g.add("d", "five").add("e", "silent_end").add("n", "NeedsL");
    g.connect("d.out", "n.x").connect("e.out", "n.l");
    Run r(g);
    CHECK(r.start());
    CHECK(r.finish());
    CHECK(count("N.eos") == 1);
    CHECK(r.logs.has("EOS: block 'n' discarded"));
    r.c->shutdown();
}

TEST_CASE(on_eos_without_its_latest_or_throwing) {
    reset();
    fw::GraphSpec g;
    g.add("d", "five").add("e", "EosNeedsL").add("t", "EosThrows").add("x", "silent_end");
    g.connect("d.out", "e.x").connect("x.out", "e.l").connect("d.out", "t.x");
    Run r(g);
    CHECK(r.start());
    CHECK(r.finish());  // both still end: downstream is not held up
    CHECK(count("E.eos:0") == 0);
    const auto s = r.c->stats();
    CHECK(health(s, "e") && health(s, "e")->health == fw::Health::error &&
          health(s, "e")->message == "ON_EOS not called: latest input 'l' has no value");
    CHECK(health(s, "t") && health(s, "t")->health == fw::Health::error &&
          health(s, "t")->message == "ON_EOS threw: disk full");
    r.c->shutdown();
}

// ---- calls ----

TEST_CASE(caller_waits_for_its_replies) {
    reset();
    fw::GraphSpec g;
    g.add("d", "five").add("c", "Caller").add("p", "SlowProvider").add("s", "sink");
    g.connect("d.out", "c.x").connect("c.svc", "p.svc").connect("c.y", "s.x");
    Run r(g);
    CHECK(r.start());
    CHECK(r.finish());
    CHECK(count("reply:ok") == 5 && at("Caller.eos") > 0);
    for (int k = 2; k <= 6; ++k) CHECK(at("S:" + std::to_string(k)) >= 0);  // the reply handler's outputs first
    int last_reply = -1;
    for (std::size_t i = 0; i < all().size(); ++i)
        if (all()[i] == "reply:ok") last_reply = static_cast<int>(i);
    CHECK(at("P.eos") > last_reply);  // the provider ends once every call was answered
    r.c->shutdown();
}

TEST_CASE(provider_answers_held_requests_first) {
    reset();
    go_late = false;
    fw::GraphSpec g;
    g.add("d", "five").add("c", "Caller").add("h", "HoldProvider").add("rel", "late_drv");
    g.connect("d.out", "c.x").connect("c.svc", "h.svc").connect("rel.out", "h.release");
    Run r(g);
    CHECK(r.start());
    std::this_thread::sleep_for(50ms);
    CHECK(count("Caller.eos") == 0);
    go_late = true;  // release: the provider answers
    CHECK(r.finish());
    int last_reply = -1;
    for (std::size_t i = 0; i < all().size(); ++i)
        if (all()[i] == "reply:ok") last_reply = static_cast<int>(i);
    if (count("reply:ok") != 5 || count("H.eos:0") != 1 || at("H.eos:0") < last_reply)
        for (const auto& e : all()) std::printf("    event: %s\n", e.c_str());
    // It held every request until released, answered them all, then ended (with nothing held)
    CHECK(count("reply:ok") == 5 && count("H.eos:0") == 1 && at("H.eos:0") > last_reply);
    r.c->shutdown();
}

TEST_CASE(timeouts_and_retries_end) {
    reset();
    fw::GraphSpec g;
    g.add("d", "five").add("r", "Retrier").add("p", "Never");
    g.connect("d.out", "r.x").connect("r.svc", "p.svc");
    Run r(g);
    CHECK(r.c->validate().ok());  // retrying from the reply handler is no R6 cycle
    CHECK(r.start());
    CHECK(r.finish());
    if (count("retry:abandoned") != 7 || count("R.eos") != 1)
        for (const auto& e : all()) std::printf("    event: %s\n", e.c_str());
    CHECK(count("R.eos") == 1 && count("retry:abandoned") == 7);  // five calls, two retries (one counter per instance)
    r.c->shutdown();
}

// ---- drivers that end badly ----

TEST_CASE(driver_errors_still_end_the_stream) {
    reset();
    fw::GraphSpec g;
    g.add("b", "bad_end").add("e", "emit_after").add("c", "Counter").add("s", "sink");
    g.connect("b.out", "c.x").connect("e.out", "s.x");
    Run r(g);
    CHECK(r.start());
    CHECK(r.finish());
    CHECK(count("C.eos") == 1);
    // e threw after its EOS: its health may follow the box's end
    CHECK(wait_until([&] {
        const auto st = r.c->stats();
        return health(st, "e") && health(st, "e")->health == fw::Health::error;
    }));
    const auto s = r.c->stats();
    CHECK(health(s, "b") && health(s, "b")->health == fw::Health::error);
    CHECK(health(s, "e") && health(s, "e")->health == fw::Health::error &&
          health(s, "e")->message.find("emitted after ctx.eos()") != std::string::npos);
    r.c->shutdown();
}

TEST_CASE(driver_restarts_then_ends) {
    reset();
    fw::GraphSpec g;
    g.add("b", "bad_end").add("c", "Counter");
    g.connect("b.out", "c.x");
    g.block("b").on_error = fw::OnError::restart;
    g.block("b").restart_backoff = 10ms;
    g.block("b").max_restarts = 2;
    Run r(g);
    CHECK(r.start());
    CHECK(r.finish());
    CHECK(count("C:1") == 3 && count("C.eos") == 1);  // three runs, then its data ended
    r.c->shutdown();
}

// ---- lifecycle ----

TEST_CASE(deactivate_is_not_an_end_and_a_second_round_runs) {
    reset();
    go_late = false;
    fw::GraphSpec g;
    g.add("d", "late_drv").add("c", "Counter");
    g.connect("d.out", "c.x");
    Run r(g);
    CHECK(r.start());
    std::this_thread::sleep_for(20ms);
    CHECK(r.c->deactivate() == fw::Result::ok);
    CHECK(count("C.eos") == 0 && !r.c->eos_done());  // stopping is not the end of the data
    go_late = true;
    CHECK(r.c->activate() == fw::Result::ok);
    CHECK(r.finish());
    CHECK(count("C:100") == 1 && count("C.eos") == 1);
    CHECK(r.c->deactivate() == fw::Result::ok);
    CHECK(r.c->activate() == fw::Result::ok);  // a second round from the start
    CHECK(r.finish());
    CHECK(count("C:100") == 2 && count("C.eos") == 2);
    r.c->shutdown();
}

TEST_CASE(restart_during_the_stream) {
    reset();
    fw::GraphSpec g;
    g.add("d", "five").add("f", "Flaky").add("c", "Counter");
    g.connect("d.out", "f.x").connect("f.y", "c.x");
    g.block("f").on_error = fw::OnError::restart;
    g.block("f").restart_backoff = 10ms;
    Run r(g);
    CHECK(r.start());
    CHECK(r.finish());
    CHECK(count("Flaky.eos") == 1 && count("C.eos") == 1 && count("C:5") == 1);
    CHECK(health(r.c->stats(), "f")->restarts == 1);
    r.c->shutdown();
}

TEST_CASE(stats_and_service_mode_stay_active) {
    reset();
    fw::GraphSpec g;
    g.add("d", "five").add("s", "sink");
    g.connect("d.out", "s.x");
    Run r(g);
    CHECK(r.start());
    CHECK(r.finish());
    CHECK(r.c->state() == fw::LifecycleState::active);  // mode: service
    r.c->shutdown();
}

// ---- a partial end while the box keeps running ----

TEST_CASE(partial_end_while_others_run) {
    // One chain ends; the live chain keeps the box from ending and keeps running
    reset();
    fw::GraphSpec g;
    g.add("d", "five").add("m", "Mid").add("c", "Counter").add("s", "sink");
    g.connect("d.out", "m.x").connect("m.y", "c.x").connect("c.n", "s.x");
    add_live_chain(g);
    Run r(g);
    CHECK(r.start());
    CHECK(seen("S:5"));  // C's ON_EOS emitted its count
    CHECK(count("M.eos") == 1 && count("C.eos") == 1 && at("C.eos") > at("C:5"));
    const int before = quiet_n;
    CHECK(wait_until([&] { return quiet_n > before + 5; }));
    CHECK(!r.c->eos_done());
    r.c->shutdown();
}

TEST_CASE(fusion_with_one_input_ended) {
    // a ends first; Two keeps taking b and ends only after b's source ended
    reset();
    stop_stream = false;
    fw::GraphSpec g;
    g.add("d", "five").add("st", "stream").add("t", "Two");
    g.connect("d.out", "t.a").connect("st.out", "t.b");
    add_live_chain(g);
    Run r(g);
    CHECK(r.start());
    CHECK(seen("A:5"));
    const auto b_count = [] {
        int n = 0;
        for (const auto& e : all()) n += e.rfind("B:", 0) == 0;
        return n;
    };
    const int b0 = b_count();
    CHECK(wait_until([&] { return b_count() > b0 + 5; }));
    CHECK(count("Two.eos") == 0);
    stop_stream = true;
    CHECK(seen("Two.eos"));
    int last_b = -1;
    const auto v = all();
    for (std::size_t i = 0; i < v.size(); ++i)
        if (v[i].rfind("B:", 0) == 0) last_b = static_cast<int>(i);
    CHECK(at("Two.eos") > last_b);
    CHECK(!r.c->eos_done());  // the live chain
    r.c->shutdown();
}

TEST_CASE(restart_on_the_last_item_still_ends) {
    // The restart finishes with nothing queued: no handler of the block runs after it, the block still ends
    for (bool live : {false, true}) {
        reset();
        fw::GraphSpec g;
        g.add("d", "five").add("f", "FlakyLast").add("c", "Counter");
        g.connect("d.out", "f.x").connect("f.y", "c.x");
        g.block("f").on_error = fw::OnError::restart;
        g.block("f").restart_backoff = 10ms;
        if (live) add_live_chain(g);
        Run r(g);
        CHECK(r.start());
        if (!seen("FlakyLast.eos")) {  // diagnostics
            std::printf("  live=%d:", live);
            for (const auto& e : all()) std::printf(" %s", e.c_str());
            std::printf("\n");
        }
        CHECK(count("FlakyLast.eos") == 1 && count("C.eos") == 1 && count("C:5") == 1);
        CHECK(wait_until([&] { return health(r.c->stats(), "f")->restarts == 1; }));
        if (!live) CHECK(r.finish());
        r.c->shutdown();
    }
}

TEST_CASE(calls_end_while_others_run) {
    reset();
    fw::GraphSpec g;
    g.add("d", "five").add("c", "Caller").add("p", "SlowProvider").add("s", "sink");
    g.connect("d.out", "c.x").connect("c.svc", "p.svc").connect("c.y", "s.x");
    add_live_chain(g);
    Run r(g);
    CHECK(r.start());
    CHECK(seen("P.eos"));
    CHECK(count("reply:ok") == 5 && count("Caller.eos") == 1);
    r.c->shutdown();
}

TEST_CASE(held_requests_end_while_others_run) {
    reset();
    go_late = false;
    fw::GraphSpec g;
    g.add("d", "five").add("c", "Caller").add("h", "HoldProvider").add("rel", "late_drv");
    g.connect("d.out", "c.x").connect("c.svc", "h.svc").connect("rel.out", "h.release");
    add_live_chain(g);
    Run r(g);
    CHECK(r.start());
    std::this_thread::sleep_for(50ms);
    CHECK(count("Caller.eos") == 0);
    go_late = true;
    CHECK(seen("H.eos:0") && seen("Caller.eos"));
    CHECK(count("reply:ok") == 5);
    r.c->shutdown();
}

TEST_CASE(blocked_latest_ends_while_others_run) {
    // N's items wait for l; l's source ends without sending: discarded, then ON_EOS, with the box still running
    reset();
    fw::GraphSpec g;
    g.add("d", "five").add("e", "silent_end").add("n", "NeedsL");
    g.connect("d.out", "n.x").connect("e.out", "n.l");
    add_live_chain(g);
    Run r(g);
    CHECK(r.start());
    CHECK(seen("N.eos"));
    CHECK(r.logs.has("EOS: block 'n' discarded"));
    r.c->shutdown();
}

// ---- ends that no finished handler brings about ----

TEST_CASE(blocked_data_reaches_downstream_before_its_end) {
    // N's items are blocked until l comes, x has ended meanwhile: what N emits then still comes before C's end
    reset();
    go_late = false;
    fw::GraphSpec g;
    g.add("d", "five").add("lt", "late_drv").add("n", "NeedsLOut").add("c", "Counter");
    g.connect("d.out", "n.x").connect("lt.out", "n.l").connect("n.y", "c.x");
    Run r(g);
    CHECK(r.start());
    std::this_thread::sleep_for(50ms);
    CHECK(count("NO.eos") == 0 && count("C.eos") == 0);  // waiting for l
    go_late = true;
    CHECK(r.finish());
    CHECK(count("C:101") == 1 && count("C:105") == 1 && count("C.eos") == 1 && at("C.eos") > at("C:105"));
    CHECK(count("NO.eos") == 1);
    if (fwtest::failures()) {  // diagnostics
        std::printf("  events:");
        for (const auto& e : all()) std::printf(" %s", e.c_str());
        std::printf("\n");
    }
    r.c->shutdown();
}

TEST_CASE(blocked_replies_requests_and_groups_reach_downstream) {
    // The same wait for a latest value, at a reply handler, at a provider and at a sync handler: the trigger data
    // has ended, and what is emitted once the value comes is still before the downstream's end
    struct Case {
        const char* what;
        const char* first;  // what the downstream gets first and last
        const char* last;
    };
    for (const Case& k :
         {Case{"reply", "C:101", "C:105"}, Case{"request", "C:101", "C:105"}, Case{"group", "C:102", "C:110"}}) {
        reset();
        go_late = false;
        const std::string what = k.what;
        fw::GraphSpec g;
        g.add("d", "five").add("lt", "late_drv").add("c", "Counter");
        if (what == "reply") {
            g.add("a", "LateReply").add("p", "QuickProvider");
            g.connect("d.out", "a.x").connect("a.svc", "p.svc").connect("lt.out", "a.l").connect("a.y", "c.x");
        } else if (what == "request") {
            g.add("a", "Caller").add("p", "GatedProvider");
            g.connect("d.out", "a.x").connect("a.svc", "p.svc").connect("lt.out", "p.gate").connect("a.y", "c.x");
        } else {
            g.add("d2", "five").add("a", "LatePair");
            g.connect("d.out", "a.a").connect("d2.out", "a.b").connect("lt.out", "a.k").connect("a.out", "c.x");
        }
        Run r(g);
        CHECK(r.start());
        std::this_thread::sleep_for(50ms);
        CHECK(count("C.eos") == 0);  // waiting for the latest value
        go_late = true;
        CHECK(r.finish());
        CHECK(count(k.first) == 1 && count(k.last) == 1 && count("C.eos") == 1 && at("C.eos") > at(k.last));
        if (fwtest::failures()) {  // diagnostics
            std::printf("  %s:", k.what);
            for (const auto& e : all()) std::printf(" %s", e.c_str());
            std::printf("\n");
        }
        r.c->shutdown();
    }
}

TEST_CASE(restart_given_up_with_data_queued_still_ends) {
    // The restart fails and max_restarts is reached: no instance is left for the queued items, and the block ends
    // without its ON_EOS; the box is not left waiting
    reset();
    once_made = 0;
    fw::GraphSpec g;
    g.add("d", "five").add("f", "Once").add("c", "Counter");
    g.connect("d.out", "f.x").connect("f.y", "c.x");
    g.block("f").on_error = fw::OnError::restart;
    g.block("f").restart_backoff = 10ms;
    g.block("f").max_restarts = 1;
    Run r(g);
    CHECK(r.start());
    CHECK(r.finish());
    CHECK(count("Once.eos") == 0 && count("C.eos") == 1);
    CHECK(r.logs.has("ON_EOS not called: the block has no instance"));
    r.c->shutdown();
}

TEST_CASE(provider_without_an_instance_gives_its_requests_back) {
    // As above for a provider: the requests queued for it are answered abandoned at once, not at the callers'
    // timeout (2 s here), and everything ends
    reset();
    once_made = 0;
    fw::GraphSpec g;
    g.add("d", "five").add("c", "Caller").add("p", "OnceProvider").add("s", "sink");
    g.connect("d.out", "c.x").connect("c.svc", "p.svc").connect("c.y", "s.x");
    g.block("p").on_error = fw::OnError::restart;
    g.block("p").restart_backoff = 10ms;
    g.block("p").max_restarts = 1;
    Run r(g);
    const auto t0 = std::chrono::steady_clock::now();
    CHECK(r.start());
    CHECK(r.finish());
    CHECK(std::chrono::steady_clock::now() - t0 < 1500ms);
    CHECK(count("reply:ok") == 1 && count("reply:abandoned") == 4 && count("Caller.eos") == 1 &&
          count("OnceProvider.eos") == 0);
    if (fwtest::failures()) {  // diagnostics
        std::printf("  events:");
        for (const auto& e : all()) std::printf(" %s", e.c_str());
        std::printf("\n");
    }
    r.c->shutdown();
}

TEST_CASE(expired_request_behind_a_resource_still_ends) {
    // The request waits in the provider's queue while the provider waits for a resource; the call times out. Once
    // the resource is free the provider finds only the expired request: nothing runs, and everything still ends
    reset();
    holding = false;
    fw::GraphSpec g;
    g.box("box").resources["m"].type = "test/EosMap";
    g.add("d", "one").add("h", "Holder").add("d2", "after_hold").add("i", "Impatient").add("p", "MapProvider");
    g.connect("d.out", "h.x").connect("m", "h.m").connect("m", "p.m");
    g.connect("d2.out", "i.x").connect("i.svc", "p.svc");
    Run r(g);
    CHECK(r.start());
    CHECK(r.finish());
    CHECK(count("impatient:timeout") == 1 && count("MapProvider.serve") == 0);
    CHECK(count("Impatient.eos") == 1 && count("MapProvider.eos") == 1 && count("Holder.eos") == 1);
    r.c->shutdown();
}

// ---- R6 ----

TEST_CASE(r6_wait_graph) {
    // ON_EOS emits y into B, whose output comes back as A's trigger: y waits for A's end, A for z, z for B, B for y
    fw::GraphSpec g;
    g.add("d", "five").add("a", "EosLoop").add("b", "relay");
    g.connect("a.y", "b.x").connect("b.y", "a.z");
    const auto report = fw::Container(g, {nullptr, {}}).validate();
    const auto& e = report.errors;
    for (const auto& d : report.diagnostics) {  // What it marks on the graph
        if (d.where.rule != "R6") continue;
        CHECK(d.where.blocks == (std::vector<std::string>{"a", "b"}));
        const std::vector<std::pair<std::string, std::string>> edges{{"a.y", "b.x"}, {"b.y", "a.z"}};
        CHECK(d.where.edges == edges);
    }
    bool found = false;
    for (const auto& s : e)
        if (s.find("R6: EOS could never complete: ") != std::string::npos && s.find("a (ends)") != std::string::npos)
            found = true;
    CHECK(found);
    // The same through latest: fine
    fw::internal::WaitGraph w;
    const auto x = w.add("x"), y = w.add("y"), z = w.add("z");
    w.waits[x].push_back(y);
    w.waits[y].push_back(z);
    CHECK(fw::internal::find_wait_cycle(w).empty());
    w.waits[z].push_back(x);
    CHECK(fw::internal::find_wait_cycle(w).size() == 3);
}

int main() { return fwtest::run_all(); }
