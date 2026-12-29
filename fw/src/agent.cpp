#include "fw/agent.hpp"
#include "threads.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <thread>

#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include "fw/config_source.hpp"
#include "fw/container.hpp"
#include "fw/data_file.hpp"
#include "fw/detail/stream_queue.hpp"
#include "json.hpp"
#include "text.hpp"

extern char** environ;

namespace fw {

namespace fs = std::filesystem;
using internal::has;
using internal::Json;
using internal::list_of;
using internal::member;
using internal::need;
using internal::need_bool;
using internal::need_num;
using internal::need_str;
using internal::num_or;
using internal::parse_json;
using internal::str_or;

std::string agent_dir() {
    const char* x = std::getenv("XDG_RUNTIME_DIR");
    std::string d = x && *x ? std::string(x) + "/fw" : "/tmp/fw-" + std::to_string(::getuid());
    ::mkdir(d.c_str(), 0700);
    return d;
}

// /tmp/fw-<uid> is a name anyone can make first: another user's folder there (or a link to one) would get our
// socket, lock and log. Only a real folder of ours is used, and only by us: a folder of ours that others may read
// (made by hand, or by an older fw with the umask's mode) is made private.
bool agent_dir_private(std::string& error) {
    const std::string d = agent_dir();
    struct stat st{};
    if (::lstat(d.c_str(), &st) != 0) {
        error = "cannot make " + d + ": " + std::strerror(errno);
        return false;
    }
    if (!S_ISDIR(st.st_mode) || st.st_uid != ::getuid()) {
        error = d +
                " is not a folder of this user (another user may have made it): fw_agent's socket is not put there."
                " Remove it, or set XDG_RUNTIME_DIR to a folder of your own";
        return false;
    }
    if ((st.st_mode & 077) != 0 && ::chmod(d.c_str(), 0700) != 0) {
        error = "cannot make " + d + " private: " + std::strerror(errno);
        return false;
    }
    return true;
}

std::string agent_socket_path() { return agent_dir() + "/agent.sock"; }

std::string json_string(const std::string& s) { return internal::json_string(s); }

namespace {

int connect_socket() {
    const std::string path = agent_socket_path();
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    if (path.size() >= sizeof a.sun_path) return -1;
    std::strncpy(a.sun_path, path.c_str(), sizeof a.sun_path - 1);
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    ::fcntl(fd, F_SETFD, FD_CLOEXEC);
#ifdef SO_NOSIGPIPE
    int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
    // Stream frames (images, point clouds) go out in fewer, larger writes (fw_agent sets its side the same)
    int sz = 1 << 20;
    ::setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &sz, sizeof sz);
    ::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &sz, sizeof sz);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

// Starts fw_agent: it detaches itself (its first process returns at once), so it is nobody's child
bool start_agent(std::string& error) {
    const char* bin = std::getenv("FW_AGENT_BIN");
    const std::string exe = bin && *bin ? bin : "fw_agent";
    const std::string log = agent_dir() + "/agent.log";
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 1, log.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW, 0600);
    posix_spawn_file_actions_adddup2(&fa, 1, 2);
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
#ifdef POSIX_SPAWN_CLOEXEC_DEFAULT
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_CLOEXEC_DEFAULT);  // only 0-2 go along (fw_agent also closes the rest)
#endif
    const char* argv[] = {exe.c_str(), "--detach", nullptr};
    pid_t pid = 0;
    const int e = posix_spawnp(&pid, exe.c_str(), &fa, &attr, const_cast<char* const*>(argv), environ);
    posix_spawnattr_destroy(&attr);
    posix_spawn_file_actions_destroy(&fa);
    if (e != 0) {
        error = "cannot start " + exe + " (" + std::strerror(e) +
                "); is fw's bin folder on the PATH (source /opt/fw/setup.bash)?";
        return false;
    }
    int st = 0;
    while (::waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    return true;
}

}  // namespace

std::unique_ptr<AgentConnection> AgentConnection::open(std::string& error, bool start) {
    if (!agent_dir_private(error)) return nullptr;
    int fd = connect_socket();
    if (fd < 0 && start) {
        if (!start_agent(error)) return nullptr;
        for (int i = 0; i < 300 && fd < 0; ++i) {  // up to 3 s for it to listen
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            fd = connect_socket();
        }
    }
    if (fd < 0) {
        if (error.empty())
            error = "fw_agent does not answer on " + agent_socket_path() + " (see " + agent_dir() + "/agent.log)";
        return nullptr;
    }
    return std::unique_ptr<AgentConnection>(new AgentConnection(fd));
}

AgentConnection::~AgentConnection() { ::close(fd_); }

bool AgentConnection::send(const std::string& line) { return send_raw(line + "\n"); }

bool AgentConnection::send_raw(const std::string& out) {
    std::size_t off = 0;
    while (off < out.size()) {
#ifdef MSG_NOSIGNAL
        const ssize_t n = ::send(fd_, out.data() + off, out.size() - off, MSG_NOSIGNAL);
#else
        const ssize_t n = ::send(fd_, out.data() + off, out.size() - off, 0);
#endif
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            __atomic_store_n(&closed_, true, __ATOMIC_RELEASE);
            return false;
        }
        off += static_cast<std::size_t>(n);
    }
    return true;
}

bool AgentConnection::receive(std::string& line, int timeout_ms) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms < 0 ? 0 : timeout_ms);
    for (;;) {
        if (const auto nl = buf_.find('\n'); nl != std::string::npos) {
            line = buf_.substr(0, nl);
            buf_.erase(0, nl + 1);
            return true;
        }
        int wait = -1;
        if (timeout_ms >= 0) {
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline -
                                                                                    std::chrono::steady_clock::now())
                                  .count();
            if (left <= 0) return false;
            wait = static_cast<int>(left);
        }
        pollfd p{fd_, POLLIN, 0};
        const int r = ::poll(&p, 1, wait);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) {
            __atomic_store_n(&closed_, true, __ATOMIC_RELEASE);
            return false;
        }
        if (r == 0) return false;  // no message in time
        char b[4096];
        const ssize_t n = ::read(fd_, b, sizeof b);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            __atomic_store_n(&closed_, true, __ATOMIC_RELEASE);
            return false;
        }
        buf_.append(b, static_cast<std::size_t>(n));
    }
}

// ---- the box side ----
namespace {

const char* state_name(LifecycleState s) {
    switch (s) {
        case LifecycleState::unconfigured: return "unconfigured";
        case LifecycleState::inactive: return "inactive";
        case LifecycleState::active: return "active";
        case LifecycleState::needs_restart: return "needs_restart";
        case LifecycleState::finalized: return "finalized";
    }
    return "";
}

// FW_LAUNCH_PID as JSON: null when this box was not started by fw launch
std::string launch_pid_json() {
    const char* e = std::getenv("FW_LAUNCH_PID");
    if (!e || !*e) return "null";
    char* end = nullptr;
    const long pid = std::strtol(e, &end, 10);
    return *end == '\0' && pid > 0 ? std::to_string(pid) : "null";
}

}  // namespace

struct AgentLink::Impl {
    std::string box;
    std::function<void(const std::string&)> reload;
    BoxControl control;
    std::string launch_pid;     // JSON; read once, before the link thread starts
    bool stats_wanted = false;  // of this connection; the link thread's
    std::chrono::steady_clock::time_point next_stats;
    std::atomic<bool> stop{false};
    std::thread thread;
    std::mutex mu;
    std::condition_variable cv;
    std::shared_ptr<AgentConnection> conn;  // guarded by mu (the destructor says goodbye on it)
    std::mutex send_mu;                     // one message at a time: the link thread and proposals both send
    long next_id = 0;                       // proposals waiting for their answer, guarded by mu
    std::map<long, std::string> answered;   // id -> why it failed, empty when it is in the pending layer
    std::set<long> awaited;                 // the ids a propose still waits for: a late answer is not kept
    // Streams: the tap thread queues, the streamer thread writes; reset with each connection
    std::mutex sq_mu;
    std::condition_variable sq_cv;
    detail::StreamQueue sq;
    bool streaming = false;           // connected: streamed messages are queued
    std::set<std::size_t> announced;  // taps whose channel line went out on this connection
    std::set<std::string> resync;     // trace streams that lost messages: a checkpoint is asked for
    std::thread streamer;
    // The streamer's state, under sq_mu: a sender wakes it only when it sleeps with nothing queued, or when it
    // gathers and a batch is full; otherwise a wake-up for each message (a thousand a second) costs more than the
    // message
    bool streamer_idle = false, streamer_gathering = false;
    std::string tappable_sent;  // what the agent was last told the box can stream (link thread)

    static const char* kind_name(Container::StreamKind k) {
        switch (k) {
            case Container::StreamKind::output: return "output";
            case Container::StreamKind::trace: return "trace";
            case Container::StreamKind::key: return "key";
            case Container::StreamKind::resource: return "resource";
        }
        return "";
    }
    static bool kind_of(const std::string& s, Container::StreamKind& k) {
        for (auto x : {Container::StreamKind::output, Container::StreamKind::trace, Container::StreamKind::key,
                       Container::StreamKind::resource})
            if (s == kind_name(x)) {
                k = x;
                return true;
            }
        return false;
    }

    // On the tap thread (Container::set_stream_sink): only queues
    void streamed(const Container::StreamItem& it) {
        std::string schema;
        bool have_schema = !control.schema;
        std::unique_lock<std::mutex> lk(sq_mu);
        // Asked again under the lock once it is read: a restart of the streams between the two clears what was
        // announced, and the channel would go out without its schema
        while (streaming && !have_schema && !announced.count(it.tap)) {
            lk.unlock();
            schema = control.schema(std::string(it.ep->schema));  // outside the lock: it reads files
            have_schema = true;
            lk.lock();
        }
        if (!streaming) return;
        if (announced.insert(it.tap).second)
            sq.push("c" + std::to_string(it.tap), false,
                    "{\"op\":\"channel\",\"tap\":" + std::to_string(it.tap) + ",\"kind\":\"" + kind_name(it.kind) +
                        "\",\"name\":" + json_string(*it.name) + ",\"trace\":" + (it.trace ? "true" : "false") +
                        ",\"block\":" + json_string(it.ep->block) + ",\"port\":" + json_string(it.ep->port) +
                        ",\"topic\":" + json_string(it.ep->topic) +
                        ",\"type\":" + json_string(std::string(it.ep->schema)) + ",\"schema\":" + json_string(schema) +
                        ",\"encoding\":\"cdr\"}\n");
        const std::string group = it.trace ? "t" + *it.name : "o" + std::to_string(it.tap);
        if (sq.push(group, it.trace,
                    detail::stream_frame(static_cast<std::uint32_t>(it.tap), it.log_time, it.data, it.size)))
            resync.insert(*it.name);
        if (streamer_idle || (streamer_gathering && sq.bytes() >= kStreamBatch)) sq_cv.notify_one();
    }

    // A new connection, or none: what was queued for the old one is gone, and so are its watchers
    void restart_streams(bool connected) {
        {
            std::lock_guard<std::mutex> lk(sq_mu);
            sq.clear();
            announced.clear();
            resync.clear();
            streaming = connected;
        }
        if (control.container) control.container->clear_streams();
        tappable_sent.clear();
    }

    static constexpr std::size_t kStreamBatch = 64 * 1024;
    // What comes within this after the first message goes in the same write: one send, and one wake-up of the agent
    // and of the viewer, for many messages. A live window is drawn every 500 ms, so this is not seen.
    static constexpr auto kStreamGather = std::chrono::milliseconds(10);

    void stream_loop() {
        for (;;) {
            std::string bytes;
            std::set<std::string> again;
            {
                std::unique_lock<std::mutex> lk(sq_mu);
                streamer_idle = true;
                sq_cv.wait(lk, [this] { return stop.load() || !sq.empty() || !resync.empty(); });
                streamer_idle = false;
                if (stop) return;
                if (resync.empty() && sq.bytes() < kStreamBatch) {
                    streamer_gathering = true;
                    sq_cv.wait_for(lk, kStreamGather, [this] { return stop.load() || sq.bytes() >= kStreamBatch; });
                    streamer_gathering = false;
                    if (stop) return;
                }
                again.swap(resync);
                sq.pop(bytes);
                // What else is queued goes in the same write, up to kStreamBatch: one send for many small frames
                std::string more;
                while (bytes.size() < kStreamBatch && sq.pop(more)) bytes += more;
            }
            for (const auto& b : again)  // without sq_mu: it takes the container's locks
                if (control.container) control.container->stream_resend(Container::StreamKind::trace, b);
            if (bytes.empty()) continue;
            std::shared_ptr<AgentConnection> c;
            {
                std::lock_guard<std::mutex> lk(mu);
                c = conn;
            }
            if (c) {
                std::lock_guard<std::mutex> lk(send_mu);
                c->send_raw(bytes);
            }
        }
    }

    std::string tappable_json() {
        std::string out = "[";
        bool first = true;
        for (const auto& t : control.container->tappables()) {
            out += std::string(first ? "" : ",") + "{\"kind\":\"" + kind_name(t.kind) +
                   "\",\"name\":" + json_string(t.name) + ",\"topic\":" + json_string(t.topic) +
                   ",\"type\":" + json_string(t.schema) +
                   (t.kind == Container::StreamKind::resource
                        ? std::string(",\"period\":") + (t.period ? "true" : "false")
                        : "") +
                   "}";
            first = false;
        }
        return out + "]";
    }

    bool send(AgentConnection& c, const std::string& line) {
        std::lock_guard<std::mutex> lk(send_mu);
        return c.send(line);
    }

    // An algorithm's proposal: sent, then waited for until fw_agent wrote it to the pending layer
    std::string propose(const std::string& root, const std::string& path, const std::vector<ProposalEntry>& entries) {
        std::string msg = "{\"op\":\"propose\",\"root\":" + json_string(root) + ",\"path\":" + json_string(path) +
                          ",\"entries\":[";
        for (std::size_t i = 0; i < entries.size(); ++i) {
            const auto& e = entries[i];
            msg += std::string(i ? "," : "") + "{\"key\":" + json_string(e.key) + ",\"value\":" + json_string(e.value) +
                   ",\"base\":" + (e.has_base ? json_string(e.base) : "null") + ",\"scope\":" + json_string(e.scope) +
                   ",\"group\":" + json_string(e.group) + ",\"persist\":" + (e.persist ? "true" : "false") +
                   ",\"apply\":" + (e.apply ? "true" : "false") + "}";
        }
        std::unique_lock<std::mutex> lk(mu);
        const long id = ++next_id;
        msg += "],\"id\":" + std::to_string(id) + "}";
        if (!cv.wait_for(lk, std::chrono::seconds(5), [this] { return conn != nullptr || stop.load(); }) || !conn)
            return "fw_agent is not connected";
        const std::shared_ptr<AgentConnection> c = conn;  // kept: the link thread drops conn when it closes
        awaited.insert(id);
        lk.unlock();
        const bool sent = send(*c, msg);
        lk.lock();
        const bool came = sent && cv.wait_for(lk, std::chrono::seconds(5),
                                              [&] { return answered.count(id) > 0 || stop.load(); });
        awaited.erase(id);
        const auto a = answered.find(id);
        std::string why = a != answered.end() ? a->second : std::string();
        if (a != answered.end()) answered.erase(a);
        if (!sent) return "the connection to fw_agent closed";
        if (!came) return "fw_agent did not answer within 5 s";
        if (a == answered.end()) return "the box is stopping";
        return why;
    }

    std::string files_json() {
        std::string out = "[";
        bool first = true;
        for (const auto& [path, root] : config_held_files()) {
            out += std::string(first ? "" : ",") + "{\"path\":" + json_string(path) + ",\"root\":" + json_string(root) +
                   ",\"overlay\":[";
            bool f2 = true;
            for (const auto& [k, v] : config_overlay(path)) {
                out += std::string(f2 ? "" : ",") + "[" + json_string(k) + "," + json_string(v) + "]";
                f2 = false;
            }
            out += "]}";
            first = false;
        }
        out += "],\"overrides\":[";  // sub-graph instances' config overrides: fw params names them
        first = true;
        for (const auto& o : config_held_overrides()) {
            out += std::string(first ? "" : ",") + "{\"instance\":" + json_string(o.instance) +
                   ",\"file\":" + json_string(o.file) + ",\"path\":" + json_string(o.path) +
                   ",\"pointer\":" + json_string(o.pointer) + "}";
            first = false;
        }
        out += "],\"data\":[";  // data files it holds: fw data restore leaves them alone
        first = true;
        for (const auto& p : data::data_held_files()) {
            out += std::string(first ? "" : ",") + json_string(p);
            first = false;
        }
        return out + "]";
    }

    // A message that cannot be read (not JSON, or a field missing or of another type: an fw_agent of another
    // version) is left out and said: an exception leaving the link thread would end the process
    void handle(AgentConnection& c, const std::string& line) {
        try {
            std::string why;
            const auto m = parse_json(line, &why);
            if (!m) throw std::runtime_error("not JSON: " + why);
            handle_message(c, *m);
        } catch (const std::exception& e) {
            std::fprintf(stderr, "fw: a message from fw_agent was not understood (%s): %.200s\n", e.what(),
                         line.c_str());
        }
    }

    // The request's id, written back as it came
    static std::string id_of(const Json& m) { return need(m, "id").dump(); }

    void handle_message(AgentConnection& c, const Json& m) {
        const std::string op = str_or(m, "op");
        if (op == "check") {
            const auto r = config_check_set(need_str(m, "path"), need_str(m, "key"), need_str(m, "value"));
            std::string errs = "[";
            for (std::size_t i = 0; i < r.errors.size(); ++i) errs += (i ? "," : "") + json_string(r.errors[i]);
            errs += "]";
            send(c, "{\"op\":\"checked\",\"id\":" + id_of(m) + ",\"held\":" + (r.held ? "true" : "false") +
                        ",\"errors\":" + errs + ",\"scope\":" + json_string(r.scope) +
                        ",\"group\":" + json_string(r.group) + ",\"persist\":" + (r.persist ? "true" : "false") +
                        ",\"base\":" + (r.has_base ? json_string(r.base) : "null") + "}");
        } else if (op == "overlay") {
            std::vector<std::pair<std::string, std::string>> entries;
            for (const auto& e : list_of(m, "entries")) {
                if (!e.is_array() || e.size() != 2 || !e[0].is_string() || !e[1].is_string())
                    throw std::runtime_error("an overlay entry is not [key, value], two strings");
                entries.emplace_back(e[0].get<std::string>(), e[1].get<std::string>());
            }
            const std::string path = need_str(m, "path");
            try {
                config_set_overlay(path, entries);
            } catch (const std::exception& e) {
                std::fprintf(stderr, "fw: a pending change of %s is not a YAML value: %s\n", path.c_str(), e.what());
                return;
            }
            reload(path);
        } else if (op == "stats_on") {
            stats_wanted = true;
            next_stats = std::chrono::steady_clock::now();
        } else if (op == "stats_off") {
            stats_wanted = false;
        } else if (op == "tap") {
            std::string why;
            const bool record = need_bool(m, "record"), publish = need_bool(m, "publish");
            if (!control.container) why = "box '" + box + "' has no control channel";
            else if (has(m, "output")) why = control.container->set_tap(need_str(m, "output"), record, publish);
            else if (has(m, "trace")) why = control.container->set_trace_tap(need_str(m, "trace"), record, publish);
            else if (has(m, "key")) why = control.container->set_key_tap(need_str(m, "key"), record, publish);
            else
                why = control.container->set_resource_tap(
                    need_str(m, "resource"), record, publish,
                    std::chrono::duration_cast<Duration>(std::chrono::duration<double>(num_or<double>(m, "period_s"))));
            send(c, "{\"op\":\"tapped\",\"id\":" + id_of(m) + ",\"error\":" + json_string(why) + "}");
        } else if (op == "stream") {  // a viewer watches it, or nobody does any more
            std::string why;
            Container::StreamKind k;
            if (!control.container) why = "box '" + box + "' has no control channel";
            else if (!kind_of(need_str(m, "kind"), k)) why = "unknown stream kind '" + need_str(m, "kind") + "'";
            else why = control.container->set_stream(k, need_str(m, "name"), need_bool(m, "on"));
            send(c, "{\"op\":\"tapped\",\"id\":" + id_of(m) + ",\"error\":" + json_string(why) + "}");
        } else if (op == "resend") {  // a new watcher, or one whose trace lost messages
            Container::StreamKind k;
            if (control.container && kind_of(need_str(m, "kind"), k))
                control.container->stream_resend(k, need_str(m, "name"));
        } else if (op == "proposed") {
            std::lock_guard<std::mutex> lk(mu);
            const long id = need_num<long>(m, "id");
            if (!awaited.count(id)) return;  // its propose gave up waiting: kept, it would stay for good
            answered[id] = need_bool(m, "ok") ? std::string() : need_str(m, "error");
            cv.notify_all();
        }
    }

    void run() {
        bool reported = false;
        while (!stop) {
            std::string error;
            auto c = AgentConnection::open(error);
            if (!c) {
                if (!reported)
                    std::fprintf(stderr, "fw: %s; online parameter changes wait for it (retrying)\n", error.c_str());
                reported = true;
                std::unique_lock<std::mutex> lk(mu);
                cv.wait_for(lk, std::chrono::seconds(1), [this] { return stop.load(); });
                continue;
            }
            if (reported) std::fprintf(stderr, "fw: connected to fw_agent\n");
            reported = false;
            std::string sent_files = files_json();
            bool ok = send(*c, "{\"op\":\"hello\",\"role\":\"box\",\"box\":" + json_string(box) + ",\"pid\":" +
                                   std::to_string(::getpid()) + ",\"graph\":" + json_string(control.graph) +
                                   ",\"sha256\":" + json_string(control.sha256) + ",\"launch_pid\":" + launch_pid +
                                   ",\"session\":" + json_string(control.session) + ",\"files\":" + sent_files + "}");
            stats_wanted = false;  // the agent says so after this hello
            {
                std::lock_guard<std::mutex> lk(mu);
                conn = std::move(c);
            }
            restart_streams(true);  // after conn: the streamer finds where to write
            cv.notify_all();        // proposals waiting for a connection
            while (ok && !stop) {
                // The files this process reads change when its boxes configure or clean up: told as they change
                if (std::string now = files_json(); now != sent_files) {
                    ok = send(*conn, "{\"op\":\"files\",\"files\":" + now + "}");
                    sent_files = std::move(now);
                }
                // What it can stream changes as its boxes configure
                if (control.container)
                    if (std::string now = tappable_json(); ok && now != tappable_sent) {
                        ok = send(*conn, "{\"op\":\"tappable\",\"items\":" + now + "}");
                        tappable_sent = std::move(now);
                    }
                if (stats_wanted && control.container && std::chrono::steady_clock::now() >= next_stats) {
                    next_stats = std::chrono::steady_clock::now() + std::chrono::seconds(1);
                    // The agent forwards this line as it is, so it says whose it is; see its fast path
                    ok = send(*conn, "{\"op\":\"stats\",\"box\":" + json_string(box) +
                                         ",\"pid\":" + std::to_string(::getpid()) +
                                         ",\"state\":" + json_string(state_name(control.container->state())) +
                                         ",\"stats\":" + stats_json(control.container->stats()) + "}");
                }
                // What the box tells above is looked at again after every message from the agent (the next round
                // starts at once) and otherwise once a second: it changes as boxes configure or clean up, files are
                // reloaded or overlays applied, and a tap period is set; a wake for each would be easy to miss one
                int wait_ms = 1000;
                if (stats_wanted &&
                    control.container) {  // with nothing to send, next_stats stays behind: receive(0) reads nothing
                    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                                          next_stats - std::chrono::steady_clock::now())
                                          .count();
                    wait_ms = static_cast<int>(std::max<long long>(0, std::min<long long>(left, wait_ms)));
                }
                std::string line;
                if (conn->receive(line, wait_ms)) handle(*conn, line);
                else if (conn->closed()) ok = false;
            }
            restart_streams(false);
            std::lock_guard<std::mutex> lk(mu);
            if (!stop) conn.reset();  // gone: start it again
        }
    }
};

AgentLink::AgentLink(std::string box, std::function<void(const std::string&)> reload, BoxControl control)
    : impl_(std::make_unique<Impl>()) {
    impl_->control = std::move(control);
    impl_->launch_pid = launch_pid_json();
    impl_->box = std::move(box);
    impl_->reload = std::move(reload);
    Impl* i = impl_.get();
    impl_->thread = std::thread([i] {
        fw::internal::set_thread_name("fw:agent");
        i->run();
    });
    impl_->streamer = std::thread([i] {
        fw::internal::set_thread_name("fw:stream");
        i->stream_loop();
    });
    if (i->control.container)
        i->control.container->set_stream_sink([i](const Container::StreamItem& it) { i->streamed(it); });
    config_set_proposer([i](const std::string& root, const std::string& path, const std::vector<ProposalEntry>& e) {
        return i->propose(root, path, e);
    });
}

AgentLink::~AgentLink() {
    config_set_proposer(nullptr);
    if (impl_->control.container) impl_->control.container->set_stream_sink(nullptr);  // waits for a running one
    {
        std::lock_guard<std::mutex> lk(impl_->mu);  // with the lock: a waiter has seen stop or is waiting
        impl_->stop = true;
    }
    impl_->cv.notify_all();
    {
        std::lock_guard<std::mutex> lk(impl_->sq_mu);
        impl_->sq_cv.notify_all();
    }
    if (impl_->streamer.joinable()) impl_->streamer.join();
    if (impl_->thread.joinable()) impl_->thread.join();
    std::lock_guard<std::mutex> lk(impl_->mu);
    if (impl_->conn) impl_->send(*impl_->conn, "{\"op\":\"bye\"}");  // a normal stop, not a crash
}

}  // namespace fw
