// Taps in the core: the tap queue and thread, the sink interface the ROS layer uses, idle vs quiescent,
// deactivate, set_tap and the reasons an output cannot be tapped. Runs without ROS: the .msg form, view and
// codecs of int ports are faked by copying registered descriptors.

#include <malloc.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

#include "box_test.hpp"
#include "check.hpp"
#include "fw/fw.hpp"
#include "../src/tap_ring.hpp"

using namespace std::chrono_literals;

namespace {

using fwtest::Logs;

void relay(const int& x, int& y) { y = x + 1; }
std::atomic<int> drv_n{0};
void counter_drv(fw::DriverContext& ctx) {
    for (int i = 1; i <= drv_n && ctx.ok(); ++i) ctx.emit("out", i, fw::Time{i * 100});
    while (ctx.sleep_for(5ms)) {}
}

}  // namespace

FW_REGISTER_ALGORITHM(relay, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))), OUTPUTS(("y", int)));
FW_REGISTER_DRIVER(counter_drv, OUTPUTS(("out", int)));

namespace {

std::size_t int_to_cdr(const void* p, const fw::Time*, fw::WireCodec::Place place, void* ctx) {
    return fw::place_bytes(place, ctx, p, sizeof(int));
}
std::size_t view_to_cdr(const void* p, const fw::Time*, fw::WireCodec::Place place, void* ctx) {  // the view doubles it
    const int v = *static_cast<const int*>(p) * 2;
    if (v == 2 * 13) throw std::runtime_error("unlucky");
    return fw::place_bytes(place, ctx, &v, sizeof v);
}
std::size_t sized_to_cdr(const void* p, const fw::Time*, fw::WireCodec::Place place, void* ctx) {  // that many bytes
    const auto size = static_cast<std::size_t>(*static_cast<const int*>(p));
    std::memset(place(ctx, size), 7, size);
    return size;
}
std::shared_ptr<void> no_from_cdr(const std::uint8_t*, std::size_t, fw::Time*) { return nullptr; }
const fw::WireCodec int_codec{&int_to_cdr, &no_from_cdr};
const fw::WireCodec view_codec{&view_to_cdr, &no_from_cdr};
const fw::WireCodec sized_codec{&sized_to_cdr, &no_from_cdr};

// relay_w / counter_drv_w: a .msg form; relay_v: a view; relay_n: a .msg form but no codec (built without ROS)
struct Wired {
    Wired() {
        auto& reg = fw::Registry::instance();
        for (const char* base : {"relay", "counter_drv"}) {
            auto d = *reg.find(base);
            d.name = std::string(base) + "_w";
            for (auto& p : d.inputs) p.wire = "test_msgs/msg/Int", p.codec = &int_codec;
            for (auto& p : d.outputs) p.wire = "test_msgs/msg/Int", p.codec = &int_codec;
            reg.add(d);
        }
        auto v = *reg.find("relay");
        v.name = "relay_v";
        v.outputs[0].view = "test_msgs/msg/View";
        v.outputs[0].view_codec = &view_codec;
        reg.add(v);
        v.name = "relay_s";
        v.outputs[0].view_codec = &sized_codec;
        reg.add(v);
        auto n = *reg.find("relay");
        n.name = "relay_n";
        n.outputs[0].wire = "test_msgs/msg/Int";
        reg.add(n);
    }
};
Wired wired;

bool has(const std::vector<std::string>& v, const std::string& part) {
    for (const auto& s : v)
        if (s.find(part) != std::string::npos) return true;
    std::printf("  missing: %s\n", part.c_str());
    for (const auto& s : v) std::printf("    have: %s\n", s.c_str());
    return false;
}

// Collects what the tap thread hands over; optionally holds it until opened
struct Sink {
    std::mutex mu;
    std::condition_variable cv;
    bool open = true;
    std::vector<std::tuple<std::size_t, fw::TapEndpoint, std::int64_t, int>> got;  // index, endpoint, stamp, value
    std::atomic<bool> fail{false};
    std::function<void(std::size_t, const fw::TapEndpoint&, const fw::AnyMsg&, const std::uint8_t*, std::size_t)> fn() {
        return [this](std::size_t i, const fw::TapEndpoint& ep, const fw::AnyMsg& m, const std::uint8_t* d,
                      std::size_t n) {
            std::unique_lock<std::mutex> lk(mu);
            cv.wait(lk, [this] { return open; });
            if (fail) throw std::runtime_error("disk full");
            int v = 0;
            if (n == sizeof(int)) std::memcpy(&v, d, sizeof(int));
            got.emplace_back(i, ep, m.stamp.ns, v);
        };
    }
    void set_open(bool o) {
        {
            std::lock_guard<std::mutex> lk(mu);
            open = o;
        }
        cv.notify_all();
    }
    std::size_t size() {
        std::lock_guard<std::mutex> lk(mu);
        return got.size();
    }
};

fw::Container::Options options(Logs& logs, Sink& sink) {
    fw::Container::Options o{nullptr, logs.sink()};
    o.tap_sink = sink.fn();
    return o;
}

fw::GraphSpec chain() {
    fw::GraphSpec g;
    g.root = "/tmp/fw-taps";
    g.box("b").tap_record = true;
    g.add("r", "relay_w", "b").add("v", "relay_v", "b");
    g.connect("r.y", "v.x");
    return g;
}

const fw::TapStats* tap_stats(const fw::BoxStats& s, const std::string& block) {
    for (const auto& t : s.taps)
        if (t.block == block) return &t;
    return nullptr;
}

}  // namespace

TEST_CASE(tap_ring_many_senders) {
    // Lock-free tap queue: every item arrives once, each sender's items in order
    constexpr int kSenders = 8, kEach = 20000;
    fw::internal::TapRing<std::pair<int, int>> ring;
    ring.reset(64);
    std::atomic<int> refused{0};
    std::vector<std::thread> senders;
    for (int t = 0; t < kSenders; ++t)
        senders.emplace_back([&, t] {
            for (int k = 0; k < kEach; ++k)
                while (!ring.push({t, k})) {  // full: the consumer catches up
                    ++refused;
                    std::this_thread::yield();
                }
        });
    std::vector<int> next(kSenders, 0);
    bool ordered = true;
    std::uint64_t expected_pos = 0;
    for (int got = 0; got < kSenders * kEach;) {
        std::pair<int, int> v;
        std::uint64_t pos = 0;
        if (!ring.pop(v, pos)) continue;
        ordered = ordered && v.second == next[v.first] && pos == expected_pos;
        ++next[v.first];
        ++expected_pos;
        ++got;
    }
    for (auto& th : senders) th.join();
    CHECK(ordered);
    for (int t = 0; t < kSenders; ++t) CHECK(next[t] == kEach);
    std::pair<int, int> v;
    std::uint64_t pos = 0;
    CHECK(!ring.pop(v, pos) && !ring.ready() && ring.tail() == static_cast<std::uint64_t>(kSenders * kEach));
}

TEST_CASE(tap_ring_full_refuses_without_waiting) {
    // The consumer does not run: exactly capacity items are taken, the rest refused at once; one slot works too
    for (std::size_t cap : {std::size_t{1}, std::size_t{5}}) {
        fw::internal::TapRing<int> ring;
        ring.reset(cap);
        std::atomic<int> taken{0}, refused{0};
        std::vector<std::thread> senders;
        for (int t = 0; t < 4; ++t)
            senders.emplace_back([&] {
                for (int k = 0; k < 10; ++k) (ring.push(int{k}) ? taken : refused)++;
            });
        for (auto& th : senders) th.join();
        CHECK(taken == static_cast<int>(cap) && refused == 40 - static_cast<int>(cap));
        int v = 0;
        std::uint64_t pos = 0;
        for (std::size_t i = 0; i < cap; ++i) CHECK(ring.pop(v, pos) && pos == i);
        CHECK(!ring.pop(v, pos));
        CHECK(ring.push(7) && ring.pop(v, pos) && v == 7 && pos == cap);  // the next lap
    }
}

TEST_CASE(graph_taps_record_and_publish_in_order) {
    Logs logs;
    Sink sink;
    auto g = chain();
    g.tap("r.y", true, true).tap("v.y", false, true);
    fw::Container c(g, options(logs, sink));
    CHECK(c.configure() == fw::Result::ok);
    const auto eps = c.taps();
    CHECK(eps.size() == 2 && eps[0].topic == "/fw/tap/b/r/y" && eps[0].schema == "test_msgs/msg/Int" && !eps[0].view &&
          eps[0].record && eps[0].publish && eps[0].type == "fw/int32");
    CHECK(eps.size() == 2 && eps[1].topic == "/fw/tap/b/v/y" && eps[1].schema == "test_msgs/msg/View" && eps[1].view &&
          !eps[1].record);
    CHECK(c.activate() == fw::Result::ok);
    for (int k = 0; k < 20; ++k) c.push("r.x", fw::make_msg(k, fw::Time{1000 + k}));
    CHECK(c.wait_idle(2s));
    {
        std::lock_guard<std::mutex> lk(sink.mu);
        std::vector<int> r, v;
        std::vector<std::int64_t> rs;
        for (const auto& [i, ep, stamp, val] : sink.got) {
            if (i == 0) r.push_back(val), rs.push_back(stamp);
            else v.push_back(val);
        }
        std::vector<int> er, ev;
        std::vector<std::int64_t> es;
        for (int k = 0; k < 20; ++k) er.push_back(k + 1), es.push_back(1000 + k);
        for (int k = 0; k < 20; ++k)
            if (k + 2 != 13) ev.push_back(2 * (k + 2));  // the view of 13 throws
        CHECK(r == er && rs == es);                      // in execution order, with the envelope stamp
        CHECK(v == ev);
    }
    const auto s = c.stats();
    const auto* tr = tap_stats(s, "r");
    const auto* tv = tap_stats(s, "v");
    CHECK(tr && tr->queued == 20 && tr->written == 20 && tr->bytes == 20 * sizeof(int) && tr->dropped == 0);
    CHECK(tv && tv->written == 19 && tv->failed == 1);
    CHECK(logs.count("tap 'v.y' failed: unlucky") == 1);
    c.shutdown();
}

TEST_CASE(set_tap_while_running) {
    Logs logs;
    Sink sink;
    fw::Container c(chain(), options(logs, sink));
    CHECK(c.set_tap("r.y", false, true) == "box 'b' is not configured");
    CHECK(c.configure() == fw::Result::ok);
    CHECK(c.taps().empty());
    CHECK(c.activate() == fw::Result::ok);
    c.push("r.x", fw::make_msg(1, fw::Time{1}));
    CHECK(c.wait_idle(1s) && sink.size() == 0);
    CHECK(c.set_tap("r.y", false, true).empty());
    c.push("r.x", fw::make_msg(2, fw::Time{2}));
    CHECK(c.wait_idle(1s) && sink.size() == 1);
    CHECK(c.set_tap("r.y", false, false).empty());  // off
    c.push("r.x", fw::make_msg(3, fw::Time{3}));
    CHECK(c.wait_idle(1s) && sink.size() == 1);
    CHECK(c.taps().size() == 1 && !c.taps()[0].publish);
    CHECK(has({c.set_tap("x.y", true, false)}, "block 'x' is not in box 'b'"));
    CHECK(has({c.set_tap("r.nope", true, false)}, "output 'r.nope' does not exist"));
    c.shutdown();
}

TEST_CASE(tap_problems) {
    auto errors = [](const fw::GraphSpec& g) { return fw::Container(g, {nullptr, {}, "b"}).validate().errors; };
    {
        fw::GraphSpec g;
        g.box("b");
        g.add("p", "relay", "b").add("n", "relay_n", "b").add("r", "relay_w", "b");
        g.tap("p.y", false, true)
            .tap("n.y", false, true)
            .tap("r.y", true, false)
            .tap("q.y", true, true)
            .tap("bad", true, true);
        const auto e = errors(g);
        CHECK(has(e,
                  "tap: output 'p.y' carries the in-process type 'fw/int32' (no .msg form); to tap it, declare a view: "
                  "FW_REGISTER_TYPE(<the type>, \"fw/int32\", VIEW(SomeMsg, &to_msg))"));
        CHECK(has(e, "tap: output 'n.y': block type 'relay_n' was built without ROS 2"));
        CHECK(has(e, "tap: output 'r.y': recording needs tap_record: true, and box 'b' does not set it"));
        CHECK(has(e, "tap 'q.y': unknown block 'q'"));
        CHECK(has(e, "tap 'bad': outputs are written block.port"));
    }
    {
        fw::GraphSpec g;
        g.box("tap");
        g.add("r", "relay_w", "tap");
        CHECK(has(fw::Container(g, {nullptr, {}, "tap"}).validate().errors, "box name 'tap' is reserved"));
    }
    {  // publish only needs no tap_record; set_tap gives the same reasons
        fw::GraphSpec g;
        g.box("b");
        g.add("r", "relay_w", "b").add("p", "relay", "b");
        g.tap("r.y", false, true);
        CHECK(errors(g).empty());
        fw::Container c(g, {nullptr, {}, "b"});
        CHECK(c.configure() == fw::Result::ok);
        CHECK(has({c.set_tap("r.y", true, true)}, "recording needs tap_record: true"));
        CHECK(has({c.set_tap("p.y", false, true)}, "carries the in-process type 'fw/int32'"));
        c.shutdown();
    }
}

TEST_CASE(full_tap_queue_drops_without_blocking) {
    Logs logs;
    Sink sink;
    sink.set_open(false);  // the recorder is stuck
    auto g = chain();
    g.box("b").tap_queue = 4;
    g.tap("r.y", false, true);
    fw::Container c(g, options(logs, sink));
    CHECK(c.configure() == fw::Result::ok);
    CHECK(c.activate() == fw::Result::ok);
    for (int k = 0; k < 30; ++k) c.push("r.x", fw::make_msg(k, fw::Time{k}));
    CHECK(c.wait_quiescent(2s));  // the data flow is not held back by the tap
    CHECK(!c.wait_idle(50ms));    // ... but the box is not idle while tapped messages wait
    const auto s = c.stats();
    const auto* t = tap_stats(s, "r");
    // at most one in the sink and 4 queued; the rest dropped
    CHECK(t && t->queued + t->dropped == 30 && t->queued >= 4 && t->queued <= 5);
    CHECK(logs.count("the tap queue (tap_queue 4) is full") == 1);
    sink.set_open(true);
    CHECK(c.wait_idle(2s) && t && sink.size() == t->queued);
    c.shutdown();
}

TEST_CASE(deactivate_does_not_wait_forever_for_taps) {
    Logs logs;
    Sink sink;
    sink.set_open(false);
    auto g = chain();
    g.box("b").stop_timeout = 200ms;
    g.tap("r.y", false, true);
    fw::Container c(g, options(logs, sink));
    CHECK(c.configure() == fw::Result::ok);
    CHECK(c.activate() == fw::Result::ok);
    for (int k = 0; k < 5; ++k) c.push("r.x", fw::make_msg(k, fw::Time{k}));
    CHECK(c.wait_quiescent(1s));
    const auto t0 = std::chrono::steady_clock::now();
    CHECK(c.deactivate() == fw::Result::ok);  // not restart_required: taps are observation, not data
    CHECK(std::chrono::steady_clock::now() - t0 < 1s);
    // The tap thread drops the rest once the one it is writing finishes (deactivate does not wait for it)
    sink.set_open(true);
    CHECK(c.wait_idle(1s));
    CHECK(logs.count("deactivate: 4 tapped message(s) were not recorded within stop_timeout and were dropped") == 1);
    const auto s = c.stats();
    const auto* t = tap_stats(s, "r");
    CHECK(t && t->dropped == 4 && t->queued == 5 && t->written == 1);
    CHECK(c.cleanup() == fw::Result::ok);
    c.shutdown();
}

TEST_CASE(sink_failures_and_driver_outputs) {
    Logs logs;
    Sink sink;
    sink.fail = true;
    drv_n = 3;
    fw::GraphSpec g;
    g.box("b");
    g.add("d", "counter_drv_w", "b");
    g.tap("d.out", false, true);
    fw::Container c(g, options(logs, sink));
    CHECK(c.configure() == fw::Result::ok);
    CHECK(c.activate() == fw::Result::ok);
    CHECK([&] {
        for (int k = 0; k < 200; ++k) {
            const auto s = c.stats();
            const auto* t = tap_stats(s, "d");
            if (t && t->failed == 3) return true;
            std::this_thread::sleep_for(5ms);
        }
        return false;
    }());
    CHECK(logs.count("tap 'd.out' failed: disk full") == 1);
    c.shutdown();
}

#if !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)  // they have an allocator of their own
// What a large message was serialized into stays for the next one, not for good
TEST_CASE(the_buffer_of_a_large_message_is_given_back) {
    Logs logs;
    Sink sink;
    fw::GraphSpec g;
    g.box("b");
    g.add("r", "relay_s", "b");
    g.tap("r.y", false, true);
    fw::Container c(g, options(logs, sink));
    CHECK(c.configure() == fw::Result::ok);
    CHECK(c.activate() == fw::Result::ok);
    const auto send = [&](int size) {
        c.push("r.x", fw::make_msg(size - 1, fw::Time{1}));
        CHECK(c.wait_idle(5s));
    };
    const auto in_use = [] {
        const auto m = mallinfo2();
        return m.uordblks + m.hblkhd;
    };
    constexpr std::size_t large = 16 << 20, little = 1 << 20;
    send(1000);
    const std::size_t before = in_use();
    for (int i = 0; i < 3; ++i) {
        send(static_cast<int>(large));
        CHECK(in_use() >= before + large);
        send(1000);
    }
    CHECK(sink.size() == 7);
    bool given = false;
    for (int k = 0; k < 500 && !given; ++k) {
        given = in_use() < before + little;
        std::this_thread::sleep_for(10ms);
    }
    CHECK(given);
    send(1000);
    CHECK(sink.size() == 8 && tap_stats(c.stats(), "r")->failed == 0);
    c.shutdown();
}
#endif

int main() { fwtest::exit_leaving_threads(fwtest::run_all()); }
