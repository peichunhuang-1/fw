// Suite 3B: the CPU fw itself keeps using, with the handlers' own work taken out
// (they do nothing). Not a ctest (its numbers are the machine's); bench/run_bench.py runs it. The cross-box side
// (CPU per message of the sending and receiving processes over shm, ros and plain rclcpp) is in bench_crossbox.
//
//   idle_<n>blocks_<b>boxes  n blocks (a driver that never sends, then a chain) in each of b boxes of this process,
//                            nothing flowing: CPU ms per second and context switches per second (n: 10, 50, 200;
//                            b: 1, 4)
//   idle_agent               one box of 50 blocks connected to fw_agent (as fw_container is), the agent's CPU
//                            counted too (when fw_agent is built next to this program)
//   tax_<hz>hz               a driver at 100, 1000, 10000 and 50000 Hz into 5 hops and a sink: CPU us and heap
//                            allocations per message (the whole process: the driver's send included), and the rate
//                            reached; above 1 kHz the driver sends rate / 1000 messages each millisecond. bare_<hz>hz
//                            is the same pacing and 5 plain function calls on one thread
//   full_<w>workers[_rt]     four drivers, each into a chain of 5 blocks, as fast as the chains take the messages (32
//                            on their way in each, none lost), on w (1, 4) workers: messages per second and heap
//                            allocations per message. rt: a control-loop group of real-time priority is in the same
//                            box and runs 10 times a second (the box's locks pass its priority on)
//   tap_<load>_<mode>        an output tapped under a load (small200: 200 Hz x 200 B, ctrl1k: 1 kHz x 64 B,
//                            image30: 30 Hz x 6.2 MB of image-like bytes, a gradient with noise), CPU ms per second
//                            of the process and of its fw:tap thread, per mode: off (not tapped), publish (to a sink
//                            that keeps nothing), record (fw's TapRecorder, mcap with zstd, as fw_container records),
//                            and mcap_none / mcap_lz4 / mcap_zstd (an mcap writer with that compression in the sink,
//                            to see what another choice would cost). record and mcap_* need fw_ros.
//
//   bench_cpu_sustained [--profile quick|standard] [--seconds S] [--cases name,...]
//
// quick: 3 s per case (about 2.5 min); standard: 10 s per case.

#include <sys/resource.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "bench_common.hpp"
#include "count_allocations.hpp"
#include "fw/agent.hpp"
#include "fw/fw.hpp"
#include "../src/memory.hpp"
#if defined(FW_BENCH_ROS)
#include <mcap/writer.hpp>

#include "fw/ros/tap_recorder.hpp"
#endif

namespace fb = fw::bench;
namespace fs = std::filesystem;
using namespace std::chrono_literals;

struct Blob {
    std::vector<std::uint8_t> bytes;
};
FW_REGISTER_TYPE(Blob, "bench/Blob")

namespace {

std::atomic<int> rate_hz{1000};
std::atomic<std::size_t> blob_bytes{64};
std::atomic<std::uint64_t> sunk{0};
std::atomic<bool> image_like{false};

void idle_src(fw::DriverContext& ctx) {
    while (ctx.sleep_for(std::chrono::milliseconds(100))) {}
}
void idle_hop(const int& x, int& y) { y = x; }

// Up to 1 kHz one message per period; above, rate / 1000 messages every millisecond (a wake-up per message would
// measure the machine's timer, not fw)
int batch_of(int hz) { return hz > 1000 ? hz / 1000 : 1; }
std::int64_t period_of(int hz) { return hz > 1000 ? 1'000'000 : 1'000'000'000 / hz; }
void tax_src(fw::DriverContext& ctx) {
    int i = 0;
    const int batch = batch_of(rate_hz.load());
    while (ctx.sleep_period(std::chrono::nanoseconds(period_of(rate_hz.load()))))
        for (int k = 0; k < batch; ++k) ctx.emit("out", i++, fw::Time{i + 1});
}
void tax_hop(const int& x, int& y) { y = x + 1; }
void tax_sink(const int&) { sunk.fetch_add(1, std::memory_order_relaxed); }

// full: a source sends as long as fewer than 32 of its messages are on their way
std::atomic<std::uint64_t> full_sunk[4];
void full_src(fw::DriverContext& ctx, int k) {
    std::uint64_t i = 0;
    while (ctx.ok()) {
        if (i >= full_sunk[k].load(std::memory_order_acquire) + 32) continue;
        ++i;
        ctx.emit("out", int(i), fw::Time{std::int64_t(i)});
    }
}
void full_src0(fw::DriverContext& ctx) { full_src(ctx, 0); }
void full_src1(fw::DriverContext& ctx) { full_src(ctx, 1); }
void full_src2(fw::DriverContext& ctx) { full_src(ctx, 2); }
void full_src3(fw::DriverContext& ctx) { full_src(ctx, 3); }
void full_sink0(const int&) { full_sunk[0].fetch_add(1, std::memory_order_release); }
void full_sink1(const int&) { full_sunk[1].fetch_add(1, std::memory_order_release); }
void full_sink2(const int&) { full_sunk[2].fetch_add(1, std::memory_order_release); }
void full_sink3(const int&) { full_sunk[3].fetch_add(1, std::memory_order_release); }
void full_beat(int& y) { y = 1; }

// Image-like bytes: a gradient with a little noise (compressible as camera images are), or noise throughout
void fill(std::vector<std::uint8_t>& b, std::uint64_t seed) {
    std::uint64_t x = seed * 0x9E3779B97F4A7C15ull + 1;
    for (std::size_t i = 0; i < b.size(); ++i) {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        b[i] = image_like ? static_cast<std::uint8_t>((i / 3 % 1920) / 8 + (x & 7)) : static_cast<std::uint8_t>(x);
    }
}
void blob_src(fw::DriverContext& ctx) {
    std::uint64_t seq = 0;
    Blob proto;
    proto.bytes.resize(blob_bytes.load());
    fill(proto.bytes, 1);
    while (ctx.sleep_period(std::chrono::nanoseconds(1'000'000'000 / rate_hz.load()))) {
        Blob b = proto;  // a copy per message, as a source would make one
        if (!b.bytes.empty()) b.bytes[seq % b.bytes.size()] ^= 1;
        ++seq;
        ctx.emit("out", std::move(b), fw::Time{std::int64_t(seq)});
    }
}
void blob_sink(const Blob&) { sunk.fetch_add(1, std::memory_order_relaxed); }

}  // namespace

FW_REGISTER_DRIVER(idle_src, OUTPUTS(("out", int)));
FW_REGISTER_ALGORITHM(idle_hop, INPUTS(("x", int, trigger, QUEUE(4, drop_oldest))), OUTPUTS(("y", int)));
FW_REGISTER_DRIVER(tax_src, OUTPUTS(("out", int)));
FW_REGISTER_ALGORITHM(tax_hop, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM(tax_sink, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))));
FW_REGISTER_DRIVER(full_src0, OUTPUTS(("out", int)));
FW_REGISTER_DRIVER(full_src1, OUTPUTS(("out", int)));
FW_REGISTER_DRIVER(full_src2, OUTPUTS(("out", int)));
FW_REGISTER_DRIVER(full_src3, OUTPUTS(("out", int)));
FW_REGISTER_ALGORITHM(full_sink0, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))));
FW_REGISTER_ALGORITHM(full_sink1, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))));
FW_REGISTER_ALGORITHM(full_sink2, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))));
FW_REGISTER_ALGORITHM(full_sink3, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))));
FW_REGISTER_ALGORITHM(full_beat, OUTPUTS(("y", int)), PERIOD(100ms));
FW_REGISTER_DRIVER(blob_src, OUTPUTS(("out", Blob)));
FW_REGISTER_ALGORITHM(blob_sink, INPUTS(("x", Blob, trigger, QUEUE(8, drop_oldest))));

namespace {

// The tapped output's .msg form: its bytes
std::size_t to_cdr(const void* v, const fw::Time*, fw::WireCodec::Place place, void* ctx) {
    const auto* b = static_cast<const Blob*>(v);
    return fw::place_bytes(place, ctx, b->bytes.data(), b->bytes.size());
}
std::shared_ptr<void> from_cdr(const std::uint8_t*, std::size_t, fw::Time*) { return nullptr; }
const fw::WireCodec codec{&to_cdr, &from_cdr};
struct Wired {
    Wired() {
        auto& reg = fw::Registry::instance();
        auto d = *reg.find("blob_src");
        d.name = "blob_src_w";
        d.outputs[0].wire = "bench_msgs/msg/Blob";
        d.outputs[0].codec = &codec;
        reg.add(d);
    }
} wired;

std::int64_t cpu_ns() {
    const auto r = fb::probe_rusage();
    return r.user_ns + r.system_ns;
}
std::int64_t switches() {
    const auto r = fb::probe_rusage();
    return r.nvcsw + r.nivcsw;
}
std::int64_t thread_role_cpu(const std::string& role) {
    std::int64_t t = 0;
    for (const auto& s : fb::sample_threads())
        if (fb::thread_role(s.name) == role) t += s.cpu_ns;
    return t;
}

double pid_cpu_ms(pid_t pid) {
    std::ifstream f("/proc/" + std::to_string(pid) + "/stat");
    std::string s((std::istreambuf_iterator<char>(f)), {});
    const auto p = s.rfind(')');
    if (p == std::string::npos) return -1;
    std::istringstream in(s.substr(p + 2));
    std::string x;
    unsigned long long ut = 0, st = 0;
    for (int i = 0; i < 11; ++i) in >> x;
    in >> ut >> st;
    return double(ut + st) * 1000.0 / double(sysconf(_SC_CLK_TCK));
}
pid_t agent_pid() {
    std::ifstream f(fw::agent_dir() + "/agent.log");
    std::string line, last;
    while (std::getline(f, line))
        if (line.find("listens on") != std::string::npos) last = line;
    const auto p = last.find("(pid ");
    return p == std::string::npos ? 0 : static_cast<pid_t>(std::atol(last.c_str() + p + 5));
}

fw::Container::Options quiet() {
    fw::Container::Options o;
    o.log = [](fw::Severity s, const std::string& m) {
        if (s == fw::Severity::error) std::fprintf(stderr, "[box] %s\n", m.c_str());
    };
    return o;
}

fw::GraphSpec idle_graph(int n, const std::string& box) {
    fw::GraphSpec g;
    g.box(box).workers = 2;
    g.add(box + "_src", "idle_src", box);
    std::string prev = box + "_src.out";
    for (int i = 0; i < n - 1; ++i) {
        const std::string h = box + "_h" + std::to_string(i);
        g.add(h, "idle_hop", box).connect(prev, h + ".x");
        prev = h + ".y";
    }
    return g;
}

std::string idle_case(int n, int boxes, double seconds, bool agent, std::string& error) {
    std::vector<std::unique_ptr<fw::Container>> cs;
    std::vector<std::unique_ptr<fw::AgentLink>> links;
    for (int b = 0; b < boxes; ++b) {
        const std::string name = "b" + std::to_string(b);
        auto o = quiet();
        o.box = name;
        cs.push_back(std::make_unique<fw::Container>(idle_graph(n, name), o));
        if (cs.back()->configure() != fw::Result::ok || cs.back()->activate() != fw::Result::ok) {
            error = "the box did not start";
            return {};
        }
        if (agent)
            links.push_back(std::make_unique<fw::AgentLink>(
                "bench", [](const std::string&) {}, fw::BoxControl{"/bench.graph.yaml", "", cs.back().get(), {}, ""}));
    }
    std::this_thread::sleep_for(1s);
    const pid_t apid = agent ? agent_pid() : 0;
    const double a0 = apid ? pid_cpu_ms(apid) : -1;
    const std::int64_t c0 = cpu_ns(), s0 = switches(), t0 = fb::mono_ns();
    std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
    const double secs = double(fb::mono_ns() - t0) / 1e9;
    const double cpu = double(cpu_ns() - c0) / 1e6 / secs, sw = double(switches() - s0) / secs;
    const double a1 = apid ? pid_cpu_ms(apid) : -1;
    links.clear();
    for (auto& c : cs) {
        c->deactivate();
        c->shutdown();
    }
    fb::Json::Object m;
    m.add("blocks_per_box", n).add("boxes", boxes).add("cpu_ms_per_s", cpu).add("switches_per_s", sw);
    if (agent) m.add("agent_cpu_ms_per_s", apid && a0 >= 0 && a1 >= 0 ? (a1 - a0) / secs : -1.0);
    std::printf("  cpu %.2f ms/s, %.0f switches/s\n", cpu, sw);
    return m.str();
}

std::string tax_case(int hz, double seconds, std::string& error) {
    rate_hz = hz;
    sunk = 0;
    fw::GraphSpec g;
    g.box("box").workers = 2;
    g.add("src", "tax_src");
    std::string prev = "src.out";
    for (int i = 0; i < 5; ++i) {
        const std::string h = "h" + std::to_string(i);
        g.add(h, "tax_hop").connect(prev, h + ".x");
        prev = h + ".y";
    }
    g.add("sink", "tax_sink").connect(prev, "sink.x");
    fw::Container c(g, quiet());
    if (c.configure() != fw::Result::ok || c.activate() != fw::Result::ok) {
        error = "the box did not start";
        return {};
    }
    std::this_thread::sleep_for(500ms);
    const std::uint64_t n0 = sunk.load(), a0 = fb::allocations();
    const std::int64_t c0 = cpu_ns(), t0 = fb::mono_ns();
    std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
    const std::uint64_t n1 = sunk.load(), a1 = fb::allocations();
    const std::int64_t c1 = cpu_ns(), t1 = fb::mono_ns();
    c.deactivate();
    c.shutdown();
    const double msgs = double(n1 - n0), secs = double(t1 - t0) / 1e9;
    if (msgs == 0) {
        error = "nothing arrived";
        return {};
    }
    const double us = double(c1 - c0) / 1e3 / msgs, allocs = double(a1 - a0) / msgs;
    std::printf("  %.0f msg/s, %.2f us CPU and %.1f allocations per message\n", msgs / secs, us, allocs);
    return fb::Json::Object()
        .add("rate_hz", hz)
        .add("reached_hz", msgs / secs)
        .add("hops", 5)
        .add("batch", batch_of(hz))
        .add("cpu_us_per_msg", us)
        .add("allocs_per_msg", allocs)
        .add("cpu_ms_per_s", double(c1 - c0) / 1e6 / secs)
        .str();
}

std::string bare_case(int hz, double seconds) {
    const std::int64_t period = period_of(hz);
    const int batch = batch_of(hz);
    std::uint64_t n = 0;
    std::int64_t c0 = 0, t0 = 0, c1 = 0;
    std::uint64_t a0 = 0, a1 = 0;
    std::thread t([&] {
        fb::name_thread("bench:bare");
        c0 = fb::thread_cpu_ns();
        a0 = fb::allocations();
        t0 = fb::mono_ns();
        std::int64_t next = t0 + period;
        const std::int64_t end = t0 + std::int64_t(seconds * 1e9);
        int x = 0;
        while (fb::mono_ns() < end) {
            fb::sleep_until_ns(next);
            next += period;
            if (next < fb::mono_ns()) next = fb::mono_ns() + period;
            for (int k = 0; k < batch; ++k) {
                int y = 0;
                for (int i = 0; i < 5; ++i) tax_hop(x, y), x = y;
                ++n;
            }
        }
        c1 = fb::thread_cpu_ns();
        a1 = fb::allocations();
    });
    t.join();
    const double us = n ? double(c1 - c0) / 1e3 / double(n) : 0, allocs = n ? double(a1 - a0) / double(n) : 0;
    std::printf("  %.0f msg/s, %.2f us CPU and %.1f allocations per message\n", double(n) / seconds, us, allocs);
    return fb::Json::Object()
        .add("rate_hz", hz)
        .add("reached_hz", double(n) / seconds)
        .add("cpu_us_per_msg", us)
        .add("allocs_per_msg", allocs)
        .str();
}

std::string full_case(int workers, bool rt, double seconds, std::string& error) {
    for (auto& n : full_sunk) n = 0;
    fw::GraphSpec g;
    g.box("box").workers = std::size_t(workers);
    for (int k = 0; k < 4; ++k) {
        const std::string s = std::to_string(k);
        g.add("src" + s, "full_src" + s);
        std::string prev = "src" + s + ".out";
        for (int i = 0; i < 5; ++i) {
            const std::string h = "h" + s + "_" + std::to_string(i);
            g.add(h, "tax_hop").connect(prev, h + ".x");
            prev = h + ".y";
        }
        g.add("sink" + s, "full_sink" + s).connect(prev, "sink" + s + ".x");
    }
    if (rt) {
        g.add("beat", "full_beat");
        fw::GraphSpec::Group loop;
        loop.name = "loop";
        loop.period = fw::Duration(100ms);
        loop.blocks = {"beat"};
        loop.rt_priority = 40;
        g.groups.push_back(loop);
    }
    fw::Container c(g, quiet());
    if (c.configure() != fw::Result::ok || c.activate() != fw::Result::ok) {
        error = "the box did not start";
        return {};
    }
    auto arrived = [] {
        std::uint64_t n = 0;
        for (auto& s : full_sunk) n += s.load();
        return n;
    };
    std::this_thread::sleep_for(500ms);
    const std::uint64_t n0 = arrived(), a0 = fb::allocations();
    const std::int64_t t0 = fb::mono_ns();
    std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
    const std::uint64_t n1 = arrived(), a1 = fb::allocations();
    const double secs = double(fb::mono_ns() - t0) / 1e9, msgs = double(n1 - n0);
    c.deactivate();
    c.shutdown();
    if (msgs == 0) {
        error = "nothing arrived";
        return {};
    }
    std::printf("  %.0f msg/s, %.1f allocations per message\n", msgs / secs, double(a1 - a0) / msgs);
    return fb::Json::Object()
        .add("workers", workers)
        .add("rt_group", rt)
        .add("hops", 5)
        .add("msgs_per_s", msgs / secs)
        .add("allocs_per_msg", double(a1 - a0) / msgs)
        .str();
}

#if defined(FW_BENCH_ROS)
// An mcap writer in the tap sink, with a given compression
struct McapSink {
    mcap::McapWriter writer;
    mcap::ChannelId channel = 0;
    std::uint32_t seq = 0;
    bool open = false;
    McapSink(const std::string& path, mcap::Compression c) {
        mcap::McapWriterOptions opts("ros2");
        opts.compression = c;
        if (!writer.open(path, opts).ok()) return;
        mcap::Schema schema("bench_msgs/msg/Blob", "ros2msg", "uint8[] data");
        writer.addSchema(schema);
        mcap::Channel ch("/bench/tap", "cdr", schema.id);
        writer.addChannel(ch);
        channel = ch.id;
        open = true;
    }
    ~McapSink() {
        if (open) writer.close();
    }
    void write(std::int64_t t, const std::uint8_t* data, std::size_t size) {
        mcap::Message m;
        m.channelId = channel;
        m.sequence = ++seq;
        m.logTime = mcap::Timestamp(t);
        m.publishTime = mcap::Timestamp(t);
        m.data = reinterpret_cast<const std::byte*>(data);
        m.dataSize = size;
        (void)writer.write(m);
    }
};
#endif

std::string tap_case(const std::string& load, const std::string& mode, double seconds, const fs::path& dir,
                     std::string& error) {
    int hz = 200;
    std::size_t size = 200;
    image_like = false;
    if (load == "ctrl1k") hz = 1000, size = 64;
    if (load == "image30") hz = 30, size = 1920 * 1080 * 3, image_like = true;
    rate_hz = hz;
    blob_bytes = size;
    fw::GraphSpec g;
    g.box("box").workers = 2;
    g.add("src", "blob_src_w").add("sink", "blob_sink").connect("src.out", "sink.x");
    if (mode != "off") g.tap("src.out", false, true);
    auto o = quiet();
    std::uint64_t written = 0;
#if defined(FW_BENCH_ROS)
    std::unique_ptr<fw::ros::TapRecorder> rec;
    std::unique_ptr<McapSink> mc;
    const std::string file = (dir / ("tap_" + load + "_" + mode + ".mcap")).string();
    if (mode == "record") rec = std::make_unique<fw::ros::TapRecorder>(file, "box", [](const std::string&) {});
    if (mode.rfind("mcap_", 0) == 0) {
        const auto c = mode == "mcap_none"  ? mcap::Compression::None
                       : mode == "mcap_lz4" ? mcap::Compression::Lz4
                                            : mcap::Compression::Zstd;
        mc = std::make_unique<McapSink>(file, c);
        if (!mc->open) {
            error = "cannot open " + file;
            return {};
        }
    }
    o.tap_sink = [&](std::size_t tap, const fw::TapEndpoint& ep, const fw::AnyMsg& msg, const std::uint8_t* data,
                     std::size_t n) {
        ++written;
        if (rec) rec->write(tap, ep, msg.stamp.ns, msg.stamp.ns, data, n);
        if (mc) mc->write(msg.stamp.ns, data, n);
    };
    if (rec) o.tap_tick = [&] { return rec->flush_older(std::chrono::seconds(1)); };
#else
    (void)dir;
    if (mode != "off" && mode != "publish") {
        error = "needs fw_ros";
        return {};
    }
    o.tap_sink = [&](std::size_t, const fw::TapEndpoint&, const fw::AnyMsg&, const std::uint8_t*, std::size_t) {
        ++written;
    };
#endif
    std::uint64_t bytes = 0;
    {
        fw::Container c(g, o);
        if (c.configure() != fw::Result::ok || c.activate() != fw::Result::ok) {
            error = "the box did not start";
            return {};
        }
        std::this_thread::sleep_for(500ms);
        const std::int64_t c0 = cpu_ns(), tap0 = thread_role_cpu("fw:tap"), t0 = fb::mono_ns();
        const std::uint64_t w0 = written;
        std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
        const std::int64_t c1 = cpu_ns(), tap1 = thread_role_cpu("fw:tap"), t1 = fb::mono_ns();
        const std::uint64_t w1 = written;
        std::uint64_t dropped = 0;
        for (const auto& t : c.stats().taps) dropped += t.dropped;
        c.deactivate();
        c.shutdown();
#if defined(FW_BENCH_ROS)
        if (rec) {
            bytes = rec->bytes();
            rec->close();
        }
        mc.reset();
        std::error_code ec;
        if (fs::exists(file, ec)) bytes = fs::file_size(file, ec);
#endif
        const double secs = double(t1 - t0) / 1e9;
        const double cpu = double(c1 - c0) / 1e6 / secs, tap = double(tap1 - tap0) / 1e6 / secs;
        std::printf("  cpu %.2f ms/s, fw:tap %.2f ms/s, %llu written, %llu dropped\n", cpu, tap,
                    (unsigned long long)(w1 - w0), (unsigned long long)dropped);
        return fb::Json::Object()
            .add("load", load)
            .add("mode", mode)
            .add("rate_hz", hz)
            .add("bytes_per_msg", std::uint64_t(size))
            .add("cpu_ms_per_s", cpu)
            .add("tap_thread_cpu_ms_per_s", tap)
            .add("written", w1 - w0)
            .add("dropped", dropped)
            .add("file_bytes", bytes)
            .str();
    }
}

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
    std::vector<std::string> only;
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::string a = argv[i];
        const char* v = argv[i + 1];
        if (a == "--profile") seconds = !std::strcmp(v, "standard") ? 10 : 3;
        else if (a == "--seconds") seconds = std::atof(v);
        else if (a == "--cases") only = split(v);
        else {
            std::fprintf(stderr, "bench_cpu_sustained: unknown option %s\n", a.c_str());
            return 2;
        }
    }
    fb::name_thread("bench:main");
    fw::internal::keep_freed_memory();  // as fw_container
    fb::Report rep("bench_cpu_sustained");
    if (!fb::release_build()) rep.note("not a Release build: numbers are not comparable");
    const fs::path self = fs::canonical(fs::path(argv[0])).parent_path();
    const fs::path dir = fs::temp_directory_path() / ("fw_bench_sustained_" + std::to_string(getpid()));
    fs::create_directories(dir);
    ::setenv("XDG_RUNTIME_DIR", dir.c_str(), 1);  // the agent's socket in a folder of its own
    ::setenv("FW_AGENT_BIN", (self / "fw_agent").c_str(), 1);
    const bool have_agent = fs::exists(self / "fw_agent");
    auto wanted = [&](const std::string& n) {
        return only.empty() || std::find(only.begin(), only.end(), n) != only.end();
    };
    int failed = 0;
    auto run = [&](const std::string& name, auto&& f) {
        if (!wanted(name)) return;
        std::printf("%s\n", name.c_str());
        std::fflush(stdout);
        std::string error;
        const std::string m = f(error);
        if (m.empty()) {
            ++failed;
            std::printf("  FAILED: %s\n", error.c_str());
            rep.skip_case(name, "failed: " + error, "cpu_sustained");
            return;
        }
        rep.add_case(name, m, "cpu_sustained");
    };
    for (int n : {10, 50, 200})
        for (int b : {1, 4})
            run("idle_" + std::to_string(n) + "blocks_" + std::to_string(b) + "boxes",
                [&](std::string& e) { return idle_case(n, b, seconds, false, e); });
    if (have_agent) run("idle_agent", [&](std::string& e) { return idle_case(50, 1, seconds, true, e); });
    else rep.skip_case("idle_agent", "fw_agent is not built next to this program", "cpu_sustained");
    for (int hz : {100, 1000, 10000, 50000}) {
        run("tax_" + std::to_string(hz) + "hz", [&](std::string& e) { return tax_case(hz, seconds, e); });
        run("bare_" + std::to_string(hz) + "hz", [&](std::string&) { return bare_case(hz, seconds); });
    }
    for (int w : {1, 4})
        for (bool rt : {false, true})
            run("full_" + std::to_string(w) + "workers" + (rt ? "_rt" : ""),
                [&](std::string& e) { return full_case(w, rt, seconds, e); });
    for (const char* load : {"small200", "ctrl1k", "image30"})
        for (const char* mode : {"off", "publish", "record", "mcap_none", "mcap_lz4", "mcap_zstd"}) {
#if !defined(FW_BENCH_ROS)
            if (std::strcmp(mode, "off") && std::strcmp(mode, "publish")) {
                rep.skip_case(std::string("tap_") + load + "_" + mode, "needs fw_ros (mcap)", "cpu_sustained");
                continue;
            }
#endif
            run(std::string("tap_") + load + "_" + mode,
                [&](std::string& e) { return tap_case(load, mode, seconds, dir, e); });
        }
    std::error_code ec;
    fs::remove_all(dir, ec);
    rep.emit();
    return failed ? 1 : 0;
}
