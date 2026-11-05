// fw_agent (§4.11, M4 S3): one per machine and user. The only writer of parameter files and the pending layer
// (§4.8). Boxes (fw_container) keep a connection while they run; fw params sends requests.
//
//   fw_agent [--detach] [--idle <seconds>]
//
// --detach: the first process returns at once, the agent runs on in its own session (nobody's child). It ends when
// it has had no connection and nothing to do for --idle seconds (default 60, or FW_AGENT_IDLE): a new connection
// stops the count. It closes its socket and lock before it exits, so one that cannot connect then starts a new one.
// A box whose connection closes without "bye" ended abnormally (a crash); M4 S8 restarts it.
//
// Messages, one JSON object per line. From a box: hello {box, pid, files: [{path, root, overlay: [[key, value]]}]},
// files {files}, checked {id, held, errors, scope, group, persist, base}, bye. To a box: check {id, path, key,
// value}, overlay {path, entries}. Requests (fw params): set {root, path, key, value}, diff / commit / discard {root,
// file, scope, group}; each gets one reply {ok, ...}.

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <yaml-cpp/yaml.h>

#include "fw/agent.hpp"
#include "fw/data_file.hpp"
#include "fw/pending.hpp"

namespace {

namespace fs = std::filesystem;
using fw::json_string;

void log(const std::string& m) {
    const std::time_t t = std::time(nullptr);
    char b[32];
    std::strftime(b, sizeof b, "%Y-%m-%d %H:%M:%S", std::localtime(&t));
    std::fprintf(stderr, "[%s] %s\n", b, m.c_str());
    std::fflush(stderr);
}

std::string canon(const std::string& p) {
    std::error_code ec;
    const auto c = fs::weakly_canonical(fs::path(p), ec);
    return ec ? fs::path(p).lexically_normal().string() : c.string();
}

struct Client {
    int fd = -1;
    std::string buf;
    std::string role;  // "box" after its hello; otherwise a request
    std::string box;
    long pid = 0;
    bool bye = false;
    std::map<std::string, std::string> roots;                           // canonical file -> project root
    std::map<std::string, std::map<std::string, std::string>> applied;  // canonical file -> key -> value it applied
    std::map<std::string, std::string> path_as_sent;                    // canonical file -> the box's own spelling
    std::set<std::string> data;                                         // data files it holds (§4.4), canonical
};

class Agent {
public:
    explicit Agent(int listen_fd, double idle_s) : listen_(listen_fd), idle_s_(idle_s) {}

    void run() {
        auto idle_since = std::chrono::steady_clock::now();
        for (;;) {
            std::vector<pollfd> fds{{listen_, POLLIN, 0}};
            for (const auto& c : clients_) fds.push_back({c->fd, POLLIN, 0});
            const int r = ::poll(fds.data(), fds.size(), 1000);
            if (r < 0 && errno != EINTR) break;
            if (r > 0 && (fds[0].revents & POLLIN)) accept_one();
            for (std::size_t i = 1; i < fds.size(); ++i)
                if (fds[i].revents) read_from(fds[i].fd);
            drop_closed();
            // Ends after idle_s with no connection and nothing to do; a connection stops the count
            if (!clients_.empty()) {
                idle_since = std::chrono::steady_clock::now();
            } else if (std::chrono::duration<double>(std::chrono::steady_clock::now() - idle_since).count() >= idle_s_) {
                log("no connection for " + std::to_string(static_cast<int>(idle_s_)) + " s and nothing to do: exiting");
                return;
            }
        }
    }

private:
    void accept_one() {
        const int fd = ::accept(listen_, nullptr, nullptr);
        if (fd < 0) return;
        ::fcntl(fd, F_SETFD, FD_CLOEXEC);
        auto c = std::make_unique<Client>();
        c->fd = fd;
        clients_.push_back(std::move(c));
    }

    Client* find(int fd) {
        for (auto& c : clients_)
            if (c->fd == fd) return c.get();
        return nullptr;
    }

    void read_from(int fd) {
        Client* c = find(fd);
        if (!c) return;
        char b[8192];
        const ssize_t n = ::read(fd, b, sizeof b);
        if (n <= 0) {
            close_client(*c);
            return;
        }
        c->buf.append(b, static_cast<std::size_t>(n));
        for (std::size_t nl; c->fd >= 0 && (nl = c->buf.find('\n')) != std::string::npos;) {
            const std::string line = c->buf.substr(0, nl);
            c->buf.erase(0, nl + 1);
            handle(*c, line);
        }
    }

    void close_client(Client& c) {
        if (c.fd < 0) return;
        if (c.role == "box" && !c.bye)
            log("box '" + c.box + "' (pid " + std::to_string(c.pid) + ") ended without saying so: it crashed or was killed");
        else if (c.role == "box")
            log("box '" + c.box + "' (pid " + std::to_string(c.pid) + ") stopped");
        ::close(c.fd);
        c.fd = -1;
    }

    void drop_closed() {
        clients_.erase(std::remove_if(clients_.begin(), clients_.end(), [](const auto& c) { return c->fd < 0; }), clients_.end());
    }

    static bool send(Client& c, const std::string& line) {
        const std::string out = line + "\n";
        std::size_t off = 0;
        while (off < out.size()) {
#ifdef MSG_NOSIGNAL
            const ssize_t n = ::send(c.fd, out.data() + off, out.size() - off, MSG_NOSIGNAL);
#else
            const ssize_t n = ::send(c.fd, out.data() + off, out.size() - off, 0);
#endif
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return false;
            off += static_cast<std::size_t>(n);
        }
        return true;
    }

    // A box's files (and what it already applied: an agent started again learns it here)
    static void take_data(Client& c, const YAML::Node& data) {
        c.data.clear();
        for (const auto& p : data) c.data.insert(canon(p.as<std::string>()));
    }

    // fw data restore (§4.4): only while no box holds the file (a running box's file belongs to its plugin)
    void data_restore(Client& c, const YAML::Node& m) {
        std::string path = m["path"].as<std::string>();
        std::string key = canon(path);
        if (key.size() > 1 && key.back() == '/') key.pop_back();
        for (const auto& o : clients_)
            if (o->role == "box" && o->fd >= 0 && o->data.count(key)) {
                send(c, "{\"ok\":false,\"error\":" + json_string("box '" + o->box + "' (pid " + std::to_string(o->pid) +
                                                                  ") uses " + key + "; stop it first") + "}");
                return;
            }
        std::string note;
        const std::string why = fw::data::restore_backup(path, m["backup"].as<std::size_t>(), note);
        if (!why.empty()) {
            send(c, "{\"ok\":false,\"error\":" + json_string(why) + "}");
            return;
        }
        log("fw data restore " + key + ": " + note);
        send(c, "{\"ok\":true,\"note\":" + json_string(note) + "}");
    }

    static void take_files(Client& c, const YAML::Node& files) {
        c.roots.clear();
        for (const auto& f : files) {
            const std::string path = f["path"].as<std::string>(), key = canon(path);
            c.roots[key] = f["root"].as<std::string>();
            c.path_as_sent[key] = path;
            if (f["overlay"])
                for (const auto& e : f["overlay"]) c.applied[key][e[0].as<std::string>()] = e[1].as<std::string>();
        }
    }

    void send_overlay(Client& box, const std::string& file) {
        std::string entries = "[";
        bool first = true;
        for (const auto& [k, v] : box.applied[file]) {
            entries += std::string(first ? "" : ",") + "[" + json_string(k) + "," + json_string(v) + "]";
            first = false;
        }
        entries += "]";
        if (box.applied[file].empty()) box.applied.erase(file);
        send(box, "{\"op\":\"overlay\",\"path\":" + json_string(box.path_as_sent[file]) + ",\"entries\":" + entries + "}");
    }

    // Waits for a box's answer to a check (other messages from it are handled meanwhile)
    bool await_checked(Client& box, long id, YAML::Node& out) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (box.fd >= 0) {
            for (std::size_t nl; (nl = box.buf.find('\n')) != std::string::npos;) {
                const std::string line = box.buf.substr(0, nl);
                box.buf.erase(0, nl + 1);
                YAML::Node m;
                try {
                    m = YAML::Load(line);
                } catch (const std::exception&) {
                    continue;
                }
                if (m["op"] && m["op"].as<std::string>() == "checked" && m["id"].as<long>() == id) {
                    out = m;
                    return true;
                }
                handle(box, line);
            }
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
            if (left <= 0) return false;
            pollfd p{box.fd, POLLIN, 0};
            if (::poll(&p, 1, static_cast<int>(left)) <= 0) return false;
            char b[8192];
            const ssize_t n = ::read(box.fd, b, sizeof b);
            if (n <= 0) {
                close_client(box);
                return false;
            }
            box.buf.append(b, static_cast<std::size_t>(n));
        }
        return false;
    }

    static std::string file_under_config(const std::string& root, const std::string& path) {
        const auto rel = fs::path(canon(path)).lexically_relative(fs::path(canon(root)) / "config");
        return rel.generic_string();
    }

    static fw::PendingFilter filter_of(const YAML::Node& m) {
        fw::PendingFilter f;
        if (m["file"]) f.file = m["file"].as<std::string>();
        if (m["scope"]) f.scope = m["scope"].as<std::string>();
        if (m["group"]) f.group = m["group"].as<std::string>();
        return f;
    }

    static std::string line_json(const fw::PendingLine& l) {
        return "{\"file\":" + json_string(l.file) + ",\"key\":" + json_string(l.entry.key) + ",\"value\":" + json_string(l.entry.value) +
               ",\"now\":" + (l.now ? json_string(*l.now) : "null") + ",\"scope\":" + json_string(l.entry.scope) +
               ",\"group\":" + json_string(l.entry.group) + ",\"persist\":" + (l.entry.persist ? "true" : "false") +
               ",\"applied\":" + (l.entry.applied ? "true" : "false") +
               ",\"conflict\":" + (l.conflict ? "true" : "false") + "}";
    }
    static std::string strings_json(const std::vector<std::string>& v) {
        std::string s = "[";
        for (std::size_t i = 0; i < v.size(); ++i) s += (i ? "," : "") + json_string(v[i]);
        return s + "]";
    }

    // Entries left the pending layer (committed or discarded): the boxes that applied them drop them
    void unapply(const std::string& root, const std::vector<fw::PendingLine>& gone) {
        for (auto& c : clients_) {
            if (c->role != "box" || c->fd < 0) continue;
            std::set<std::string> touched;
            for (const auto& l : gone) {
                const std::string file = canon((fs::path(root) / "config" / l.file).string());
                auto it = c->applied.find(file);
                if (it != c->applied.end() && it->second.erase(l.entry.key)) touched.insert(file);
            }
            for (const auto& f : touched) send_overlay(*c, f);
        }
    }

    void handle(Client& c, const std::string& line) {
        YAML::Node m;
        try {
            m = YAML::Load(line);
        } catch (const std::exception& e) {
            send(c, "{\"ok\":false,\"error\":" + json_string(std::string("not JSON: ") + e.what()) + "}");
            return;
        }
        const std::string op = m["op"] ? m["op"].as<std::string>() : "";
        try {
            if (op == "hello") {
                c.role = m["role"] ? m["role"].as<std::string>() : "";
                c.box = m["box"] ? m["box"].as<std::string>() : "";
                c.pid = m["pid"] ? m["pid"].as<long>() : 0;
                if (m["files"]) take_files(c, m["files"]);
                if (m["data"]) take_data(c, m["data"]);
                if (c.role == "box") log("box '" + c.box + "' (pid " + std::to_string(c.pid) + ") connected");
            } else if (op == "files") {
                take_files(c, m["files"]);
                if (m["data"]) take_data(c, m["data"]);
            } else if (op == "data_backups") {
                std::string list = "[";
                for (const auto& b : fw::data::list_backups(m["path"].as<std::string>()))
                    list += std::string(list.size() > 1 ? "," : "") + "{\"name\":" + json_string(b.name) +
                            ",\"clean\":" + (b.clean ? "true" : "false") + "}";
                send(c, "{\"ok\":true,\"backups\":" + list + "]}");
            } else if (op == "data_restore") {
                data_restore(c, m);
            } else if (op == "bye") {
                c.bye = true;
            } else if (op == "set") {
                set(c, m);
            } else if (op == "propose") {
                propose(c, m);
            } else if (op == "diff") {
                std::string lines = "[";
                bool first = true;
                for (const auto& l : fw::diff_pending(m["root"].as<std::string>(), filter_of(m))) {
                    lines += std::string(first ? "" : ",") + line_json(l);
                    first = false;
                }
                send(c, "{\"ok\":true,\"lines\":" + lines + "]}");
            } else if (op == "commit") {
                const std::string root = m["root"].as<std::string>();
                const auto r = fw::commit_pending(root, filter_of(m));
                unapply(root, r.written);  // the file has these values now: nothing changes in the boxes
                std::string written = "[";
                for (std::size_t i = 0; i < r.written.size(); ++i) written += (i ? "," : "") + line_json(r.written[i]);
                send(c, "{\"ok\":" + std::string(r.refused.empty() ? "true" : "false") + ",\"written\":" + written +
                            "],\"refused\":" + strings_json(r.refused) + ",\"notes\":" + strings_json(r.notes) + "}");
            } else if (op == "discard") {
                const std::string root = m["root"].as<std::string>();
                const auto gone = fw::discard_pending(root, filter_of(m));
                unapply(root, gone);  // back to the file's values
                std::string lines = "[";
                for (std::size_t i = 0; i < gone.size(); ++i) lines += (i ? "," : "") + line_json(gone[i]);
                send(c, "{\"ok\":true,\"lines\":" + lines + "]}");
            } else if (op == "checked") {
                // a late answer: its request already gave up
            } else {
                send(c, "{\"ok\":false,\"error\":" + json_string("unknown request '" + op + "'") + "}");
            }
        } catch (const std::exception& e) {
            send(c, "{\"ok\":false,\"error\":" + json_string(e.what()) + "}");
        }
    }

    // An algorithm's proposal (§4.8), from a box: its keys go to the pending layer; those that apply now (APPLY(immediate),
    // PERSIST(never)) reach every box reading the file, the others take effect once committed
    void propose(Client& c, const YAML::Node& m) {
        const std::string id = m["id"].as<std::string>();
        try {
            const std::string root = m["root"].as<std::string>(), path = m["path"].as<std::string>();
            const std::string file = canon(path), rel = file_under_config(root, path);
            auto entries = fw::read_pending(root, rel);
            std::vector<std::pair<std::string, std::string>> now;  // applied: key -> value
            for (const auto& x : m["entries"]) {
                fw::PendingEntry e;
                e.key = x["key"].as<std::string>();
                e.value = x["value"].as<std::string>();
                if (x["base"] && !x["base"].IsNull()) e.base = x["base"].as<std::string>();
                e.scope = x["scope"].as<std::string>();
                e.group = x["group"].as<std::string>();
                e.persist = x["persist"].as<bool>();
                e.applied = x["apply"].as<bool>();
                auto it = std::find_if(entries.begin(), entries.end(), [&](const auto& p) { return p.key == e.key; });
                if (it != entries.end()) {  // a key keeps the base it was first made against; the latest value wins
                    e.base = it->base;
                    e.applied = e.applied || it->applied;  // set by hand meanwhile: it stays in effect
                    *it = e;
                } else {
                    entries.push_back(e);
                }
                if (e.applied) now.emplace_back(e.key, e.value);
            }
            fw::write_pending(root, rel, entries);
            log("box '" + c.box + "' proposed " + std::to_string(m["entries"].size()) + " value(s) of " + path);
            if (!now.empty())
                for (auto& b : clients_)
                    if (b->role == "box" && b->fd >= 0 && b->roots.count(file)) {
                        for (const auto& [k, v] : now) b->applied[file][k] = v;
                        send_overlay(*b, file);
                    }
            send(c, "{\"op\":\"proposed\",\"id\":" + id + ",\"ok\":true}");
        } catch (const std::exception& e) {
            send(c, "{\"op\":\"proposed\",\"id\":" + id + ",\"ok\":false,\"error\":" + json_string(e.what()) + "}");
        }
    }

    // fw params set: the boxes reading the key check it with their own structures; all accept -> pending, applied
    void set(Client& c, const YAML::Node& m) {
        const std::string root = m["root"].as<std::string>(), path = m["path"].as<std::string>();
        const std::string key = m["key"].as<std::string>(), value = m["value"].as<std::string>();
        const std::string file = canon(path);
        std::vector<Client*> holders;
        for (auto& b : clients_)
            if (b->role == "box" && b->fd >= 0 && b->roots.count(file)) holders.push_back(b.get());
        if (holders.empty()) {
            send(c, "{\"ok\":false,\"error\":" + json_string("no running box reads " + path + "; edit the file") + "}");
            return;
        }
        std::vector<std::string> errors;
        YAML::Node first;
        bool held = false;
        for (Client* b : holders) {
            const long id = ++next_id_;
            send(*b, "{\"op\":\"check\",\"id\":" + std::to_string(id) + ",\"path\":" + json_string(b->path_as_sent[file]) +
                         ",\"key\":" + json_string(key) + ",\"value\":" + json_string(value) + "}");
            YAML::Node r;
            if (!await_checked(*b, id, r)) {
                errors.push_back("box '" + b->box + "' did not answer");
                continue;
            }
            if (!r["held"].as<bool>()) continue;
            if (!held) first = r;
            held = true;
            for (const auto& e : r["errors"]) errors.push_back("box '" + b->box + "': " + e.as<std::string>());
        }
        if (!held && errors.empty()) errors.push_back("no running box reads " + key + " of " + path);
        if (!errors.empty()) {
            send(c, "{\"ok\":false,\"errors\":" + strings_json(errors) + "}");
            return;
        }
        // The pending layer: a key already there keeps the base it was first made against
        const std::string rel = file_under_config(root, path);
        auto entries = fw::read_pending(root, rel);
        auto it = std::find_if(entries.begin(), entries.end(), [&](const auto& e) { return e.key == key; });
        fw::PendingEntry e;
        e.key = key;
        e.value = value;
        if (first["base"] && !first["base"].IsNull()) e.base = first["base"].as<std::string>();
        e.scope = first["scope"].as<std::string>();
        e.group = first["group"].as<std::string>();
        e.persist = first["persist"].as<bool>();
        if (it != entries.end()) {
            e.base = it->base;
            *it = e;
        } else {
            entries.push_back(e);
        }
        fw::write_pending(root, rel, entries);
        for (Client* b : holders) {
            b->applied[file][key] = value;
            send_overlay(*b, file);
        }
        send(c, "{\"ok\":true,\"group\":" + json_string(e.group) + ",\"persist\":" + (e.persist ? "true" : "false") + "}");
    }

    int listen_;
    double idle_s_;
    long next_id_ = 0;
    std::vector<std::unique_ptr<Client>> clients_;
};

}  // namespace

int main(int argc, char** argv) {
    // Whatever the starter had open stays with it: a pipe or a socket inherited here would keep its other end
    // waiting (it is started by threads of busy processes, and lives long)
    for (int fd = 3, top = static_cast<int>(::sysconf(_SC_OPEN_MAX)); fd < top && fd < 65536; ++fd) ::close(fd);
    bool detach = false;
    double idle = 60;
    if (const char* e = std::getenv("FW_AGENT_IDLE")) idle = std::atof(e);
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--detach") detach = true;
        else if (a == "--idle" && i + 1 < argc) idle = std::atof(argv[++i]);
        else {
            std::fprintf(stderr, "usage: fw_agent [--detach] [--idle <seconds>]\n");
            return 2;
        }
    }
    if (detach) {  // the first process returns: the agent is nobody's child
        const pid_t p = ::fork();
        if (p < 0) return 1;
        if (p > 0) return 0;
        ::setsid();
    }
    ::signal(SIGPIPE, SIG_IGN);
    const std::string dir = fw::agent_dir();
    // One per user: the lock is held while it runs
    const int lock = ::open((dir + "/agent.lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (lock < 0) return 1;
    // Another one runs, or is just exiting (it gives up its socket, then the lock): wait a moment for the lock
    bool locked = false;
    for (int i = 0; i < 200 && !locked; ++i) {
        locked = ::flock(lock, LOCK_EX | LOCK_NB) == 0;
        if (!locked) ::usleep(10000);
    }
    if (!locked) return 0;  // one runs
    const std::string path = fw::agent_socket_path();
    ::unlink(path.c_str());  // a stale one (its agent is gone: we hold the lock)
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    std::strncpy(a.sun_path, path.c_str(), sizeof a.sun_path - 1);
    ::fcntl(fd, F_SETFD, FD_CLOEXEC);
    if (::bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || ::chmod(path.c_str(), 0600) != 0 || ::listen(fd, 16) != 0) {
        log(std::string("cannot listen on ") + path + ": " + std::strerror(errno));
        return 1;
    }
    log("fw_agent (pid " + std::to_string(::getpid()) + ") listens on " + path);
    Agent(fd, idle).run();
    // Socket and lock go first: whoever cannot connect from now on starts a new agent
    ::close(fd);
    ::unlink(path.c_str());
    ::close(lock);
    return 0;
}
