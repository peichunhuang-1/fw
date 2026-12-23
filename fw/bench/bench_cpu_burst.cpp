// Suite 4: hunting fw's occasional CPU bursts and what they do to a control loop.
// Not a ctest (its numbers are the machine's); bench/run_bench.py runs it.
//
// Every scenario's box runs a 1 kHz control loop (a group: device read -> PID with 20 us of work -> actuator ->
// device write; SCHED_FIFO 80 when the process may) next to what the scenario sets off, while a burst monitor
// (bench_common.hpp: every fw:* thread's CPU in 5 ms windows; a burst is more than max(1 ms, mean + 5 sigma) in one
// window) watches. Per scenario: the bursts by thread, the largest ones, and the loop's inter-cycle gap and chain
// latency (late cycles: a gap over 1.5 periods), the periods the group skipped (fw does not catch up a period whose
// deadline passed during the cycle: a host that wakes the loop about a period late halves its rate; the report notes
// it when the baseline already does), with the process's CPU and page faults.
//
//   B0  baseline              the loop alone
//   B1  timer statistics      100 blocks of three handlers (two inputs fed at 200 Hz, a PERIOD) and a versioned
//                             TiledMap: the box's timer sorts and scans them every stats_window (1 s)
//   B2  tap recording         a 30 Hz 6.2 MB image-like output tapped, recorded by fw's TapRecorder (mcap, zstd)
//                             when fw_ros is built, otherwise published to a sink that keeps nothing
//   B4  COW release storm     a versioned TiledMap of 50,000 1 KB tiles, 5,000 rewritten 100 times a second; a
//                             reader holds its version 1.5 s every 2 s, then the old tiles are freed at once
//   B5  pools and stand-ins   the first fw::parallel_for of a THREADS(8) block (its pool is made then), and a block
//                             that holds a resource 300 ms while six others wait for it (the worker pool adds
//                             stand-in threads)
//   B6  end of stream         4 chains at 1 kHz; a fifth source ends (ctx.eos()) a second in
//   B7  config:// reload      a config:// file of 150 entries x 3 fields, read by a block at 100 Hz, rewritten every
//                             250 ms (the file watcher parses it and the box hands it on)
//   B9  allocator storm       a block that allocates, touches and frees 8 MB 200 times a second (glibc moves its
//                             mmap threshold: brk / trim churn in system time)
// Not here: B3 (the shared memory ring's growth: bench_crossbox varsize_1mb_8mb_30hz shows it in the latency tail),
// B8 (a behavior tree's checkpoint and resync: needs a tree project), and B9's DDS discovery storm (external nodes).
//
// --perf records each scenario with perf (perf record -F 997 -g -p <this process>) when perf is installed and keeps
// the top symbols (perf report --sort comm,symbol) in the report.
//
//   bench_cpu_burst [--profile quick|standard|soak] [--seconds S] [--cases B0,B1,...] [--perf]
//
// quick: 4 s per scenario (about 1 min); standard: 20 s; soak: 120 s.

#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "bench_common.hpp"
#include "fw/param_file.hpp"
#include "fw/fw.hpp"
#include "../src/memory.hpp"
#include "fw/priority.hpp"
#if defined(FW_BENCH_ROS)
#include "fw/ros/tap_recorder.hpp"
#endif

extern char** environ;

namespace fb = fw::bench;
namespace fs = std::filesystem;
using namespace std::chrono_literals;

struct Blob {
    std::vector<std::uint8_t> bytes;
};
FW_REGISTER_TYPE(Blob, "bench/BurstBlob")

using Tiles = fw::TiledMap<int, std::array<std::uint8_t, 1024>>;
struct VMap {
    std::uint64_t writes = 0;
    Tiles tiles;
};
FW_REGISTER_TYPE(VMap, "bench/BurstMap")
FW_COW_TYPE(VMap, writes, tiles);

struct Bus {
    std::uint64_t uses = 0;
};
FW_REGISTER_TYPE(Bus, "bench/BurstBus")

struct Entry {
    std::string name;
    double gain = 0;
    double limit = 0;
};
struct BigParams {
    std::vector<Entry> entries;
};

namespace {

// ---- The control loop ----

struct Loop {
    std::mutex mu;
    bool measuring = false;
    std::int64_t last = 0, read_at = 0, period = 1'000'000;
    fb::LatencyHistogram gap, chain;
    std::uint64_t late = 0;
    void reset() {
        std::lock_guard<std::mutex> lk(mu);
        last = read_at = 0;
        gap.reset();
        chain.reset();
        late = 0;
    }
};
Loop loop;

struct BArm {
    void read(fw::ReadContext& ctx) {
        const std::int64_t now = fb::mono_ns();
        {
            std::lock_guard<std::mutex> lk(loop.mu);
            if (loop.measuring && loop.last) {
                loop.gap.record(now - loop.last);
                if (now - loop.last > loop.period * 3 / 2) ++loop.late;
            }
            loop.last = now;
            loop.read_at = now;
        }
        ctx.emit("joints", 1, ctx.now());
    }
    void write(const int&) {
        const std::int64_t now = fb::mono_ns();
        std::lock_guard<std::mutex> lk(loop.mu);
        if (loop.measuring && loop.read_at) loop.chain.record(now - loop.read_at);
    }
};
void bpid(const int& x, int& y) {
    fb::burn_cpu(20'000);
    y = x;
}
struct BMotor {
    void on_cmd(const int& v, fw::Optional<int>& out) { out = v; }
    void safe_stop(fw::StopReason, fw::Optional<int>& out) { out = 0; }
};

// ---- What the scenarios set off ----

std::atomic<bool> image_like{true};
void fill(std::vector<std::uint8_t>& b, std::uint64_t seed) {
    std::uint64_t x = seed * 0x9E3779B97F4A7C15ull + 1;
    for (std::size_t i = 0; i < b.size(); ++i) {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        b[i] = static_cast<std::uint8_t>((i / 3 % 1920) / 8 + (x & 7));
    }
}

// B1: many handlers
void feed200(fw::DriverContext& ctx) {
    int i = 0;
    while (ctx.sleep_period(std::chrono::milliseconds(5))) ctx.emit("out", i++, fw::Time{i + 1});
}
struct Many {
    int n = 0;
    void on_a(const int& x) { n += x; }
    void on_b(const int& x) { n -= x; }
    void tick() { ++n; }
};
void map_touch(const int& t, fw::Write<VMap> m) {
    if (m->tiles.size() == 0)
        for (int k = 0; k < 2'000; ++k) m->tiles.edit(k);
    auto tile = m->tiles.edit(t % 2'000);
    (*tile.operator->())[0] = static_cast<std::uint8_t>(t);
    ++m->writes;
}

// B2: frames
void frames30(fw::DriverContext& ctx) {
    Blob proto;
    proto.bytes.resize(1920 * 1080 * 3);
    fill(proto.bytes, 1);
    std::uint64_t seq = 0;
    while (ctx.sleep_period(std::chrono::nanoseconds(1'000'000'000 / 30))) {
        Blob b = proto;
        b.bytes[seq % b.bytes.size()] ^= 1;
        ++seq;
        ctx.emit("out", std::move(b), fw::Time{std::int64_t(seq)});
    }
}
void blob_sink(const Blob&) {}

// B4: a COW map and a slow reader
void map100(fw::DriverContext& ctx) {
    int i = 0;
    while (ctx.sleep_period(std::chrono::milliseconds(10))) ctx.emit("out", i++, fw::Time{i + 1});
}
void big_writer(const int& t, fw::Write<VMap> m) {
    if (m->tiles.size() == 0)
        for (int k = 0; k < 50'000; ++k) {
            auto tile = m->tiles.edit(k);
            tile->fill(static_cast<std::uint8_t>(k));
        }
    for (int k = 0; k < 5'000; ++k) {
        auto tile = m->tiles.edit((t * 5'000 + k) % 50'000);
        (*tile.operator->())[std::size_t(t) % 1024] = static_cast<std::uint8_t>(t);
    }
    ++m->writes;
}
void every2s(fw::DriverContext& ctx) {
    int i = 0;
    while (ctx.sleep_period(std::chrono::seconds(2))) ctx.emit("out", i++, fw::Time{i + 1});
}
void slow_reader(const int&, fw::Read<VMap> m) {
    (void)m->writes;
    std::this_thread::sleep_for(1500ms);
}

// B5: a pool made on first use, and stand-ins
void par8(fw::Context& ctx, const int& x) {
    std::vector<double> v(2'000'000);
    fw::parallel_for(ctx, 0, v.size(), [&](std::size_t i) { v[i] = double(i) * 0.5 + x; });
}
void bus_holder(const int&, fw::Write<Bus> b) {
    ++b->uses;
    std::this_thread::sleep_for(300ms);
}
void bus_waiter(const int&, fw::Write<Bus> b) { ++b->uses; }

// B6: chains, and a source that ends
void chain1k(fw::DriverContext& ctx) {
    int i = 0;
    while (ctx.sleep_period(std::chrono::milliseconds(1))) ctx.emit("out", i++, fw::Time{i + 1});
}
void hop(const int& x, int& y) { y = x + 1; }
void sink(const int&) {}
void ender(fw::DriverContext& ctx) {
    int i = 0;
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(2500);  // the warm-up, then 1.5 s
    while (std::chrono::steady_clock::now() < end && ctx.sleep_for(std::chrono::milliseconds(1)))
        ctx.emit("out", i++, fw::Time{i + 1});
    ctx.eos();
}

// B7: parameters
void cfg100(fw::DriverContext& ctx) {
    int i = 0;
    while (ctx.sleep_period(std::chrono::milliseconds(10))) ctx.emit("out", i++, fw::Time{i + 1});
}
void cfg_user(const int&, const BigParams& p) { (void)p.entries.size(); }

// B9: allocations
void alloc200(fw::DriverContext& ctx) {
    int i = 0;
    while (ctx.sleep_period(std::chrono::milliseconds(5))) ctx.emit("out", i++, fw::Time{i + 1});
}
void alloc_storm(const int& t) {
    std::vector<std::uint8_t> v(8 << 20);
    for (std::size_t i = 0; i < v.size(); i += 4096) v[i] = static_cast<std::uint8_t>(t + int(i));
}

}  // namespace

FW_PARAMS(Entry, FIELD(name), FIELD(gain), FIELD(limit))
FW_PARAMS(BigParams, FIELD(entries))

FW_REGISTER_DEVICE(BArm, OUTPUTS(("joints", int)), ON_READ(&BArm::read), ON(("cmd", int, trigger), &BArm::write));
FW_REGISTER_ALGORITHM(bpid, INPUTS(("x", int, trigger, QUEUE(4, drop_oldest))), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM_CLASS(BMotor, OUTPUTS(("out", int)),
                            ON(("cmd", int, trigger, QUEUE(4, drop_oldest)), &BMotor::on_cmd, EMITS("out")),
                            SAFE_STOP(&BMotor::safe_stop, EMITS("out")));
FW_REGISTER_DRIVER(feed200, OUTPUTS(("out", int)));
FW_REGISTER_ALGORITHM_CLASS(Many, ON(("a", int, trigger, QUEUE(4, drop_oldest)), &Many::on_a),
                            ON(("b", int, trigger, QUEUE(4, drop_oldest)), &Many::on_b), ON_PERIOD(10ms, &Many::tick));
FW_REGISTER_ALGORITHM(map_touch, INPUTS(("t", int, trigger, QUEUE(4, drop_oldest))), RESOURCES(("m", VMap, write)));
FW_REGISTER_DRIVER(frames30, OUTPUTS(("out", Blob)));
FW_REGISTER_ALGORITHM(blob_sink, INPUTS(("x", Blob, trigger, QUEUE(2, drop_oldest))));
FW_REGISTER_DRIVER(map100, OUTPUTS(("out", int)));
FW_REGISTER_ALGORITHM(big_writer, INPUTS(("t", int, trigger, QUEUE(2, drop_oldest))), RESOURCES(("m", VMap, write)));
FW_REGISTER_DRIVER(every2s, OUTPUTS(("out", int)));
FW_REGISTER_ALGORITHM(slow_reader, INPUTS(("t", int, trigger, QUEUE(2, drop_oldest))), RESOURCES(("m", VMap, read)));
FW_REGISTER_ALGORITHM(par8, INPUTS(("x", int, trigger, QUEUE(4, drop_oldest))), OPTIONS(THREADS(8)));
FW_REGISTER_ALGORITHM(bus_holder, INPUTS(("x", int, trigger, QUEUE(4, drop_oldest))), RESOURCES(("b", Bus, write)));
FW_REGISTER_ALGORITHM(bus_waiter, INPUTS(("x", int, trigger, QUEUE(4, drop_oldest))), RESOURCES(("b", Bus, write)));
FW_REGISTER_DRIVER(chain1k, OUTPUTS(("out", int)));
FW_REGISTER_ALGORITHM(hop, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM(sink, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))));
FW_REGISTER_DRIVER(ender, OUTPUTS(("out", int)));
FW_REGISTER_DRIVER(cfg100, OUTPUTS(("out", int)));
FW_REGISTER_ALGORITHM(cfg_user, INPUTS(("t", int, trigger, QUEUE(4, drop_oldest)), ("p", BigParams, latest)));
FW_REGISTER_DRIVER(alloc200, OUTPUTS(("out", int)));
FW_REGISTER_ALGORITHM(alloc_storm, INPUTS(("t", int, trigger, QUEUE(2, drop_oldest))));

namespace {

// B2's source with a .msg form (the frame's bytes)
std::size_t to_cdr(const void* v, const fw::Time*, fw::WireCodec::Place place, void* ctx) {
    const auto* b = static_cast<const Blob*>(v);
    return fw::place_bytes(place, ctx, b->bytes.data(), b->bytes.size());
}
std::shared_ptr<void> from_cdr(const std::uint8_t*, std::size_t, fw::Time*) { return nullptr; }
const fw::WireCodec codec{&to_cdr, &from_cdr};
struct Wired {
    Wired() {
        auto& reg = fw::Registry::instance();
        auto d = *reg.find("frames30");
        d.name = "frames30_w";
        d.outputs[0].wire = "bench_msgs/msg/Blob";
        d.outputs[0].codec = &codec;
        reg.add(d);
    }
} wired;

bool rt_ok = false;
double last_skip_ratio = 0;  // the last scenario's skipped periods / (cycles + skipped)

// The loop, in every scenario's box
fw::GraphSpec loop_graph() {
    fw::GraphSpec g;
    g.box("box").workers = 4;
    g.add("arm", "BArm").add("pid", "bpid").add("m", "BMotor");
    g.connect("arm.joints", "pid.x").connect("pid.y", "m.cmd").connect("m.out", "arm.cmd");
    fw::GraphSpec::Group gr;
    gr.name = "rt";
    gr.period = fw::Duration(1ms);
    gr.blocks = {"arm", "pid", "m"};
    gr.jitter_warn = 1e6;
    if (rt_ok) gr.rt_priority = 80;
    g.groups.push_back(gr);
    return g;
}

struct Scenario {
    std::string name, title;
    std::function<void(fw::GraphSpec&, const fs::path&)> build;
    std::function<void(fw::Container&, double t, const fs::path&)>
        during;  // called every 50 ms with seconds since start
    bool tap = false;
};

void write_config(const fs::path& file, int round) {
    std::ofstream f(file);
    f << "entries:\n";
    for (int i = 0; i < 150; ++i)
        f << "  - { name: e" << i << ", gain: " << (i + round) * 0.5 << ", limit: " << i * 2 + round << " }\n";
}

std::vector<Scenario> scenarios() {
    std::vector<Scenario> s;
    s.push_back({"B0", "baseline", [](fw::GraphSpec&, const fs::path&) {}, nullptr});
    s.push_back({"B1", "timer statistics",
                 [](fw::GraphSpec& g, const fs::path&) {
                     auto& box = g.box("box");
                     box.resources["map"].type = "bench/BurstMap";
                     box.resources["map"].versioned = true;
                     g.add("feed", "feed200").add("mt", "map_touch").connect("feed.out", "mt.t").connect("map", "mt.m");
                     for (int i = 0; i < 100; ++i) {
                         const std::string b = "many" + std::to_string(i);
                         g.add(b, "Many").connect("feed.out", b + ".a").connect("feed.out", b + ".b");
                     }
                 },
                 nullptr});
    s.push_back({"B2", "tap recording",
                 [](fw::GraphSpec& g, const fs::path&) {
                     g.add("cam", "frames30_w").add("snk", "blob_sink").connect("cam.out", "snk.x");
                     g.tap("cam.out", false, true);
                 },
                 nullptr, true});
    s.push_back(
        {"B4", "COW release storm",
         [](fw::GraphSpec& g, const fs::path&) {
             auto& box = g.box("box");
             box.resources["map"].type = "bench/BurstMap";
             box.resources["map"].versioned = true;
             g.add("w100", "map100").add("bw", "big_writer").add("e2", "every2s").add("sr", "slow_reader");
             g.connect("w100.out", "bw.t").connect("map", "bw.m").connect("e2.out", "sr.t").connect("map", "sr.m");
         },
         nullptr});
    s.push_back({"B5", "pools and stand-ins",
                 [](fw::GraphSpec& g, const fs::path&) {
                     g.box("box").resources["b"].type = "bench/BurstBus";
                     g.add("par", "par8").add("hold", "bus_holder").connect("b", "hold.b");
                     for (int i = 0; i < 6; ++i) {
                         const std::string w = "wait" + std::to_string(i);
                         g.add(w, "bus_waiter").connect("b", w + ".b");
                     }
                 },
                 [](fw::Container& c, double t, const fs::path&) {
                     static int round = -1;
                     const int r = int(t);  // once a second: the pool's first use in the first round, then contention
                     if (r == round) return;
                     round = r;
                     c.push("par.x", fw::make_msg(r, fw::Time{r + 1}));
                     c.push("hold.x", fw::make_msg(r, fw::Time{r + 1}));
                     std::this_thread::sleep_for(5ms);
                     for (int i = 0; i < 6; ++i)
                         c.push("wait" + std::to_string(i) + ".x", fw::make_msg(r, fw::Time{r + 1}));
                 }});
    s.push_back({"B6", "end of stream",
                 [](fw::GraphSpec& g, const fs::path&) {
                     for (int k = 0; k < 4; ++k) {
                         const std::string src = "c" + std::to_string(k), sk = "s" + std::to_string(k);
                         g.add(src, "chain1k");
                         std::string prev = src + ".out";
                         for (int i = 0; i < 3; ++i) {
                             const std::string h = src + "h" + std::to_string(i);
                             g.add(h, "hop").connect(prev, h + ".x");
                             prev = h + ".y";
                         }
                         g.add(sk, "sink").connect(prev, sk + ".x");
                     }
                     g.add("end", "ender").add("eh", "hop").add("es", "sink");
                     g.connect("end.out", "eh.x").connect("eh.y", "es.x");
                 },
                 nullptr});
    s.push_back({"B7", "config:// reload",
                 [](fw::GraphSpec& g, const fs::path& root) {
                     fs::create_directories(root / "config");
                     write_config(root / "config" / "big.yaml", 0);
                     g.root = root.string();
                     g.add("c100", "cfg100").add("cu", "cfg_user");
                     g.connect("c100.out", "cu.t").connect("config://big.yaml", "cu.p");
                 },
                 [](fw::Container&, double t, const fs::path& root) {
                     static int round = 0;
                     if (int(t * 4) > round) write_config(root / "config" / "big.yaml", ++round);
                 }});
    s.push_back({"B9", "allocator storm",
                 [](fw::GraphSpec& g, const fs::path&) {
                     g.add("a200", "alloc200").add("as", "alloc_storm").connect("a200.out", "as.t");
                 },
                 nullptr});
    return s;
}

std::string run_perf(pid_t self, double seconds, const fs::path& dir, const std::string& name, pid_t& child) {
    const std::string file = (dir / (name + ".perf.data")).string();
    std::vector<std::string> a = {"perf",
                                  "record",
                                  "-F",
                                  "997",
                                  "-g",
                                  "-q",
                                  "-p",
                                  std::to_string(self),
                                  "-o",
                                  file,
                                  "--",
                                  "sleep",
                                  std::to_string(int(seconds + 0.5))};
    std::vector<char*> argv;
    for (auto& x : a) argv.push_back(x.data());
    argv.push_back(nullptr);
    if (posix_spawnp(&child, "perf", nullptr, nullptr, argv.data(), environ) != 0) child = 0;
    return file;
}
std::vector<std::string> perf_top(const std::string& file) {
    std::vector<std::string> out;
    const std::string cmd = "perf report -i '" + file +
                            "' --stdio --no-children --sort comm,symbol --percent-limit 2 2>/dev/null";
    if (FILE* p = popen(cmd.c_str(), "r")) {
        char line[1024];
        while (fgets(line, sizeof line, p) && out.size() < 30) {
            std::string l(line);
            while (!l.empty() && (l.back() == '\n' || l.back() == ' ')) l.pop_back();
            if (l.empty() || l[0] == '#' || l.find('%') == std::string::npos || l.find("--") != std::string::npos)
                continue;
            out.push_back(fb::Json::quote(l));
        }
        pclose(p);
    }
    return out;
}

std::string run_scenario(const Scenario& sc, double seconds, fb::BurstMonitor& mon, bool perf, const fs::path& dir,
                         std::string& error) {
    const fs::path root = dir / sc.name;
    fs::create_directories(root);
    fw::GraphSpec g = loop_graph();
    sc.build(g, root);
    fw::Container::Options o;
    o.log = [](fw::Severity s, const std::string& m) {
        if (s == fw::Severity::error) std::fprintf(stderr, "[box] %s\n", m.c_str());
    };
#if defined(FW_BENCH_ROS)
    std::unique_ptr<fw::ros::TapRecorder> rec;
    if (sc.tap) {
        rec = std::make_unique<fw::ros::TapRecorder>((root / "tap.mcap").string(), "box", [](const std::string&) {});
        o.tap_sink = [&](std::size_t tap, const fw::TapEndpoint& ep, const fw::AnyMsg& msg, const std::uint8_t* d,
                         std::size_t n) { rec->write(tap, ep, msg.stamp.ns, msg.stamp.ns, d, n); };
        o.tap_tick = [&] { return rec->flush_older(std::chrono::seconds(1)); };
    }
#else
    if (sc.tap)
        o.tap_sink = [](std::size_t, const fw::TapEndpoint&, const fw::AnyMsg&, const std::uint8_t*, std::size_t) {};
#endif
    fw::Container c(g, o);
    if (const auto v = c.validate(); !v.ok()) {
        error = "the graph does not validate: " + v.errors.front();
        return {};
    }
    if (c.configure() != fw::Result::ok || c.activate() != fw::Result::ok) {
        error = "the box did not start";
        c.shutdown();
        return {};
    }
    std::this_thread::sleep_for(1s);  // warm-up (B6's source ends 1.5 s after this)
    loop.reset();
    {
        std::lock_guard<std::mutex> lk(loop.mu);
        loop.measuring = true;
    }
    auto group_counts = [&c] {
        for (const auto& gs : c.stats().groups)
            if (gs.name == "rt") return std::make_pair(gs.skipped, gs.cycles);
        return std::make_pair(std::uint64_t(0), std::uint64_t(0));
    };
    const auto g0 = group_counts();
    mon.mark(sc.name);
    pid_t perf_pid = 0;
    const std::string perf_file = perf ? run_perf(getpid(), seconds, dir, sc.name, perf_pid) : std::string();
    const auto r0 = fb::probe_rusage();
    const std::int64_t t0 = fb::mono_ns();
    while (fb::mono_ns() - t0 < std::int64_t(seconds * 1e9)) {
        if (sc.during) sc.during(c, double(fb::mono_ns() - t0) / 1e9, root);
        std::this_thread::sleep_for(50ms);
    }
    const auto ru = fb::probe_rusage() - r0;
    const double secs = double(fb::mono_ns() - t0) / 1e9;
    const auto g1 = group_counts();
    {
        const double sk = double(g1.first - g0.first), cy = double(g1.second - g0.second);
        last_skip_ratio = sk + cy > 0 ? sk / (sk + cy) : 0;
    }
    mon.mark("between");
    {
        std::lock_guard<std::mutex> lk(loop.mu);
        loop.measuring = false;
    }
    c.deactivate();
    c.shutdown();
#if defined(FW_BENCH_ROS)
    if (rec) rec->close();
#endif
    std::vector<std::string> top;
    if (perf_pid) {
        int st = 0;
        waitpid(perf_pid, &st, 0);
        top = perf_top(perf_file);
    }
    // The bursts of this scenario
    std::vector<fb::BurstEvent> ev;
    for (auto& e : mon.events())
        if (e.label == sc.name) ev.push_back(e);
    std::map<std::string, std::pair<std::uint64_t, std::int64_t>> by_role;  // role -> count, highest cpu
    std::int64_t burst_cpu = 0;
    for (const auto& e : ev) {
        auto& r = by_role[fb::thread_role(e.thread)];
        ++r.first;
        r.second = std::max(r.second, e.cpu_ns);
        burst_cpu += e.cpu_ns;
    }
    std::sort(ev.begin(), ev.end(),
              [](const fb::BurstEvent& a, const fb::BurstEvent& b) { return a.cpu_ns > b.cpu_ns; });
    std::vector<std::string> largest;
    for (std::size_t i = 0; i < ev.size() && i < 5; ++i) largest.push_back(ev[i].json());
    fb::Json::Object roles;
    for (const auto& [role, v] : by_role)
        roles.raw(role, fb::Json::Object().add("bursts", v.first).add("highest_cpu_ns", v.second).str());
    std::lock_guard<std::mutex> lk(loop.mu);
    fb::Json::Object m;
    m.add("title", sc.title)
        .add("seconds", secs)
        .add("rt_loop_sched", rt_ok ? "SCHED_FIFO 80" : "SCHED_OTHER")
        .raw("rt_gap", loop.gap.json())
        .raw("rt_chain", loop.chain.json())
        .add("rt_late_cycles", loop.late)
        .add("rt_cycles", g1.second - g0.second)
        .add("rt_skipped_periods", g1.first - g0.first)  // fw skips a period whose deadline passed during the cycle
        .add("bursts", std::uint64_t(ev.size()))
        .add("burst_cpu_ns", burst_cpu)
        .raw("bursts_by_thread", roles.str())
        .raw("largest_bursts", fb::Json::array(largest))
        .add("cpu_ms_per_s", double(ru.user_ns + ru.system_ns) / 1e6 / secs)
        .add("system_ms_per_s", double(ru.system_ns) / 1e6 / secs)
        .add("minflt", ru.minflt)
        .add("majflt", ru.majflt);
    if (perf) m.raw("perf_top", fb::Json::array(top));
    std::printf(
        "%-3s %-20s bursts %3zu  rt gap p99.9 %7.1fus max %8.1fus late %3llu skipped %4llu  chain max %8.1fus  cpu %.0f ms/s (sys %.0f)\n",
        sc.name.c_str(), sc.title.c_str(), ev.size(), double(loop.gap.percentile(0.999)) / 1e3,
        double(loop.gap.max()) / 1e3, (unsigned long long)loop.late, (unsigned long long)(g1.first - g0.first),
        double(loop.chain.max()) / 1e3, double(ru.user_ns + ru.system_ns) / 1e6 / secs,
        double(ru.system_ns) / 1e6 / secs);
    std::fflush(stdout);
    return m.str();
}

std::vector<std::string> split(const std::string& s) {
    std::vector<std::string> out;
    std::stringstream in(s);
    for (std::string x; std::getline(in, x, ',');)
        if (!x.empty()) out.push_back(x);
    return out;
}

bool have_perf() { return std::system("perf --version > /dev/null 2>&1") == 0; }

}  // namespace

int main(int argc, char** argv) {
    double seconds = 4;
    bool perf = false;
    std::vector<std::string> only;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--perf") {
            perf = true;
            continue;
        }
        const char* v = i + 1 < argc ? argv[++i] : nullptr;
        if (!v) {
            std::fprintf(stderr, "bench_cpu_burst: %s needs a value\n", a.c_str());
            return 2;
        }
        if (a == "--profile") seconds = !std::strcmp(v, "standard") ? 20 : !std::strcmp(v, "soak") ? 120 : 4;
        else if (a == "--seconds") seconds = std::atof(v);
        else if (a == "--cases") only = split(v);
        else {
            std::fprintf(stderr, "bench_cpu_burst: unknown option %s\n", a.c_str());
            return 2;
        }
    }
    fb::name_thread("bench:main");
    fw::internal::keep_freed_memory();  // as fw_container
    fw::register_config_source();       // config:// for B7 (the graphs here are built in code)
    fb::Report rep("bench_cpu_burst");
    if (!fb::release_build()) rep.note("not a Release build: numbers are not comparable");
    fw::BoxPriority rt;
    rt.realtime = 80;
    rt_ok = fw::prepare_priority(rt).empty();
    if (!rt_ok) rep.note("no SCHED_FIFO here: the control loop runs with normal scheduling");
    if (perf && !have_perf()) {
        rep.note("--perf: perf is not installed; no call stacks");
        perf = false;
    }
    rep.skip_case("B3", "the shared memory ring's growth: see bench_crossbox varsize_1mb_8mb_30hz", "cpu_burst");
    rep.skip_case("B8", "a behavior tree's checkpoint and resync: needs a tree project", "cpu_burst");
    const fs::path dir = fs::temp_directory_path() / ("fw_bench_burst_" + std::to_string(getpid()));
    fs::create_directories(dir);
    fb::BurstMonitor mon;
    mon.start();
    int failed = 0;
    for (const auto& sc : scenarios()) {
        if (!only.empty() && std::find(only.begin(), only.end(), sc.name) == only.end()) continue;
        std::string error;
        const std::string m = run_scenario(sc, seconds, mon, perf, dir, error);
        if (m.empty()) {
            ++failed;
            std::printf("%-3s FAILED: %s\n", sc.name.c_str(), error.c_str());
            rep.skip_case(sc.name, "failed: " + error, "cpu_burst");
            continue;
        }
        rep.add_case(sc.name, m, "cpu_burst");
        if (sc.name == "B0" && last_skip_ratio > 0.05)
            rep.note("the baseline loop alone skipped " + std::to_string(int(last_skip_ratio * 100 + 0.5)) +
                     "% of its periods: this host wakes the loop about a period late (see calibrate os_baseline), "
                     "so fw skips the missed periods; the scenarios' gaps measure the host more than fw");
    }
    mon.stop();
    rep.add_case("monitor",
                 fb::Json::Object().add("windows", mon.windows()).raw("lateness", mon.lateness().json()).str(),
                 "cpu_burst");
    std::error_code ec;
    fs::remove_all(dir, ec);
    rep.emit();
    return failed ? 1 : 0;
}
