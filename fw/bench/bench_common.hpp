#pragma once

// What every benchmark of the suite shares (plan 2026-12-03 benchmark §5 Phase 0). Header only, linked into no
// library: it measures fw from outside and adds nothing to fw's own hot paths.
//
//   LatencyHistogram   a nanosecond histogram with 1/64 relative precision (< 1.6% error), p50 ... p99.99 and max
//   probe_memory()     the process's RSS, PSS, Private_Dirty (smaps_rollup), fw's /dev/shm segments, threads, fds
//   probe_rusage()     CPU time, page faults and context switches of the process (getrusage)
//   ThreadCpu          the CPU time of every thread of this process, with its name (fw:worker-0, fw:grp-<g>, ...)
//   BurstMonitor       a sampler thread that reads ThreadCpu every few milliseconds and records a burst event when
//                      a thread used more than its threshold within one window (plan §4.3 mechanism one)
//   Json               a small JSON writer; Report collects one benchmark's results into bench_report's schema
//
// Linux reads /proc; macOS reads the Mach thread list and leaves PSS and /dev/shm out (they are reported as -1).

#include <pthread.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <mach/mach.h>
#include <mach/thread_info.h>
#endif
#if defined(__linux__)
#include <sys/syscall.h>
#endif

#include <algorithm>
#include <array>
#include <cerrno>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace fw::bench {

inline std::int64_t mono_ns() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return std::int64_t(ts.tv_sec) * 1'000'000'000 + ts.tv_nsec;
}

inline std::int64_t thread_cpu_ns() {
    timespec ts{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return std::int64_t(ts.tv_sec) * 1'000'000'000 + ts.tv_nsec;
}

// ---------------------------------------------------------------------------------------------------------------
// JSON

class Json {
public:
    static std::string quote(const std::string& s) {
        std::string o = "\"";
        for (char c : s) {
            switch (c) {
                case '"': o += "\\\""; break;
                case '\\': o += "\\\\"; break;
                case '\n': o += "\\n"; break;
                case '\t': o += "\\t"; break;
                default:
                    if (static_cast<unsigned char>(c) < 0x20) {
                        char b[8];
                        std::snprintf(b, sizeof b, "\\u%04x", c);
                        o += b;
                    } else {
                        o += c;
                    }
            }
        }
        return o + "\"";
    }
    static std::string num(double v) {
        if (!std::isfinite(v)) return "null";
        char b[48];
        std::snprintf(b, sizeof b, "%.6g", v);
        return b;
    }
    static std::string num(std::int64_t v) { return std::to_string(v); }
    static std::string num(std::uint64_t v) { return std::to_string(v); }

    // An object built key by key: obj.add("p99_ns", 1234).add("name", "x").str()
    class Object {
    public:
        Object& raw(const std::string& k, const std::string& json) {
            parts_.push_back(quote(k) + ":" + json);
            return *this;
        }
        Object& add(const std::string& k, const std::string& v) { return raw(k, quote(v)); }
        Object& add(const std::string& k, const char* v) { return raw(k, quote(v)); }
        Object& add(const std::string& k, bool v) { return raw(k, v ? "true" : "false"); }
        Object& add(const std::string& k, double v) { return raw(k, num(v)); }
        Object& add(const std::string& k, std::int64_t v) { return raw(k, num(v)); }
        Object& add(const std::string& k, std::uint64_t v) { return raw(k, num(v)); }
        Object& add(const std::string& k, int v) { return raw(k, num(std::int64_t(v))); }
        std::string str() const {
            std::string o = "{";
            for (std::size_t i = 0; i < parts_.size(); ++i) o += (i ? "," : "") + parts_[i];
            return o + "}";
        }
        bool empty() const { return parts_.empty(); }

    private:
        std::vector<std::string> parts_;
    };

    static std::string array(const std::vector<std::string>& items) {
        std::string o = "[";
        for (std::size_t i = 0; i < items.size(); ++i) o += (i ? "," : "") + items[i];
        return o + "]";
    }
};

// ---------------------------------------------------------------------------------------------------------------
// Latency

// Log-linear histogram of nanosecond values (HDR style): exact below 128 ns, then 64 linear sub-buckets per power
// of two, so a percentile is within 1/64 of the true value up to 2^63 ns, in a fixed 30 kB. Single writer.
class LatencyHistogram {
public:
    static constexpr int kSub = 7;  // 2^7 sub-buckets
    static constexpr std::size_t kSubCount = std::size_t(1) << kSub;

    void record(std::int64_t ns) {
        if (ns < 0) ns = 0;
        const auto v = static_cast<std::uint64_t>(ns);
        ++count_;
        sum_ += static_cast<double>(v);
        sum_sq_ += static_cast<double>(v) * static_cast<double>(v);
        if (count_ == 1 || ns < min_) min_ = ns;
        if (ns > max_) max_ = ns;
        ++buckets_[index(v)];
    }
    void merge(const LatencyHistogram& o) {
        if (o.count_ == 0) return;
        if (count_ == 0 || o.min_ < min_) min_ = o.min_;
        max_ = std::max(max_, o.max_);
        count_ += o.count_;
        sum_ += o.sum_;
        sum_sq_ += o.sum_sq_;
        for (std::size_t i = 0; i < buckets_.size(); ++i) buckets_[i] += o.buckets_[i];
    }
    void reset() { *this = LatencyHistogram{}; }

    std::uint64_t count() const { return count_; }
    std::int64_t min() const { return count_ ? min_ : 0; }
    std::int64_t max() const { return max_; }
    double mean() const { return count_ ? sum_ / double(count_) : 0; }
    double stddev() const {
        if (count_ < 2) return 0;
        const double m = mean();
        return std::sqrt(std::max(0.0, sum_sq_ / double(count_) - m * m));
    }
    // The value at quantile q (0..1): the upper edge of its bucket, never more than the largest value recorded
    std::int64_t percentile(double q) const {
        if (count_ == 0) return 0;
        if (q >= 1) return max_;
        const auto rank = static_cast<std::uint64_t>(std::ceil(q * double(count_)));
        std::uint64_t seen = 0;
        for (std::size_t i = 0; i < buckets_.size(); ++i) {
            seen += buckets_[i];
            if (seen >= std::max<std::uint64_t>(rank, 1))
                return std::clamp(static_cast<std::int64_t>(upper(i)), min_, max_);
        }
        return max_;
    }
    // Values above a threshold (late starts, overruns)
    std::uint64_t above(std::int64_t ns) const {
        std::uint64_t n = 0;
        for (std::size_t i = 0; i < buckets_.size(); ++i)
            if (lower(i) > static_cast<std::uint64_t>(std::max<std::int64_t>(ns, 0))) n += buckets_[i];
        return n;
    }

    // { count, min_ns, mean_ns, stddev_ns, p50_ns, p95_ns, p99_ns, p99_9_ns, p99_99_ns, max_ns }
    std::string json() const {
        return Json::Object()
            .add("count", count_)
            .add("min_ns", min())
            .add("mean_ns", mean())
            .add("stddev_ns", stddev())
            .add("p50_ns", percentile(0.50))
            .add("p95_ns", percentile(0.95))
            .add("p99_ns", percentile(0.99))
            .add("p99_9_ns", percentile(0.999))
            .add("p99_99_ns", percentile(0.9999))
            .add("max_ns", max_)
            .str();
    }
    // One line for a terminal: "p50 12.3us p99 45.6us p99.9 ... max ..."
    std::string line() const {
        auto us = [](std::int64_t ns) {
            char b[32];
            std::snprintf(b, sizeof b, "%.1fus", double(ns) / 1e3);
            return std::string(b);
        };
        return "n " + std::to_string(count_) + "  p50 " + us(percentile(0.5)) + "  p99 " + us(percentile(0.99)) +
               "  p99.9 " + us(percentile(0.999)) + "  p99.99 " + us(percentile(0.9999)) + "  max " + us(max_);
    }

private:
    // Values below 2^kSub have a bucket each; above, an octave k has kSub linear buckets
    static constexpr std::size_t kBuckets = kSubCount + (64 - kSub) * (kSubCount / 2);
    static std::size_t index(std::uint64_t v) {
        if (v < kSubCount) return static_cast<std::size_t>(v);
        const int k = 63 - __builtin_clzll(v);  // >= kSub
        const int shift = k - (kSub - 1);
        const auto sub = static_cast<std::size_t>((v >> shift) - (kSubCount / 2));  // 0 .. kSubCount/2-1
        return kSubCount + static_cast<std::size_t>(k - kSub) * (kSubCount / 2) + sub;
    }
    static std::uint64_t lower(std::size_t i) {
        if (i < kSubCount) return i;
        const std::size_t j = i - kSubCount;
        const int k = static_cast<int>(j / (kSubCount / 2)) + kSub;
        const std::uint64_t sub = j % (kSubCount / 2) + kSubCount / 2;
        return sub << (k - (kSub - 1));
    }
    static std::uint64_t upper(std::size_t i) {
        if (i < kSubCount) return i;
        const std::size_t j = i - kSubCount;
        const int k = static_cast<int>(j / (kSubCount / 2)) + kSub;
        return lower(i) + (std::uint64_t(1) << (k - (kSub - 1))) - 1;
    }

    std::array<std::uint64_t, kBuckets> buckets_{};
    std::uint64_t count_ = 0;
    double sum_ = 0, sum_sq_ = 0;
    std::int64_t min_ = 0, max_ = 0;
};

// ---------------------------------------------------------------------------------------------------------------
// Process probes

struct MemoryProbe {
    std::int64_t rss_kb = -1;
    std::int64_t pss_kb = -1;            // proportional: shared pages divided among the processes mapping them
    std::int64_t private_dirty_kb = -1;
    std::int64_t shm_fw_files = -1;      // /dev/shm/fw.* (fw's shm links and rings)
    std::int64_t shm_fw_kb = -1;
    std::int64_t threads = -1;
    std::int64_t fds = -1;

    std::string json() const {
        return Json::Object()
            .add("rss_kb", rss_kb)
            .add("pss_kb", pss_kb)
            .add("private_dirty_kb", private_dirty_kb)
            .add("shm_fw_files", shm_fw_files)
            .add("shm_fw_kb", shm_fw_kb)
            .add("threads", threads)
            .add("fds", fds)
            .str();
    }
};

// pid 0: this process
inline MemoryProbe probe_memory(int pid = 0) {
    MemoryProbe m;
    namespace fs = std::filesystem;
    std::error_code ec;
#if defined(__linux__)
    const std::string proc = "/proc/" + (pid ? std::to_string(pid) : std::string("self"));
    {
        std::ifstream f(proc + "/smaps_rollup");
        std::string key;
        std::int64_t kb = 0;
        std::string unit;
        std::string line;
        while (std::getline(f, line)) {
            std::istringstream ls(line);
            if (!(ls >> key >> kb)) continue;
            if (key == "Rss:") m.rss_kb = kb;
            else if (key == "Pss:") m.pss_kb = kb;
            else if (key == "Private_Dirty:") m.private_dirty_kb = kb;
        }
    }
    {
        std::ifstream f(proc + "/status");
        std::string line;
        while (std::getline(f, line)) {
            if (line.rfind("Threads:", 0) == 0) m.threads = std::stoll(line.substr(8));
            else if (m.rss_kb < 0 && line.rfind("VmRSS:", 0) == 0) m.rss_kb = std::stoll(line.substr(6));
        }
    }
    std::int64_t fds = 0;
    for (auto it = fs::directory_iterator(proc + "/fd", ec); !ec && it != fs::directory_iterator(); it.increment(ec)) ++fds;
    if (!ec) m.fds = fds;
    std::int64_t files = 0, bytes = 0;
    ec.clear();
    for (auto it = fs::directory_iterator("/dev/shm", ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        if (it->path().filename().string().rfind("fw.", 0) != 0) continue;
        ++files;
        struct stat st{};
        if (::stat(it->path().c_str(), &st) == 0) bytes += std::int64_t(st.st_blocks) * 512;  // allocated, not apparent
    }
    if (!ec) {
        m.shm_fw_files = files;
        m.shm_fw_kb = bytes / 1024;
    }
#elif defined(__APPLE__)
    (void)pid;
    mach_task_basic_info info{};
    mach_msg_type_number_t n = MACH_TASK_BASIC_INFO_COUNT;
    if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&info), &n) == KERN_SUCCESS)
        m.rss_kb = std::int64_t(info.resident_size / 1024);
    thread_act_array_t list = nullptr;
    mach_msg_type_number_t count = 0;
    if (task_threads(mach_task_self(), &list, &count) == KERN_SUCCESS) {
        m.threads = count;
        for (mach_msg_type_number_t i = 0; i < count; ++i) mach_port_deallocate(mach_task_self(), list[i]);
        vm_deallocate(mach_task_self(), reinterpret_cast<vm_address_t>(list), count * sizeof(thread_act_t));
    }
    std::int64_t fds = 0;
    for (auto it = fs::directory_iterator("/dev/fd", ec); !ec && it != fs::directory_iterator(); it.increment(ec)) ++fds;
    if (!ec) m.fds = fds;
#else
    (void)pid;
#endif
    return m;
}

struct RusageProbe {
    std::int64_t user_ns = 0, system_ns = 0;
    std::int64_t minflt = 0, majflt = 0;
    std::int64_t nvcsw = 0, nivcsw = 0;  // voluntary, involuntary context switches
    std::int64_t maxrss_kb = 0;

    RusageProbe operator-(const RusageProbe& o) const {
        RusageProbe d = *this;
        d.user_ns -= o.user_ns;
        d.system_ns -= o.system_ns;
        d.minflt -= o.minflt;
        d.majflt -= o.majflt;
        d.nvcsw -= o.nvcsw;
        d.nivcsw -= o.nivcsw;
        return d;
    }
    std::string json() const {
        return Json::Object()
            .add("user_ns", user_ns)
            .add("system_ns", system_ns)
            .add("minflt", minflt)
            .add("majflt", majflt)
            .add("nvcsw", nvcsw)
            .add("nivcsw", nivcsw)
            .add("maxrss_kb", maxrss_kb)
            .str();
    }
};

// RUSAGE_SELF, or RUSAGE_THREAD on Linux when thread is set (the calling thread only)
inline RusageProbe probe_rusage(bool thread = false) {
    rusage ru{};
#if defined(__linux__)
    getrusage(thread ? RUSAGE_THREAD : RUSAGE_SELF, &ru);
#else
    (void)thread;
    getrusage(RUSAGE_SELF, &ru);
#endif
    auto ns = [](const timeval& t) { return std::int64_t(t.tv_sec) * 1'000'000'000 + std::int64_t(t.tv_usec) * 1000; };
    RusageProbe r;
    r.user_ns = ns(ru.ru_utime);
    r.system_ns = ns(ru.ru_stime);
    r.minflt = ru.ru_minflt;
    r.majflt = ru.ru_majflt;
    r.nvcsw = ru.ru_nvcsw;
    r.nivcsw = ru.ru_nivcsw;
#if defined(__APPLE__)
    r.maxrss_kb = ru.ru_maxrss / 1024;  // bytes on macOS
#else
    r.maxrss_kb = ru.ru_maxrss;
#endif
    return r;
}

// ---------------------------------------------------------------------------------------------------------------
// Threads

struct ThreadSample {
    std::int64_t tid = 0;
    std::string name;
    std::int64_t cpu_ns = 0;    // run time so far
    std::int64_t wait_ns = -1;  // time runnable but waiting for a CPU (Linux schedstat), -1 unknown
    std::int64_t nivcsw = -1;   // involuntary context switches (Linux), -1 unknown
};

// Every thread of this process now, with its name and CPU time
inline std::vector<ThreadSample> sample_threads() {
    std::vector<ThreadSample> out;
#if defined(__linux__)
    namespace fs = std::filesystem;
    std::error_code ec;
    for (auto it = fs::directory_iterator("/proc/self/task", ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        ThreadSample s;
        const std::string dir = it->path().string();
        try {
            s.tid = std::stoll(it->path().filename().string());
        } catch (...) {
            continue;
        }
        {
            std::ifstream f(dir + "/comm");
            std::getline(f, s.name);
        }
        {
            std::ifstream f(dir + "/schedstat");  // run_ns wait_ns timeslices
            std::int64_t run = -1, wait = -1;
            if (f >> run >> wait) {
                s.cpu_ns = run;
                s.wait_ns = wait;
            }
        }
        {
            std::ifstream f(dir + "/status");
            std::string line;
            while (std::getline(f, line))
                if (line.rfind("nonvoluntary_ctxt_switches:", 0) == 0) s.nivcsw = std::stoll(line.substr(27));
        }
        out.push_back(std::move(s));
    }
#elif defined(__APPLE__)
    thread_act_array_t list = nullptr;
    mach_msg_type_number_t count = 0;
    if (task_threads(mach_task_self(), &list, &count) != KERN_SUCCESS) return out;
    for (mach_msg_type_number_t i = 0; i < count; ++i) {
        thread_extended_info_data_t ext{};
        mach_msg_type_number_t n = THREAD_EXTENDED_INFO_COUNT;
        if (thread_info(list[i], THREAD_EXTENDED_INFO, reinterpret_cast<thread_info_t>(&ext), &n) == KERN_SUCCESS) {
            ThreadSample s;
            s.tid = list[i];
            s.name = ext.pth_name;
            s.cpu_ns = std::int64_t(ext.pth_user_time + ext.pth_system_time);
            out.push_back(std::move(s));
        }
        mach_port_deallocate(mach_task_self(), list[i]);
    }
    vm_deallocate(mach_task_self(), reinterpret_cast<vm_address_t>(list), count * sizeof(thread_act_t));
#endif
    return out;
}

// The fw role of a thread name: "fw:worker-3" -> "fw:worker", "fw:grp-loop" -> "fw:grp-loop"; others as they are
inline std::string thread_role(const std::string& name) {
    if (name.rfind("fw:worker-", 0) == 0 || name.rfind("fw:par-", 0) == 0) return name.substr(0, name.find('-'));
    return name;
}

// A thread used more CPU in one window than its threshold allowed (plan §4.3 Burst Event Snapshot)
struct BurstEvent {
    std::int64_t t_ns = 0;        // window end, monotonic
    std::int64_t window_ns = 0;
    std::int64_t tid = 0;
    std::string thread;
    std::int64_t cpu_ns = 0;      // used in the window
    std::int64_t wait_ns = -1;    // waited for a CPU in the window
    std::int64_t nivcsw = -1;     // involuntary switches in the window
    std::int64_t minflt = 0, majflt = 0;  // of the process in the window
    std::string label;            // what the benchmark marked as happening then (mark())

    std::string json() const {
        return Json::Object()
            .add("t_ns", t_ns)
            .add("window_ns", window_ns)
            .add("tid", tid)
            .add("thread", thread)
            .add("cpu_ns", cpu_ns)
            .add("wait_ns", wait_ns)
            .add("nivcsw", nivcsw)
            .add("minflt", minflt)
            .add("majflt", majflt)
            .add("label", label)
            .str();
    }
};

// Samples every thread's CPU each window (default 5 ms) on a thread of its own ("bench:mon"); a thread whose CPU in
// one window exceeds max(abs_threshold, its mean + sigma * stddev over the windows so far) is a burst. The first
// warmup windows only learn the baseline. Per-role CPU totals are kept for the report.
class BurstMonitor {
public:
    struct Options {
        std::chrono::nanoseconds window{std::chrono::milliseconds(5)};
        std::int64_t abs_threshold_ns = 1'000'000;  // 1 ms of CPU in one window
        double sigma = 5.0;
        int warmup = 20;
        bool fw_only = true;  // only threads named fw:*
    };

    BurstMonitor() : BurstMonitor(Options{}) {}
    explicit BurstMonitor(Options o) : o_(o) {}
    ~BurstMonitor() { stop(); }

    void start() {
        stop_ = false;
        thread_ = std::thread([this] { run(); });
    }
    void stop() {
        {
            std::lock_guard<std::mutex> lk(mu_);
            stop_ = true;
        }
        cv_.notify_all();
        if (thread_.joinable()) thread_.join();
    }
    // What happens from now on, until the next mark (a burst's label)
    void mark(std::string label) {
        std::lock_guard<std::mutex> lk(mu_);
        label_ = std::move(label);
    }

    std::vector<BurstEvent> events() const {
        std::lock_guard<std::mutex> lk(mu_);
        return events_;
    }
    std::uint64_t windows() const { return windows_.load(); }
    // Window lateness of the monitor itself: how well it kept its schedule (a check of the measurement)
    LatencyHistogram lateness() const {
        std::lock_guard<std::mutex> lk(mu_);
        return lateness_;
    }

    std::string json() const {
        std::lock_guard<std::mutex> lk(mu_);
        std::vector<std::string> ev;
        for (const auto& e : events_) ev.push_back(e.json());
        Json::Object roles;
        for (const auto& [r, ns] : role_cpu_) roles.add(r, ns);
        return Json::Object()
            .add("window_ns", std::int64_t(o_.window.count()))
            .add("abs_threshold_ns", o_.abs_threshold_ns)
            .add("sigma", o_.sigma)
            .add("windows", windows_.load())
            .raw("monitor_lateness", lateness_.json())
            .raw("role_cpu_ns", roles.str())
            .raw("events", Json::array(ev))
            .str();
    }

private:
    struct Track {
        std::int64_t last_cpu = 0, last_wait = -1, last_ivcsw = -1;
        std::uint64_t n = 0;
        double mean = 0, m2 = 0;  // Welford
    };

    void run() {
#if defined(__linux__)
        pthread_setname_np(pthread_self(), "bench:mon");
#elif defined(__APPLE__)
        pthread_setname_np("bench:mon");
#endif
        const std::int64_t w = o_.window.count();
        std::int64_t next = mono_ns() + w;
        RusageProbe ru = probe_rusage();
        for (auto& s : sample_threads()) prime(s);
        for (;;) {
            {
                std::unique_lock<std::mutex> lk(mu_);
                // Sleeps to an absolute time on the monotonic clock: no drift
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(next - mono_ns());
                cv_.wait_until(lk, deadline, [&] { return stop_; });
                if (stop_) return;
            }
            const std::int64_t now = mono_ns();
            const RusageProbe ru2 = probe_rusage();
            const auto d = ru2 - ru;
            ru = ru2;
            auto samples = sample_threads();
            std::lock_guard<std::mutex> lk(mu_);
            lateness_.record(now - next);
            next += w;
            if (next < now) next = now + w;  // fell behind: skip, do not catch up in a burst of its own
            ++windows_;
            for (auto& s : samples) {
                auto it = tracks_.find(s.tid);
                if (it == tracks_.end()) {
                    prime_locked(s);
                    continue;
                }
                Track& t = it->second;
                const std::int64_t used = s.cpu_ns - t.last_cpu;
                const std::int64_t waited = (s.wait_ns >= 0 && t.last_wait >= 0) ? s.wait_ns - t.last_wait : -1;
                const std::int64_t ivcsw = (s.nivcsw >= 0 && t.last_ivcsw >= 0) ? s.nivcsw - t.last_ivcsw : -1;
                t.last_cpu = s.cpu_ns;
                t.last_wait = s.wait_ns;
                t.last_ivcsw = s.nivcsw;
                if (o_.fw_only && s.name.rfind("fw:", 0) != 0) continue;
                role_cpu_[thread_role(s.name)] += used;
                const double sd = t.n > 1 ? std::sqrt(t.m2 / double(t.n - 1)) : 0;
                const double limit = std::max(double(o_.abs_threshold_ns), t.mean + o_.sigma * sd);
                if (t.n >= std::uint64_t(o_.warmup) && double(used) > limit) {
                    BurstEvent e;
                    e.t_ns = now;
                    e.window_ns = w;
                    e.tid = s.tid;
                    e.thread = s.name;
                    e.cpu_ns = used;
                    e.wait_ns = waited;
                    e.nivcsw = ivcsw;
                    e.minflt = d.minflt;
                    e.majflt = d.majflt;
                    e.label = label_;
                    events_.push_back(std::move(e));
                    continue;  // a burst does not move the baseline
                }
                ++t.n;
                const double delta = double(used) - t.mean;
                t.mean += delta / double(t.n);
                t.m2 += delta * (double(used) - t.mean);
            }
        }
    }
    void prime(const ThreadSample& s) {
        std::lock_guard<std::mutex> lk(mu_);
        prime_locked(s);
    }
    void prime_locked(const ThreadSample& s) {
        Track t;
        t.last_cpu = s.cpu_ns;
        t.last_wait = s.wait_ns;
        t.last_ivcsw = s.nivcsw;
        tracks_[s.tid] = t;
    }

    Options o_;
    mutable std::mutex mu_;
    std::condition_variable cv_;
    bool stop_ = false;
    std::thread thread_;
    std::string label_;
    std::map<std::int64_t, Track> tracks_;
    std::map<std::string, std::int64_t> role_cpu_;
    std::vector<BurstEvent> events_;
    LatencyHistogram lateness_;
    std::atomic<std::uint64_t> windows_{0};
};

// ---------------------------------------------------------------------------------------------------------------
// Report

// Names the calling thread (as fw names its own): a benchmark's driving threads are "bench:*"
inline void name_thread(const std::string& name) {
#if defined(__linux__)
    pthread_setname_np(pthread_self(), name.substr(0, 15).c_str());
#elif defined(__APPLE__)
    pthread_setname_np(name.c_str());
#endif
}

inline bool release_build() {
#if defined(NDEBUG)
    return true;
#else
    return false;
#endif
}

// One benchmark's results, in the form run_bench.py merges into bench_report.json:
//   { "bench": <name>, "release": bool, "cases": [ { "name", "group", "metrics": {...}, "skipped": <why> } ] }
// A benchmark prints it as the last line of its output, after "BENCH_JSON " (run_bench.py reads it), or writes it
// to the file in FW_BENCH_JSON.
class Report {
public:
    explicit Report(std::string bench) : bench_(std::move(bench)) {}

    // metrics: a JSON object (Json::Object().add(...).str())
    void add_case(const std::string& name, const std::string& metrics, const std::string& group = {}) {
        Json::Object c;
        c.add("name", name);
        if (!group.empty()) c.add("group", group);
        c.raw("metrics", metrics);
        cases_.push_back(c.str());
    }
    void skip_case(const std::string& name, const std::string& why, const std::string& group = {}) {
        Json::Object c;
        c.add("name", name);
        if (!group.empty()) c.add("group", group);
        c.add("skipped", why);
        cases_.push_back(c.str());
    }
    void note(const std::string& n) { notes_.push_back(Json::quote(n)); }

    std::string json() const {
        return Json::Object()
            .add("bench", bench_)
            .add("release", release_build())
            .raw("notes", Json::array(notes_))
            .raw("cases", Json::array(cases_))
            .str();
    }
    // To FW_BENCH_JSON when set, else to stdout after "BENCH_JSON "
    void emit() const {
        const std::string j = json();
        if (const char* path = std::getenv("FW_BENCH_JSON"); path && *path) {
            std::ofstream(path) << j << "\n";
        } else {
            std::printf("BENCH_JSON %s\n", j.c_str());
        }
        std::fflush(stdout);
    }

private:
    std::string bench_;
    std::vector<std::string> cases_;
    std::vector<std::string> notes_;
};

// Spins on the calling thread for ns of CPU (not wall) time: a known burst for the calibration
inline void burn_cpu(std::int64_t ns) {
    const std::int64_t end = thread_cpu_ns() + ns;
    volatile std::uint64_t x = 0;
    while (thread_cpu_ns() < end)
        for (int i = 0; i < 1000; ++i) x = x + std::uint64_t(i);
}

// Sleeps to an absolute monotonic time (clock_nanosleep TIMER_ABSTIME on Linux): the OS baseline loop's primitive
inline void sleep_until_ns(std::int64_t t) {
#if defined(__linux__)
    timespec ts{};
    ts.tv_sec = t / 1'000'000'000;
    ts.tv_nsec = t % 1'000'000'000;
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr) == EINTR) {
    }
#else
    const std::int64_t d = t - mono_ns();
    if (d > 0) std::this_thread::sleep_for(std::chrono::nanoseconds(d));
#endif
}

}  // namespace fw::bench
