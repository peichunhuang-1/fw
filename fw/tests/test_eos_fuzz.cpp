// EOS on random graphs: drivers that end at different times feed chains, fusion blocks, blocks that wait for a
// latest value, callers with their providers, blocks sharing a resource, sync blocks, blocks with a PERIOD and blocks
// that are restarted on the way; some graphs run a second round (deactivate, activate). Whatever the graph and the
// timing, the box ends, every ON_EOS runs exactly once and after the block's last handler, and no data is lost on the
// way (where the count can be known: not behind a PERIOD or a sync of two different sources).
// Behavior blocks (trees that end at once, wait in a leaf, repeat, hold a resource, are restarted) and filesystem
// plugins (write ports as sinks, a value as a latest source) take part. Several boxes: test_ros_eos_fuzz.
//
// FW_FUZZ_N=<count> graphs (default 150), FW_FUZZ_SEED=<seed> one graph. A failure prints the seed and the graph.

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

#include "check.hpp"
#include "fw/fw.hpp"
#include "fw/tree_file.hpp"

using namespace std::chrono_literals;

namespace {

std::atomic<int> eos_calls{0}, double_eos{0}, after_eos{0}, sink_got{0}, bad_reply{0};

// What every block instance checks about itself, in each round (an instance lives through deactivate / activate)
std::atomic<int> fuzz_round{0};
struct Inst {
    int ended_round = -1;
    void use() {
        if (ended_round == fuzz_round) ++after_eos;
    }
    void end() {
        if (ended_round == fuzz_round) ++double_eos;
        ended_round = fuzz_round;
        ++eos_calls;
    }
};

// ---- drivers: count items after a delay, a gap between them, then EOS ----
constexpr int max_drivers = 4;
std::atomic<int> drv_count[max_drivers], drv_delay_us[max_drivers], drv_gap_us[max_drivers];
void drive(fw::DriverContext& ctx, int k) {
    std::this_thread::sleep_for(std::chrono::microseconds(drv_delay_us[k].load()));
    for (int i = 0; i < drv_count[k] && ctx.ok(); ++i) {
        ctx.emit("out", i, fw::Time{i + 1});
        if (drv_gap_us[k]) std::this_thread::sleep_for(std::chrono::microseconds(drv_gap_us[k].load()));
    }
    if (ctx.ok()) ctx.eos();
}
void drv0(fw::DriverContext& ctx) { drive(ctx, 0); }
void drv1(fw::DriverContext& ctx) { drive(ctx, 1); }
void drv2(fw::DriverContext& ctx) { drive(ctx, 2); }
void drv3(fw::DriverContext& ctx) { drive(ctx, 3); }

// ---- blocks ----
struct Pass : Inst {
    void on_x(const int& x, int& y) {
        use();
        y = x;
    }
    void on_eos() { end(); }
};
struct Slow : Inst {
    void on_x(const int& x, int& y) {
        use();
        // Busy for 100 us. Not a sleep: where a sleep takes a millisecond (a container), a chain of these behind a
        // 1 ms PERIOD never catches up, the box is never quiescent, and blocks that end by the sources rule never do
        const auto until = std::chrono::steady_clock::now() + 100us;
        while (std::chrono::steady_clock::now() < until) {}
        y = x;
    }
    void on_eos() { end(); }
};
struct Fuse : Inst {
    void on_a(const int& x, int& y) {
        use();
        y = x;
    }
    void on_b(const int& x, int& y) {
        use();
        y = x;
    }
    void on_eos() { end(); }
};
struct WithLatest : Inst {  // its items wait for the first l
    void on_x(const int& x, const int& l, int& y) {
        use();
        y = x + l;
    }
    void on_eos() { end(); }
};
struct Svc {
    struct Request {
        int x = 0;
    };
    struct Response {
        int y = 0;
    };
};
struct Ask : Inst {
    void on_x(fw::Context& ctx, const int& x) {
        use();
        ctx.call("svc", Svc::Request{x});
    }
    void on_reply(const fw::Reply<Svc>& r, int& y) {
        use();
        if (!r.ok()) ++bad_reply;
        y = r.ok() ? r.response().y : 0;
    }
    void on_eos() { end(); }
};
struct Ans : Inst {
    void serve(const Svc::Request& q, fw::Responder<Svc> res) {
        use();
        res.reply({q.x});
    }
    void on_eos() { end(); }
};
struct Map {
    int n = 0;
};
struct Wr : Inst {
    void on_x(const int& x, fw::Write<Map> m, int& y) {
        use();
        ++m->n;
        y = x;
    }
    void on_eos() { end(); }
};
struct Rd : Inst {
    void on_x(const int& x, fw::Read<Map> m, int& y) {
        use();
        y = x + (m->n & 0);
    }
    void on_eos() { end(); }
};
struct Sink : Inst {
    void on_x(const int&) {
        use();
        ++sink_got;
    }
    void on_eos() { end(); }
};
struct Loose : Inst {  // behind something whose count is not known
    void on_x(const int&) { use(); }
    void on_eos() { end(); }
};
struct Pair : Inst {  // both ports from one output: every item pairs
    void on_pair(const int& a, const int&, int& out) {
        use();
        out = a;
    }
    void on_eos() { end(); }
};
struct PairAny : Inst {  // two sources: what pairs depends on their stamps
    void on_pair(const int& a, const int&, int& out) {
        use();
        out = a;
    }
    void on_eos() { end(); }
};
struct Tick : Inst {  // a trigger and a PERIOD
    void on_x(const int& x, int& y) {
        use();
        y = x;
    }
    void on_tick(int& t) {
        use();
        t = 0;
    }
    void on_eos() { end(); }
};
struct Ticker : Inst {  // only a PERIOD: it ends by the sources rule
    void on_tick(int& out) {
        use();
        out = 0;
    }
    void on_eos() { end(); }
};
struct Flaky : Inst {  // reports an error now and then: restarted (a new instance), its queue stays
    void on_x(fw::Context& ctx, const int& x, int& y) {
        use();
        if (x % 16 == 7) ctx.report(fw::Health::error, "glitch");
        y = x;
    }
    void on_eos() { end(); }
};

// ---- leaves of behavior blocks ----
using fw::bt::Status;
std::atomic<int> halts{0};
Status ft_fwd(fw::Msg<int> x, int& y) {
    y = *x;
    return Status::SUCCESS;
}
Status ft_see(fw::Optional<const int&> x, fw::Optional<const int&> c, int& y) {
    y = (x ? *x : 0) + (c ? *c : 0);
    return Status::SUCCESS;
}
Status ft_wr(fw::Write<Map> m) {
    ++m->n;
    return Status::SUCCESS;
}
Status ft_flaky(fw::Context& ctx, fw::Msg<int> x, int& y) {
    if (*x % 16 == 7) ctx.report(fw::Health::error, "glitch");
    y = *x;
    return Status::SUCCESS;
}
std::atomic<int> until_calls{0};
Status ft_until(fw::Msg<int> x, int& y) {  // fails every fifth time: what stops a loop around it
    y = *x;
    return ++until_calls % 5 == 0 ? Status::FAILURE : Status::SUCCESS;
}
struct FtHold {  // RUNNING for ever: the block's end halts it, and the halt sends cmd
    Status start() { return Status::RUNNING; }
    Status running() { return Status::RUNNING; }
    void halted(fw::Optional<int>& cmd) {
        ++halts;
        cmd = -1;
    }
};

// ---- filesystem plugins ----
std::atomic<int> write_us{0};
struct FzRec : Inst {  // x and z are counted, l and m are behind something whose count is not known
    void got(bool counted) {
        use();
        if (const int us = write_us.load()) {  // busy, not a sleep: see Slow
            const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(us);
            while (std::chrono::steady_clock::now() < until) {}
        }
        if (counted) ++sink_got;
    }
    void on_x(fw::PluginContext&, const int&) { got(true); }
    void on_z(fw::PluginContext&, const int&) { got(true); }
    void on_l(fw::PluginContext&, const int&) { got(false); }
    void on_m(fw::PluginContext&, const int&) { got(false); }
    void on_eos(fw::PluginContext&) { end(); }
};
struct FzSrc {  // a value from its configure on: a latest source that never ends
    void on_configure(fw::PluginContext& ctx) { ctx.emit("v", 1); }
};

}  // namespace

#define FUZZ_Q QUEUE(8192, drop_oldest)
FW_REGISTER_TYPE(Svc::Request, "test/FuzzSvc_Request")
FW_REGISTER_TYPE(Svc::Response, "test/FuzzSvc_Response")
FW_REGISTER_TYPE(Map, "test/FuzzMap")
FW_REGISTER_DRIVER(drv0, OUTPUTS(("out", int)));
FW_REGISTER_DRIVER(drv1, OUTPUTS(("out", int)));
FW_REGISTER_DRIVER(drv2, OUTPUTS(("out", int)));
FW_REGISTER_DRIVER(drv3, OUTPUTS(("out", int)));
FW_REGISTER_ALGORITHM_CLASS(Pass, ON(("x", int, trigger, FUZZ_Q), &Pass::on_x, EMITS("y")), ON_EOS(&Pass::on_eos),
                            OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM_CLASS(Slow, ON(("x", int, trigger, FUZZ_Q), &Slow::on_x, EMITS("y")), ON_EOS(&Slow::on_eos),
                            OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM_CLASS(Fuse, ON(("a", int, trigger, FUZZ_Q), &Fuse::on_a, EMITS("y")),
                            ON(("b", int, trigger, FUZZ_Q), &Fuse::on_b, EMITS("y")), ON_EOS(&Fuse::on_eos),
                            OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM_CLASS(WithLatest, INPUTS(("l", int, latest)),
                            ON(("x", int, trigger, FUZZ_Q), &WithLatest::on_x, USES("l"), EMITS("y")),
                            ON_EOS(&WithLatest::on_eos), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM_CLASS(Ask, ON(("x", int, trigger, FUZZ_Q), &Ask::on_x, USES("svc")),
                            CALLS(("svc", Svc, MAX_INFLIGHT(8192), TIMEOUT(30s)), &Ask::on_reply, EMITS("y")),
                            ON_EOS(&Ask::on_eos), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM_CLASS(Ans, SERVES(("svc", Svc), &Ans::serve), ON_EOS(&Ans::on_eos));
FW_REGISTER_ALGORITHM_CLASS(Wr, RESOURCES(("m", Map, write)),
                            ON(("x", int, trigger, FUZZ_Q), &Wr::on_x, USES("m"), EMITS("y")), ON_EOS(&Wr::on_eos),
                            OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM_CLASS(Rd, RESOURCES(("m", Map, read)),
                            ON(("x", int, trigger, FUZZ_Q), &Rd::on_x, USES("m"), EMITS("y")), ON_EOS(&Rd::on_eos),
                            OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM_CLASS(Sink, ON(("x", int, trigger, FUZZ_Q), &Sink::on_x), ON_EOS(&Sink::on_eos));
FW_REGISTER_ALGORITHM_CLASS(Loose, ON(("x", int, trigger, FUZZ_Q), &Loose::on_x), ON_EOS(&Loose::on_eos));
FW_REGISTER_ALGORITHM_CLASS(Pair, OUTPUTS(("out", int)),
                            ON_SYNC((("a", int, FUZZ_Q), ("b", int, FUZZ_Q)), &Pair::on_pair, EMITS("out")),
                            ON_EOS(&Pair::on_eos), OPTIONS(SYNC_EXACT));
FW_REGISTER_ALGORITHM_CLASS(PairAny, OUTPUTS(("out", int)),
                            ON_SYNC((("a", int, FUZZ_Q), ("b", int, FUZZ_Q)), &PairAny::on_pair, EMITS("out")),
                            ON_EOS(&PairAny::on_eos));
FW_REGISTER_ALGORITHM_CLASS(Tick, ON(("x", int, trigger, FUZZ_Q), &Tick::on_x, EMITS("y")),
                            ON_PERIOD(1ms, &Tick::on_tick, EMITS("t")), ON_EOS(&Tick::on_eos),
                            OUTPUTS(("y", int), ("t", int)));
FW_REGISTER_ALGORITHM_CLASS(Ticker, ON_PERIOD(1ms, &Ticker::on_tick, EMITS("out")), ON_EOS(&Ticker::on_eos),
                            OUTPUTS(("out", int)));
FW_REGISTER_ALGORITHM_CLASS(Flaky, ON(("x", int, trigger, FUZZ_Q), &Flaky::on_x, EMITS("y")), ON_EOS(&Flaky::on_eos),
                            OUTPUTS(("y", int)));
FW_REGISTER_BT_ACTION(ft_fwd, INPUTS(("x", int, latest)), OUTPUTS(("y", int)));
FW_REGISTER_BT_ACTION(ft_see, INPUTS(("x", int, latest), ("c", int, latest)), OUTPUTS(("y", int)));
FW_REGISTER_BT_ACTION(ft_wr, RESOURCES(("map", Map, write)));
FW_REGISTER_BT_ACTION(ft_flaky, INPUTS(("x", int, latest)), OUTPUTS(("y", int)));
FW_REGISTER_BT_ACTION(ft_until, INPUTS(("x", int, latest)), OUTPUTS(("y", int)));
FW_REGISTER_BT_ACTION_CLASS(FtHold, OUTPUTS(("cmd", int)), ON_START(&FtHold::start), ON_RUNNING(&FtHold::running),
                            ON_HALTED(&FtHold::halted, EMITS("cmd")));
#define FUZZ_WQ QUEUE(8192, drop_newest)
FW_REGISTER_FS_PLUGIN(FzRec, PREFIX("fzrec"), ON(("x", int, trigger, FUZZ_WQ), &FzRec::on_x),
                      ON(("z", int, trigger, FUZZ_WQ), &FzRec::on_z), ON(("l", int, trigger, FUZZ_WQ), &FzRec::on_l),
                      ON(("m", int, trigger, FUZZ_WQ), &FzRec::on_m), ON_EOS(&FzRec::on_eos));
FW_REGISTER_FS_PLUGIN(FzSrc, PREFIX("fzsrc"), OUTPUTS(("v", int, GUARANTEED)), ON_CONFIGURE(&FzSrc::on_configure));

namespace {

struct Project {  // the plugins' root
    std::filesystem::path root = std::filesystem::temp_directory_path() / ("fw_eos_fuzz_" + std::to_string(getpid()));
    Project() { std::filesystem::create_directories(root); }
    ~Project() { std::filesystem::remove_all(root); }
};

// A behavior block's tree: a trigger input a (and what `head` adds), outputs y and cmd
std::shared_ptr<const fw::TreeSpec> tree(const std::string& head, const std::string& root) {
    const std::string text =
        "version: 1\ninputs:\n  a: { type: fw/int32, mode: trigger, queue: { depth: 8192, policy: drop_oldest } }\n" +
        head + "root:\n  " + root + "\n";
    auto r = fw::parse_tree_text(text, "/nonexistent", "trees/t.tree.yaml");
    for (const auto& e : r.errors) std::printf("    tree: %s\n", e.c_str());
    return r.tree;
}

struct Out {
    std::string port;   // "block.port"
    int count;          // items it sends in all, when exact
    bool exact;         // the count is known
    bool mono;          // its stamps increase (what a sync port needs)
    bool idle = false;  // it ends only once the box is quiescent: behind a block that ends by the sources rule
};

// One random graph; false when something was wrong (printed with the seed)
bool one(std::uint32_t seed, bool verbose) {
    std::mt19937 gen(seed);
    const auto rnd = [&](int n) { return static_cast<int>(gen() % static_cast<std::uint32_t>(n)); };
    static Project project;
    fw::GraphSpec g;
    g.root = project.root.string();
    std::string text;
    std::vector<Out> outs;
    int on_eos_blocks = 0, expected = 0, expected_halts = 0;
    bool resource = false, halts_exact = true;
    const std::string y_out = "outputs:\n  y: { type: fw/int32 }\n";
    const auto add_tree = [&](const std::string& name, const std::string& what, const std::string& head,
                              const std::string& root) {
        g.add_tree(name, tree(head, root));
        text += "  " + name + ": tree (" + what + ")\n";
    };
    const auto add = [&](const std::string& name, const std::string& type) {
        g.add(name, type);
        text += "  " + name + ": " + type + "\n";
    };
    const auto connect = [&](const std::string& from, const std::string& to) {
        g.connect(from, to);
        text += "  " + from + " -> " + to + "\n";
    };
    const auto pick = [&]() -> const Out& {
        return outs[static_cast<std::size_t>(rnd(static_cast<int>(outs.size())))];
    };

    g.box("box").workers = static_cast<std::size_t>(1 + rnd(4));
    const int drivers = 1 + rnd(max_drivers);
    for (int k = 0; k < drivers; ++k) {
        drv_count[k] = rnd(4) == 0 ? 0 : rnd(60);  // some end without any data
        drv_delay_us[k] = rnd(3) == 0 ? 0 : rnd(20000);
        drv_gap_us[k] = rnd(2) == 0 ? 0 : rnd(300);
        const std::string name = "d" + std::to_string(k);
        add(name, "drv" + std::to_string(k));
        text += "    count " + std::to_string(drv_count[k]) + ", after " + std::to_string(drv_delay_us[k]) +
                " us, every " + std::to_string(drv_gap_us[k]) + " us\n";
        outs.push_back({name + ".out", drv_count[k], true, true});
    }
    const int blocks = 2 + rnd(9);
    for (int i = 0; i < blocks; ++i) {
        const std::string name = "b" + std::to_string(i);
        // The first block takes the first driver's data as a trigger: a box without a trigger source never ends
        const Out a = i == 0 ? outs.front() : pick();
        Out y{name + ".y", a.count, a.exact, a.mono};
        int kind = rnd(20);
        if (i == 0 && kind == 9) kind = 12;
        bool has_eos = true;  // a behavior block has no ON_EOS
        bool idle = a.idle;
        const std::size_t outs_before = outs.size();
        // A tree that asks for ticks for ever keeps the box busy until its input ends: behind a block that ends
        // only once the box is quiescent, neither would end (the sources rule)
        if (kind == 15 && a.idle) kind = 13;
        switch (kind) {
            case 0:
                add(name, "Slow");
                connect(a.port, name + ".x");
                break;
            case 1: {
                const Out b = pick();
                idle = idle || b.idle;
                add(name, "Fuse");
                connect(a.port, name + ".a");
                connect(b.port, name + ".b");
                y = {name + ".y", a.count + b.count, a.exact && b.exact, false};
                break;
            }
            case 2: {
                add(name, "WithLatest");
                connect(a.port, name + ".x");
                if (rnd(4) == 0) {  // a plugin's value: there from the start
                    connect("fzsrc://v" + std::to_string(i) + ".txt", name + ".l");
                    break;
                }
                const Out l = pick();
                idle = idle || l.idle;  // its last items wait for l's end
                connect(l.port, name + ".l");
                y.count = l.count > 0 ? a.count : 0;  // without any l its items are discarded at its end
                y.exact = a.exact && l.exact;
                break;
            }
            case 3:
                add(name, "Ask");
                add(name + "p", "Ans");
                connect(a.port, name + ".x");
                connect(name + ".svc", name + "p.svc");
                y.mono = false;
                ++on_eos_blocks;
                break;
            case 4:
            case 5:
                add(name, rnd(2) ? "Wr" : "Rd");
                connect(a.port, name + ".x");
                connect("m", name + ".m");
                resource = true;
                break;
            case 6:
                if (!a.mono) {  // a sync port wants increasing stamps
                    add(name, "Pass");
                    connect(a.port, name + ".x");
                    break;
                }
                add(name, "Pair");
                connect(a.port, name + ".a");
                connect(a.port, name + ".b");
                y.port = name + ".out";
                break;
            case 7: {
                const Out b = pick();
                idle = idle || b.idle;
                add(name, "PairAny");
                connect(a.port, name + ".a");
                connect(b.port, name + ".b");
                y = {name + ".out", 0, false, false};
                break;
            }
            case 8:
                add(name, "Tick");
                connect(a.port, name + ".x");
                outs.push_back({name + ".t", 0, false, false});
                break;
            case 9:
                add(name, "Ticker");
                y = {name + ".out", 0, false, false};
                idle = true;
                break;
            case 10:
                add(name, "Flaky");
                connect(a.port, name + ".x");
                g.block(name).on_error = fw::OnError::restart;
                g.block(name).restart_backoff = 1ms;
                break;
            case 13:  // a tick for each item
                add_tree(name, "fwd", y_out, "ft_fwd: { x: \"{a}\", y: \"{y}\" }");
                connect(a.port, name + ".a");
                has_eos = false;
                break;
            case 14: {  // the first tick stays in FtHold; the later ones resume it, the block's end halts it
                add_tree(
                    name, "hold", "outputs:\n  y: { type: fw/int32 }\n  cmd: { type: fw/int32 }\n",
                    "Sequence: { children: [ { ft_fwd: { x: \"{a}\", y: \"{y}\" } }, { FtHold: { cmd: \"{cmd}\" } } ] }");
                connect(a.port, name + ".a");
                const int once = a.count > 0 ? 1 : 0;
                y.count = once;
                y.mono = false;
                outs.push_back({name + ".cmd", once, a.exact, false});
                if (a.exact) expected_halts += once;
                else halts_exact = false;
                has_eos = false;
                break;
            }
            case 15:  // asks for framework ticks for ever: the block's end stops it
                add_tree(name, "repeat", y_out,
                         "Repeat: { num_cycles: -1, child: { ft_fwd: { x: \"{a}\", y: \"{y}\" } } }");
                connect(a.port, name + ".a");
                y = {name + ".y", 0, false, false};
                has_eos = false;
                break;
            case 16:  // a resource for the whole tick
                add_tree(name, "resource", "resources:\n  map: { type: test/FuzzMap }\n" + y_out,
                         "Sequence: { children: [ { ft_wr: {} }, { ft_fwd: { x: \"{a}\", y: \"{y}\" } } ] }");
                connect(a.port, name + ".a");
                connect("m", name + ".map");
                resource = true;
                has_eos = false;
                break;
            case 17: {  // a latest input beside the trigger: it never ticks the tree
                const Out l = pick();
                add_tree(name, "latest", "  c: { type: fw/int32 }\n" + y_out,
                         "ft_see: { x: \"{a}\", c: \"{c}\", y: \"{y}\" }");
                connect(a.port, name + ".a");
                connect(l.port, name + ".c");
                has_eos = false;
                break;
            }
            case 18:  // gives the flow back between its children: a framework tick ends each round
                add_tree(
                    name, "async", y_out,
                    "AsyncSequence: { children: [ { ft_fwd: { x: \"{a}\", y: \"{y}\" } }, { ft_fwd: { name: again, x: \"{a}\", y: \"{y}\" } } ] }");
                connect(a.port, name + ".a");
                y = {name + ".y", 0, false, false};
                has_eos = false;
                break;
            case 19:  // restarted now and then: new leaves, its queue stays
                add_tree(name, "flaky", y_out, "ft_flaky: { x: \"{a}\", y: \"{y}\" }");
                connect(a.port, name + ".a");
                g.block(name).on_error = fw::OnError::restart;
                g.block(name).restart_backoff = 1ms;
                has_eos = false;
                break;
            default:
                add(name, "Pass");
                connect(a.port, name + ".x");
                break;
        }
        if (has_eos) ++on_eos_blocks;
        if (y.count > 4000) y.count = -1;  // too many for the queues: not this graph
        outs.push_back(y);
        for (std::size_t k = outs_before; k < outs.size(); ++k) outs[k].idle = idle;
    }
    for (const auto& o : outs)
        if (o.count < 0) return true;
    if (resource) g.box("box").resources["m"].type = "test/FuzzMap";
    const int sinks = 1 + rnd(3);
    for (int i = 0; i < sinks; ++i) {
        const Out a = i == 0 ? outs.back() : pick();  // the last block is always looked at
        const std::string name = "s" + std::to_string(i);
        if (rnd(3) == 0) {  // a plugin's write ports: its writer thread, not a worker
            const std::string uri = "fzrec://" + name + ".txt:";
            connect(a.port, uri + (a.exact ? "x" : "l"));
            if (a.exact) expected += a.count;
            if (rnd(2) == 0) {
                const Out b = pick();
                connect(b.port, uri + (b.exact ? "z" : "m"));
                if (b.exact) expected += b.count;
            }
        } else {
            add(name, a.exact ? "Sink" : "Loose");
            connect(a.port, name + ".x");
            if (a.exact) expected += a.count;
        }
        ++on_eos_blocks;
    }
    write_us = rnd(3) == 0 ? rnd(200) : 0;
    text += "  a write takes " + std::to_string(write_us.load()) + " us\n";
    const int rounds = rnd(4) == 0 ? 2 : 1;
    text += "  rounds: " + std::to_string(rounds) + "\n";

    std::mutex log_mu;
    std::vector<std::string> log;
    fw::Container::Options o;
    o.log = [&](fw::Severity, const std::string& s) {
        std::lock_guard<std::mutex> lk(log_mu);
        log.push_back(s);
    };
    std::string why;
    const auto expect = [&](bool ok, const std::string& what) {
        if (!ok && why.empty()) why = what;
    };
    {
        fw::Container c(g, o);
        const auto report = c.validate();
        if (!report.ok())
            why = "the graph is not valid: " + (report.errors.empty() ? std::string("?") : report.errors.front());
        else if (c.configure() != fw::Result::ok) why = "it does not configure";
        for (int r = 1; r <= rounds && why.empty(); ++r) {
            ++fuzz_round;
            eos_calls = double_eos = after_eos = sink_got = bad_reply = halts = 0;
            const std::string in = " (round " + std::to_string(r) + ")";
            if (c.activate() != fw::Result::ok) {
                why = "it does not start" + in;
                break;
            }
            const auto end = std::chrono::steady_clock::now() + 20s;
            while (!c.eos_done() && std::chrono::steady_clock::now() < end) std::this_thread::sleep_for(1ms);
            expect(c.eos_done(), "the box did not end" + in);
            expect(c.wait_idle(5s), "the box ended but is not idle" + in);
            expect(eos_calls == on_eos_blocks, "ON_EOS ran " + std::to_string(eos_calls) + " times for " +
                                                   std::to_string(on_eos_blocks) + " blocks" + in);
            expect(double_eos == 0, "an ON_EOS ran twice" + in);
            expect(after_eos == 0,
                   "a handler ran after its block's ON_EOS (" + std::to_string(after_eos) + " times)" + in);
            expect(bad_reply == 0, "a call did not succeed" + in);
            expect(sink_got == expected,
                   "the sinks got " + std::to_string(sink_got) + " items, expected " + std::to_string(expected) + in);
            if (halts_exact)
                expect(halts == expected_halts, "the trees were halted " + std::to_string(halts) + " times, expected " +
                                                    std::to_string(expected_halts) + in);
            if (r < rounds) expect(c.deactivate() == fw::Result::ok, "it does not deactivate" + in);
        }
        c.shutdown();
    }
    if (why.empty() && !verbose) return true;
    std::printf("  seed %u: %s\n%s", seed, why.empty() ? "ok" : why.c_str(), text.c_str());
    if (!why.empty())
        for (const auto& l : log) std::printf("    log: %s\n", l.c_str());
    return why.empty();
}

}  // namespace

TEST_CASE(random_graphs_end_and_lose_nothing) {
    if (const char* s = std::getenv("FW_FUZZ_SEED")) {
        CHECK(one(static_cast<std::uint32_t>(std::strtoul(s, nullptr, 10)), true));
        return;
    }
    const char* n = std::getenv("FW_FUZZ_N");
    const int count = n ? std::atoi(n) : 150;
    int failed = 0;
    for (int i = 0; i < count && failed < 5; ++i)  // a few are enough to look at
        if (!one(static_cast<std::uint32_t>(1000 + i), false)) ++failed;
    CHECK(failed == 0);
}

namespace {

// A fixed graph with one worker: whether its box ends in time, and what its Sink blocks got
bool ends(fw::GraphSpec& g, int items, int* got, int gap_us = 0, std::vector<std::string>* warnings = nullptr) {
    static Project project;
    g.root = project.root.string();
    g.box("box").workers = 1;
    g.box("box").resources["m"].type = "test/FuzzMap";
    drv_count[0] = items;
    drv_delay_us[0] = 0;
    drv_gap_us[0] = gap_us;
    ++fuzz_round;
    sink_got = 0;
    fw::Container::Options o;
    o.log = [](fw::Severity, const std::string&) {};
    fw::Container c(g, o);
    const auto report = c.validate();
    for (const auto& e : report.errors) std::printf("    validate: %s\n", e.c_str());
    if (warnings) *warnings = report.warnings;
    if (warnings && items == 0) return report.ok();  // only validated
    if (!report.ok() || c.configure() != fw::Result::ok || c.activate() != fw::Result::ok) return false;
    const auto end = std::chrono::steady_clock::now() + 10s;
    while (!c.eos_done() && std::chrono::steady_clock::now() < end) std::this_thread::sleep_for(1ms);
    const bool done = c.eos_done();
    *got = sink_got;
    c.shutdown();
    return done;
}

}  // namespace

TEST_CASE(waiting_for_a_resource_at_the_end_leaves_the_worker_to_its_holder) {
    // A tree is halted at its end holding its resources, and waits for them on a worker. Another block's claim
    // holds the resource from the moment it is made, while its work waits for a worker: with the only worker
    // asleep in that wait, the box never ended
    for (int i = 0; i < 20; ++i) {
        fw::GraphSpec g;
        g.add("d", "drv0").add("w1", "Wr").add("w2", "Wr").add("s1", "Sink").add("s2", "Sink").add("s3", "Sink");
        g.add_tree(
            "t",
            tree(
                "resources:\n  map: { type: test/FuzzMap }\noutputs:\n  y: { type: fw/int32 }\n  cmd: { type: fw/int32 }\n",
                "Sequence: { children: [ { ft_wr: {} }, { ft_fwd: { x: \"{a}\", y: \"{y}\" } }, { FtHold: { cmd: \"{cmd}\" } } ] }"));
        g.connect("d.out", "t.a").connect("m", "t.map").connect("t.y", "s1.x");
        g.connect("d.out", "w1.x")
            .connect("m", "w1.m")
            .connect("w1.y", "w2.x")
            .connect("m", "w2.m")
            .connect("w2.y", "s2.x");
        g.connect("t.cmd", "s3.x");
        int got = 0;
        const bool done = ends(g, 40, &got);
        CHECK(done);
        CHECK(got == 1 + 40 + 1);  // the tree's first tick, the chain's items, the halt
        if (!done) break;
    }
}

TEST_CASE(a_block_that_always_has_more_to_run_leaves_the_worker_to_the_others) {
    // Repeat(-1) asks for its next tick in every tick: the worker went on with the same block each time, and
    // what waited in the pool (the other chain here, and so the tree's own end) never ran
    for (int i = 0; i < 20; ++i) {
        fw::GraphSpec g;
        g.add("d", "drv0").add("p1", "Pass").add("p2", "Pass").add("l", "Loose").add("s", "Sink");
        g.add_tree("t", tree("outputs:\n  y: { type: fw/int32 }\n",
                             "Repeat: { num_cycles: -1, child: { ft_fwd: { x: \"{a}\", y: \"{y}\" } } }"));
        g.connect("d.out", "p1.x").connect("p1.y", "t.a").connect("t.y", "l.x");
        g.connect("d.out", "p2.x").connect("p2.y", "s.x");
        int got = 0;
        const bool done = ends(g, 30, &got);
        CHECK(done);
        CHECK(got == 30);
        if (!done) break;
    }
}

TEST_CASE(a_loop_without_a_limit_behind_a_period_block) {
    // k has only a PERIOD: it ends once the driver ended and the box is quiescent. A loop that asks for its next
    // tick for ever keeps the box busy, so k never ends and never stops the loop. Loops that stop by
    // themselves or wait in between end; which one a loop is cannot be told from the tree, hence a warning
    const std::string fwd = "{ ft_fwd: { x: \"{a}\", y: \"{y}\" } }",
                      until = "{ ft_until: { x: \"{a}\", y: \"{y}\" } }";
    struct Case {
        std::string root;
        bool warned, run;
    };
    const std::vector<Case> cases = {
        {"Repeat: { num_cycles: -1, child: " + fwd + " }", true, false},  // never ends: only validated
        {"KeepRunningUntilFailure: { child: " + fwd + " }", true, false},
        {"Repeat: { num_cycles: -1, child: " + until + " }", true, true},
        {"RetryUntilSuccessful: { num_attempts: -1, child: { Inverter: { child: " + until + " } } }", true, true},
        {"KeepRunningUntilFailure: { child: " + until + " }", true, true},
        {"Repeat: { num_cycles: 3, child: " + fwd + " }", false, true},
        {"Repeat: { num_cycles: -1, child: { Sequence: { children: [ " + fwd + ", { Sleep: { duration: 5ms } } ] } } }",
         false, true},
        {"Repeat: { num_cycles: -1, child: { Sequence: { children: [ " + fwd +
             ", { FtHold: { cmd: \"{cmd}\" } } ] } } }",
         false, true},
    };
    for (const bool behind : {true, false})  // behind the period block, or behind the driver (its end stops the loop)
        for (const auto& k : cases) {
            fw::GraphSpec g;
            g.add("d", "drv0").add("s", "Sink").add("k", "Ticker").add("l", "Loose").add("l2", "Loose");
            g.add_tree("t", tree("outputs:\n  y: { type: fw/int32 }\n  cmd: { type: fw/int32 }\n", k.root));
            g.connect("d.out", "s.x").connect(behind ? "k.out" : "d.out", "t.a").connect("t.y", "l.x");
            if (!behind) g.connect("k.out", "l2.x");
            int got = 0;
            std::vector<std::string> w;
            const bool run = k.run || !behind;
            const bool done = ends(g, run ? 40 : 0, &got, 500, &w);
            const auto n = std::count_if(w.begin(), w.end(), [](const std::string& s) {
                return s.find("repeats without a limit") != std::string::npos;
            });
            if (!done || n != (behind && k.warned ? 1 : 0))
                std::printf("    %s %s: done %d, warnings %d\n", behind ? "behind k" : "behind d", k.root.c_str(), done,
                            static_cast<int>(n));
            CHECK(done);
            CHECK(n == (behind && k.warned ? 1 : 0));
            if (n)
                CHECK(std::any_of(w.begin(), w.end(), [](const std::string& s) {
                    return s.find("it ends after 'k' (Ticker)") != std::string::npos;
                }));
        }
}

int main() { return fwtest::run_all(); }
