// What a tap costs a box and fw_agent (not a ctest: run bench_tap in a Release build). One box in this process, an
// output sent at a rate, the message serialized to a given size; CPU per second of the box (this process, less the
// watcher's own thread) and of fw_agent, with the output:
//
//   off      not tapped (the agent connected, nobody watching)
//   publish  tapped with publish: true, to a sink that keeps nothing (what ROS or the recorder costs is not in it)
//   stream   streamed to a watcher through fw_agent, as the fw viewer's live window does
//
//   bench_tap [rate_hz size_bytes]...     (default: 200 Hz × 200 B, 1000 Hz × 1 kB, 30 Hz × 1 MB (an image))
// FW_AGENT_BIN is set to the fw_agent next to this binary; the agent's socket is in a folder of its own.

#include <poll.h>
#include <sys/resource.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <libproc.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#endif

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "fw/agent.hpp"
#include "fw/fw.hpp"

using namespace std::chrono_literals;

namespace {

std::atomic<int> rate_hz{100};
std::atomic<std::size_t> msg_size{100};
std::atomic<std::uint64_t> sent{0};

void src(fw::DriverContext& ctx) {
    int i = 0;
    while (ctx.ok()) {
        // A burst every millisecond or more, so high rates are kept without a wake-up per message
        const int hz = rate_hz.load();
        const int burst = std::max(1, hz / 1000);
        for (int k = 0; k < burst; ++k) ctx.emit("out", ++i, fw::Time{std::int64_t(i) * 1000});
        sent.fetch_add(burst);
        if (!ctx.sleep_period(
                std::chrono::duration_cast<fw::Duration>(std::chrono::duration<double>(double(burst) / hz))))
            break;
    }
}
void sink(const int&) {}

}  // namespace

FW_REGISTER_DRIVER(src, OUTPUTS(("out", int)));
FW_REGISTER_ALGORITHM(sink, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))), OUTPUTS());

namespace {

// The output's .msg form: a codec that writes msg_size bytes (the cost of serializing a message of that size)
std::vector<std::uint8_t> payload(64 << 20, 7);
std::size_t to_cdr(const void*, const fw::Time*, fw::WireCodec::Place place, void* ctx) {
    return fw::place_bytes(place, ctx, payload.data(), msg_size.load());
}
std::shared_ptr<void> from_cdr(const std::uint8_t*, std::size_t, fw::Time*) { return nullptr; }
const fw::WireCodec codec{&to_cdr, &from_cdr};

struct Wired {
    Wired() {
        auto& reg = fw::Registry::instance();
        auto d = *reg.find("src");
        d.name = "src_w";
        d.outputs[0].wire = "bench_msgs/msg/Blob";
        d.outputs[0].codec = &codec;
        reg.add(d);
    }
} wired;

double self_cpu_ms() {
    rusage r{};
    getrusage(RUSAGE_SELF, &r);
    auto ms = [](const timeval& t) { return t.tv_sec * 1000.0 + t.tv_usec / 1000.0; };
    return ms(r.ru_utime) + ms(r.ru_stime);
}

double thread_cpu_ms() {
    timespec t{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
}

double pid_cpu_ms(pid_t pid) {
#if defined(__APPLE__)
    rusage_info_v2 ri{};
    if (proc_pid_rusage(pid, RUSAGE_INFO_V2, reinterpret_cast<rusage_info_t*>(&ri)) != 0) return 0;
    mach_timebase_info_data_t tb;
    mach_timebase_info(&tb);
    return double(ri.ri_user_time + ri.ri_system_time) * tb.numer / tb.denom / 1e6;
#else
    std::ifstream f("/proc/" + std::to_string(pid) + "/stat");
    std::string s((std::istreambuf_iterator<char>(f)), {});
    auto p = s.rfind(')');
    if (p == std::string::npos) return 0;
    std::istringstream in(s.substr(p + 2));
    std::string x;
    unsigned long long ut = 0, st = 0;
    for (int i = 0; i < 11; ++i) in >> x;
    in >> ut >> st;
    return double(ut + st) * 1000.0 / sysconf(_SC_CLK_TCK);
#endif
}

pid_t agent_pid() {
    std::ifstream f(fw::agent_dir() + "/agent.log");
    std::string line, last;
    while (std::getline(f, line))
        if (line.find("listens on") != std::string::npos) last = line;
    const auto p = last.find("(pid ");
    return p == std::string::npos ? 0 : static_cast<pid_t>(std::atol(last.c_str() + p + 5));
}

// The fw viewer's side: subscribes, watches src.out, reads everything and drops it
struct Watcher {
    std::atomic<bool> stop{false};
    std::atomic<std::uint64_t> bytes{0};
    std::atomic<double> cpu{0};
    std::thread t;
    void start(bool watch) {
        t = std::thread([this, watch] {
            std::string err;
            auto c = fw::AgentConnection::open(err, false);
            if (!c) {
                std::fprintf(stderr, "watcher: %s\n", err.c_str());
                return;
            }
            c->send("{\"op\":\"subscribe\"}");
            if (watch)
                c->send("{\"op\":\"stream\",\"pid\":" + std::to_string(::getpid()) +
                        ",\"kind\":\"output\",\"name\":\"src.out\",\"on\":true}");
            std::vector<char> b(1 << 16);
            const double t0 = thread_cpu_ms();
            while (!stop) {
                pollfd p{c->fd(), POLLIN, 0};
                if (::poll(&p, 1, 50) <= 0) continue;
                const ssize_t n = ::read(c->fd(), b.data(), b.size());
                if (n <= 0) break;
                bytes += static_cast<std::uint64_t>(n);
                cpu = thread_cpu_ms() - t0;
            }
        });
    }
    void end() {
        stop = true;
        if (t.joinable()) t.join();
    }
};

void run(int hz, std::size_t size) {
    rate_hz = hz;
    msg_size = size;
    std::printf("\n%d Hz × %zu B (%.1f MB/s)\n", hz, size, hz * double(size) / 1e6);
    for (const char* mode : {"off", "publish", "stream"}) {
        fw::GraphSpec g;
        g.add("src", "src_w").add("snk", "sink").connect("src.out", "snk.x");
        if (std::strcmp(mode, "publish") == 0) g.tap("src.out", false, true);
        fw::Container::Options o;
        o.log = [](fw::Severity, const std::string&) {};
        o.tap_sink = [](std::size_t, const fw::TapEndpoint&, const fw::AnyMsg&, const std::uint8_t*, std::size_t) {};
        fw::Container c(g, o);
        if (c.configure() != fw::Result::ok) {
            std::fprintf(stderr, "configure failed\n");
            std::exit(1);
        }
        fw::AgentLink link("bench", [](const std::string&) {}, fw::BoxControl{"/bench.graph.yaml", "", &c, {}, ""});
        std::this_thread::sleep_for(500ms);  // connected, tappable told
        Watcher w;
        w.start(std::strcmp(mode, "stream") == 0);
        c.activate();
        std::this_thread::sleep_for(1s);
        const pid_t apid = agent_pid();
        const double a0 = pid_cpu_ms(apid), s0 = self_cpu_ms(), w0 = w.cpu.load();
        const std::uint64_t n0 = sent.load(), b0 = w.bytes.load();
        const int seconds = 4;
        std::this_thread::sleep_for(std::chrono::seconds(seconds));
        const double a1 = pid_cpu_ms(apid), s1 = self_cpu_ms(), w1 = w.cpu.load();
        const std::uint64_t n1 = sent.load(), b1 = w.bytes.load();
        c.deactivate();
        w.end();
        c.cleanup();
        const double box = (s1 - s0 - (w1 - w0)) / seconds, agent = (a1 - a0) / seconds;
        std::printf(
            "  %-7s box %7.1f ms/s (%5.1f %%)   agent %7.1f ms/s (%5.1f %%)   sent %6.0f /s   watcher got %7.2f MB/s\n",
            mode, box, box / 10, agent, agent / 10, double(n1 - n0) / seconds, double(b1 - b0) / 1e6 / seconds);
        std::fflush(stdout);
    }
}

}  // namespace

int main(int argc, char** argv) {
    namespace fs = std::filesystem;
    const fs::path self = fs::canonical(fs::path(argv[0])).parent_path();
    const fs::path run_dir = fs::temp_directory_path() / ("fw-bench-tap-" + std::to_string(::getpid()));
    fs::create_directories(run_dir);
    ::setenv("XDG_RUNTIME_DIR", run_dir.c_str(), 1);
    ::setenv("FW_AGENT_BIN", (self / "fw_agent").c_str(), 1);
    std::vector<std::pair<int, std::size_t>> cases;
    for (int i = 1; i + 1 < argc; i += 2)
        cases.emplace_back(std::atoi(argv[i]), std::strtoull(argv[i + 1], nullptr, 10));
    if (cases.empty()) cases = {{200, 200}, {1000, 1000}, {30, 1 << 20}};
    for (auto [hz, size] : cases) run(hz, size);
    return 0;
}
