// Suite 3A (plan 2026-12-03 benchmark §4.1): what starting a box costs, stage by stage. Not a ctest (its numbers are
// the machine's); bench/run_bench.py runs it.
//
// Every start is a process of its own (forked from this one before it has any threads), so each stage runs for the
// first time in it, as when fw_container starts; the files are in the page cache by then (a start after boot reads
// them from disk first, which this does not measure). Stages, in order:
//
//   load          fw::load_library of a block library with 1, 10 or 50 blocks (libfw_bench_blocks_<n>.so, made by
//                 the build next to this program)
//   parse_flat    parse_graph_file of a graph of --blocks blocks in one box (a driver, a chain, a parallel block)
//   parse_sub     parse_graph_file of a graph that places one 10-block sub-graph 20 times (200 blocks flattened)
//   validate      Container::validate of the flat graph
//   configure     Container::configure of it
//   ttff          activate until the first message reaches the end of the chain (time to first frame)
//   par_first     the first fw::parallel_for of a THREADS(4) block (its pool is made then), and par_second, the
//                 next one: the cost a lazily made pool adds to the first call
//
// Per stage: wall time, the process's CPU time, minor / major page faults and the threads it added; over --repeat
// starts per library size, the median and the highest.
//
//   bench_cpu_preload [--profile quick|standard] [--repeat N] [--blocks N] [--lib-dir DIR]
//
// quick: 5 starts per library size, 200 blocks; standard: 20 starts.

#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "bench_common.hpp"
#include "fw/fw.hpp"
#include "fw/graph_file.hpp"
#include "fw/loader.hpp"

namespace fb = fw::bench;
namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace {

std::atomic<std::int64_t> first_arrival{0};
std::atomic<std::int64_t> par_first_ns{0}, par_second_ns{0};
std::atomic<int> par_calls{0};

void pre_src(fw::DriverContext& ctx) {
    int i = 0;
    ctx.emit("out", i++, fw::Time{1});
    while (ctx.sleep_for(std::chrono::milliseconds(10))) ctx.emit("out", i++, fw::Time{i + 1});
}
void pre_hop(const int& x, int& y) { y = x + 1; }
void pre_sink(const int&) {
    std::int64_t zero = 0;
    first_arrival.compare_exchange_strong(zero, fb::mono_ns());
}
void pre_par(fw::Context& ctx, const int& x) {
    const int k = par_calls.fetch_add(1);
    if (k > 1) return;
    std::vector<double> v(100'000);
    const std::int64_t t0 = fb::mono_ns();
    fw::parallel_for(ctx, 0, v.size(), [&](std::size_t i) { v[i] = double(i) * 0.5 + x; });
    (k == 0 ? par_first_ns : par_second_ns) = fb::mono_ns() - t0;
}

}  // namespace

FW_REGISTER_DRIVER(pre_src, OUTPUTS(("out", int)));
FW_REGISTER_ALGORITHM(pre_hop, INPUTS(("x", int, trigger, QUEUE(8, drop_oldest))), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM(pre_sink, INPUTS(("x", int, trigger, QUEUE(8, drop_oldest))));
FW_REGISTER_ALGORITHM(pre_par, INPUTS(("x", int, trigger, QUEUE(8, drop_oldest))), OPTIONS(THREADS(4)));

namespace {

// ---- The project the stages read ----

void write(const fs::path& p, const std::string& text) {
    fs::create_directories(p.parent_path());
    std::ofstream(p) << text;
}

void make_project(const fs::path& root, int blocks) {
    write(root / "package.xml", "<package format=\"3\"><name>bench_preload</name></package>\n");
    std::string g = "version: 1\nros_distro: humble\nboxes:\n  box:\n    workers: 2\n    blocks:\n";
    g += "      src: { driver: pre_src }\n      par: { algorithm: pre_par }\n";
    for (int i = 0; i < blocks - 3; ++i) g += "      h" + std::to_string(i) + ": { algorithm: pre_hop }\n";
    g += "      sink: { algorithm: pre_sink }\nedges:\n  - src.out -> [h0.x, par.x]\n";
    for (int i = 1; i < blocks - 3; ++i) g += "  - h" + std::to_string(i - 1) + ".y -> h" + std::to_string(i) + ".x\n";
    g += "  - h" + std::to_string(blocks - 4) + ".y -> sink.x\n";
    write(root / "graphs" / "flat.graph.yaml", g);

    std::string sub = "version: 1\nblocks:\n";
    for (int i = 0; i < 10; ++i) sub += "  b" + std::to_string(i) + ": { algorithm: pre_hop }\n";
    sub += "edges:\n";
    for (int i = 1; i < 10; ++i) sub += "  - b" + std::to_string(i - 1) + ".y -> b" + std::to_string(i) + ".x\n";
    sub += "ports:\n  inputs:\n    in: { to: b0.x }\n  outputs:\n    out: { from: b9.y }\n";
    write(root / "graphs" / "subgraphs" / "chain10.subgraph.yaml", sub);
    std::string p = "version: 1\nros_distro: humble\nboxes:\n  box:\n    blocks:\n      src: { driver: pre_src }\n";
    for (int i = 0; i < 20; ++i) p += "      s" + std::to_string(i) + ": { subgraph: subgraphs/chain10.subgraph.yaml }\n";
    p += "      sink: { algorithm: pre_sink }\nedges:\n  - src.out -> s0.in\n";
    for (int i = 1; i < 20; ++i) p += "  - s" + std::to_string(i - 1) + ".out -> s" + std::to_string(i) + ".in\n";
    p += "  - s19.out -> sink.x\n";
    write(root / "graphs" / "sub.graph.yaml", p);
}

// ---- One start (in a child process) ----

struct Stage {
    std::int64_t wall_ns = 0, cpu_ns = 0, minflt = 0, majflt = 0, threads = 0;
};

class Meter {
public:
    void begin() {
        t0_ = fb::mono_ns();
        r0_ = fb::probe_rusage();
        th0_ = fb::probe_memory().threads;
    }
    Stage end() const {
        const auto d = fb::probe_rusage() - r0_;
        Stage s;
        s.wall_ns = fb::mono_ns() - t0_;
        s.cpu_ns = d.user_ns + d.system_ns;
        s.minflt = d.minflt;
        s.majflt = d.majflt;
        s.threads = fb::probe_memory().threads - th0_;
        return s;
    }

private:
    std::int64_t t0_ = 0, th0_ = 0;
    fb::RusageProbe r0_;
};

// stage name -> Stage, as "name wall cpu minflt majflt threads" lines; "! why" when a stage failed
std::string one_start(const std::string& lib, const fs::path& root) {
    std::string out;
    auto put = [&](const char* name, const Stage& s) {
        out += std::string(name) + " " + std::to_string(s.wall_ns) + " " + std::to_string(s.cpu_ns) + " " +
               std::to_string(s.minflt) + " " + std::to_string(s.majflt) + " " + std::to_string(s.threads) + "\n";
    };
    Meter m;
    m.begin();
    const auto ld = fw::load_library(lib);
    put("load", m.end());
    if (!ld.ok) return "! load: " + (ld.errors.empty() ? std::string("failed") : ld.errors.front());

    m.begin();
    auto flat = fw::parse_graph_file((root / "graphs" / "flat.graph.yaml").string());
    put("parse_flat", m.end());
    if (!flat.graph) return "! parse_flat: " + (flat.errors.empty() ? std::string("failed") : flat.errors.front());
    m.begin();
    auto sub = fw::parse_graph_file((root / "graphs" / "sub.graph.yaml").string());
    put("parse_sub", m.end());
    if (!sub.graph) return "! parse_sub: " + (sub.errors.empty() ? std::string("failed") : sub.errors.front());

    fw::Container::Options o;
    o.log = [](fw::Severity, const std::string&) {};
    fw::Container box(flat.graph->spec, o);
    m.begin();
    const auto v = box.validate();
    put("validate", m.end());
    if (!v.ok()) return "! validate: " + v.errors.front();
    m.begin();
    if (box.configure() != fw::Result::ok) return "! configure failed";
    put("configure", m.end());
    m.begin();
    const std::int64_t t0 = fb::mono_ns();
    if (box.activate() != fw::Result::ok) return "! activate failed";
    while (!first_arrival.load() && fb::mono_ns() - t0 < 10'000'000'000) std::this_thread::sleep_for(50us);
    Stage ttff = m.end();
    ttff.wall_ns = first_arrival.load() ? first_arrival.load() - t0 : -1;
    put("ttff", ttff);
    while (par_calls.load() < 2 && fb::mono_ns() - t0 < 10'000'000'000) std::this_thread::sleep_for(1ms);
    Stage pf, ps;
    pf.wall_ns = par_first_ns.load();
    ps.wall_ns = par_second_ns.load();
    put("par_first", pf);
    put("par_second", ps);
    box.deactivate();
    box.shutdown();
    return out;
}

std::string run_child(const std::string& lib, const fs::path& root) {
    int fd[2];
    if (pipe(fd) != 0) return "! pipe";
    std::fflush(stdout);
    const pid_t pid = fork();
    if (pid == 0) {
        close(fd[0]);
        const std::string s = one_start(lib, root);
        for (std::size_t at = 0; at < s.size();) {
            const ssize_t n = ::write(fd[1], s.data() + at, s.size() - at);
            if (n <= 0) break;
            at += std::size_t(n);
        }
        close(fd[1]);
        _exit(0);
    }
    close(fd[1]);
    std::string got;
    char buf[4096];
    for (ssize_t n; (n = read(fd[0], buf, sizeof buf)) > 0;) got.append(buf, std::size_t(n));
    close(fd[0]);
    int status = 0;
    waitpid(pid, &status, 0);
    return got.empty() ? "! the start's process ended without a result" : got;
}

std::string self_dir(const char* argv0) {
    std::error_code ec;
    const auto exe = fs::read_symlink("/proc/self/exe", ec);
    return (ec ? fs::absolute(argv0) : exe).parent_path().string();
}

}  // namespace

int main(int argc, char** argv) {
    int repeat = 5, blocks = 200;
    std::string lib_dir = self_dir(argv[0]);
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::string a = argv[i];
        const char* v = argv[i + 1];
        if (a == "--profile") repeat = !std::strcmp(v, "standard") ? 20 : 5;
        else if (a == "--repeat") repeat = std::max(1, std::atoi(v));
        else if (a == "--blocks") blocks = std::max(10, std::atoi(v));
        else if (a == "--lib-dir") lib_dir = v;
        else {
            std::fprintf(stderr, "bench_cpu_preload: unknown option %s\n", a.c_str());
            return 2;
        }
    }
    fb::Report rep("bench_cpu_preload");
    if (!fb::release_build()) rep.note("not a Release build: numbers are not comparable");
    rep.note("files are in the page cache: a start right after boot also reads them from disk");
    const fs::path root = fs::temp_directory_path() / ("fw_bench_preload_" + std::to_string(getpid()));
    fs::remove_all(root);
    make_project(root, blocks);
    int failed = 0;
#if defined(__APPLE__)
    const char* ext = ".dylib";
#else
    const char* ext = ".so";
#endif
    for (int n : {1, 10, 50}) {
        const std::string lib = (fs::path(lib_dir) / ("libfw_bench_blocks_" + std::to_string(n) + ext)).string();
        std::map<std::string, std::vector<Stage>> stages;
        std::string error;
        for (int r = 0; r < repeat; ++r) {
            const std::string got = run_child(lib, root);
            if (got[0] == '!') {
                error = got.substr(2);
                break;
            }
            std::istringstream in(got);
            std::string name;
            Stage s;
            while (in >> name >> s.wall_ns >> s.cpu_ns >> s.minflt >> s.majflt >> s.threads) stages[name].push_back(s);
        }
        const std::string cname = "start_lib" + std::to_string(n);
        if (!error.empty()) {
            ++failed;
            std::printf("%-14s FAILED: %s\n", cname.c_str(), error.c_str());
            rep.skip_case(cname, "failed: " + error, "cpu_preload");
            continue;
        }
        fb::Json::Object m;
        m.add("library_blocks", n).add("graph_blocks", blocks).add("starts", repeat);
        std::printf("%-14s", cname.c_str());
        for (const char* st : {"load", "parse_flat", "parse_sub", "validate", "configure", "ttff", "par_first", "par_second"}) {
            auto v = stages[st];
            if (v.empty()) continue;
            auto med = [&](std::int64_t Stage::*f) {
                std::vector<std::int64_t> x;
                for (const auto& s : v) x.push_back(s.*f);
                std::sort(x.begin(), x.end());
                return x[x.size() / 2];
            };
            auto hi = [&](std::int64_t Stage::*f) {
                std::int64_t h = 0;
                for (const auto& s : v) h = std::max(h, s.*f);
                return h;
            };
            m.raw(st, fb::Json::Object()
                          .add("wall_ns_median", med(&Stage::wall_ns))
                          .add("wall_ns_max", hi(&Stage::wall_ns))
                          .add("cpu_ns_median", med(&Stage::cpu_ns))
                          .add("minflt_median", med(&Stage::minflt))
                          .add("majflt_max", hi(&Stage::majflt))
                          .add("threads_added", med(&Stage::threads))
                          .str());
            std::printf(" %s %.2fms", st, double(med(&Stage::wall_ns)) / 1e6);
        }
        std::printf("\n");
        rep.add_case(cname, m.str(), "cpu_preload");
    }
    fs::remove_all(root);
    rep.emit();
    return failed ? 1 : 0;
}
