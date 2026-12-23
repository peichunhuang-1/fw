// Suite 2A: what fw's own handling of large data costs in memory, inside one
// box. Not a ctest (its numbers are the machine's); bench/run_bench.py runs it. The cross-box side (PSS of every
// process plus /dev/shm per transport, and the shared memory ring's segments) is in bench_crossbox.
//
// Data is never zeros or a constant (Linux would map the zero page or never touch the pages, and RSS / PSS would
// read near 0): every frame is filled with a fresh xorshift stream, and every case checks that the memory it reports
// for a frame is at least the frame's size (frame_resident).
//
//   fanout_<payload>_<n>       one source at 30 Hz into n blocks (1, 4, 8) that each keep the last message they got
//                              (a member fw::Msg): with zero copy the memory stays about the same for any n, with a
//                              copy per consumer it grows by n frames. Payloads: frame1080 (6.2 MB, a plain C++
//                              type), cloud128 (a 128-line point cloud, 8.4 MB, its size varying 60%-120% per
//                              frame), image1080 and image4k (fw::Image BGR8, 6.2 MB / 24.9 MB; when fw_image is
//                              built). zero_copy: (delta(8) - delta(1)) / 7 < half a frame
//   resources_shared, resources_separate
//                              four blocks that each fill a 16 MB resource once: all four the same resource, or one
//                              resource each: the memory of 1 resource against 4
//   versioned_slow_reader, versioned_fast_reader
//                              a fw::TiledMap of 10,000 1 KB tiles (policy: versioned), 100 tiles rewritten 200 times
//                              a second; a reader that holds its version 300 ms (or not at all): ResourceStats
//                              retained_tiles / retained_bytes at their highest, and the memory
//   tap_queue_8, tap_queue_32  a tapped (publish) 6.2 MB output at 30 Hz whose sink takes 100 ms a message: the tap
//                              queue holds at most tap_queue messages, so the memory must stay below (tap_queue + 6)
//                              frames (bounded): the queue, the message being serialized and its serialized bytes,
//                              the sink's queue of 2, the frame the source is filling, and one of allocator slack
//
//   blocks_100, blocks_1000
//                              that many blocks that do next to nothing (chains of 10, 30 messages a second): what
//                              one costs, its description in the graph included. block_heap_bytes: on the heap (glibc);
//                              block_bytes: what the process grew, its threads and allocator included, by block
//
// Every case runs in a process of its own (forked from this one, which has no threads then): memory a case freed
// stays in the allocator's arenas and would hide what the next case allocates.
//
// Per case: PSS (Linux; RSS elsewhere) before the box started, its median and highest while it ran, the median's
// growth in MB and in frames, Private_Dirty, threads, fds.
//
//   bench_memory_audit [--profile quick|standard] [--seconds S] [--cases name,...]
//
// quick: 3 s per case (about 2 min); standard: 10 s per case.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <sstream>
#include <sys/wait.h>
#include <unistd.h>
#include <string>
#include <thread>
#include <vector>

#if defined(__GLIBC__)
#include <malloc.h>
#endif

#include "bench_common.hpp"
#include "fw/fw.hpp"
#include "../src/memory.hpp"
#if defined(FW_BENCH_IMAGE)
#include <opencv2/core.hpp>

#include "fw/ros/msgs/image.hpp"
#endif

namespace fb = fw::bench;
using namespace std::chrono_literals;

// A plain C++ payload: an image or a point cloud's bytes
struct Frame {
    std::vector<std::uint8_t> bytes;
};
FW_REGISTER_TYPE(Frame, "bench/Frame")

struct BigGrid {
    std::vector<std::uint8_t> cells;
};
FW_REGISTER_TYPE(BigGrid, "bench/BigGrid")

using Tiles = fw::TiledMap<int, std::array<std::uint8_t, 1024>>;
struct VMap {
    std::uint64_t writes = 0;
    Tiles tiles;
};
FW_REGISTER_TYPE(VMap, "bench/VMap")
FW_COW_TYPE(VMap, writes, tiles);

namespace {

constexpr std::size_t MB = 1024 * 1024;
std::atomic<std::size_t> frame_bytes{6'220'800};
std::atomic<double> vary_lo{1.0}, vary_hi{1.0};  // a frame's size: frame_bytes times a factor in [lo, hi]
std::atomic<int> rate_hz{30};
std::atomic<int> image_w{1920}, image_h{1080};
std::atomic<int> reader_hold_ms{0};
std::atomic<int> tap_sink_ms{100};

// Fills with a fresh pseudo-random stream: every page touched, nothing the kernel could share or leave unmapped
void fill(std::uint8_t* p, std::size_t n, std::uint64_t seed) {
    std::uint64_t x = seed * 0x9E3779B97F4A7C15ull + 1;
    std::size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        std::memcpy(p + i, &x, 8);
    }
    for (; i < n; ++i) p[i] = static_cast<std::uint8_t>(x >> (8 * (i & 7)));
}

void gen_frame(fw::DriverContext& ctx) {
    std::uint64_t seq = 0;
    std::uint64_t x = 88172645463325252ull;
    while (ctx.sleep_period(std::chrono::nanoseconds(1'000'000'000 / rate_hz.load()))) {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        const double f = vary_lo + (vary_hi - vary_lo) * double(x % 1000) / 999.0;
        Frame fr;
        fr.bytes.resize(static_cast<std::size_t>(double(frame_bytes.load()) * f));
        fill(fr.bytes.data(), fr.bytes.size(), ++seq);
        ctx.emit("out", std::move(fr), fw::Time{std::int64_t(seq)});
    }
}

struct HoldFrame {
    fw::Msg<Frame> last;
    void on(fw::Msg<Frame> m) { last = std::move(m); }
};

#if defined(FW_BENCH_IMAGE)
void gen_image(fw::DriverContext& ctx) {
    std::uint64_t seq = 0;
    while (ctx.sleep_period(std::chrono::nanoseconds(1'000'000'000 / rate_hz.load()))) {
        fw::Image im;
        im.mat.create(image_h.load(), image_w.load(), CV_8UC3);
        im.encoding = "bgr8";
        fill(im.mat.data, im.mat.total() * im.mat.elemSize(), ++seq);
        ctx.emit("out", std::move(im), fw::Time{std::int64_t(seq)});
    }
}
struct HoldImage {
    fw::Msg<fw::Image> last;
    void on(fw::Msg<fw::Image> m) { last = std::move(m); }
};
#endif

// Resources: each user fills the resource once (16 MB), then only reads it
void tick(fw::DriverContext& ctx) {
    int i = 0;
    while (ctx.sleep_for(std::chrono::milliseconds(50))) ctx.emit("out", i++, fw::Time{i});
}
void grid_user(const int& t, fw::Write<BigGrid> g) {
    if (g->cells.empty()) {
        g->cells.resize(16 * MB);
        fill(g->cells.data(), g->cells.size(), std::uint64_t(t) + 7);
    }
}

// Versioned: the writer rewrites 100 tiles per call; the reader may hold its version
void map_tick(fw::DriverContext& ctx) {
    int i = 0;
    while (ctx.sleep_period(std::chrono::milliseconds(5))) ctx.emit("out", i++, fw::Time{i});
}
void map_writer(const int& t, fw::Write<VMap> m) {
    if (m->tiles.size() == 0)
        for (int k = 0; k < 10'000; ++k) {
            auto tile = m->tiles.edit(k);
            fill(tile->data(), 1024, std::uint64_t(k) + 1);
        }
    for (int k = 0; k < 100; ++k) {
        auto tile = m->tiles.edit((t * 100 + k) % 10'000);
        (*tile.operator->())[std::size_t(t) % 1024] = static_cast<std::uint8_t>(t);
    }
    ++m->writes;
}
void reader_tick(fw::DriverContext& ctx) {
    int i = 0;
    while (ctx.sleep_for(std::chrono::milliseconds(100))) ctx.emit("out", i++, fw::Time{i});
}
void map_reader(const int&, fw::Read<VMap> m) {
    (void)m->writes;
    if (const int ms = reader_hold_ms.load()) std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

void frame_sink(const Frame&) {}

void small_src(fw::DriverContext& ctx) {
    int i = 0;
    while (ctx.sleep_period(std::chrono::nanoseconds(1'000'000'000 / rate_hz.load())))
        ctx.emit("out", i++, fw::Time{i});
}
void small_hop(const int& x, int& y) { y = x; }

}  // namespace

FW_REGISTER_DRIVER(gen_frame, OUTPUTS(("out", Frame)));
FW_REGISTER_ALGORITHM_CLASS(HoldFrame, ON(("x", Frame, trigger, QUEUE(2, drop_oldest)), &HoldFrame::on));
#if defined(FW_BENCH_IMAGE)
FW_REGISTER_DRIVER(gen_image, OUTPUTS(("out", fw::Image)));
FW_REGISTER_ALGORITHM_CLASS(HoldImage, ON(("x", fw::Image, trigger, QUEUE(2, drop_oldest)), &HoldImage::on));
#endif
FW_REGISTER_DRIVER(tick, OUTPUTS(("out", int)));
FW_REGISTER_ALGORITHM(grid_user, INPUTS(("t", int, trigger, QUEUE(2, drop_oldest))), RESOURCES(("g", BigGrid, write)));
FW_REGISTER_DRIVER(map_tick, OUTPUTS(("out", int)));
FW_REGISTER_ALGORITHM(map_writer, INPUTS(("t", int, trigger, QUEUE(4, drop_oldest))), RESOURCES(("m", VMap, write)));
FW_REGISTER_DRIVER(reader_tick, OUTPUTS(("out", int)));
FW_REGISTER_ALGORITHM(map_reader, INPUTS(("t", int, trigger, QUEUE(2, drop_oldest))), RESOURCES(("m", VMap, read)));
FW_REGISTER_ALGORITHM(frame_sink, INPUTS(("x", Frame, trigger, QUEUE(2, drop_oldest))));
FW_REGISTER_DRIVER(small_src, OUTPUTS(("out", int)));
FW_REGISTER_ALGORITHM(small_hop, INPUTS(("x", int, trigger, QUEUE(4, drop_oldest))), OUTPUTS(("y", int)));

namespace {

// The tap case's source: gen_frame with a .msg form that writes the frame's bytes (what a recorder would serialize)
std::size_t to_cdr(const void* v, const fw::Time*, fw::WireCodec::Place place, void* ctx) {
    const auto* f = static_cast<const Frame*>(v);
    return fw::place_bytes(place, ctx, f->bytes.data(), f->bytes.size());
}
std::shared_ptr<void> from_cdr(const std::uint8_t*, std::size_t, fw::Time*) { return nullptr; }
const fw::WireCodec codec{&to_cdr, &from_cdr};
struct Wired {
    Wired() {
        auto& reg = fw::Registry::instance();
        auto d = *reg.find("gen_frame");
        d.name = "gen_frame_w";
        d.outputs[0].wire = "bench_msgs/msg/Blob";
        d.outputs[0].codec = &codec;
        reg.add(d);
    }
} wired;

void trim() {
#if defined(__GLIBC__)
    malloc_trim(0);
#endif
}
// Bytes the process has allocated and not freed; 0 where the C library does not say
std::size_t heap_bytes() {
#if defined(__GLIBC__)
    const auto m = mallinfo2();
    return m.uordblks + m.hblkhd;
#else
    return 0;
#endif
}
std::int64_t resident_kb(const fb::MemoryProbe& p) { return p.pss_kb >= 0 ? p.pss_kb : p.rss_kb; }

struct Case {
    std::string name;
    fw::GraphSpec graph;
    std::size_t frame = 0;  // the frame size the growth is counted in (0: MB only)
    std::size_t rate = 30;
    double lo = 1.0, hi = 1.0;
    int img_w = 0, img_h = 0;
    int hold_ms = 0;
    std::size_t tap_queue = 0;  // tap cases
    std::string resource;       // ResourceStats to report
    int blocks = 0;             // blocks cases: run_case makes the graph, whose memory counts too
};

Case fanout(const std::string& payload, int n) {
    Case c;
    c.name = "fanout_" + payload + "_" + std::to_string(n);
    auto& g = c.graph;
    g.box("box").workers = 4;
    const bool image = payload.rfind("image", 0) == 0;
    g.add("src", image ? "gen_image" : "gen_frame");
    for (int i = 0; i < n; ++i) {
        const std::string h = "hold" + std::to_string(i);
        g.add(h, image ? "HoldImage" : "HoldFrame").connect("src.out", h + ".x");
    }
    if (payload == "frame1080") c.frame = 1920 * 1080 * 3;
    if (payload == "cloud128") {
        c.frame = 262'144 * 32;
        c.lo = 0.6;
        c.hi = 1.2;
    }
    if (payload == "image1080") c.frame = 1920 * 1080 * 3, c.img_w = 1920, c.img_h = 1080;
    if (payload == "image4k") c.frame = 3840 * 2160 * 3, c.img_w = 3840, c.img_h = 2160;
    return c;
}

Case resources(bool shared) {
    Case c;
    c.name = shared ? "resources_shared" : "resources_separate";
    auto& g = c.graph;
    auto& box = g.box("box");
    box.workers = 2;
    g.add("t", "tick");
    for (int i = 0; i < 4; ++i) {
        const std::string r = shared ? "grid" : "grid" + std::to_string(i), u = "user" + std::to_string(i);
        box.resources[r].type = "bench/BigGrid";
        g.add(u, "grid_user").connect("t.out", u + ".t").connect(r, u + ".g");
    }
    c.frame = 16 * MB;
    return c;
}

Case versioned(bool slow) {
    Case c;
    c.name = slow ? "versioned_slow_reader" : "versioned_fast_reader";
    auto& g = c.graph;
    auto& box = g.box("box");
    box.workers = 2;
    box.resources["m"].type = "bench/VMap";
    box.resources["m"].versioned = true;
    g.add("t", "map_tick").add("w", "map_writer").add("rt", "reader_tick").add("r", "map_reader");
    g.connect("t.out", "w.t").connect("m", "w.m").connect("rt.out", "r.t").connect("m", "r.m");
    c.hold_ms = slow ? 300 : 0;
    c.resource = "m";
    c.frame = 10'000 * 1024;
    return c;
}

Case tap(std::size_t queue) {
    Case c;
    c.name = "tap_queue_" + std::to_string(queue);
    auto& g = c.graph;
    g.box("box").workers = 2;
    g.box("box").tap_queue = queue;
    g.add("src", "gen_frame_w").add("snk", "frame_sink").connect("src.out", "snk.x");
    g.tap("src.out", false, true);
    c.frame = 1920 * 1080 * 3;
    c.tap_queue = queue;
    return c;
}

Case blocks(int n) {
    Case c;
    c.name = "blocks_" + std::to_string(n);
    c.blocks = n;
    return c;
}
fw::GraphSpec blocks_graph(int n) {
    fw::GraphSpec g;
    g.box("box").workers = 4;
    g.add("src", "small_src");
    for (int i = 0; i < n; ++i) {
        const std::string b = "b" + std::to_string(i);
        g.add(b, "small_hop");
        g.connect(i % 10 ? "b" + std::to_string(i - 1) + ".y" : std::string("src.out"), b + ".x");
    }
    return g;
}

struct Outcome {
    std::string metrics;
    double delta_frames = 0;
};

Outcome run_case(Case& c, double seconds, std::string& error) {
    frame_bytes = c.frame ? c.frame : MB;
    vary_lo = c.lo;
    vary_hi = c.hi;
    rate_hz = int(c.rate);
    image_w = c.img_w ? c.img_w : 1920;
    image_h = c.img_h ? c.img_h : 1080;
    reader_hold_ms = c.hold_ms;
    trim();
    std::this_thread::sleep_for(200ms);
    const fb::MemoryProbe before = fb::probe_memory();
    const std::size_t heap0 = heap_bytes();
    if (c.blocks) c.graph = blocks_graph(c.blocks);
    fw::Container::Options o;
    o.log = [](fw::Severity s, const std::string& m) {
        if (s >= fw::Severity::warning) std::fprintf(stderr, "[box] %s\n", m.c_str());
    };
    o.tap_sink = [](std::size_t, const fw::TapEndpoint&, const fw::AnyMsg&, const std::uint8_t*, std::size_t) {
        std::this_thread::sleep_for(std::chrono::milliseconds(tap_sink_ms.load()));
    };
    Outcome out;
    {
        fw::Container box(c.graph, o);
        if (const auto v = box.validate(); !v.ok()) {
            error = "the graph does not validate";
            for (const auto& e : v.errors) error += "; " + e;
            return out;
        }
        if (box.configure() != fw::Result::ok || box.activate() != fw::Result::ok) {
            error = "configure / activate failed";
            box.shutdown();
            return out;
        }
        std::this_thread::sleep_for(1500ms);  // the queues and the holders fill
        std::vector<std::int64_t> kb;
        fb::MemoryProbe last;
        std::int64_t retained_tiles = 0, retained_bytes = 0, tiles = 0;
        const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
        while (std::chrono::steady_clock::now() < end) {
            std::this_thread::sleep_for(100ms);
            last = fb::probe_memory();
            kb.push_back(resident_kb(last));
            if (!c.resource.empty())
                for (const auto& r : box.stats().resources)
                    if (r.name == c.resource) {
                        retained_tiles = std::max(retained_tiles, r.retained_tiles);
                        retained_bytes = std::max(retained_bytes, r.retained_bytes);
                        tiles = r.tiles;
                    }
        }
        std::uint64_t tap_dropped = 0;
        for (const auto& t : box.stats().taps) tap_dropped += t.dropped;
        const std::size_t heap = heap_bytes();
        box.deactivate();
        box.shutdown();
        std::sort(kb.begin(), kb.end());
        const std::int64_t median = kb.empty() ? 0 : kb[kb.size() / 2], highest = kb.empty() ? 0 : kb.back();
        const double delta_mb = double(median - resident_kb(before)) / 1024.0;
        out.delta_frames = c.frame ? delta_mb * double(MB) / double(c.frame) : 0;
        fb::Json::Object m;
        m.add("before_kb", resident_kb(before))
            .add("median_kb", median)
            .add("highest_kb", highest)
            .add("delta_mb", delta_mb)
            .add("frame_bytes", std::uint64_t(c.frame))
            .add("delta_frames", out.delta_frames)
            .add("private_dirty_kb", last.private_dirty_kb)
            .add("threads", last.threads)
            .add("fds", last.fds)
            .add("pss", before.pss_kb >= 0);
        if (c.blocks)
            m.add("blocks", c.blocks)
                .add("block_heap_bytes", heap > heap0 ? double(heap - heap0) / c.blocks : 0.0)
                .add("block_bytes", delta_mb * 1048576.0 / c.blocks);
        if (!c.resource.empty())
            m.add("tiles", tiles).add("retained_tiles_max", retained_tiles).add("retained_bytes_max", retained_bytes);
        if (c.tap_queue) {
            m.add("tap_queue", std::uint64_t(c.tap_queue))
                .add("bounded", out.delta_frames <= double(c.tap_queue) + 6.0);
            m.add("tap_dropped", tap_dropped);
        }
        out.metrics = m.str();
    }
    return out;
}

// run_case in a child process: its metrics come back through a pipe, then "\n" and delta_frames, or "!" and the error
Outcome run_isolated(Case& c, double seconds, std::string& error) {
    int fd[2];
    if (pipe(fd) != 0) {
        error = "pipe failed";
        return {};
    }
    std::fflush(stdout);
    std::fflush(stderr);
    const pid_t pid = fork();
    if (pid == 0) {
        close(fd[0]);
        std::string err;
        const Outcome o = run_case(c, seconds, err);
        const std::string out = o.metrics.empty() ? "!" + err : o.metrics + "\n" + std::to_string(o.delta_frames);
        for (std::size_t at = 0; at < out.size();) {
            const ssize_t n = write(fd[1], out.data() + at, out.size() - at);
            if (n <= 0) break;
            at += std::size_t(n);
        }
        close(fd[1]);
        std::fflush(stdout);
        _exit(0);
    }
    close(fd[1]);
    std::string got;
    char buf[4096];
    for (ssize_t n; (n = read(fd[0], buf, sizeof buf)) > 0;) got.append(buf, std::size_t(n));
    close(fd[0]);
    int status = 0;
    waitpid(pid, &status, 0);
    Outcome o;
    if (got.empty()) {
        error = "the case's process ended without a result (status " + std::to_string(status) + ")";
    } else if (got[0] == '!') {
        error = got.substr(1);
    } else {
        const auto nl = got.rfind('\n');
        o.metrics = got.substr(0, nl);
        o.delta_frames = std::atof(got.c_str() + nl + 1);
    }
    return o;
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
            std::fprintf(stderr, "bench_memory_audit: unknown option %s\n", a.c_str());
            return 2;
        }
    }
    fb::name_thread("bench:main");
    fw::internal::keep_freed_memory();  // as fw_container
    fb::Report rep("bench_memory_audit");
    if (!fb::release_build()) rep.note("not a Release build: numbers are not comparable");
    if (fb::probe_memory().pss_kb < 0) rep.note("no PSS on this system (Linux /proc/self/smaps_rollup): RSS instead");
    std::vector<std::string> payloads{"frame1080", "cloud128"};
#if defined(FW_BENCH_IMAGE)
    payloads.push_back("image1080");
    payloads.push_back("image4k");
#else
    rep.note("fw_image is not built: the fw::Image cases are left out");
#endif
    std::vector<Case> cases;
    for (const auto& p : payloads)
        for (int n : {1, 4, 8}) cases.push_back(fanout(p, n));
    for (bool s : {true, false}) cases.push_back(resources(s));
    for (bool s : {true, false}) cases.push_back(versioned(s));
    for (std::size_t q : {std::size_t(8), std::size_t(32)}) cases.push_back(tap(q));
    for (int n : {100, 1000}) cases.push_back(blocks(n));
    auto wanted = [&](const std::string& n) {
        return only.empty() || std::find(only.begin(), only.end(), n) != only.end();
    };
    int failed = 0;
    std::map<std::string, double> fan;  // fanout_<payload>_<n> -> delta in frames
    for (auto& c : cases) {
        if (!wanted(c.name)) continue;
        std::string error;
        const Outcome o = run_isolated(c, seconds, error);
        if (o.metrics.empty()) {
            ++failed;
            std::printf("%-28s FAILED: %s\n", c.name.c_str(), error.c_str());
            rep.skip_case(c.name, "failed: " + error, "memory_audit");
            continue;
        }
        fan[c.name] = o.delta_frames;
        if (c.blocks) std::printf("%-28s %s\n", c.name.c_str(), o.metrics.c_str());
        else std::printf("%-28s grew %.2f frames\n", c.name.c_str(), o.delta_frames);
        std::fflush(stdout);
        rep.add_case(c.name, o.metrics, "memory_audit");
    }
    // The verdicts over cases
    for (const auto& p : payloads) {
        const auto a = fan.find("fanout_" + p + "_1"), b = fan.find("fanout_" + p + "_8");
        if (a == fan.end() || b == fan.end()) continue;
        const double per_consumer = (b->second - a->second) / 7.0;
        const bool zero_copy = per_consumer < 0.5, resident = a->second >= 0.9;
        std::printf("%-28s %.2f frames per extra consumer: %s; a frame resident: %s\n", ("zero_copy_" + p).c_str(),
                    per_consumer, zero_copy ? "zero copy" : "COPIES", resident ? "yes" : "NO (zero page?)");
        rep.add_case("zero_copy_" + p,
                     fb::Json::Object()
                         .add("frames_per_extra_consumer", per_consumer)
                         .add("zero_copy", zero_copy)
                         .add("frame_resident", resident)
                         .str(),
                     "memory_audit");
    }
    {
        const auto s = fan.find("resources_shared"), d = fan.find("resources_separate");
        if (s != fan.end() && d != fan.end())
            rep.add_case("resources_duplication",
                         fb::Json::Object()
                             .add("shared_resources", s->second)
                             .add("separate_resources", d->second)
                             .add("ratio", s->second > 0 ? d->second / s->second : 0.0)
                             .str(),
                         "memory_audit");
    }
    rep.emit();
    return failed ? 1 : 0;
}
