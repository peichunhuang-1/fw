// EOS on random graphs spread over several boxes: BoxNodes in one process, their connections through DDS.
// Drivers that end at different times feed chains, fusion blocks, blocks that wait for a latest value, blocks with a
// PERIOD and blocks that are restarted on the way, each in a random box; as a job (the boxes wait for each other at
// activate) or as a service (the data starts once every topic is matched). Whatever the graph and the timing, every
// box ends, every ON_EOS runs exactly once and after the block's last handler, nothing is lost between the boxes
// and no data is lost on the way (where the count can be known: not behind a PERIOD or a latest value from another
// box). One box: test_eos_fuzz.
// Half of the graphs keep their boxes in a line (data only goes to a later box); in the others the boxes feed each
// other in a circle.
//
// FW_FUZZ_N=<count> graphs (default 40), FW_FUZZ_SEED=<seed> one graph. A failure prints the seed and the graph.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include <lifecycle_msgs/msg/state.hpp>
#include <rclcpp/rclcpp.hpp>
#include <std_msgs/msg/int32.hpp>

#include "check.hpp"
#include "fw/fw.hpp"
#include "fw/ros/box_node.hpp"

using namespace std::chrono_literals;
using Int32 = std_msgs::msg::Int32;

namespace {

std::atomic<int> eos_calls{0}, double_eos{0}, after_eos{0}, sink_got{0};

// What every block instance checks about itself (a restart makes a new instance: it has not ended)
struct Inst {
    bool ended = false;
    void use() {
        if (ended) ++after_eos;
    }
    void end() {
        if (ended) ++double_eos;
        ended = true;
        ++eos_calls;
    }
};

// ---- drivers: once `go`, count items after a delay, a gap between them, then EOS ----
constexpr int max_drivers = 4;
std::atomic<bool> go{false};
std::atomic<int> drv_count[max_drivers], drv_delay_us[max_drivers], drv_gap_us[max_drivers];
void drive(fw::DriverContext& ctx, int k) {
    while (!go && ctx.ok()) std::this_thread::sleep_for(1ms);
    std::this_thread::sleep_for(std::chrono::microseconds(drv_delay_us[k].load()));
    for (int i = 0; i < drv_count[k] && ctx.ok(); ++i) {
        Int32 m;
        m.data = i;
        ctx.emit("out", m, fw::Time{i + 1});
        if (drv_gap_us[k]) std::this_thread::sleep_for(std::chrono::microseconds(drv_gap_us[k].load()));
    }
    if (ctx.ok()) ctx.eos();
}
void zdrv0(fw::DriverContext& ctx) { drive(ctx, 0); }
void zdrv1(fw::DriverContext& ctx) { drive(ctx, 1); }
void zdrv2(fw::DriverContext& ctx) { drive(ctx, 2); }
void zdrv3(fw::DriverContext& ctx) { drive(ctx, 3); }

// ---- blocks ----
struct ZPass : Inst {
    void on_x(const Int32& x, Int32& y) {
        use();
        y = x;
    }
    void on_eos() { end(); }
};
struct ZFuse : Inst {
    void on_a(const Int32& x, Int32& y) {
        use();
        y = x;
    }
    void on_b(const Int32& x, Int32& y) {
        use();
        y = x;
    }
    void on_eos() { end(); }
};
struct ZWithLatest : Inst {  // its items wait for the first l
    void on_x(const Int32& x, const Int32& l, Int32& y) {
        use();
        y.data = x.data + (l.data & 0);
    }
    void on_eos() { end(); }
};
struct ZTick : Inst {  // a trigger and a PERIOD
    void on_x(const Int32& x, Int32& y) {
        use();
        y = x;
    }
    void on_tick(Int32& t) {
        use();
        t.data = 0;
    }
    void on_eos() { end(); }
};
struct ZFlaky : Inst {  // reports an error now and then: restarted (a new instance), its queue stays
    void on_x(fw::Context& ctx, const Int32& x, Int32& y) {
        use();
        if (x.data % 16 == 7) ctx.report(fw::Health::error, "glitch");
        y = x;
    }
    void on_eos() { end(); }
};
struct ZSink : Inst {
    void on_x(const Int32&) {
        use();
        ++sink_got;
    }
    void on_eos() { end(); }
};
struct ZLoose : Inst {  // behind something whose count is not known
    void on_x(const Int32&) { use(); }
    void on_eos() { end(); }
};

}  // namespace

// Every item counts: reliable between the boxes, and queues that hold a whole graph's data
#define ZQ QUEUE(8192, drop_oldest)
#define ZOUT(name) OUTPUTS((name, Int32, STREAM(8192)))
FW_REGISTER_DRIVER(zdrv0, ZOUT("out"));
FW_REGISTER_DRIVER(zdrv1, ZOUT("out"));
FW_REGISTER_DRIVER(zdrv2, ZOUT("out"));
FW_REGISTER_DRIVER(zdrv3, ZOUT("out"));
FW_REGISTER_ALGORITHM_CLASS(ZPass, ON(("x", Int32, trigger, ZQ), &ZPass::on_x, EMITS("y")), ON_EOS(&ZPass::on_eos),
                            ZOUT("y"));
FW_REGISTER_ALGORITHM_CLASS(ZFuse, ON(("a", Int32, trigger, ZQ), &ZFuse::on_a, EMITS("y")),
                            ON(("b", Int32, trigger, ZQ), &ZFuse::on_b, EMITS("y")), ON_EOS(&ZFuse::on_eos), ZOUT("y"));
FW_REGISTER_ALGORITHM_CLASS(ZWithLatest, INPUTS(("l", Int32, latest)),
                            ON(("x", Int32, trigger, ZQ), &ZWithLatest::on_x, USES("l"), EMITS("y")),
                            ON_EOS(&ZWithLatest::on_eos), ZOUT("y"));
FW_REGISTER_ALGORITHM_CLASS(ZTick, ON(("x", Int32, trigger, ZQ), &ZTick::on_x, EMITS("y")),
                            ON_PERIOD(1ms, &ZTick::on_tick, EMITS("t")), ON_EOS(&ZTick::on_eos),
                            OUTPUTS(("y", Int32, STREAM(8192)), ("t", Int32, STREAM(8192))));
FW_REGISTER_ALGORITHM_CLASS(ZFlaky, ON(("x", Int32, trigger, ZQ), &ZFlaky::on_x, EMITS("y")), ON_EOS(&ZFlaky::on_eos),
                            ZOUT("y"));
FW_REGISTER_ALGORITHM_CLASS(ZSink, ON(("x", Int32, trigger, ZQ), &ZSink::on_x), ON_EOS(&ZSink::on_eos));
FW_REGISTER_ALGORITHM_CLASS(ZLoose, ON(("x", Int32, trigger, ZQ), &ZLoose::on_x), ON_EOS(&ZLoose::on_eos));

namespace {

using Node = std::shared_ptr<fw::ros::BoxNode>;

struct Spinner {  // spins the nodes for the life of the object
    rclcpp::executors::MultiThreadedExecutor exec{rclcpp::ExecutorOptions(), 4};
    std::thread th;
    explicit Spinner(const std::vector<Node>& nodes) {
        for (const auto& n : nodes) exec.add_node(n->get_node_base_interface());
        th = std::thread([this] { exec.spin(); });
    }
    ~Spinner() {
        exec.cancel();
        th.join();
    }
};

bool wait_until(const std::function<bool()>& pred, std::chrono::milliseconds timeout) {
    const auto end = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < end) {
        if (pred()) return true;
        std::this_thread::sleep_for(2ms);
    }
    return pred();
}

struct Out {
    std::string port;  // "block.port"
    int box;
    int count;   // items it sends in all, when exact
    bool exact;  // the count is known
};

// Runs the graph's boxes to their end; what was wrong, or empty. expected: what the ZSink blocks get in all, -1
// when that is not known
std::string run_boxes(const fw::GraphSpec& g, const std::vector<std::string>& names, int on_eos_blocks, int expected,
                      std::string& text) {
    std::string why;
    const auto expect = [&](bool ok, const std::string& what) {
        if (!ok && why.empty()) why = what;
    };
    eos_calls = double_eos = after_eos = sink_got = 0;
    go = false;
    {
        std::vector<Node> nodes;
        // FW_TEST_PROFILE=prod: over the shared memory link (ctest ros_eos_fuzz_shm)
        const char* profile = std::getenv("FW_TEST_PROFILE");
        auto spec = g;
        spec.profile = profile && std::string(profile) == "prod" ? fw::Profile::prod : fw::Profile::dev;
        for (const auto& name : names) nodes.push_back(std::make_shared<fw::ros::BoxNode>(spec, name));
        Spinner spin(nodes);
        for (const auto& n : nodes)
            expect(n->configure().id() == lifecycle_msgs::msg::State::PRIMARY_STATE_INACTIVE,
                   "a box does not configure");
        if (why.empty()) {
            // Together: a job's boxes wait for each other in activate
            std::vector<std::thread> starts;
            std::atomic<int> active{0};
            for (const auto& n : nodes)
                starts.emplace_back([&, n] {
                    if (n->activate().id() == lifecycle_msgs::msg::State::PRIMARY_STATE_ACTIVE) ++active;
                });
            for (auto& t : starts) t.join();
            expect(active == static_cast<int>(nodes.size()), "a box does not start");
        }
        if (why.empty()) {
            // A service does not wait: the data starts once every topic has its publisher and subscriptions
            expect(wait_until(
                       [&] {
                           for (const auto& n : nodes) {
                               if (!n->links_attached()) return false;
                               for (const auto& o : n->box().remote_outputs())
                                   if (o.over_ros && n->count_subscribers(o.topic) == 0) return false;
                               for (const auto& i : n->box().remote_inputs())
                                   if (i.link == fw::Link::ros && n->count_publishers(i.topic) == 0) return false;
                           }
                           return true;
                       },
                       10s),
                   "the boxes did not find each other");
            go = true;
            expect(wait_until(
                       [&] {
                           for (const auto& n : nodes)
                               if (!n->box().eos_done()) return false;
                           return true;
                       },
                       30s),
                   "a box did not end");
            for (const auto& n : nodes)
                if (!n->box().eos_done()) text += "  not ended: " + std::string(n->get_name()) + "\n";
            std::uint64_t lost = 0;
            for (const auto& n : nodes) {
                expect(n->box().wait_idle(5s), "a box ended but is not idle");
                for (const auto& r : n->box().stats().remote_in)
                    if (!r.latest) lost += r.lost + r.not_active + r.type_mismatch + r.malformed;
            }
            expect(lost == 0, std::to_string(lost) + " messages were lost between the boxes");
            expect(eos_calls == on_eos_blocks, "ON_EOS ran " + std::to_string(eos_calls) + " times for " +
                                                   std::to_string(on_eos_blocks) + " blocks");
            expect(double_eos == 0, "an ON_EOS ran twice");
            expect(after_eos == 0, "a handler ran after its block's ON_EOS (" + std::to_string(after_eos) + " times)");
            expect(expected < 0 || sink_got == expected,
                   "the sinks got " + std::to_string(sink_got) + " items, expected " + std::to_string(expected));
        }
        go = true;  // a driver still waiting for it
        for (const auto& n : nodes) n->shutdown();
    }
    return why;
}

// One random graph; false when something was wrong (printed with the seed)
bool one(std::uint32_t seed, bool verbose) {
    std::mt19937 gen(seed);
    const auto rnd = [&](int n) { return static_cast<int>(gen() % static_cast<std::uint32_t>(n)); };
    fw::GraphSpec g;
    std::string text;
    std::vector<Out> outs;
    int on_eos_blocks = 0, expected = 0;
    const int boxes = 2 + rnd(2);
    const bool job = rnd(2) == 0;
    const bool line = rnd(2) == 0;  // data only goes to a later box
    if (job) g.mode = fw::Mode::job;
    text += std::string("  ") + (job ? "job" : "service") + ", " + std::to_string(boxes) + " boxes" +
            (line ? " in a line" : "") + "\n";
    std::vector<std::string> box_name;
    std::vector<bool> used(static_cast<std::size_t>(boxes), false);
    for (int k = 0; k < boxes; ++k) {
        box_name.push_back("z" + std::to_string(seed) + std::string(1, static_cast<char>('a' + k)));
        g.box(box_name.back()).workers = static_cast<std::size_t>(1 + rnd(4));
    }
    const auto add = [&](const std::string& name, const std::string& type, int box) {
        g.add(name, type, box_name[static_cast<std::size_t>(box)]);
        used[static_cast<std::size_t>(box)] = true;
        text += "  " + name + ": " + type + " in " + box_name[static_cast<std::size_t>(box)] + "\n";
    };
    const auto connect = [&](const std::string& from, const std::string& to) {
        g.connect(from, to);
        text += "  " + from + " -> " + to + "\n";
    };
    const auto pick = [&]() -> const Out& {
        return outs[static_cast<std::size_t>(rnd(static_cast<int>(outs.size())))];
    };

    const int drivers = 1 + rnd(max_drivers);
    for (int k = 0; k < drivers; ++k) {
        drv_count[k] = rnd(4) == 0 ? 0 : rnd(60);  // some end without any data
        drv_delay_us[k] = rnd(3) == 0 ? 0 : rnd(20000);
        drv_gap_us[k] = rnd(2) == 0 ? 0 : rnd(300);
        const std::string name = "d" + std::to_string(k);
        const int box = rnd(boxes);
        add(name, "zdrv" + std::to_string(k), box);
        text += "    count " + std::to_string(drv_count[k]) + ", after " + std::to_string(drv_delay_us[k]) +
                " us, every " + std::to_string(drv_gap_us[k]) + " us\n";
        outs.push_back({name + ".out", box, drv_count[k], true});
    }
    const int blocks = 2 + rnd(8);
    for (int i = 0; i < blocks; ++i) {
        const std::string name = "b" + std::to_string(i);
        int box = rnd(boxes);
        const Out a = pick();
        const Out b = pick();  // the second input of those that have one
        if (line) box = std::max({box, a.box, b.box});
        Out y{name + ".y", box, a.count, a.exact};
        int kind = rnd(7);
        switch (kind) {
            case 0: {
                add(name, "ZFuse", box);
                connect(a.port, name + ".a");
                connect(b.port, name + ".b");
                y.count = a.count + b.count;
                y.exact = a.exact && b.exact;
                break;
            }
            case 1: {
                const Out l = b;
                add(name, "ZWithLatest", box);
                connect(a.port, name + ".x");
                connect(l.port, name + ".l");
                y.count = l.count > 0 ? a.count : 0;  // without any l its items are discarded at its end
                // A latest value from another box may come after this box gave up on it, or not at all (its
                // subscription starts at activate, the sender may have ended)
                y.exact = a.exact && l.exact && l.box == box;
                break;
            }
            case 2:
                add(name, "ZTick", box);
                connect(a.port, name + ".x");
                outs.push_back({name + ".t", box, 0, false});
                break;
            case 3:
                add(name, "ZFlaky", box);
                connect(a.port, name + ".x");
                g.block(name).on_error = fw::OnError::restart;
                g.block(name).restart_backoff = 1ms;
                break;
            default:
                add(name, "ZPass", box);
                connect(a.port, name + ".x");
                break;
        }
        ++on_eos_blocks;
        if (y.count > 4000) return true;  // too many for the queues: not this graph
        outs.push_back(y);
    }
    const int sinks = 1 + rnd(3);
    for (int i = 0; i < sinks; ++i) {
        const Out a = i == 0 ? outs.back() : pick();  // the last block is always looked at
        const std::string name = "s" + std::to_string(i);
        add(name, a.exact ? "ZSink" : "ZLoose", line ? std::max(rnd(boxes), a.box) : rnd(boxes));
        connect(a.port, name + ".x");
        if (a.exact) expected += a.count;
        ++on_eos_blocks;
    }

    std::vector<std::string> names;
    for (int k = 0; k < boxes; ++k)
        if (used[static_cast<std::size_t>(k)]) names.push_back(box_name[static_cast<std::size_t>(k)]);
    const std::string why = run_boxes(g, names, on_eos_blocks, expected, text);
    if (why.empty() && !verbose) return true;
    std::printf("  seed %u: %s\n%s", seed, why.empty() ? "ok" : why.c_str(), text.c_str());
    return why.empty();
}

}  // namespace

TEST_CASE(random_graphs_over_several_boxes_end_and_lose_nothing) {
    if (const char* s = std::getenv("FW_FUZZ_SEED")) {
        CHECK(one(static_cast<std::uint32_t>(std::strtoul(s, nullptr, 10)), true));
        return;
    }
    const char* n = std::getenv("FW_FUZZ_N");
    const int count = n ? std::atoi(n) : 40;
    int failed = 0;
    for (int i = 0; i < count && failed < 5; ++i)  // a few are enough to look at
        if (!one(static_cast<std::uint32_t>(1000 + i), false)) ++failed;
    CHECK(failed == 0);
}

TEST_CASE(a_latest_value_never_sent_is_given_up_when_its_output_ends) {
    // lb waits for a latest value from la, whose output ended without sending any. lb's other source is la too
    // (the sink's data), and la waits for lb's block: before the sender's end reached latest inputs, lb gave up
    // on the value only once all its sources had ended, so neither box ended (found by the random graphs)
    for (const bool job : {false, true}) {
        fw::GraphSpec g;
        const std::string a = job ? "zlja" : "zlsa", b = job ? "zljb" : "zlsb";
        if (job) g.mode = fw::Mode::job;
        g.box(a);
        g.box(b);
        drv_count[0] = 2;
        drv_count[1] = 0;
        drv_delay_us[0] = drv_delay_us[1] = drv_gap_us[0] = drv_gap_us[1] = 0;
        g.add("d0", "zdrv0", b)
            .add("d1", "zdrv1", a)
            .add("w", "ZWithLatest", b)
            .add("f", "ZFuse", a)
            .add("s", "ZSink", b);
        g.connect("d0.out", "w.x")
            .connect("d1.out", "w.l")
            .connect("d0.out", "f.a")
            .connect("w.y", "f.b")
            .connect("f.y", "s.x");
        std::string text;
        const auto t0 = std::chrono::steady_clock::now();
        const std::string why = run_boxes(g, {a, b}, 3, 2, text);  // w's two items are discarded: only f.a's reach s
        if (!why.empty()) std::printf("  %s: %s\n%s", job ? "job" : "service", why.c_str(), text.c_str());
        CHECK(why.empty());
        CHECK(std::chrono::steady_clock::now() - t0 < 4s);  // not by eos_timeout (5 s)
    }
}

int main(int argc, char** argv) {
    rclcpp::init(argc, argv);
    const int rc = fwtest::run_all();
    rclcpp::shutdown();
    return rc;
}
