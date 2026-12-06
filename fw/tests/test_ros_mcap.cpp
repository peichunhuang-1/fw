// The mcap driver (§4.7): stamps (header, publish_time, log time; a tap's publish_time; an unwrapped envelope), log
// time order across files, real-time rate and lossless replay, EOS, /clock, the tap round trip, and the errors at
// load and configure.

#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <geometry_msgs/msg/pose_stamped.hpp>
#include <lifecycle_msgs/msg/state.hpp>
#include <mcap/writer.hpp>
#include <rclcpp/rclcpp.hpp>
#include <rclcpp/serialization.hpp>
#include <rosgraph_msgs/msg/clock.hpp>
#include <rcutils/logging.h>
#include <cstdarg>
#include <cstdio>
#include <std_msgs/msg/int32.hpp>

#include "check.hpp"
#include "fw/fw.hpp"
#include "fw/param_file.hpp"
#include "fw/ros/box_node.hpp"
#include "fw/ros/envelope.hpp"
#include "fw/ros/mcap_driver.hpp"
#include "fw/ros/tap_recorder.hpp"
#include "../src/rec.hpp"

using namespace std::chrono_literals;
using Int32 = std_msgs::msg::Int32;
using PoseStamped = geometry_msgs::msg::PoseStamped;
namespace fs = std::filesystem;

namespace {

std::mutex mu;
struct Got {
    std::string what;
    int value;
    std::int64_t stamp;
};
std::vector<Got> got;
void rec(const std::string& w, int v, std::int64_t s) {
    std::lock_guard<std::mutex> lk(mu);
    got.push_back({w, v, s});
}
std::vector<Got> all() {
    std::lock_guard<std::mutex> lk(mu);
    return got;
}
void clear() {
    std::lock_guard<std::mutex> lk(mu);
    got.clear();
}

void num_sink(fw::Msg<Int32> x) { rec("num", x->data, x.stamp().ns); }
void pose_sink(fw::Msg<PoseStamped> p) { rec("pose", static_cast<int>(p->pose.position.x), p.stamp().ns); }
struct SlowSink {  // one at a time, slowly: lossless must not drop anything
    void on_x(fw::Msg<Int32> x) {
        std::this_thread::sleep_for(2ms);
        rec("slow", x->data, x.stamp().ns);
    }
    void on_eos() { rec("slow.eos", 0, 0); }
};
struct EosStamp {  // its ON_EOS output carries the ON_EOS stamp
    void on_x(const Int32&) {}
    void on_eos(Int32& out) { out = Int32(); }
};
void eos_stamp_sink(fw::Msg<Int32> x) { rec("eos_stamp", 0, x.stamp().ns); }
struct Sampler {  // a running sum of the data, sampled by PERIOD (what ekf_nav's Ekf does with its pose)
    void on_x(const Int32& x) { sum += x.data; }
    void on_tick(Int32& out) { out.data = sum; }  // stamped with the tick's time
    int sum = 0;
};
void sample_sink(fw::Msg<Int32> x) { rec("sample", x->data, x.stamp().ns); }

// A settable simulated clock for containers without the ROS boundary; the sink moves it as /clock would
class ReplayClock final : public fw::Clock {
public:
    fw::Time now() const override { return fw::Time{t.load()}; }
    bool simulated() const override { return true; }
    std::atomic<std::int64_t> t{0};
};

// Writes a .mcap file
struct Bag {
    mcap::McapWriter w;
    std::map<std::string, mcap::SchemaId> schemas;
    std::uint32_t seq = 0;
    explicit Bag(const std::string& path) {
        mcap::McapWriterOptions o("ros2");
        CHECK(w.open(path, o).ok());
    }
    ~Bag() { w.close(); }
    mcap::ChannelId channel(const std::string& topic, const std::string& type, const mcap::KeyValueMap& meta = {},
                            const std::string& definition = {}) {
        auto s = schemas.find(type);
        if (s == schemas.end()) {
            mcap::Schema sc(type, "ros2msg", definition);
            w.addSchema(sc);
            s = schemas.emplace(type, sc.id).first;
        }
        mcap::Channel ch(topic, "cdr", s->second, meta);
        w.addChannel(ch);
        return ch.id;
    }
    void raw(mcap::ChannelId ch, const std::uint8_t* data, std::size_t n, std::uint64_t log, std::uint64_t pub) {
        mcap::Message m;
        m.channelId = ch;
        m.sequence = ++seq;
        m.logTime = log;
        m.publishTime = pub;
        m.data = reinterpret_cast<const std::byte*>(data);
        m.dataSize = n;
        CHECK(w.write(m).ok());
    }
    template <class M>
    void add(mcap::ChannelId ch, const M& msg, std::uint64_t log, std::uint64_t pub) {
        rclcpp::SerializedMessage s;
        rclcpp::Serialization<M>().serialize_message(&msg, &s);
        const auto& r = s.get_rcl_serialized_message();
        raw(ch, r.buffer, r.buffer_length, log, pub);
    }
};

Int32 i32(int v) {
    Int32 m;
    m.data = v;
    return m;
}
PoseStamped pose(double x, std::int32_t sec) {
    PoseStamped p;
    p.pose.position.x = x;
    p.header.stamp.sec = sec;
    return p;
}

constexpr std::uint64_t S = 1000000000ull;

std::string dir() {
    static const std::string d = (fs::temp_directory_path() / ("fw_mcap_" + std::to_string(getpid()))).string();
    fs::create_directories(d);
    return d;
}
// Play settings (fw::ros::McapPlay, §4.7): a config:// file of the test's project root, connected to bag.params
std::string settings(const std::string& name, const std::string& yaml) {
    fs::create_directories(dir() + "/config");
    std::ofstream(dir() + "/config/" + name + ".yaml") << yaml;
    return "config://" + name + ".yaml";
}

fw::GraphSpec replay_graph(std::vector<std::string> files, const std::string& params) {
    fw::GraphSpec g;
    g.use_sim_time = true;
    g.add("bag", "test_bag").add("n", "num_sink").add("p", "pose_sink");
    g.root = dir();
    g.block("bag").files = std::move(files);
    if (!params.empty()) g.connect(params, "bag.params");
    g.block("bag").ros["num"].topic = "/num";
    g.block("bag").ros["pose"].topic = "/pose";
    g.connect("bag.num", "n.x").connect("bag.pose", "p.p");
    return g;
}

struct Run {
    std::shared_ptr<ReplayClock> clock = std::make_shared<ReplayClock>();
    std::vector<std::string> logs;
    std::mutex lm;
    std::unique_ptr<fw::Container> c;
    explicit Run(const fw::GraphSpec& g) {
        fw::Container::Options o{clock, [this](fw::Severity, const std::string& m) {
                                     std::lock_guard<std::mutex> lk(lm);
                                     logs.push_back(m);
                                 }};
        o.clock_sink = [this](fw::Time t) { clock->t = t.ns; };
        c = std::make_unique<fw::Container>(g, o);
    }
    bool log_has(const std::string& part) {
        std::lock_guard<std::mutex> lk(lm);
        for (const auto& l : logs)
            if (l.find(part) != std::string::npos) return true;
        for (const auto& l : logs) std::printf("    log: %s\n", l.c_str());
        return false;
    }
    bool done(std::chrono::milliseconds t = 5000ms) {
        const auto end = std::chrono::steady_clock::now() + t;
        while (!c->eos_done() && std::chrono::steady_clock::now() < end) std::this_thread::sleep_for(2ms);
        return c->eos_done() && c->wait_idle(2s);
    }
};

}  // namespace

FW_REGISTER_MCAP_DRIVER(test_bag, OUTPUTS(("num", Int32), ("pose", PoseStamped)));
FW_REGISTER_MCAP_DRIVER(other_bag, OUTPUTS(("num", Int32)));
FW_REGISTER_ALGORITHM(num_sink, INPUTS(("x", Int32, trigger, QUEUE(256, drop_oldest))));
FW_REGISTER_ALGORITHM(pose_sink, INPUTS(("p", PoseStamped, trigger, QUEUE(256, drop_oldest))));
FW_REGISTER_ALGORITHM_CLASS(SlowSink, ON(("x", Int32, trigger), &SlowSink::on_x), ON_EOS(&SlowSink::on_eos));
FW_REGISTER_ALGORITHM_CLASS(EosStamp, ON(("x", Int32, trigger, QUEUE(256, drop_oldest)), &EosStamp::on_x),
                            ON_EOS(&EosStamp::on_eos, EMITS("out")), OUTPUTS(("out", Int32)));
FW_REGISTER_ALGORITHM(eos_stamp_sink, INPUTS(("x", Int32, trigger)));
FW_REGISTER_ALGORITHM_CLASS(Sampler, ON(("x", Int32, trigger, QUEUE(256, drop_oldest)), &Sampler::on_x),
                            ON_PERIOD(10ms, &Sampler::on_tick, EMITS("out")), OUTPUTS(("out", Int32)));
FW_REGISTER_ALGORITHM(sample_sink, INPUTS(("x", Int32, trigger, QUEUE(256, drop_oldest))));

TEST_CASE(stamps_order_and_eos) {
    clear();
    const auto f = dir() + "/stamps.mcap";
    {
        Bag b(f);
        const auto num = b.channel("/num", "std_msgs/msg/Int32"), ps = b.channel("/pose", "geometry_msgs/msg/PoseStamped");
        b.channel("/unbound", "std_msgs/msg/Int32");  // in the file but not bound: ignored
        b.add(num, i32(1), 1 * S, 1 * S + 5);          // no header: publish_time
        b.add(ps, pose(10, 7), 1 * S + S / 2, 0);       // header.stamp
        b.add(num, i32(2), 2 * S, 0);                  // publish_time 0: the log time
        b.add(ps, pose(20, 0), 2 * S + S / 2, 2 * S + 600);  // header zero: publish_time
        b.add(num, i32(3), 3 * S, 3 * S + 7);
    }
    Run r(replay_graph({f}, settings("lossless", "lossless: true\n")));
    CHECK(r.c->validate().ok());
    CHECK(r.c->configure() == fw::Result::ok && r.c->activate() == fw::Result::ok);
    CHECK(r.done());
    const auto g = all();
    CHECK(g.size() == 5);
    if (g.size() == 5) {
        CHECK(g[0].what == "num" && g[0].value == 1 && g[0].stamp == static_cast<std::int64_t>(1 * S + 5));
        CHECK(g[1].what == "pose" && g[1].value == 10 && g[1].stamp == static_cast<std::int64_t>(7 * S));
        CHECK(g[2].what == "num" && g[2].value == 2 && g[2].stamp == static_cast<std::int64_t>(2 * S));
        CHECK(g[3].what == "pose" && g[3].value == 20 && g[3].stamp == static_cast<std::int64_t>(2 * S + 600));
        CHECK(g[4].what == "num" && g[4].value == 3);
    }
    CHECK(r.clock->t == static_cast<std::int64_t>(3 * S));  // /clock followed the log times
    for (const auto& o : r.c->stats().outputs) CHECK(o.age.count == 0);  // lossless: no data age
    r.c->shutdown();
}

TEST_CASE(two_files_merge_by_log_time) {
    clear();
    const auto a = dir() + "/a.mcap", bb = dir() + "/b.mcap";
    {
        Bag b(a);
        const auto num = b.channel("/num", "std_msgs/msg/Int32");
        for (int k : {1, 3, 5}) b.add(num, i32(k), k * S, k * S);
    }
    {
        Bag b(bb);
        const auto ps = b.channel("/pose", "geometry_msgs/msg/PoseStamped");
        for (int k : {2, 4}) b.add(ps, pose(k, k), k * S, k * S);
    }
    Run r(replay_graph({a, bb}, settings("lossless2", "lossless: true\n")));
    CHECK(r.c->configure() == fw::Result::ok && r.c->activate() == fw::Result::ok);
    CHECK(r.done());
    std::vector<int> order;
    for (const auto& x : all()) order.push_back(x.value);
    CHECK((order == std::vector<int>{1, 2, 3, 4, 5}));
    r.c->shutdown();
}

namespace {
// fw_msgs/msg/Envelope's definition as rosbag2 records it (comments kept), and the one before M4 (no run id)
const std::string kEnvelopeDef =
    "# A cross-box message\nint64 stamp      # envelope stamp\nuint64 seq\nuint64 run       # run id\nstring type\n"
    "uint8[] payload\n";
const std::string kLegacyEnvelopeDef = "int64 stamp\nuint64 seq\nstring type\nuint8[] payload\n";

// The bytes of an envelope around an Int32; legacy drops the run id (8 bytes at body offset 16)
std::vector<std::uint8_t> envelope(int value, std::int64_t stamp, bool legacy = false) {
    rclcpp::SerializedMessage content;
    const auto v = i32(value);
    rclcpp::Serialization<Int32>().serialize_message(&v, &content);
    rclcpp::SerializedMessage env;
    fw::ros::encode_envelope(env, stamp, 77, "std_msgs/msg/Int32", content.get_rcl_serialized_message().buffer,
                             content.get_rcl_serialized_message().buffer_length);
    fw::ros::set_envelope_seq(env, 1);
    const auto& m = env.get_rcl_serialized_message();
    std::vector<std::uint8_t> out(m.buffer, m.buffer + m.buffer_length);
    if (legacy) out.erase(out.begin() + 4 + 16, out.begin() + 4 + 24);
    return out;
}
}  // namespace

TEST_CASE(envelope_layout_from_definition) {
    using fw::ros::EnvelopeLayout;
    CHECK(fw::ros::envelope_layout_of(kEnvelopeDef) == EnvelopeLayout::current);
    CHECK(fw::ros::envelope_layout_of(kLegacyEnvelopeDef) == EnvelopeLayout::legacy);
    CHECK(fw::ros::envelope_layout_of("# only a comment\n\n") == std::nullopt);
    CHECK(fw::ros::envelope_layout_of("") == std::nullopt);
    // a nested definition's run field is not the envelope's
    CHECK(fw::ros::envelope_layout_of(kLegacyEnvelopeDef + "================\nMSG: x/Y\nuint64 run\n") ==
          EnvelopeLayout::legacy);
}

TEST_CASE(legacy_envelope_channel) {
    clear();
    const auto e = dir() + "/legacy.mcap";
    {
        Bag b(e);
        const auto ch = b.channel("/fw/a/r/y", fw::ros::kEnvelopeType, {}, kLegacyEnvelopeDef);
        const auto env = envelope(43, 654321, true);
        b.raw(ch, env.data(), env.size(), 10 * S, 10 * S);
        b.channel("/pose", "geometry_msgs/msg/PoseStamped");
    }
    auto g = replay_graph({e}, settings("lossless5", "lossless: true\n"));
    g.block("bag").ros["num"].topic = "/fw/a/r/y";
    Run r(g);
    CHECK(r.c->configure() == fw::Result::ok && r.c->activate() == fw::Result::ok);
    CHECK(r.done());
    const auto x = all();
    CHECK(x.size() == 1 && x[0].what == "num" && x[0].value == 43 && x[0].stamp == 654321);
    r.c->shutdown();
}

TEST_CASE(tap_and_envelope_channels) {
    clear();
    const auto f = dir() + "/tap.mcap";
    {
        // A tap channel, as the tap recorder writes it: publish_time is the envelope stamp, header untouched
        fw::ros::TapRecorder tr(dir() + "/taps", "tb", {});
        fw::TapEndpoint ep{"z", "out", "/fw/tap/tb/z/out", "geometry_msgs/msg/PoseStamped", "geometry_msgs/msg/PoseStamped"};
        rclcpp::SerializedMessage s;
        const auto p = pose(5, 0);  // header.stamp 0 on purpose: content
        rclcpp::Serialization<PoseStamped>().serialize_message(&p, &s);
        tr.write(0, ep, 9 * S, 4 * S, s.get_rcl_serialized_message().buffer, s.get_rcl_serialized_message().buffer_length);
        tr.close();
        fs::rename(tr.path(), f);
    }
    const auto e = dir() + "/env.mcap";
    {
        // A recorded fw envelope (ros2 bag record of /fw/...): unwrapped, its own stamp
        Bag b(e);
        const auto ch = b.channel("/fw/a/r/y", fw::ros::kEnvelopeType, {}, kEnvelopeDef);
        const auto env = envelope(42, 123456);
        b.raw(ch, env.data(), env.size(), 10 * S, 10 * S);
    }
    auto g = replay_graph({f, e}, settings("lossless3", "lossless: true\n"));
    g.block("bag").ros["num"].topic = "/fw/a/r/y";
    g.block("bag").ros["pose"].topic = "/fw/tap/tb/z/out";
    Run r(g);
    CHECK(r.c->configure() == fw::Result::ok && r.c->activate() == fw::Result::ok);
    CHECK(r.done());
    const auto x = all();
    CHECK(x.size() == 2);
    if (x.size() == 2) {
        CHECK(x[0].what == "pose" && x[0].value == 5 && x[0].stamp == static_cast<std::int64_t>(4 * S));
        CHECK(x[1].what == "num" && x[1].value == 42 && x[1].stamp == 123456);
    }
    r.c->shutdown();
}

TEST_CASE(lossless_drops_nothing_and_stamps_on_eos) {
    clear();
    const auto f = dir() + "/many.mcap";
    {
        Bag b(f);
        const auto num = b.channel("/num", "std_msgs/msg/Int32");
        for (int k = 1; k <= 50; ++k) b.add(num, i32(k), k * S / 1000, k * S / 1000);  // 1 ms apart
    }
    fw::GraphSpec g;
    g.use_sim_time = true;
    g.root = dir();
    g.add("bag", "other_bag").add("s", "SlowSink").add("e", "EosStamp").add("t", "eos_stamp_sink");
    g.block("bag").files = {f};
    g.connect(settings("lossless4", "lossless: true\nrate: 1.0\n"), "bag.params");
    g.block("bag").ros["num"].topic = "/num";
    g.connect("bag.num", "s.x").connect("bag.num", "e.x").connect("e.out", "t.x");
    Run r(g);
    CHECK(r.c->configure() == fw::Result::ok && r.c->activate() == fw::Result::ok);
    CHECK(r.done(10000ms));
    int slow = 0, end_at = -1, eos_stamp = -1;
    const auto x = all();
    for (std::size_t i = 0; i < x.size(); ++i) {
        if (x[i].what == "slow") ++slow;
        if (x[i].what == "slow.eos") end_at = static_cast<int>(i);
        if (x[i].what == "eos_stamp") eos_stamp = static_cast<int>(i);
    }
    CHECK(slow == 50 && end_at > 0);  // queue depth 1, a slow block: nothing dropped
    CHECK(eos_stamp >= 0 && x[static_cast<std::size_t>(eos_stamp)].stamp == static_cast<std::int64_t>(50 * S / 1000));
    for (const auto& p : r.c->stats().ports) CHECK(p.dropped == 0);
    r.c->shutdown();
}

TEST_CASE(lossless_runs_what_is_due_before_the_data) {
    // A PERIOD due at the time of the next message runs before that message: a tick at t sees exactly the data
    // stamped before t, so two replays sample the same states (§4.7)
    const auto f = dir() + "/sampled.mcap";
    {
        Bag b(f);
        const auto num = b.channel("/num", "std_msgs/msg/Int32");
        for (int k = 1; k <= 200; ++k) b.add(num, i32(k), k * S / 1000, k * S / 1000);  // k at k ms
    }
    std::vector<std::vector<std::pair<int, std::int64_t>>> runs;
    for (int run = 0; run < 2; ++run) {
        clear();
        fw::GraphSpec g;
        g.use_sim_time = true;
        g.root = dir();
        g.add("bag", "other_bag").add("s", "Sampler").add("k", "sample_sink");
        g.block("bag").files = {f};
        g.connect(settings("lossless7", "lossless: true\n"), "bag.params");
        g.block("bag").ros["num"].topic = "/num";
        g.connect("bag.num", "s.x").connect("s.out", "k.x");
        Run r(g);
        CHECK(r.c->configure() == fw::Result::ok && r.c->activate() == fw::Result::ok);
        CHECK(r.done(10000ms));
        std::vector<std::pair<int, std::int64_t>> samples;
        for (const auto& x : all())
            if (x.what == "sample") samples.emplace_back(x.value, x.stamp);
        CHECK(samples.size() >= 19);
        for (const auto& [sum, t] : samples) {
            const std::int64_t k = t / static_cast<std::int64_t>(S / 1000);  // the tick at k ms: 1 .. k-1 are in
            CHECK(t % static_cast<std::int64_t>(S / 1000) == 0 && sum == (k - 1) * k / 2);
        }
        runs.push_back(samples);
        r.c->shutdown();
    }
    CHECK(runs[0] == runs[1]);
}

TEST_CASE(real_time_rate) {
    const auto f = dir() + "/paced.mcap";
    {
        Bag b(f);
        const auto num = b.channel("/num", "std_msgs/msg/Int32");
        for (int k = 0; k <= 10; ++k) b.add(num, i32(k), 100 * S + k * 20 * S / 1000, 0);  // 200 ms in all
    }
    auto play = [&](const std::string& rate) {
        clear();
        fw::GraphSpec g;
        g.use_sim_time = true;
        g.root = dir();
        g.add("bag", "other_bag").add("n", "num_sink");
        g.block("bag").files = {f};
        g.connect(settings("rate" + rate, "rate: " + rate + "\n"), "bag.params");
        g.block("bag").ros["num"].topic = "/num";
        g.connect("bag.num", "n.x");
        Run r(g);
        const auto t0 = std::chrono::steady_clock::now();
        CHECK(r.c->configure() == fw::Result::ok && r.c->activate() == fw::Result::ok);
        CHECK(r.done());
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        CHECK(all().size() == 11);
        r.c->shutdown();
        return ms;
    };
    const auto normal = play("1.0"), half = play("0.5"), fast = play("4.0");
    std::printf("  real-time replay of 200 ms: rate 1 %lld ms, rate 0.5 %lld ms, rate 4 %lld ms\n",
                static_cast<long long>(normal), static_cast<long long>(half), static_cast<long long>(fast));
    CHECK(normal >= 190 && normal < 400);
    CHECK(half >= 390 && half < 700);
    CHECK(fast >= 45 && fast < 150);
}

TEST_CASE(configure_errors) {
    const auto f = dir() + "/err.mcap";
    {
        Bag b(f);
        b.channel("/num", "std_msgs/msg/Float64");
        b.channel("/pose", "geometry_msgs/msg/PoseStamped");
        b.channel("/other", "std_msgs/msg/Int32");
    }
    auto expect = [&](fw::GraphSpec g, const std::string& part) {
        Run r(g);
        CHECK(r.c->configure() == fw::Result::error);
        CHECK(r.log_has(part));
    };
    expect(replay_graph({f}, {}), "topic /num in " + f + " carries std_msgs/msg/Float64, but port 'num' takes std_msgs/msg/Int32");
    auto g = replay_graph({f}, {});
    g.block("bag").ros["num"].topic = "/missing";
    expect(g, "topic /missing (port 'num') is in none of the files; they have: /num, /other, /pose");
    auto v = replay_graph({dir() + "/nofile.mcap"}, {});
    expect(v, "cannot open " + dir() + "/nofile.mcap");
    g.block("bag").ros["num"].topic = "/other";
    {  // the play settings are checked like any parameters (§4.8)
        auto b = g;
        b.connect(settings("bad", "rate: 2\nloop: true\n"), "bag.params");
        expect(b, "unknown key 'loop' in fw::ros::McapPlay");
        auto z = g;
        z.connect(settings("zero", "rate: 0\n"), "bag.params");
        expect(z, "/rate: 0 is outside RANGE(0.001, 1000)");
    }
    // A tap recorded through its VIEW cannot be replayed into the type
    const auto t = dir() + "/view.mcap";
    {
        Bag b(t);
        b.channel("/fw/tap/a/b/c", "geometry_msgs/msg/PoseStamped", {{"fw_tap", "1"}, {"fw_view", "1"}, {"fw_type", "x/Pose2"}});
        b.channel("/num", "std_msgs/msg/Int32");
    }
    auto w = replay_graph({t}, {});
    w.block("bag").ros["pose"].topic = "/fw/tap/a/b/c";
    expect(w, "is a tap of x/Pose2 recorded through its VIEW (geometry_msgs/msg/PoseStamped), which cannot be turned back into it");
    // Envelopes without a recorded definition: the layout cannot be told, so it is not guessed
    const auto n = dir() + "/nodef.mcap";
    {
        Bag b(n);
        b.channel("/fw/a/r/y", fw::ros::kEnvelopeType);
        b.channel("/pose", "geometry_msgs/msg/PoseStamped");
    }
    auto u = replay_graph({n}, {});
    u.block("bag").ros["num"].topic = "/fw/a/r/y";
    expect(u, "carries fw envelopes without a message definition");
}

TEST_CASE(load_errors) {
    auto errors = [](const fw::GraphSpec& g) { return fw::Container(g, {nullptr, {}}).validate().errors; };
    auto has = [](const std::vector<std::string>& v, const std::string& part) {
        for (const auto& s : v)
            if (s.find(part) != std::string::npos) return true;
        std::printf("  missing: %s\n", part.c_str());
        for (const auto& s : v) std::printf("    have: %s\n", s.c_str());
        return false;
    };
    auto g = replay_graph({"/x.mcap"}, {});
    g.use_sim_time = false;
    g.block("bag").ros.erase("pose");
    g.add("bag2", "other_bag");
    g.block("bag2").files = {"/y.mcap"};
    g.block("bag2").ros["num"].topic = "/num";
    const auto e = errors(g);
    CHECK(has(e, "block 'bag': an mcap driver needs use_sim_time: true"));
    CHECK(has(e, "block 'bag': port 'pose' is not bound to a topic"));
    CHECK(has(e, "the graph has 2 mcap drivers ('bag', 'bag2'); use one, with file: [a.mcap, b.mcap] for several files"));
}

TEST_CASE(clock_reaches_ros) {
    // Through the ROS boundary: /clock is published and the node's own clock follows at once
    clear();
    const auto f = dir() + "/clock.mcap";
    {
        Bag b(f);
        const auto num = b.channel("/num", "std_msgs/msg/Int32");
        for (int k = 1; k <= 5; ++k) b.add(num, i32(k), 500 * S + k * S, 0);
    }
    fw::GraphSpec g;
    g.use_sim_time = true;
    g.root = dir();
    g.box("rb");
    g.add("bag", "other_bag", "rb").add("n", "num_sink", "rb");
    g.block("bag").files = {f};
    g.connect(settings("lossless5", "lossless: true\n"), "bag.params");
    g.block("bag").ros["num"].topic = "/num";
    g.connect("bag.num", "n.x");
    rclcpp::NodeOptions o;
    o.parameter_overrides({rclcpp::Parameter("use_sim_time", true)});
    auto box = std::make_shared<fw::ros::BoxNode>(g, "rb", o);
    auto ext = std::make_shared<rclcpp::Node>("clock_watch");
    std::atomic<std::int64_t> last{0};
    auto sub = ext->create_subscription<rosgraph_msgs::msg::Clock>(
        "/clock", rclcpp::ClockQoS(), [&](rosgraph_msgs::msg::Clock::ConstSharedPtr m) { last = rclcpp::Time(m->clock).nanoseconds(); });
    rclcpp::executors::MultiThreadedExecutor exec(rclcpp::ExecutorOptions(), 2);
    exec.add_node(box->get_node_base_interface());
    exec.add_node(ext);
    std::thread th([&] { exec.spin(); });
    std::this_thread::sleep_for(300ms);  // let the subscription match first
    CHECK(box->configure().id() == lifecycle_msgs::msg::State::PRIMARY_STATE_INACTIVE);
    CHECK(box->activate().id() == lifecycle_msgs::msg::State::PRIMARY_STATE_ACTIVE);
    const auto end = std::chrono::steady_clock::now() + 5s;
    while (!box->box().eos_done() && std::chrono::steady_clock::now() < end) std::this_thread::sleep_for(5ms);
    CHECK(box->box().eos_done() && all().size() == 5);
    CHECK(box->get_clock()->now().nanoseconds() == static_cast<std::int64_t>(505 * S));
    const auto wait = std::chrono::steady_clock::now() + 3s;
    while (last != static_cast<std::int64_t>(505 * S) && std::chrono::steady_clock::now() < wait) std::this_thread::sleep_for(5ms);
    CHECK(last == static_cast<std::int64_t>(505 * S));
    box->shutdown();
    exec.cancel();
    th.join();
}

// Another /clock on the domain (a second replay, say): the box says so once, naming who publishes it
std::mutex g_log_mu;
std::string g_log;
void keep_log(const rcutils_log_location_t*, int, const char*, rcutils_time_point_value_t, const char* format, va_list* args) {
    char b[1024];
    va_list a;
    va_copy(a, *args);
    std::vsnprintf(b, sizeof b, format, a);
    va_end(a);
    std::lock_guard<std::mutex> lk(g_log_mu);
    g_log += b;
    g_log += "\n";
}

TEST_CASE(another_clock_is_said) {
    clear();
    const auto f = dir() + "/clock2.mcap";
    {
        Bag b(f);
        const auto num = b.channel("/num", "std_msgs/msg/Int32");
        for (int k = 1; k <= 5; ++k) b.add(num, i32(k), 600 * S + k * S, 0);
    }
    fw::GraphSpec g;
    g.use_sim_time = true;
    g.root = dir();
    g.box("rc");
    g.add("bag", "other_bag", "rc").add("n", "num_sink", "rc");
    g.block("bag").files = {f};
    g.connect(settings("lossless6", "lossless: true\n"), "bag.params");
    g.block("bag").ros["num"].topic = "/num";
    g.connect("bag.num", "n.x");
    rclcpp::NodeOptions o;
    o.parameter_overrides({rclcpp::Parameter("use_sim_time", true)});
    auto box = std::make_shared<fw::ros::BoxNode>(g, "rc", o);
    auto other = std::make_shared<rclcpp::Node>("other_replay");
    auto pub = other->create_publisher<rosgraph_msgs::msg::Clock>("/clock", rclcpp::ClockQoS());
    const auto old = rcutils_logging_get_output_handler();
    rcutils_logging_set_output_handler(keep_log);
    rclcpp::executors::MultiThreadedExecutor exec(rclcpp::ExecutorOptions(), 2);
    exec.add_node(box->get_node_base_interface());
    exec.add_node(other);
    std::thread th([&] { exec.spin(); });
    std::this_thread::sleep_for(2100ms);  // discovery, and the 2 s between looks (clock_reaches_ros looked last)
    CHECK(box->configure().id() == lifecycle_msgs::msg::State::PRIMARY_STATE_INACTIVE);
    CHECK(box->activate().id() == lifecycle_msgs::msg::State::PRIMARY_STATE_ACTIVE);
    const auto end = std::chrono::steady_clock::now() + 5s;
    while (!box->box().eos_done() && std::chrono::steady_clock::now() < end) std::this_thread::sleep_for(5ms);
    CHECK(box->box().eos_done());
    rcutils_logging_set_output_handler(old);
    {
        std::lock_guard<std::mutex> lk(g_log_mu);
        CHECK(g_log.find("another node publishes /clock on this ROS domain (/other_replay)") != std::string::npos);
        if (g_log.find("another node publishes /clock") == std::string::npos) std::printf("    log: %s\n", g_log.c_str());
    }
    box->shutdown();
    exec.cancel();
    th.join();
}

// §4.10: a recording's open chunk is written once it is older than the age asked (BoxNode: 1 s), so a box that ends
// abnormally keeps what it recorded until then; without it a recording with little data is lost whole (an mcap
// chunk is written when 768 KB are in it)
TEST_CASE(a_cut_off_recording_keeps_what_was_brought_to_the_file) {
    const auto path = dir() + "/cut.mcap";
    fw::ros::TapRecorder tr(path, "tb", {});
    fw::TapEndpoint ep{"z", "out", "/fw/tap/tb/z/out", "geometry_msgs/msg/PoseStamped", "geometry_msgs/msg/PoseStamped"};
    auto write = [&](int k) {
        rclcpp::SerializedMessage s;
        const auto p = pose(k, 0);
        rclcpp::Serialization<PoseStamped>().serialize_message(&p, &s);
        tr.write(0, ep, k * S, k * S, s.get_rcl_serialized_message().buffer, s.get_rcl_serialized_message().buffer_length);
    };
    // The file as it would be left if the process ended now, recovered as fw rec recover does
    int n = 0;
    auto left = [&] {
        const auto copy = dir() + "/cut-" + std::to_string(++n) + ".mcap.partial";
        fs::copy_file(path + ".partial", copy);
        return fw::rec::recover(copy).messages;  // (nothing of it in the file yet: an error, and no message)
    };
    for (int k = 1; k <= 3; ++k) write(k);
    CHECK(tr.flush_older(std::chrono::hours(1)));  // not that old yet: the chunk stays open, still to be written
    CHECK(left() == 0);
    CHECK(!tr.flush_older(std::chrono::nanoseconds(0)));  // written: nothing held (the tap thread stops ticking)
    CHECK(left() == 3);
    CHECK(!tr.flush_older(std::chrono::nanoseconds(0)));  // nothing new: nothing happens
    for (int k = 4; k <= 5; ++k) write(k);
    CHECK(left() == 3);
    CHECK(!tr.flush_older(std::chrono::nanoseconds(0)));
    CHECK(left() == 5);
    tr.close();
    CHECK(fs::exists(path) && !fs::exists(path + ".partial"));
}

int main(int argc, char** argv) {
    rclcpp::init(argc, argv);
    fw::register_config_source();  // play settings are config:// connections in graphs built in code (§4.8)
    const int r = fwtest::run_all();
    rclcpp::shutdown();
    fs::remove_all(dir());
    return r;
}
