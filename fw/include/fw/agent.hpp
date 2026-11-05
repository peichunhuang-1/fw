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

std::string agent_dir();          // the folder of the socket, the lock and the log
std::string agent_socket_path();

// A connection to fw_agent, starting it (detached, not a child of anyone) when it does not answer. Empty with
// `error` set when it cannot be reached.
class AgentConnection {
public:
    static std::unique_ptr<AgentConnection> open(std::string& error, bool start = true);
    ~AgentConnection();
    bool send(const std::string& line);   // one JSON message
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

// The box side (fw_container): keeps a connection to fw_agent while boxes run, reconnecting (and starting it again)
// when it goes away; answers its checks of `fw params set` and applies its pending overlays (§4.8)
class AgentLink {
public:
    // reload(path): every container of this process re-reads that file (Container::reload_file)
    AgentLink(std::string box, std::function<void(const std::string& path)> reload);
    ~AgentLink();  // says goodbye (a normal stop, not a crash) and stops
    void files_changed();  // after a configure: the files read by this process changed
    AgentLink(const AgentLink&) = delete;
    AgentLink& operator=(const AgentLink&) = delete;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace fw
