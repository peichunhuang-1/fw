// Suite 2B: a long run under a mixed load, sampled once a second, to tell an
// allocator's plateau from memory that keeps growing. Not a ctest; bench/run_bench.py runs it in the soak profile.
//
// The load, in one box of this process:
//   - a 1080p-sized frame (6.2 MB, a fresh xorshift fill each time: no zero pages) at 30 Hz to 4 blocks that keep it
//   - a fw::TiledMap of 10,000 1 KB tiles (policy: versioned), 100 tiles rewritten 200 times a second, and a reader
//     that holds its version 300 ms twice a second
//   - the frame tapped (publish) to a sink that keeps nothing
//   - 1 kHz small messages through a chain of 5 blocks
// and every --cycle seconds (default 30) the box is deactivated and activated again; every 5th time it is destroyed
// and made anew (a box restart). A config:// reload and a cross-box restart are not in this load (bench_crossbox
// restarts processes).
//
// Every second: RSS, PSS, Private_Dirty (Linux /proc), the heap in use (glibc mallinfo2: uordblks + hblkhd) and what
// the allocator holds from the OS (arena + hblkhd), fds, threads and /dev/shm/fw.*. After a warm-up (the first 10% of
// the run, at least 60 s; 10 s in the self-check), each series is reduced to its lowest value per 10 s (3 s in the
// self-check; the floor
// under the frames that happen to be in flight, 6 MB each) and gets a least-squares slope in MB per hour and its R^2.
// A leak is memory that keeps rising (slope above 10 MB/h with R^2 above 0.6, and more than 2 MB over the analysed
// span, so that a short run does not report a fraction of a MB) in
//   - the heap in use, or
//   - the memory outside the heap: PSS less what the allocator holds (mmaps, thread stacks, shared memory)
// or threads / fds that end higher than they were after the warm-up. PSS and Private_Dirty alone are reported but do
// not decide: freed 6 MB frames stay in the allocator's arenas for reuse (glibc raises its mmap threshold once a
// large block is freed), so PSS climbs while it fills them and levels off, with the heap in use flat; a short run
// would read that as a leak.
//
// What it can see depends on the run's length: frames in flight move the heap by 6 MB at a time, so a leak shows once
// it outgrows that. In 45 s a clean run's slopes still wander by a few hundred MB/h; an hour, about 10 MB/h.
//
// Before the soak, a self-check in a forked child process: 45 s of the same load with a leak injected (one
// fresh 1 MB block kept every 100 frames by each of the 4 holders, about 4 GB/h) must be reported a leak, and 45 s
// without must not. The report says whether it passed (calibration_ok); --no-self-check skips it.
//
//   bench_memory_soak [--hours H | --minutes M] [--cycle S] [--inject-leak MB_PER_100_FRAMES] [--no-self-check]
//                     [--series-every S]
//
// The report keeps one sample every --series-every seconds (default 10) of each series.

#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#if defined(__GLIBC__)
#include <malloc.h>
#endif

#include "bench_common.hpp"
#include "fw/fw.hpp"
#include "../src/memory.hpp"

namespace fb = fw::bench;
using namespace std::chrono_literals;

struct Frame {
    std::vector<std::uint8_t> bytes;
};
FW_REGISTER_TYPE(Frame, "bench/SoakFrame")

using Tiles = fw::TiledMap<int, std::array<std::uint8_t, 1024>>;
struct VMap {
    std::uint64_t writes = 0;
    Tiles tiles;
};
FW_REGISTER_TYPE(VMap, "bench/SoakMap")
FW_COW_TYPE(VMap, writes, tiles);

namespace {

std::atomic<double> leak_mb_per_100{0};
std::vector<std::unique_ptr<std::uint8_t[]>> leaked;  // kept: the injected leak
std::mutex leak_mu;

void fill(std::uint8_t* p, std::size_t n, std::uint64_t seed) {
    std::uint64_t x = seed * 0x9E3779B97F4A7C15ull + 1;
    std::size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        std::memcpy(p + i, &x, 8);
    }
    for (; i < n; ++i) p[i] = static_cast<std::uint8_t>(x);
}

void soak_frames(fw::DriverContext& ctx) {
    std::uint64_t seq = 0;
    while (ctx.sleep_period(std::chrono::nanoseconds(1'000'000'000 / 30))) {
        Frame f;
        f.bytes.resize(1920 * 1080 * 3);
        fill(f.bytes.data(), f.bytes.size(), ++seq);
        ctx.emit("out", std::move(f), fw::Time{std::int64_t(seq)});
    }
}
struct SoakHold {
    fw::Msg<Frame> last;
    std::uint64_t n = 0;
    void on(fw::Msg<Frame> m) {
        last = std::move(m);
        if (++n % 100 == 0)
            if (const double mb = leak_mb_per_100.load(); mb > 0) {
                const auto bytes = static_cast<std::size_t>(mb * 1024 * 1024);
                std::unique_ptr<std::uint8_t[]> p(new std::uint8_t[bytes]);
                fill(p.get(), bytes, n);
                std::lock_guard<std::mutex> lk(leak_mu);
                leaked.push_back(std::move(p));
            }
    }
};
void frame_sink(const Frame&) {}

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
void slow_tick(fw::DriverContext& ctx) {
    int i = 0;
    while (ctx.sleep_for(std::chrono::milliseconds(500))) ctx.emit("out", i++, fw::Time{i});
}
void map_reader(const int&, fw::Read<VMap> m) {
    (void)m->writes;
    std::this_thread::sleep_for(300ms);
}

void small_src(fw::DriverContext& ctx) {
    int i = 0;
    while (ctx.sleep_period(std::chrono::milliseconds(1))) ctx.emit("out", i++, fw::Time{i});
}
void small_hop(const int& x, int& y) { y = x + 1; }
void small_sink(const int&) {}

}  // namespace

FW_REGISTER_DRIVER(soak_frames, OUTPUTS(("out", Frame)));
FW_REGISTER_ALGORITHM_CLASS(SoakHold, ON(("x", Frame, trigger, QUEUE(2, drop_oldest)), &SoakHold::on));
FW_REGISTER_ALGORITHM(frame_sink, INPUTS(("x", Frame, trigger, QUEUE(2, drop_oldest))));
FW_REGISTER_DRIVER(map_tick, OUTPUTS(("out", int)));
FW_REGISTER_ALGORITHM(map_writer, INPUTS(("t", int, trigger, QUEUE(4, drop_oldest))), RESOURCES(("m", VMap, write)));
FW_REGISTER_DRIVER(slow_tick, OUTPUTS(("out", int)));
FW_REGISTER_ALGORITHM(map_reader, INPUTS(("t", int, trigger, QUEUE(2, drop_oldest))), RESOURCES(("m", VMap, read)));
FW_REGISTER_DRIVER(small_src, OUTPUTS(("out", int)));
FW_REGISTER_ALGORITHM(small_hop, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM(small_sink, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))));

namespace {

// The tapped output needs a .msg form: the frame's bytes
std::size_t to_cdr(const void* v, const fw::Time*, fw::WireCodec::Place place, void* ctx) {
    const auto* f = static_cast<const Frame*>(v);
    return fw::place_bytes(place, ctx, f->bytes.data(), f->bytes.size());
}
std::shared_ptr<void> from_cdr(const std::uint8_t*, std::size_t, fw::Time*) { return nullptr; }
const fw::WireCodec codec{&to_cdr, &from_cdr};
struct Wired {
    Wired() {
        auto& reg = fw::Registry::instance();
        auto d = *reg.find("soak_frames");
        d.name = "soak_frames_w";
        d.outputs[0].wire = "bench_msgs/msg/Blob";
        d.outputs[0].codec = &codec;
        reg.add(d);
    }
} wired;

fw::GraphSpec soak_graph() {
    fw::GraphSpec g;
    auto& box = g.box("box");
    box.workers = 4;
    box.tap_queue = 8;
    box.resources["m"].type = "bench/SoakMap";
    box.resources["m"].versioned = true;
    g.add("frames", "soak_frames_w").add("tapsink", "frame_sink").connect("frames.out", "tapsink.x");
    for (int i = 0; i < 4; ++i) {
        const std::string h = "hold" + std::to_string(i);
        g.add(h, "SoakHold").connect("frames.out", h + ".x");
    }
    g.tap("frames.out", false, true);
    g.add("mt", "map_tick").add("mw", "map_writer").add("st", "slow_tick").add("mr", "map_reader");
    g.connect("mt.out", "mw.t").connect("m", "mw.m").connect("st.out", "mr.t").connect("m", "mr.m");
    g.add("ss", "small_src");
    std::string prev = "ss.out";
    for (int i = 0; i < 5; ++i) {
        const std::string h = "sh" + std::to_string(i);
        g.add(h, "small_hop").connect(prev, h + ".x");
        prev = h + ".y";
    }
    g.add("sk", "small_sink").connect(prev, "sk.x");
    return g;
}

struct Sample {
    double t_s = 0;
    double rss_mb = 0, pss_mb = 0, dirty_mb = 0, heap_mb = 0, heap_held_mb = 0;
    std::int64_t fds = 0, threads = 0, shm_files = 0;
};

// The heap in use (uordblks + hblkhd: live chunks, mmapped ones included), and what the allocator holds from the OS
// (arena + hblkhd): the difference is freed memory kept for reuse, which PSS counts but is not a leak
double heap_in_use_mb() {
#if defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 33))
    const auto m = mallinfo2();
    return double(m.uordblks + m.hblkhd) / (1024.0 * 1024.0);
#else
    return -1;
#endif
}
double heap_held_mb() {
#if defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 33))
    const auto m = mallinfo2();
    return double(m.arena + m.hblkhd) / (1024.0 * 1024.0);
#else
    return -1;
#endif
}

struct Fit {
    double slope_per_h = 0, r2 = 0;
    std::size_t n = 0;
    double span_h = 0;  // the samples' time span
};
// Least squares of y over t (seconds), from warm_s on
template <class Get>
Fit fit(const std::vector<Sample>& s, double warm_s, Get get) {
    double n = 0, st = 0, sy = 0, stt = 0, sty = 0, syy = 0;
    for (const auto& x : s) {
        if (x.t_s < warm_s) continue;
        const double y = get(x);
        if (y < 0) continue;
        n += 1, st += x.t_s, sy += y, stt += x.t_s * x.t_s, sty += x.t_s * y, syy += y * y;
    }
    Fit f;
    f.n = std::size_t(n);
    if (n < 3) return f;
    double lo = 1e300, hi = -1e300;
    for (const auto& x : s)
        if (x.t_s >= warm_s && get(x) >= 0) lo = std::min(lo, x.t_s), hi = std::max(hi, x.t_s);
    f.span_h = (hi - lo) / 3600.0;
    const double vt = stt - st * st / n, vy = syy - sy * sy / n, cv = sty - st * sy / n;
    if (vt <= 0) return f;
    const double b = cv / vt;
    f.slope_per_h = b * 3600.0;
    f.r2 = vy > 0 ? (cv * cv) / (vt * vy) : 0;
    return f;
}
constexpr double kLeakMbPerH = 10, kLeakR2 = 0.6;
constexpr double kLeakMinMb = 2;
bool leaking(const Fit& f, double min_mb = kLeakMinMb) {
    return f.slope_per_h > kLeakMbPerH && f.r2 > kLeakR2 && f.slope_per_h * f.span_h > min_mb;
}

struct Run {
    std::vector<Sample> samples;
    std::uint64_t cycles = 0, restarts = 0;
    std::string error;
};

// The load for `seconds`, sampled every second; deactivate / activate every cycle_s, a new box every 5th time
Run soak(double seconds, double cycle_s, bool quiet) {
    Run run;
    fw::Container::Options o;
    o.log = [quiet](fw::Severity s, const std::string& m) {
        if (!quiet && s >= fw::Severity::error) std::fprintf(stderr, "[box] %s\n", m.c_str());
    };
    o.tap_sink = [](std::size_t, const fw::TapEndpoint&, const fw::AnyMsg&, const std::uint8_t*, std::size_t) {};
    auto box = std::make_unique<fw::Container>(soak_graph(), o);
    if (!box->validate().ok() || box->configure() != fw::Result::ok || box->activate() != fw::Result::ok) {
        run.error = "the box did not start";
        return run;
    }
    const std::int64_t t0 = fb::mono_ns();
    std::int64_t next_sample = t0, next_cycle = t0 + std::int64_t(cycle_s * 1e9);
    const std::int64_t end = t0 + std::int64_t(seconds * 1e9);
    while (fb::mono_ns() < end) {
        fb::sleep_until_ns(std::min(next_sample, next_cycle));
        const std::int64_t now = fb::mono_ns();
        if (now >= next_cycle) {
            next_cycle += std::int64_t(cycle_s * 1e9);
            ++run.cycles;
            if (run.cycles % 5 == 0) {  // a box restart
                box->deactivate();
                box->shutdown();
                box = std::make_unique<fw::Container>(soak_graph(), o);
                ++run.restarts;
                if (box->configure() != fw::Result::ok || box->activate() != fw::Result::ok) {
                    run.error = "the box did not start again after restart " + std::to_string(run.restarts);
                    break;
                }
            } else {
                box->deactivate();
                if (box->activate() != fw::Result::ok) {
                    run.error = "activate failed in cycle " + std::to_string(run.cycles);
                    break;
                }
            }
        }
        if (fb::mono_ns() >= next_sample) {
            next_sample += 1'000'000'000;
            const fb::MemoryProbe p = fb::probe_memory();
            Sample s;
            s.t_s = double(fb::mono_ns() - t0) / 1e9;
            s.rss_mb = double(p.rss_kb) / 1024.0;
            s.pss_mb = p.pss_kb >= 0 ? double(p.pss_kb) / 1024.0 : -1;
            s.dirty_mb = p.private_dirty_kb >= 0 ? double(p.private_dirty_kb) / 1024.0 : -1;
            s.heap_mb = heap_in_use_mb();
            s.heap_held_mb = heap_held_mb();
            s.fds = p.fds;
            s.threads = p.threads;
            s.shm_files = p.shm_fw_files;
            run.samples.push_back(s);
        }
    }
    box->deactivate();
    box->shutdown();
    return run;
}

struct Verdict {
    Fit pss, dirty, heap, rss, outside;
    std::int64_t threads_grew = 0, fds_grew = 0;
    bool leak = false;
};
// The lowest value of each series per bucket_s: what stays when the frames in flight are gone
std::vector<Sample> floors(const std::vector<Sample>& in, double bucket_s) {
    std::vector<Sample> out;
    for (const auto& x : in) {
        const double b = std::floor(x.t_s / bucket_s);
        if (out.empty() || std::floor(out.back().t_s / bucket_s) != b) {
            out.push_back(x);
            out.back().t_s = (b + 0.5) * bucket_s;
            continue;
        }
        Sample& f = out.back();
        auto low = [](double& a, double v) { a = (a < 0 || (v >= 0 && v < a)) ? v : a; };
        low(f.rss_mb, x.rss_mb);
        low(f.pss_mb, x.pss_mb);
        low(f.dirty_mb, x.dirty_mb);
        low(f.heap_mb, x.heap_mb);
        // outside the heap = PSS - held: the floor of the difference, not of each
        const double fo = (f.pss_mb >= 0 ? f.pss_mb : f.rss_mb) - f.heap_held_mb;
        const double xo = (x.pss_mb >= 0 ? x.pss_mb : x.rss_mb) - x.heap_held_mb;
        if (x.heap_held_mb >= 0 && xo < fo) f.heap_held_mb = (f.pss_mb >= 0 ? f.pss_mb : f.rss_mb) - xo;
        f.threads = x.threads;
        f.fds = x.fds;
    }
    return out;
}

// bucket_s: the floors' width; min_mb: the growth over the analysed span below which nothing is a leak. The soak uses
// 10 s and 2 MB; the 45 s self-check 3 s (still 90 frames a bucket) and 5 MB, so that its line has a dozen points
// rather than three, and a few MB of allocator settling is not read as a leak (the injected one adds about 10 MB)
Verdict judge(const Run& run, double warm_s, double bucket_s = 10, double min_mb = kLeakMinMb) {
    Verdict v;
    Run r;
    r.samples = floors(run.samples, bucket_s);
    v.rss = fit(r.samples, warm_s, [](const Sample& s) { return s.rss_mb; });
    v.pss = fit(r.samples, warm_s, [](const Sample& s) { return s.pss_mb; });
    v.dirty = fit(r.samples, warm_s, [](const Sample& s) { return s.dirty_mb; });
    v.heap = fit(r.samples, warm_s, [](const Sample& s) { return s.heap_mb; });
    v.outside = fit(r.samples, warm_s, [](const Sample& s) {
        const double total = s.pss_mb >= 0 ? s.pss_mb : s.rss_mb;
        return s.heap_held_mb >= 0 ? total - s.heap_held_mb : -1.0;
    });
    // After the warm-up: the first sample from then on against the last
    const Sample* first = nullptr;
    for (const auto& s : r.samples)
        if (s.t_s >= warm_s) {
            first = &s;
            break;
        }
    if (first && !r.samples.empty()) {
        v.threads_grew = r.samples.back().threads - first->threads;
        v.fds_grew = r.samples.back().fds - first->fds;
    }
    if (v.heap.n) v.leak = leaking(v.heap, min_mb) || leaking(v.outside, min_mb);
    else
        v.leak = v.pss.n ? leaking(v.pss, min_mb)
                         : leaking(v.rss, min_mb);  // no mallinfo2 here: the process's memory decides
    v.leak = v.leak || v.threads_grew > 0 || v.fds_grew > 0;
    return v;
}

std::string fit_json(const Fit& f) {
    return fb::Json::Object()
        .add("slope_mb_per_h", f.slope_per_h)
        .add("r2", f.r2)
        .add("samples", std::uint64_t(f.n))
        .str();
}
std::string verdict_json(const Verdict& v) {
    return fb::Json::Object()
        .raw("pss", fit_json(v.pss))
        .raw("private_dirty", fit_json(v.dirty))
        .raw("heap", fit_json(v.heap))
        .raw("rss", fit_json(v.rss))
        .raw("outside_heap", fit_json(v.outside))
        .add("threads_grew", v.threads_grew)
        .add("fds_grew", v.fds_grew)
        .add("leak", v.leak)
        .str();
}

// The self-check: one child process per run (the injected leak stays in the child)
bool self_check_run(double mb_per_100, double seconds, bool& leak_seen) {
    int fd[2];
    if (pipe(fd) != 0) return false;
    std::fflush(stdout);
    const pid_t pid = fork();
    if (pid == 0) {
        close(fd[0]);
        leak_mb_per_100 = mb_per_100;
        const Run r = soak(seconds, 1e9, true);
        const Verdict v = judge(r, 10, 3, 5);
        const char c = !r.error.empty() ? 'E' : v.leak ? 'L' : 'N';
        std::printf(
            "self-check run, %.1f MB leaked per 100 frames: heap %+.1f MB/h (R^2 %.2f), outside the heap %+.1f "
            "MB/h (R^2 %.2f): %s\n",
            mb_per_100, v.heap.slope_per_h, v.heap.r2, v.outside.slope_per_h, v.outside.r2,
            v.leak ? "leak" : "no leak");
        std::fflush(stdout);
        (void)!write(fd[1], &c, 1);
        _exit(0);
    }
    close(fd[1]);
    char c = 0;
    const bool got = read(fd[0], &c, 1) == 1;
    close(fd[0]);
    int status = 0;
    waitpid(pid, &status, 0);
    leak_seen = c == 'L';
    return got && c != 'E';
}

}  // namespace

int main(int argc, char** argv) {
    double seconds = 3600, cycle_s = 30, series_every = 10;
    bool self_check = true;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const char* v = i + 1 < argc ? argv[i + 1] : nullptr;
        if (a == "--no-self-check") {
            self_check = false;
            continue;
        }
        if (!v) {
            std::fprintf(stderr, "bench_memory_soak: %s needs a value\n", a.c_str());
            return 2;
        }
        ++i;
        if (a == "--hours") seconds = std::atof(v) * 3600;
        else if (a == "--minutes") seconds = std::atof(v) * 60;
        else if (a == "--cycle") cycle_s = std::max(1.0, std::atof(v));
        else if (a == "--inject-leak") leak_mb_per_100 = std::atof(v);
        else if (a == "--series-every") series_every = std::max(1.0, std::atof(v));
        else {
            std::fprintf(stderr, "bench_memory_soak: unknown option %s\n", a.c_str());
            return 2;
        }
    }
    fb::name_thread("bench:main");
    fw::internal::keep_freed_memory();  // as fw_container
    fb::Report rep("bench_memory_soak");
    if (!fb::release_build()) rep.note("not a Release build: numbers are not comparable");
    int failed = 0;
    if (self_check) {
        bool with = false, without = true;
        const bool ran = self_check_run(1.0, 45, with) && self_check_run(0.0, 45, without);
        const bool ok = ran && with && !without;
        std::printf("self-check: injected leak %s, no leak %s: %s\n", with ? "reported" : "NOT reported",
                    without ? "REPORTED" : "not reported", ok ? "ok" : "FAIL");
        rep.add_case("self_check",
                     fb::Json::Object()
                         .add("ran", ran)
                         .add("injected_leak_reported", with)
                         .add("clean_run_reported", without)
                         .add("calibration_ok", ok)
                         .str(),
                     "memory_soak");
        if (!ok) ++failed;
    }
    const double warm_s = std::max(60.0, seconds * 0.1);
    std::printf("soak: %.0f s (warm-up %.0f s), a cycle every %.0f s%s\n", seconds, warm_s, cycle_s,
                leak_mb_per_100 > 0 ? ", with an injected leak" : "");
    std::fflush(stdout);
    const Run r = soak(seconds, cycle_s, false);
    if (!r.error.empty()) {
        ++failed;
        rep.note("soak: " + r.error);
    }
    const Verdict v = judge(r, warm_s);
    std::vector<std::string> series;
    double next = 0;
    for (const auto& s : r.samples) {
        if (s.t_s < next) continue;
        next = s.t_s + series_every;
        series.push_back(fb::Json::Object()
                             .add("t_s", s.t_s)
                             .add("rss_mb", s.rss_mb)
                             .add("pss_mb", s.pss_mb)
                             .add("private_dirty_mb", s.dirty_mb)
                             .add("heap_mb", s.heap_mb)
                             .add("heap_held_mb", s.heap_held_mb)
                             .add("fds", s.fds)
                             .add("threads", s.threads)
                             .add("shm_files", s.shm_files)
                             .str());
    }
    auto first_last = [&](auto get) {
        if (r.samples.empty()) return std::string("{}");
        return fb::Json::Object().add("first", get(r.samples.front())).add("last", get(r.samples.back())).str();
    };
    rep.add_case("soak",
                 fb::Json::Object()
                     .add("seconds", seconds)
                     .add("warmup_s", warm_s)
                     .add("cycles", r.cycles)
                     .add("restarts", r.restarts)
                     .add("injected_leak_mb_per_100_frames", leak_mb_per_100.load())
                     .raw("verdict", verdict_json(v))
                     .raw("fds", first_last([](const Sample& s) { return s.fds; }))
                     .raw("threads", first_last([](const Sample& s) { return s.threads; }))
                     .raw("series", fb::Json::array(series))
                     .str(),
                 "memory_soak");
    std::printf(
        "soak: heap in use %+.1f MB/h (R^2 %.2f), outside the heap %+.1f MB/h (R^2 %.2f), PSS %+.1f MB/h "
        "(R^2 %.2f), threads %+lld, fds %+lld: %s\n",
        v.heap.slope_per_h, v.heap.r2, v.outside.slope_per_h, v.outside.r2, v.pss.slope_per_h, v.pss.r2,
        (long long)v.threads_grew, (long long)v.fds_grew, v.leak ? "LEAK" : "no leak");
    rep.emit();
    return failed ? 1 : (v.leak ? 3 : 0);
}
