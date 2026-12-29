// fw_agent: one per machine and user. The only writer of parameter files and the pending layer. Boxes (fw_container)
// keep a connection while they run; fw params sends requests.
//
//   fw_agent [--detach] [--idle <seconds>]
//
// --detach: the first process returns at once, the agent runs on in its own session (nobody's child). It ends when
// it has had no connection and nothing to do for --idle seconds (default 60, or FW_AGENT_IDLE): a new connection
// stops the count. It closes its socket and lock before it exits, so one that cannot connect then starts a new one.
// A box whose connection closes without "bye" ended abnormally (a crash). The latest crashes stay in
// crashes.jsonl next to the socket: with nobody connected the agent leaves, and what it only held would be lost.
//
// Messages, one JSON object per line. From a box: hello {box, pid, files: [{path, root, overlay: [[key, value]]}]},
// files {files}, checked {id, held, errors, scope, group, persist, base}, stats {box, pid, state, stats}, tapped {id,
// error}, bye; its hello also has graph, sha256, launch_pid, session (the folder it records to). To a box: check {id,
// path, key, value}, overlay {path, entries}, stats_on, stats_off, tap {id, output | resource, record, publish,
// period_s}. Requests (fw params, the editor): set {root, path, key, value} (or {root, instance, file, key, value}: a
// sub-graph instance's config:// file, set in its overrides file; a box's hello and files also have overrides:
// [{instance, file, path, pointer}]), diff / commit / discard {root, file, scope, group} or {root, units: [{file,
// scope, group}]} (exactly those groups; the other form takes an empty field as all), tap {pid, output |
// resource, record, publish, period_s}, subscribe, unsubscribe, clear_crashes {graph}; each gets one reply {ok, ...},
// in order; subscribe's has boxes: [{box, pid, graph, sha256, session, launch_pid}] and crashes: [{box, pid, graph,
// time}], oldest first, time in seconds since the epoch, when the agent saw it. Pushed to subscribers, and told from
// replies by their op: stats from the boxes as they sent it, box_up {info}, box_down {box, pid, crashed, crash} (crash:
// only when crashed), crashes_cleared {graph}, pending_changed {root} (what diff says is different now).
//
// Streams: a box tells what it can stream, tappable {items: [{kind, name, topic, type, period?}]} (also
// in box_json, pushed as tappable {box, pid, items}). A viewer asks stream {pid, kind, name, on}; the box streams
// while anybody watches (to it: stream {id, kind, name, on}, answered tapped {id, error}; resend {kind, name} for a
// new watcher, or a trace that lost frames). The box announces channel {tap, kind, name, trace, block, port, topic,
// type, schema, encoding} and sends binary frames (fw/detail/stream_queue.hpp); each watcher gets channel {id, box,
// pid, ...} once and the frames renumbered, through a queue with a budget per channel.

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <stdexcept>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <sstream>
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

#include "fw/agent.hpp"
#include "fw/data_file.hpp"
#include "fw/detail/stream_queue.hpp"
#include "fw/pending.hpp"
#include "../src/json.hpp"
#include "../src/text.hpp"

namespace {

namespace fs = std::filesystem;
using fw::json_string;
using fw::internal::has;
using fw::internal::Json;
using fw::internal::list_of;
using fw::internal::member;
using fw::internal::need;
using fw::internal::need_bool;
using fw::internal::need_num;
using fw::internal::need_str;
using fw::internal::num_or;
using fw::internal::parse_json;
using fw::internal::str_or;
using fw::internal::strings_json;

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

// One thread serves every client: nothing here may wait for one of them. A client's unsent output waits in
// its own buffer; one that stops reading is disconnected at this size, as is one sending a longer line.
constexpr std::size_t kClientBufferLimit = 16 * 1024 * 1024;
constexpr int kSocketBuffer = 1 << 20;  // SO_SNDBUF / SO_RCVBUF of each connection (the system may give less)
constexpr auto kCheckTimeout = std::chrono::seconds(3);
// Statistics are the first to go: a client this far behind skips them, the next ones say the same and more.
// What it cannot do without counts toward the limit above.
constexpr std::size_t kStatsBacklogLimit = 1024 * 1024;

struct Client {
    int fd = -1;
    std::string buf;
    std::size_t buf_off = 0;  // read so far by handle_lines, erased when it returns
    std::string out;          // written as the socket takes it
    std::size_t out_off = 0;  // of out, written already (dropped from the front now and then, not at every write)
    std::size_t out_left() const { return out.size() - out_off; }
    bool busy = false;  // its `set` waits for the boxes: its next requests wait too, so answers keep their order
    std::string role;   // "box" after its hello; otherwise a request
    std::string box;
    long pid = 0;
    std::string graph, sha256;
    std::string session;  // the folder its recordings go to; empty: not told
    long launch_pid = 0;  // 0: not started by fw launch
    bool subscribed = false;
    bool bye = false;
    bool hung_up = false;  // the agent ended the connection, over a limit: the box may well still run
    std::map<std::string, std::string> roots;                           // canonical file -> project root
    std::map<std::string, std::map<std::string, std::string>> applied;  // canonical file -> key -> value it applied
    std::map<std::string, std::string> path_as_sent;                    // canonical file -> the box's own spelling
    std::set<std::string> data;                                         // data files it holds, canonical
    // Sub-graph instances' config overrides: (instance, inner file URI) -> (path, pointer)
    std::map<std::pair<std::string, std::string>, std::pair<std::string, std::string>> overrides;
    // Streams. A box: what it can stream, and the channels it announced (by its tap index). A viewer:
    // what it watches (box pid, kind, name), its channel ids, and its frames, each channel within its budget
    struct Channel {
        std::string kind, name;
        bool trace = false;
        std::string block, port, topic, type, schema, encoding;
    };
    std::string tappable = "[]";
    std::map<std::uint32_t, Channel> channels;
    std::set<std::tuple<long, std::string, std::string>> watching;
    std::map<std::pair<long, std::uint32_t>, std::uint32_t> channel_ids;  // (box pid, box channel) -> this client's
    std::uint32_t next_channel = 0;
    fw::detail::StreamQueue frames;
    std::string writing;          // the frame being written: whole frames only, between the lines
    std::size_t writing_off = 0;  // of writing, written already
};

std::string crash_json(const std::string& box, long pid, const std::string& graph, long time) {
    return "{\"box\":" + json_string(box) + ",\"pid\":" + std::to_string(pid) + ",\"graph\":" + json_string(graph) +
           ",\"time\":" + std::to_string(time) + "}";
}

// The latest crashes of all graphs, one JSON object per line. Only the agent holding the lock writes it. A line that
// cannot be read (it was killed writing, or someone edited the file) is left out rather than stopping anything, and a
// file that cannot be written costs the record after this run, never the agent.
class CrashLog {
public:
    explicit CrashLog(std::string path) : path_(std::move(path)) {
        std::ifstream f(path_);
        std::ostringstream all;
        all << f.rdbuf();
        const std::string text = all.str();
        bool as_read = text.empty() || text.back() == '\n';  // or the next line would join a broken one
        std::istringstream lines(text);
        for (std::string line; std::getline(lines, line);) {
            std::string read, graph;
            try {
                const Json m = parse_json(line).value_or(Json());
                graph = need_str(m, "graph");
                read = crash_json(need_str(m, "box"), need_num<long>(m, "pid"), graph, need_num<long>(m, "time"));
            } catch (const std::exception&) {}
            as_read = as_read && read == line;
            if (read.empty()) continue;
            lines_.push_back({graph, read});
            if (lines_.size() > kLimit) {
                lines_.pop_front();
                as_read = false;
            }
        }
        if (!as_read) rewrite();
    }

    void add(const std::string& graph, const std::string& line) {
        lines_.push_back({graph, line});
        if (lines_.size() > kLimit) {
            lines_.pop_front();
            rewrite();
            return;
        }
        std::ofstream f(path_, std::ios::app);
        f << line << '\n';
        f.flush();
        if (!f) log("could not write " + path_ + ": this crash is not kept after this agent");
    }

    void clear(const std::string& graph) {
        const auto end = std::remove_if(lines_.begin(), lines_.end(), [&](const Line& l) { return l.graph == graph; });
        if (end == lines_.end()) return;
        lines_.erase(end, lines_.end());
        rewrite();
    }

    std::string json() const {
        std::string all = "[";
        for (const auto& l : lines_) all += (all.size() > 1 ? "," : "") + l.json;
        return all + "]";
    }

private:
    static constexpr std::size_t kLimit = 50;
    struct Line {
        std::string graph, json;
    };

    void rewrite() const {
        const std::string partial = path_ + ".partial";
        std::ofstream f(partial, std::ios::trunc);
        for (const auto& l : lines_) f << l.json << '\n';
        f.close();
        if (!f || ::rename(partial.c_str(), path_.c_str()) != 0)
            log("could not write " + path_ + ": the crashes in it are not up to date");
    }

    std::string path_;
    std::deque<Line> lines_;
};

class Agent {
public:
    explicit Agent(int listen_fd, double idle_s)
        : listen_(listen_fd), idle_s_(idle_s), crashes_(fw::agent_dir() + "/crashes.jsonl") {}

    void run() {
        auto idle_since = std::chrono::steady_clock::now();
        for (;;) {
            std::vector<pollfd> fds{{listen_, POLLIN, 0}};
            for (const auto& c : clients_)
                fds.push_back({c->fd,
                               static_cast<short>(
                                   POLLIN | (c->out.empty() && c->writing.empty() && c->frames.empty() ? 0 : POLLOUT)),
                               0});
            const int r = ::poll(fds.data(), fds.size(), poll_timeout_ms());
            if (r < 0 && errno != EINTR) break;
            if (r > 0 && (fds[0].revents & POLLIN)) accept_one();
            for (std::size_t i = 1; r > 0 && i < fds.size(); ++i) {
                if (fds[i].revents & POLLOUT) flush_fd(fds[i].fd);
                if (fds[i].revents & ~POLLOUT) read_from(fds[i].fd);
            }
            expire_sets();
            run_waiting_requests();
            drop_closed();
            // Ends after idle_s with no connection and nothing to do; a connection stops the count
            if (!clients_.empty()) {
                idle_since = std::chrono::steady_clock::now();
            } else if (std::chrono::duration<double>(std::chrono::steady_clock::now() - idle_since).count() >=
                       idle_s_) {
                // One that connected since the poll waits in the backlog, and would be dropped when the socket
                // closes: it is taken and served instead. What connects after this check, until
                // main closes the socket, is still lost: its client tries again (fw's agent_request).
                pollfd l{listen_, POLLIN, 0};
                if (::poll(&l, 1, 0) > 0 && (l.revents & POLLIN)) {
                    accept_one();
                    if (!clients_.empty()) {
                        idle_since = std::chrono::steady_clock::now();
                        continue;
                    }
                }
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
        ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK);
        // Streams carry images and point clouds: a socket buffer of the system's default (8 kB on macOS) takes a
        // 1 MB frame in over a hundred writes, each a wake-up of the agent and of the reader
        int sz = kSocketBuffer;
        ::setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &sz, sizeof sz);
        ::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &sz, sizeof sz);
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
        // As much as the socket holds (its buffer is kSocketBuffer): a streamed image in one read, not sixteen
        if (read_buf_.empty()) read_buf_.resize(kSocketBuffer);
        char* b = read_buf_.data();
        const ssize_t n = ::read(fd, b, read_buf_.size());
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return;
        if (n <= 0) {
            close_client(*c);
            return;
        }
        c->buf.append(b, static_cast<std::size_t>(n));
        handle_lines(*c);
        // A box's stream frame is whole only once read, up to its budget
        const std::size_t limit = c->role == "box" && !c->buf.empty() && c->buf[0] == '\0'
                                      ? kClientBufferLimit + fw::detail::kStreamBudget + fw::detail::kStreamHeader
                                      : kClientBufferLimit;
        if (c->fd >= 0 && c->buf.size() > limit) {
            log("a client sent more than " + std::to_string(kClientBufferLimit) +
                " bytes without taking its answers: disconnected");
            c->hung_up = true;
            close_client(*c);
        }
    }

    void handle_lines(Client& c) {
        fw::detail::StreamMessage msg;
        // What is read stays in c.buf until the loop ends (one erase for all of it). c.buf_off is the client's, not
        // a local: a request handled here may come back to this client's lines (run_waiting_requests).
        struct Consumed {
            Client& c;
            ~Consumed() {
                c.buf.erase(0, c.buf_off);
                c.buf_off = 0;
            }
        } consumed{c};
        while (c.fd >= 0 && !c.busy && fw::detail::take_message(c.buf, c.buf_off, msg)) {
            if (msg.frame) {
                if (c.role == "box") stream_frame(c, msg);
                continue;
            }
            const std::string& line = msg.line;
            // Forwarded unread, as it is: a box's whole statistics each second are not worth parsing here
            if (c.role == "box" && line.rfind("{\"op\":\"stats\",", 0) == 0) {
                for (auto& s : clients_)
                    if (s->subscribed && s->fd >= 0 && s->out_left() < kStatsBacklogLimit) send(*s, line);
                continue;
            }
            handle(c, line);
        }
        if (msg.broken && c.fd >= 0) {
            log((c.role == "box" ? "box '" + c.box + "' (pid " + std::to_string(c.pid) + ")"
                                 : std::string("a client")) +
                " sent a frame of a length that cannot be: disconnected");
            c.hung_up = true;
            close_client(c);
        }
    }

    void close_client(Client& c) {
        if (c.fd < 0) return;
        const bool crashed = c.role == "box" && !c.bye && !c.hung_up;
        if (crashed)
            log("box '" + c.box + "' (pid " + std::to_string(c.pid) +
                ") ended without saying so: it crashed or was killed");
        else if (c.role == "box" && c.hung_up)
            log("box '" + c.box + "' (pid " + std::to_string(c.pid) +
                ") was disconnected by the agent, which says nothing of how it runs");
        else if (c.role == "box") log("box '" + c.box + "' (pid " + std::to_string(c.pid) + ") stopped");
        ::close(c.fd);
        c.fd = -1;
        c.out.clear();
        c.out_off = 0;
        c.writing.clear();
        c.writing_off = 0;
        c.frames.clear();
        stop_watching(c);
        if (c.role == "box")  // its watchers forget its channels
            for (auto& s : clients_) {
                for (auto it = s->watching.begin(); it != s->watching.end();)
                    it = std::get<0>(*it) == c.pid ? s->watching.erase(it) : std::next(it);
                for (auto it = s->channel_ids.begin(); it != s->channel_ids.end();)
                    it = it->first.first == c.pid ? s->channel_ids.erase(it) : std::next(it);
            }
        client_gone(c);
        update_stats_wanted();
        if (c.role == "box") {
            std::string down = "{\"op\":\"box_down\",\"box\":" + json_string(c.box) +
                               ",\"pid\":" + std::to_string(c.pid) + ",\"crashed\":" + (crashed ? "true" : "false");
            if (crashed) {
                const std::string crash = crash_json(c.box, c.pid, c.graph, static_cast<long>(std::time(nullptr)));
                crashes_.add(c.graph, crash);
                down += ",\"crash\":" + crash;
            }
            push(down + "}");
        }
    }

    void run_waiting_requests() {
        while (!handle_later_.empty()) {
            std::vector<Client*> now;
            now.swap(handle_later_);
            for (Client* c : now) handle_lines(*c);
        }
    }

    void drop_closed() {
        clients_.erase(std::remove_if(clients_.begin(), clients_.end(), [](const auto& c) { return c->fd < 0; }),
                       clients_.end());
    }

    // Queues one message and writes what the socket takes now; never waits
    void send(Client& c, const std::string& line) {
        if (c.fd < 0) return;
        c.out += line;
        c.out += '\n';
        flush(c);
    }

    void push(const std::string& line) {
        for (auto& s : clients_)
            if (s->subscribed && s->fd >= 0) send(*s, line);
    }

    static std::string box_json(const Client& b) {
        return "{\"box\":" + json_string(b.box) + ",\"pid\":" + std::to_string(b.pid) +
               ",\"graph\":" + json_string(b.graph) + ",\"sha256\":" + json_string(b.sha256) +
               ",\"session\":" + json_string(b.session) +
               ",\"launch_pid\":" + (b.launch_pid ? std::to_string(b.launch_pid) : "null") +
               ",\"tappable\":" + b.tappable + "}";
    }

    // ---- streams ----
    using StreamKey = std::tuple<long, std::string, std::string>;  // box pid, kind, name

    Client* box_of(long pid) {
        for (auto& b : clients_)
            if (b->role == "box" && b->fd >= 0 && b->pid == pid) return b.get();
        return nullptr;
    }

    bool watched_by_others(const StreamKey& k, const Client* but) const {
        return std::any_of(clients_.begin(), clients_.end(),
                           [&](const auto& s) { return s.get() != but && s->fd >= 0 && s->watching.count(k); });
    }

    static std::string stream_line(const char* op, const StreamKey& k, long id, bool on) {
        return std::string("{\"op\":\"") + op + "\",\"id\":" + std::to_string(id) +
               ",\"kind\":" + json_string(std::get<1>(k)) + ",\"name\":" + json_string(std::get<2>(k)) +
               ",\"on\":" + (on ? "true" : "false") + "}";
    }

    // stream {pid, kind, name, on}: a viewer starts or stops watching; the box streams while anybody watches
    void stream(Client& c, const Json& m) {
        const StreamKey k{need_num<long>(m, "pid"), need_str(m, "kind"), need_str(m, "name")};
        Client* b = box_of(std::get<0>(k));
        if (!need_bool(m, "on")) {
            c.watching.erase(k);
            if (b && !watched_by_others(k, &c)) send(*b, stream_line("stream", k, 0, false));
            send(c, "{\"ok\":true}");
            return;
        }
        if (!b) {
            send(c, "{\"ok\":false,\"error\":" +
                        json_string("no running box has pid " + std::to_string(std::get<0>(k))) + "}");
            return;
        }
        if (c.watching.count(k)) {
            send(c, "{\"ok\":true}");
            return;
        }
        if (watched_by_others(k, &c)) {  // already streams: this watcher needs a beginning of its own
            c.watching.insert(k);
            send(*b, stream_line("resend", k, 0, true));
            send(c, "{\"ok\":true}");
            return;
        }
        const long id = ++next_id_;
        c.busy = true;
        taps_.push_back({&c, b, id, std::chrono::steady_clock::now() + kCheckTimeout, true, k});
        send(*b, stream_line("stream", k, id, true));
    }

    // A box announced a channel of its streams
    void take_channel(Client& box, const Json& m) {
        Client::Channel ch;
        ch.kind = need_str(m, "kind");
        ch.name = need_str(m, "name");
        ch.trace = need_bool(m, "trace");
        for (auto [f, v] : {std::pair{"block", &ch.block},
                            {"port", &ch.port},
                            {"topic", &ch.topic},
                            {"type", &ch.type},
                            {"schema", &ch.schema},
                            {"encoding", &ch.encoding}})
            *v = str_or(m, f);
        box.channels[need_num<std::uint32_t>(m, "tap")] = std::move(ch);
    }

    // A box's streamed message to everyone watching it, renumbered per client; announced to each the first time
    void stream_frame(Client& box, fw::detail::StreamMessage& msg) {
        const auto ch = box.channels.find(msg.channel);
        if (ch == box.channels.end()) return;
        const StreamKey k{box.pid, ch->second.kind, ch->second.name};
        bool resend = false;
        // The last watcher takes the frame itself (its id put in place), the others a copy: an image is not copied
        // once more for the one viewer there usually is
        Client* last = nullptr;
        for (auto& s : clients_)
            if (s->fd >= 0 && s->watching.count(k)) last = s.get();
        for (auto& s : clients_) {
            if (s->fd < 0 || !s->watching.count(k)) continue;
            auto [it, fresh] = s->channel_ids.try_emplace({box.pid, msg.channel}, 0);
            if (fresh) {
                it->second = ++s->next_channel;
                const auto& c = ch->second;
                send(*s, "{\"op\":\"channel\",\"id\":" + std::to_string(it->second) +
                             ",\"box\":" + json_string(box.box) + ",\"pid\":" + std::to_string(box.pid) +
                             ",\"kind\":" + json_string(c.kind) + ",\"name\":" + json_string(c.name) +
                             ",\"trace\":" + (c.trace ? "true" : "false") + ",\"block\":" + json_string(c.block) +
                             ",\"port\":" + json_string(c.port) + ",\"topic\":" + json_string(c.topic) +
                             ",\"type\":" + json_string(c.type) + ",\"schema\":" + json_string(c.schema) +
                             ",\"encoding\":" + json_string(c.encoding) + "}");
                if (s->fd < 0) continue;
            }
            const std::string group = ch->second.trace ? "t" + ch->second.name + "@" + std::to_string(box.pid)
                                                       : "c" + std::to_string(it->second);
            std::string frame;
            if (s.get() == last) {
                frame = std::move(msg.raw);
                for (int i = 0; i < 4; ++i) frame[5 + i] = static_cast<char>((it->second >> (8 * i)) & 0xff);
            } else {
                frame = fw::detail::with_channel(msg.raw, it->second);
            }
            if (s->frames.push(group, ch->second.trace, std::move(frame))) resend = true;
            flush(*s);
        }
        // A trace that lost frames on the way to a viewer goes on from a new checkpoint
        if (resend && box.fd >= 0) send(box, stream_line("resend", k, 0, true));
    }

    // Nobody watches what a gone client watched: the box stops streaming it
    void stop_watching(Client& c) {
        const auto was = std::move(c.watching);
        c.watching.clear();
        for (const auto& k : was)
            if (Client* b = box_of(std::get<0>(k)); b && !watched_by_others(k, &c))
                send(*b, stream_line("stream", k, 0, false));
    }

    // Boxes push statistics only while someone subscribes
    void update_stats_wanted() {
        const bool wanted = std::any_of(clients_.begin(), clients_.end(),
                                        [](const auto& s) { return s->subscribed && s->fd >= 0; });
        if (wanted == stats_wanted_) return;
        stats_wanted_ = wanted;
        for (auto& b : clients_)
            if (b->role == "box" && b->fd >= 0) send(*b, wanted ? "{\"op\":\"stats_on\"}" : "{\"op\":\"stats_off\"}");
    }

    void flush_fd(int fd) {
        if (Client* c = find(fd)) flush(*c);
    }

    void flush(Client& c) {
        for (;;) {  // a frame being written goes first, then the lines, then the next frame: each whole
            if (c.fd < 0) return;
            if (!c.writing.empty()) {
                if (!write_some(c, c.writing, c.writing_off)) return;
                if (!c.writing.empty()) return;  // the socket is full
            }
            if (!c.out.empty()) {
                flush_lines(c);
                if (c.fd < 0 || !c.out.empty()) return;
            }
            if (!c.frames.pop(c.writing)) return;
        }
    }

    // Writes what the socket takes now, from off on; all of it: bytes is emptied. Bytes written are not erased at
    // once: a socket takes a large frame in many small writes, and erasing each time copied what was left (a 1 MB
    // image, about 64 MB). false: the client was closed
    bool write_some(Client& c, std::string& bytes, std::size_t& off) {
        while (off < bytes.size()) {
#ifdef MSG_NOSIGNAL
            const ssize_t n = ::send(c.fd, bytes.data() + off, bytes.size() - off, MSG_NOSIGNAL);
#else
            const ssize_t n = ::send(c.fd, bytes.data() + off, bytes.size() - off, 0);
#endif
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
            if (n <= 0) {
                close_client(c);
                return false;
            }
            off += static_cast<std::size_t>(n);
        }
        if (off == bytes.size()) {
            bytes.clear();
            off = 0;
        }
        return true;
    }

    void flush_lines(Client& c) {
        if (!write_some(c, c.out, c.out_off)) return;
        if (c.out_off > 65536 && 2 * c.out_off > c.out.size()) {  // send appends to it: what was written goes now
            c.out.erase(0, c.out_off);
            c.out_off = 0;
        }
        if (c.out_left() > kClientBufferLimit) {
            log("a client did not read " + std::to_string(c.out_left()) + " bytes of answers: disconnected");
            c.hung_up = true;
            close_client(c);
        }
    }

    // A box's files (and what it already applied: an agent started again learns it here)
    static void take_data(Client& c, const Json& data) {
        if (!data.is_array() && !data.is_null()) throw std::runtime_error("'data' is not a list");  // none: empty
        c.data.clear();
        for (const auto& p : data) c.data.insert(canon(p.get<std::string>()));
    }

    // fw data restore: only while no box holds the file (a running box's file belongs to its plugin)
    void data_restore(Client& c, const Json& m) {
        std::string path = need_str(m, "path");
        std::string key = canon(path);
        if (key.size() > 1 && key.back() == '/') key.pop_back();
        for (const auto& o : clients_)
            if (o->role == "box" && o->fd >= 0 && o->data.count(key)) {
                send(c, "{\"ok\":false,\"error\":" +
                            json_string("box '" + o->box + "' (pid " + std::to_string(o->pid) + ") uses " + key +
                                        "; stop it first") +
                            "}");
                return;
            }
        std::string note;
        const std::string why = fw::data::restore_backup(path, need_num<std::size_t>(m, "backup"), note);
        if (!why.empty()) {
            send(c, "{\"ok\":false,\"error\":" + json_string(why) + "}");
            return;
        }
        log("fw data restore " + key + ": " + note);
        send(c, "{\"ok\":true,\"note\":" + json_string(note) + "}");
    }

    static void take_files(Client& c, const Json& files) {
        if (!files.is_array() && !files.is_null()) throw std::runtime_error("'files' is not a list");  // none: empty
        c.roots.clear();
        for (const auto& f : files) {
            const std::string path = need_str(f, "path"), key = canon(path);
            c.roots[key] = need_str(f, "root");
            c.path_as_sent[key] = path;
            if (has(f, "overlay"))
                for (const auto& e : list_of(f, "overlay"))
                    c.applied[key][e.at(0).get<std::string>()] = e.at(1).get<std::string>();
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
        send(box,
             "{\"op\":\"overlay\",\"path\":" + json_string(box.path_as_sent[file]) + ",\"entries\":" + entries + "}");
    }

    void pending_changed(const std::string& root) {
        push("{\"op\":\"pending_changed\",\"root\":" + json_string(canon(root)) + "}");
    }

    // Throws for a file outside <root>/config: its relative path would climb out of .fw/pending (and the pending layer
    // would never list it). Both callers answer what it throws.
    static std::string file_under_config(const std::string& root, const std::string& path) {
        const auto rel = fs::path(canon(path)).lexically_relative(fs::path(canon(root)) / "config");
        const std::string r = rel.generic_string();
        if (r.empty() || r == "." || r == ".." || r.rfind("../", 0) == 0)
            throw std::runtime_error(path + " is not under " + root +
                                     "/config: only the project's config files have a pending layer");
        return r;
    }

    static fw::PendingFilter filter_of(const Json& m) {
        fw::PendingFilter f;
        if (has(m, "file")) f.file = need_str(m, "file");
        if (has(m, "scope")) f.scope = need_str(m, "scope");
        if (has(m, "group")) f.group = need_str(m, "group");
        if (has(m, "units")) {
            f.only.emplace();
            for (const auto& u : list_of(m, "units"))
                f.only->insert({need_str(u, "file"), need_str(u, "scope"), need_str(u, "group")});
        }
        return f;
    }

    static std::string line_json(const fw::PendingLine& l) {
        return "{\"file\":" + json_string(l.file) + ",\"key\":" + json_string(l.entry.key) +
               ",\"value\":" + json_string(l.entry.value) + ",\"now\":" + (l.now ? json_string(*l.now) : "null") +
               ",\"scope\":" + json_string(l.entry.scope) + ",\"group\":" + json_string(l.entry.group) +
               ",\"persist\":" + (l.entry.persist ? "true" : "false") +
               ",\"applied\":" + (l.entry.applied ? "true" : "false") +
               ",\"conflict\":" + (l.conflict ? "true" : "false") + "}";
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
        std::string why;
        const auto parsed = parse_json(line, &why);
        if (!parsed) {
            send(c, "{\"ok\":false,\"error\":" + json_string("not JSON: " + why) + "}");
            return;
        }
        const Json& m = *parsed;
        const std::string op = str_or(m, "op");
        const auto it = ops().find(op);
        if (it == ops().end() || (it->second.box_only && c.role != "box")) {
            send(c, "{\"ok\":false,\"error\":" + json_string("unknown request '" + op + "'") + "}");
            return;
        }
        try {
            (this->*it->second.run)(c, m);
        } catch (const std::exception& e) { send(c, "{\"ok\":false,\"error\":" + json_string(e.what()) + "}"); }
    }

    // Every request and what a box says, by its op: the protocol's one list on this side
    struct Op {
        void (Agent::*run)(Client&, const Json&);
        bool box_only = false;  // from anything else it is an unknown request
    };
    static const std::map<std::string, Op>& ops() {
        static const std::map<std::string, Op> t = {
            {"hello", {&Agent::hello}},
            {"files", {&Agent::files}},
            {"bye", {&Agent::bye}},
            {"data_backups", {&Agent::data_backups}},
            {"data_restore", {&Agent::data_restore}},
            {"set", {&Agent::set}},
            {"propose", {&Agent::propose}},
            {"checked", {&Agent::checked}},
            {"diff", {&Agent::diff}},
            {"commit", {&Agent::commit}},
            {"discard", {&Agent::discard}},
            {"subscribe", {&Agent::subscribe}},
            {"unsubscribe", {&Agent::unsubscribe}},
            {"clear_crashes", {&Agent::clear_crashes}},
            {"tap", {&Agent::tap}},
            {"tapped", {&Agent::tapped}},
            {"stream", {&Agent::stream}},
            {"channel", {&Agent::take_channel, true}},
            {"tappable", {&Agent::tappable, true}},
        };
        return t;
    }

    void hello(Client& c, const Json& m) {
        c.role = str_or(m, "role");
        c.box = str_or(m, "box");
        c.pid = num_or<long>(m, "pid");
        if (has(m, "files")) take_files(c, member(m, "files"));
        if (has(m, "data")) take_data(c, member(m, "data"));
        take_overrides(c, member(m, "overrides"));
        c.graph = str_or(m, "graph");
        c.sha256 = str_or(m, "sha256");
        c.session = str_or(m, "session");
        c.launch_pid = num_or<long>(m, "launch_pid");
        if (c.role == "box") {
            log("box '" + c.box + "' (pid " + std::to_string(c.pid) + ") connected");
            push("{\"op\":\"box_up\",\"info\":" + box_json(c) + "}");
            if (stats_wanted_) send(c, "{\"op\":\"stats_on\"}");
        }
    }

    void files(Client& c, const Json& m) {
        take_files(c, member(m, "files"));
        if (has(m, "data")) take_data(c, member(m, "data"));
        take_overrides(c, member(m, "overrides"));
    }

    static void take_overrides(Client& c, const Json& list) {
        c.overrides.clear();
        if (list.is_array())
            for (const auto& o : list)
                c.overrides[{need_str(o, "instance"), need_str(o, "file")}] = {need_str(o, "path"),
                                                                               need_str(o, "pointer")};
    }

    void bye(Client& c, const Json&) { c.bye = true; }

    void data_backups(Client& c, const Json& m) {
        std::string list = "[";
        for (const auto& b : fw::data::list_backups(need_str(m, "path")))
            list += std::string(list.size() > 1 ? "," : "") + "{\"name\":" + json_string(b.name) +
                    ",\"clean\":" + (b.clean ? "true" : "false") + "}";
        send(c, "{\"ok\":true,\"backups\":" + list + "]}");
    }

    void diff(Client& c, const Json& m) {
        std::string lines = "[";
        bool first = true;
        for (const auto& l : fw::diff_pending(need_str(m, "root"), filter_of(m))) {
            lines += std::string(first ? "" : ",") + line_json(l);
            first = false;
        }
        send(c, "{\"ok\":true,\"lines\":" + lines + "]}");
    }

    void commit(Client& c, const Json& m) {
        const std::string root = need_str(m, "root");
        const auto r = fw::commit_pending(root, filter_of(m));
        unapply(root, r.written);  // the file has these values now: nothing changes in the boxes
        std::string written = "[";
        for (std::size_t i = 0; i < r.written.size(); ++i) written += (i ? "," : "") + line_json(r.written[i]);
        send(c, "{\"ok\":" + std::string(r.refused.empty() ? "true" : "false") + ",\"written\":" + written +
                    "],\"refused\":" + strings_json(r.refused) + ",\"notes\":" + strings_json(r.notes) + "}");
        if (!r.written.empty()) pending_changed(root);
    }

    void discard(Client& c, const Json& m) {
        const std::string root = need_str(m, "root");
        const auto gone = fw::discard_pending(root, filter_of(m));
        unapply(root, gone);  // back to the file's values
        std::string lines = "[";
        for (std::size_t i = 0; i < gone.size(); ++i) lines += (i ? "," : "") + line_json(gone[i]);
        send(c, "{\"ok\":true,\"lines\":" + lines + "]}");
        if (!gone.empty()) pending_changed(root);
    }

    void subscribe(Client& c, const Json&) {
        c.subscribed = true;
        std::string boxes = "[";
        for (const auto& b : clients_)
            if (b->role == "box" && b->fd >= 0) boxes += (boxes.size() > 1 ? "," : "") + box_json(*b);
        send(c, "{\"ok\":true,\"boxes\":" + boxes + "],\"crashes\":" + crashes_.json() + "}");
        update_stats_wanted();
    }

    void unsubscribe(Client& c, const Json&) {
        c.subscribed = false;
        send(c, "{\"ok\":true}");
        update_stats_wanted();
    }

    void clear_crashes(Client& c, const Json& m) {
        const std::string graph = need_str(m, "graph");
        crashes_.clear(graph);
        push("{\"op\":\"crashes_cleared\",\"graph\":" + json_string(graph) + "}");  // every window showing them
        send(c, "{\"ok\":true}");
    }

    void tappable(Client& c, const Json& m) {
        c.tappable = tappable_json(member(m, "items"));
        push("{\"op\":\"tappable\",\"box\":" + json_string(c.box) + ",\"pid\":" + std::to_string(c.pid) +
             ",\"items\":" + c.tappable + "}");
    }

    // An algorithm's proposal, from a box: its keys go to the pending layer; those that apply now (APPLY(immediate),
    // PERSIST(never)) reach every box reading the file, the others take effect once committed
    void propose(Client& c, const Json& m) {
        const std::string id = need(m, "id").dump();  // written back as it came
        try {
            const std::string root = need_str(m, "root"), path = need_str(m, "path");
            const std::string file = canon(path), rel = file_under_config(root, path);
            auto entries = fw::read_pending(root, rel);
            std::vector<std::pair<std::string, std::string>> now;  // applied: key -> value
            for (const auto& x : list_of(m, "entries")) {
                fw::PendingEntry e;
                e.key = need_str(x, "key");
                e.value = need_str(x, "value");
                if (!member(x, "base").is_null()) e.base = need_str(x, "base");
                e.scope = need_str(x, "scope");
                e.group = need_str(x, "group");
                e.persist = need_bool(x, "persist");
                e.applied = need_bool(x, "apply");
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
            log("box '" + c.box + "' proposed " + std::to_string(member(m, "entries").size()) + " value(s) of " + path);
            if (!now.empty())
                for (auto& b : clients_)
                    if (b->role == "box" && b->fd >= 0 && b->roots.count(file)) {
                        for (const auto& [k, v] : now) b->applied[file][k] = v;
                        send_overlay(*b, file);
                    }
            send(c, "{\"op\":\"proposed\",\"id\":" + id + ",\"ok\":true}");
            pending_changed(root);
        } catch (const std::exception& e) {
            send(c, "{\"op\":\"proposed\",\"id\":" + id + ",\"ok\":false,\"error\":" + json_string(e.what()) + "}");
        }
    }

    // fw params set: the boxes reading the key check it with their own structures; all accept -> pending, applied.
    // They answer while the loop goes on serving everyone else; the set ends in finish_set.
    struct SetRequest {
        struct Holder {
            Client* box;  // null once it left (its Client is freed)
            std::string name;
            long id;
            bool answered = false;
            bool gave_up = false;
            Json answer;
        };
        Client* requester;  // null once it left: the change still goes through, as it would have had it stayed
        std::string root, path, file, key, value;
        std::vector<Holder> holders;
        std::chrono::steady_clock::time_point deadline;
    };

    void set(Client& c, const Json& m) {
        auto s = std::make_unique<SetRequest>();
        s->requester = &c;
        s->root = need_str(m, "root");
        s->path = need_str(m, "path");
        s->key = need_str(m, "key");
        if (has(m, "instance")) {  // instance:config://<file>#/key: the key in that instance's overrides file
            const std::string inst = need_str(m, "instance"), file = need_str(m, "file");
            const Client* box = nullptr;
            for (const auto& b : clients_)
                if (b->role == "box" && b->fd >= 0 && b->overrides.count({inst, file})) box = b.get();
            if (!box) {
                send(c, "{\"ok\":false,\"error\":" +
                            json_string("no running box has sub-graph instance '" + inst + "' reading " + file +
                                        " with a config overrides file; connect one to its config pin "
                                        "(config://<file>.yaml -> " +
                                        inst +
                                        ".config): an installed "
                                        "sub-graph's defaults are read-only") +
                            "}");
                return;
            }
            const auto& [path, pointer] = box->overrides.at({inst, file});
            s->path = path;
            s->key = pointer + s->key;
        }
        s->value = need_str(m, "value");
        s->file = canon(s->path);
        s->deadline = std::chrono::steady_clock::now() + kCheckTimeout;
        for (auto& b : clients_)
            if (b->role == "box" && b->fd >= 0 && b->roots.count(s->file)) {
                SetRequest::Holder h;
                h.box = b.get();
                h.name = b->box;
                h.id = ++next_id_;
                s->holders.push_back(std::move(h));
            }
        if (s->holders.empty()) {
            send(c,
                 "{\"ok\":false,\"error\":" + json_string("no running box reads " + s->path + "; edit the file") + "}");
            return;
        }
        c.busy = true;
        SetRequest* const raw = s.get();
        sets_.push_back(std::move(s));
        // Registered first: a box whose send fails goes through client_gone, which finds its check here; the set
        // cannot end before every check went out
        finishing_ = true;
        for (const auto& h : raw->holders)
            if (h.box)
                send(*h.box, "{\"op\":\"check\",\"id\":" + std::to_string(h.id) +
                                 ",\"path\":" + json_string(h.box->path_as_sent[raw->file]) +
                                 ",\"key\":" + json_string(raw->key) + ",\"value\":" + json_string(raw->value) + "}");
        finishing_ = false;
        finish_ready_sets();
    }

    // A box's answer; a late one finds no set: its request already gave up
    void checked(Client& box, const Json& m) {
        const long id = need_num<long>(m, "id");
        for (auto& s : sets_)
            for (auto& h : s->holders)
                if (h.id == id && h.box == &box && !h.answered) {
                    h.answered = true;
                    h.answer = m;
                    finish_ready_sets();
                    return;
                }
    }

    // A tap switch, by the box's pid (box names repeat across projects). The box says yes or why not; the
    // client's next requests wait, as behind a set.
    struct TapRequest {
        Client* requester;
        Client* box;
        long id;
        std::chrono::steady_clock::time_point deadline;
        bool stream = false;  // a stream switch: watched once the box says yes
        std::tuple<long, std::string, std::string> key{};
    };

    // A box's tappable list as JSON again (its own text is not forwarded unread: it is a request's payload)
    static std::string tappable_json(const Json& items) {
        if (!items.is_array() && !items.is_null()) throw std::runtime_error("'items' is not a list");  // none: empty
        std::string out = "[";
        for (const auto& t : items) {
            out += std::string(out.size() > 1 ? "," : "") + "{\"kind\":" + json_string(need_str(t, "kind")) +
                   ",\"name\":" + json_string(need_str(t, "name")) + ",\"topic\":" + json_string(need_str(t, "topic")) +
                   ",\"type\":" + json_string(need_str(t, "type"));
            if (has(t, "period")) out += std::string(",\"period\":") + (need_bool(t, "period") ? "true" : "false");
            out += "}";
        }
        return out + "]";
    }

    void tap(Client& c, const Json& m) {
        const long pid = need_num<long>(m, "pid");
        const auto it = std::find_if(clients_.begin(), clients_.end(),
                                     [&](const auto& b) { return b->role == "box" && b->fd >= 0 && b->pid == pid; });
        if (it == clients_.end()) {
            send(c, "{\"ok\":false,\"error\":" + json_string("no running box has pid " + std::to_string(pid)) + "}");
            return;
        }
        if (static_cast<int>(has(m, "output")) + has(m, "resource") + has(m, "trace") + has(m, "key") != 1) {
            send(c, "{\"ok\":false,\"error\":\"a tap names one of an output, a resource, a trace or a key\"}");
            return;
        }
        const long id = ++next_id_;
        std::string line = "{\"op\":\"tap\",\"id\":" + std::to_string(id) +
                           ",\"record\":" + (need_bool(m, "record") ? "true" : "false") +
                           ",\"publish\":" + (need_bool(m, "publish") ? "true" : "false");
        for (const char* k : {"output", "resource", "trace", "key"})
            if (has(m, k)) line += std::string(",\"") + k + "\":" + json_string(need_str(m, k));
        if (has(m, "period_s")) line += ",\"period_s\":" + std::to_string(need_num<double>(m, "period_s"));
        c.busy = true;
        taps_.push_back({&c, it->get(), id, std::chrono::steady_clock::now() + kCheckTimeout});
        send(**it, line + "}");  // registered first: a failed send finds it in client_gone
    }

    void tapped(Client& box, const Json& m) {
        const long id = need_num<long>(m, "id");
        const std::string why = need_str(m, "error");
        end_taps([&](const TapRequest& t) { return t.id == id && t.box == &box; },
                 [&](const TapRequest& t) {
                     if (t.stream && why.empty() && t.requester) {
                         // Another viewer that started watching meanwhile has the box's beginning: it gets one too
                         const bool others = watched_by_others(t.key, t.requester);
                         t.requester->watching.insert(t.key);
                         if (others) send(box, stream_line("resend", t.key, 0, true));
                     }
                     return why.empty() ? std::string("{\"ok\":true}")
                                        : "{\"ok\":false,\"error\":" + json_string(why) + "}";
                 });
    }

    // Answers the taps that match; taken out first: an answer can lose a client, which comes back here
    template <typename Match, typename Answer>
    void end_taps(Match match, Answer answer) {
        std::vector<TapRequest> ended;
        const auto keep = std::stable_partition(taps_.begin(), taps_.end(),
                                                [&](const TapRequest& t) { return !match(t); });
        ended.assign(keep, taps_.end());
        taps_.erase(keep, taps_.end());
        for (const auto& t : ended) answer_waiting(t.requester, answer(t));
    }

    // The answer a busy client waited for; what it sent meanwhile runs after this
    void answer_waiting(Client* c, const std::string& line) {
        if (!c) return;
        send(*c, line);
        c->busy = false;
        handle_later_.push_back(c);
    }

    void client_gone(Client& c) {
        // Its switch still happens in the box; nobody is left to tell
        taps_.erase(std::remove_if(taps_.begin(), taps_.end(), [&](const TapRequest& t) { return t.requester == &c; }),
                    taps_.end());
        end_taps([&](const TapRequest& t) { return t.box == &c; },
                 [&](const TapRequest&) {
                     return "{\"ok\":false,\"error\":" + json_string("box '" + c.box + "' ended before it answered") +
                            "}";
                 });
        for (auto& s : sets_) {
            if (s->requester == &c) s->requester = nullptr;
            for (auto& h : s->holders)
                if (h.box == &c) {
                    h.box = nullptr;
                    if (!h.answered) h.gave_up = true;
                    h.answered = true;
                }
        }
        finish_ready_sets();
    }

    void expire_sets() {
        const auto now = std::chrono::steady_clock::now();
        end_taps(
            [&](const TapRequest& t) { return now >= t.deadline; },
            [](const TapRequest& t) {
                return "{\"ok\":false,\"error\":" +
                       json_string("box '" + t.box->box + "' did not answer; its statistics show the tap's state") +
                       "}";
            });
        for (auto& s : sets_)
            if (now >= s->deadline)
                for (auto& h : s->holders)
                    if (!h.answered) {
                        h.answered = true;
                        h.gave_up = true;
                    }
        finish_ready_sets();
    }

    int poll_timeout_ms() const {
        auto left = std::chrono::milliseconds(1000);
        const auto now = std::chrono::steady_clock::now();
        for (const auto& s : sets_)
            left = std::min(left, std::chrono::ceil<std::chrono::milliseconds>(s->deadline - now));
        for (const auto& t : taps_)
            left = std::min(left, std::chrono::ceil<std::chrono::milliseconds>(t.deadline - now));
        return static_cast<int>(std::max<std::chrono::milliseconds::rep>(left.count(), 0));
    }

    void finish_ready_sets() {
        if (finishing_) return;  // a send below lost a client: this loop sees it
        finishing_ = true;
        for (bool again = true; again;) {
            again = false;
            for (auto it = sets_.begin(); it != sets_.end(); ++it) {
                const bool ready = std::all_of((*it)->holders.begin(), (*it)->holders.end(),
                                               [](const auto& h) { return h.answered; });
                if (!ready) continue;
                const auto s = std::move(*it);
                sets_.erase(it);
                finish_set(*s);
                again = true;
                break;
            }
        }
        finishing_ = false;
    }

    void finish_set(SetRequest& s) {
        auto reply = [&](const std::string& line) { answer_waiting(s.requester, line); };
        try {
            std::vector<std::string> errors;
            Json first;
            bool held = false;
            for (const auto& h : s.holders) {
                if (h.gave_up) {
                    errors.push_back("box '" + h.name + "' did not answer");
                    continue;
                }
                if (!need_bool(h.answer, "held")) continue;
                if (!held) first = h.answer;
                held = true;
                for (const auto& e : list_of(h.answer, "errors"))
                    errors.push_back("box '" + h.name + "': " + e.get<std::string>());
            }
            if (!held && errors.empty()) errors.push_back("no running box reads " + s.key + " of " + s.path);
            if (!errors.empty()) {
                reply("{\"ok\":false,\"errors\":" + strings_json(errors) + "}");
                return;
            }
            // The pending layer: a key already there keeps the base it was first made against
            const std::string rel = file_under_config(s.root, s.path);
            auto entries = fw::read_pending(s.root, rel);
            auto it = std::find_if(entries.begin(), entries.end(), [&](const auto& e) { return e.key == s.key; });
            fw::PendingEntry e;
            e.key = s.key;
            e.value = s.value;
            if (!member(first, "base").is_null()) e.base = need_str(first, "base");
            e.scope = need_str(first, "scope");
            e.group = need_str(first, "group");
            e.persist = need_bool(first, "persist");
            if (it != entries.end()) {
                e.base = it->base;
                *it = e;
            } else {
                entries.push_back(e);
            }
            fw::write_pending(s.root, rel, entries);
            for (const auto& h : s.holders) {
                if (!h.box || h.box->fd < 0) continue;
                h.box->applied[s.file][s.key] = s.value;
                send_overlay(*h.box, s.file);
            }
            reply("{\"ok\":true,\"group\":" + json_string(e.group) + ",\"persist\":" + (e.persist ? "true" : "false") +
                  "}");
            pending_changed(s.root);
        } catch (const std::exception& e) { reply("{\"ok\":false,\"error\":" + json_string(e.what()) + "}"); }
    }

    int listen_;
    double idle_s_;
    CrashLog crashes_;
    long next_id_ = 0;
    std::vector<std::unique_ptr<Client>> clients_;
    std::vector<std::unique_ptr<SetRequest>> sets_;
    std::vector<TapRequest> taps_;
    bool stats_wanted_ = false;
    std::vector<char> read_buf_;  // read_from's, for every client (one thread)
    bool finishing_ = false;
    std::vector<Client*> handle_later_;  // answered: the requests that waited behind its set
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
    if (std::string why; !fw::agent_dir_private(why)) {
        std::fprintf(stderr, "fw_agent: %s\n", why.c_str());
        return 1;
    }
    // One per user: the lock is held while it runs
    const int lock = ::open((dir + "/agent.lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (lock < 0) return 1;
    // Another one runs, or is just exiting (it gives up its socket, then the lock): wait a moment for the lock
    bool locked = false;
    for (int i = 0; i < 200 && !locked; ++i) {
        locked = ::flock(lock, LOCK_EX | LOCK_NB) == 0;
        if (!locked) ::usleep(10000);
    }
    if (!locked) return 0;  // one runs
    const std::string path = fw::agent_socket_path();
    sockaddr_un a{};
    if (path.size() >= sizeof a.sun_path) {
        log("cannot listen on " + path + ": socket path too long (" + std::to_string(path.size()) + " bytes; limit " +
            std::to_string(sizeof a.sun_path - 1) + ")");
        return 1;
    }
    ::unlink(path.c_str());  // a stale one (its agent is gone: we hold the lock)
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    a.sun_family = AF_UNIX;
    std::strncpy(a.sun_path, path.c_str(), sizeof a.sun_path - 1);
    ::fcntl(fd, F_SETFD, FD_CLOEXEC);
    if (::bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || ::chmod(path.c_str(), 0600) != 0 ||
        ::listen(fd, 16) != 0) {
        log(std::string("cannot listen on ") + path + ": " + std::strerror(errno));
        return 1;
    }
    struct stat mine{};
    ::stat(path.c_str(), &mine);
    log("fw_agent (pid " + std::to_string(::getpid()) + ") listens on " + path);
    Agent(fd, idle).run();
    // Socket and lock go first: whoever cannot connect from now on starts a new agent. Only our own socket: when the
    // folder was removed and made again (a logout clears XDG_RUNTIME_DIR), the path may be a newer agent's
    ::close(fd);
    struct stat now{};
    if (::stat(path.c_str(), &now) == 0 && now.st_dev == mine.st_dev && now.st_ino == mine.st_ino)
        ::unlink(path.c_str());
    ::close(lock);
    return 0;
}
