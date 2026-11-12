#include "recording.hpp"

#include <sys/stat.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <map>
#include <mutex>
#include <random>

#include "fw/container.hpp"

namespace fw {

std::uint64_t process_run_id() {
    static const std::uint64_t id = [] {
        std::random_device rd;
        std::uint64_t v = 0;
        while (v == 0) v = (std::uint64_t{rd()} << 32) ^ rd();  // 0 is the legacy envelope layout's run
        return v;
    }();
    return id;
}

namespace internal {
namespace fs = std::filesystem;

namespace {

struct Session {
    std::mutex mu;
    std::string id, dir;
    bool reserved = false;  // this process made dir: removed at exit when it stayed empty
    ~Session() {
        if (!reserved) return;
        std::error_code ec;
        if (fs::is_empty(dir, ec) && !ec) fs::remove(dir, ec);  // only an empty folder
    }
};

Session& the_session() {
    static Session s;
    return s;
}

std::string graph_name(const std::string& graph_file) {
    if (graph_file.empty()) return "graph";
    fs::path p = fs::path(graph_file).filename();
    while (p.has_extension() && (p.extension() == ".yaml" || p.extension() == ".yml" || p.extension() == ".graph"))
        p = p.stem();
    const std::string s = p.string();
    return s.empty() ? "graph" : s;
}

bool usable_id(const std::string& s) {
    return !s.empty() && s != "." && s != ".." && s.find('/') == std::string::npos && s.find('\0') == std::string::npos;
}

// Runs a shell command; its stdout, trailing newline removed; false when it failed
bool run(const std::string& cmd, std::string& out) {
    out.clear();
    FILE* f = ::popen(cmd.c_str(), "r");
    if (!f) return false;
    char buf[512];
    std::size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
    const int st = ::pclose(f);
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    return st == 0;
}

std::string shell_quote(const std::string& s) {
    std::string r = "'";
    for (char c : s) r += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return r + "'";
}

}  // namespace

std::string session_dir(const std::string& root, const std::string& session) {
    return (fs::path(root) / "out" / "runs" / session).string();
}

std::string session(const std::string& root, const std::string& graph_file, std::string* error) {
    auto& s = the_session();
    std::lock_guard<std::mutex> lk(s.mu);
    if (!s.id.empty()) return s.id;
    if (const char* env = std::getenv("FW_SESSION"); env && *env) {
        const std::string id = env;
        if (!usable_id(id)) {
            if (error) *error = "FW_SESSION '" + id + "' is not a folder name";
            return {};
        }
        const std::string dir = session_dir(root, id);
        std::error_code ec;
        if (!fs::is_directory(dir, ec)) {  // the launch file makes it (S1-10): a wrong FW_SESSION is not guessed at
            if (error) *error = "FW_SESSION is '" + id + "' but " + dir + " does not exist (the generated launch file makes it)";
            return {};
        }
        s.id = id;
        s.dir = dir;
        return s.id;
    }
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
    localtime_r(&t, &tm);
    char stamp[32];
    std::strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", &tm);
    const std::string base = std::string(stamp) + "_" + graph_name(graph_file);
    std::error_code ec;
    fs::create_directories(fs::path(root) / "out" / "runs", ec);
    for (int n = 1; n < 1000; ++n) {
        const std::string id = n == 1 ? base : base + "-" + std::to_string(n);
        const std::string dir = session_dir(root, id);
        if (::mkdir(dir.c_str(), 0777) == 0) {  // atomic: two processes never get one name
            s.id = id;
            s.dir = dir;
            s.reserved = true;
            return s.id;
        }
        if (errno != EEXIST) {
            if (error) *error = "cannot create " + dir + ": " + std::strerror(errno);
            return {};
        }
    }
    if (error) *error = "no free session name for " + base + " under " + session_dir(root, "");
    return {};
}

std::string next_recording_name(const std::string& box) {
    static std::mutex mu;
    static std::map<std::string, int> count;
    std::lock_guard<std::mutex> lk(mu);
    char run[17];
    std::snprintf(run, sizeof run, "%016llx", static_cast<unsigned long long>(process_run_id()));
    const int n = ++count[box];
    return box + "-" + std::string(run, 8) + (n == 1 ? std::string() : "-" + std::to_string(n)) + ".mcap";
}

std::string git_commit(const std::string& root, bool* dirty) {
    if (dirty) *dirty = false;
    std::string out;
    const std::string g = "git -C " + shell_quote(root) + " ";
    if (!run(g + "rev-parse HEAD 2>/dev/null", out) || out.empty()) return {};
    const std::string commit = out;
    std::string st;
    if (run(g + "status --porcelain 2>/dev/null", st) && dirty) *dirty = !st.empty();
    return commit;
}

}  // namespace internal
}  // namespace fw
