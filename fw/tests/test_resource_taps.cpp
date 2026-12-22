// Resource taps: a resource sampled every period on the ROS clock while active, on the tap thread;
// unchanged ones skipped; the stamp of the write that made it; a final sample when the resource ends; versioned
// pins without blocking, writer_pref takes a FIFO read lock (a COW type only for an O(1) copy); set_resource_tap;
// the reasons a resource cannot be tapped. Runs without ROS: the .msg form and view codecs are faked.

#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

#include <unistd.h>

#include "check.hpp"
#include "fw/fw.hpp"

using namespace std::chrono_literals;

struct Counter {
    int n = 0;
};
FW_REGISTER_TYPE(Counter, "test/Counter");
using Grid = fw::TiledMap<int, int>;
FW_REGISTER_TYPE(Grid, "test/Grid");
struct Opaque {
    int n = 0;
};
FW_REGISTER_TYPE(Opaque, "test/Opaque");

namespace {

class TestClock final : public fw::Clock {
public:
    fw::Time now() const override { return fw::Time{t.load()}; }
    bool simulated() const override { return true; }
    std::atomic<std::int64_t> t{1};
};

void bump(const int& x, fw::Write<Counter> c) { c->n += x; }
void grow(const int& x, fw::Write<Grid> g) { g->edit(x).set(x); }
void opaque(const int&, fw::Write<Opaque>) {}
void use_file(const int&, const fw::File&) {}
std::atomic<int> drv_n{0};
void feed(fw::DriverContext& ctx) {
    for (int i = 1; i <= drv_n && ctx.ok(); ++i) ctx.emit("out", 1, fw::Time{i * 100});
    ctx.eos();
}

}  // namespace

FW_REGISTER_ALGORITHM(bump, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))), RESOURCES(("c", Counter, write)));
FW_REGISTER_ALGORITHM(grow, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))), RESOURCES(("g", Grid, write)));
FW_REGISTER_ALGORITHM(opaque, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))), RESOURCES(("o", Opaque, write)));
FW_REGISTER_ALGORITHM(use_file, INPUTS(("x", int, trigger)), RESOURCES(("f", fw::File, read)));
FW_REGISTER_DRIVER(feed, OUTPUTS(("out", int)));

namespace {

std::atomic<int> slow_ms{0};  // the conversion takes this long
void counter_to_cdr(const void* p, const fw::Time*, fw::WireCodec::Sink sink, void* ctx) {
    if (const int ms = slow_ms.load()) std::this_thread::sleep_for(std::chrono::milliseconds(ms));
    const int v = static_cast<const Counter*>(p)->n;
    sink(ctx, reinterpret_cast<const std::uint8_t*>(&v), sizeof(int));
}
void grid_view_to_cdr(const void* p, const fw::Time*, fw::WireCodec::Sink sink, void* ctx) {  // the view: its size
    if (const int ms = slow_ms.load()) std::this_thread::sleep_for(std::chrono::milliseconds(ms));
    const int v = static_cast<int>(static_cast<const Grid*>(p)->size());
    sink(ctx, reinterpret_cast<const std::uint8_t*>(&v), sizeof(int));
}
std::shared_ptr<void> no_from_cdr(const std::uint8_t*, std::size_t, fw::Time*) { return nullptr; }
const fw::WireCodec counter_codec{&counter_to_cdr, &no_from_cdr};
const fw::WireCodec grid_view_codec{&grid_view_to_cdr, &no_from_cdr};

// bump_w: Counter has a .msg form; grow_v: Grid has a view (the resource nodes take them from these ports)
struct Wired {
    Wired() {
        auto& reg = fw::Registry::instance();
        auto b = *reg.find("bump");
        b.name = "bump_w";
        b.resources[0].wire = "test_msgs/msg/Int";
        b.resources[0].codec = &counter_codec;
        reg.add(b);
        auto g = *reg.find("grow");
        g.name = "grow_v";
        g.resources[0].view = "test_msgs/msg/Size";
        g.resources[0].view_codec = &grid_view_codec;
        reg.add(g);
    }
};
Wired wired;

struct Sink {
    std::mutex mu;
    std::vector<std::tuple<fw::TapEndpoint, std::int64_t, int>> got;  // endpoint, stamp, value
    std::function<void(std::size_t, const fw::TapEndpoint&, const fw::AnyMsg&, const std::uint8_t*, std::size_t)> fn() {
        return
            [this](std::size_t, const fw::TapEndpoint& ep, const fw::AnyMsg& m, const std::uint8_t* d, std::size_t n) {
                int v = 0;
                if (n == sizeof(int)) std::memcpy(&v, d, sizeof(int));
                std::lock_guard<std::mutex> lk(mu);
                got.emplace_back(ep, m.stamp.ns, v);
            };
    }
    std::vector<int> values() {
        std::lock_guard<std::mutex> lk(mu);
        std::vector<int> v;
        for (const auto& g : got) v.push_back(std::get<2>(g));
        return v;
    }
};

struct Box {
    std::shared_ptr<TestClock> clock = std::make_shared<TestClock>();
    Sink sink;
    std::unique_ptr<fw::Container> c;
    explicit Box(const fw::GraphSpec& g) {
        fw::Container::Options o{clock, [](fw::Severity, const std::string&) {}};
        o.tap_sink = sink.fn();
        c = std::make_unique<fw::Container>(g, o);
    }
    void set(std::int64_t ns) {  // moves simulated time and tells the box, as BoxNode does on /clock
        clock->t = ns;
        c->clock_changed();
    }
};

bool wait_until(const std::function<bool()>& f, std::chrono::milliseconds limit = 3000ms) {
    const auto end = std::chrono::steady_clock::now() + limit;
    while (std::chrono::steady_clock::now() < end) {
        if (f()) return true;
        std::this_thread::sleep_for(2ms);
    }
    return f();
}

bool has(const std::vector<std::string>& v, const std::string& part) {
    for (const auto& s : v)
        if (s.find(part) != std::string::npos) return true;
    std::printf("  missing: %s\n", part.c_str());
    for (const auto& s : v) std::printf("    have: %s\n", s.c_str());
    return false;
}

const fw::TapStats* tap_stats(const fw::BoxStats& s, const std::string& block) {
    for (const auto& t : s.taps)
        if (t.block == block) return &t;
    return nullptr;
}

constexpr std::int64_t kMs = 1000000;

fw::GraphSpec counter_graph(bool versioned_grid = false) {
    fw::GraphSpec g;
    g.box("b").tap_record = true;
    g.root = "/tmp/fw-resource-taps";
    g.box("b").resources["cnt"].type = "test/Counter";
    g.box("b").resources["grid"].type = "test/Grid";
    g.box("b").resources["grid"].versioned = versioned_grid;
    g.add("u", "bump_w", "b").add("w", "grow_v", "b");
    g.connect("cnt", "u.c").connect("grid", "w.g");
    return g;
}

}  // namespace

TEST_CASE(samples_on_the_ros_clock_skip_unchanged_and_carry_the_write_stamp) {
    auto g = counter_graph();
    g.tap_resource("cnt", 10ms, true, true);
    Box b(g);
    CHECK(b.c->validate().ok());
    CHECK(b.c->configure() == fw::Result::ok);
    const auto eps = b.c->taps();
    CHECK(eps.size() == 1 && eps[0].topic == "/fw/tap/b/cnt" && eps[0].resource && eps[0].port.empty() &&
          eps[0].schema == "test_msgs/msg/Int" && eps[0].period == 10ms && eps[0].type == "test/Counter");
    CHECK(b.c->activate() == fw::Result::ok);
    b.set(5 * kMs);  // the schedule started at activate (the clock at 1 ns): first sample at 10 ms
    b.c->push("u.x", fw::make_msg(2, fw::Time{111}));
    b.c->push("u.x", fw::make_msg(3, fw::Time{222}));
    CHECK(b.c->wait_quiescent(2s));
    std::this_thread::sleep_for(30ms);
    CHECK(b.sink.values().empty());  // simulated time has not moved: no sample
    b.set(16 * kMs);
    CHECK(wait_until([&] { return b.sink.values().size() == 1; }));
    {
        std::lock_guard<std::mutex> lk(b.sink.mu);
        CHECK(std::get<2>(b.sink.got[0]) == 5 && std::get<1>(b.sink.got[0]) == 222);  // the stamp of the last write
        CHECK(std::get<0>(b.sink.got[0]).record && std::get<0>(b.sink.got[0]).publish);
    }
    b.set(27 * kMs);  // unchanged: skipped
    CHECK(wait_until([&] {
        const auto st = b.c->stats();
        const auto* t = tap_stats(st, "cnt");
        return t && t->unchanged == 1;
    }));
    b.set(100 * kMs);  // missed samples are skipped: one more sample time, still unchanged
    CHECK(wait_until([&] {
        const auto st = b.c->stats();
        const auto* t = tap_stats(st, "cnt");
        return t && t->unchanged == 2;
    }));
    b.c->push("u.x", fw::make_msg(4, fw::Time{333}));
    CHECK(b.c->wait_quiescent(2s));
    b.set(111 * kMs);
    CHECK(wait_until([&] { return b.sink.values().size() == 2; }));
    CHECK(b.sink.values().back() == 9);
    b.set(50 * kMs);                     // back in time: the schedule starts again, at 60 ms
    std::this_thread::sleep_for(100ms);  // the timer sees 50 ms on its own (kicks close together are seen once)
    b.c->push("u.x", fw::make_msg(1, fw::Time{444}));
    CHECK(b.c->wait_quiescent(2s));
    b.set(55 * kMs);
    std::this_thread::sleep_for(30ms);
    CHECK(b.sink.values().size() == 2);
    b.set(61 * kMs);
    CHECK(wait_until([&] { return b.sink.values().size() == 3; }));
    const auto s = b.c->stats();
    const auto* t = tap_stats(s, "cnt");
    CHECK(t && t->sampled == 3 && t->unchanged == 2 && t->written == 3 && t->bytes == 3 * sizeof(int) &&
          t->port.empty());
    // Not sampled while inactive
    CHECK(b.c->deactivate() == fw::Result::ok);
    b.c->push("u.x", fw::make_msg(1, fw::Time{555}));
    b.set(500 * kMs);
    std::this_thread::sleep_for(30ms);
    CHECK(b.sink.values().size() == 3);
    b.c->shutdown();
}

TEST_CASE(the_final_state_is_sampled_when_the_resource_ends) {
    fw::GraphSpec g;
    g.root = "/tmp/fw-resource-taps";
    g.box("b").resources["cnt"].type = "test/Counter";
    g.add("d", "feed", "b").add("u", "bump_w", "b");
    g.connect("d.out", "u.x").connect("cnt", "u.c");
    g.tap_resource("cnt", 1h, false, true);  // never due: only the final sample
    drv_n = 7;
    Box b(g);
    CHECK(b.c->validate().ok());
    CHECK(b.c->configure() == fw::Result::ok && b.c->activate() == fw::Result::ok);
    b.set(10 * kMs);
    CHECK(wait_until([&] { return b.c->eos_done(); }));
    CHECK(b.c->wait_idle(2s));  // the final sample is work of the box
    CHECK(b.sink.values() == std::vector<int>{7});
    {
        std::lock_guard<std::mutex> lk(b.sink.mu);
        CHECK(std::get<1>(b.sink.got[0]) == 700);
    }
    b.c->shutdown();
}

TEST_CASE(versioned_and_cow_samples_do_not_hold_writers_others_do) {
    for (int mode = 0; mode < 3; ++mode) {  // 0: versioned Grid, 1: writer_pref Grid (COW), 2: writer_pref Counter
        auto g = counter_graph(mode == 0);
        const std::string res = mode == 2 ? "cnt" : "grid";
        g.tap_resource(res, 10ms, false, true);
        Box b(g);
        CHECK(b.c->configure() == fw::Result::ok && b.c->activate() == fw::Result::ok);
        b.set(5 * kMs);
        const std::string in = mode == 2 ? "u.x" : "w.x";
        b.c->push(in, fw::make_msg(1, fw::Time{1}));
        CHECK(b.c->wait_quiescent(2s));
        slow_ms = 300;
        b.set(20 * kMs);  // a slow sample starts
        CHECK(wait_until([&] {
            const auto st = b.c->stats();
            const auto* t = tap_stats(st, res);
            return t && t->queued == 1;
        }));
        std::this_thread::sleep_for(50ms);  // the conversion is running
        const auto t0 = std::chrono::steady_clock::now();
        b.c->push(in, fw::make_msg(2, fw::Time{2}));
        CHECK(b.c->wait_quiescent(2s));
        const auto took = std::chrono::steady_clock::now() - t0;
        if (mode < 2) CHECK(took < 150ms);  // the writer did not wait for the sample
        else CHECK(took > 150ms);           // it waited for the read lock held through the conversion
        CHECK(wait_until([&] { return b.sink.values().size() == 1; }));
        slow_ms = 0;
        CHECK(b.sink.values() == std::vector<int>{1});  // the state when sampled
        const auto s = b.c->stats();
        for (const auto& r : s.resources)
            if (r.name == res) CHECK(r.reads >= 1);  // counted as a reader
        b.c->shutdown();
    }
}

TEST_CASE(set_resource_tap_and_problems) {
    {
        auto g = counter_graph();
        Box b(g);
        CHECK(b.c->configure() == fw::Result::ok && b.c->activate() == fw::Result::ok);
        CHECK(b.c->taps().empty());
        CHECK(b.c->set_resource_tap("cnt", false, true, 10ms).empty());
        CHECK(b.c->taps().size() == 1 && b.c->taps()[0].period == 10ms);
        b.set(5 * kMs);
        b.c->push("u.x", fw::make_msg(1, fw::Time{1}));
        CHECK(b.c->wait_quiescent(2s));
        b.set(16 * kMs);
        CHECK(wait_until([&] { return b.sink.values().size() == 1; }));
        CHECK(b.c->set_resource_tap("cnt", false, false, 10ms).empty());  // off
        b.c->push("u.x", fw::make_msg(1, fw::Time{2}));
        CHECK(b.c->wait_quiescent(2s));
        b.set(40 * kMs);
        std::this_thread::sleep_for(30ms);
        CHECK(b.sink.values().size() == 1);
        CHECK(has({b.c->set_resource_tap("nope", false, true, 10ms)}, "box 'b' has no resource of that name"));
        CHECK(has({b.c->set_resource_tap("cnt", false, true, 0ms)}, "period must be greater than 0"));
        b.c->shutdown();
    }
    auto errors = [](const fw::GraphSpec& g) { return fw::Container(g).validate().errors; };
    {
        auto g = counter_graph();
        g.taps.push_back({});
        g.taps.back().resource = "cnt";
        CHECK(has(errors(g), "tap on resource 'cnt': period is required"));
    }
    {
        auto g = counter_graph();
        g.tap_resource("cnt", 0ms, false, true);
        CHECK(has(errors(g), "period must be greater than 0"));
    }
    {
        auto g = counter_graph();
        g.tap_resource("missing", 1s, false, true);
        CHECK(has(errors(g), "tap on resource 'missing': no resource of that name is used in the graph"));
    }
    {
        auto g = counter_graph();
        g.box("b").tap_record = false;
        g.tap_resource("cnt", 1s, true, false);
        CHECK(has(errors(g), "recording needs tap_record: true, and box 'b' does not set it"));
    }
    {
        auto g = counter_graph();
        g.tap("u.x", false, true);
        g.taps.back().period = 1s;
        CHECK(has(errors(g), "period applies to a resource tap"));
        g.taps.back().period.reset();
        g.taps.back().resource = "cnt";
        CHECK(has(errors(g), "a tap names an output or a resource, not both"));
    }
    {
        auto g = counter_graph();
        g.box("b").resources["op"].type = "test/Opaque";
        g.add("o", "opaque", "b").connect("op", "o.o");
        g.tap_resource("op", 1s, false, true);
        CHECK(has(errors(g), "it is the in-process type 'test/Opaque' (no .msg form); to tap it, declare a view"));
    }
    {
        namespace fs = std::filesystem;
        const fs::path root = fs::temp_directory_path() / ("fw_rtap_" + std::to_string(getpid()));
        fs::create_directories(root / "data");
        auto g = counter_graph();
        g.root = root.string();
        g.box("b").resources["db"].plugin = "data://x.db";
        g.add("f", "use_file", "b").connect("db", "f.f");
        g.tap_resource("db", 1s, false, true);
        CHECK(has(errors(g), "tap on resource 'db': it is a fw::File"));
        fs::remove_all(root);
    }
}

int main() { return fwtest::run_all(); }
