// The sim target (sim-protocol.md): blocks outside the run's target are removed with their
// connections; under the sim target a device bound to the world becomes fw/sim/Device (the world's data kept and
// sent when it is read, what it is written published at once), a driver becomes fw/sim/Source (a driver fed by its
// subscriptions), and an actuator's SAFE_STOP still reaches the world. The bindings' checks, and the graph file's sim:
// with its robot.yaml. Runs without ROS: the ports are given a fake .msg form, as in test_ros_io.

#include <algorithm>
#include <atomic>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <tuple>
#include <unistd.h>
#include <vector>

#include "box_test.hpp"
#include "check.hpp"
#include "fw/fw.hpp"
#include "fw/graph_file.hpp"
#include "fw/robot_file.hpp"
#include "fw/robot_hardware.hpp"

using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace {

std::mutex mu;
std::vector<std::string> events;
std::atomic<int> driver_runs{0};

void note(std::string e) {
    std::lock_guard<std::mutex> lk(mu);
    events.push_back(std::move(e));
}
int count(const std::string& e) {
    std::lock_guard<std::mutex> lk(mu);
    return static_cast<int>(std::count(events.begin(), events.end(), e));
}
void reset() {
    std::lock_guard<std::mutex> lk(mu);
    events.clear();
    driver_runs = 0;
}

// A device that reads and writes, with parameters
struct Bus {
    int speed = 0;
    void open(const int&) { note("open"); }
    void read(fw::ReadContext& ctx) { ctx.emit("speed", speed, ctx.now()); }
    void write(const int& v) {
        speed = v;
        note("hw:" + std::to_string(v));
    }
};

// An actuator: sends its command on, 0 to stop
struct Act {
    void on_cmd(const int& v, fw::Optional<int>& out) { out = v; }
    void safe_stop(fw::StopReason why, fw::Optional<int>& out) {
        note(std::string("stop:") + fw::to_string(why));
        out = 0;
    }
};

void watch(const int& v) { note("got:" + std::to_string(v)); }
void imu_drv(fw::DriverContext& ctx) {
    ++driver_runs;
    while (ctx.ok()) ctx.sleep_for(10ms);
}
void inc(const int& x, int& y) { y = x + 1; }
void mix(const int& x, const int& k, int& y) { y = x + k; }

}  // namespace

FW_REGISTER_DEVICE(Bus, INPUTS(("params", int, latest)), OUTPUTS(("speed", int)), ON_READ(&Bus::read),
                   ON(("cmd", int, trigger), &Bus::write), ON_CONFIGURE(&Bus::open, USES("params")),
                   PERIOD(std::chrono::milliseconds(5)));
FW_REGISTER_ALGORITHM_CLASS(Act, OUTPUTS(("out", int)), ON(("cmd", int, trigger), &Act::on_cmd, EMITS("out")),
                            SAFE_STOP(&Act::safe_stop, EMITS("out")));
FW_REGISTER_ALGORITHM(watch, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))));
FW_REGISTER_DRIVER(imu_drv, OUTPUTS(("imu", int)));
FW_REGISTER_ALGORITHM(inc, INPUTS(("x", int, trigger)), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM(mix, INPUTS(("x", int, trigger), ("k", int, latest)), OUTPUTS(("y", int)));

// Hardware: what an algorithm needs of the robot, in its own names and units
struct Geom {
    double wheel_radius = 0;
    double track = 0;
    double max_speed = 0;
    std::vector<double> offsets;
    bool mirrored = false;
    std::string model;
};
FW_HARDWARE(Geom, FIELD(wheel_radius, UNIT("m"), DESC("wheel radius")), FIELD(track, UNIT("m")),
            FIELD(max_speed, UNIT("rad/s")), FIELD(offsets, UNIT("rad")), FIELD(mirrored), FIELD(model))
namespace {
std::mutex geom_mu;
Geom last_geom;
void use_geom(const int& x, const Geom& g, int& y) {
    std::lock_guard<std::mutex> lk(geom_mu);
    last_geom = g;
    y = x;
}
}  // namespace
FW_REGISTER_ALGORITHM(use_geom, INPUTS(("x", int, trigger), ("hw", Geom, latest)), OUTPUTS(("y", int)));

namespace {

std::size_t int_to_cdr(const void* p, const fw::Time*, fw::WireCodec::Place place, void* ctx) {
    return fw::place_bytes(place, ctx, p, sizeof(int));
}
std::shared_ptr<void> int_from_cdr(const std::uint8_t* d, std::size_t, fw::Time*) {
    auto v = std::make_shared<int>();
    std::memcpy(v.get(), d, sizeof(int));
    return v;
}
const fw::WireCodec int_codec{&int_to_cdr, &int_from_cdr};

template <class P>
void wire(P& p, const char* msg) {
    p.wire = msg;
    p.codec = &int_codec;
}

// BusW, ImuW: Bus and imu_drv with ports of a .msg form; cmd_in: a ROS input to command the actuator with;
// nav_msgs/msg/Odometry: a world type, as fw_ros adds it, for a block only in the world
struct Wired {
    Wired() {
        auto& reg = fw::Registry::instance();
        fw::BlockDescriptor bus = *reg.find("Bus");
        bus.name = "BusW";
        for (auto& o : bus.outputs) wire(o, "sensor_msgs/msg/JointState");
        for (auto& i : bus.inputs)
            if (i.name == "cmd") wire(i, "sensor_msgs/msg/JointState");
        reg.add(bus);
        fw::BlockDescriptor native = *reg.find("Bus");  // BusN: its speed a type of a project, with no .msg form yet
        native.name = "BusN";
        native.outputs[0].type = "drive/Speed";
        native.outputs[0].type_cpp = "drive::Speed";
        reg.add(native);
        fw::BlockDescriptor imu = *reg.find("imu_drv");
        imu.name = "ImuW";
        wire(imu.outputs[0], "sensor_msgs/msg/Imu");
        reg.add(imu);
        fw::BlockDescriptor in;
        in.name = "cmd_in";
        in.kind = fw::BlockKind::ros_input;
        fw::OutputPortDesc u;
        u.name = "u";
        u.type = "fw/int32";
        wire(u, "test_msgs/msg/Int");
        in.outputs = {u};
        reg.add(in);
        // OdomN, OdomM: algorithms taking native odometry types whose .msg form is nav_msgs/msg/Odometry
        for (const char* n : {"OdomN", "OdomM"}) {
            fw::BlockDescriptor odom = *reg.find("inc");
            odom.name = n;
            odom.inputs[0].type = std::string(n) == "OdomN" ? "test/Odom" : "test/OtherOdom";
            wire(odom.inputs[0], "nav_msgs/msg/Odometry");
            reg.add(odom);
        }
        fw::OutputPortDesc o;
        o.type = "nav_msgs/msg/Odometry";
        wire(o, "nav_msgs/msg/Odometry");
        fw::add_world_type(o);
    }
};
Wired wired;

class FakeClock final : public fw::Clock {
public:
    fw::Time now() const override { return fw::Time{t.load()}; }
    std::atomic<std::int64_t> t{1000};
};

bool has_quiet(const std::vector<std::string>& v, const std::string& part) {
    return std::any_of(v.begin(), v.end(), [&](const std::string& s) { return s.find(part) != std::string::npos; });
}

bool has(const std::vector<std::string>& v, const std::string& part) {
    for (const auto& s : v)
        if (s.find(part) != std::string::npos) return true;
    std::printf("  missing: %s\n", part.c_str());
    for (const auto& s : v) std::printf("    have: %s\n", s.c_str());
    return false;
}

bool wait_for(const std::function<bool()>& pred, std::chrono::milliseconds timeout = 2000ms) {
    const auto end = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < end) {
        if (pred()) return true;
        std::this_thread::sleep_for(2ms);
    }
    return pred();
}

// The rover as a graph file names it with its robot.yaml (robots: rover: { kind: rover, path: /robots/rover })
fw::GraphSpec::Robot rover() {
    fw::GraphSpec::Robot s;
    s.name = "rover";
    s.kind = "rover";
    s.file = "/robots/rover/robot.yaml";
    s.described = true;
    s.resources["joints"] = {"joint_state", "sensor_msgs/msg/JointState", "joints", false};
    s.resources["wheels"] = {"joint_velocity", "sensor_msgs/msg/JointState", "wheels/cmd", true};
    s.resources["imu"] = {"imu", "sensor_msgs/msg/Imu", "imu", false};
    s.resources["truth/base_link"] = {"truth", "nav_msgs/msg/Odometry", "truth/base_link", false};
    return s;
}

// The graph drives the rover under the sim target, with the world's default settings
void on_rover(fw::GraphSpec& g) {
    g.robots = {rover()};
    g.sim = fw::SimSpec{};
}

std::optional<std::size_t> index_of(const std::vector<fw::RosEndpoint>& eps, const std::string& topic) {
    for (std::size_t i = 0; i < eps.size(); ++i)
        if (eps[i].topic == topic) return i;
    return std::nullopt;
}

// cmd -> act -> bus.cmd, bus.speed -> w; the bus has its parameters from a literal-free source: none, under sim
fw::GraphSpec drive(bool bound) {
    fw::GraphSpec g;
    g.add("cmd", "cmd_in").add("act", "Act").add("bus", "BusW").add("w", "watch");
    g.block("cmd").ros["u"] = {"/cmd", {}, {}};
    g.connect("cmd.u", "act.cmd").connect("act.out", "bus.cmd").connect("bus.speed", "w.x");
    if (bound) g.block("bus").sim = {{"speed", "joints"}, {"cmd", "wheels"}};
    g.target = fw::Target::sim;
    on_rover(g);
    return g;
}

std::shared_ptr<void> payload(int v) { return std::make_shared<int>(v); }

}  // namespace

TEST_CASE(device_bridge_reads_the_world_and_writes_it) {
    reset();
    std::mutex smu;
    std::vector<std::pair<std::size_t, int>> sent;
    fw::Container c(drive(true), {nullptr, nullptr, {}, {}, [&](std::size_t i, const fw::AnyMsg& m) {
                                      std::lock_guard<std::mutex> lk(smu);
                                      sent.emplace_back(i, *static_cast<const int*>(m.data.get()));
                                  }});
    CHECK(c.validate().ok());
    CHECK(c.configure() == fw::Result::ok);
    const auto ins = c.ros_inputs();
    const auto outs = c.ros_outputs();
    const auto joints = index_of(ins, "joints");
    const auto cmd = index_of(ins, "/cmd");
    const auto wheels = index_of(outs, "wheels/cmd");
    CHECK(joints && cmd && wheels);
    if (!joints || !cmd || !wheels) return;
    CHECK(ins[*joints].wire == fw::TypeId("sensor_msgs/msg/JointState") && ins[*joints].type == fw::TypeId("fw/int32"));
    CHECK(count("open") == 0);  // the hardware's ON_CONFIGURE is not called: the bridge has none
    CHECK(c.activate() == fw::Result::ok);

    // The world's newest value is sent at the next read, once
    CHECK(c.push_ros(*joints, payload(5), std::nullopt) == fw::PushResult::accepted);
    CHECK(c.push_ros(*joints, payload(7), std::nullopt) == fw::PushResult::accepted);
    CHECK(wait_for([] { return count("got:7") == 1; }));
    std::this_thread::sleep_for(30ms);  // several reads later
    CHECK(count("got:7") == 1 && count("got:5") == 0);

    // A command goes through the actuator and is published to the world's command topic, not to the hardware
    CHECK(c.push_ros(*cmd, payload(3), std::nullopt) == fw::PushResult::accepted);
    CHECK(wait_for([&] {
        std::lock_guard<std::mutex> lk(smu);
        return std::find(sent.begin(), sent.end(), std::make_pair(*wheels, 3)) != sent.end();
    }));
    CHECK(count("hw:3") == 0);

    // SAFE_STOP at deactivate: its stop value reaches the world too
    CHECK(c.deactivate() == fw::Result::ok);
    CHECK(count("stop:deactivate") == 1);
    {
        std::lock_guard<std::mutex> lk(smu);
        CHECK(!sent.empty() && sent.back() == std::make_pair(*wheels, 0));
    }
    CHECK(c.cleanup() == fw::Result::ok);
}

TEST_CASE(device_bridge_in_a_group) {
    // The bridge is a device, so it may be a group's member: each cycle reads it (its newest value), then the members
    reset();
    auto g = drive(true);
    fw::GraphSpec::Group gr;
    gr.name = "loop";
    gr.period = 5ms;
    gr.blocks = {"bus", "act", "w"};
    g.groups.push_back(gr);
    g.edges.erase(g.edges.begin());  // the actuator's commands come from inside the group: none here
    g.blocks.erase(g.blocks.begin());
    fw::Container c(g, {nullptr, nullptr});  // a group runs on the ROS clock: the system's here
    const auto r = c.validate();
    CHECK(r.ok());
    if (!r.ok()) return (void)has(r.errors, "");
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    const auto joints = index_of(c.ros_inputs(), "joints");
    CHECK(joints.has_value());
    if (joints) CHECK(c.push_ros(*joints, payload(9), std::nullopt) == fw::PushResult::accepted);
    CHECK(wait_for([] { return count("got:9") == 1; }));
    CHECK(c.deactivate() == fw::Result::ok);
}

// A simulated world's clock (use_sim_time): it moves when the test says so, and goes back when the world starts over
class WorldClock final : public fw::Clock {
public:
    fw::Time now() const override { return fw::Time{t.load()}; }
    bool simulated() const override { return true; }
    std::atomic<std::int64_t> t{1'000'000'000};
};

std::uint64_t cycles(const fw::Container& c, const std::string& group) {
    for (const auto& g : c.stats().groups)
        if (g.name == group) return g.cycles;
    return 0;
}

// Steps the clock by 1 ms n times, telling the box each time, as /clock does
void step(fw::Container& c, WorldClock& clock, int n) {
    for (int i = 0; i < n; ++i) {
        clock.t += 1'000'000;
        c.clock_changed();
        std::this_thread::sleep_for(1ms);
    }
}

TEST_CASE(a_group_goes_on_when_the_clock_goes_back) {
    reset();
    auto clock = std::make_shared<WorldClock>();
    auto g = drive(true);
    fw::GraphSpec::Group gr;
    gr.name = "loop";
    gr.period = 5ms;
    gr.blocks = {"bus", "act", "w"};
    g.groups.push_back(gr);
    g.edges.erase(g.edges.begin());
    g.blocks.erase(g.blocks.begin());
    fw::Container c(g, {clock, nullptr});
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    step(c, *clock, 40);
    const auto before = cycles(c, "loop");
    CHECK(before >= 4);
    clock->t = 100'000'000;  // the world started over
    c.clock_changed();
    step(c, *clock, 40);
    CHECK(wait_for([&] { return cycles(c, "loop") >= before + 4; }, 500ms));
    CHECK(c.deactivate() == fw::Result::ok);
}

TEST_CASE(a_device_bridge_reads_nothing_from_before_a_reset) {
    // The world's last value before it started over is not read after it: the box stopped (deactivate) and started
    // again (activate) in between
    reset();
    auto clock = std::make_shared<WorldClock>();
    auto g = drive(true);
    fw::GraphSpec::Group gr;
    gr.name = "loop";
    gr.period = 5ms;
    gr.blocks = {"bus", "act", "w"};
    g.groups.push_back(gr);
    g.edges.erase(g.edges.begin());
    g.blocks.erase(g.blocks.begin());
    fw::Container c(g, {clock, nullptr});
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    const auto joints = index_of(c.ros_inputs(), "joints");
    CHECK(joints.has_value());
    if (!joints) return;
    CHECK(c.push_ros(*joints, payload(8), std::nullopt) == fw::PushResult::accepted);  // not read: the clock stands
    CHECK(c.deactivate() == fw::Result::ok);
    clock->t = 0;  // the world started over
    CHECK(c.activate() == fw::Result::ok);
    step(c, *clock, 30);
    CHECK(cycles(c, "loop") >= 3 && count("got:8") == 0);
    CHECK(c.push_ros(*joints, payload(9), std::nullopt) == fw::PushResult::accepted);
    step(c, *clock, 10);
    CHECK(wait_for([] { return count("got:9") == 1; }, 500ms));
    CHECK(c.deactivate() == fw::Result::ok);
}

TEST_CASE(the_watchdog_counts_again_when_the_clock_goes_back) {
    reset();
    auto clock = std::make_shared<WorldClock>();
    auto g = drive(true);
    g.block("act").watchdog["cmd"] = fw::Duration(50ms);
    fw::Container c(g, {clock, nullptr});
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    const auto cmd = index_of(c.ros_inputs(), "/cmd");
    CHECK(cmd.has_value());
    if (!cmd) return;
    CHECK(c.push_ros(*cmd, payload(3), std::nullopt) == fw::PushResult::accepted);
    CHECK(c.wait_quiescent(1s));
    clock->t = 100'000'000;  // the world started over at 0.1 s, a command came at 1 s
    c.clock_changed();
    step(c, *clock, 20);  // 20 ms: within the watchdog
    CHECK(count("stop:watchdog") == 0);
    step(c, *clock, 60);  // 80 ms without a command since the clock went back
    CHECK(wait_for([] { return count("stop:watchdog") == 1; }, 500ms));
    CHECK(c.deactivate() == fw::Result::ok);
}

TEST_CASE(driver_becomes_a_source_driver) {
    reset();
    fw::GraphSpec g;
    g.add("imu", "ImuW").add("i", "inc").add("w", "watch");
    g.connect("imu.imu", "i.x").connect("i.y", "w.x");
    g.block("imu").sim = {{"imu", "imu"}};
    g.target = fw::Target::sim;
    on_rover(g);
    fw::Container c(g, {std::make_shared<FakeClock>(), nullptr});
    CHECK(c.validate().ok());
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    const auto ins = c.ros_inputs();
    CHECK(ins.size() == 1 && ins[0].topic == "imu" && ins[0].block == "imu" && ins[0].port == "imu");
    CHECK(c.push_ros(0, payload(41), std::nullopt) == fw::PushResult::accepted);
    CHECK(wait_for([] { return count("got:42") == 1; }));
    CHECK(driver_runs == 0);
    CHECK(c.deactivate() == fw::Result::ok);  // its loop ends with the box
    CHECK(c.activate() == fw::Result::ok);
    CHECK(c.push_ros(0, payload(41), std::nullopt) == fw::PushResult::accepted);
    CHECK(wait_for([] { return count("got:42") == 2; }));
    CHECK(c.deactivate() == fw::Result::ok);

    // It is a driver, as the block it stands for: a job does not warn that it never ends, as for a ROS input
    {
        auto j = g;
        j.mode = fw::Mode::job;
        const auto r = fw::Container(j, {std::make_shared<FakeClock>(), nullptr}).validate();
        CHECK(r.ok());
        for (const auto& w : r.warnings) CHECK(w.find("never sends EOS") == std::string::npos);
    }

    // Under the real target the binding is not used: the driver runs
    reset();
    g.target = fw::Target::real;
    fw::Container real(g, {std::make_shared<FakeClock>(), nullptr});
    CHECK(real.validate().ok());
    CHECK(real.configure() == fw::Result::ok && real.activate() == fw::Result::ok);
    CHECK(real.ros_inputs().empty());
    CHECK(wait_for([] { return driver_runs == 1; }));
    CHECK(real.deactivate() == fw::Result::ok);
}

TEST_CASE(targets_remove_blocks_and_their_connections) {
    // truth exists only in the world (no kind: its ports are its bindings); probe only on the robot
    fw::GraphSpec g;
    g.add("truth", "").add("w", "watch").add("probe", "imu_drv").add("i", "inc");
    g.block("truth").targets = {fw::Target::sim};
    g.block("truth").sim = {{"pose", "truth/base_link"}};
    g.block("probe").targets = {fw::Target::real};
    g.connect("probe.imu", "i.x").connect("i.y", "w.x");
    on_rover(g);
    {
        fw::Container real(g, {std::make_shared<FakeClock>(), nullptr});
        const auto r = real.validate();
        CHECK(r.ok());
        if (!r.ok()) has(r.errors, "");
    }
    auto s = g;
    s.target = fw::Target::sim;
    s.edges.clear();
    s.connect("truth.pose", "probe.imu");  // removed with probe
    fw::GraphSpec::Block t;
    s.blocks.erase(
        std::remove_if(s.blocks.begin(), s.blocks.end(), [](const auto& b) { return b.name == "i" || b.name == "w"; }),
        s.blocks.end());
    fw::Container sim(s, {std::make_shared<FakeClock>(), nullptr});
    const auto r = sim.validate();
    CHECK(r.ok());
    if (!r.ok()) has(r.errors, "");
    CHECK(sim.configure() == fw::Result::ok);
    const auto ins = sim.ros_inputs();
    CHECK(ins.size() == 1 && ins[0].topic == "truth/base_link" && ins[0].wire == fw::TypeId("nav_msgs/msg/Odometry"));
    CHECK(sim.cleanup() == fw::Result::ok);
}

// A block only in the world feeding a native type whose .msg form is the world's message: the port takes that type
// (the bridge decodes through its adapter); fed to two native types that differ, it keeps the world's, and says so
TEST_CASE(a_block_only_in_the_world_takes_its_inputs_native_type) {
    fw::GraphSpec g;
    g.add("truth", "").add("n", "OdomN");
    g.block("truth").targets = {fw::Target::sim};
    g.block("truth").sim = {{"pose", "truth/base_link"}};
    g.connect("truth.pose", "n.x");
    on_rover(g);
    g.target = fw::Target::sim;
    {
        fw::Container sim(g, {std::make_shared<FakeClock>(), nullptr});
        const auto r = sim.validate();
        CHECK(r.ok());
        if (!r.ok()) has(r.errors, "");
        CHECK(sim.configure() == fw::Result::ok);
        const auto ins = sim.ros_inputs();
        CHECK(ins.size() == 1 && ins[0].wire == fw::TypeId("nav_msgs/msg/Odometry"));
        CHECK(sim.cleanup() == fw::Result::ok);
    }
    g.add("m", "OdomM");
    g.connect("truth.pose", "m.x");
    fw::Container two(g, {std::make_shared<FakeClock>(), nullptr});
    const auto r = two.validate();
    CHECK(!r.ok() && has(r.errors, "type nav_msgs/msg/Odometry does not match input type test/Odom"));
}

TEST_CASE(a_reset_drops_the_worlds_data_from_before) {
    // After the world starts over, its data from before the reset that is still on its way is dropped (it
    // is stamped at or after the time the box stopped), until the new epoch's first message
    reset();
    fw::GraphSpec g;
    g.add("imu", "ImuW").add("i", "inc").add("w", "watch");
    g.connect("imu.imu", "i.x").connect("i.y", "w.x");
    g.block("imu").sim = {{"imu", "imu"}};
    g.target = fw::Target::sim;
    on_rover(g);
    auto clock = std::make_shared<FakeClock>();
    fw::Container c(g, {clock, nullptr});
    CHECK(c.validate().ok());
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    const auto at = [](std::int64_t ns) { return std::optional<fw::Time>(fw::Time{ns}); };
    clock->t = 5000;
    CHECK(c.push_ros(0, payload(1), at(5000)) == fw::PushResult::accepted);
    CHECK(c.deactivate() == fw::Result::ok);  // the reset, at 5000

    // A plain stop and start: nothing is dropped
    CHECK(c.activate() == fw::Result::ok);
    CHECK(c.push_ros(0, payload(2), at(5002)) == fw::PushResult::accepted);
    CHECK(c.deactivate() == fw::Result::ok);

    // The world starts over at 0: what is stamped at or after 5000 (when it stopped) is from before; the new epoch's
    // first message ends that
    c.world_started_over();
    clock->t = 0;
    CHECK(c.activate() == fw::Result::ok);
    CHECK(c.push_ros(0, payload(3), at(5002)) == fw::PushResult::old_epoch);
    CHECK(c.push_ros(0, payload(4), at(5004)) == fw::PushResult::old_epoch);
    CHECK(c.push_ros(0, payload(5), at(0)) == fw::PushResult::accepted);  // the world's time 0: a time like any other
    CHECK(c.push_ros(0, payload(6), at(6000)) == fw::PushResult::accepted);  // the new epoch's, later on
    CHECK(wait_for([] { return count("got:2") == 1 && count("got:6") == 1 && count("got:7") == 1; }));
    CHECK(count("got:4") == 0 && count("got:5") == 0);
    CHECK(c.stats().ros_in.size() == 1 && c.stats().ros_in[0].old_epoch == 2);
    CHECK(c.deactivate() == fw::Result::ok);
}

TEST_CASE(a_reset_at_the_worlds_start_does_not_silence_an_input) {
    // The box stopped at the world's time 0, as when a reset follows another at once: every message of the new epoch
    // is stamped at or after that, so none can end the dropping. It ends by itself after 1 s; and nothing is dropped on
    // an input the world's data has all arrived on (ros_input_drained, lockstep)
    reset();
    fw::GraphSpec g;
    g.add("imu", "ImuW").add("i", "inc").add("w", "watch");
    g.connect("imu.imu", "i.x").connect("i.y", "w.x");
    g.block("imu").sim = {{"imu", "imu"}};
    g.target = fw::Target::sim;
    on_rover(g);
    auto clock = std::make_shared<FakeClock>();
    fw::Container c(g, {clock, nullptr});
    CHECK(c.configure() == fw::Result::ok);
    const auto start_over = [&](bool drained) {
        clock->t = 0;
        CHECK(c.activate() == fw::Result::ok && c.deactivate() == fw::Result::ok);
        c.world_started_over();
        if (drained) c.ros_input_drained(0);
        CHECK(c.activate() == fw::Result::ok);
    };
    std::int64_t t = 0;
    const auto push = [&] { return c.push_ros(0, payload(1), fw::Time{t += 2}); };

    start_over(false);
    const auto t0 = std::chrono::steady_clock::now();
    CHECK(push() == fw::PushResult::old_epoch);
    CHECK(fwtest::wait_until([&] { return push() == fw::PushResult::accepted; }, std::chrono::seconds(5)));
    CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(3));
    CHECK(push() == fw::PushResult::accepted);
    CHECK(c.deactivate() == fw::Result::ok);

    start_over(true);
    CHECK(push() == fw::PushResult::accepted);
    CHECK(c.deactivate() == fw::Result::ok);
    start_over(false);  // told for one reset only
    CHECK(push() == fw::PushResult::old_epoch);
    CHECK(c.deactivate() == fw::Result::ok);
}

TEST_CASE(lockstep_notes_parallel_latest_reads) {
    // Outside a group, with several workers, a latest input may be read before or after it is written in a step
    auto graph = [] {
        fw::GraphSpec g;
        g.add("imu", "ImuW").add("i", "inc").add("m", "mix").add("w", "watch");
        g.connect("imu.imu", "i.x").connect("imu.imu", "m.x").connect("i.y", "m.k").connect("m.y", "w.x");
        g.block("imu").sim = {{"imu", "imu"}};
        g.target = fw::Target::sim;
        on_rover(g);
        g.sim->mode = fw::SimSpec::Mode::lockstep;
        return g;
    };
    auto notes = [](fw::GraphSpec g) {
        const auto r = fw::Container(std::move(g), {std::make_shared<FakeClock>(), nullptr}).validate();
        CHECK(r.ok());
        return r.notes;
    };
    const auto n = notes(graph());
    CHECK(n.size() == 1 && has(n, "lockstep: box 'box' reads latest input m.k outside a group with several workers") &&
          has(n, "put it in a group, or give the box workers: 1"));
    {
        auto g = graph();
        g.sim->mode = fw::SimSpec::Mode::realtime;  // realtime makes no promise of the order
        CHECK(notes(g).empty());
    }
    {
        auto g = graph();
        g.target = fw::Target::real;
        CHECK(notes(g).empty());
    }
    {
        auto g = graph();
        fw::BoxSpec one;
        one.workers = 1;  // one worker handles the box's links in order
        g.boxes["box"] = one;
        CHECK(notes(g).empty());
    }
}

TEST_CASE(binding_checks) {
    auto errors = [](fw::GraphSpec g) {
        return fw::Container(std::move(g), {std::make_shared<FakeClock>(), nullptr}).validate().errors;
    };
    {
        auto g = drive(true);
        g.block("bus").sim.erase("cmd");
        CHECK(has(errors(g),
                  "block 'bus': under the sim target every port it reads or writes is bound to the world; cmd is not"));
    }
    {
        auto g = drive(true);
        g.block("bus").sim["speed"] = "wheels";
        CHECK(has(
            errors(g),
            "block 'bus' sim 'speed': 'wheels' is an actuator, which the world is written; an output binds a sensor"));
    }
    {
        auto g = drive(true);
        g.block("bus").sim["params"] = "joints";
        CHECK(has(errors(g), "block 'bus' sim 'params': 'BusW' has no output or written input 'params'"));
    }
    {
        auto g = drive(true);
        g.block("bus").sim["speed"] = "imu";
        CHECK(has(
            errors(g),
            "'bus.speed' has the type 'fw/int32' (.msg form sensor_msgs/msg/JointState) and the world's 'imu' is sensor_msgs/msg/Imu"));
    }
    {
        auto g = drive(true);
        g.block("bus").type = "Bus";  // int ports: no .msg form
        CHECK(has(
            errors(g),
            "'bus.speed' has the in-process type 'fw/int32' (no .msg form), so it cannot be bound to the world's 'joints'"));
    }
    {
        auto g = drive(true);
        g.block("bus").type = "BusN";  // a type of the project: its TypeAdapter, and how to have it written
        CHECK(has(
            errors(g),
            "'bus.speed' has the in-process type 'drive/Speed' (no .msg form), so it cannot be bound to the world's 'joints' "
            "(sensor_msgs/msg/JointState); to bind it, register drive::Speed with that message (FW_REGISTER_TYPE(drive::Speed, "
            "\"drive/Speed\", sensor_msgs::msg::JointState) and a rclcpp::TypeAdapter; "
            "fw scaffold drive/Speed --kind adapter --to sensor_msgs/msg/JointState writes it)"));
    }
    {
        auto g = drive(false);
        CHECK(has(errors(g), "device 'bus' would open its hardware under the sim target"));
    }
    {
        auto g = drive(true);
        g.block("act").sim = {{"out", "wheels"}};
        CHECK(has(errors(g), "block 'act' has sim:, which replaces a block that touches hardware"));
    }
    {
        auto g = drive(true);
        g.sim.reset();
        g.block("bus").sim.clear();
        CHECK(has(errors(g), "the graph has no sim target: sim:, or a block bound to the world"));
    }
    {
        fw::GraphSpec g;  // a driver left as it is: a warning
        g.add("imu", "ImuW").add("i", "inc").add("w", "watch");
        g.connect("imu.imu", "i.x").connect("i.y", "w.x");
        g.target = fw::Target::sim;
        on_rover(g);
        const auto r = fw::Container(g, {std::make_shared<FakeClock>(), nullptr}).validate();
        CHECK(r.ok() && has(r.warnings, "driver 'imu' runs as it is under the sim target"));
    }
}

namespace {

struct Project : fwtest::TempFolder {
    Project() : TempFolder("sim_test") {
        write("proj/package.xml", "<package/>");
        fs::create_directories(root / "rover");
    }
    void robot(const std::string& text) const { write("rover/robot.yaml", text); }
    fw::GraphFileResult graph(const std::string& body) const {
        write("proj/graphs/g.graph.yaml", "version: 1\nros_distro: humble\n" + body);
        return fw::parse_graph_file(path("proj/graphs/g.graph.yaml"));
    }
};

const char* kRover = R"(fw_robot: 1
name: rover
model: urdf/rover.urdf
sensors:
  imu:    { kind: imu, frame: imu_link, rate: 200, prim: /World/rover/imu }
  front:  { kind: camera, frame: cam_link, rate: 30, width: 640, height: 480 }
  lidar:  { kind: lidar, frame: lidar_link, scan: true }
  joints: { kind: joint_state, joints: [fl, fr] }
  force:  { kind: custom, type: geometry_msgs/msg/WrenchStamped }
actuators:
  wheels: { kind: joint_velocity, joints: [fl, fr] }
  base:   { kind: base_twist }
truth: [base_link]
)";

}  // namespace

TEST_CASE(robot_file) {
    const auto r = fw::parse_robot_text(kRover, "robot.yaml");
    CHECK(r.errors.empty());
    if (!r.robot) return;
    const auto& res = r.robot->resources;
    CHECK(r.robot->name == "rover");
    CHECK(res.size() == 9);
    CHECK(res.at("imu").type == "sensor_msgs/msg/Imu" && res.at("imu").topic == "imu" && !res.at("imu").actuator);
    CHECK(res.at("front/camera_info").type == "sensor_msgs/msg/CameraInfo" &&
          res.at("front/camera_info").topic == "front/camera_info");
    CHECK(res.at("lidar").type == "sensor_msgs/msg/LaserScan");
    CHECK(res.at("force").type == "geometry_msgs/msg/WrenchStamped");
    CHECK(res.at("wheels").actuator && res.at("wheels").topic == "wheels/cmd" &&
          res.at("wheels").type == "sensor_msgs/msg/JointState");
    CHECK(res.at("base").type == "geometry_msgs/msg/Twist");
    CHECK(res.at("truth/base_link").type == "nav_msgs/msg/Odometry" &&
          res.at("truth/base_link").topic == "truth/base_link");

    const auto bad = fw::parse_robot_text(
        "fw_robot: 3\nname: r\nsensors:\n  Cam: { kind: camera }\n"
        "  y: { kind: custom }\n  z: { rate: 5 }\n",
        "robot.yaml");
    CHECK(!bad.robot);
    CHECK(has(bad.errors, "robot.yaml:1:11: fw_robot 3 is not supported; this fw reads fw_robot 1 to 2"));
    CHECK(has(bad.errors, "sensors 'Cam': a name uses only a-z, 0-9 and _"));
    CHECK(has(bad.errors, "sensors 'y': a custom sensor names its message type (type: pkg/msg/Name)"));
    CHECK(has(bad.errors, "sensors 'z' needs a kind"));
    CHECK(!fw::parse_robot_text("fw_robot: 0\nname: r\n", "robot.yaml").robot);
    CHECK(has(fw::parse_robot_text("name: r\n", "robot.yaml").errors, "fw_robot is required (fw_robot: 1)"));

    // A kind of a newer fw: that entry is skipped with a warning, in a file of either version; the rest is read
    for (const char* version : {"1", "2"}) {
        const auto newer = fw::parse_robot_text(
            std::string("fw_robot: ") + version +
                "\nname: r\nsensors:\n  pad: { kind: gamepad }\n"
                "  imu: { kind: imu }\nactuators:\n  rumble: { kind: gamepad_feedback }\n",
            "robot.yaml");
        CHECK(newer.errors.empty() && newer.robot);
        if (!newer.robot) return;
        CHECK(newer.robot->resources.size() == 1 && newer.robot->resources.count("imu"));
        CHECK(newer.diagnostics.size() == 2);
        for (const auto& d : newer.diagnostics) CHECK(d.severity == fw::Severity::warning && d.file == "robot.yaml");
        if (newer.diagnostics.size() != 2) return;
        CHECK(newer.diagnostics[0].line == 4 &&
              newer.diagnostics[0].message.find(
                  "robot.yaml:4:16: sensors 'pad' is skipped: this fw does not know the sensor kind 'gamepad' (imu,") ==
                  0);
        CHECK(newer.diagnostics[1].message.find("actuators 'rumble' is skipped: this fw does not know the actuator") !=
              std::string::npos);
    }
    // Its name is taken all the same, before it or after it
    for (const char* text : {"sensors:\n  a: { kind: radar }\nactuators:\n  a: { kind: base_twist }\n",
                             "sensors:\n  a: { kind: imu }\nactuators:\n  a: { kind: winch }\n"})
        CHECK(has(fw::parse_robot_text(std::string("fw_robot: 2\nname: r\n") + text, "robot.yaml").errors,
                  "'a' is named twice"));
}

// An actuator takes one writer: two blocks bound to it fight over the joints, in one box or two, written by hand or
// placed by sub-graphs; a sensor may be read by any number of blocks
TEST_CASE(an_actuator_takes_one_writer) {
    Project p;
    p.robot(kRover);
    const std::string robots = "robots:\n  rover: { kind: rover, path: ../../rover }\n";
    {
        const auto r = p.graph(robots + R"(boxes:
  car:
    blocks:
      a: { device: Wheels, sim: { cmd: wheels, speeds: joints } }
      b: { device: Wheels, sim: { cmd: wheels, speeds: joints } }
  arm:
    blocks:
      c: { device: Base, sim: { cmd: wheels } }
      d: { device: Base, sim: { cmd: base } }
)");
        CHECK(has(r.errors,
                  "the robot's actuator 'wheels' is bound by a.cmd, b.cmd, c.cmd: an actuator takes one writer"));
        CHECK(r.errors.size() == 1);  // joints, a sensor read twice, and base, written once, are fine
    }
    {  // One block twice is not two writers (its output on an actuator is the bridge's error, with the ports known)
        const auto r = p.graph(
            robots + "boxes:\n  b:\n    blocks:\n      a: { device: Wheels, sim: { speeds: wheels, cmd: wheels } }\n");
        CHECK(r.errors.empty());
    }
    {
        std::filesystem::create_directories(p.root / "proj" / "graphs" / "subgraphs");
        std::ofstream(p.root / "proj" / "graphs" / "subgraphs" / "drive.subgraph.yaml") << R"(version: 1
blocks:
  wheels: { device: Wheels }
ports:
  sim: { cmd: { bind: wheels.cmd } }
)";
        const auto two = p.graph(robots + R"(boxes:
  b:
    blocks:
      left:  { subgraph: subgraphs/drive.subgraph.yaml, sim: { cmd: wheels } }
      right: { subgraph: subgraphs/drive.subgraph.yaml, sim: { cmd: wheels } }
)");
        CHECK(has(two.errors, "the robot's actuator 'wheels' is bound by left__wheels.cmd, right__wheels.cmd"));
        const auto one = p.graph(robots + R"(boxes:
  b:
    blocks:
      left:  { subgraph: subgraphs/drive.subgraph.yaml, sim: { cmd: wheels } }
      right: { subgraph: subgraphs/drive.subgraph.yaml, sim: { cmd: base } }
)");
        CHECK(one.errors.empty());
        for (const auto& e : one.errors) std::printf("  %s\n", e.c_str());
    }
}

TEST_CASE(graph_file_sim) {
    Project p;
    p.robot(kRover);
    {
        const auto r = p.graph(R"(robots:
  rover: { kind: rover, path: ../../rover, instance: r1 }
sim: { mode: lockstep }
boxes:
  b:
    blocks:
      imu:   { driver: ImuSerial, sim: { imu: imu } }
      truth: { sim: { pose: truth/base_link }, targets: [sim] }
      probe: { driver: Probe, targets: [real] }
)");
        CHECK(r.errors.empty());
        if (!r.errors.empty()) has(r.errors, "");
        if (!r.graph) return;
        const auto& g = r.graph->spec;
        CHECK(g.sim && g.sim->mode == fw::SimSpec::Mode::lockstep && g.robots.size() == 1);
        if (g.robots.size() == 1) {
            const auto& rb = g.robots[0];
            CHECK(g.sim_robot() == &rb && rb.name == "rover" && rb.kind == "rover" &&
                  rb.file == (p.root / "rover" / "robot.yaml").string() && rb.instance == "r1" && rb.described &&
                  rb.resources.count("wheels") == 1);
        }
        CHECK(g.blocks.size() == 3);
        if (g.blocks.size() == 3) {
            CHECK(g.blocks[0].sim.at("imu") == "imu" && g.blocks[0].targets.empty());
            CHECK(g.blocks[1].kind.empty() && g.blocks[1].type.empty() &&
                  g.blocks[1].targets == std::vector<fw::Target>{fw::Target::sim});
            CHECK(g.blocks[2].targets == std::vector<fw::Target>{fw::Target::real});
        }
    }
    {
        const auto r = p.graph(R"(robots:
  rover: { kind: rover, path: ../../rover/robot.yaml }
boxes:
  b:
    blocks:
      imu: { driver: ImuSerial, sim: { imu: imus } }
      t: { sim: { pose: truth/base_link } }
      u: { driver: X, targets: [moon] }
)");
        CHECK(has(
            r.errors,
            "block 'imu' sim 'imu': the robot 'rover' has no 'imus' (it has base, force, front, front/camera_info, imu"));
        CHECK(
            has(r.errors,
                "block 't' names its kind once: algorithm: <type>, driver: <type>, device: <type>, ros: <type> or "
                "tree: <file> (a block only in the simulated world has targets: [sim] and its sim: bindings instead)"));
        CHECK(has(r.errors, "block 'u' targets is one of real, sim, not 'moon'"));
    }
    {  // The robot named only: what it has comes from the world, so no binding is checked against it here. A block
       // bound to the world is a sim target, with the world's default settings
        const auto r = p.graph(R"(robots:
  walker: { kind: walker }
boxes:
  b:
    blocks:
      imu: { driver: ImuSerial, sim: { imu: anything } }
)");
        CHECK(r.errors.empty());
        if (!r.errors.empty()) has(r.errors, "");
        const auto* rb = r.graph ? r.graph->spec.sim_robot() : nullptr;
        CHECK(r.graph && r.graph->spec.sim && rb && !rb->described && rb->kind == "walker" && rb->name == "walker" &&
              rb->file.empty() && rb->resources.empty());
    }
    {
        const auto r = p.graph("boxes:\n  b:\n    blocks:\n      imu: { driver: ImuSerial, sim: { imu: imu } }\n");
        CHECK(has(r.errors,
                  "block 'imu': sim binds ports to a simulated world's robot; the graph names it at the top "
                  "(robots: <name>: { kind, path })"));
    }
    {
        p.robot("fw_robot: 1\nname: rover\nsensors:\n  x: { kind: custom }\n");
        const auto r = p.graph(
            "robots:\n  rover: { kind: rover, path: ../../rover }\nboxes:\n  b:\n    blocks:\n      a: { algorithm: A }\n");
        CHECK(has(r.errors, "robot.yaml has errors; they are reported in that file"));
        CHECK(has(r.errors, "sensors 'x': a custom sensor names its message type"));
        CHECK(!r.diagnostics.empty() &&
              std::any_of(r.diagnostics.begin(), r.diagnostics.end(), [&](const fw::Diagnostic& d) {
                  return d.file == (p.root / "rover" / "robot.yaml").string() && d.line == 4;
              }));
    }
    {
        // A sensor of a kind this fw does not know: a warning in its file, and an error only where the graph uses it
        p.robot("fw_robot: 2\nname: rover\nsensors:\n  x: { kind: radar }\n  imu: { kind: imu }\n");
        const std::string head = "robots:\n  rover: { kind: rover, path: ../../rover }\nboxes:\n  b:\n    blocks:\n";
        const auto unused = p.graph(head + "      a: { algorithm: A }\n");
        CHECK(unused.errors.empty());
        CHECK(has(unused.warnings, "sensors 'x' is skipped: this fw does not know the sensor kind 'radar'"));
        CHECK(std::any_of(unused.diagnostics.begin(), unused.diagnostics.end(), [&](const fw::Diagnostic& d) {
            return d.severity == fw::Severity::warning && d.line == 4 &&
                   d.file == (p.root / "rover" / "robot.yaml").string();
        }));
        const auto used = p.graph(head + "      a: { driver: RadarSerial, sim: { out: x } }\n");
        CHECK(has(used.errors, "the robot 'rover' has no 'x' (it has imu)"));
        CHECK(has(used.warnings, "sensors 'x' is skipped"));
    }
    {
        const auto r = p.graph("sim: { mode: lockstep }\nboxes:\n  b:\n    blocks:\n      a: { algorithm: A }\n");
        CHECK(has(r.errors,
                  "sim needs the robot it drives: the graph names it in robots: (robots: <name>: { kind, path }"));
    }
}

namespace {
const char* kHardware = R"(  wheel_radius: { value: 60, unit: mm, doc: "to the tread" }
  track:        { value: 0.34, unit: m }
  max_wheel:    { value: 30, unit: rad/s }
  offsets:      { value: [0, 90, 180], unit: deg }
  mirrored:     { value: true }
  model:        { value: "R-2" }
)";
}  // namespace

TEST_CASE(robot_file_hardware) {
    const auto r = fw::parse_robot_text(std::string("fw_robot: 1\nname: rover\nhardware:\n") + kHardware, "robot.yaml");
    CHECK(r.errors.empty());
    if (!r.robot) return;
    const auto& h = r.robot->hardware;
    CHECK(h.size() == 6);
    CHECK(h.at("wheel_radius").numbers == std::vector<double>{60} && h.at("wheel_radius").unit == "mm" &&
          h.at("wheel_radius").doc == "to the tread");
    CHECK(h.at("offsets").kind == fw::HardwareEntry::Kind::numbers && h.at("offsets").numbers.size() == 3);
    CHECK(h.at("mirrored").kind == fw::HardwareEntry::Kind::boolean && h.at("mirrored").boolean);
    CHECK(h.at("model").kind == fw::HardwareEntry::Kind::string && h.at("model").string == "R-2");
    const auto bad = fw::parse_robot_text(
        "fw_robot: 1\nname: rover\nhardware:\n  a: { value: 1 }\n  b: { value: true, unit: m }\n"
        "  c: { value: 2, unit: furlong }\n  9d: { value: 1, unit: m }\n  e: { value: [1, x], unit: m }\n"
        "  f: { unit: m }\n  g: { value: 1, unit: m, size: 3 }\n  h: { value: 1, unit: 1 }\n",
        "robot.yaml");
    CHECK(!bad.robot);
    CHECK(has(bad.errors, "hardware 'a': a number names its unit, e.g. unit: m"));
    CHECK(has(bad.errors, "hardware 'b': a bool has no unit"));
    CHECK(has(bad.errors, "hardware 'c': unknown unit 'furlong'"));
    CHECK(has(bad.errors, "hardware '9d': a name uses letters, digits and _"));
    CHECK(has(bad.errors, "hardware 'e': a list's items are numbers"));
    CHECK(has(bad.errors, "hardware 'f' needs its value"));
    CHECK(has(bad.errors, "hardware 'g': unknown key 'size' (value, unit, doc)"));
    CHECK(!has_quiet(bad.errors, "hardware 'h'"));  // unit: 1 is the unit "1"
    // gps: a sensor kind of its own
    const auto gps = fw::parse_robot_text(
        "fw_robot: 1\nname: r\nsensors:\n  gps: { kind: gps, frame: gps_link, rate: 5 }\n", "robot.yaml");
    CHECK(gps.robot && gps.robot->resources.at("gps").type == "sensor_msgs/msg/NavSatFix");
}

TEST_CASE(hardware_fills_a_structure_field_by_field) {
    const auto r = fw::parse_robot_text(std::string("fw_robot: 1\nname: rover\nhardware:\n") + kHardware, "robot.yaml");
    if (!r.robot) return;
    const auto& schema = fw::params_schema<Geom>();
    CHECK(schema.hardware && schema.fields[0].unit == "m");
    std::vector<std::string> errors;
    auto v = fw::hardware_value(schema, r.robot->hardware, {{"max_speed", "max_wheel"}}, "g.hw", "rover", errors);
    CHECK(v && errors.empty());
    if (!v) return has(errors, ""), void();
    const Geom& g = *static_cast<const Geom*>(v.get());
    CHECK(g.wheel_radius == 0.06 && g.track == 0.34 && g.max_speed == 30 && g.mirrored && g.model == "R-2");
    CHECK(g.offsets.size() == 3 && std::abs(g.offsets[1] - 1.5707963267948966) < 1e-12);
    // The name the field has, when the robot's is another: told, with the closest
    errors.clear();
    CHECK(!fw::hardware_value(schema, r.robot->hardware, {}, "g.hw", "rover", errors));
    CHECK(has(
        errors,
        "g.hw: Geom.max_speed: robot 'rover' has no 'max_speed' (closest: max_wheel); map it: <block>: { hardware: { max_speed: <entry> } }"));
    errors.clear();
    CHECK(!fw::hardware_value(schema, r.robot->hardware, {{"max_speed", "max_whel"}, {"maxspeed", "x"}}, "g.hw",
                              "rover", errors));
    CHECK(has(errors, "g.hw: hardware: max_speed: robot 'rover' has no 'max_whel' (closest: max_wheel)"));
    CHECK(has(errors, "g.hw: hardware: 'maxspeed' is no field of Geom (did you mean 'max_speed'?)"));
    // Units of another dimension, and types that do not fit
    auto hw = r.robot->hardware;
    hw["track"].unit = "kg";
    hw["model"] = hw["mirrored"];
    errors.clear();
    CHECK(!fw::hardware_value(schema, hw, {{"max_speed", "max_wheel"}}, "g.hw", "rover", errors));
    CHECK(
        has(errors, "g.hw: Geom.track: robot 'rover' has 'track' in kg; the field is in m (kg is a mass, m a length)"));
    CHECK(has(errors, "g.hw: Geom.model is string, and robot 'rover' has 'model' = true"));
    // The world's and the file's, entry by entry
    CHECK(fw::hardware_differences(r.robot->hardware, r.robot->hardware).empty());
    CHECK(has(fw::hardware_differences(r.robot->hardware, hw), "'track' is 0.34 m in the file, 0.34 kg in the world"));
}

// Field by field, for the editor's mapping: what each field reads, its value, and what fits it
TEST_CASE(hardware_fields_say_what_each_field_reads_and_what_fits) {
    const auto r = fw::parse_robot_text(std::string("fw_robot: 1\nname: rover\nhardware:\n") + kHardware, "robot.yaml");
    if (!r.robot) return;
    const auto& schema = fw::params_schema<Geom>();
    using Fits = std::vector<std::pair<std::string, std::string>>;
    auto f = fw::hardware_fields(schema, r.robot->hardware, {});
    CHECK(f.size() == 6);
    if (f.size() != 6) return;
    // The entry of its own name, in its unit; the entries of its dimension fit it, each with the value it would give
    CHECK(f[0].field == "wheel_radius" && f[0].unit == "m" && f[0].entry == "wheel_radius" && !f[0].mapped &&
          f[0].value == "0.06" && f[0].problem.empty() && f[0].closest.empty());
    CHECK(f[0].fits == (Fits{{"track", "0.34"}, {"wheel_radius", "0.06"}}));
    // None of its name: why, and the nearest that would fill it
    CHECK(f[2].field == "max_speed" && f[2].value.empty() && f[2].problem == "the robot has no 'max_speed'" &&
          f[2].closest == "max_wheel");
    CHECK(f[2].fits == (Fits{{"max_wheel", "30"}}));
    // A list, a bool and a string: only entries of their kind fit
    CHECK(f[3].fits.size() == 1 && f[3].fits[0].first == "offsets" && f[3].value.rfind("[0, 1.5707", 0) == 0);
    CHECK(f[4].fits == (Fits{{"mirrored", "true"}}) && f[4].unit.empty());
    CHECK(f[5].fits == (Fits{{"model", "\"R-2\""}}) && f[5].value == "\"R-2\"");
    // Mapped: the entry the block's hardware: names
    f = fw::hardware_fields(schema, r.robot->hardware, {{"max_speed", "max_wheel"}, {"track", "wheel_radius"}});
    CHECK(f[1].entry == "wheel_radius" && f[1].mapped && f[1].value == "0.06");
    CHECK(f[2].entry == "max_wheel" && f[2].mapped && f[2].value == "30" && f[2].problem.empty());
    // An entry of another dimension or kind, and one the robot has not, with none near: why
    f = fw::hardware_fields(schema, r.robot->hardware,
                            {{"max_speed", "track"}, {"model", "mirrored"}, {"track", "zzz_top"}});
    CHECK(f[2].problem == "'track' is in m, the field in rad/s (m is a length, rad/s a angular speed)" &&
          f[2].value.empty());
    CHECK(f[5].problem == "'mirrored' is true, the field string");
    CHECK(f[1].problem == "the robot has no 'zzz_top'" && f[1].closest.empty());
}

TEST_CASE(hardware_in_a_graph_and_its_hard_rules) {
    Project p;
    p.robot(std::string("fw_robot: 1\nname: rover\nhardware:\n") + kHardware);
    std::ofstream(p.root / "proj" / "package.xml") << "<package><name>proj</name></package>";
    fs::create_directories(p.root / "proj" / "config");
    std::ofstream(p.root / "proj" / "config" / "x.yaml") << "wheel_radius: 0.1\n";
    auto errors = [&](const std::string& body) {
        const auto r = p.graph(body);
        if (!r.graph) return r.errors;
        auto e = fw::Container(r.graph->spec).validate().errors;
        e.insert(e.begin(), r.errors.begin(), r.errors.end());
        return e;
    };
    const std::string robots = "robots:\n  rover: { kind: rover, path: ../../rover }\n";
    const std::string block =
        "boxes:\n  b:\n    blocks:\n      src: { algorithm: inc }\n      g:   { algorithm: use_geom, hardware: { max_speed: max_wheel } }\n";
    {
        const auto r = p.graph(robots + block + "edges:\n  - src.y -> g.x\n  - robot://rover/hardware -> g.hw\n");
        CHECK(r.errors.empty() && r.graph);
        if (!r.graph) return has(r.errors, ""), void();
        CHECK(r.graph->spec.robots.size() == 1 &&
              r.graph->spec.robots[0].file == (p.root / "rover" / "robot.yaml").string());
        CHECK(!r.graph->spec.sim);  // robots: alone is no sim target
        fw::Container c(r.graph->spec);
        const auto v = c.validate();
        CHECK(v.ok());
        if (!v.ok()) has(v.errors, "");
        CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
        {
            std::lock_guard<std::mutex> lk(geom_mu);
            CHECK(last_geom.wheel_radius == 0);  // the block has not run: its value comes with its first trigger
        }
        c.deactivate();
    }
    CHECK(has(errors(robots + block + "edges:\n  - src.y -> g.x\n  - config://x.yaml -> g.hw\n"),
              "'hw' is hardware (FW_HARDWARE Geom): it takes only robot://<robot>/hardware, not config://"));
    CHECK(has(errors(robots + block + "edges:\n  - src.y -> g.x\n  - src.y -> g.hw\n"),
              "does not match input type Geom"));
    CHECK(has(errors(robots + block + "edges:\n  - src.y -> g.x\n"),
              "hardware port 'g.hw' is not connected; its values are the robot's: connect robot://<robot>/hardware"));
    CHECK(has(errors(robots + block + "edges:\n  - src.y -> g.x\n  - robot://nobody/hardware -> g.hw\n"),
              "the graph has no robot 'nobody' (robots: rover)"));
    CHECK(has(errors(robots + block + "edges:\n  - src.y -> g.x\n  - robot://rover/params -> g.hw\n"),
              "a robot's hardware is robot://<robot>/hardware"));
    CHECK(
        has(errors(robots + block +
                   "edges:\n  - src.y -> g.x\n  - robot://rover/hardware -> g.hw\n  - g.y -> robot://rover/hardware\n"),
            "robot:// is read-only: a robot's hardware is written in its robot.yaml"));
    CHECK(has(
        errors(robots + "boxes:\n  b:\n    blocks:\n      src: { algorithm: inc }\n      g:   { algorithm: use_geom }\n"
                        "edges:\n  - src.y -> g.x\n  - robot://rover/hardware -> g.hw\n"),
        "robot 'rover' has no 'max_speed' (closest: max_wheel)"));
    CHECK(has(errors(robots + "boxes:\n  b:\n    blocks:\n      g: { algorithm: inc, hardware: { a: b } }\n"),
              "block 'g' has hardware: (a), and no FW_HARDWARE input to fill"));
    CHECK(has(errors("robots:\n  rover: { kind: rover, path: ../../rover }\n  second: { kind: rover }\n" + block),
              "robot 'second': multi-robot is not supported yet; a graph has one robot (robots: rover)"));
    // A robot under /robots where the robots root is not mounted: what to do (only where /robots is not there)
    if (!std::filesystem::exists("/robots") &&
        (std::filesystem::exists("/.dockerenv") || std::filesystem::exists("/run/.containerenv")))
        CHECK(
            has(errors("robots:\n  rover: { kind: rover, path: /robots/rover }\n" + block),
                "robot 'rover': /robots is not mounted in this container, so /robots/rover/robot.yaml cannot be read; "
                "update .devcontainer/devcontainer.json with fw robots migrate"));
    // FW_ASSETS_DIR resolves /robots/<name> transparently (tests, CI, and host-native fallback)
    {
        const auto assets_dir = p.root / "assets_override";
        fs::create_directories(assets_dir / "robots" / "rover");
        {
            std::ofstream f(assets_dir / "robots" / "rover" / "robot.yaml");
            f << "fw_robot: 1\nname: rover\nhardware:\n" << kHardware;
        }
        const char* prev = std::getenv("FW_ASSETS_DIR");
        const std::string prev_s = prev ? prev : "";
        ::setenv("FW_ASSETS_DIR", assets_dir.string().c_str(), 1);
        const auto r = p.graph("robots:\n  rover: { kind: rover, path: /robots/rover }\n" + block +
                               "edges:\n  - src.y -> g.x\n  - robot://rover/hardware -> g.hw\n");
        if (prev) ::setenv("FW_ASSETS_DIR", prev_s.c_str(), 1);
        else ::unsetenv("FW_ASSETS_DIR");
        CHECK(r.errors.empty());
        CHECK(r.graph && r.graph->spec.robots.size() == 1 && r.graph->spec.robots[0].described &&
              r.graph->spec.robots[0].hardware.count("wheel_radius") == 1);
    }
    CHECK(has(errors("robots:\n  rover: { kind: crawler, path: ../../rover }\n" + block), "kind is crawler, and "));
    // Named only: the real target has no file to read it from
    CHECK(has(
        errors("robots:\n  rover: { kind: rover }\n" + block +
               "edges:\n  - src.y -> g.x\n  - robot://rover/hardware -> g.hw\n"),
        "the robot is named only (no robots: path): under the real target its hardware is read from its robot.yaml"));
}

// The robot is named in robots: only, and a robot's names follow one rule
TEST_CASE(the_robot_is_named_in_robots) {
    Project p;
    p.robot(kRover);
    const std::string boxes = "boxes:\n  b:\n    blocks:\n      a: { algorithm: A }\n";
    auto errors = [&](const std::string& head) { return p.graph(head + boxes).errors; };
    // Written in sim:, it is an unknown key, and what is missing is said with where to write it
    CHECK(has(errors("sim: { robot: rover }\n"), "'robot'"));
    CHECK(has(errors("sim: { robot: rover }\n"),
              "sim needs the robot it drives: the graph names it in robots: (robots: <name>: { kind, path }"));
    CHECK(has(errors("robots:\n  rover: { kind: rover }\nsim: { instance: r1 }\n"), "'instance'"));
    {  // robots: and sim:'s settings
        const auto r = p.graph(
            "robots:\n  rover: { kind: rover, path: ../../rover, instance: r1 }\nsim: { mode: lockstep, step_timeout: 3s }\n" +
            boxes);
        CHECK(r.errors.empty());
        if (!r.errors.empty()) has(r.errors, "");
        const auto* rb = r.graph ? r.graph->spec.sim_robot() : nullptr;
        CHECK(rb && rb->instance == "r1" && rb->described && r.graph->spec.sim &&
              r.graph->spec.sim->mode == fw::SimSpec::Mode::lockstep &&
              r.graph->spec.sim->step_timeout == std::chrono::seconds(3));
    }
    // One rule for a robot's names: robot.yaml's name:, robots: (its name and kind) and the instance
    CHECK(has(errors("robots:\n  rover: { kind: Rover }\n"),
              "robot 'rover' kind is robot.yaml's name, of a-z, 0-9 and _"));
    CHECK(has(errors("robots:\n  My-Rover: { kind: rover }\n"),
              "robot 'My-Rover': a robot's name uses only a-z, 0-9 and _"));
    CHECK(has(errors("robots:\n  rover: { kind: rover, instance: R1 }\n"),
              "robot 'rover' instance is the world's name for the robot, of a-z, 0-9 and _"));
    CHECK(has(fw::parse_robot_text("fw_robot: 1\nname: My-Rover\n", "robot.yaml").errors,
              "name 'My-Rover': a robot's name uses only a-z, 0-9 and _ (its folder under /robots is named so too)"));
    CHECK(fw::is_robot_name("rover_2") && !fw::is_robot_name("Rover") && !fw::is_robot_name("my-rover") &&
          !fw::is_robot_name(""));
    // A block's robot: is a robot of robots:, by its name there
    auto with_robot = [&](const std::string& head, const std::string& robot) {
        return p.graph(head + "boxes:\n  b:\n    blocks:\n      a: { algorithm: A, robot: " + robot + " }\n").errors;
    };
    {
        const auto e = with_robot("robots:\n  rover: { kind: rover }\n", "rover");
        CHECK(e.empty());
        if (!e.empty()) has(e, "");
    }
    CHECK(has(with_robot("robots:\n  rover: { kind: rover }\n", "rovr"),
              "block 'a' robot 'rovr': the graph has no robot of that name (robots: rover)"));
    CHECK(has(with_robot("", "rover"),
              "block 'a' robot 'rover': the graph has no robot of that name (it has no robots:)"));
}

int main() { return fwtest::run_all(); }
