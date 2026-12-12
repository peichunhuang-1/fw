#pragma once

// fw_agent (§4.11, M4 S3): one per machine and user, the only writer of parameter files and the pending layer.
// Whoever needs it makes sure it runs (fw_container at configure, fw params); it is not in launch files. It ends
// 60 s after its last connection closed, when nothing is left to do. Messages are JSON, one per line, on
// $XDG_RUNTIME_DIR/fw/agent.sock (else /tmp/fw-<uid>/agent.sock), readable by the user only.

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace fw {

class Container;
struct BoxStats;

std::string agent_dir();          // the folder of the socket, the lock and the log
std::string agent_socket_path();
bool agent_dir_private(std::string& error);  // the folder is a real one of this user, private to it

// A connection to fw_agent, starting it (detached, not a child of anyone) when it does not answer. Empty with
// `error` set when it cannot be reached.
class AgentConnection {
public:
    static std::unique_ptr<AgentConnection> open(std::string& error, bool start = true);
    ~AgentConnection();
    bool send(const std::string& line);   // one JSON message
    bool send_raw(const std::string& bytes);  // as it is (a stream frame, §6 M9 S5-7)
    bool receive(std::string& line, int timeout_ms = -1);  // false: closed, or no message within the timeout
    bool closed() const { return closed_; }
    int fd() const { return fd_; }

private:
    explicit AgentConnection(int fd) : fd_(fd) {}
    int fd_;
    std::string buf_;
    bool closed_ = false;
};

// JSON text of a string
std::string json_string(const std::string& s);

// A box's statistics as a JSON object (§4.11)
std::string stats_json(const BoxStats& stats);

// What a box tells about itself in its hello, and what the editor reaches through the agent (§4.11). FW_LAUNCH_PID is
// read from the environment: only fw launch sets it, so the editor can stop the graph it started.
struct BoxControl {
    std::string graph;               // the graph file, absolute
    std::string sha256;              // of its text when the box read it
    Container* container = nullptr;  // statistics and taps; outlives the link
    // A streamed type's ros2msg definition (§6 M9 S5-8), for its watchers; unset or empty: they use their own
    std::function<std::string(const std::string& type)> schema;
    // The folder of the launch's session (FW_SESSION, under the runtime folder's out/runs), where the box's tap
    // recordings go (plan 2026-12-07 §1.3 C); empty: run alone, it is made when something records
    std::string session;
};

// The box side (fw_container): keeps a connection to fw_agent while boxes run, reconnecting (and starting it again)
// when it goes away; answers its checks of `fw params set`, applies its pending overlays (§4.8), and serves the
// editor's control channel (§4.11): statistics once a second while someone subscribes, tap switches, and the
// viewer's streams (§6 M9 S5): what the box can stream, and the streamed messages as binary frames
class AgentLink {
public:
    // reload(path): every container of this process re-reads that file (Container::reload_file)
    AgentLink(std::string box, std::function<void(const std::string& path)> reload, BoxControl control = {});
    ~AgentLink();  // says goodbye (a normal stop, not a crash) and stops
    AgentLink(const AgentLink&) = delete;
    AgentLink& operator=(const AgentLink&) = delete;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace fw
