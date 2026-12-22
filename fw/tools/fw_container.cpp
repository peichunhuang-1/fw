// fw_container: runs one process box of a graph file as a ROS 2 LifecycleNode.
//
//   fw_container --graph <file> --box <name> [--autostart] [--graph-sha256 <hex>] [--profile dev|prod]
//                [--exit-with-parent]
//
// --exit-with-parent (from a launch file written by fw launch): when the process that started the box ends, the box
// stops as on SIGTERM. ros2 launch stops its processes only when it ends in order (SIGINT); killed, or ended by a
// SIGTERM sent to it rather than to fw launch, it would leave the boxes running, with no parent, on the robot.
//
// --profile: how the box's cross-box connections without a link of their own travel, dev
// (default) over DDS, prod over the shared memory link; every box of a run takes the same one.
//
// --graph-sha256 (from a launch file written by fw launch): the graph must still be the one the launch file was
// made from; otherwise the box does not start (a box added since would silently not run).
//
// Two processes. The outer one (what launch files start) does not initialize ROS: it runs the same
// program as the inner one (--child), forwards SIGINT / SIGTERM to it, restarts it by the box's on_crash, and exits
// with its code. The inner one reads the graph and finds the project root, loads the block libraries the graph uses
// (ament index + manifests), runs the whole graph's load-time checks, then spins the node on the box's two
// executor threads (BoxExecutors). --autostart configures and activates it; otherwise the standard lifecycle
// services drive it. The inner process tells the outer one each stable lifecycle state on a socket, so a
// restarted process goes back to where the crashed one was; it ends when that socket closes (the outer process is
// gone).
//
// Exit codes: 0 stopped cleanly (SIGINT / SIGTERM: deactivate, cleanup, shutdown), or a job that ended well;
// 1 graph, library or configure error; 2 usage; 3 deactivate exceeded stop_timeout (the process must be
// restarted); 4 a job ended with a block in error, or was stopped by a block's on_error: stop_box;
// 5 the box crashed and is not restarted (on_crash: report, or max_restarts within restart_window).
// A crash is an inner process killed by a signal or exiting with another code. Codes 1 and 3 are not crashes: 1
// would fail again; 3 is restarted when the inner process asks for it (a lifecycle deactivate that did not stop in
// time comes back inactive, a cleanup of a RESTART_PROCESS box comes back unconfigured), not after a signal.
//
// mode: job: once every block ended (EOS) and the box is idle (taps recorded), the box stops and the process
// exits.

#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <functional>
#include <future>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <poll.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <lifecycle_msgs/msg/state.hpp>
#include <rclcpp/rclcpp.hpp>

#include "fw/agent.hpp"
#include "fw/graph_file.hpp"
#include "fw/package_index.hpp"
#include "fw/priority.hpp"
#include "fw/runtime_dir.hpp"
#include "fw/ros/box_node.hpp"
#include "fw/ros/sim_world.hpp"
#include "fw/ros/tap_recorder.hpp"

namespace {

std::atomic<bool> stop_requested{false};

// The main thread waits on this pipe between its looks at the box: a stop (signal, outer process gone) writes a
// byte, so it is seen at once (write is async-signal-safe)
int stop_pipe[2] = {-1, -1};
void request_stop() {
    const int saved = errno;
    stop_requested = true;
    if (stop_pipe[1] >= 0) (void)!::write(stop_pipe[1], "s", 1);
    errno = saved;
}
void on_signal(int) { request_stop(); }
// Until a stop or `ms` passed
void wait_stop(int ms) {
    pollfd p{stop_pipe[0], POLLIN, 0};
    if (::poll(&p, 1, ms) > 0) {
        char b[64];
        while (::read(stop_pipe[0], b, sizeof b) > 0) {}
    }
}

// ---- The outer process: runs the box in a child process and restarts it ----

std::atomic<pid_t> child_pid{0};
std::atomic<int> outer_signal{0};

void forward_signal(int sig) {
    outer_signal = sig;
    const pid_t p = child_pid;
    if (p > 0) kill(p, sig);
}

const char* describe(int status, char* buf, std::size_t n) {
    if (WIFSIGNALED(status))
        std::snprintf(buf, n, "killed by signal %d (%s)", WTERMSIG(status), strsignal(WTERMSIG(status)));
    else std::snprintf(buf, n, "exited with code %d", WEXITSTATUS(status));
    return buf;
}

std::string seconds_text(fw::Duration d) {
    char b[32];
    std::snprintf(b, sizeof b, "%gs", std::chrono::duration<double>(d).count());
    return b;
}

// Waits up to d; false when a stop signal came first
bool backoff(fw::Duration d) {
    const auto until = std::chrono::steady_clock::now() + d;
    while (std::chrono::steady_clock::now() < until) {
        if (outer_signal) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return !outer_signal;
}

int supervise(int argc, char** argv, const std::string& graph_path, const std::string& box, bool autostart,
              bool exit_with_parent) {
    // The box's on_crash; an unreadable graph runs once, and the inner process reports why
    fw::BoxSpec policy;
    {
        auto parsed = fw::parse_graph_file(graph_path);
        if (parsed.graph && parsed.graph->spec.boxes.count(box)) policy = parsed.graph->spec.boxes.at(box);
    }
    struct sigaction sa{};
    sa.sa_handler = forward_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, nullptr);  // no SA_RESTART: waitpid returns, and is called again
    sigaction(SIGTERM, &sa, nullptr);
#ifdef __linux__
    // The launcher ending sends us SIGTERM, which stops the inner process in order (forward_signal). It is asked for
    // after the handler is set: a SIGTERM before it would end us without stopping the box. A launcher already gone
    // (we were reparented before the request) is not noticed; ros2 launch only ends after its processes started.
    if (exit_with_parent) prctl(PR_SET_PDEATHSIG, SIGTERM);
#endif

    std::string target = autostart ? "active" : "unconfigured";
    std::deque<std::chrono::steady_clock::time_point> crashes;  // within restart_window
    for (;;) {
        int sv[2];
        if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
            std::fprintf(stderr, "error: fw_container: socketpair: %s\n", std::strerror(errno));
            return 1;
        }
        fcntl(sv[0], F_SETFD, FD_CLOEXEC);
        const std::string fd = std::to_string(sv[1]);
        std::vector<const char*> args = {argv[0], "--child", fd.c_str(), "--child-target", target.c_str()};
        for (int i = 1; i < argc; ++i) args.push_back(argv[i]);
        args.push_back(nullptr);
        const pid_t pid = fork();
        if (pid < 0) {
            std::fprintf(stderr, "error: fw_container: fork: %s\n", std::strerror(errno));
            return 1;
        }
        if (pid == 0) {
            signal(SIGINT, SIG_DFL);
            signal(SIGTERM, SIG_DFL);
            execvp(argv[0], const_cast<char* const*>(args.data()));
            std::fprintf(stderr, "error: fw_container: cannot run %s: %s\n", argv[0], std::strerror(errno));
            _exit(1);
        }
        close(sv[1]);
        child_pid = pid;
        if (outer_signal) kill(pid, outer_signal);  // a signal that came before the child existed

        // The inner process's lines: "state <s>" after each stable lifecycle state, "restart <s>" before exit 3
        std::string last_state = target, restart_to;
        std::thread reader([&, fd0 = sv[0]] {
            std::string buf;
            char chunk[256];
            for (ssize_t n; (n = read(fd0, chunk, sizeof chunk)) != 0;) {
                if (n < 0) {
                    if (errno == EINTR) continue;
                    break;
                }
                buf.append(chunk, static_cast<std::size_t>(n));
                for (std::size_t nl; (nl = buf.find('\n')) != std::string::npos; buf.erase(0, nl + 1)) {
                    const std::string line = buf.substr(0, nl);
                    if (line.rfind("state ", 0) == 0) last_state = line.substr(6);
                    else if (line.rfind("restart ", 0) == 0) restart_to = line.substr(8);
                }
            }
        });
        int status = 0;
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
        child_pid = 0;
        fw::ros::remove_shm_segments(box, pid);  // its shared memory links, however it ended
        reader.join();  // the socket closes with the child (anything it started closes inherited descriptors)
        close(sv[0]);

        char what[96];
        const bool exited = WIFEXITED(status);
        const int code = exited ? WEXITSTATUS(status) : 0;
        if (outer_signal) return exited ? code : 5;  // an orderly stop was asked: never restart
        if (exited && (code == 0 || code == 1 || code == 2 || code == 4)) return code;
        if (exited && code == 3) {
            if (restart_to.empty()) return 3;
            std::fprintf(stderr, "fw_container: box '%s': restarting the process (it comes back %s)\n", box.c_str(),
                         restart_to.c_str());
            target = restart_to;
            continue;
        }
        // A crash
        if (!policy.restart_on_crash) {
            std::fprintf(stderr, "error: box '%s' crashed (%s); on_crash: report, it is not restarted\n", box.c_str(),
                         describe(status, what, sizeof what));
            return 5;
        }
        const auto now = std::chrono::steady_clock::now();
        if (policy.restart_window)
            while (!crashes.empty() && now - crashes.front() > *policy.restart_window) crashes.pop_front();
        if (policy.max_restarts && crashes.size() >= *policy.max_restarts) {
            std::fprintf(stderr,
                         "error: box '%s' crashed (%s) after %zu restart(s)%s; max_restarts reached, it is not "
                         "restarted again\n",
                         box.c_str(), describe(status, what, sizeof what), crashes.size(),
                         policy.restart_window ? (" within " + seconds_text(*policy.restart_window)).c_str() : "");
            return 5;
        }
        const auto wait = policy.restart_backoff.value_or(fw::Duration{});
        std::fprintf(stderr, "error: box '%s' crashed (%s); restarting it in %s, back to %s\n", box.c_str(),
                     describe(status, what, sizeof what), seconds_text(wait).c_str(), last_state.c_str());
        if (!backoff(wait)) return 5;
        crashes.push_back(std::chrono::steady_clock::now());
        target = last_state;
    }
}

// ---- The inner process's side of the socket ----

int outer_fd = -1;

void tell_outer(const std::string& line) {
    if (outer_fd < 0) return;
    const std::string l = line + "\n";
    for (std::size_t at = 0; at < l.size();) {
        const ssize_t n = write(outer_fd, l.data() + at, l.size() - at);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return;  // the outer process is gone; the watcher stops the box
        at += static_cast<std::size_t>(n);
    }
}

const char* state_name(std::uint8_t id) {
    switch (id) {
        case lifecycle_msgs::msg::State::PRIMARY_STATE_UNCONFIGURED: return "unconfigured";
        case lifecycle_msgs::msg::State::PRIMARY_STATE_INACTIVE: return "inactive";
        case lifecycle_msgs::msg::State::PRIMARY_STATE_ACTIVE: return "active";
        default: return nullptr;  // transitions and finalized are not states to come back to
    }
}

int usage() {
    std::fprintf(stderr,
                 "usage: fw_container --graph <file> --box <name> [--autostart] [--graph-sha256 <hex>] "
                 "[--profile dev|prod] [--target real|sim] [--instance <name>] [--runtime-dir <dir>] "
                 "[--exit-with-parent]\n");
    return 2;
}

void print_all(const char* prefix, const std::vector<std::string>& lines) {
    for (const auto& l : lines) std::fprintf(stderr, "%s%s\n", prefix, l.c_str());
}

using State = lifecycle_msgs::msg::State;

// The box's two executor threads, each a SingleThreadedExecutor. Control: the node's default
// callback group (lifecycle and parameter services), where a deactivate may wait up to stop_timeout; data: every
// other group (cross-box and ROS inputs, which only hand the bytes to the box's workers, services, flow,
// diagnostics), so a block waiting on a reply still gets it meanwhile. One thread each: a MultiThreadedExecutor
// hands its wait set from thread to thread for every message. We start the threads ourselves, so the caller knows
// when both exist: they must be there before the box configures, or the configure-time detection would take
// them for threads a block created. No timeout and no thread counting, so load or other threads cannot fool it.
class BoxExecutors {
public:
    explicit BoxExecutors(rclcpp::node_interfaces::NodeBaseInterface::SharedPtr node)
        : node_(std::move(node)), control_group_(node_->get_default_callback_group()) {
        control_.add_callback_group(control_group_, node_);
        data_.add_node(node_);  // every group of the node but the default one, which is the control executor's
    }

    // Starts the control thread, calls ready(), then runs the data executor on the calling thread until cancelled
    void spin_after(const std::function<void()>& ready) {
        std::thread control([this] { control_.spin(); });  // inherits our priority
        ready();
        data_.spin();
        control.join();
    }
    void cancel() {
        data_.cancel();
        control_.cancel();
    }
    // After spin_after returned
    void remove() {
        data_.remove_node(node_);
        control_.remove_callback_group(control_group_);
    }

private:
    rclcpp::node_interfaces::NodeBaseInterface::SharedPtr node_;
    rclcpp::CallbackGroup::SharedPtr control_group_;
    rclcpp::executors::SingleThreadedExecutor control_, data_;
};

}  // namespace

int main(int argc, char** argv) {
    std::string graph_path, box, expected_sha, child_target;
    bool autostart = false, child = false, exit_with_parent = false;
    fw::Profile profile = fw::Profile::dev;
    fw::Target target = fw::Target::real;
    std::string instance, runtime_dir;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--child" && i + 1 < argc) {  // internal: the inner process, with the outer process's socket
            child = true;
            outer_fd = std::atoi(argv[++i]);
        } else if (a == "--child-target" && i + 1 < argc) child_target = argv[++i];
        else if (a == "--graph" && i + 1 < argc) graph_path = argv[++i];
        else if (a == "--box" && i + 1 < argc) box = argv[++i];
        else if (a == "--autostart") autostart = true;
        else if (a == "--exit-with-parent") exit_with_parent = true;  // the inner process watches the outer one anyway
        else if (a == "--graph-sha256" && i + 1 < argc) expected_sha = argv[++i];
        else if (a == "--profile" && i + 1 < argc) {
            const std::string p = argv[++i];
            if (p != "dev" && p != "prod") {
                std::fprintf(stderr, "error: fw_container: --profile is dev or prod, not '%s'\n", p.c_str());
                return usage();
            }
            profile = p == "prod" ? fw::Profile::prod : fw::Profile::dev;
        } else if (a == "--target" && i + 1 < argc) {  // sim-protocol.md
            const std::string t = argv[++i];
            if (t != "real" && t != "sim") {
                std::fprintf(stderr, "error: fw_container: --target is real or sim, not '%s'\n", t.c_str());
                return usage();
            }
            target = t == "sim" ? fw::Target::sim : fw::Target::real;
        } else if (a == "--instance" && i + 1 < argc) {
            instance = argv[++i];  // empty: the world's only robot of the graph's kind
        } else if (a == "--runtime-dir" && i + 1 < argc) {
            runtime_dir = argv[++i];          // empty: resolve via FW_RUNTIME_DIR or default
        } else if (a == "--ros-args") break;  // ROS arguments follow (remapping, log level)
        else return usage();
    }
    if (graph_path.empty() || box.empty()) return usage();
    if (!child) return supervise(argc, argv, graph_path, box, autostart, exit_with_parent);
    fcntl(outer_fd, F_SETFD, FD_CLOEXEC);  // not inherited by what this process starts (fw_agent, ros2 tools)
    std::signal(SIGPIPE, SIG_IGN);         // a write to a gone outer process fails instead
    if (::pipe(stop_pipe) != 0) {
        std::fprintf(stderr, "error: fw_container: pipe: %s\n", std::strerror(errno));
        return 1;
    }
    for (int fd : stop_pipe) {
        fcntl(fd, F_SETFD, FD_CLOEXEC);
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    }
    std::thread([] {  // the outer process is gone (even SIGKILLed): stop in order, as on SIGTERM
        char c;
        while (read(outer_fd, &c, 1) != 0 && errno == EINTR) {}
        request_stop();
    })
        .detach();
    autostart = child_target == "active" || child_target == "inactive";
    const bool activate = child_target == "active";

    auto parsed = fw::parse_graph_file(graph_path);
    // The graph file's warnings: fw launch (FW_LAUNCH_PID) said them once before it started the boxes
    if (!std::getenv("FW_LAUNCH_PID")) print_all("warning: ", parsed.warnings);
    print_all("error: ", parsed.errors);
    if (!parsed.graph) return 1;
    const auto& gf = *parsed.graph;
    if (!expected_sha.empty() && expected_sha != gf.sha256) {
        std::fprintf(stderr,
                     "error: %s changed since its launch file was generated; regenerate it with "
                     "`fw launch %s`\n",
                     graph_path.c_str(), graph_path.c_str());
        return 1;
    }
    if (gf.ros_distro != FW_ROS_DISTRO) {
        std::fprintf(stderr, "error: %s: ros_distro '%s', but this fw_container is built for '%s'\n",
                     graph_path.c_str(), gf.ros_distro.c_str(), FW_ROS_DISTRO);
        return 1;
    }
    if (!gf.spec.boxes.count(box)) {
        std::fprintf(stderr, "error: %s: no box '%s' in the graph\n", graph_path.c_str(), box.c_str());
        return 1;
    }
    const auto index = fw::read_package_index();
    auto errors = index.errors;
    const auto load = fw::load_graph_libraries(index, gf.spec);
    errors.insert(errors.end(), load.begin(), load.end());
    print_all("error: ", errors);
    if (!errors.empty()) return 1;

    // Our own signal handling: a signal asks for an orderly stop (deactivate drains within stop_timeout)
    rclcpp::init(argc, argv, rclcpp::InitOptions(), rclcpp::SignalHandlerOptions::None);
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);

    auto spec = gf.spec;
    spec.profile = profile;
    spec.target = target;
    spec.runtime_root = fw::resolve_runtime_dir(gf.project_root, runtime_dir);
    if (!spec.runtime_root.empty() && spec.runtime_root != gf.project_root) {
        std::string rt_err;
        if (!fw::ensure_writable_runtime_dir(spec.runtime_root, rt_err)) {
            std::fprintf(stderr, "error: fw_container: %s\n", rt_err.c_str());
            rclcpp::shutdown();
            return 1;
        }
        // Copy the config:// files it uses before their first write: hot reload and commit never touch the install
        for (const auto& e : spec.edges) {
            if (e.scope.overrides.rfind("config://", 0) == 0) {  // a sub-graph instance's overrides file
                std::string rel = e.scope.overrides.substr(9), seed_err;
                rel.resize(std::min(rel.size(), rel.find('#')));
                if (!fw::seed_runtime_file(gf.project_root, spec.runtime_root, "config", rel, seed_err)) {
                    std::fprintf(stderr, "error: fw_container: %s\n", seed_err.c_str());
                    rclcpp::shutdown();
                    return 1;
                }
            }
            if (!e.scope.package_root.empty()) continue;  // an installed sub-graph's config is its package's, read-only
            for (const std::string* ep : {&e.from, &e.to}) {
                if (ep->rfind("config://", 0) != 0) continue;
                std::string rel = ep->substr(9);
                const auto cut = rel.find_first_of("#:");
                if (cut != std::string::npos) rel.resize(cut);
                std::string seed_err;
                if (!fw::seed_runtime_file(gf.project_root, spec.runtime_root, "config", rel, seed_err)) {
                    std::fprintf(stderr, "error: fw_container: %s\n", seed_err.c_str());
                    rclcpp::shutdown();
                    return 1;
                }
            }
        }
    }
    std::unique_ptr<fw::ros::SimWorld> world;  // the sim target's world (sim-protocol.md)
    rclcpp::NodeOptions options;
    if (target == fw::Target::sim) {  // sim-protocol.md: the world's time, and the robot's namespace
        if (!spec.sim) {
            std::fprintf(stderr,
                         "error: %s: --target sim: the graph has no sim target (sim:, or a block bound to the "
                         "world; its robot in robots: <name>: { kind, path })\n",
                         graph_path.c_str());
            rclcpp::shutdown();
            return 1;
        }
        if (!instance.empty() && spec.sim_robot()) spec.sim_robot()->instance = instance;
        spec.use_sim_time = true;
        world = std::make_unique<fw::ros::SimWorld>(spec, box);
        if (auto why = world->connect(spec); !why.empty()) {
            std::fprintf(stderr, "error: box '%s' cannot start in the simulated world: %s\n", box.c_str(), why.c_str());
            world.reset();
            rclcpp::shutdown();
            return 1;
        }
        // The robot's namespace: the bridges' topics are relative to it, and the same graph runs once per robot
        options.arguments({"--ros-args", "-r", "__ns:=/" + spec.sim_robot()->instance});  // connect: there is one
    } else if (!instance.empty()) {
        std::fprintf(
            stderr,
            "error: fw_container: --instance names a robot in the simulated world; it goes with --target sim\n");
        rclcpp::shutdown();
        return 1;
    }
    options.parameter_overrides({rclcpp::Parameter("use_sim_time", spec.use_sim_time)});
    // Lockstep: the box's time is the world's step, moved once the step's data arrived (sim-protocol.md)
    const bool lockstep = world && spec.sim->mode == fw::SimSpec::Mode::lockstep;
    std::set<std::string> bridges;
    for (const auto& b : spec.blocks)
        if (!b.sim.empty()) bridges.insert(b.name);
    const auto step_timeout = lockstep ? spec.sim->step_timeout : fw::Duration{};
    auto step_clock = lockstep ? std::make_shared<fw::ros::StepClock>() : nullptr;
    auto node = lockstep ? std::make_shared<fw::ros::BoxNode>(std::move(spec), box, options, step_clock)
                         : std::make_shared<fw::ros::BoxNode>(std::move(spec), box, options);
    if (world) {
        world->hello(node->get_node_base_interface()->get_fully_qualified_name());
        if (auto why = world->mode_taken(); !why.empty()) {  // the world runs in the mode of the launch that connects
            std::fprintf(stderr, "error: box '%s' cannot run in the simulated world: %s\n", box.c_str(), why.c_str());
            world.reset();
            rclcpp::shutdown();
            return 1;
        }
    }
    if (lockstep)
        world->start_lockstep(
            node->box(), step_clock, bridges, step_timeout, [n = node.get()] { return n->receivers_missing(); },
            [n = node.get()](std::size_t i) { return n->ros_input_publishers(i); });
    {
        // The whole graph: its errors stop the box here; its warnings are said once, by configure
        // (in the box's log, only this box's own when fw launch started it)
        const auto report = node->box().validate();
        print_all("error: ", report.errors);
        if (!report.ok()) {
            node.reset();
            rclcpp::shutdown();
            return 1;
        }
    }

    // fw_agent: made sure to run, for online parameter changes and crash supervision
    std::error_code absolute_error;
    // The launch's session folder (FW_SESSION), told to the agent so the editor and viewer show where it records
    //
    std::string session_folder;
    if (const char* id = std::getenv("FW_SESSION"); id && *id) {
        const std::string root = spec.runtime_root.empty() ? gf.project_root : spec.runtime_root;
        session_folder = (std::filesystem::path(root) / "out" / "runs" / id).string();
    }
    auto agent = std::make_unique<fw::AgentLink>(
        box, [&node](const std::string& path) { node->box().reload_file(path); },
        fw::BoxControl{std::filesystem::weakly_canonical(graph_path, absolute_error).string(), gf.sha256, &node->box(),
                       &fw::ros::message_definition, session_folder});

    // The executor's threads take the box priority: they are started from a thread that applied it
    BoxExecutors exec(node->get_node_base_interface());
    std::promise<void> executor_ready;
    const auto& priority = gf.spec.boxes.at(box).priority;
    std::string priority_error;  // written before priority_failed is set
    std::atomic<bool> priority_failed{false};
    std::thread spin([&] {
        if (priority.set()) priority_error = fw::apply_priority(priority);
        if (!priority_error.empty()) {
            priority_failed = true;
            executor_ready.set_value();
            return;
        }
        exec.spin_after([&] { executor_ready.set_value(); });
    });
    executor_ready.get_future().wait();  // all executor threads exist before the box configures
    node->set_stop_check([] { return stop_requested.load(); });

    int code = 0;
    if (autostart) {
        if (node->configure().id() != State::PRIMARY_STATE_INACTIVE ||
            (activate && node->activate().id() != State::PRIMARY_STATE_ACTIVE)) {
            if (!stop_requested) {  // asked to stop while a job waited for its receivers: not an error
                std::fprintf(stderr, "error: box '%s' did not start (see the log above)\n", box.c_str());
                code = 1;
            }
            stop_requested = true;
        }
        if (world && activate && !stop_requested && lockstep && !world->has_step(std::chrono::seconds(5))) {
            std::fprintf(stderr,
                         "error: box '%s' cannot run in the simulated world: no step for 5 s: the world does "
                         "not run in lockstep\n",
                         box.c_str());
            code = 1;
            stop_requested = true;
        }
        if (world && activate && !stop_requested && !lockstep)  // realtime: fw's timing moves with the world's /clock
            if (auto why = world->clock_moves(); !why.empty()) {
                std::fprintf(stderr, "error: box '%s' cannot run in the simulated world: %s\n", box.c_str(),
                             why.c_str());
                code = 1;
                stop_requested = true;
            }
    }
    // The world starting over (sim-protocol.md, reset and start): its control messages wake the loop below
    bool sim_was_active = false;  // active when the reset came: activated again at its start
    if (world)
        world->on_control([] {
            if (stop_pipe[1] >= 0) (void)!::write(stop_pipe[1], "c", 1);
        });
    const bool job = gf.spec.mode == fw::Mode::job;
    bool job_done = false;
    std::uint8_t told = 0;
    std::string restart_to;  // the process restarts into this state
    // A stop is seen at once; the rest is looked at every 250 ms (what the outer process is told, a restart),
    // a job's end every 50 ms
    while (!stop_requested && rclcpp::ok() && !priority_failed) {
        wait_stop(job ? 50 : 250);
        while (world && !stop_requested) {
            const auto ctl = world->next_control();
            if (!ctl) break;
            if (ctl->op == fw::ros::SimWorld::Control::Op::reset) {
                // Stop as a deactivate does: the actuators' SAFE_STOP values reach the world, then tell it so
                sim_was_active = node->get_current_state().id() == State::PRIMARY_STATE_ACTIVE;
                std::fprintf(stderr, "[fw:%s] the simulated world starts over (epoch %lld): stopping\n", box.c_str(),
                             static_cast<long long>(ctl->epoch));
                if (sim_was_active && node->deactivate().id() != State::PRIMARY_STATE_INACTIVE)
                    std::fprintf(stderr, "error: box '%s' did not stop for the world's reset\n", box.c_str());
                if (node->box().state() != fw::LifecycleState::needs_restart) world->ready(ctl->epoch);
            } else if (sim_was_active) {
                sim_was_active = false;
                node->box().world_started_over();  // its data from before the reset is not this epoch's
                if (node->activate().id() != State::PRIMARY_STATE_ACTIVE) {
                    std::fprintf(stderr,
                                 "error: box '%s' did not start again after the world's reset (see the log above)\n",
                                 box.c_str());
                    code = 1;
                    stop_requested = true;
                } else {
                    std::fprintf(stderr, "[fw:%s] the simulated world started again (epoch %lld)\n", box.c_str(),
                                 static_cast<long long>(ctl->epoch));
                }
            }
        }
        if (const auto id = node->get_current_state().id(); id != told) {  // a lifecycle client may have changed it
            if (const char* s = state_name(id)) tell_outer(std::string("state ") + s);
            told = id;
        }
        if (node->box().state() == fw::LifecycleState::needs_restart) {  // a deactivate that did not stop in time
            restart_to = "inactive";
            break;
        }
        if (node->process_restart_needed() && told == State::PRIMARY_STATE_UNCONFIGURED) {  // RESTART_PROCESS
            restart_to = "unconfigured";
            break;
        }
        if (!job) continue;
        if (node->box().eos_done()) {  // every block ended: let the taps finish, then stop
            node->box().wait_idle(gf.spec.boxes.at(box).stop_timeout);
            job_done = true;
            break;
        }
        if (node->box().stats().box_message.rfind("stopped: ", 0) == 0) {  // on_error: stop_box ended the job
            std::fprintf(stderr, "error: box '%s' stopped before its end: %s\n", box.c_str(),
                         node->box().stats().box_message.c_str());
            code = 4;
            break;
        }
    }
    if (job_done) {
        for (const auto& h : node->box().stats().health)
            if (h.health == fw::Health::error) {
                std::fprintf(stderr, "error: block '%s' ended in error: %s\n", h.block.c_str(), h.message.c_str());
                code = 4;
            }
    }
    if (priority_failed) {
        std::fprintf(stderr, "error: box '%s': executor: priority: %s\n", box.c_str(), priority_error.c_str());
        code = 1;
    }

    // Orderly stop: deactivate (drains within stop_timeout), cleanup, shutdown
    if (node->get_current_state().id() == State::PRIMARY_STATE_ACTIVE &&
        node->box().state() == fw::LifecycleState::active)  // not after a deactivate that did not stop in time
        node->deactivate();
    if (!restart_to.empty()) {
        if (restart_to == "inactive")
            std::fprintf(stderr, "error: box '%s' did not stop within stop_timeout; the process is restarted\n",
                         box.c_str());
        tell_outer("restart " + restart_to);
        code = 3;
    }
    if (node->box().state() == fw::LifecycleState::needs_restart) {
        if (restart_to.empty())
            std::fprintf(stderr, "error: box '%s' did not stop within stop_timeout; the process must be restarted\n",
                         box.c_str());
        code = 3;
    } else if (restart_to.empty()) {
        if (node->get_current_state().id() == State::PRIMARY_STATE_INACTIVE) node->cleanup();
        node->shutdown();
    }
    // A process that restarts leaves its lifecycle state as it is: a shutdown would tell lifecycle clients
    // "finalized" for the moment before it ends, while the box comes back in the next process
    agent.reset();  // goodbye: a normal stop
    exec.cancel();
    spin.join();
    exec.remove();
    if (code == 3) {
        std::fflush(nullptr);
        std::_Exit(3);  // threads left behind cannot be joined: leave without running destructors
    }
    if (world) world->stop_lockstep();  // before the box it answers for goes
    node.reset();
    world.reset();  // bye
    rclcpp::shutdown();
    return code;
}
