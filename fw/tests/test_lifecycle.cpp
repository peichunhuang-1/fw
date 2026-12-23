// A box taken through its states again and again while other threads use it, as the ROS boundary, fw_agent and a panel
// do in a robot: messages come in, statistics are read, taps and streams are turned on and off, somebody waits for it.
// Every transition succeeds and afterwards the box works as a new one; what goes wrong in between without being seen
// is for docker/sanitize.sh.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "box_test.hpp"
#include "check.hpp"
#include "fw/fw.hpp"

using namespace std::chrono_literals;

struct Tally {
    int n = 0;
};
FW_REGISTER_TYPE(Tally, "test/LifecycleTally")

namespace {

std::atomic<int> arrived{0};
std::atomic<bool> fail{false};  // Relay throws now and then

struct Relay {
    int calls = 0;
    void operator()(const int& x, int& y) {
        if (fail && ++calls % 40 == 0) throw std::runtime_error("a bad sample");
        y = x;
    }
};
void gated(const int& x, fw::Optional<const int&> offset, fw::Write<Tally> tally, int& y) {
    ++tally->n;
    y = x + (offset ? *offset : 0);
}
void look(const int&, fw::Read<Tally> tally, int& n) { n = tally->n; }
void ticks(int& out) { out = 1; }
void feed(fw::DriverContext& ctx) {
    for (int i = 0; ctx.sleep_for(1ms); ++i) ctx.emit("out", i, fw::Time{i + 1});
}
void last(const int&) { ++arrived; }

struct Arm {  // a device: read and written in its group's cycle
    int at = 0;
    void read(fw::ReadContext& ctx) { ctx.emit("joints", at, ctx.now()); }
    void write(const int& v) { at = v; }
};
struct Motor {
    void on_cmd(const int& v, fw::Optional<int>& out) { out = v + 1; }
    void safe_stop(fw::StopReason, fw::Optional<int>& out) { out = 0; }
};

void int_to_cdr(const void* p, const fw::Time*, fw::WireCodec::Sink sink, void* ctx) {
    sink(ctx, static_cast<const std::uint8_t*>(p), sizeof(int));
}
std::shared_ptr<void> no_from_cdr(const std::uint8_t*, std::size_t, fw::Time*) { return nullptr; }
const fw::WireCodec int_codec{&int_to_cdr, &no_from_cdr};

}  // namespace

FW_REGISTER_ALGORITHM_CLASS(Relay, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM(gated, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest)), ("offset", int, latest)),
                      RESOURCES(("tally", Tally, write)), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM(look, INPUTS(("x", int, trigger, QUEUE(4, drop_oldest))), RESOURCES(("tally", Tally, read)),
                      OUTPUTS(("n", int)));
FW_REGISTER_ALGORITHM(ticks, OUTPUTS(("out", int)), PERIOD(2ms));
FW_REGISTER_DRIVER(feed, OUTPUTS(("out", int)));
FW_REGISTER_ALGORITHM(last, INPUTS(("x", int, trigger, QUEUE(256, drop_oldest))));
FW_REGISTER_DEVICE(Arm, OUTPUTS(("joints", int)), ON_READ(&Arm::read), ON(("cmd", int, trigger), &Arm::write),
                   PERIOD(5ms));
FW_REGISTER_ALGORITHM_CLASS(Motor, OUTPUTS(("out", int)),
                            ON(("cmd", int, trigger, QUEUE(4, drop_oldest)), &Motor::on_cmd, EMITS("out")),
                            SAFE_STOP(&Motor::safe_stop, EMITS("out")));

namespace {

// One of every kind of part that has its own threads, timers or locks
fw::GraphSpec graph() {
    static const bool once = [] {  // relay's output can be recorded: it has a .msg form
        auto d = *fw::Registry::instance().find("Relay");
        d.name = "RelayWired";
        d.outputs[0].wire = "test_msgs/msg/Int";
        d.outputs[0].codec = &int_codec;
        fw::Registry::instance().add(d);
        return true;
    }();
    (void)once;
    fw::GraphSpec g;
    auto& box = g.box("box");
    box.workers = 4;
    box.resources["tally"].type = "test/LifecycleTally";
    g.add("r", "RelayWired").add("g", "gated").add("l", "look").add("t", "ticks").add("f", "feed").add("k", "last");
    g.add("arm", "Arm").add("m", "Motor");
    g.connect("r.y", "g.x").connect("g.y", "k.x").connect("t.out", "l.x").connect("f.out", "g.offset");
    g.connect("tally", "g.tally").connect("tally", "l.tally");
    g.connect("arm.joints", "m.cmd").connect("m.out", "arm.cmd");
    fw::GraphSpec::Group loop;
    loop.name = "loop";
    loop.period = 3ms;
    loop.blocks = {"arm", "m"};
    g.groups.push_back(loop);
    g.block("r").on_error = fw::OnError::restart;
    g.block("r").restart_backoff = 1ms;
    return g;
}

}  // namespace

TEST_CASE(a_box_taken_through_its_states_while_it_is_used) {
    std::atomic<std::uint64_t> tapped{0}, streamed{0};
    fw::Container::Options o;
    o.log = [](fw::Severity, const std::string&) {};
    o.tap_sink = [&](std::size_t, const fw::TapEndpoint&, const fw::AnyMsg&, const std::uint8_t*, std::size_t) {
        ++tapped;
    };
    fw::Container c(graph(), o);
    fail = true;
    std::atomic<bool> stop{false};
    std::vector<std::thread> users;
    const auto use = [&](const std::function<void(int)>& once) {
        users.emplace_back([&stop, once] {
            for (int i = 0; !stop; ++i) {
                once(i);
                std::this_thread::sleep_for(100us);
            }
        });
    };
    use([&](int i) { (void)c.push("r.x", fw::make_msg(i, fw::Time{i + 1})); });
    use([&](int i) { (void)c.push("g.x", fw::make_msg(i, fw::Time{i + 1})); });
    use([&](int) {
        (void)c.stats();
        (void)c.flow_counts();
        (void)c.state_now();
    });
    use([&](int i) {
        (void)c.set_tap("r.y", false, i % 2 == 0);
        (void)c.taps();
        (void)c.tappables();
    });
    use([&](int i) {
        if (i % 50 == 0) c.set_stream_sink([&](const fw::Container::StreamItem&) { ++streamed; });
        (void)c.set_stream(fw::Container::StreamKind::output, "r.y", i % 3 != 0);
        c.stream_resend(fw::Container::StreamKind::output, "r.y");
        if (i % 50 == 49) c.clear_streams();
        if (i % 50 == 40) c.set_stream_sink(nullptr);
    });
    use([&](int) {  // as the sim target's stepping thread
        (void)c.wait_for_change([&] { return c.settled(c.now()); }, std::chrono::steady_clock::now() + 1ms);
        (void)c.next_due();
        c.clock_changed();
    });
    use([&](int) {
        (void)c.wait_idle(1ms);
        c.wake_waiter();
    });

    std::mt19937 rng(1);
    const auto a_moment = [&] { std::this_thread::sleep_for(std::chrono::microseconds(rng() % 4000)); };
    bool ok = true;
    for (int round = 0; round < 25 && ok; ++round) {
        ok = c.configure() == fw::Result::ok;
        if (round % 5 == 4) a_moment();  // now and then it stays configured for a while
        for (unsigned times = 1 + rng() % 3; times > 0 && ok; --times) {
            ok = c.activate() == fw::Result::ok;
            a_moment();
            ok = c.deactivate() == fw::Result::ok && ok;
        }
        ok = c.cleanup() == fw::Result::ok && ok;
    }
    CHECK(ok);
    CHECK(c.state() == fw::LifecycleState::unconfigured);
    stop = true;
    for (auto& t : users) t.join();
    CHECK(tapped + streamed > 0);

    // As a new one
    fail = false;
    CHECK(c.configure() == fw::Result::ok);
    CHECK(c.activate() == fw::Result::ok);
    arrived = 0;
    for (int i = 0; i < 100; ++i) {
        CHECK(c.push("r.x", fw::make_msg(i, fw::Time{i + 1})) == fw::PushResult::accepted);
        if (i % 20 == 19) std::this_thread::sleep_for(5ms);  // its queues hold 64
    }
    CHECK(fwtest::wait_until([] { return arrived == 100; }));
    const auto s = c.stats();
    bool found = false;
    for (const auto& h : s.handlers)
        if (h.block == "r") found = h.calls == 100 && h.exceptions == 0;
    CHECK(found);  // counted afresh
    CHECK(!s.groups.empty() && s.groups[0].cycles > 0);
    CHECK(s.box_health == fw::Health::ok);
    CHECK(c.shutdown() == fw::Result::ok);
}

// A destroyed box: whatever state it was in, its threads are gone and nothing of it runs any more
TEST_CASE(a_box_destroyed_in_any_state) {
    for (int state = 0; state < 4; ++state) {
        for (int round = 0; round < 5; ++round) {
            fw::Container::Options o;
            o.log = [](fw::Severity, const std::string&) {};
            auto c = std::make_unique<fw::Container>(graph(), o);
            if (state >= 1) CHECK(c->configure() == fw::Result::ok);
            if (state >= 2) CHECK(c->activate() == fw::Result::ok);
            if (state >= 2)
                for (int i = 0; i < 20; ++i) c->push("r.x", fw::make_msg(i, fw::Time{i + 1}));
            if (state == 3) CHECK(c->deactivate() == fw::Result::ok);
            c.reset();
            const int then = arrived;
            std::this_thread::sleep_for(2ms);
            CHECK(arrived == then);
        }
    }
}

int main() { return fwtest::run_all(); }
