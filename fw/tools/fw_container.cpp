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
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <optional>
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
#include "../src/memory.hpp"

namespace {

int usage() {
    std::fprintf(stderr,
                 "usage: fw_container --graph <file> --box <name> [--autostart] [--graph-sha256 <hex>] "
                 "[--profile dev|prod] [--target real|sim] [--instance <name>] [--runtime-dir <dir>] "
                 "[--exit-with-parent]\n");
    return 2;
}

// Prints an error line, in one write; false, so that a step can end with it
[[gnu::format(printf, 1, 2)]] bool fail(const char* format, ...) {
    va_list args, again;
    va_start(args, format);
    va_copy(again, args);
    std::string text(static_cast<std::size_t>(std::vsnprintf(nullptr, 0, format, args)), '\0');
    std::vsnprintf(text.data(), text.size() + 1, format, again);
    va_end(again);
    va_end(args);
    std::fputs(("error: " + text + "\n").c_str(), stderr);
    return false;
}

struct Options {
    std::string graph_path, box, expected_sha;
    std::string instance;     // the robot in the world; empty: the world's only robot of the graph's kind
    std::string runtime_dir;  // empty: FW_RUNTIME_DIR, or the default
    bool autostart = false, exit_with_parent = false;
    fw::Profile profile = fw::Profile::dev;
    fw::Target target = fw::Target::real;
    // The inner process's, from the outer one
    std::optional<int> outer_fd;
    std::string child_target;  // the lifecycle state to come up in
};

// nullopt, with the reason if there is one to give, when the command line is not one of ours
std::optional<Options> read_options(int argc, char** argv) {
    Options o;
    for (int i = 1; i < argc; ++i) {
        const std::string flag = argv[i];
        if (flag == "--ros-args") break;  // ROS arguments follow (remapping, log level)
        if (flag == "--autostart") {
            o.autostart = true;
            continue;
        }
        if (flag == "--exit-with-parent") {
            o.exit_with_parent = true;
            continue;
        }
        if (++i == argc) return std::nullopt;
        const std::string value = argv[i];
        if (flag == "--graph") o.graph_path = value;
        else if (flag == "--box") o.box = value;
        else if (flag == "--graph-sha256") o.expected_sha = value;
        else if (flag == "--instance") o.instance = value;
        else if (flag == "--runtime-dir") o.runtime_dir = value;
        else if (flag == "--child") o.outer_fd = std::atoi(value.c_str());
        else if (flag == "--child-target") o.child_target = value;
        else if (flag == "--profile") {
            if (value != "dev" && value != "prod") {
                fail("fw_container: --profile is dev or prod, not '%s'", value.c_str());
                return std::nullopt;
            }
            o.profile = value == "prod" ? fw::Profile::prod : fw::Profile::dev;
        } else if (flag == "--target") {
            if (value != "real" && value != "sim") {
                fail("fw_container: --target is real or sim, not '%s'", value.c_str());
                return std::nullopt;
            }
            o.target = value == "sim" ? fw::Target::sim : fw::Target::real;
        } else return std::nullopt;
    }
    if (o.graph_path.empty() || o.box.empty()) return std::nullopt;
    return o;
}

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

// How an inner process ended, and what it said on the socket
struct Ended {
    int status = 0;
    std::string last_state;  // its last stable lifecycle state
    std::string restart_to;  // the state to come back in, when it asked to be restarted (exit 3)
};

// Runs the inner process once, to its end; nullopt when it cannot be started
std::optional<Ended> run_inner(int argc, char** argv, const std::string& box, const std::string& target) {
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
        fail("fw_container: socketpair: %s", std::strerror(errno));
        return std::nullopt;
    }
    fcntl(sv[0], F_SETFD, FD_CLOEXEC);
    const std::string fd = std::to_string(sv[1]);
    std::vector<const char*> args = {argv[0], "--child", fd.c_str(), "--child-target", target.c_str()};
    for (int i = 1; i < argc; ++i) args.push_back(argv[i]);
    args.push_back(nullptr);
    const pid_t pid = fork();
    if (pid < 0) {
        fail("fw_container: fork: %s", std::strerror(errno));
        return std::nullopt;
    }
    if (pid == 0) {
        signal(SIGINT, SIG_DFL);
        signal(SIGTERM, SIG_DFL);
        execvp(argv[0], const_cast<char* const*>(args.data()));
        fail("fw_container: cannot run %s: %s", argv[0], std::strerror(errno));
        _exit(1);
    }
    close(sv[1]);
    child_pid = pid;
    if (outer_signal) kill(pid, outer_signal);  // a signal that came before the child existed

    // The inner process's lines: "state <s>" after each stable lifecycle state, "restart <s>" before exit 3
    Ended ended;
    ended.last_state = target;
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
                if (line.rfind("state ", 0) == 0) ended.last_state = line.substr(6);
                else if (line.rfind("restart ", 0) == 0) ended.restart_to = line.substr(8);
            }
        }
    });
    while (waitpid(pid, &ended.status, 0) < 0 && errno == EINTR) {}
    child_pid = 0;
    fw::ros::remove_shm_segments(box, pid);  // its shared memory links, however it ended
    reader.join();  // the socket closes with the child (anything it started closes inherited descriptors)
    close(sv[0]);
    return ended;
}

// The box's on_crash: whether a crash is answered by a restart, after its wait
class CrashPolicy {
public:
    // An unreadable graph runs once, and the inner process reports why
    CrashPolicy(const std::string& graph_path, std::string box) : box_(std::move(box)) {
        auto parsed = fw::parse_graph_file(graph_path);
        if (parsed.graph && parsed.graph->spec.boxes.count(box_)) spec_ = parsed.graph->spec.boxes.at(box_);
    }

    bool restart(const Ended& ended) {
        char what[96];
        describe(ended.status, what, sizeof what);
        if (!spec_.restart_on_crash)
            return fail("box '%s' crashed (%s); on_crash: report, it is not restarted", box_.c_str(), what);
        const auto now = std::chrono::steady_clock::now();
        if (spec_.restart_window)
            while (!crashes_.empty() && now - crashes_.front() > *spec_.restart_window) crashes_.pop_front();
        if (spec_.max_restarts && crashes_.size() >= *spec_.max_restarts)
            return fail("box '%s' crashed (%s) after %zu restart(s)%s; max_restarts reached, it is not restarted again",
                        box_.c_str(), what, crashes_.size(),
                        spec_.restart_window ? (" within " + seconds_text(*spec_.restart_window)).c_str() : "");
        const auto wait = spec_.restart_backoff.value_or(fw::Duration{});
        fail("box '%s' crashed (%s); restarting it in %s, back to %s", box_.c_str(), what, seconds_text(wait).c_str(),
             ended.last_state.c_str());
        if (!backoff(wait)) return false;
        crashes_.push_back(std::chrono::steady_clock::now());
        return true;
    }

private:
    const std::string box_;
    fw::BoxSpec spec_;
    std::deque<std::chrono::steady_clock::time_point> crashes_;  // within restart_window
};

int supervise(int argc, char** argv, const Options& o) {
    CrashPolicy policy(o.graph_path, o.box);
    struct sigaction sa{};
    sa.sa_handler = forward_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, nullptr);  // no SA_RESTART: waitpid returns, and is called again
    sigaction(SIGTERM, &sa, nullptr);
#ifdef __linux__
    // The launcher ending sends us SIGTERM, which stops the inner process in order (forward_signal). It is asked for
    // after the handler is set: a SIGTERM before it would end us without stopping the box. A launcher already gone
    // (we were reparented before the request) is not noticed; ros2 launch only ends after its processes started.
    if (o.exit_with_parent) prctl(PR_SET_PDEATHSIG, SIGTERM);
#endif
    for (std::string target = o.autostart ? "active" : "unconfigured";;) {
        const auto ended = run_inner(argc, argv, o.box, target);
        if (!ended) return 1;
        const bool exited = WIFEXITED(ended->status);
        const int code = exited ? WEXITSTATUS(ended->status) : 0;
        if (outer_signal) return exited ? code : 5;  // an orderly stop was asked: never restart
        if (exited && (code == 0 || code == 1 || code == 2 || code == 4)) return code;
        if (exited && code == 3) {
            if (ended->restart_to.empty()) return 3;
            std::fprintf(stderr, "fw_container: box '%s': restarting the process (it comes back %s)\n", o.box.c_str(),
                         ended->restart_to.c_str());
            target = ended->restart_to;
        } else {  // a crash
            if (!policy.restart(*ended)) return 5;
            target = ended->last_state;
        }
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

// The inner process: one box, from the graph file to its orderly stop
class BoxProcess {
public:
    explicit BoxProcess(Options options) : o_(std::move(options)) {}

    int run(int argc, char** argv) {
        if (!read_graph()) return 1;
        // Our own signal handling: a signal asks for an orderly stop (deactivate drains within stop_timeout)
        rclcpp::init(argc, argv, rclcpp::InitOptions(), rclcpp::SignalHandlerOptions::None);
        std::signal(SIGINT, on_signal);
        std::signal(SIGTERM, on_signal);
        if (!prepare_runtime_folder() || !join_world() || !make_node()) {
            leave_ros();
            return 1;
        }
        link_agent();
        start_executors();
        if (o_.child_target == "active" || o_.child_target == "inactive") bring_up(o_.child_target == "active");
        if (world_)  // its control messages wake watch()
            world_->on_control([] {
                if (stop_pipe[1] >= 0) (void)!::write(stop_pipe[1], "c", 1);
            });
        watch();
        return stop();
    }

private:
    // The graph file, what this fw_container can run, and the block libraries it uses
    bool read_graph() {
        auto parsed = fw::parse_graph_file(o_.graph_path);
        // The graph file's warnings: fw launch (FW_LAUNCH_PID) said them once before it started the boxes
        if (!std::getenv("FW_LAUNCH_PID")) print_all("warning: ", parsed.warnings);
        print_all("error: ", parsed.errors);
        if (!parsed.graph) return false;
        graph_ = std::move(*parsed.graph);
        const char* path = o_.graph_path.c_str();
        if (!o_.expected_sha.empty() && o_.expected_sha != graph_.sha256)
            return fail("%s changed since its launch file was generated; regenerate it with `fw launch %s`", path,
                        path);
        if (graph_.ros_distro != FW_ROS_DISTRO)
            return fail("%s: ros_distro '%s', but this fw_container is built for '%s'", path, graph_.ros_distro.c_str(),
                        FW_ROS_DISTRO);
        if (!graph_.spec.boxes.count(o_.box)) return fail("%s: no box '%s' in the graph", path, box_name());
        const auto index = fw::read_package_index();
        auto errors = index.errors;
        const auto load = fw::load_graph_libraries(index, graph_.spec);
        errors.insert(errors.end(), load.begin(), load.end());
        print_all("error: ", errors);
        spec_ = graph_.spec;
        spec_.profile = o_.profile;
        spec_.target = o_.target;
        return errors.empty();
    }

    // Where the run writes, when it is not the project itself. The config:// files it uses are copied there before
    // their first write: hot reload and commit never touch the install
    bool prepare_runtime_folder() {
        spec_.runtime_root = fw::resolve_runtime_dir(graph_.project_root, o_.runtime_dir);
        if (spec_.runtime_root.empty() || spec_.runtime_root == graph_.project_root) return true;
        std::string why;
        if (!fw::ensure_writable_runtime_dir(spec_.runtime_root, why)) return fail("fw_container: %s", why.c_str());
        // The file of a config:// URI, which ends at one of `ends`
        const auto seed = [&](const std::string& uri, const char* ends) {
            if (uri.rfind("config://", 0) != 0) return true;
            const std::string file = uri.substr(9);
            return fw::seed_runtime_file(graph_.project_root, spec_.runtime_root, "config",
                                         file.substr(0, file.find_first_of(ends)), why) ||
                   fail("fw_container: %s", why.c_str());
        };
        for (const auto& e : spec_.edges) {
            if (!seed(e.scope.overrides, "#")) return false;  // a sub-graph instance's overrides file
            if (!e.scope.package_root.empty()) continue;  // an installed sub-graph's config is its package's, read-only
            if (!seed(e.from, "#:") || !seed(e.to, "#:")) return false;
        }
        return true;
    }

    // --target sim (sim-protocol.md): the world's time, and the robot's namespace
    bool join_world() {
        if (o_.target != fw::Target::sim) {
            if (o_.instance.empty()) return true;
            return fail("fw_container: --instance names a robot in the simulated world; it goes with --target sim");
        }
        if (!spec_.sim)
            return fail(
                "%s: --target sim: the graph has no sim target (sim:, or a block bound to the world; its robot "
                "in robots: <name>: { kind, path })",
                o_.graph_path.c_str());
        if (!o_.instance.empty() && spec_.sim_robot()) spec_.sim_robot()->instance = o_.instance;
        spec_.use_sim_time = true;
        world_ = std::make_unique<fw::ros::SimWorld>(spec_, o_.box);
        if (auto why = world_->connect(spec_); !why.empty())
            return fail("box '%s' cannot start in the simulated world: %s", box_name(), why.c_str());
        lockstep_ = spec_.sim->mode == fw::SimSpec::Mode::lockstep;
        return true;
    }

    bool make_node() {
        rclcpp::NodeOptions options;
        // The bridges' topics are relative to the robot's namespace, and the same graph runs once per robot
        if (world_) options.arguments({"--ros-args", "-r", "__ns:=/" + spec_.sim_robot()->instance});
        options.parameter_overrides({rclcpp::Parameter("use_sim_time", spec_.use_sim_time)});
        // Lockstep: the box's time is the world's step, moved once the step's data arrived (sim-protocol.md)
        auto clock = lockstep_ ? std::make_shared<fw::ros::StepClock>() : nullptr;
        node_ = lockstep_ ? std::make_shared<fw::ros::BoxNode>(spec_, o_.box, options, clock)
                          : std::make_shared<fw::ros::BoxNode>(spec_, o_.box, options);
        if (world_) {
            world_->hello(node_->get_node_base_interface()->get_fully_qualified_name());
            if (auto why = world_->mode_taken();
                !why.empty())  // the world runs in the mode of the launch that connects
                return fail("box '%s' cannot run in the simulated world: %s", box_name(), why.c_str());
        }
        if (lockstep_) {
            std::set<std::string> bridges;
            for (const auto& b : spec_.blocks)
                if (!b.sim.empty()) bridges.insert(b.name);
            world_->start_lockstep(
                node_->box(), clock, bridges, spec_.sim->step_timeout,
                [n = node_.get()] { return n->receivers_missing(); },
                [n = node_.get()](std::size_t i) { return n->ros_input_publishers(i); });
        }
        // The whole graph: its errors stop the box here; its warnings are said once, by configure
        // (in the box's log, only this box's own when fw launch started it)
        const auto report = node_->box().validate();
        print_all("error: ", report.errors);
        return report.ok();
    }

    // fw_agent: made sure to run, for online parameter changes and crash supervision
    void link_agent() {
        // The launch's session folder (FW_SESSION): the editor and the viewer show where it records
        std::string session;
        if (const char* id = std::getenv("FW_SESSION"); id && *id) {
            const std::string& root = spec_.runtime_root.empty() ? graph_.project_root : spec_.runtime_root;
            session = (std::filesystem::path(root) / "out" / "runs" / id).string();
        }
        std::error_code ignored;
        agent_ = std::make_unique<fw::AgentLink>(
            o_.box, [this](const std::string& path) { node_->box().reload_file(path); },
            fw::BoxControl{std::filesystem::weakly_canonical(o_.graph_path, ignored).string(), graph_.sha256,
                           &node_->box(), &fw::ros::message_definition, session});
    }

    // The executors' threads take the box priority: they are started from a thread that applied it. All of them exist
    // before the box configures
    void start_executors() {
        executors_ = std::make_unique<BoxExecutors>(node_->get_node_base_interface());
        std::promise<void> ready;
        spin_ = std::thread([&] {
            const auto& priority = graph_.spec.boxes.at(o_.box).priority;
            if (priority.set()) priority_error_ = fw::apply_priority(priority);
            if (!priority_error_.empty()) {
                priority_failed_ = true;
                ready.set_value();
                return;
            }
            executors_->spin_after([&] { ready.set_value(); });
        });
        ready.get_future().wait();
        node_->set_stop_check([] { return stop_requested.load(); });
    }

    // Configured, and activated; a failure ends the process
    void bring_up(bool activate) {
        if (node_->configure().id() != State::PRIMARY_STATE_INACTIVE ||
            (activate && node_->activate().id() != State::PRIMARY_STATE_ACTIVE)) {
            // Asked to stop while a job waited for its receivers: not an error
            if (!stop_requested) give_up("box '%s' did not start (see the log above)", box_name());
            stop_requested = true;
        }
        if (!world_ || !activate || stop_requested) return;
        if (lockstep_) {
            if (!world_->has_step(std::chrono::seconds(5)))
                give_up(
                    "box '%s' cannot run in the simulated world: no step for 5 s: the world does not run in "
                    "lockstep",
                    box_name());
        } else if (auto why = world_->clock_moves(); !why.empty()) {  // fw's timing moves with the world's /clock
            give_up("box '%s' cannot run in the simulated world: %s", box_name(), why.c_str());
        }
    }

    // Until a stop, a job's end, or a reason to restart the process. A stop is seen at once; the rest is looked at
    // every 250 ms, a job's end every 50 ms
    void watch() {
        const bool job = graph_.spec.mode == fw::Mode::job;
        while (!stop_requested && rclcpp::ok() && !priority_failed_) {
            wait_stop(job ? 50 : 250);
            if (world_) follow_world();
            tell_state();
            if (node_->box().state() == fw::LifecycleState::needs_restart) {  // a deactivate that did not stop in time
                restart_to_ = "inactive";
                return;
            }
            if (node_->process_restart_needed() && told_ == State::PRIMARY_STATE_UNCONFIGURED) {  // RESTART_PROCESS
                restart_to_ = "unconfigured";
                return;
            }
            if (job && job_ended()) return;
        }
        if (priority_failed_) give_up("box '%s': executor: priority: %s", box_name(), priority_error_.c_str());
    }

    // The world starting over (sim-protocol.md, reset and start)
    void follow_world() {
        while (!stop_requested) {
            const auto control = world_->next_control();
            if (!control) return;
            const auto epoch = static_cast<long long>(control->epoch);
            if (control->op == fw::ros::SimWorld::Control::Op::reset) {
                // Stop as a deactivate does: the actuators' SAFE_STOP values reach the world, then tell it so
                resume_ = lifecycle_state() == State::PRIMARY_STATE_ACTIVE;
                std::fprintf(stderr, "[fw:%s] the simulated world starts over (epoch %lld): stopping\n", box_name(),
                             epoch);
                if (resume_ && node_->deactivate().id() != State::PRIMARY_STATE_INACTIVE)
                    fail("box '%s' did not stop for the world's reset", box_name());
                if (node_->box().state() != fw::LifecycleState::needs_restart) world_->ready(control->epoch);
            } else if (resume_) {
                resume_ = false;
                node_->box().world_started_over();  // its data from before the reset is not this epoch's
                if (node_->activate().id() != State::PRIMARY_STATE_ACTIVE)
                    give_up("box '%s' did not start again after the world's reset (see the log above)", box_name());
                else
                    std::fprintf(stderr, "[fw:%s] the simulated world started again (epoch %lld)\n", box_name(), epoch);
            }
        }
    }

    // The outer process knows each stable state, to come back to it; a lifecycle client may have changed it
    void tell_state() {
        const auto id = lifecycle_state();
        if (id == told_) return;
        if (const char* s = state_name(id)) tell_outer(std::string("state ") + s);
        told_ = id;
    }

    bool job_ended() {
        auto& box = node_->box();
        if (box.eos_done()) {  // every block ended: let the taps finish, then stop
            box.wait_idle(graph_.spec.boxes.at(o_.box).stop_timeout);
            for (const auto& h : box.stats().health)
                if (h.health == fw::Health::error) {
                    fail("block '%s' ended in error: %s", h.block.c_str(), h.message.c_str());
                    code_ = 4;
                }
            return true;
        }
        const std::string message = box.stats().box_message;
        if (message.rfind("stopped: ", 0) != 0) return false;
        fail("box '%s' stopped before its end: %s", box_name(), message.c_str());  // on_error: stop_box
        code_ = 4;
        return true;
    }

    // Orderly stop: deactivate (drains within stop_timeout), cleanup, shutdown. The exit code
    int stop() {
        if (lifecycle_state() == State::PRIMARY_STATE_ACTIVE &&
            node_->box().state() == fw::LifecycleState::active)  // not after a deactivate that did not stop in time
            node_->deactivate();
        const bool stuck = node_->box().state() == fw::LifecycleState::needs_restart;
        if (!restart_to_.empty()) {
            if (restart_to_ == "inactive")
                fail("box '%s' did not stop within stop_timeout; the process is restarted", box_name());
            tell_outer("restart " + restart_to_);
        } else if (stuck) {
            fail("box '%s' did not stop within stop_timeout; the process must be restarted", box_name());
        } else {
            if (lifecycle_state() == State::PRIMARY_STATE_INACTIVE) node_->cleanup();
            node_->shutdown();
        }
        // A process that restarts leaves its lifecycle state as it is: a shutdown would tell lifecycle clients
        // "finalized" for the moment before it ends, while the box comes back in the next process
        agent_.reset();  // goodbye: a normal stop
        executors_->cancel();
        spin_.join();
        executors_->remove();
        if (stuck || !restart_to_.empty()) {
            std::fflush(nullptr);
            std::_Exit(3);  // threads left behind cannot be joined: leave without running destructors
        }
        leave_ros();
        return code_;
    }

    void leave_ros() {
        if (world_ && lockstep_) world_->stop_lockstep();  // before the box it answers for goes
        executors_.reset();
        node_.reset();
        world_.reset();  // bye
        rclcpp::shutdown();
    }

    template <class... Args>
    void give_up(const char* format, Args... args) {
        fail(format, args...);
        code_ = 1;
        stop_requested = true;
    }

    std::uint8_t lifecycle_state() { return node_->get_current_state().id(); }
    const char* box_name() const { return o_.box.c_str(); }

    const Options o_;
    fw::GraphFile graph_;
    fw::GraphSpec spec_;  // the graph as this process runs it: profile, target, runtime folder, the world's robot
    std::unique_ptr<fw::ros::SimWorld> world_;  // the sim target's
    bool lockstep_ = false;
    bool resume_ = false;  // active when the world's reset came: activated again at its start
    std::shared_ptr<fw::ros::BoxNode> node_;
    std::unique_ptr<fw::AgentLink> agent_;
    std::unique_ptr<BoxExecutors> executors_;
    std::thread spin_;
    std::string priority_error_;  // written before priority_failed_ is set
    std::atomic<bool> priority_failed_{false};
    std::uint8_t told_ = 0;   // the lifecycle state the outer process knows
    std::string restart_to_;  // the process restarts into this state
    int code_ = 0;
};

// The inner process's own surroundings: the socket to the outer one, and the pipe a stop is seen on
bool watch_outer(int fd) {
    outer_fd = fd;
    fcntl(outer_fd, F_SETFD, FD_CLOEXEC);  // not inherited by what this process starts (fw_agent, ros2 tools)
    std::signal(SIGPIPE, SIG_IGN);         // a write to a gone outer process fails instead
    if (::pipe(stop_pipe) != 0) return fail("fw_container: pipe: %s", std::strerror(errno));
    for (int end : stop_pipe) {
        fcntl(end, F_SETFD, FD_CLOEXEC);
        fcntl(end, F_SETFL, fcntl(end, F_GETFL) | O_NONBLOCK);
    }
    std::thread([] {  // the outer process is gone (even SIGKILLed): stop in order, as on SIGTERM
        char c;
        while (read(outer_fd, &c, 1) != 0 && errno == EINTR) {}
        request_stop();
    })
        .detach();
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    auto options = read_options(argc, argv);
    if (!options) return usage();
    if (!options->outer_fd) return supervise(argc, argv, *options);
    fw::internal::keep_freed_memory();
    if (!watch_outer(*options->outer_fd)) return 1;
    return BoxProcess(std::move(*options)).run(argc, argv);
}
