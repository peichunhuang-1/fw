// Suite 1C: connections between boxes in processes of their own on one machine:
// fw's shared memory link (profile prod), fw over DDS (profile dev), plain rclcpp pub/sub on the default RMW
// (rclcpp), plain rclcpp on Fast DDS with its built-in SHM transport (rclcpp_fastdds), and plain rclcpp on
// Cyclone DDS + Iceoryx shared memory (rclcpp_iceoryx, when iox-roudi is on PATH). Not a ctest (its numbers are
// the machine's); bench/run_bench.py runs it.
//
// The payload is a sensor_msgs/Image of the case's size, its bytes not zero (no zero pages) and its first 16 bytes
// the send time on CLOCK_MONOTONIC (the same clock in every process of the machine) and a sequence number. One-way
// latency is the receiver's clock minus that time.
//
//   size_64b_1000hz, size_4kb_200hz, size_256kb_30hz, size_6mb_30hz, size_12mb_10hz
//                      1 -> 1, per transport (shm, ros, rclcpp)
//   size_6mb_30hz_best_effort
//                      as size_6mb_30hz, over best_effort, on the DDS transports only
//   fanout4_64b_1000hz, fanout4_256kb_30hz
//                      1 -> 4 receivers, each in a process of its own
//   chain3_64b_1000hz  box a -> box b (forwards) -> box c: the latency adds up over two links (shm, ros)
//   varsize_1mb_8mb_30hz
//                      sizes alternating between 1 MB and 8 MB: the shared memory ring's growth shows in the tail
//   restart_receiver, restart_sender
//                      64 B at 1000 Hz; a third of the way in, the receiving (or sending) process is killed (SIGKILL)
//                      and started again: reconnect_ms (from the new process's start to its first message: process
//                      start, ROS init, the box's configure / activate and discovery included), the longest gap the
//                      receiver saw, and /dev/shm/fw.* left behind once every process has ended. Their window is at
//                      least 9 s, so that the new process has about 6 s to come back
//
// Every connection has the same QoS on every transport: reliable, depth 8 (rclcpp::QoS(8)); best_effort, depth 8 in
// the _best_effort case. fw's connections set it in the graph (a connection's qos override): on its own fw would take
// best_effort for a plain output into a queue, and the comparison with a reliable rclcpp node would not be like with
// like.
//
// The shared memory link takes two or three messages of /dev/shm while the receiver keeps up, and twice its queue
// length (8) when it does not: with 8 MB messages more than a container gives unless asked (Docker: --shm-size=1g). A
// smaller /dev/shm is noted in the report.
//
// Per case: latency (p50 / p95 / p99 / p99.9 / max), inter-arrival jitter (|gap - period|), messages sent in the
// window and received (the loss ratio), and throughput (MB/s received). Memory (Suite 2A): each process's PSS
// at the end of the window, and /dev/shm/fw.* (files and kB) sampled every 100 ms through the window. memory_kb is
// sum(PSS): PSS already holds each process's share of the /dev/shm segments it maps, so the shared memory ring is in
// it once (shm_kb_highest says how much of it is the ring). memory_amplification_<transport> compares each case of one
// sender and one receiver with size_64b_1000hz of the same transport: (memory_kb - its memory_kb) / the message size,
// the copies of a message the transport keeps alive. shm_files_highest against shm_files_at_end of a varying size shows
// whether the ring's old segments are released when it grows. CPU (Suite 3B): each process's CPU time over the window,
// per second and per message it sent or received (sender_cpu_us_per_msg, receiver_cpu_us_per_msg). Whether a
// transport carried the messages in shared memory or over the network (Linux): the bytes every network interface
// sent in the window (the loopback one, and the one DDS multicasts on), per message sent and as a share of the
// message size (network_bytes_per_msg, network_share). A transport meant to use shared memory that shows a share
// near 1 or more sent the messages over UDP, and the report says so in a note. Other traffic of the machine in the
// window counts too: in a container there is next to none. quick runs a subset
// (one size of each order, no restart_sender) for 3 s each; standard every case for 15 s each.
//
//   bench_crossbox [--profile quick|standard] [--seconds S] [--cases name,...]
//                  [--transports shm,ros,rclcpp,rclcpp_fastdds,rclcpp_iceoryx]
//
// The processes are this program again (--role ...), coordinated through files in a scratch folder: each receiver
// writes <dir>/<name>.seen at its first message; the parent then writes <dir>/window (start and end of the measured
// window), and later <dir>/stop; each process writes <dir>/<name>.json and exits.

#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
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
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <rclcpp/rclcpp.hpp>
#include <sensor_msgs/msg/image.hpp>

#include "bench_common.hpp"
#include "fw/fw.hpp"
#include "fw/ros/box_node.hpp"
#include "../src/memory.hpp"

extern char** environ;

namespace fb = fw::bench;
namespace fs = std::filesystem;
using namespace std::chrono_literals;
using RosImage = sensor_msgs::msg::Image;

namespace {

// ---- Settings of a process (from its arguments) ----

struct Role {
    std::string role;       // parent, send, relay, recv
    std::string name;       // its result file's name
    std::string transport;  // shm, ros, rclcpp
    std::string dir;        // scratch folder
    std::string prefix;     // box and topic names of this case
    int receivers = 1;
    int index = 0;  // recv: which receiver
    bool chain = false;
    std::size_t size = 64, size2 = 0;  // size2: alternate with it
    int rate = 1000;
    bool best_effort = false;  // the connection's QoS: reliable (the default), or best_effort; depth 8 either way
    std::int64_t spawned = 0;  // when the parent started this process (monotonic)
};
Role R;

bool exists(const std::string& p) {
    struct stat st{};
    return ::stat(p.c_str(), &st) == 0;
}

// The measured window, once the parent has written it
std::atomic<std::int64_t> win_from{0}, win_to{0};
void watch_window() {
    while (!win_from.load()) {
        std::ifstream in(R.dir + "/window");
        std::int64_t a = 0, b = 0;
        if (in >> a >> b && a && b) {
            win_to = b;
            win_from = a;
            return;
        }
        std::this_thread::sleep_for(10ms);
    }
}
bool stopped() { return exists(R.dir + "/stop"); }

// ---- The payload ----

RosImage make_payload(std::size_t size) {
    RosImage m;
    m.encoding = "mono8";
    m.height = 1;
    m.width = static_cast<std::uint32_t>(size);
    m.step = m.width;
    m.data.resize(std::max<std::size_t>(size, 16));
    for (std::size_t i = 0; i < m.data.size(); ++i) m.data[i] = static_cast<std::uint8_t>(i * 31 + 7);
    return m;
}
void stamp(RosImage& m, std::uint64_t seq) {
    const std::int64_t t = fb::mono_ns();
    std::memcpy(m.data.data(), &t, 8);
    std::memcpy(m.data.data() + 8, &seq, 8);
}
std::pair<std::int64_t, std::uint64_t> read_stamp(const RosImage& m) {
    std::int64_t t = 0;
    std::uint64_t seq = 0;
    if (m.data.size() >= 16) {
        std::memcpy(&t, m.data.data(), 8);
        std::memcpy(&seq, m.data.data() + 8, 8);
    }
    return {t, seq};
}

// ---- What a process records ----

struct Stats {
    std::mutex mu;
    fb::LatencyHistogram latency, jitter;
    std::uint64_t sent = 0, received = 0, bytes = 0;
    std::int64_t last = 0, first_any = 0, longest_gap = 0, last_any = 0;
    void arrive(const RosImage& m) {
        const std::int64_t now = fb::mono_ns();
        const auto [t, seq] = read_stamp(m);
        (void)seq;
        std::lock_guard<std::mutex> lk(mu);
        if (!first_any) {
            first_any = now;
            std::ofstream(R.dir + "/" + R.name + ".seen") << now << "\n";
        }
        if (last_any) longest_gap = std::max(longest_gap, now - last_any);
        last_any = now;
        const std::int64_t from = win_from.load(), to = win_to.load();
        if (!from || t < from || t >= to) return;
        latency.record(now - t);
        ++received;
        bytes += m.data.size();
        if (last) jitter.record(std::llabs((now - last) - 1'000'000'000 / std::max(1, R.rate)));
        last = now;
    }
};
Stats S;

// ---- fw blocks (in every process; each runs the ones of its box) ----

void xb_src(fw::DriverContext& ctx) {
    fb::name_thread("bench:src");
    RosImage a = make_payload(R.size), b = R.size2 ? make_payload(R.size2) : RosImage{};
    std::uint64_t seq = 0;
    while (ctx.sleep_period(std::chrono::nanoseconds(1'000'000'000 / std::max(1, R.rate)))) {
        ++seq;
        RosImage m = (R.size2 && (seq & 1)) ? b : a;  // the copy is made before the send time is taken
        stamp(m, seq);
        const std::int64_t t = read_stamp(m).first, from = win_from.load();
        if (from && t >= from && t < win_to.load()) {
            std::lock_guard<std::mutex> lk(S.mu);
            ++S.sent;
        }
        ctx.emit("out", std::move(m), fw::Time{t});
    }
}
void xb_fwd(const RosImage& x, RosImage& y) { y = x; }
void xb_sink(const RosImage& x) { S.arrive(x); }

}  // namespace

FW_REGISTER_DRIVER(xb_src, OUTPUTS(("out", RosImage)));
FW_REGISTER_ALGORITHM(xb_fwd, INPUTS(("x", RosImage, trigger, QUEUE(8, drop_oldest))),
                      OUTPUTS(("y", RosImage, STREAM(8))));
FW_REGISTER_ALGORITHM(xb_sink, INPUTS(("x", RosImage, trigger, QUEUE(8, drop_oldest))));

namespace {

std::string box_name(const std::string& what) { return R.prefix + what; }

// The QoS of every connection, the same as the plain rclcpp node's: depth 8, reliable unless the case says
// best_effort. Set on each connection (the graph's override), so that fw does not take its own default for a plain
// output into a queue, best_effort
fw::QosOverride case_qos() {
    return fw::QosOverride{R.best_effort ? fw::Reliability::best_effort : fw::Reliability::reliable, 8};
}
rclcpp::QoS case_rclcpp_qos() {
    rclcpp::QoS q(8);
    if (R.best_effort) q.best_effort();
    else q.reliable();
    return q;
}

// The case's graph: src in box tx, then (chain) fwd in box mid, then a sink per receiver in rx<i>
fw::GraphSpec case_graph() {
    fw::GraphSpec g;
    g.profile = R.transport == "shm" ? fw::Profile::prod : fw::Profile::dev;
    g.box(box_name("tx"));
    g.add("src", "xb_src", box_name("tx"));
    std::string from = "src.out";
    if (R.chain) {
        g.box(box_name("mid"));
        g.add("fwd", "xb_fwd", box_name("mid")).connect(from, "fwd.x", case_qos());
        from = "fwd.y";
    }
    for (int i = 0; i < R.receivers; ++i) {
        const std::string b = box_name("rx" + std::to_string(i)), s = "sink" + std::to_string(i);
        g.box(b);
        g.add(s, "xb_sink", b).connect(from, s + ".x", case_qos());
    }
    return g;
}

std::int64_t pss_at_end = -1;                 // this process's PSS when the parent said stop, before the box shut down
std::atomic<std::int64_t> cpu_window_ns{-1};  // this process's CPU time over the window

// Samples the process's CPU at the window's start and end
void watch_cpu() {
    while (!win_from.load()) std::this_thread::sleep_for(5ms);
    fb::sleep_until_ns(win_from.load());
    const auto a = fb::probe_rusage();
    fb::sleep_until_ns(win_to.load());
    const auto b = fb::probe_rusage() - a;
    cpu_window_ns = b.user_ns + b.system_ns;
}

void write_result() {
    std::lock_guard<std::mutex> lk(S.mu);
    const std::int64_t span = win_to.load() - win_from.load();
    const std::int64_t cpu = cpu_window_ns.load();
    const double msgs = double(R.role == "send" ? S.sent : S.received);
    fb::Json::Object o;
    o.add("role", R.role)
        .add("sent", S.sent)
        .add("received", S.received)
        .add("bytes", S.bytes)
        .add("mb_per_s", span > 0 ? double(S.bytes) / 1e6 / (double(span) / 1e9) : 0.0)
        .raw("latency", S.latency.json())
        .raw("jitter", S.jitter.json())
        .add("longest_gap_ns", S.longest_gap)
        .add("pss_kb", pss_at_end)
        .add("cpu_ms_per_s", cpu >= 0 && span > 0 ? double(cpu) / 1e6 / (double(span) / 1e9) : -1.0)
        .add("cpu_us_per_msg", cpu >= 0 && msgs > 0 ? double(cpu) / 1e3 / msgs : -1.0)
        .add("reconnect_ns", S.first_any && R.spawned ? S.first_any - R.spawned : std::int64_t(0));
    std::ofstream(R.dir + "/" + R.name + ".json") << o.str() << "\n";
}

// A process of the case: its box (fw) or its plain node (rclcpp*), until the parent says stop
int run_process() {
    const bool is_rclcpp = R.transport.rfind("rclcpp", 0) == 0;
    if (!is_rclcpp) fw::internal::keep_freed_memory();  // as fw_container; a plain node has glibc's way
    rclcpp::init(0, nullptr);
    std::thread window(watch_window);
    window.detach();
    std::thread cpu(watch_cpu);
    cpu.detach();
    std::string box;
    if (R.role == "send") box = box_name("tx");
    else if (R.role == "relay") box = box_name("mid");
    else box = box_name("rx" + std::to_string(R.index));
    if (is_rclcpp) {
        auto node = std::make_shared<rclcpp::Node>(box);
        const std::string topic = "/" + R.prefix + "data";
        rclcpp::Publisher<RosImage>::SharedPtr pub;
        rclcpp::Subscription<RosImage>::SharedPtr sub;
        if (R.role == "send") pub = node->create_publisher<RosImage>(topic, case_rclcpp_qos());
        else
            sub = node->create_subscription<RosImage>(topic, case_rclcpp_qos(), [](const RosImage& m) { S.arrive(m); });
        rclcpp::executors::SingleThreadedExecutor exec;
        exec.add_node(node);
        std::thread spin([&] { exec.spin(); });
        if (R.role == "send") {
            RosImage a = make_payload(R.size), b = R.size2 ? make_payload(R.size2) : RosImage{};
            const std::int64_t period = 1'000'000'000 / std::max(1, R.rate);
            std::int64_t next = fb::mono_ns() + period;
            for (std::uint64_t seq = 1; !stopped(); ++seq) {
                fb::sleep_until_ns(next);
                next += period;
                if (next < fb::mono_ns()) next = fb::mono_ns() + period;
                RosImage m = (R.size2 && (seq & 1)) ? b : a;
                stamp(m, seq);
                const std::int64_t t = read_stamp(m).first, from = win_from.load();
                if (from && t >= from && t < win_to.load()) {
                    std::lock_guard<std::mutex> lk(S.mu);
                    ++S.sent;
                }
                pub->publish(std::move(m));
            }
        } else {
            while (!stopped()) std::this_thread::sleep_for(20ms);
        }
        pss_at_end = fb::probe_memory().pss_kb;
        exec.cancel();
        spin.join();
    } else {
        auto node = std::make_shared<fw::ros::BoxNode>(case_graph(), box);
        // One executor thread, started before configure: fw counts the threads that appear in the process while the
        // box configures and after it is active against its thread budget (THREADS), so none may come later
        rclcpp::executors::SingleThreadedExecutor exec;
        exec.add_node(node->get_node_base_interface());
        std::thread spin([&] { exec.spin(); });
        std::this_thread::sleep_for(100ms);
        node->configure();
        node->activate();
        while (!stopped()) std::this_thread::sleep_for(20ms);
        pss_at_end = fb::probe_memory().pss_kb;
        node->shutdown();
        exec.cancel();
        spin.join();
    }
    write_result();
    rclcpp::shutdown();
    return 0;
}

// ---- The parent ----

struct Case {
    std::string name;
    std::size_t size = 64, size2 = 0;
    int rate = 1000;
    int receivers = 1;
    bool chain = false;
    std::string restart;  // "", receiver, sender
    bool best_effort = false;
    std::vector<std::string> transports{"shm", "ros", "rclcpp", "rclcpp_fastdds", "rclcpp_iceoryx"};
    bool quick = true;
};

std::string find_on_path(const std::string& bin) {
    const char* path = std::getenv("PATH");
    if (!path) return {};
    std::stringstream ss(path);
    for (std::string dir; std::getline(ss, dir, ':');) {
        if (dir.empty()) continue;
        const std::string full = dir + "/" + bin;
        if (::access(full.c_str(), X_OK) == 0) return full;
    }
    return {};
}

// Builds a child environment from environ with key=value overrides applied
std::vector<std::string> make_env(const std::vector<std::pair<std::string, std::string>>& overrides) {
    std::vector<std::string> env;
    for (char** p = environ; p && *p; ++p) {
        const std::string entry(*p);
        const auto eq = entry.find('=');
        const std::string key = eq == std::string::npos ? entry : entry.substr(0, eq);
        bool replaced = false;
        for (const auto& [k, v] : overrides) {
            if (key == k) {
                replaced = true;
                break;
            }
        }
        if (!replaced) env.push_back(entry);
    }
    for (const auto& [k, v] : overrides)
        if (!v.empty()) env.push_back(k + "=" + v);
    return env;
}

pid_t spawn(const char* self, const Case& c, const std::string& transport, const std::string& dir,
            const std::string& prefix, const std::string& role, const std::string& name, int index,
            const std::vector<std::pair<std::string, std::string>>& env_overrides) {
    std::vector<std::string> a = {self,
                                  "--role",
                                  role,
                                  "--name",
                                  name,
                                  "--transport",
                                  transport,
                                  "--dir",
                                  dir,
                                  "--prefix",
                                  prefix,
                                  "--receivers",
                                  std::to_string(c.receivers),
                                  "--index",
                                  std::to_string(index),
                                  "--size",
                                  std::to_string(c.size),
                                  "--size2",
                                  std::to_string(c.size2),
                                  "--rate",
                                  std::to_string(c.rate),
                                  "--chain",
                                  c.chain ? "1" : "0",
                                  "--best-effort",
                                  c.best_effort ? "1" : "0",
                                  "--spawned",
                                  std::to_string(fb::mono_ns())};
    std::vector<char*> argv;
    for (auto& s : a) argv.push_back(s.data());
    argv.push_back(nullptr);
    std::vector<std::string> env_strs = make_env(env_overrides);
    std::vector<char*> envp;
    for (auto& s : env_strs) envp.push_back(s.data());
    envp.push_back(nullptr);
    pid_t pid = 0;
    if (posix_spawn(&pid, "/proc/self/exe", nullptr, nullptr, argv.data(), envp.data()) != 0) return 0;
    return pid;
}

// Starts iox-roudi with pools large enough for multi-MB images; returns its pid or 0 on failure
pid_t start_roudi(const std::string& roudi_bin, const std::string& cfg_path) {
    {
        std::ofstream out(cfg_path);
        out << "[general]\n"
               "version = 1\n"
               "\n"
               "[[segment]]\n"
               "[[segment.mempool]]\n"
               "size = 1024\n"
               "count = 1024\n"
               "[[segment.mempool]]\n"
               "size = 16384\n"
               "count = 256\n"
               "[[segment.mempool]]\n"
               "size = 524288\n"
               "count = 128\n"
               "[[segment.mempool]]\n"
               "size = 16777216\n"
               "count = 24\n";
    }
    std::vector<std::string> a = {roudi_bin, "-c", cfg_path, "-l", "error"};
    std::vector<char*> argv;
    for (auto& s : a) argv.push_back(s.data());
    argv.push_back(nullptr);
    pid_t pid = 0;
    if (posix_spawn(&pid, roudi_bin.c_str(), nullptr, nullptr, argv.data(), environ) != 0) return 0;
    std::this_thread::sleep_for(400ms);
    return pid;
}

void stop_roudi(pid_t pid) {
    if (pid <= 0) return;
    kill(pid, SIGTERM);
    int status = 0;
    for (int k = 0; k < 100; ++k) {
        if (waitpid(pid, &status, WNOHANG) == pid) return;
        std::this_thread::sleep_for(50ms);
    }
    kill(pid, SIGKILL);
    waitpid(pid, &status, 0);
}

std::string read_file(const std::string& p) {
    std::ifstream in(p);
    std::stringstream s;
    s << in.rdbuf();
    std::string t = s.str();
    while (!t.empty() && (t.back() == '\n' || t.back() == ' ')) t.pop_back();
    return t;
}

// A number field of a result file's JSON (the files are this program's own, one object per line)
// The bytes every network interface has sent so far (Linux), -1 when unknown. Sent, not received: a multicast
// looped back to this machine's own readers is counted as sent on its interface, not as received
double network_bytes() {
    std::ifstream in("/proc/net/dev");
    double sum = -1;
    for (std::string line; std::getline(in, line);) {
        const auto colon = line.find(':');
        if (colon == std::string::npos) continue;
        std::istringstream rest(line.substr(colon + 1));
        double v[9] = {};  // received: bytes packets errs drop fifo frame compressed multicast; sent: bytes
        bool ok = true;
        for (double& x : v) ok = ok && static_cast<bool>(rest >> x);
        if (ok) sum = std::max(sum, 0.0) + v[8];
    }
    return sum;
}

double field(const std::string& json, const std::string& key) {
    const auto at = json.find("\"" + key + "\":");
    return at == std::string::npos ? 0 : std::atof(json.c_str() + at + key.size() + 3);
}

std::vector<std::string> shm_files() {
    std::vector<std::string> out;
    std::error_code ec;
    for (auto it = fs::directory_iterator("/dev/shm", ec); !ec && it != fs::directory_iterator(); it.increment(ec))
        if (it->path().filename().string().rfind("fw", 0) == 0) out.push_back(it->path().filename().string());
    std::sort(out.begin(), out.end());
    return out;
}

bool wait_for(const std::function<bool()>& pred, double seconds) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
    while (std::chrono::steady_clock::now() < end) {
        if (pred()) return true;
        std::this_thread::sleep_for(20ms);
    }
    return pred();
}

std::string latency_line;  // the last case's first receiver's latency (JSON)

std::string run_case(const char* self, const Case& c, const std::string& transport, double seconds, int serial,
                     std::string& error) {
    latency_line.clear();
    const std::string dir = (fs::temp_directory_path() /
                             ("fw_bench_xb_" + std::to_string(getpid()) + "_" + std::to_string(serial)))
                                .string();
    fs::remove_all(dir);
    fs::create_directories(dir);
    const std::string prefix = "bxb" + std::to_string(getpid()) + "n" + std::to_string(serial) + "_";
    std::vector<std::pair<std::string, std::string>> env_overrides;
    if (transport == "rclcpp_fastdds") {
        env_overrides.emplace_back("RMW_IMPLEMENTATION", "rmw_fastrtps_cpp");
        env_overrides.emplace_back("CYCLONEDDS_URI", "");
    } else if (transport == "rclcpp_iceoryx") {
        const std::string xml_path = dir + "/cyclonedds_iceoryx.xml";
        std::ofstream(xml_path) << "<CycloneDDS><Domain><SharedMemory><Enable>true</Enable>"
                                   "<LogLevel>fatal</LogLevel></SharedMemory></Domain></CycloneDDS>\n";
        env_overrides.emplace_back("RMW_IMPLEMENTATION", "rmw_cyclonedds_cpp");
        env_overrides.emplace_back("CYCLONEDDS_URI", "file://" + xml_path);
    }
    const auto shm_before = shm_files();
    std::map<std::string, pid_t> procs;  // name -> pid
    auto start = [&](const std::string& role, const std::string& name, int index) {
        procs[name] = spawn(self, c, transport, dir, prefix, role, name, index, env_overrides);
    };
    for (int i = 0; i < c.receivers; ++i) start("recv", "recv" + std::to_string(i), i);
    if (c.chain) start("relay", "relay", 0);
    start("send", "send", 0);
    auto all_seen = [&] {
        for (int i = 0; i < c.receivers; ++i)
            if (!exists(dir + "/recv" + std::to_string(i) + ".seen")) return false;
        return true;
    };
    std::string result;
    auto finish = [&] {
        std::ofstream(dir + "/stop") << "1\n";
        for (auto& [name, pid] : procs) {
            int status = 0;
            bool done = false;
            for (int k = 0; k < 300 && !done; ++k) {  // 15 s
                done = waitpid(pid, &status, WNOHANG) == pid;
                if (!done) std::this_thread::sleep_for(50ms);
            }
            if (!done) {
                kill(pid, SIGKILL);
                waitpid(pid, &status, 0);
                if (error.empty()) error = name + " did not stop";
            }
        }
    };
    if (!wait_for(all_seen, 60)) {
        error = "no message arrived within 60 s";
        finish();
        fs::remove_all(dir);
        return {};
    }
    const std::int64_t from = fb::mono_ns() + 200'000'000;
    const std::int64_t to = from + static_cast<std::int64_t>(seconds * 1e9);
    std::ofstream(dir + "/window") << from << " " << to << "\n";
    fb::sleep_until_ns(from);
    const double net_from = network_bytes();
    std::int64_t restarted_at = 0;
    if (!c.restart.empty()) {
        fb::sleep_until_ns(from + (to - from) / 3);
        const std::string victim = c.restart == "receiver" ? "recv0" : "send";
        kill(procs[victim], SIGKILL);
        int status = 0;
        waitpid(procs[victim], &status, 0);
        restarted_at = fb::mono_ns();
        const std::string again = victim + "_again";
        if (c.restart == "receiver") start("recv", again, 0);
        else start("send", again, 0);
        procs.erase(victim);
    }
    // /dev/shm through the window (fw's rings), every 100 ms
    std::int64_t shm_kb_highest = 0, shm_files_highest = 0, shm_files_end = 0;
    while (fb::mono_ns() < to) {
        const fb::MemoryProbe p = fb::probe_memory();
        shm_kb_highest = std::max(shm_kb_highest, p.shm_fw_kb);
        shm_files_highest = std::max(shm_files_highest, p.shm_fw_files);
        shm_files_end = p.shm_fw_files;
        std::this_thread::sleep_for(100ms);
    }
    const double net_to = network_bytes();
    fb::sleep_until_ns(to + 300'000'000);
    finish();
    // What the processes report
    fb::Json::Object m;
    m.add("transport", transport).add("size", std::uint64_t(c.size)).add("rate_hz", c.rate).add("seconds", seconds);
    if (c.size2) m.add("size2", std::uint64_t(c.size2));
    m.add("receivers", c.receivers).add("chain", c.chain).add("qos", c.best_effort ? "best_effort" : "reliable");
    double sent = 0, received = 0, pss_kb = 0;
    std::vector<std::string> recvs;
    for (const auto& [name, pid] : procs) {
        (void)pid;
        const std::string j = read_file(dir + "/" + name + ".json");
        if (j.empty()) {
            if (error.empty()) error = name + " wrote no result";
            continue;
        }
        pss_kb += std::max(0.0, field(j, "pss_kb"));
        if (name == "send") m.add("sender_cpu_us_per_msg", field(j, "cpu_us_per_msg"));
        if (name == "recv0") m.add("receiver_cpu_us_per_msg", field(j, "cpu_us_per_msg"));
        if (name.rfind("send", 0) == 0) {
            sent += field(j, "sent");
            m.raw(name, j);
        } else if (name.rfind("recv", 0) == 0) {
            received += field(j, "received");
            recvs.push_back(j);
        }
    }
    m.raw("receivers_results", fb::Json::array(recvs));
    m.add("pss_kb_sum", pss_kb)
        .add("shm_kb_highest", shm_kb_highest)
        .add("shm_files_highest", shm_files_highest)
        .add("shm_files_at_end", shm_files_end)
        .add("memory_kb", pss_kb);
    // The first receiver's latency, at the top (the files are this program's: latency comes right before jitter)
    if (!recvs.empty()) {
        const std::string& j = recvs.front();
        const auto a = j.find("\"latency\":") + 10, b = j.find(",\"jitter\"");
        if (a > 10 && b != std::string::npos && b > a) latency_line = j.substr(a, b - a);
        m.raw("latency", latency_line.empty() ? "{}" : latency_line);
    }
    if (net_from >= 0 && net_to >= net_from && sent > 0) {
        const double per_msg = (net_to - net_from) / sent;
        m.add("network_bytes_per_msg", per_msg).add("network_share", per_msg / double(c.size));
    }
    const double expected = sent * c.receivers;
    if (c.restart.empty()) m.add("loss_ratio", expected > 0 ? std::max(0.0, 1.0 - received / expected) : 0.0);
    if (restarted_at) {
        m.add("restarted_at_ns", restarted_at - from);
        const std::string again = read_file(dir + "/" + (c.restart == "receiver" ? "recv0_again" : "recv0") + ".json");
        if (c.restart == "receiver") m.add("reconnect_ms", field(again, "reconnect_ns") / 1e6);
        m.add("longest_gap_ms", field(again, "longest_gap_ns") / 1e6);
    }
    // /dev/shm once every process has ended
    std::vector<std::string> left;
    const auto shm_after = shm_files();
    for (const auto& f : shm_after)
        if (std::find(shm_before.begin(), shm_before.end(), f) == shm_before.end()) left.push_back(fb::Json::quote(f));
    m.raw("shm_left", fb::Json::array(left));
    fs::remove_all(dir);
    if (received == 0 && error.empty()) error = "nothing was received in the window";
    result = m.str();
    return result;
}

std::vector<std::string> split(const std::string& s) {
    std::vector<std::string> out;
    std::stringstream in(s);
    for (std::string x; std::getline(in, x, ',');)
        if (!x.empty()) out.push_back(x);
    return out;
}

int parent(const char* self, int argc, char** argv) {
    double seconds = 3;
    bool standard = false;
    std::vector<std::string> only, transports{"shm", "ros", "rclcpp", "rclcpp_fastdds", "rclcpp_iceoryx"};
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::string a = argv[i];
        const char* v = argv[i + 1];
        if (a == "--profile") {
            standard = !std::strcmp(v, "standard");
            seconds = standard ? 15 : 3;
        } else if (a == "--seconds") seconds = std::atof(v);
        else if (a == "--cases") only = split(v);
        else if (a == "--transports") transports = split(v);
        else {
            std::fprintf(stderr, "bench_crossbox: unknown option %s\n", a.c_str());
            return 2;
        }
    }
    fb::name_thread("bench:main");
    fb::Report rep("bench_crossbox");
    if (!fb::release_build()) rep.note("not a Release build: numbers are not comparable");
    constexpr std::size_t KB = 1024, MB = 1024 * 1024;
    std::vector<Case> cases;
    const std::vector<std::string> all{"shm", "ros", "rclcpp", "rclcpp_fastdds", "rclcpp_iceoryx"},
        fw_only{"shm", "ros"}, dds_only{"ros", "rclcpp", "rclcpp_fastdds", "rclcpp_iceoryx"};
    auto add = [&](const char* name, std::size_t size, std::size_t size2, int rate, int receivers, bool chain,
                   const char* restart, const std::vector<std::string>& ts, bool quick) {
        Case c;
        c.name = name;
        c.size = size;
        c.size2 = size2;
        c.rate = rate;
        c.receivers = receivers;
        c.chain = chain;
        c.restart = restart;
        c.transports = ts;
        c.quick = quick;
        cases.push_back(std::move(c));
    };
    add("size_64b_1000hz", 64, 0, 1000, 1, false, "", all, true);
    add("size_4kb_200hz", 4 * KB, 0, 200, 1, false, "", all, false);
    add("size_256kb_30hz", 256 * KB, 0, 30, 1, false, "", all, true);
    add("size_6mb_30hz", 1920 * 1080 * 3, 0, 30, 1, false, "", all, true);
    add("size_12mb_10hz", 12 * MB, 0, 10, 1, false, "", all, false);
    // The same 6 MB over best_effort (the shared memory link has no QoS of its own: left out). A message larger than a
    // UDP datagram is sent in fragments, and one fragment lost loses the whole message, with no resend
    add("size_6mb_30hz_best_effort", 1920 * 1080 * 3, 0, 30, 1, false, "", dds_only, true);
    cases.back().best_effort = true;
    add("fanout4_64b_1000hz", 64, 0, 1000, 4, false, "", all, true);
    add("fanout4_256kb_30hz", 256 * KB, 0, 30, 4, false, "", all, false);
    add("chain3_64b_1000hz", 64, 0, 1000, 1, true, "", fw_only, true);
    add("varsize_1mb_8mb_30hz", 1 * MB, 8 * MB, 30, 1, false, "", all, true);
    add("restart_receiver", 64, 0, 1000, 1, false, "receiver", fw_only, true);
    add("restart_sender", 64, 0, 1000, 1, false, "sender", fw_only, false);
    struct statvfs shm{};
    if (statvfs("/dev/shm", &shm) == 0 && double(shm.f_blocks) * double(shm.f_frsize) < 512.0 * MB)
        rep.note(
            "/dev/shm is smaller than 512 MB: the shm link cannot hold rings for multi-MB messages (Docker: "
            "--shm-size=1g)");
    int failed = 0, serial = 0;
    std::map<std::string, double> memory;  // case_transport -> memory_kb
    const bool want_iceoryx = std::find(transports.begin(), transports.end(), "rclcpp_iceoryx") != transports.end();
    const std::string roudi_bin = want_iceoryx ? find_on_path("iox-roudi") : std::string{};
    const std::string roudi_cfg =
        (fs::temp_directory_path() / ("fw_bench_roudi_" + std::to_string(getpid()) + ".toml")).string();
    pid_t roudi_pid = 0;
    if (want_iceoryx && !roudi_bin.empty()) {
        roudi_pid = start_roudi(roudi_bin, roudi_cfg);
        if (roudi_pid <= 0) rep.note("iox-roudi failed to start; skipping rclcpp_iceoryx");
    }
    for (const auto& c : cases) {
        if (only.empty() ? (!standard && !c.quick) : std::find(only.begin(), only.end(), c.name) == only.end())
            continue;
        for (const auto& t : c.transports) {
            if (std::find(transports.begin(), transports.end(), t) == transports.end()) continue;
            const std::string name = c.name + "_" + t;
            if (t == "rclcpp_iceoryx" && roudi_pid <= 0) {
                rep.skip_case(name, "iox-roudi not available", "crossbox");
                continue;
            }
            std::string error;
            const std::string m = run_case(self, c, t, c.restart.empty() ? seconds : std::max(seconds, 9.0), ++serial,
                                           error);
            if (m.empty()) {
                ++failed;
                std::printf("%-34s FAILED: %s\n", name.c_str(), error.c_str());
                rep.skip_case(name, "failed: " + error, "crossbox");
                continue;
            }
            if (!error.empty()) {
                ++failed;
                rep.note(name + ": " + error);
            }
            std::printf("%-34s p50 %.1fus p99 %.1fus max %.1fus loss %.4f%s\n", name.c_str(),
                        field(latency_line, "p50_ns") / 1e3, field(latency_line, "p99_ns") / 1e3,
                        field(latency_line, "max_ns") / 1e3, field(m, "loss_ratio"),
                        error.empty() ? "" : ("  (" + error + ")").c_str());
            std::fflush(stdout);
            // (small messages are left out: DDS's own heartbeats and discovery are then a share of them too)
            if (c.size >= 4096 && (t == "shm" || t == "rclcpp_fastdds" || t == "rclcpp_iceoryx")) {
                const auto at = m.find("\"network_share\":");
                if (at != std::string::npos && field(m.substr(at), "network_share") > 0.5)
                    rep.note(name + ": the messages went over the network (UDP), not shared memory");
            }
            rep.add_case(name, m, "crossbox");
            memory[name] = field(m.substr(m.find("\"memory_kb\":")), "memory_kb");
        }
    }
    stop_roudi(roudi_pid);
    std::error_code ec;
    fs::remove(roudi_cfg, ec);
    // Memory amplification per transport, against its 64 B case (one sender, one receiver)
    for (const auto& t : transports) {
        const auto base = memory.find("size_64b_1000hz_" + t);
        if (base == memory.end()) continue;
        fb::Json::Object a;
        for (const auto& c : cases) {
            if (c.receivers != 1 || c.chain || !c.restart.empty() || c.size <= 64) continue;
            const auto it = memory.find(c.name + "_" + t);
            if (it == memory.end()) continue;
            const double size = double(c.size2 ? std::max(c.size, c.size2) : c.size);
            a.add(c.name, (it->second - base->second) * 1024.0 / size);
        }
        if (!a.empty()) rep.add_case("memory_amplification_" + t, a.str(), "crossbox");
    }
    rep.emit();
    return failed ? 1 : 0;
}

}  // namespace

int main(int argc, char** argv) {
    // A process of a case: --role send|relay|recv and the rest; the parent otherwise
    for (int i = 1; i + 1 < argc; i += 2)
        if (!std::strcmp(argv[i], "--role")) {
            for (int k = 1; k + 1 < argc; k += 2) {
                const std::string a = argv[k], v = argv[k + 1];
                if (a == "--role") R.role = v;
                else if (a == "--name") R.name = v;
                else if (a == "--transport") R.transport = v;
                else if (a == "--dir") R.dir = v;
                else if (a == "--prefix") R.prefix = v;
                else if (a == "--receivers") R.receivers = std::stoi(v);
                else if (a == "--index") R.index = std::stoi(v);
                else if (a == "--size") R.size = std::stoull(v);
                else if (a == "--size2") R.size2 = std::stoull(v);
                else if (a == "--rate") R.rate = std::stoi(v);
                else if (a == "--chain") R.chain = v == "1";
                else if (a == "--best-effort") R.best_effort = v == "1";
                else if (a == "--spawned") R.spawned = std::stoll(v);
            }
            fb::name_thread("bench:" + R.role);
            return run_process();
        }
    return parent(argv[0], argc, argv);
}
