// Suite 1B: latency and stability of connections inside one box, on the box's
// worker pool, across graph shapes and load. Not a ctest (its numbers are the machine's); bench/run_bench.py runs it.
//
// A driver sends a probe (its send time on the monotonic clock) at a fixed rate (--rate, default 1000 Hz); the block
// at the end records how long it took to get there. Cases:
//
//   baseline           the same 10 hops as plain C++ function calls: the floor, no scheduling at all
//   chain_1/5/10       a chain of 1, 5 and 10 pass-through hops
//   fanout_4/8         one output into 4 and 8 inputs (every arrival counts)
//   sync2_exact, sync2_slop, sync4_exact, sync4_slop
//                      ON_SYNC over 2 and 4 inputs from one driver: SYNC_EXACT with equal stamps, and SYNC_SLOP(100 us)
//                      with the stamps 0..30 us apart; latency from the last input's send (approximate matching
//                      decides a group once a later item shows nothing closer can come: about one period more)
//   calls_inflight1/4  CALLS / SERVES round trip (a provider that answers at once), MAX_INFLIGHT 1 and 4, at 4x the
//                      rate so the limit is reached
//   resource_writer_pref, resource_versioned
//                      one writer (holds the resource 50 us) and three readers of one resource, each message to all
//                      four, on 4 workers; latency of the readers (writer_pref makes them wait for the writer;
//                      versioned lets them read the last published version)
//   workers_1, workers_4, workers_<2 x cores>
//                      4 chains of 3 hops of 20 us of work each, fed by one driver, on that many workers
//   backpressure_drop_oldest, backpressure_drop_newest
//                      a consumer that needs twice the time between messages, behind QUEUE(8, ...): the delivered
//                      messages' latency, the share lost, and that the box still stops in time (deactivate_ms)
//   rclcpp_chain_1/5/10, rclcpp_fanout_4/8, rclcpp_workers_1/4/<2 x cores>   (when built with fw_ros)
//                      the same graphs as rclcpp nodes in one process with use_intra_process_comms(true), in a
//                      MultiThreadedExecutor of as many threads as the fw case has workers (2 for chains, 4 for
//                      fan-out, n for workers_n): chains pass UniquePtr (moved, not copied), fan-out ConstSharedPtr
//                      (one message shared by every subscription), the source publishes from a thread of its own
//   rclcpp_chain_1/5/10_static, rclcpp_fanout_8_static
//                      the same in a StaticSingleThreadedExecutor, rclcpp's fastest executor in Humble: one thread,
//                      and the wait set is not built again each time. rclcpp's best case, not the same thread count
//
// Per case: e2e latency (p50 / p95 / p99 / p99.9 / max, HDR-style), inter-arrival jitter at the measured sink
// (|gap - period|), messages sent and received, the loss ratio, the process's CPU (cpu_ms_per_s, cpu_us_per_msg;
// for rclcpp this includes the DDS threads the process starts), and (for fw cases) the box's PortStats wait (runnable
// -> handler start, the scheduler's delay; mean / p95 / max) of the measured input. Queue depth is not observable from
// outside the box; the loss ratio and the scheduler delay stand for it.
//
//   bench_intrabox [--profile quick|standard] [--seconds S] [--rate HZ] [--cases name,...]
//
// quick: 3 s per case (about 1.5 min, 2.5 with the rclcpp cases); standard: 20 s per case (about 8 min, 13 with them).

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "bench_common.hpp"
#include "fw/fw.hpp"
#if defined(FW_BENCH_ROS)
#include <rclcpp/rclcpp.hpp>
#include <std_msgs/msg/int64.hpp>
#endif

namespace fb = fw::bench;
using namespace std::chrono_literals;

// What travels: when it was sent (monotonic ns) and its number
struct Probe {
    std::int64_t t = 0;
    std::uint64_t seq = 0;
};
FW_REGISTER_TYPE(Probe, "bench/Probe")

struct Echo {
    struct Request {
        Probe p;
    };
    struct Response {
        Probe p;
    };
};
FW_REGISTER_TYPE(Echo::Request, "bench/Echo_Request")
FW_REGISTER_TYPE(Echo::Response, "bench/Echo_Response")

namespace {

// ---- What the case measures ----

std::atomic<bool> measuring{false};
std::atomic<int> rate_hz{1000};
std::atomic<std::int64_t> slop_step_ns{0};  // sync sources: the stamps of output k are k * this apart
std::atomic<std::int64_t> consume_ns{0};    // backpressure consumers: how long each message takes

struct Recorder {
    std::mutex mu;
    fb::LatencyHistogram e2e, jitter;
    std::uint64_t sent = 0, received = 0, main_received = 0;
    std::int64_t last_main = 0;
    std::uint64_t calls_ok = 0, calls_failed = 0;
    void reset() {
        std::lock_guard<std::mutex> lk(mu);
        e2e.reset();
        jitter.reset();
        sent = received = main_received = calls_ok = calls_failed = 0;
        last_main = 0;
    }
    void arrive(std::int64_t sent_ns, bool main) {
        const std::int64_t now = fb::mono_ns();
        if (!measuring.load(std::memory_order_relaxed)) return;
        std::lock_guard<std::mutex> lk(mu);
        e2e.record(now - sent_ns);
        ++received;
        if (main) {
            ++main_received;
            if (last_main) {
                const std::int64_t period = 1'000'000'000 / std::max(1, rate_hz.load());
                jitter.record(std::llabs((now - last_main) - period));
            }
            last_main = now;
        }
    }
};
Recorder rec;

void spin_wall(std::int64_t ns) {
    const std::int64_t end = fb::mono_ns() + ns;
    while (fb::mono_ns() < end) {}
}

// ---- Blocks ----

// The source: one probe per period, on "out"
void src(fw::DriverContext& ctx) {
    fb::name_thread("bench:src");
    std::uint64_t seq = 0;
    while (ctx.sleep_period(std::chrono::nanoseconds(1'000'000'000 / std::max(1, rate_hz.load())))) {
        ++seq;
        if (measuring.load(std::memory_order_relaxed)) {
            std::lock_guard<std::mutex> lk(rec.mu);
            ++rec.sent;
        }
        ctx.emit("out", Probe{fb::mono_ns(), seq}, fw::Time{std::int64_t(seq) * 1'000'000});
    }
}
// The sync source: the same probe on 4 outputs, stamps k * slop_step apart
void sync_src(fw::DriverContext& ctx) {
    std::uint64_t seq = 0;
    while (ctx.sleep_period(std::chrono::nanoseconds(1'000'000'000 / std::max(1, rate_hz.load())))) {
        ++seq;
        if (measuring.load(std::memory_order_relaxed)) {
            std::lock_guard<std::mutex> lk(rec.mu);
            ++rec.sent;
        }
        const std::int64_t base = std::int64_t(seq) * 1'000'000, step = slop_step_ns.load();
        const char* outs[] = {"o0", "o1", "o2", "o3"};
        for (int k = 0; k < 4; ++k) ctx.emit(outs[k], Probe{fb::mono_ns(), seq}, fw::Time{base + k * step});
    }
}

void hop(const Probe& x, Probe& y) { y = x; }
void work_hop(const Probe& x, Probe& y) {
    fb::burn_cpu(20'000);
    y = x;
}
void sink_main(const Probe& x) { rec.arrive(x.t, true); }
void sink(const Probe& x) { rec.arrive(x.t, false); }

// One class per registration (the options differ), the same code
template <int K>
struct Sync2T {
    void on(fw::Msg<Probe> a, fw::Msg<Probe> b) { rec.arrive(std::max(a->t, b->t), true); }
};
template <int K>
struct Sync4T {
    void on(fw::Msg<Probe> a, fw::Msg<Probe> b, fw::Msg<Probe> c, fw::Msg<Probe> d) {
        rec.arrive(std::max(std::max(a->t, b->t), std::max(c->t, d->t)), true);
    }
};
using Sync2 = Sync2T<0>;
using Sync2Slop = Sync2T<1>;
using Sync4 = Sync4T<0>;
using Sync4Slop = Sync4T<1>;

template <int K>
struct CallerT {
    void on_x(fw::Context& ctx, const Probe& p) { ctx.call("echo", Echo::Request{p}); }
    void on_reply(const fw::Reply<Echo>& r) {
        if (r.ok()) {
            rec.arrive(r.response().p.t, true);
            std::lock_guard<std::mutex> lk(rec.mu);
            if (measuring) ++rec.calls_ok;
        } else {
            std::lock_guard<std::mutex> lk(rec.mu);
            if (measuring) ++rec.calls_failed;
        }
    }
};
using Caller1 = CallerT<1>;
using Caller4 = CallerT<4>;
struct EchoProvider {
    void serve(const Echo::Request& req, fw::Responder<Echo> res) { res.reply({req.p}); }
};

struct Grid {
    std::uint64_t writes = 0;
};
using Tiles = fw::TiledMap<int, std::array<int, 4>>;
struct VGrid {
    std::uint64_t writes = 0;
    Tiles tiles;
};
void grid_w(const Probe& p, fw::Write<Grid> g) {
    spin_wall(50'000);
    ++g->writes;
    (void)p;
}
void grid_r(const Probe& p, fw::Read<Grid> g) {
    (void)g->writes;
    rec.arrive(p.t, false);
}
void vgrid_w(const Probe& p, fw::Write<VGrid> g) {
    spin_wall(50'000);
    g->tiles.edit(int(p.seq % 64))[0] = int(p.seq);
    ++g->writes;
}
void vgrid_r(const Probe& p, fw::Read<VGrid> g) {
    (void)g->writes;
    rec.arrive(p.t, false);
}

void consume_oldest(const Probe& p) {
    spin_wall(consume_ns.load());
    rec.arrive(p.t, true);
}
void consume_newest(const Probe& p) {
    spin_wall(consume_ns.load());
    rec.arrive(p.t, true);
}

}  // namespace

FW_REGISTER_TYPE(Grid, "bench/Grid")
FW_REGISTER_TYPE(VGrid, "bench/VGrid")
FW_COW_TYPE(VGrid, writes, tiles);
FW_REGISTER_DRIVER(src, OUTPUTS(("out", Probe)));
FW_REGISTER_DRIVER(sync_src, OUTPUTS(("o0", Probe), ("o1", Probe), ("o2", Probe), ("o3", Probe)));
FW_REGISTER_ALGORITHM(hop, INPUTS(("x", Probe, trigger, QUEUE(64, drop_oldest))), OUTPUTS(("y", Probe)));
FW_REGISTER_ALGORITHM(work_hop, INPUTS(("x", Probe, trigger, QUEUE(64, drop_oldest))), OUTPUTS(("y", Probe)));
FW_REGISTER_ALGORITHM(sink_main, INPUTS(("x", Probe, trigger, QUEUE(64, drop_oldest))));
FW_REGISTER_ALGORITHM(sink, INPUTS(("x", Probe, trigger, QUEUE(64, drop_oldest))));
FW_REGISTER_ALGORITHM_CLASS(Sync2, ON_SYNC((("a", Probe), ("b", Probe)), &Sync2::on), OPTIONS(SYNC_EXACT));
FW_REGISTER_ALGORITHM_CLASS(Sync2Slop, ON_SYNC((("a", Probe), ("b", Probe)), &Sync2Slop::on),
                            OPTIONS(SYNC_SLOP(std::chrono::microseconds(100))));
FW_REGISTER_ALGORITHM_CLASS(Sync4, ON_SYNC((("a", Probe), ("b", Probe), ("c", Probe), ("d", Probe)), &Sync4::on),
                            OPTIONS(SYNC_EXACT));
FW_REGISTER_ALGORITHM_CLASS(Sync4Slop,
                            ON_SYNC((("a", Probe), ("b", Probe), ("c", Probe), ("d", Probe)), &Sync4Slop::on),
                            OPTIONS(SYNC_SLOP(std::chrono::microseconds(100))));
FW_REGISTER_ALGORITHM_CLASS(Caller1, ON(("x", Probe, trigger, QUEUE(64, drop_oldest)), &Caller1::on_x, USES("echo")),
                            CALLS(("echo", Echo, MAX_INFLIGHT(1), TIMEOUT(1s)), &Caller1::on_reply));
FW_REGISTER_ALGORITHM_CLASS(Caller4, ON(("x", Probe, trigger, QUEUE(64, drop_oldest)), &Caller4::on_x, USES("echo")),
                            CALLS(("echo", Echo, MAX_INFLIGHT(4), TIMEOUT(1s)), &Caller4::on_reply));
FW_REGISTER_ALGORITHM_CLASS(EchoProvider, SERVES(("echo", Echo), &EchoProvider::serve));
FW_REGISTER_ALGORITHM(grid_w, INPUTS(("x", Probe, trigger, QUEUE(64, drop_oldest))), RESOURCES(("g", Grid, write)));
FW_REGISTER_ALGORITHM(grid_r, INPUTS(("x", Probe, trigger, QUEUE(64, drop_oldest))), RESOURCES(("g", Grid, read)));
FW_REGISTER_ALGORITHM(vgrid_w, INPUTS(("x", Probe, trigger, QUEUE(64, drop_oldest))), RESOURCES(("g", VGrid, write)));
FW_REGISTER_ALGORITHM(vgrid_r, INPUTS(("x", Probe, trigger, QUEUE(64, drop_oldest))), RESOURCES(("g", VGrid, read)));
FW_REGISTER_ALGORITHM(consume_oldest, INPUTS(("x", Probe, trigger, QUEUE(8, drop_oldest))));
FW_REGISTER_ALGORITHM(consume_newest, INPUTS(("x", Probe, trigger, QUEUE(8, drop_newest))));

namespace {

// ---- Cases ----

struct Case {
    std::string name;
    fw::GraphSpec graph;
    std::string measured;  // block.port whose PortStats wait is reported
    int rate = 0;          // 0: --rate
    std::int64_t slop_step = 0;
    std::int64_t consume = 0;  // backpressure: ns per message (0: 2 periods)
    bool fan = false;          // loss: received / (sent * fanout)
    int fanout = 1;
};

std::string chain_name(int i) { return "h" + std::to_string(i); }

Case chain(int hops) {
    Case c;
    c.name = "chain_" + std::to_string(hops);
    auto& g = c.graph;
    g.box("box").workers = 2;
    g.add("src", "src");
    std::string prev = "src.out";
    for (int i = 0; i < hops; ++i) {
        g.add(chain_name(i), "hop").connect(prev, chain_name(i) + ".x");
        prev = chain_name(i) + ".y";
    }
    g.add("sink", "sink_main").connect(prev, "sink.x");
    c.measured = "sink.x";
    return c;
}

Case fanout(int n) {
    Case c;
    c.name = "fanout_" + std::to_string(n);
    auto& g = c.graph;
    g.box("box").workers = 4;
    g.add("src", "src");
    for (int i = 0; i < n; ++i) {
        const std::string s = "s" + std::to_string(i);
        g.add(s, i == 0 ? "sink_main" : "sink").connect("src.out", s + ".x");
    }
    c.measured = "s0.x";
    c.fan = true;
    c.fanout = n;
    return c;
}

Case sync(int n, bool slop) {
    Case c;
    c.name = "sync" + std::to_string(n) + (slop ? "_slop" : "_exact");
    auto& g = c.graph;
    g.box("box").workers = 2;
    g.add("src", "sync_src");
    const char* type = n == 2 ? (slop ? "Sync2Slop" : "Sync2") : (slop ? "Sync4Slop" : "Sync4");
    g.add("sync", type);
    const char* ports[] = {"a", "b", "c", "d"};
    for (int k = 0; k < n; ++k) g.connect("src.o" + std::to_string(k), std::string("sync.") + ports[k]);
    c.measured = "sync.a";
    c.slop_step = slop ? 10'000 : 0;
    return c;
}

Case calls(int inflight, int rate) {
    Case c;
    c.name = "calls_inflight" + std::to_string(inflight);
    auto& g = c.graph;
    g.box("box").workers = 2;
    g.add("src", "src").add("caller", inflight == 1 ? "Caller1" : "Caller4").add("echo", "EchoProvider");
    g.connect("src.out", "caller.x").connect("caller.echo", "echo.echo");
    c.measured = "caller.x";
    c.rate = rate;
    return c;
}

Case resource(bool versioned) {
    Case c;
    c.name = versioned ? "resource_versioned" : "resource_writer_pref";
    auto& g = c.graph;
    auto& box = g.box("box");
    box.workers = 4;
    box.resources["g"].type = versioned ? "bench/VGrid" : "bench/Grid";
    box.resources["g"].versioned = versioned;
    g.add("src", "src").add("w", versioned ? "vgrid_w" : "grid_w");
    g.connect("src.out", "w.x").connect("g", "w.g");
    for (int i = 0; i < 3; ++i) {
        const std::string r = "r" + std::to_string(i);
        g.add(r, versioned ? "vgrid_r" : "grid_r").connect("src.out", r + ".x").connect("g", r + ".g");
    }
    c.measured = "r0.x";
    c.fan = true;
    c.fanout = 3;
    return c;
}

Case workers(std::size_t n) {
    Case c;
    c.name = "workers_" + std::to_string(n);
    auto& g = c.graph;
    g.box("box").workers = n;
    g.add("src", "src");
    for (int k = 0; k < 4; ++k) {
        std::string prev = "src.out";
        for (int i = 0; i < 3; ++i) {
            const std::string h = "c" + std::to_string(k) + "h" + std::to_string(i);
            g.add(h, "work_hop").connect(prev, h + ".x");
            prev = h + ".y";
        }
        const std::string s = "s" + std::to_string(k);
        g.add(s, k == 0 ? "sink_main" : "sink").connect(prev, s + ".x");
    }
    c.measured = "s0.x";
    c.fan = true;
    c.fanout = 4;
    return c;
}

Case backpressure(bool oldest) {
    Case c;
    c.name = oldest ? "backpressure_drop_oldest" : "backpressure_drop_newest";
    auto& g = c.graph;
    g.box("box").workers = 2;
    g.add("src", "src").add("c", oldest ? "consume_oldest" : "consume_newest").connect("src.out", "c.x");
    c.measured = "c.x";
    return c;
}

std::string latency_json(const fw::LatencyStats& l) {
    return fb::Json::Object()
        .add("count", l.count)
        .add("mean_ns", std::int64_t(l.mean.count()))
        .add("p95_ns", std::int64_t(l.p95.count()))
        .add("max_ns", std::int64_t(l.max.count()))
        .str();
}

const fw::PortStats* port_of(const fw::BoxStats& s, const std::string& block_port) {
    const auto dot = block_port.find('.');
    for (const auto& p : s.ports)
        if (p.block == block_port.substr(0, dot) && p.port == block_port.substr(dot + 1)) return &p;
    return nullptr;
}

std::string run_case(Case& c, double seconds, int default_rate, std::string& error) {
    const int rate = c.rate ? c.rate : default_rate;
    rate_hz = rate;
    slop_step_ns = c.slop_step;
    consume_ns = c.consume ? c.consume : 2 * (1'000'000'000 / rate);
    rec.reset();
    fw::Container box(c.graph, {nullptr, {}});
    if (const auto v = box.validate(); !v.ok()) {
        error = "the graph does not validate";
        for (const auto& e : v.errors) error += "; " + e;
        return {};
    }
    if (box.configure() != fw::Result::ok || box.activate() != fw::Result::ok) {
        error = "configure / activate failed";
        box.shutdown();
        return {};
    }
    std::this_thread::sleep_for(300ms);
    rec.reset();
    const auto ru0 = fb::probe_rusage();
    const std::int64_t wall0 = fb::mono_ns();
    measuring = true;
    std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
    measuring = false;
    const std::int64_t wall_ns = fb::mono_ns() - wall0;
    const auto ru = fb::probe_rusage() - ru0;
    const std::int64_t cpu_ns = ru.user_ns + ru.system_ns;
    const fw::BoxStats st = box.stats();
    const std::int64_t t0 = fb::mono_ns();
    box.deactivate();
    const std::int64_t deactivate_ns = fb::mono_ns() - t0;
    box.shutdown();
    std::lock_guard<std::mutex> lk(rec.mu);
    const double expected = double(rec.sent) * c.fanout;
    const double loss = expected > 0 ? std::max(0.0, 1.0 - double(rec.received) / expected) : 0.0;
    fb::Json::Object m;
    m.add("rate_hz", rate)
        .add("seconds", seconds)
        .raw("e2e", rec.e2e.json())
        .raw("inter_arrival_jitter", rec.jitter.json())
        .add("sent", rec.sent)
        .add("received", rec.received)
        .add("fanout", c.fanout)
        .add("loss_ratio", loss)
        .add("cpu_ms_per_s", wall_ns > 0 ? double(cpu_ns) / 1e6 / (double(wall_ns) / 1e9) : 0.0)
        .add("cpu_us_per_msg", rec.received > 0 ? double(cpu_ns) / 1e3 / double(rec.received) : 0.0)
        .add("deactivate_ms", double(deactivate_ns) / 1e6);
    if (rec.calls_ok || rec.calls_failed) m.add("calls_ok", rec.calls_ok).add("calls_failed", rec.calls_failed);
    for (const auto& cs : st.calls)
        m.raw("fw_calls", fb::Json::Object()
                              .add("sent", cs.sent)
                              .add("ok", cs.ok)
                              .add("busy", cs.busy)
                              .add("timeouts", cs.timeouts)
                              .str());
    if (const auto* p = port_of(st, c.measured))
        m.raw("fw_port", fb::Json::Object()
                             .add("port", c.measured)
                             .add("received", p->received)
                             .add("dropped", p->dropped)
                             .raw("wait", latency_json(p->wait))
                             .str());
    if (rec.received == 0) error = "nothing arrived";
    return m.str();
}

// The floor: the same 10 hops as function calls, at the same rate
std::string baseline(double seconds, int rate) {
    fb::LatencyHistogram e2e;
    const std::int64_t period = 1'000'000'000 / rate;
    std::int64_t next = fb::mono_ns() + period;
    const auto n = static_cast<std::uint64_t>(seconds * rate);
    for (std::uint64_t i = 0; i < n; ++i) {
        fb::sleep_until_ns(next);
        next += period;
        Probe p{fb::mono_ns(), i}, q;
        for (int h = 0; h < 10; ++h) {
            hop(p, q);
            p = q;
        }
        volatile std::int64_t sink_t = p.t;
        e2e.record(fb::mono_ns() - sink_t);
    }
    return fb::Json::Object().add("rate_hz", rate).add("hops", 10).raw("e2e", e2e.json()).str();
}

#if defined(FW_BENCH_ROS)
struct RclcppCase {
    enum class Kind { chain, fanout, workers };
    std::string name;
    Kind kind = Kind::chain;
    int param = 1;  // hops for chain, sinks for fanout, threads for workers
    std::size_t threads = 2;
    int fanout = 1;
    bool static_executor = false;  // StaticSingleThreadedExecutor instead of a MultiThreadedExecutor of `threads`
};

// The same graphs with rclcpp nodes in one process, use_intra_process_comms(true) (see the header)
std::string run_rclcpp_case(const RclcppCase& c, double seconds, int rate, std::string& error) {
    using Msg = std_msgs::msg::Int64;
    rate_hz = rate;
    rec.reset();

    const rclcpp::NodeOptions opts = rclcpp::NodeOptions().use_intra_process_comms(true);
    const rclcpp::QoS qos(64);
    const std::string pfx = "/bench_ip_" + c.name + "/";

    std::vector<rclcpp::Node::SharedPtr> nodes;
    std::vector<rclcpp::Publisher<Msg>::SharedPtr> pubs;
    std::vector<rclcpp::Subscription<Msg>::SharedPtr> subs;

    auto src_node = std::make_shared<rclcpp::Node>("src_" + c.name, opts);
    nodes.push_back(src_node);
    auto src_pub = src_node->create_publisher<Msg>(pfx + "src", qos);
    pubs.push_back(src_pub);

    if (c.kind == RclcppCase::Kind::chain) {
        std::string prev = pfx + "src";
        for (int i = 0; i < c.param; ++i) {
            auto n = std::make_shared<rclcpp::Node>("h" + std::to_string(i) + "_" + c.name, opts);
            const std::string next = pfx + "h" + std::to_string(i);
            auto p = n->create_publisher<Msg>(next, qos);
            auto s = n->create_subscription<Msg>(prev, qos, [p](Msg::UniquePtr msg) { p->publish(std::move(msg)); });
            nodes.push_back(n);
            pubs.push_back(p);
            subs.push_back(s);
            prev = next;
        }
        auto sink_node = std::make_shared<rclcpp::Node>("sink_" + c.name, opts);
        auto sink_sub = sink_node->create_subscription<Msg>(prev, qos,
                                                            [](Msg::UniquePtr msg) { rec.arrive(msg->data, true); });
        nodes.push_back(sink_node);
        subs.push_back(sink_sub);
    } else if (c.kind == RclcppCase::Kind::fanout) {
        for (int i = 0; i < c.param; ++i) {
            auto n = std::make_shared<rclcpp::Node>("s" + std::to_string(i) + "_" + c.name, opts);
            const bool is_main = (i == 0);
            auto s = n->create_subscription<Msg>(
                pfx + "src", qos, [is_main](Msg::ConstSharedPtr msg) { rec.arrive(msg->data, is_main); });
            nodes.push_back(n);
            subs.push_back(s);
        }
    } else {
        // 4 parallel chains of 3 hops with 20 us work each, fed by src
        for (int k = 0; k < 4; ++k) {
            std::string prev = pfx + "src";
            for (int i = 0; i < 3; ++i) {
                auto n = std::make_shared<rclcpp::Node>(
                    "c" + std::to_string(k) + "h" + std::to_string(i) + "_" + c.name, opts);
                const std::string next = pfx + "c" + std::to_string(k) + "h" + std::to_string(i);
                auto p = n->create_publisher<Msg>(next, qos);
                if (i == 0) {
                    // Fanout from src: ConstSharedPtr avoids N-1 copies at src, then allocate once per branch
                    auto s = n->create_subscription<Msg>(prev, qos, [p](Msg::ConstSharedPtr msg) {
                        fb::burn_cpu(20'000);
                        auto out = std::make_unique<Msg>();
                        out->data = msg->data;
                        p->publish(std::move(out));
                    });
                    subs.push_back(s);
                } else {
                    auto s = n->create_subscription<Msg>(prev, qos, [p](Msg::UniquePtr msg) {
                        fb::burn_cpu(20'000);
                        p->publish(std::move(msg));
                    });
                    subs.push_back(s);
                }
                nodes.push_back(n);
                pubs.push_back(p);
                prev = next;
            }
            auto sn = std::make_shared<rclcpp::Node>("s" + std::to_string(k) + "_" + c.name, opts);
            const bool is_main = (k == 0);
            auto ss = sn->create_subscription<Msg>(prev, qos,
                                                   [is_main](Msg::UniquePtr msg) { rec.arrive(msg->data, is_main); });
            nodes.push_back(sn);
            subs.push_back(ss);
        }
    }

    std::unique_ptr<rclcpp::Executor> exec;
    if (c.static_executor) exec = std::make_unique<rclcpp::executors::StaticSingleThreadedExecutor>();
    else exec = std::make_unique<rclcpp::executors::MultiThreadedExecutor>(rclcpp::ExecutorOptions(), c.threads);
    for (const auto& n : nodes) exec->add_node(n);
    std::thread spin_thread([&] { exec->spin(); });

    std::atomic<bool> stop_src{false};
    std::thread src_thread([&] {
        fb::name_thread("bench:rclcpp_src");
        const std::int64_t period = 1'000'000'000 / std::max(1, rate);
        std::int64_t next = fb::mono_ns() + period;
        while (!stop_src.load(std::memory_order_relaxed)) {
            fb::sleep_until_ns(next);
            next += period;
            if (next < fb::mono_ns()) next = fb::mono_ns() + period;
            if (stop_src.load(std::memory_order_relaxed)) break;
            if (measuring.load(std::memory_order_relaxed)) {
                std::lock_guard<std::mutex> lk(rec.mu);
                ++rec.sent;
            }
            auto msg = std::make_unique<Msg>();
            msg->data = fb::mono_ns();
            src_pub->publish(std::move(msg));
        }
    });

    std::this_thread::sleep_for(300ms);
    rec.reset();
    const auto ru0 = fb::probe_rusage();
    const std::int64_t wall0 = fb::mono_ns();
    measuring = true;
    std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
    measuring = false;
    const std::int64_t wall_ns = fb::mono_ns() - wall0;
    const auto ru = fb::probe_rusage() - ru0;
    const std::int64_t cpu_ns = ru.user_ns + ru.system_ns;

    // no deactivate_ms: stopping an executor is not what deactivating a box is
    stop_src.store(true, std::memory_order_relaxed);
    src_thread.join();
    exec->cancel();
    spin_thread.join();

    std::lock_guard<std::mutex> lk(rec.mu);
    const double expected = double(rec.sent) * c.fanout;
    const double loss = expected > 0 ? std::max(0.0, 1.0 - double(rec.received) / expected) : 0.0;
    fb::Json::Object m;
    m.add("rate_hz", rate)
        .add("seconds", seconds)
        .raw("e2e", rec.e2e.json())
        .raw("inter_arrival_jitter", rec.jitter.json())
        .add("sent", rec.sent)
        .add("received", rec.received)
        .add("fanout", c.fanout)
        .add("loss_ratio", loss)
        .add("cpu_ms_per_s", wall_ns > 0 ? double(cpu_ns) / 1e6 / (double(wall_ns) / 1e9) : 0.0)
        .add("cpu_us_per_msg", rec.received > 0 ? double(cpu_ns) / 1e3 / double(rec.received) : 0.0)
        .add("executor", c.static_executor ? "StaticSingleThreaded" : "MultiThreaded x" + std::to_string(c.threads));
    if (rec.received == 0) error = "nothing arrived";
    return m.str();
}
#endif

std::vector<std::string> split(const std::string& s) {
    std::vector<std::string> out;
    std::stringstream in(s);
    for (std::string x; std::getline(in, x, ',');)
        if (!x.empty()) out.push_back(x);
    return out;
}

}  // namespace

int main(int argc, char** argv) {
    double seconds = 3;
    int rate = 1000;
    std::vector<std::string> only;
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::string a = argv[i];
        const char* v = argv[i + 1];
        if (a == "--profile") seconds = !std::strcmp(v, "standard") ? 20 : 3;
        else if (a == "--seconds") seconds = std::atof(v);
        else if (a == "--rate") rate = std::max(1, std::atoi(v));
        else if (a == "--cases") only = split(v);
        else {
            std::fprintf(stderr, "bench_intrabox: unknown option %s\n", a.c_str());
            return 2;
        }
    }
    if (argc % 2 == 0) {
        std::fprintf(stderr, "bench_intrabox: %s needs a value\n", argv[argc - 1]);
        return 2;
    }
    fb::name_thread("bench:main");
    fb::Report rep("bench_intrabox");
    if (!fb::release_build()) rep.note("not a Release build: numbers are not comparable");
    const unsigned cores = std::max(1u, std::thread::hardware_concurrency());
    std::vector<Case> cases;
    for (int h : {1, 5, 10}) cases.push_back(chain(h));
    for (int n : {4, 8}) cases.push_back(fanout(n));
    for (int n : {2, 4})
        for (bool slop : {false, true}) cases.push_back(sync(n, slop));
    for (int k : {1, 4}) cases.push_back(calls(k, rate * 4));
    for (bool v : {false, true}) cases.push_back(resource(v));
    for (std::size_t w : {std::size_t(1), std::size_t(4), std::size_t(2 * cores)}) cases.push_back(workers(w));
    for (bool o : {true, false}) cases.push_back(backpressure(o));
    auto wanted = [&](const std::string& n) {
        return only.empty() || std::find(only.begin(), only.end(), n) != only.end();
    };
    int failed = 0;
    if (wanted("baseline")) {
        const std::string m = baseline(seconds, rate);
        rep.add_case("baseline", m, "intrabox");
        std::printf("%-26s (plain function calls, 10 hops) see BENCH_JSON\n", "baseline");
    }
    for (auto& c : cases) {
        if (!wanted(c.name)) continue;
        std::string error;
        const std::string m = run_case(c, seconds, rate, error);
        if (m.empty()) {
            ++failed;
            std::printf("%-26s FAILED: %s\n", c.name.c_str(), error.c_str());
            rep.skip_case(c.name, "failed: " + error, "intrabox");
            continue;
        }
        if (!error.empty()) {
            ++failed;
            rep.note(c.name + ": " + error);
        }
        std::printf("%-26s e2e %s\n", c.name.c_str(), rec.e2e.line().c_str());
        rep.add_case(c.name, m, "intrabox");
    }
#if defined(FW_BENCH_ROS)
    using K = RclcppCase::Kind;
    std::vector<RclcppCase> rclcpp_cases;
    for (int h : {1, 5, 10}) rclcpp_cases.push_back({"rclcpp_chain_" + std::to_string(h), K::chain, h, 2, 1});
    for (int n : {4, 8}) rclcpp_cases.push_back({"rclcpp_fanout_" + std::to_string(n), K::fanout, n, 4, n});
    for (std::size_t w : {std::size_t(1), std::size_t(4), std::size_t(2 * cores)})
        rclcpp_cases.push_back({"rclcpp_workers_" + std::to_string(w), K::workers, int(w), w, 4});
    for (int h : {1, 5, 10})
        rclcpp_cases.push_back({"rclcpp_chain_" + std::to_string(h) + "_static", K::chain, h, 1, 1, true});
    rclcpp_cases.push_back({"rclcpp_fanout_8_static", K::fanout, 8, 1, 8, true});
    bool rclcpp_inited = false;
    for (const auto& c : rclcpp_cases) {
        if (!wanted(c.name)) continue;
        if (!rclcpp_inited) {
            rclcpp::init(0, nullptr);
            rclcpp_inited = true;
        }
        std::string error;
        const std::string m = run_rclcpp_case(c, seconds, rate, error);
        if (m.empty()) {
            ++failed;
            std::printf("%-26s FAILED: %s\n", c.name.c_str(), error.c_str());
            rep.skip_case(c.name, "failed: " + error, "intrabox");
            continue;
        }
        if (!error.empty()) {
            ++failed;
            rep.note(c.name + ": " + error);
        }
        std::printf("%-26s e2e %s\n", c.name.c_str(), rec.e2e.line().c_str());
        rep.add_case(c.name, m, "intrabox");
    }
    if (rclcpp_inited) rclcpp::shutdown();
#endif
    rep.emit();
    return failed ? 1 : 0;
}
