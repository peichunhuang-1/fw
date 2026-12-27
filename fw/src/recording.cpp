#include "recording.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <map>
#include <mutex>
#include <random>
#include <vector>

#include "fw/container.hpp"

namespace fw {

std::uint64_t process_run_id() {
    static const std::uint64_t id = [] {
        std::random_device rd;
        std::uint64_t v = 0;
        while (v == 0) v = (std::uint64_t{rd()} << 32) ^ rd();  // 0: none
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

// Runs a program directly via fork + execvp (no shell); captures stdout with trailing newlines removed.
bool run_exec(const std::vector<const char*>& argv, std::string& out) {
    out.clear();
    int fds[2] = {-1, -1};
#ifdef __linux__
    if (::pipe2(fds, O_CLOEXEC) != 0) return false;
#else
    if (::pipe(fds) != 0) return false;
    ::fcntl(fds[0], F_SETFD, FD_CLOEXEC);
    ::fcntl(fds[1], F_SETFD, FD_CLOEXEC);
#endif
    const pid_t pid = ::fork();
    if (pid < 0) {
        ::close(fds[0]);
        ::close(fds[1]);
        return false;
    }
    if (pid == 0) {
        ::close(fds[0]);
        ::dup2(fds[1], STDOUT_FILENO);
        ::close(fds[1]);
        const int devnull = ::open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            ::dup2(devnull, STDERR_FILENO);
            ::close(devnull);
        }
        ::execvp(argv[0], const_cast<char* const*>(argv.data()));
        ::_exit(127);
    }
    ::close(fds[1]);
    char buf[512];
    ssize_t n;
    while ((n = ::read(fds[0], buf, sizeof buf)) > 0 || (n < 0 && errno == EINTR)) {
        if (n > 0) out.append(buf, static_cast<std::size_t>(n));
    }
    ::close(fds[0]);
    int st = 0;
    while (::waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    return WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

}  // namespace

std::string session_dir(const std::string& root, const std::string& session) {
    return (fs::path(root) / "out" / "runs" / session).string();
}

std::string session(const std::string& root, const std::string& graph_file, std::string& session_id) {
    auto& s = the_session();
    std::lock_guard<std::mutex> lk(s.mu);
    if (!s.id.empty()) {
        session_id = s.id;
        return {};
    }
    if (const char* env = std::getenv("FW_SESSION"); env && *env) {
        const std::string id = env;
        if (!usable_id(id)) return "FW_SESSION '" + id + "' is not a folder name";
        const std::string dir = session_dir(root, id);
        std::error_code ec;
        if (!fs::is_directory(dir, ec))  // the launch file makes it: a wrong FW_SESSION is not guessed at
            return "FW_SESSION is '" + id + "' but " + dir + " does not exist (the generated launch file makes it)";
        s.id = id;
        s.dir = dir;
        session_id = s.id;
        return {};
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
            session_id = s.id;
            return {};
        }
        if (errno != EEXIST) return "cannot create " + dir + ": " + std::strerror(errno);
    }
    return "no free session name for " + base + " under " + session_dir(root, "");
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
    if (!run_exec({"git", "-C", root.c_str(), "rev-parse", "HEAD", nullptr}, out) || out.empty()) return {};
    const std::string commit = out;
    std::string st;
    if (run_exec({"git", "-C", root.c_str(), "status", "--porcelain", nullptr}, st) && dirty) *dirty = !st.empty();
    return commit;
}

}  // namespace internal
}  // namespace fw
