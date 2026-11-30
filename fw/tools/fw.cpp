// The fw command line tool (§5): one executable, one subcommand per function.
//
//   fw manifest --package <pkg> --source-dir <dir> -o <file> <lib.so>...
//       The manifest of one package (§4.9), written by fw_add_blocks() after the build. Exits non-zero on any load
//       error (ABI mismatch, duplicate block names, dlopen failure), so the build fails.
//   fw manifest
//       All packages' manifests found through AMENT_PREFIX_PATH, as one document (the editor reads it).
//   fw check <graph> [--profile dev|prod]
//       Parses the graph file and runs the whole graph's load-time checks without starting anything. --profile:
//       also lists each cross-box connection's transport under that profile (§4.3 同機快速連線).
//       --json: the result for the editor; --stdin: the graph's text on stdin; --stdin-files: {"graph": text,
//       "files": {path under graphs/: text}} on stdin; --tree <tree.yaml>: parse a tree file alone (§4.13)
//   fw launch <graph> [-o <file>] [--no-run] [--profile dev|prod]
//       --profile (default dev, §4.3 同機快速連線) is the launch file's default for its launch argument profile.
//       Checks the graph as fw check does, writes its ROS 2 launch file and runs it with ros2 launch (--no-run: only
//       writes it). Without -o a run's file is .fw/launch/<the graph's folder in the project>/<name>.launch.py of
//       the project; with --no-run, or outside a project, it is <name>.launch.py next to the graph. Exits with the worst exit code of the boxes (0 when all
//       are 0).
//
//   fw scaffold <Name> --kind params|type [--field <name>:bool|int|double|string[=<default>]]... [--to <msg>] [--root <project>]
//       A struct of the project with what declares it: params/<name>.hpp with its FW_PARAMS (a field without a default
//       must be in the YAML), or types/<name>.hpp with its FW_REGISTER_TYPE as <package>/<Name>. It is in the
//       package's namespace and compiles as it is; RANGE, DESC, groups and fields of other types are added by hand.
//       A type --to a .msg crosses boxes (and the sim bridges) as that message: its header has the
//       rclcpp::TypeAdapter too, as --kind adapter writes it.
//
//   fw scaffold <Type> --kind adapter --to <msg> [--root <project>]
//       A rclcpp::TypeAdapter between a type of the project and a .msg (§4.5, plan isaac-sim D4):
//       types/<name>_ros.hpp, its two conversions to fill in, each with the fields of both sides as comments. The
//       type's own header includes it, and its FW_REGISTER_TYPE gets the message as the third argument, when that
//       registration starts a line and ends on it (as --kind type writes it); otherwise what to change there by hand
//       is printed.
//
//   fw new <name> [--path <dir>]
//       A new project (§5 project structure): an ament_cmake package with fw_add_blocks(), the fixed folders,
//       a runnable example (graphs/example.graph.yaml, graphs/example_job.graph.yaml) and the Claude Code skill
//       .claude/skills/fw/SKILL.md, which points to the documentation of this fw version (fw docs --path).
//
//   fw skill [--update [--root <project>]]
//       The Claude Code skill of this fw version (tools/templates/claude_skill.md); --update writes it to the
//       project's .claude/skills/fw/SKILL.md, replacing what an older fw new wrote.
//
//   fw docs [--path]
//       The folder of the user documentation of this fw version (en/ in English, the rest in Chinese): $FW_DOCS_DIR,
//       else share/fw/docs next to this executable's bin/, else the source tree's docs/ (a build tree's fw).
//
//   fw scaffold <name> --kind algorithm|driver|device|bt_action|bt_stateful|bt_condition
//               [--input <port>[=<type>][:trigger|latest|sync]]... [--output <port>[=<type>][:device]]... [--inout <port>[=<type>]]...
//               [--resource <port>[=<type>][:read|write]]... [--period <n>ns|us|ms|s] [--class] [--root <project>]
//               [--emergency <port>[=<type>]] [--watchdog <port>=<n>ns|us|ms|s]...
//       A block's source file with its registration (§4.9), under algorithms/<name>/ or drivers/<name>/; a file that
//       exists stays as it is. What it cannot know is written so that it does not compile; with every type known (fw
//       types: a header of this project's own types) and every role given, it compiles as it is (M6 / M8 supplement
//       B1). An input not given its role triggers when it is the only one or in a class. --period is an algorithm's
//       PERIOD when no input starts it, a class's ON_PERIOD, or a driver's loop. --class writes an algorithm as a
//       class: a handler per trigger input, one for the sync group and one for --period, each using every latest
//       input and resource. The bt_ kinds are BT leaves (§4.13): --input is latest, --inout is fw::InOut; a stateful
//       action is always a class. An algorithm with an :device output writes a device (an actuator, §4.7): it is a
//       class with an ON handler per trigger input, --emergency its ON_EMERGENCY, --watchdog a command port's
//       WATCHDOG, and a SAFE_STOP that EMITS its :device outputs (the stop values). A device (§4.7, devices/<name>/)
//       is a class: --output what it reads (ON_READ), each trigger --input what it writes (ON), :latest inputs its
//       parameters (ON_CONFIGURE opens it with them, ON_CLEANUP closes it); --period how often it reads outside a group.
//
//   fw types [--json] [--root <project>]
//       Every type a port can have, for the editor's type picker (§6 M6 / M8 supplement A1): fw's built-in types,
//       the fw types of the common .msg, the types the blocks of built packages use, and the .msg types of the ROS
//       environment (share/<pkg>/msg under AMENT_PREFIX_PATH). Each with its group, its .msg form (none: it cannot
//       cross boxes), and its C++ name and header when known; a type of this project's package has its header only
//       when it is registered in a header file.
//
//   fw bt import <file.xml> <dir> [--force] [--json]
//   fw bt export <tree.yaml> [-o <file.xml>] [--json]
//       BT.CPP XML (BTCPP_format 4) to tree files under <dir> (in the project's graphs/), and a tree file with its
//       SubTrees to one XML document (§4.13, M8 S5).

#include <fcntl.h>
#include <spawn.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include <yaml-cpp/yaml.h>

#ifdef FW_WITH_ROS_WRITERS
#include <rclcpp/rclcpp.hpp>

#include "fw/ros/fs_writers.hpp"
#include "fw/ros/sim_world.hpp"
#endif
#include "fw/agent.hpp"
#include "fw/container.hpp"
#include "fw/data_file.hpp"
#include "fw/graph_file.hpp"
#include "fw/launch_file.hpp"
#include "fw/loader.hpp"
#include "fw/manifest.hpp"
#include "fw/package_index.hpp"
#include "fw/registry.hpp"
#include "fw/robot_file.hpp"
#include "fw/robot_hardware.hpp"
#include "fw/sim_protocol.hpp"
#include "fw/tree_file.hpp"
#include "../src/bt_xml.hpp"
#include "../src/rec.hpp"
#include "../src/text.hpp"

extern char** environ;

namespace {

using fw::internal::joined;
using fw::internal::read_text;
using fw::internal::strings_json;

int usage() {
    std::fprintf(stderr,
                 "usage: fw manifest --package <pkg> [--source-dir <dir>] [--install-dir <dir>] -o <file> <lib.so>...\n"
                 "       fw manifest\n"
                 "       fw check [--json [--stdin | --stdin-files]] [--profile dev|prod] [--target real|sim] <graph>\n"
                 "       fw check --json [--stdin-files] --tree <tree.yaml>\n"
                 "       fw launch <graph> [-o <file>] [--no-run] [--profile dev|prod] [--target real|sim] [--instance <name>]\n"
                 "       fw sim world [<graph>] [--instance <name>] [--timeout <s>] [--json]   (the simulated world, and whether\n"
                 "                    the graph may run in it; starts nothing)\n"
                 "       fw new <name> [--path <dir>]\n"
                 "       fw docs [--path]                         (the documentation of this fw version)\n"
                 "       fw robots root [<host folder> | --json] [--root <project>]   (the robot repositories, at %s in the dev container)\n"
                 "       fw skill [--update [--root <project>]]   (the Claude Code skill; --update writes it to the project)\n"
                 "       fw scaffold <name> --kind algorithm|driver|device|bt_action|bt_stateful|bt_condition\n"
                 "                   [--input <port>[=<type>][:trigger|latest|sync]]... [--output <port>[=<type>][:device]]...\n"
                 "                   [--inout <port>[=<type>]]... [--resource <port>[=<type>][:read|write]]... [--period <n>ns|us|ms|s]\n"
                 "                   [--class] [--root <project>] [--emergency <port>[=<type>]] [--watchdog <port>=<n>ns|us|ms|s]...\n"
                 "       fw scaffold <Name> --kind params|type [--field <name>:bool|int|double|string[=<default>]]... [--to <msg>] [--root <project>]\n"
                 "       fw scaffold <Type> --kind adapter --to <msg> [--root <project>]   (a TypeAdapter: the type crosses as the .msg)\n"
                 "       fw types [--json] [--root <project>]\n"
                 "       fw bt import <file.xml> <dir under graphs/> [--force] [--json]\n"
                 "       fw bt export <tree.yaml> [-o <file.xml>] [--json]\n"
                 "       fw bt trace <file.mcap> [--block <name>] [--at <seconds>] [--json]\n"
                 "       fw rec list|show|note|recover|rm|prune ...   (fw rec for its usage)\n"
                 "       fw params set config://<file>#/<key> <value>   (YAML: 2.5, true, [1, 2], \"text\")\n"
                 "       fw params diff|commit|discard [--group <g>] [config://<file>[#/<scope>]]\n"
                 "       fw data backups data://<file>\n"
                 "       fw data restore data://<file> --backup <n>   (n from fw data backups; the boxes using it are stopped)\n"
                 "         (options: --root <project>; default: the package.xml above this folder)\n",
                 fw::sim_protocol::robots_root);
    return 2;
}

void print_all(const char* prefix, const std::vector<std::string>& lines) {
    for (const auto& l : lines) std::fprintf(stderr, "%s%s\n", prefix, l.c_str());
}

int merged() {
    const auto idx = fw::read_package_index();
    print_all("fw manifest: ", idx.errors);
    if (!idx.errors.empty()) return 1;
    std::fputs(fw::merged_manifest(idx).c_str(), stdout);
    return 0;
}

// ros2 launch as a child (its own process group: a terminal's Ctrl-C reaches it once, through us). Every box
// writes its exit code to FW_LAUNCH_STATUS; we exit with the worst (ros2 launch itself exits 0, §5 fw launch).
std::atomic<pid_t> launch_child{0};  // read by the signal handler

// Every stop reaches ros2 launch as SIGINT: SIGTERM, and SIGHUP (the terminal closed, an ssh session lost) too.
// ros2 launch stops its processes in order only on SIGINT; on SIGTERM it ends at once and leaves them running.
void forward_signal(int) {
    if (launch_child > 0) kill(launch_child, SIGINT);
}

int run_launch(const std::string& file) {
    char status_path[] = "/tmp/fw-launch-status-XXXXXX";
    const int fd = mkstemp(status_path);
    if (fd < 0) {
        std::fprintf(stderr, "fw launch: cannot create a status file: %s\n", std::strerror(errno));
        return 1;
    }
    close(fd);
    setenv("FW_LAUNCH_STATUS", status_path, 1);
    setenv("FW_LAUNCH_PID", std::to_string(getpid()).c_str(), 1);  // the boxes report it: the editor stops us by it (§4.9)
    // --noninteractive: at a terminal, ros2 launch takes a Ctrl-C as already delivered to its processes by the
    // terminal and sends them nothing until its timeout. Here they are in its group, not the terminal's, and the
    // SIGINT is the one we forward, so it has to pass it on.
    const char* args[] = {"ros2", "launch", "--noninteractive", file.c_str(), nullptr};
    // The child gets SIGINT / SIGTERM back at their defaults (a shell starts background jobs with SIGINT ignored,
    // and ros2 launch (Python) would then ignore the forwarded stop) and its own process group.
    int e = 0;
#ifdef __linux__
    // fork, not posix_spawn: the child asks for SIGINT when we die, so a SIGKILLed fw launch (which forwards
    // nothing) does not leave the graph running. Only async-signal-safe calls before the exec.
    const pid_t parent = getpid();
    int report[2] = {-1, -1};  // the exec's errno, when it failed; closed by a successful exec
    if (pipe2(report, O_CLOEXEC) != 0) e = errno;
    if (e == 0) {
        launch_child = fork();
        if (launch_child < 0) {
            e = errno;
            launch_child = 0;
        } else if (launch_child == 0) {
            setpgid(0, 0);
            std::signal(SIGINT, SIG_DFL);
            std::signal(SIGTERM, SIG_DFL);
            prctl(PR_SET_PDEATHSIG, SIGINT);
            if (getppid() != parent) _exit(0);  // we died before the request took effect
            execvp("ros2", const_cast<char* const*>(args));
            const int err = errno;
            (void)!write(report[1], &err, sizeof err);
            _exit(127);
        } else {
            close(report[1]);
            int err = 0;
            ssize_t n;
            while ((n = read(report[0], &err, sizeof err)) < 0 && errno == EINTR) {
            }
            close(report[0]);
            if (n == static_cast<ssize_t>(sizeof err)) {
                e = err;
                while (waitpid(launch_child, nullptr, 0) < 0 && errno == EINTR) {
                }
                launch_child = 0;
            }
        }
    }
#else
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    sigset_t defaults;
    sigemptyset(&defaults);
    sigaddset(&defaults, SIGINT);
    sigaddset(&defaults, SIGTERM);
    posix_spawnattr_setsigdefault(&attr, &defaults);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_SETSIGDEF);
    posix_spawnattr_setpgroup(&attr, 0);
    pid_t spawned = 0;
    e = posix_spawnp(&spawned, "ros2", nullptr, &attr, const_cast<char* const*>(args), environ);
    if (e == 0) launch_child = spawned;
    posix_spawnattr_destroy(&attr);
#endif
    if (e != 0) {
        std::remove(status_path);
        std::fprintf(stderr, "fw launch: cannot run ros2 launch (%s); source the ROS 2 setup, or run the file with "
                             "ros2 launch yourself\n", std::strerror(e));
        return 1;
    }
    std::signal(SIGINT, forward_signal);
    std::signal(SIGTERM, forward_signal);
    // Started with SIGHUP ignored (nohup): it stays ignored, the graph is meant to outlive the terminal
    if (std::signal(SIGHUP, forward_signal) == SIG_IGN) std::signal(SIGHUP, SIG_IGN);
    int st = 0;
    while (waitpid(launch_child, &st, 0) < 0 && errno == EINTR) {
    }
    int code = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + (WIFSIGNALED(st) ? WTERMSIG(st) : 0);
    std::ifstream f(status_path);
    std::string box;
    int rc = 0;
    while (f >> box >> rc) {
        if (rc < 0) rc = 128 - rc;  // killed by a signal (launch reports -signal)
        // "fw_container_<box>-<n>" (launch numbers its processes) -> "<box>"
        if (box.rfind("fw_container_", 0) == 0) box = box.substr(13);
        if (auto dash = box.rfind('-'); dash != std::string::npos && dash + 1 < box.size() &&
                                       box.find_first_not_of("0123456789", dash + 1) == std::string::npos)
            box.resize(dash);
        if (rc != 0) std::fprintf(stderr, "fw launch: box '%s' exited with %d\n", box.c_str(), rc);
        code = std::max(code, rc);
    }
    std::remove(status_path);
    return code;
}

// Parses the graph and runs the whole graph's checks (fw check, and fw launch before it writes anything)
// The whole graph's checks (appendix C), as every box runs them at configure, under each target it runs in: the one
// asked for, else real and, when the graph names a world (sim:), sim too (sim-protocol.md). What only the sim target
// finds is marked so.
fw::LoadReport checked_targets(const fw::GraphFile& gf, std::optional<fw::Target> only) {
    auto run = [&](fw::Target t) {
        auto spec = gf.spec;
        spec.target = t;
        fw::Container::Options opts;
        opts.box = spec.boxes.begin()->first;
        opts.log = [](fw::Severity, const std::string&) {};
        return fw::Container(std::move(spec), opts).validate();
    };
    if (only) return run(*only);
    auto report = run(fw::Target::real);
    if (!gf.spec.sim) return report;
    auto sim = run(fw::Target::sim);
    std::set<std::string> seen;
    for (const auto& d : report.diagnostics) seen.insert(d.message);
    for (auto d : sim.diagnostics) {
        if (seen.count(d.message)) continue;
        d.message = "sim target: " + d.message;
        report.add(std::move(d));
    }
    return report;
}

// --target real|sim (sim-protocol.md); false on another value
bool target_arg(const char* v, fw::Target& t) {
    const std::string s = v;
    if (s != "real" && s != "sim") {
        std::fprintf(stderr, "fw: --target is real or sim, not '%s'\n", v);
        return false;
    }
    t = s == "sim" ? fw::Target::sim : fw::Target::real;
    return true;
}

std::optional<fw::GraphFile> checked_graph(const std::string& path, std::optional<fw::Target> target = std::nullopt) {
    auto parsed = fw::parse_graph_file(path);
    print_all("warning: ", parsed.warnings);
    print_all("error: ", parsed.errors);
    for (const auto& d : parsed.diagnostics)
        if (d.severity == fw::Severity::info) std::fprintf(stderr, "note: %s\n", d.message.c_str());
    if (!parsed.graph) return std::nullopt;
    const auto& gf = *parsed.graph;
#ifdef FW_ROS_DISTRO
    if (gf.ros_distro != FW_ROS_DISTRO) {
        std::fprintf(stderr, "error: %s: ros_distro '%s', but this fw is built for '%s'\n", path.c_str(),
                     gf.ros_distro.c_str(), FW_ROS_DISTRO);
        return std::nullopt;
    }
#else
    std::fprintf(stderr, "warning: this fw is built without ROS 2; ros_distro '%s' is not checked\n",
                 gf.ros_distro.c_str());
#endif
    const auto idx = fw::read_package_index();
    auto errors = idx.errors;
    const auto load = fw::load_graph_libraries(idx, gf.spec);
    errors.insert(errors.end(), load.begin(), load.end());
    print_all("error: ", errors);
    if (!errors.empty()) return std::nullopt;
    if (target == fw::Target::sim && !gf.spec.sim) {
        std::fprintf(stderr, "error: %s: --target sim: the graph has no sim target (sim:, or a block bound to the world; "
                             "its robot in robots: <name>: { kind, path })\n", path.c_str());
        return std::nullopt;
    }
    const auto report = checked_targets(gf, target);
    print_all("note: ", report.notes);
    print_all("warning: ", report.warnings);
    print_all("error: ", report.errors);
    if (!report.ok()) return std::nullopt;
    return parsed.graph;
}

// ---- fw check --json (§4.9): what the editor reads ----
std::string diagnostic_json(const fw::Diagnostic& d) {
    std::string edges = "[";
    for (std::size_t i = 0; i < d.where.edges.size(); ++i)
        edges += (i ? ",{\"from\":" : "{\"from\":") + fw::json_string(d.where.edges[i].first) + ",\"to\":" +
                 fw::json_string(d.where.edges[i].second) + "}";
    const char* severity = d.severity == fw::Severity::error ? "error" : d.severity == fw::Severity::warning ? "warning" : "info";
    return std::string("{\"severity\":\"") + severity +
           "\",\"code\":" + fw::json_string(d.where.rule) + ",\"message\":" + fw::json_string(d.message) +
           ",\"line\":" + std::to_string(d.line) + ",\"column\":" + std::to_string(d.column) +
           ",\"blocks\":" + strings_json(d.where.blocks) + ",\"ports\":" + strings_json(d.where.ports) + ",\"edges\":" + edges + "]" +
           ",\"boxes\":" + strings_json(d.where.boxes) + ",\"resources\":" + strings_json(d.where.resources) +
           ",\"file\":" + fw::json_string(d.file) + ",\"tree\":" + fw::json_string(d.where.tree) +
           ",\"nodes\":" + strings_json(d.where.nodes) + ",\"keys\":" + strings_json(d.where.keys) + "}";
}

std::string budget_json(const std::optional<fw::ThreadBudget>& b) {
    if (!b) return "null";
    std::string boxes;
    for (const auto& box : b->boxes)
        boxes += (boxes.empty() ? "" : ",") + ("{\"name\":" + fw::json_string(box.name)) + ",\"workers\":" + std::to_string(box.workers) +
                 ",\"threads\":" + std::to_string(box.threads) + "}";
    return "{\"cores\":" + std::to_string(b->cores) + ",\"cores_declared\":" + (b->cores_declared ? "true" : "false") +
           ",\"total\":" + std::to_string(b->total) + ",\"boxes\":[" + boxes + "]}";
}

std::string under_graphs(const std::filesystem::path& p, std::string& graphs, const char* what, const char* tool);

const char* node_class_json(fw::TreeNodeClass c) {
    switch (c) {
        case fw::TreeNodeClass::control: return "control";
        case fw::TreeNodeClass::decorator: return "decorator";
        case fw::TreeNodeClass::subtree: return "subtree";
        case fw::TreeNodeClass::leaf: break;
    }
    return "leaf";
}

// The tree files read, SubTrees included (§4.13, K5): each file's interface, its nodes in preorder (instance names as
// the parser settled them, with their place) and, once the load-time checks ran, its keys' types. The editor draws a
// tree from these and never derives a name or a type itself.
std::string trees_json(const std::map<std::string, std::shared_ptr<const fw::TreeSpec>>& roots,
                       const std::map<std::string, std::map<std::string, std::string>>* key_types) {
    std::map<std::string, const fw::TreeSpec*> files;
    std::function<void(const fw::TreeNode&)> sub = [&](const fw::TreeNode& n) {
        if (n.subtree && files.emplace(n.subtree->path, n.subtree.get()).second) sub(n.subtree->root);
        for (const auto& c : n.children) sub(c);
    };
    for (const auto& [p, t] : roots)
        if (t && files.emplace(t->path, t.get()).second) sub(t->root);
    auto ports = [](const std::vector<fw::TreePort>& v, bool modes) {
        std::string s = "[";
        for (std::size_t i = 0; i < v.size(); ++i) {
            const auto& p = v[i];
            s += (i ? ",{\"name\":" : "{\"name\":") + fw::json_string(p.name) + ",\"type\":" + fw::json_string(p.type);
            if (modes) {
                const char* m = p.mode == fw::TreeInputMode::trigger ? "trigger" : p.mode == fw::TreeInputMode::sync ? "sync"
                              : p.mode == fw::TreeInputMode::wake ? "wake" : "latest";
                s += std::string(",\"mode\":\"") + m + "\"";
            }
            s += ",\"line\":" + std::to_string(p.line) + ",\"column\":" + std::to_string(p.column) + "}";
        }
        return s + "]";
    };
    std::string out = "[";
    bool first = true;
    for (const auto& [path, t] : files) {
        std::string nodes;
        int count = 0;
        std::function<void(const fw::TreeNode&, int)> walk = [&](const fw::TreeNode& n, int parent) {
            const int me = count++;
            nodes += (me == 0 ? "{\"name\":" : ",{\"name\":") + fw::json_string(n.name) + ",\"kind\":" +
                     fw::json_string(n.kind) + ",\"class\":\"" + node_class_json(n.cls) + "\",\"builtin\":" +
                     (n.builtin ? "true" : "false") + ",\"parent\":" + std::to_string(parent) + ",\"line\":" +
                     std::to_string(n.line) + ",\"column\":" + std::to_string(n.column) + ",\"tree\":" +
                     fw::json_string(n.tree_path) + "}";
            for (const auto& c : n.children) walk(c, me);
        };
        walk(t->root, -1);
        std::string keys = "null";
        if (key_types) {
            keys = "{";
            if (auto it = key_types->find(path); it != key_types->end())
                for (const auto& [k, type] : it->second)
                    keys += (keys.size() > 1 ? "," : "") + fw::json_string(k) + ":" + fw::json_string(type);
            keys += "}";
        }
        out += (first ? "{\"path\":" : ",{\"path\":") + fw::json_string(path) + ",\"sha256\":" + fw::json_string(t->sha256) +
               ",\"inputs\":" + ports(t->inputs, true) + ",\"outputs\":" + ports(t->outputs, false) +
               ",\"resources\":" + ports(t->resources, false) + ",\"blackboard\":" + ports(t->blackboard, false) +
               ",\"nodes\":[" + nodes + "],\"keys\":" + keys + "}";
        first = false;
    }
    return out + "]";
}

// The simulated world a graph with sim: connects to (sim-protocol.md, plan isaac-sim D9), for the editor's world
// node: the robot's resources as its robot.yaml gives them, and the ports of each device and driver that a binding may
// name, with their .msg form (empty: in-process). A graph with robots: and no sim: (nothing bound yet) has them too,
// from its robot.yaml, for the editor's New block from the world. null when the graph has no robot, or its robot.yaml
// did not read.
std::string sim_json(const fw::GraphFile& gf) {
    // robots: alone (no sim target yet): what its robot.yaml offers, when it has one that read
    const fw::GraphSpec::Robot* robot = gf.spec.sim_robot();
    if (!gf.spec.sim && !(robot && robot->described)) return "null";
    const fw::GraphSpec::Robot none;  // sim: without a robot: reported, and nothing to say of it
    const auto& s = robot ? *robot : none;
    const auto mode = gf.spec.sim ? gf.spec.sim->mode : fw::SimSpec::Mode::realtime;
    std::string out = "{\"robot\":" + fw::json_string(s.file) + ",\"name\":" + fw::json_string(s.kind) +
                      ",\"instance\":" + fw::json_string(s.instance) + ",\"described\":" + (s.described ? "true" : "false") + ",\"mode\":\"" +
                      (mode == fw::SimSpec::Mode::lockstep ? "lockstep" : "realtime") + "\",\"resources\":[";
    bool first = true;
    for (const auto& [name, r] : s.resources) {
        out += std::string(first ? "" : ",") + "{\"name\":" + fw::json_string(name) + ",\"kind\":" + fw::json_string(r.kind) +
               ",\"type\":" + fw::json_string(r.type) + ",\"actuator\":" + (r.actuator ? "true" : "false") + "}";
        first = false;
    }
    out += "],\"ports\":{";
    first = true;
    for (const auto& b : gf.spec.blocks) {
        const auto* d = b.type.empty() ? nullptr : fw::Registry::instance().find(b.type);
        if (!d || (d->kind != fw::BlockKind::device && d->kind != fw::BlockKind::driver)) continue;
        std::string ports;
        auto port = [&](const std::string& name, const char* dir, const std::string& type, const std::string& wire,
                        const std::string& cpp) {
            ports += std::string(ports.empty() ? "" : ",") + "{\"port\":" + fw::json_string(name) + ",\"dir\":\"" + dir +
                     "\",\"type\":" + fw::json_string(type) + ",\"wire\":" + fw::json_string(wire) + ",\"cpp\":" +
                     fw::json_string(cpp) + "}";
        };
        for (const auto& o : d->outputs) port(o.name, "output", std::string(o.type), std::string(o.wire), std::string(o.type_cpp));
        if (d->kind == fw::BlockKind::device)
            for (const auto& in : d->inputs)
                if (in.trigger == fw::Trigger::trigger)
                    port(in.name, "input", std::string(in.type), std::string(in.wire), std::string(in.type_cpp));
        out += std::string(first ? "" : ",") + fw::json_string(b.name) + ":[" + ports + "]";
        first = false;
    }
    return out + "}}";
}

// The graph's robots (plan isaac-sim D10), for the editor's robot node: its name in the graph, its kind, file and
// instance, and the hardware its robot.yaml gives (each entry's value as text, its unit and doc). A robot named only
// has no file and no hardware here: the world says, when a box connects.
std::string robots_json(const fw::GraphFile& gf) {
    std::string out = "[";
    for (std::size_t i = 0; i < gf.spec.robots.size(); ++i) {
        const auto& r = gf.spec.robots[i];
        out += std::string(i ? "," : "") + "{\"name\":" + fw::json_string(r.name) + ",\"kind\":" + fw::json_string(r.kind) +
               ",\"file\":" + fw::json_string(r.file) + ",\"instance\":" + fw::json_string(r.instance) + ",\"hardware\":";
        if (r.file.empty() || !r.described) {  // named only, or its robot.yaml has errors (reported)
            out += "null}";
            continue;
        }
        std::string hw;
        for (const auto& [name, e] : r.hardware) {
            std::string value;
            if (e.kind == fw::HardwareEntry::Kind::boolean) value = e.boolean ? "true" : "false";
            else if (e.kind == fw::HardwareEntry::Kind::string) value = e.string;
            else {
                for (std::size_t k = 0; k < e.numbers.size(); ++k)
                    value += (k ? ", " : "") + fw::detail::param_text(e.numbers[k]);
                if (e.kind == fw::HardwareEntry::Kind::numbers) value = "[" + value + "]";
            }
            hw += std::string(hw.empty() ? "" : ",") + "{\"name\":" + fw::json_string(name) + ",\"value\":" + fw::json_string(value) +
                  ",\"unit\":" + fw::json_string(e.unit) + ",\"doc\":" + fw::json_string(e.doc) + "}";
        }
        out += "[" + hw + "]}";
    }
    return out + "]";
}

// Each block's FW_HARDWARE inputs, field by field as its robot fills them (plan sim-usability A2), for the editor's
// mapping in a block's details: the entry each field reads and the value it gets, or why none, the nearest entry that
// would fill it when the robot has no such name, and every entry that would. Only of a robot whose robot.yaml gives
// its hardware: one named only gets it from the world, when a box connects.
std::string hardware_json(const fw::GraphFile& gf) {
    std::string out;
    for (const auto& b : gf.spec.blocks) {
        const auto* d = b.type.empty() ? nullptr : fw::Registry::instance().find(b.type);
        const fw::GraphSpec::Robot* robot = nullptr;
        for (const auto& r : gf.spec.robots)
            if (!robot && (b.robot.empty() || r.name == b.robot) && !r.file.empty() && r.described) robot = &r;
        if (!d || !robot) continue;
        for (const auto& in : d->inputs) {
            if (!in.params || !in.params->hardware) continue;
            std::string fields;
            for (const auto& f : fw::hardware_fields(*in.params, robot->hardware, b.hardware)) {
                std::string fits;
                for (const auto& [entry, value] : f.fits)
                    fits += std::string(fits.empty() ? "" : ",") + "{\"entry\":" + fw::json_string(entry) + ",\"value\":" + fw::json_string(value) + "}";
                fields += std::string(fields.empty() ? "" : ",") + "{\"field\":" + fw::json_string(f.field) + ",\"unit\":" +
                          fw::json_string(f.unit) + ",\"entry\":" + fw::json_string(f.entry) + ",\"mapped\":" + (f.mapped ? "true" : "false") +
                          ",\"value\":" + fw::json_string(f.value) + ",\"problem\":" + fw::json_string(f.problem) + ",\"closest\":" +
                          fw::json_string(f.closest) + ",\"fits\":[" + fits + "]}";
            }
            out += std::string(out.empty() ? "" : ",") + "{\"block\":" + fw::json_string(b.name) + ",\"port\":" + fw::json_string(in.name) +
                   ",\"type\":" + fw::json_string(std::string(in.params->type)) + ",\"robot\":" + fw::json_string(robot->name) +
                   ",\"fields\":[" + fields + "]}";
        }
    }
    return "[" + out + "]";
}

// What fw check --json reads besides the file: the editor's unsaved text of the graph and of tree files (§4.13, K4)
struct CheckInput {
    std::optional<std::string> graph_text;
    fw::TreeTexts tree_texts;  // by path relative to graphs/
    bool tree_only = false;    // path is a tree file: parse it (and its SubTrees) only
};

// The same checks as checked_graph, every message kept with its place. Unsaved text stands in for the files; path
// still names the file, for its project root. Blocks may print when loaded: stdout carries the JSON only.
int check_json(const std::string& path, const CheckInput& in, std::optional<fw::Target> target) {
    std::fflush(stdout);
    const int json_out = ::dup(1);
    ::dup2(2, 1);
    auto emit = [&](const std::string& out) {
        for (std::size_t off = 0; off < out.size();) {
            const ssize_t n = ::write(json_out, out.data() + off, out.size() - off);
            if (n <= 0) return false;
            off += static_cast<std::size_t>(n);
        }
        return true;
    };
    auto finish = [&](const std::string& sha, const std::vector<fw::Diagnostic>& all, const std::string& budget,
                      const std::string& trees, const std::string& sim = "null", const std::string& robots = "[]",
                      const std::string& hardware = "[]") {
        bool ok = true;
        std::string out = "{\"fw_check\":1,\"sha256\":" + fw::json_string(sha) + ",\"diagnostics\":[";
        for (std::size_t i = 0; i < all.size(); ++i) {
            ok = ok && all[i].severity != fw::Severity::error;
            out += (i ? "," : "") + diagnostic_json(all[i]);
        }
        out += "],\"budget\":" + budget + ",\"trees\":" + trees + ",\"sim\":" + sim + ",\"robots\":" + robots + ",\"hardware\":" + hardware +
               ",\"ok\":" + std::string(ok ? "true" : "false") + "}\n";
        if (!emit(out)) return 1;
        return ok ? 0 : 1;
    };
    if (in.tree_only) {  // no graph: syntax only, since a tree's load-time checks depend on whether it is a root (K4)
        std::string graphs;
        const std::string rel = under_graphs(path, graphs, "a tree file", "fw check");
        if (rel.empty()) return finish({}, {{fw::Severity::error, path + ": not a tree file under a project's graphs/", {}}}, "null", "[]");
        auto r = fw::parse_tree_file(graphs, rel, in.tree_texts);
        std::map<std::string, std::shared_ptr<const fw::TreeSpec>> roots;
        if (r.tree) roots[rel] = r.tree;
        return finish(r.tree ? r.tree->sha256 : std::string(), r.diagnostics, "null", trees_json(roots, nullptr));
    }
    auto parsed = in.graph_text ? fw::parse_graph_text(*in.graph_text, path, in.tree_texts)
                                : fw::parse_graph_file(path);
    std::vector<fw::Diagnostic> all = parsed.diagnostics;
    std::optional<fw::LoadReport> checked;
    auto plain_errors = [&](const std::vector<std::string>& errors) {
        for (const auto& e : errors) all.push_back({fw::Severity::error, e, {}});
    };
    std::string sha;
    std::optional<fw::ThreadBudget> budget;
    if (parsed.graph) {
        const auto& gf = *parsed.graph;
        sha = gf.sha256;
        bool ready = true;
#ifdef FW_ROS_DISTRO
        if (gf.ros_distro != FW_ROS_DISTRO) {
            plain_errors({path + ": ros_distro '" + gf.ros_distro + "', but this fw is built for '" + FW_ROS_DISTRO + "'"});
            ready = false;
        }
#endif
        if (ready) {
            const auto idx = fw::read_package_index();
            plain_errors(idx.errors);
            auto load = fw::load_graph_libraries_located(idx, gf.spec);
            ready = idx.errors.empty() && load.empty();
            for (auto& d : load) {
                gf.locate(d);
                all.push_back(std::move(d));
            }
        }
        if (ready) {
            auto report = checked_targets(gf, target);
            budget = report.budget;
            for (auto& d : report.diagnostics) {
                gf.locate(d);
                all.push_back(std::move(d));
            }
            checked = std::move(report);
        }
    }
    return finish(sha, all, budget_json(budget), trees_json(parsed.trees, checked ? &checked->tree_keys : nullptr),
                  parsed.graph ? sim_json(*parsed.graph) : "null", parsed.graph ? robots_json(*parsed.graph) : "[]",
                  parsed.graph ? hardware_json(*parsed.graph) : "[]");
}

// --stdin-files: {"graph": <text>, "files": {"trees/nav.tree.yaml": <text>, ...}}; graph is left out with --tree
std::optional<std::string> read_stdin_files(CheckInput& in) {
    std::stringstream ss;
    ss << std::cin.rdbuf();
    YAML::Node doc;
    try {
        doc = YAML::Load(ss.str());
    } catch (const YAML::Exception& e) {
        return std::string("--stdin-files: stdin is not JSON: ") + e.what();
    }
    if (!doc.IsMap()) return "--stdin-files: stdin is a JSON object {\"graph\": ..., \"files\": {...}}";
    for (const auto& kv : doc) {
        const std::string k = kv.first.Scalar();
        if (k == "graph" && !in.tree_only && kv.second.IsScalar()) {
            in.graph_text = kv.second.Scalar();
        } else if (k == "files" && kv.second.IsMap()) {
            for (const auto& f : kv.second) {
                if (!f.second.IsScalar()) return "--stdin-files: files maps a path (relative to graphs/) to its text";
                in.tree_texts[f.first.Scalar()] = f.second.Scalar();
            }
        } else {
            return "--stdin-files: unexpected '" + k + "' (graph: the graph's text, without --tree; files: path -> text)";
        }
    }
    return std::nullopt;
}

// --profile dev|prod (§4.3 同機快速連線); false on another value
bool profile_arg(const char* v, fw::Profile& p) {
    const std::string s = v;
    if (s != "dev" && s != "prod") {
        std::fprintf(stderr, "fw: --profile is dev or prod, not '%s'\n", v);
        return false;
    }
    p = s == "prod" ? fw::Profile::prod : fw::Profile::dev;
    return true;
}

// Each cross-box connection of the graph and how it travels under profile (§4.3 同機快速連線)
void print_links(const fw::GraphFile& gf, fw::Profile profile) {
    std::map<std::string, std::string> box_of;
    for (const auto& b : gf.spec.blocks) box_of[b.name] = b.box.empty() ? std::string(fw::kDefaultBox) : b.box;
    auto box = [&](const std::string& ref) -> std::string {
        if (ref.find("://") != std::string::npos) return {};
        const auto dot = ref.find('.');
        const auto it = box_of.find(ref.substr(0, dot));
        return it == box_of.end() || dot == std::string::npos ? std::string() : it->second;
    };
    std::printf("cross-box connections (profile %s):\n", fw::to_string(profile));
    std::size_t n = 0;
    for (const auto& e : gf.spec.edges) {
        const auto from = box(e.from), to = box(e.to);
        if (from.empty() || to.empty() || from == to) continue;
        const auto link = e.link ? *e.link : profile == fw::Profile::prod ? fw::Link::shm : fw::Link::ros;
        std::printf("  %s -> %s (%s -> %s): %s%s\n", e.from.c_str(), e.to.c_str(), from.c_str(), to.c_str(),
                    link == fw::Link::shm ? "shared memory" : "DDS", e.link ? " (link: in the graph)" : "");
        ++n;
    }
    if (!n) std::printf("  none\n");
}

int check(int argc, char** argv) {
    bool json = false, from_stdin = false, stdin_files = false;
    CheckInput in;
    std::string path;
    std::optional<fw::Profile> profile;
    std::optional<fw::Target> target;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--profile" && i + 1 < argc) {
            fw::Profile p;
            if (!profile_arg(argv[++i], p)) return 2;
            profile = p;
        } else if (a == "--target" && i + 1 < argc) {
            fw::Target t;
            if (!target_arg(argv[++i], t)) return 2;
            target = t;
        } else if (a == "--json") json = true;
        else if (a == "--stdin") from_stdin = true;
        else if (a == "--stdin-files") stdin_files = true;
        else if (a == "--tree") in.tree_only = true;
        else if (!a.empty() && a[0] != '-' && path.empty()) path = a;
        else return usage();
    }
    if (path.empty() || ((from_stdin || stdin_files || in.tree_only) && !json) || (from_stdin && (stdin_files || in.tree_only)))
        return usage();
    if (json) {
        if (from_stdin) {
            std::stringstream ss;
            ss << std::cin.rdbuf();
            in.graph_text = ss.str();
        } else if (stdin_files) {
            if (auto why = read_stdin_files(in)) {
                std::fprintf(stderr, "fw check: %s\n", why->c_str());
                return 2;
            }
        }
        return check_json(path, in, target);
    }
    const auto gf = checked_graph(path, target);
    if (!gf) return 1;
    std::printf("%s: ok (%zu box(es), %zu block(s))\n", path.c_str(), gf->spec.boxes.size(), gf->spec.blocks.size());
    if (profile) print_links(*gf, *profile);
    return 0;
}

std::string project_root_from(const std::filesystem::path& start);

int launch(int argc, char** argv) {
    std::string graph, out;
    bool run = true;
    fw::Profile profile = fw::Profile::dev;
    fw::LaunchTarget target;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--profile" && i + 1 < argc) {
            if (!profile_arg(argv[++i], profile)) return 2;
        } else if (a == "--target" && i + 1 < argc) {
            if (!target_arg(argv[++i], target.target)) return 2;
        } else if (a == "--instance" && i + 1 < argc) {
            target.instance = argv[++i];
        } else if (a == "-o" && i + 1 < argc) out = argv[++i];
        else if (a == "--no-run") run = false;
        else if (!a.empty() && a[0] != '-' && graph.empty()) graph = a;
        else return usage();
    }
    if (graph.empty()) return usage();
    if (!target.instance.empty() && target.target != fw::Target::sim) {
        std::fprintf(stderr, "fw launch: --instance names a robot in the simulated world; it goes with --target sim\n");
        return 2;
    }
    const auto gf = checked_graph(graph, target.target);
    if (!gf) return 1;
    if (out.empty()) {
        std::string stem = std::filesystem::path(graph).filename().string();
        for (const char* ext : {".graph.yaml", ".yaml"})
            if (stem.size() > std::strlen(ext) && stem.compare(stem.size() - std::strlen(ext), std::string::npos, ext) == 0) {
                stem.resize(stem.size() - std::strlen(ext));
                break;
            }
        // A run's file is this machine's, like its log: under .fw/launch/ of the project, with what ros2 launch
        // leaves beside it (__pycache__). The file that was asked for (--no-run) is next to the graph.
        namespace fs = std::filesystem;
        std::error_code ec;
        // Under it the graph's folder as it is in the project: graphs of one name in two folders keep their own files.
        const fs::path folder = fs::absolute(graph, ec).parent_path().lexically_normal();
        const std::string root = run ? project_root_from(folder) : std::string();
        fs::path dir = fs::path(graph).parent_path();
        if (!root.empty()) {
            const fs::path top = fs::path(root) / ".fw" / "launch";
            dir = top / folder.lexically_relative(root);
            fs::create_directories(dir, ec);
            if (!fs::exists(top / ".gitignore", ec)) std::ofstream(top / ".gitignore") << "*\n";
        }
        out = (dir / (stem + ".launch.py")).string();
    }
    {
        std::ofstream f(out, std::ios::binary | std::ios::trunc);
        f << fw::launch_file(*gf, out, profile, target);
        if (!f) {
            std::fprintf(stderr, "fw launch: cannot write '%s'\n", out.c_str());
            return 1;
        }
    }
    std::printf("fw launch: wrote %s\n", out.c_str());
    if (!run) return 0;
    std::fflush(stdout);
    return run_launch(out);
}

// ---- fw new (§5 project structure) ----
const char* kPackageXml = R"(<?xml version="1.0"?>
<?xml-model href="http://download.ros.org/schema/package_format3.xsd" schematypens="http://www.w3.org/2001/XMLSchema"?>
<package format="3">
  <name>@NAME@</name>
  <version>0.0.1</version>
  <description>@NAME@: blocks and graphs for fw</description>
  <maintainer email="you@example.com">TODO</maintainer>
  <license>TODO</license>

  <buildtool_depend>ament_cmake</buildtool_depend>

  <export>
    <build_type>ament_cmake</build_type>
  </export>
</package>
)";

const char* kCMakeLists = R"(cmake_minimum_required(VERSION 3.16)
project(@NAME@ LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(ament_cmake REQUIRED)
find_package(fw REQUIRED)

# Builds every block under drivers/, algorithms/, devices/, types/, params/ and filesystem/plugins/ and writes the package's manifest.
# Blocks using ROS 2 message types: fw_add_blocks(LIBRARIES fw::ros ${sensor_msgs_TARGETS}) after
# find_package(sensor_msgs REQUIRED). _TARGETS brings the headers too; _LIBRARIES does not.
fw_add_blocks()

ament_package()
)";

const char* kGitignore = R"(build/
install/
log/
# this machine's pending parameters, history and run output
.fw/
# written by fw launch from the graphs
graphs/*.launch.py
graphs/__pycache__/
)";

// The development container (§4.9): the shared base image of this fw version, and what a robot's process needs
const char* kDevDockerfile = R"(# The base image holds ROS 2 Humble and fw @VERSION@. Add what this project needs on top.
FROM fw-humble:@VERSION@
)";

const char* kDevContainerJson = R"({
  "name": "@NAME@",
  "build": { "dockerfile": "Dockerfile" },
  "remoteUser": "fw",
  "runArgs": [
    // Add this robot's devices here, for example "--device=/dev/ttyUSB0"
    "--network=host",
    "--ipc=host",
    "--cap-add=SYS_NICE",
    "--ulimit=rtprio=99"
  ],
  // The robots root (plan isaac-sim D10): every robot repository, each in a folder named as its robot.yaml name, read
  // at @ROBOTS@. Set it with fw robots root <host folder> (then Rebuild Container).
  // "mounts": ["source=<host folder>,target=@ROBOTS@,type=bind,readonly"],
  "customizations": { "vscode": { "extensions": ["/usr/local/share/fw/fw-editor.vsix", "/usr/local/share/fw/fw-viewer.vsix", "anthropic.claude-code"] } }
}
)";

// The Claude Code skill of a new project: small, and pointing to the documentation installed with this very fw
// version (fw docs --path), so that it is never older than the framework the project builds against.
// The Claude Code skill of a project (.claude/skills/fw/SKILL.md): tools/templates/claude_skill.md, embedded by CMake
const char* kClaudeSkill =
#include "fw_claude_skill.inc"
    ;
const char* kClaudeSkillPath = ".claude/skills/fw/SKILL.md";

// The skill of this fw version, as fw new and fw skill write it
std::string claude_skill() {
    std::string t = kClaudeSkill;
    for (std::size_t p; (p = t.find("@VERSION@")) != std::string::npos;) t.replace(p, 9, FW_VERSION);
    return t;
}

const char* kExampleCount = R"(// An example finite driver (§4.7): counts to 20, then sends EOS (graphs/example_job.graph.yaml)
#include <chrono>

#include "fw/fw.hpp"

namespace {
void example_count(fw::DriverContext& ctx) {
    for (int k = 1; k <= 20; ++k) {
        if (!ctx.sleep_period(std::chrono::milliseconds(100))) return;  // stopped: not the end of the data
        ctx.emit("n", k, fw::Time{static_cast<std::int64_t>(k) * 100000000});
    }
    ctx.eos();  // a finite driver ends with EOS
}
}  // namespace

FW_REGISTER_DRIVER(example_count, OUTPUTS(("n", int)));
)";

const char* kExamplePulse = R"(// An example driver (§4.7): a value every 500 ms until the box stops (graphs/example.graph.yaml)
#include <chrono>

#include "fw/fw.hpp"

namespace {
void example_pulse(fw::DriverContext& ctx) {
    for (int k = 1; ctx.sleep_period(std::chrono::milliseconds(500)); ++k)
        ctx.emit("n", k, fw::Time{static_cast<std::int64_t>(k) * 500000000});
}
}  // namespace

FW_REGISTER_DRIVER(example_pulse, OUTPUTS(("n", int)));
)";

const char* kExampleAlgorithm = R"(// An example algorithm (§4.1): doubles its input and prints it; ON_EOS prints how many it saw.
#include <cstdio>

#include "fw/fw.hpp"

namespace {
struct ExamplePrint {
    int count = 0;
    void on_n(const int& n) {
        ++count;
        std::printf("example_print: %d -> %d\n", n, 2 * n);
        std::fflush(stdout);
    }
    void on_eos() {
        std::printf("example_print: done after %d value(s)\n", count);
        std::fflush(stdout);
    }
};
}  // namespace

FW_REGISTER_ALGORITHM_CLASS(ExamplePrint, ON(("n", int, trigger, QUEUE(16, drop_oldest)), &ExamplePrint::on_n),
                            ON_EOS(&ExamplePrint::on_eos));
)";

const char* kExampleGraph = R"(# Runs until stopped (Ctrl-C):  fw launch graphs/example.graph.yaml
version: 1
ros_distro: humble
boxes:
  main:
    blocks:
      pulse: { driver: example_pulse }
      print: { algorithm: ExamplePrint }
edges:
  - pulse.n -> print.n
)";

const char* kExampleJobGraph = R"(# Ends by itself once every block has ended (mode: job, §4.3 EOS); exit code 0 when all went well
version: 1
ros_distro: humble
mode: job
boxes:
  main:
    blocks:
      count: { driver: example_count }
      print: { algorithm: ExamplePrint }
edges:
  - count.n -> print.n
)";

int new_project(int argc, char** argv) {
    std::string name, path;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--path" && i + 1 < argc) path = argv[++i];
        else if (!a.empty() && a[0] != '-' && name.empty()) name = a;
        else return usage();
    }
    if (name.empty()) return usage();
    // A ROS package name: lowercase letters, digits and _, starting with a letter
    bool valid = std::islower(static_cast<unsigned char>(name[0])) != 0;
    for (char c : name) valid = valid && (std::islower(static_cast<unsigned char>(c)) || std::isdigit(static_cast<unsigned char>(c)) || c == '_');
    if (!valid) {
        std::fprintf(stderr, "fw new: '%s' is not a valid package name (lowercase letters, digits and _, starting with a "
                             "letter)\n", name.c_str());
        return 1;
    }
    namespace fs = std::filesystem;
    const fs::path root = fs::path(path.empty() ? "." : path) / name;
    std::error_code ec;
    if (fs::exists(root, ec) && !fs::is_empty(root, ec)) {
        std::fprintf(stderr, "fw new: %s exists and is not empty; nothing was written\n", root.string().c_str());
        return 1;
    }
    auto subst = [&](std::string t) {
        for (std::size_t p; (p = t.find("@NAME@")) != std::string::npos;) t.replace(p, 6, name);
        for (std::size_t p; (p = t.find("@VERSION@")) != std::string::npos;) t.replace(p, 9, FW_VERSION);
        for (std::size_t p; (p = t.find("@ROBOTS@")) != std::string::npos;) t.replace(p, 8, fw::sim_protocol::robots_root);
        return t;
    };
    const std::vector<std::pair<std::string, std::string>> files = {
        {"package.xml", subst(kPackageXml)},
        {"CMakeLists.txt", subst(kCMakeLists)},
        {".gitignore", kGitignore},
        {".devcontainer/Dockerfile", subst(kDevDockerfile)},
        {".devcontainer/devcontainer.json", subst(kDevContainerJson)},
        {kClaudeSkillPath, claude_skill()},  // Claude Code reads it on demand (fw docs); fw skill --update renews it
        {"drivers/example_count/example_count.cpp", kExampleCount},  // the folder is the driver's name (§4.7)
        {"drivers/example_pulse/example_pulse.cpp", kExamplePulse},
        {"algorithms/example/example_print.cpp", kExampleAlgorithm},
        {"graphs/example.graph.yaml", kExampleGraph},
        {"graphs/example_job.graph.yaml", kExampleJobGraph},
    };
    for (const char* d : {"drivers", "algorithms", "types", "params", "config", "bags", "data", "graphs", "graphs/trees"}) fs::create_directories(root / d, ec);
    for (const char* d : {"types", "params", "config", "bags", "graphs/trees"}) std::ofstream(root / d / ".gitkeep");  // trees: §4.13
    for (const auto& [rel, text] : files) {
        fs::create_directories((root / rel).parent_path(), ec);
        std::ofstream f(root / rel, std::ios::binary);
        f << text;
        if (!f) {
            std::fprintf(stderr, "fw new: cannot write %s\n", (root / rel).string().c_str());
            return 1;
        }
    }
    std::printf("fw new: created %s\n"
                "  build:  cd %s && colcon build && source install/setup.bash\n"
                "  run:    fw launch graphs/example.graph.yaml\n"
                "  docs:   fw docs --path   (Claude Code: .claude/skills/fw/SKILL.md)\n",
                root.string().c_str(), root.string().c_str());
    return 0;
}

int manifest(int argc, char** argv) {
    fw::ManifestInput in;
    std::string out;
    std::vector<std::string> libs;
    std::string install_dir;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : nullptr; };
        const char* v = nullptr;
        if (a == "--package") {
            if (!(v = next())) return usage();
            in.package = v;
        } else if (a == "--install-dir") {
            if (!(v = next())) return usage();
            install_dir = v;
        } else if (a == "--source-dir") {
            if (!(v = next())) return usage();
            in.source_dir = v;
        } else if (a == "-o") {
            if (!(v = next())) return usage();
            out = v;
        } else if (!a.empty() && a[0] == '-') {
            std::fprintf(stderr, "fw manifest: unknown option '%s'\n", a.c_str());
            return usage();
        } else {
            libs.push_back(a);
        }
    }
    if (in.package.empty() || out.empty() || libs.empty()) return usage();

    bool ok = true;
    for (const auto& path : libs) {
        const auto r = fw::load_library(path);
        for (const auto& e : r.errors) std::fprintf(stderr, "fw manifest: %s\n", e.c_str());
        ok = ok && r.ok;
        // Installed by fw_add_blocks() to lib/<pkg>/
        // Installed by fw_add_blocks() to lib/<pkg>/ (fw's own built-in blocks: --install-dir lib)
        const std::string dir = install_dir.empty() ? "lib/" + in.package : install_dir;
        in.libraries.push_back({dir + "/" + std::filesystem::path(path).filename().string(), r.blocks});
    }
    if (!ok) return 1;
    const std::string json = fw::manifest_json(in);
    std::ofstream f(out, std::ios::binary | std::ios::trunc);
    f << json;
    if (!f) {
        std::fprintf(stderr, "fw manifest: cannot write '%s'\n", out.c_str());
        return 1;
    }
    return 0;
}

// ---- fw params (§4.8): through fw_agent, the only writer of parameter files and the pending layer ----
namespace fs = std::filesystem;

std::string project_root_from(const fs::path& start) {
    std::error_code ec;
    for (fs::path d = fs::absolute(start, ec).lexically_normal();; d = d.parent_path()) {
        if (fs::exists(d / "package.xml", ec)) return d.string();
        if (d == d.root_path() || d.empty()) return {};
    }
}

// No answer: an undefined node (a default YAML::Node is a defined null, which !r would not catch), and error says why
YAML::Node agent_request(const std::string& request, std::string& error) {
    const YAML::Node none(YAML::NodeType::Undefined);
    std::string line;
    // Twice at most: an agent exiting idle may have taken the connection into its backlog and closed it unread
    // (review P10). Only a closed connection is tried again, not one that stays silent.
    for (int attempt = 0;; ++attempt) {
        auto c = fw::AgentConnection::open(error);
        if (!c) return none;
        if (c->send(request) && c->receive(line, 15000)) break;
        if (!c->closed() || attempt == 1) {
            error = "fw_agent did not answer";
            return none;
        }
    }
    try {
        return YAML::Load(line);
    } catch (const std::exception& e) {
        error = std::string("fw_agent's answer is not JSON: ") + e.what();
        return none;
    }
}

std::string where_of(const YAML::Node& l) {
    const std::string scope = l["scope"].as<std::string>(), group = l["group"].as<std::string>();
    return "config/" + l["file"].as<std::string>() + (scope.empty() ? "" : "#" + scope) + " group '" +
           (group.empty() ? "(default)" : group) + "'";
}

// ---- fw scaffold (§4.9): a block's source file, with the one copy of its template here as fw new's is ----
bool is_identifier(const std::string& s) {
    if (s.empty() || std::isdigit(static_cast<unsigned char>(s[0]))) return false;
    return std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isalnum(c) || c == '_'; });
}

struct ScaffoldPort {
    std::string name, type;
    std::string role;  // an input's trigger / latest / sync, a resource's read / write; empty: not given
};

// The file rosidl generates for a message: PoseStamped -> pose_stamped, TFMessage -> tf_message
std::string message_header(const std::string& name) {
    std::string out;
    for (std::size_t i = 0; i < name.size(); ++i) {
        const auto c = static_cast<unsigned char>(name[i]);
        if (std::isupper(c) && i > 0) {
            const auto before = static_cast<unsigned char>(name[i - 1]);
            const bool word_ends = std::isupper(before) && i + 1 < name.size() && std::islower(static_cast<unsigned char>(name[i + 1]));
            if (std::islower(before) || std::isdigit(before) || word_ends) out += '_';
        }
        out += static_cast<char>(std::tolower(c));
    }
    return out;
}

// The port types of include/fw/ros/msgs. This tool does not link ROS, so it cannot ask them; check_fw_scaffold.py
// compares this table with those headers.
struct FwMessages {
    std::string header, package;
    std::vector<std::string> names;
};
const std::vector<FwMessages>& fw_messages() {
    static const std::vector<FwMessages> table = {
        {"std", "std_msgs",
         {"Empty", "Header", "Bool", "Byte", "Char", "Int8", "Int16", "Int32", "Int64", "UInt8", "UInt16", "UInt32", "UInt64",
          "Float32", "Float64", "String", "ColorRGBA", "MultiArrayDimension", "MultiArrayLayout", "ByteMultiArray",
          "Int8MultiArray", "Int16MultiArray", "Int32MultiArray", "Int64MultiArray", "UInt8MultiArray", "UInt16MultiArray",
          "UInt32MultiArray", "UInt64MultiArray", "Float32MultiArray", "Float64MultiArray"}},
        {"geometry", "geometry_msgs",
         {"Vector3", "Vector3Stamped", "Point", "Point32", "PointStamped", "Quaternion", "QuaternionStamped", "Polygon",
          "PolygonStamped", "Pose", "Pose2D", "PoseArray", "PoseStamped", "PoseWithCovariance", "PoseWithCovarianceStamped",
          "Transform", "TransformStamped", "Twist", "TwistStamped", "TwistWithCovariance", "TwistWithCovarianceStamped",
          "Accel", "AccelStamped", "AccelWithCovariance", "AccelWithCovarianceStamped", "Wrench", "WrenchStamped", "Inertia",
          "InertiaStamped"}},
        {"sensor", "sensor_msgs",
         {"BatteryState", "RegionOfInterest", "CameraInfo", "ChannelFloat32", "CompressedImage", "FluidPressure", "Illuminance",
          "RelativeHumidity", "Temperature", "Imu", "JointState", "Joy", "JoyFeedback", "JoyFeedbackArray", "LaserEcho",
          "LaserScan", "MagneticField", "MultiDOFJointState", "MultiEchoLaserScan", "NavSatStatus", "NavSatFix", "PointCloud",
          "PointField", "PointCloud2", "Range", "TimeReference"}},
        {"nav", "nav_msgs", {"GridCells", "MapMetaData", "OccupancyGrid", "Odometry", "Path"}},
        {"image", "sensor_msgs", {"Image"}},
    };
    return table;
}

struct ScaffoldTypes {
    std::vector<std::string> includes, ros_packages;
    bool image = false;  // fw::Image also links fw::image
    // This project's types that a header of it declares (fw types: its C++ name and header), by type ID
    std::map<std::string, std::pair<std::string, std::string>> own;

    void needs(std::vector<std::string>& list, const std::string& item) {
        if (std::find(list.begin(), list.end(), item) == list.end()) list.push_back(item);
    }

    // Only a name that says what it is in C++; the rest would be a guess, so it does not compile
    std::string cpp(const std::string& type) {
        static const std::vector<std::pair<std::string, std::string>> builtin = {
            {"fw/bool", "bool"}, {"fw/int32", "std::int32_t"}, {"fw/int64", "std::int64_t"},
            {"fw/float32", "float"}, {"fw/float64", "double"}, {"fw/string", "std::string"}};
        for (const auto& [id, name] : builtin)
            if (id == type) return name;
        if (type.rfind("fw/", 0) == 0) {
            const std::string message = type.substr(3);
            for (const auto& group : fw_messages())
                if (std::find(group.names.begin(), group.names.end(), message) != group.names.end()) {
                    needs(includes, "#include \"fw/ros/msgs/" + group.header + ".hpp\"");
                    needs(ros_packages, group.package);
                    if (group.header == "image") image = true;
                    return "fw::" + message;
                }
        }
        if (const auto it = own.find(type); it != own.end()) {
            needs(includes, "#include \"" + it->second.second + "\"");
            return it->second.first;
        }
        const auto first = type.find('/'), last = type.rfind('/');
        if (first != std::string::npos && last != first && type.substr(first + 1, last - first - 1) == "msg") {
            const std::string pkg = type.substr(0, first), name = type.substr(last + 1);
            if (is_identifier(pkg) && is_identifier(name)) {
                needs(includes, "#include <" + pkg + "/msg/" + message_header(name) + ".hpp>");
                needs(ros_packages, pkg);
                return pkg + "::msg::" + name;
            }
        }
        std::string todo = "TODO_";
        for (const char c : type.empty() ? std::string("type") : type) todo += std::isalnum(static_cast<unsigned char>(c)) ? c : '_';
        return todo;
    }
};

// ---- fw types (§6 M6 / M8 supplement A1): every type a port can have, for the editor's type picker ----
struct TypeRow {
    std::string id, source, group, wire, cpp, header;  // empty wire: in-process (cannot cross boxes)
    std::vector<std::string> enum_names;
    bool is_enum = false;
};

// The package's name in <root>/package.xml; empty when there is none
std::string package_name(const std::string& root) {
    if (root.empty()) return {};
    std::ifstream f(fs::path(root) / "package.xml");
    std::stringstream ss;
    ss << f.rdbuf();
    const std::string xml = ss.str();
    const auto b = xml.find("<name>"), e = xml.find("</name>");
    if (b == std::string::npos || e == std::string::npos || e < b) return {};
    std::string n = xml.substr(b + 6, e - b - 6);
    n.erase(0, n.find_first_not_of(" \t\r\n"));
    n.erase(n.find_last_not_of(" \t\r\n") + 1);
    return n;
}

bool is_header_file(const std::string& file) {
    const auto ext = fs::path(file).extension().string();
    return ext == ".h" || ext == ".hh" || ext == ".hpp" || ext == ".hxx";
}

// .msg types of the ROS environment: share/<pkg>/msg/*.msg under each AMENT_PREFIX_PATH prefix; the first wins
void ros_message_types(std::vector<TypeRow>& rows, std::set<std::string>& seen) {
    const char* env = std::getenv("AMENT_PREFIX_PATH");
    std::stringstream prefixes(env ? env : "");
    std::vector<TypeRow> found;
    for (std::string prefix; std::getline(prefixes, prefix, ':');) {
        std::error_code ec;
        const fs::path share = fs::path(prefix) / "share";
        if (prefix.empty() || !fs::is_directory(share, ec)) continue;
        for (const auto& pkg : fs::directory_iterator(share, ec)) {
            const fs::path msg = pkg.path() / "msg";
            if (!fs::is_directory(msg, ec)) continue;
            const std::string p = pkg.path().filename().string();
            for (const auto& f : fs::directory_iterator(msg, ec)) {
                if (f.path().extension() != ".msg") continue;
                const std::string name = f.path().stem().string();
                if (!is_identifier(p) || !is_identifier(name)) continue;
                const std::string id = p + "/msg/" + name;
                if (!seen.insert(id).second) continue;
                found.push_back({id, "ros", p, id, p + "::msg::" + name, p + "/msg/" + message_header(name) + ".hpp", {}, false});
            }
        }
    }
    std::sort(found.begin(), found.end(), [](const TypeRow& a, const TypeRow& b) { return a.id < b.id; });
    rows.insert(rows.end(), found.begin(), found.end());
}

std::string types_json(const std::vector<TypeRow>& rows, const std::vector<std::string>& errors) {
    auto opt = [](const std::string& s) { return s.empty() ? std::string("null") : fw::json_string(s); };
    std::string out = "{\"fw_types\":1,\"types\":[";
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const auto& r = rows[i];
        out += std::string(i ? ",\n" : "\n") + "{\"id\":" + fw::json_string(r.id) + ",\"source\":" + fw::json_string(r.source) +
               ",\"group\":" + fw::json_string(r.group) + ",\"wire\":" + opt(r.wire) + ",\"cpp\":" + opt(r.cpp) +
               ",\"header\":" + opt(r.header) + ",\"enum\":" + (r.is_enum ? strings_json(r.enum_names) : std::string("null")) + "}";
    }
    return out + "\n],\"errors\":" + strings_json(errors) + "}\n";
}

// What the headers under params/ and types/ declare and no built block uses yet (so no manifest has it): the first
// argument of a FW_PARAMS, FW_HARDWARE or FW_REGISTER_TYPE that starts a line, as it is written. Read from the text:
// one declared elsewhere, or through a macro of the project's own, is not seen and is typed by hand as before.
template <typename Add>
void declared_types(const std::string& root, const std::string& own, Add&& add) {
    if (root.empty()) return;
    std::error_code ec;
    for (const char* dir : {"params", "types"}) {
        std::vector<fs::path> files;
        for (const auto& f : fs::directory_iterator(fs::path(root) / dir, ec))
            if (f.is_regular_file(ec) && is_header_file(f.path().string())) files.push_back(f.path());
        std::sort(files.begin(), files.end());
        for (const auto& file : files) {
            std::ifstream in(file);
            for (std::string line; std::getline(in, line);) {
                // A robot's hardware (FW_HARDWARE, plan isaac-sim D10) is named as parameters are: by its C++ name
                const bool params = line.rfind("FW_PARAMS(", 0) == 0 || line.rfind("FW_HARDWARE(", 0) == 0;
                if (!params && line.rfind("FW_REGISTER_TYPE(", 0) != 0) continue;
                const auto open = line.find('('), end = line.find_first_of(",)", open);
                if (end == std::string::npos) continue;
                auto trimmed = [](std::string v) {
                    v.erase(0, v.find_first_not_of(" \t"));
                    v.erase(v.find_last_not_of(" \t") + 1);
                    return v;
                };
                const std::string cpp = trimmed(line.substr(open + 1, end - open - 1));
                std::string id = cpp, wire;  // FW_PARAMS, FW_HARDWARE: the C++ name is the ID
                if (!params) {
                    const auto q1 = line.find('"', end), q2 = q1 == std::string::npos ? q1 : line.find('"', q1 + 1);
                    if (line[end] != ',' || q2 == std::string::npos) continue;
                    id = line.substr(q1 + 1, q2 - q1 - 1);
                    // The third argument, which may be on the lines after: a .msg type is what it crosses boxes as,
                    // a VIEW is only for a tap. One that is not written as <pkg>::msg::<Name> is given as written.
                    std::string rest = line.substr(q2 + 1), third;
                    for (int depth = 1;;) {
                        std::size_t i = 0;
                        for (; i < rest.size() && depth > 0; ++i) depth += rest[i] == '(' ? 1 : rest[i] == ')' ? -1 : 0;
                        third += rest.substr(0, depth > 0 ? i : i - 1);
                        if (depth == 0 || !std::getline(in, rest)) break;
                    }
                    third = trimmed(third);
                    if (!third.empty() && third[0] == ',') third = trimmed(third.substr(1));
                    if (third.rfind("VIEW", 0) != 0) {
                        if (third.rfind("::", 0) == 0) third.erase(0, 2);
                        const auto a = third.find("::msg::");
                        const bool msg = a != std::string::npos && is_identifier(third.substr(0, a)) && is_identifier(third.substr(a + 7));
                        wire = msg ? third.substr(0, a) + "/msg/" + third.substr(a + 7) : third;
                    }
                }
                if (cpp.empty() || id.empty() || id.find_first_of(" \t") != std::string::npos) continue;
                add(TypeRow{id, "package", own + " (not built)", wire, cpp, std::string(dir) + "/" + file.filename().string(), {}, false});
            }
        }
    }
}

// Every row of fw types for the project at root (empty: none), in its order; what could not be read goes to errors
std::vector<TypeRow> collect_types(const std::string& root, std::vector<std::string>& errors) {
    const std::string own = package_name(root);
    std::vector<TypeRow> rows;
    std::set<std::string> seen;
    auto add = [&](TypeRow r) {
        if (seen.insert(r.id).second) rows.push_back(std::move(r));
    };
    // fw's own: the built-in numeric types (in-process), then the fw types of the common .msg (fw/ros/msgs)
    for (const auto& [id, cpp] : std::vector<std::pair<std::string, std::string>>{
             {"fw/bool", "bool"}, {"fw/int32", "std::int32_t"}, {"fw/int64", "std::int64_t"},
             {"fw/float32", "float"}, {"fw/float64", "double"}, {"fw/string", "std::string"}})
        add({id, "fw", "fw", "", cpp, "", {}, false});
    for (const auto& group : fw_messages())
        for (const auto& n : group.names)
            add({"fw/" + n, "fw_messages", "fw " + group.header, group.package + "/msg/" + n, "fw::" + n,
                 "fw/ros/msgs/" + group.header + ".hpp", {}, false});

    // Built packages: the types their blocks use. A header is given only for this project's package, where the
    // registration's file is relative to the package root, which is on the include path (fw_add_blocks)
    const auto idx = fw::read_package_index();
    errors.insert(errors.end(), idx.errors.begin(), idx.errors.end());
    std::vector<std::pair<std::string, YAML::Node>> later;  // .msg types: after the ROS scan
    for (const auto& p : idx.packages) {
        YAML::Node m;
        try {
            m = YAML::Load(p.json);
        } catch (const std::exception& e) {
            errors.push_back(p.manifest_path + ": " + e.what());
            continue;
        }
        for (const auto& t : m["types"]) {
            const std::string id = t["name"].as<std::string>("");
            if (id.empty()) continue;
            if (id.find("/msg/") != std::string::npos || id.find("/srv/") != std::string::npos) {
                later.emplace_back(p.package, t);
                continue;
            }
            auto str = [&](const char* k) { return t[k] && !t[k].IsNull() ? t[k].as<std::string>() : std::string(); };
            TypeRow r{id, "package", p.package, str("wire"), str("cpp"), "", {}, false};
            const std::string file = str("file");
            if (p.package == own && !file.empty() && !fs::path(file).is_absolute() && is_header_file(file)) r.header = file;
            if (t["enum"] && t["enum"].IsSequence()) {
                r.is_enum = true;
                for (const auto& v : t["enum"]) r.enum_names.push_back(v.as<std::string>());
            }
            add(std::move(r));
        }
    }
    // A built type of this project whose manifest row names no header (FW_PARAMS records none) takes what its
    // declaration gives, so a block scaffolded after the build includes it as one scaffolded before does
    std::map<std::string, std::size_t> headerless;
    for (std::size_t i = 0; i < rows.size(); ++i)
        if (rows[i].source == "package" && rows[i].group == own && rows[i].header.empty()) headerless[rows[i].id] = i;
    declared_types(root, own, [&](TypeRow r) {
        if (const auto it = headerless.find(r.id); it != headerless.end()) {
            TypeRow& built = rows[it->second];
            if (built.cpp.empty()) built.cpp = r.cpp;
            built.header = r.header;
        } else {
            add(std::move(r));
        }
    });
    ros_message_types(rows, seen);
    for (const auto& [pkg, t] : later) {  // a .msg type no prefix has (the environment changed since the build)
        const std::string id = t["name"].as<std::string>();
        const auto first = id.find('/'), last = id.rfind('/');
        const std::string p = id.substr(0, first), name = id.substr(last + 1);
        add({id, "ros", p, id, p + "::msg::" + name, p + "/msg/" + message_header(name) + ".hpp", {}, false});
    }
    return rows;
}

int types(int argc, char** argv) {
    bool json = false;
    std::string root;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--json") json = true;
        else if (a == "--root" && i + 1 < argc) root = argv[++i];
        else return usage();
    }
    if (root.empty()) root = project_root_from(fs::current_path());
    std::vector<std::string> errors;
    const auto rows = collect_types(root, errors);
    if (json) {
        std::fputs(types_json(rows, errors).c_str(), stdout);
        return 0;
    }
    print_all("fw types: ", errors);
    for (const auto& r : rows)
        std::printf("%-40s %-24s %s\n", r.id.c_str(), r.group.c_str(), r.wire.empty() ? "in-process" : r.wire.c_str());
    return 0;
}

// A resource's parameter and how it is used, as given (M6 / M8 supplement B1); not given, they do not compile
std::string resource_param(const ScaffoldPort& r, const std::string& t) {
    return (r.role == "read" ? "fw::Read<" : r.role == "write" ? "fw::Write<" : "TODO_Read_or_Write<") + t + "> " + r.name;
}
std::string resource_use(const ScaffoldPort& r) { return r.role.empty() ? "TODO_read_or_write" : r.role; }

// The file's first lines: it says that it stops the build only when it does
std::string scaffold_heading(const std::string& name, const std::string& rest) {
    return "// " + name + ": written by fw scaffold." +
           (rest.find("TODO_") != std::string::npos ? " Each TODO_ name stops the build until it is replaced." : "") + "\n";
}

std::string ros_needs(const ScaffoldTypes& types) {
    if (types.ros_packages.empty()) return {};
    std::string vars;
    for (const auto& p : types.ros_packages) vars += " ${" + p + "_TARGETS}";
    return "// CMakeLists.txt needs find_package() of " + joined(types.ros_packages, ", ") + " and fw_add_blocks(LIBRARIES fw::ros" +
           (types.image ? " fw::image" : "") + vars + ");\n// package.xml needs its <depend>.\n";
}

// period: a std::chrono expression (--period), empty when not given
std::string scaffold_text(const std::string& name, bool driver, bool as_class, const std::vector<ScaffoldPort>& inputs,
                          const std::vector<ScaffoldPort>& outputs, const std::vector<ScaffoldPort>& resources,
                          const std::string& period, ScaffoldTypes& types) {
    std::vector<std::string> clauses, outs;
    for (const auto& i : inputs) types.cpp(i.type);  // the headers in the order of the ports, inputs first
    for (const auto& o : outputs) outs.push_back("(\"" + o.name + "\", " + types.cpp(o.type) + ")");
    std::string body;
    bool chrono = driver || !period.empty();
    if (driver) {
        if (!inputs.empty()) clauses.push_back("PARAMS(" + types.cpp(inputs[0].type) + ")");
        clauses.push_back("OUTPUTS(" + joined(outs, ", ") + ")");
        std::string params = inputs.empty() ? "" : "    // Its parameters: ctx.params<" + types.cpp(inputs[0].type) + ">()\n";
        std::string send;
        for (const auto& o : outputs) send += "    // ctx.emit(\"" + o.name + "\", value, stamp);\n";
        body = "void " + name + "(fw::DriverContext& ctx) {\n" + params + send + "    while (ctx.sleep_period(" +
               (period.empty() ? "std::chrono::milliseconds(100)" : period) +
               ")) {\n        // TODO: read the source and send what it gives\n    }\n}\n";
    } else if (as_class) {
        // Every trigger input has its own handler, a sync group one, --period one. Which handler sends what is the
        // block's design, so each may send every output, as an Optional: a handler left as it is sends nothing rather
        // than a default-constructed value. Latest inputs and resources are used by every handler.
        std::vector<std::string> shared_args, ins, res, uses, emits, synced, synced_args;
        std::vector<const ScaffoldPort*> triggers;
        for (const auto& i : inputs) {
            const std::string t = types.cpp(i.type);
            if (i.role == "latest") {
                ins.push_back("(\"" + i.name + "\", " + t + ", latest)");
                shared_args.push_back("const " + t + "& " + i.name);
                uses.push_back("\"" + i.name + "\"");
            } else if (i.role == "sync") {
                synced.push_back("(\"" + i.name + "\", " + t + ")");
                synced_args.push_back("const " + t + "& " + i.name);
            } else {
                triggers.push_back(&i);
            }
        }
        for (const auto& r : resources) {
            const std::string t = types.cpp(r.type);
            shared_args.push_back(resource_param(r, t));
            res.push_back("(\"" + r.name + "\", " + t + ", " + resource_use(r) + ")");
            uses.push_back("\"" + r.name + "\"");
        }
        for (const auto& o : outputs) {
            shared_args.push_back("fw::Optional<" + types.cpp(o.type) + ">& " + o.name);
            emits.push_back("\"" + o.name + "\"");
        }
        if (!ins.empty()) clauses.push_back("INPUTS(" + joined(ins, ", ") + ")");
        if (!resources.empty()) clauses.push_back("RESOURCES(" + joined(res, ", ") + ")");
        if (!outputs.empty()) clauses.push_back("OUTPUTS(" + joined(outs, ", ") + ")");
        std::string tail;
        if (!uses.empty()) tail += ", USES(" + joined(uses, ", ") + ")";
        if (!emits.empty()) tail += ", EMITS(" + joined(emits, ", ") + ")";
        auto handler = [&](const std::string& fn, std::vector<std::string> args) {
            args.insert(args.end(), shared_args.begin(), shared_args.end());
            body += "    void " + fn + "(" + joined(args, ", ") + ") {\n        // TODO: the handler's work\n    }\n";
        };
        body = "class " + name + " {\n  public:\n"
               "    // One handler of a block runs at a time, so members need no lock. Parameters: its trigger, then USES, then EMITS.\n"
               "    // An Optional output sends nothing while it stays empty; a handler that never sends one drops it here and from EMITS.\n";
        for (const auto* i : triggers) {
            const std::string t = types.cpp(i->type);
            handler("on_" + i->name, {"const " + t + "& " + i->name});
            clauses.push_back("ON((\"" + i->name + "\", " + t + ", trigger), &" + name + "::on_" + i->name + tail + ")");
        }
        if (!synced.empty()) {
            handler("on_synced", synced_args);
            clauses.push_back("ON_SYNC((" + joined(synced, ", ") + "), &" + name + "::on_synced" + tail + ")");
        }
        if (!period.empty()) {
            handler("on_period", {});
            clauses.push_back("ON_PERIOD(" + period + ", &" + name + "::on_period" + tail + ")");
        }
        body += "};\n";
    } else {
        std::vector<std::string> args, ins, res;
        bool started = false;  // by an input; none (all latest, or no input) is a PERIOD
        for (const auto& i : inputs) {
            // One input can only be what starts it; of several, which ones do is the block's design unless given
            const std::string role = !i.role.empty() ? i.role : inputs.size() == 1 ? "trigger" : "TODO_trigger_or_latest";
            if (role != "latest") started = true;
            const std::string t = types.cpp(i.type);
            args.push_back("const " + t + "& " + i.name);
            ins.push_back("(\"" + i.name + "\", " + t + ", " + role + ")");
        }
        for (const auto& r : resources) {
            const std::string t = types.cpp(r.type);
            args.push_back(resource_param(r, t));
            res.push_back("(\"" + r.name + "\", " + t + ", " + resource_use(r) + ")");
        }
        for (const auto& o : outputs) args.push_back(types.cpp(o.type) + "& " + o.name);
        if (!ins.empty()) clauses.push_back("INPUTS(" + joined(ins, ", ") + ")");
        if (!started) clauses.push_back("PERIOD(" + (period.empty() ? std::string("TODO_period") : period) + ")");
        if (!resources.empty()) clauses.push_back("RESOURCES(" + joined(res, ", ") + ")");
        if (!outputs.empty()) clauses.push_back("OUTPUTS(" + joined(outs, ", ") + ")");
        body = "void " + name + "(" + joined(args, ", ") + ") {\n    // TODO: the block's work\n}\n";
    }
    std::string out = ros_needs(types);
    if (chrono) out += "#include <chrono>\n\n";
    out += "#include \"fw/fw.hpp\"\n";
    for (const auto& i : types.includes) out += i + "\n";
    out += "\nnamespace {\n" + body + "}  // namespace\n\n";
    out += std::string(driver ? "FW_REGISTER_DRIVER(" : as_class ? "FW_REGISTER_ALGORITHM_CLASS(" : "FW_REGISTER_ALGORITHM(") + name;
    for (const auto& c : clauses) out += ",\n    " + c;
    out += ");\n";
    return scaffold_heading(name, out) + out;
}

// An algorithm that writes devices (an actuator, §4.7): a class with an ON handler per trigger input, ON_EMERGENCY,
// WATCHDOG, and SAFE_STOP, which EMITS the :device outputs (the stop values its devices are sent). Latest inputs and resources are used
// by every handler; SAFE_STOP takes the latest inputs as Optional (it may come before any value).
std::string actuator_scaffold_text(const std::string& name, const std::vector<ScaffoldPort>& inputs,
                                   const std::vector<ScaffoldPort>& outputs, const std::optional<ScaffoldPort>& emergency,
                                   const std::vector<std::pair<std::string, std::string>>& watchdogs,
                                   const std::vector<ScaffoldPort>& resources, ScaffoldTypes& types) {
    std::vector<std::string> clauses, shared, stop_args{"fw::StopReason why"}, ins, res, outs, uses, emits, out_args,
        stop_emits, stop_outs;
    std::vector<const ScaffoldPort*> commands;
    for (const auto& i : inputs) {
        const std::string t = types.cpp(i.type);
        if (i.role == "latest") {
            ins.push_back("(\"" + i.name + "\", " + t + ", latest)");
            shared.push_back("const " + t + "& " + i.name);
            stop_args.push_back("fw::Optional<const " + t + "&> " + i.name);
            uses.push_back("\"" + i.name + "\"");
        } else {
            commands.push_back(&i);
        }
    }
    for (const auto& r : resources) {
        const std::string t = types.cpp(r.type);
        shared.push_back(resource_param(r, t));
        stop_args.push_back(resource_param(r, t));
        res.push_back("(\"" + r.name + "\", " + t + ", " + resource_use(r) + ")");
        uses.push_back("\"" + r.name + "\"");
    }
    for (const auto& o : outputs) {
        const std::string t = types.cpp(o.type);
        outs.push_back("(\"" + o.name + "\", " + t + ")");
        out_args.push_back("fw::Optional<" + t + ">& " + o.name);
        emits.push_back("\"" + o.name + "\"");
        if (o.role == "device") {
            stop_outs.push_back("fw::Optional<" + t + ">& " + o.name);
            stop_emits.push_back("\"" + o.name + "\"");
        }
    }
    if (!ins.empty()) clauses.push_back("INPUTS(" + joined(ins, ", ") + ")");
    if (!res.empty()) clauses.push_back("RESOURCES(" + joined(res, ", ") + ")");
    clauses.push_back("OUTPUTS(" + joined(outs, ", ") + ")");
    const std::string use_tail = uses.empty() ? "" : ", USES(" + joined(uses, ", ") + ")";
    const std::string tail = use_tail + ", EMITS(" + joined(emits, ", ") + ")";
    auto with = [&](std::vector<std::string> args, bool out) {
        args.insert(args.end(), shared.begin(), shared.end());
        if (out) args.insert(args.end(), out_args.begin(), out_args.end());
        return joined(args, ", ");
    };
    std::string body = "class " + name + " {\n  public:\n"
                       "    // One handler of a block runs at a time, SAFE_STOP included, so members need no lock.\n";
    for (const auto* c : commands) {
        const std::string t = types.cpp(c->type);
        body += "    void on_" + c->name + "(" + with({"const " + t + "& " + c->name}, true) +
                ") {\n        // TODO: what to send the device for this command (limits, kinematics)\n";
        for (const auto& o : outputs) body += "        // " + o.name + " = ...;\n";
        body += "    }\n";
        clauses.push_back("ON((\"" + c->name + "\", " + t + ", trigger), &" + name + "::on_" + c->name + tail + ")");
    }
    if (emergency) {
        const std::string t = types.cpp(emergency->type);
        body += "    bool on_" + emergency->name + "(" + with({"const " + t + "& " + emergency->name}, false) +
                ") {\n        // TODO: true stops it (SAFE_STOP(emergency)); commands wait for the next activate\n"
                "        return false;\n    }\n";
        clauses.push_back("ON_EMERGENCY((\"" + emergency->name + "\", " + t + ", trigger), &" + name + "::on_" +
                          emergency->name + use_tail + ")");
    }
    std::vector<std::string> all_stop = stop_args;
    all_stop.insert(all_stop.end(), stop_outs.begin(), stop_outs.end());
    body += "    // Called whenever commands stop: deactivate, a handler that threw, the watchdog, an emergency, the end of the\n"
            "    // data (why says which), once each time. What it emits is written to the devices at once. It may come before\n"
            "    // any command: make it safe to call at any time.\n"
            "    void safe_stop(" + joined(all_stop, ", ") + ") {\n"
            "        // TODO: the stop values: zero speed, brake\n";
    for (const auto& o : outputs)
        if (o.role == "device") body += "        // " + o.name + " = ...;\n";
    body += "        (void)why;\n    }\n};\n";
    clauses.push_back("SAFE_STOP(&" + name + "::safe_stop" + use_tail + ", EMITS(" + joined(stop_emits, ", ") + "))");
    for (const auto& [port, period] : watchdogs) clauses.push_back("WATCHDOG(\"" + port + "\", " + period + ")");
    std::string out = ros_needs(types);
    if (!watchdogs.empty()) out += "#include <chrono>\n\n";
    out += "#include \"fw/fw.hpp\"\n";
    for (const auto& i : types.includes) out += i + "\n";
    out += "\nnamespace {\n" + body + "}  // namespace\n\nFW_REGISTER_ALGORITHM_CLASS(" + name;
    for (const auto& c : clauses) out += ",\n    " + c;
    out += ");\n";
    return scaffold_heading(name, out) + out;
}

// A device (§4.7): a class; ON_READ emits its outputs (what it reads), an ON handler per trigger input writes it,
// ON_CONFIGURE opens it with its latest inputs (its parameters), ON_CLEANUP closes it
std::string device_scaffold_text(const std::string& name, const std::vector<ScaffoldPort>& inputs,
                                 const std::vector<ScaffoldPort>& outputs, const std::string& period, ScaffoldTypes& types) {
    std::vector<std::string> clauses, params, ins, outs, uses;
    std::vector<const ScaffoldPort*> writes;
    for (const auto& i : inputs) {
        const std::string t = types.cpp(i.type);
        if (i.role == "latest") {
            ins.push_back("(\"" + i.name + "\", " + t + ", latest)");
            params.push_back("const " + t + "& " + i.name);
            uses.push_back("\"" + i.name + "\"");
        } else {
            writes.push_back(&i);
        }
    }
    for (const auto& o : outputs) outs.push_back("(\"" + o.name + "\", " + types.cpp(o.type) + ")");
    if (!ins.empty()) clauses.push_back("INPUTS(" + joined(ins, ", ") + ")");
    if (!outs.empty()) clauses.push_back("OUTPUTS(" + joined(outs, ", ") + ")");
    std::string body = "class " + name + " {\n  public:\n"
                       "    // None of a device's calls overlap, so members need no lock. It is the only code that calls the\n"
                       "    // hardware; while the graph replays it is not opened at all.\n"
                       "    void open(" + joined(params, ", ") + ") {\n        // TODO: open the connection; throw if it cannot be\n";
    for (const auto& i : inputs)
        if (i.role == "latest") body += "        (void)" + i.name + ";\n";
    body += "    }\n    void close() {\n        // TODO: close the connection\n    }\n";
    if (!outputs.empty()) {
        body += "    void read(fw::ReadContext& ctx) {\n"
                "        // TODO: read once and send it; return soon: it is called again next cycle\n";
        for (const auto& o : outputs) body += "        // ctx.emit(\"" + o.name + "\", value, ctx.now());  // or the reading's own time\n";
        body += "        (void)ctx;\n    }\n";
        clauses.push_back("ON_READ(&" + name + "::read)");
    }
    for (const auto* w : writes) {
        const std::string t = types.cpp(w->type);
        body += "    void write_" + w->name + "(const " + t + "& " + w->name + ") {\n"
                "        // TODO: send it to the hardware\n        (void)" + w->name + ";\n    }\n";
        clauses.push_back("ON((\"" + w->name + "\", " + t + ", trigger), &" + name + "::write_" + w->name + ")");
    }
    body += "};\n";
    clauses.push_back("ON_CONFIGURE(&" + name + "::open" + (uses.empty() ? "" : ", USES(" + joined(uses, ", ") + ")") + ")");
    clauses.push_back("ON_CLEANUP(&" + name + "::close)");
    if (!period.empty()) clauses.push_back("PERIOD(" + period + ")");
    std::string out = ros_needs(types);
    if (!period.empty()) out += "#include <chrono>\n\n";
    out += "#include \"fw/fw.hpp\"\n";
    for (const auto& i : types.includes) out += i + "\n";
    out += "\nnamespace {\n" + body + "}  // namespace\n\nFW_REGISTER_DEVICE(" + name;
    for (const auto& c : clauses) out += ",\n    " + c;
    out += ");\n";
    return scaffold_heading(name, out) + out;
}

// A BT leaf (§4.13, M8 S5): action, stateful action or condition. Latest inputs are const T& (FAILURE without a value),
// inout ports fw::InOut<T>&; the stateful handlers send outputs as fw::Optional, so a handler that leaves one sends nothing.
std::string bt_scaffold_text(const std::string& name, const std::string& kind, bool as_class,
                             const std::vector<ScaffoldPort>& inputs, const std::vector<ScaffoldPort>& inouts,
                             const std::vector<ScaffoldPort>& outputs, const std::vector<ScaffoldPort>& resources,
                             ScaffoldTypes& types) {
    std::vector<std::string> ins, res, outs, uses, emits;
    std::vector<std::string> in_args, halted_args, res_args, out_args, opt_args;
    for (const auto& i : inputs) {
        const std::string t = types.cpp(i.type);
        ins.push_back("(\"" + i.name + "\", " + t + ", latest)");
        in_args.push_back("const " + t + "& " + i.name);
        halted_args.push_back("fw::Optional<const " + t + "&> " + i.name);
        uses.push_back("\"" + i.name + "\"");
    }
    for (const auto& i : inouts) {
        const std::string t = types.cpp(i.type);
        ins.push_back("(\"" + i.name + "\", " + t + ", inout)");
        in_args.push_back("fw::InOut<" + t + ">& " + i.name);
        halted_args.push_back("fw::InOut<" + t + ">& " + i.name);
        uses.push_back("\"" + i.name + "\"");
    }
    std::vector<std::string> res_uses;
    for (const auto& r : resources) {
        const std::string t = types.cpp(r.type);
        res.push_back("(\"" + r.name + "\", " + t + ", " + resource_use(r) + ")");
        res_args.push_back(resource_param(r, t));
        res_uses.push_back("\"" + r.name + "\"");
    }
    for (const auto& o : outputs) {
        const std::string t = types.cpp(o.type);
        outs.push_back("(\"" + o.name + "\", " + t + ")");
        out_args.push_back(t + "& " + o.name);
        opt_args.push_back("fw::Optional<" + t + ">& " + o.name);
        emits.push_back("\"" + o.name + "\"");
    }
    auto cat = [](std::vector<std::string> a, const std::vector<std::string>& b) {
        a.insert(a.end(), b.begin(), b.end());
        return a;
    };
    std::vector<std::string> clauses;
    if (!ins.empty()) clauses.push_back("INPUTS(" + joined(ins, ", ") + ")");
    if (!res.empty()) clauses.push_back("RESOURCES(" + joined(res, ", ") + ")");
    if (!outs.empty()) clauses.push_back("OUTPUTS(" + joined(outs, ", ") + ")");
    auto handler = [&](const std::string& clause, const std::string& fn, bool with_resources) {
        std::string h = clause + "(&" + name + "::" + fn;
        const auto u = with_resources ? cat(uses, res_uses) : uses;
        if (!u.empty()) h += ", USES(" + joined(u, ", ") + ")";
        if (!emits.empty()) h += ", EMITS(" + joined(emits, ", ") + ")";
        return h + ")";
    };
    const bool condition = kind == "bt_condition";
    const std::string what = condition ? "the condition" : "the action";
    std::string body;
    if (kind == "bt_stateful") {
        const auto args = cat(cat(in_args, res_args), opt_args);
        body = "class " + name + " {\n  public:\n"
               "    // A stateful action (§4.13): start on the first tick, running on the next ones until it is done, halted\n"
               "    // when its parent no longer needs it. One handler runs at a time, so members need no lock.\n"
               "    fw::bt::Status start(" + joined(args, ", ") + ") {\n"
               "        // TODO: begin the work\n        return fw::bt::Status::RUNNING;\n    }\n"
               "    fw::bt::Status running(" + joined(args, ", ") + ") {\n"
               "        // TODO: SUCCESS or FAILURE when done, RUNNING until then\n        return fw::bt::Status::SUCCESS;\n    }\n"
               "    void halted(" + joined(cat(halted_args, opt_args), ", ") + ") {\n"
               "        // TODO: stop the work (its inputs may have no value here)\n    }\n};\n";
        clauses.push_back(handler("ON_START", "start", true));
        clauses.push_back(handler("ON_RUNNING", "running", true));
        clauses.push_back(handler("ON_HALTED", "halted", false));
    } else if (as_class) {
        body = "class " + name + " {\n  public:\n"
               "    // One handler runs at a time, so members need no lock. Outputs are written whatever it returns.\n"
               "    fw::bt::Status tick(" + joined(cat(cat(in_args, res_args), out_args), ", ") + ") {\n"
               "        // TODO: " + what + "'s work\n        return fw::bt::Status::SUCCESS;\n    }\n};\n";
        clauses.push_back(handler("ON_TICK", "tick", true));
    } else {
        body = "fw::bt::Status " + name + "(" + joined(cat(cat(in_args, res_args), out_args), ", ") + ") {\n"
               "    // TODO: " + what + "'s work" + (outs.empty() ? "" : "; the outputs are written whatever it returns") +
               "\n    return fw::bt::Status::SUCCESS;\n}\n";
    }
    std::string out = "// A BT leaf: it runs in tree files only (graphs/trees/*.tree.yaml, §4.13).\n" + ros_needs(types);
    out += "#include \"fw/fw.hpp\"\n";
    for (const auto& i : types.includes) out += i + "\n";
    out += "\nnamespace {\n" + body + "}  // namespace\n\n";
    const bool cls = as_class || kind == "bt_stateful";
    out += std::string(condition ? (cls ? "FW_REGISTER_BT_CONDITION_CLASS(" : "FW_REGISTER_BT_CONDITION(")
                                 : (cls ? "FW_REGISTER_BT_ACTION_CLASS(" : "FW_REGISTER_BT_ACTION(")) + name;
    for (const auto& c : clauses) out += ",\n    " + c;
    out += ");\n";
    return scaffold_heading(name, out) + out;
}

// --period: a whole number and its unit, as a std::chrono expression; empty when it is not one
std::string chrono_period(const std::string& v) {
    static const std::vector<std::pair<std::string, std::string>> units = {
        {"ns", "nanoseconds"}, {"us", "microseconds"}, {"ms", "milliseconds"}, {"s", "seconds"}};
    for (const auto& [unit, name] : units) {
        if (v.size() <= unit.size() || v.compare(v.size() - unit.size(), unit.size(), unit) != 0) continue;
        const std::string n = v.substr(0, v.size() - unit.size());
        if (!std::all_of(n.begin(), n.end(), [](unsigned char c) { return std::isdigit(c); })) continue;
        if (n.size() > 12 || std::stoll(n) == 0) return {};
        return "std::chrono::" + name + "(" + std::to_string(std::stoll(n)) + ")";
    }
    return {};
}

// ---- What a scaffolded file needs of the build: added to CMakeLists.txt and package.xml ----
// The file would not build until its packages are found and linked, so they are added where the two files say such
// things already. Only what is missing is added, so a second run changes nothing; a file whose form is not the one
// fw new writes is left as it is, and what it needs is said instead.
struct BuildNeeds {
    std::vector<std::string> added;  // "CMakeLists.txt: added find_package(sensor_msgs REQUIRED)"
    std::vector<std::string> left;   // what was not added, and why
};

struct CMakeCall {
    std::size_t at = 0, inner = 0, close = 0;  // the command's name, the first character after "(", and the ")"
};

// The uncommented calls of a command. Its arguments here have no ")" of their own (${x_TARGETS}, names).
std::vector<CMakeCall> cmake_calls(const std::string& text, const std::string& name) {
    std::vector<CMakeCall> out;
    for (std::size_t at = text.find(name); at != std::string::npos; at = text.find(name, at + 1)) {
        if (at > 0 && (std::isalnum(static_cast<unsigned char>(text[at - 1])) || text[at - 1] == '_')) continue;
        std::size_t open = at + name.size();
        while (open < text.size() && (text[open] == ' ' || text[open] == '\t')) ++open;
        if (open >= text.size() || text[open] != '(') continue;
        const auto line = text.rfind('\n', at);
        const auto hash = text.find('#', line == std::string::npos ? 0 : line + 1);
        if (hash != std::string::npos && hash < at) continue;
        const auto close = text.find(')', open);
        if (close == std::string::npos) continue;
        out.push_back({at, open + 1, close});
    }
    return out;
}

struct Token {
    std::string text;
    std::size_t at = 0;
};

std::vector<Token> tokens_of(const std::string& text, std::size_t from, std::size_t to) {
    std::vector<Token> out;
    for (std::size_t i = from; i < to;) {
        if (std::isspace(static_cast<unsigned char>(text[i]))) {
            ++i;
            continue;
        }
        std::size_t e = i;
        while (e < to && !std::isspace(static_cast<unsigned char>(text[e]))) ++e;
        out.push_back({text.substr(i, e - i), i});
        i = e;
    }
    return out;
}

// CMakeLists.txt with the packages found and linked; as it was, with the reason in `needs.left`, when it has not one
// fw_add_blocks() to add them to or no find_package() to put theirs after
std::string cmake_with(const std::string& before, const std::vector<std::string>& packages, bool image, BuildNeeds& needs) {
    std::string text = before;
    std::vector<std::string> found, linked;  // what was added, in the file's order
    const auto leave = [&](const std::string& why) {
        needs.left.push_back("CMakeLists.txt was not changed: " + why);
        return before;
    };
    const auto calls = cmake_calls(text, "fw_add_blocks");
    if (calls.size() != 1) return leave(calls.empty() ? "it has no fw_add_blocks() call" : "it has more than one fw_add_blocks() call");
    const CMakeCall call = calls[0];

    std::vector<std::string> libraries = {"fw::ros"};
    if (image) libraries.push_back("fw::image");
    for (const auto& p : packages) libraries.push_back("${" + p + "_TARGETS}");
    const auto tokens = tokens_of(text, call.inner, call.close);
    static const std::set<std::string> keywords = {"PACKAGE", "SOURCE_DIR", "INSTALL_COMPONENT", "LIBRARIES"};
    std::size_t first = tokens.size(), last = tokens.size();  // the LIBRARIES keyword, and the last of its values
    for (std::size_t i = 0; i < tokens.size(); ++i)
        if (tokens[i].text == "LIBRARIES") {
            first = last = i;
            while (last + 1 < tokens.size() && !keywords.count(tokens[last + 1].text)) ++last;
            break;
        }
    std::vector<std::string> missing;
    for (const auto& l : libraries) {
        bool there = false;
        for (std::size_t i = first + 1; i <= last && i < tokens.size(); ++i) there = there || tokens[i].text == l;
        if (!there) missing.push_back(l);
    }
    if (!missing.empty()) {
        std::string insert;
        std::size_t at;
        if (first == tokens.size()) {  // no LIBRARIES yet: at the end of the arguments
            at = tokens.empty() ? call.inner : tokens.back().at + tokens.back().text.size();
            insert = std::string(tokens.empty() ? "" : " ") + "LIBRARIES";
            for (const auto& l : missing) insert += " " + l;
        } else {  // after the last one, on a line of its own when they are
            at = tokens[last].at + tokens[last].text.size();
            const auto line = text.rfind('\n', tokens[last].at);
            const bool own_line = last > first && line != std::string::npos && line > call.inner &&
                                  text.find_first_not_of(" \t", line + 1) == tokens[last].at;
            const std::string sep = own_line ? "\n" + text.substr(line + 1, tokens[last].at - line - 1) : " ";
            for (const auto& l : missing) insert += sep + l;
        }
        text.insert(at, insert);
        for (const auto& l : missing) linked.push_back("CMakeLists.txt: added " + l + " to fw_add_blocks(LIBRARIES)");
    }

    // find_package(): after the last one before fw_add_blocks(), which is above the insertion just made
    const auto finds = cmake_calls(text, "find_package");
    std::size_t after = std::string::npos;
    std::vector<std::string> unfound;
    for (const auto& p : packages) {
        bool there = false;
        for (const auto& f : finds) {
            const auto t = tokens_of(text, f.inner, f.close);
            there = there || (!t.empty() && t[0].text == p);
        }
        if (!there) unfound.push_back(p);
    }
    for (const auto& f : finds)
        if (f.at < call.at) after = f.close;
    if (!unfound.empty()) {
        if (after == std::string::npos) return leave("it has no find_package() before fw_add_blocks() to put the others after");
        auto eol = text.find('\n', after);
        if (eol == std::string::npos) eol = text.size();
        std::string insert;
        for (const auto& p : unfound) {
            insert += "\nfind_package(" + p + " REQUIRED)";
            found.push_back("CMakeLists.txt: added find_package(" + p + " REQUIRED)");
        }
        text.insert(eol, insert);
    }
    needs.added.insert(needs.added.end(), found.begin(), found.end());
    needs.added.insert(needs.added.end(), linked.begin(), linked.end());
    return text;
}

// package.xml with a <depend> for each package it has none for (of any kind: depend, build_depend, exec_depend)
std::string package_xml_with(const std::string& before, const std::vector<std::string>& packages, BuildNeeds& needs) {
    std::string text = before;
    std::vector<std::string> missing;
    for (const auto& p : packages) {
        bool there = false;
        for (std::size_t at = text.find(">" + p + "</"); at != std::string::npos && !there; at = text.find(">" + p + "</", at + 1)) {
            const auto open = text.rfind('<', at);
            there = open != std::string::npos && at >= 6 && text.compare(at - 6, 6, "depend") == 0 && text.compare(open, 2, "</") != 0;
        }
        if (!there) missing.push_back(p);
    }
    if (missing.empty()) return text;
    // After the last dependency there is; with none, before <export>, or else before the end
    std::size_t at = std::string::npos;
    for (const char* tag : {"</depend>", "</build_depend>", "</exec_depend>", "</buildtool_depend>"}) {
        const auto last = text.rfind(tag);
        if (last != std::string::npos && (at == std::string::npos || last > at)) at = last;
    }
    std::string indent = "  ", insert;
    if (at != std::string::npos) {
        const auto line = text.rfind('\n', at);
        const auto start = line == std::string::npos ? 0 : line + 1;
        indent = text.substr(start, text.find('<', start) - start);
        at = text.find('\n', at);
        if (at == std::string::npos) at = text.size();
        for (const auto& p : missing) insert += "\n" + indent + "<depend>" + p + "</depend>";
    } else {
        for (const char* tag : {"<export>", "</package>"})
            if (at == std::string::npos && text.find(tag) != std::string::npos) at = text.find(tag);
        if (at == std::string::npos) {
            needs.left.push_back("package.xml was not changed: it has no <package> to put a <depend> in");
            return before;
        }
        const auto line = text.rfind('\n', at);
        at = line == std::string::npos ? 0 : line + 1;  // the start of that tag's line
        for (const auto& p : missing) insert += indent + "<depend>" + p + "</depend>\n";
    }
    text.insert(at, insert);
    for (const auto& p : missing) needs.added.push_back("package.xml: added <depend>" + p + "</depend>");
    return text;
}

// Both files, for what the scaffolded file uses. This package's own messages are generated in it, which is more than a
// line to add: they are left to be said.
BuildNeeds add_build_needs(const std::string& root, const ScaffoldTypes& types) {
    BuildNeeds needs;
    const std::string own = package_name(root);
    std::vector<std::string> packages;
    for (const auto& p : types.ros_packages)
        if (p != own) packages.push_back(p);
    const fs::path cmake = fs::path(root) / "CMakeLists.txt", xml = fs::path(root) / "package.xml";
    std::string cmake_text, xml_text;
    if (!read_text(cmake, cmake_text)) {
        needs.left.push_back("CMakeLists.txt was not changed: it cannot be read");
    } else {
        if (packages.size() != types.ros_packages.size() && cmake_calls(cmake_text, "rosidl_generate_interfaces").empty())
            needs.left.push_back("CMakeLists.txt was not changed for " + own + "'s own messages: it has no rosidl_generate_interfaces()");
        const std::string now = packages.empty() ? cmake_text : cmake_with(cmake_text, packages, types.image, needs);
        if (now != cmake_text && !(std::ofstream(cmake, std::ios::binary | std::ios::trunc) << now).flush())
            needs.left.push_back("CMakeLists.txt was not changed: it cannot be written");
    }
    if (packages.empty()) return needs;
    if (!read_text(xml, xml_text)) {
        needs.left.push_back("package.xml was not changed: it cannot be read");
    } else {
        const std::string now = package_xml_with(xml_text, packages, needs);
        if (now != xml_text && !(std::ofstream(xml, std::ios::binary | std::ios::trunc) << now).flush())
            needs.left.push_back("package.xml was not changed: it cannot be written");
    }
    return needs;
}

// ---- fw scaffold --kind params|type: a struct of the project and what declares it ----
struct ScaffoldField {
    std::string name, type, value;  // value: a C++ literal; empty when no default was given
};

// The C++ literal of a field's default, or empty and why it cannot be one
std::string field_literal(const std::string& type, const std::string& v, std::string& why) {
    if (type == "bool") {
        if (v == "true" || v == "false") return v;
        why = "a bool is true or false";
    } else if (type == "int") {
        const std::size_t digits = !v.empty() && v[0] == '-' ? 1 : 0;
        if (v.size() > digits && v.size() <= digits + 9 && std::all_of(v.begin() + digits, v.end(), [](unsigned char c) { return std::isdigit(c); })) return v;
        why = "an int is a whole number of at most 9 digits";
    } else if (type == "double") {
        // A plain decimal number, so that the YAML and the C++ read the same
        std::size_t i = !v.empty() && v[0] == '-' ? 1 : 0, whole = 0, part = 0;
        while (i < v.size() && std::isdigit(static_cast<unsigned char>(v[i]))) ++i, ++whole;
        const bool dot = i < v.size() && v[i] == '.';
        if (dot) ++i;
        while (i < v.size() && std::isdigit(static_cast<unsigned char>(v[i]))) ++i, ++part;
        if (i == v.size() && whole > 0 && (!dot || part > 0)) return dot ? v : v + ".0";
        why = "a double is a decimal number, as 0.5 or -3";
    } else {
        std::string out = "\"";
        for (const char c : v) {
            if (static_cast<unsigned char>(c) < 0x20) {
                why = "a string's default is one line of text";
                return {};
            }
            if (c == '"' || c == '\\') out += '\\';
            out += c;
        }
        return out + "\"";
    }
    return {};
}

// ---- TypeAdapter scaffolding (fw scaffold --kind adapter, --kind type --to): §4.5, plan isaac-sim D4 ----
struct AdapterMsg {
    std::string pkg, name;  // sensor_msgs, JointState
    std::string id() const { return pkg + "/msg/" + name; }
    std::string cpp() const { return pkg + "::msg::" + name; }
    std::string include() const { return pkg + "/msg/" + message_header(name) + ".hpp"; }
};

// sensor_msgs/msg/JointState, sensor_msgs/JointState or sensor_msgs::msg::JointState
std::optional<AdapterMsg> adapter_msg(std::string s) {
    if (s.rfind("::", 0) == 0) s.erase(0, 2);
    AdapterMsg m;
    if (const auto a = s.find("::msg::"); a != std::string::npos) {
        m = {s.substr(0, a), s.substr(a + 7)};
    } else if (const auto b = s.find("/msg/"); b != std::string::npos) {
        m = {s.substr(0, b), s.substr(b + 5)};
    } else if (const auto c = s.find('/'); c != std::string::npos && s.find('/', c + 1) == std::string::npos) {
        m = {s.substr(0, c), s.substr(c + 1)};
    }
    if (!is_identifier(m.pkg) || !is_identifier(m.name)) return std::nullopt;
    return m;
}

// A .msg's file under the prefixes of AMENT_PREFIX_PATH (the first has it), or empty
fs::path msg_file(const AdapterMsg& m) {
    const char* env = std::getenv("AMENT_PREFIX_PATH");
    std::stringstream prefixes(env ? env : "");
    for (std::string prefix; std::getline(prefixes, prefix, ':');) {
        std::error_code ec;
        const fs::path f = fs::path(prefix) / "share" / m.pkg / "msg" / (m.name + ".msg");
        if (!prefix.empty() && fs::is_regular_file(f, ec)) return f;
    }
    return {};
}

std::string trimmed_text(std::string v) {
    v.erase(0, v.find_first_not_of(" \t\r"));
    v.erase(v.find_last_not_of(" \t\r") + 1);
    return v;
}

// A .msg's fields as its file writes them (type and name; comments and constants left out)
std::vector<std::string> msg_fields(const fs::path& file) {
    std::vector<std::string> out;
    std::ifstream in(file);
    for (std::string line; std::getline(in, line);) {
        line = trimmed_text(line.substr(0, line.find('#')));
        if (line.empty() || line.find('=') != std::string::npos) continue;
        std::stringstream words(line);
        std::string type, name;
        if (words >> type >> name) out.push_back(type + " " + name);
    }
    return out;
}

// The members of `struct <name> {...}` as the header writes them, one line each: what is directly inside its braces
// and ends a declaration with ';' (no functions, no nested bodies). Empty when it is not found there.
std::vector<std::string> struct_members(const fs::path& header, const std::string& name) {
    std::ifstream in(header);
    std::vector<std::string> out;
    int depth = 0;
    bool inside = false;
    for (std::string line; std::getline(in, line);) {
        const std::string t = trimmed_text(line);
        if (!inside) {
            const std::string head = "struct " + name;
            const auto at = t.find(head);
            if (at == std::string::npos) continue;
            const std::string rest = trimmed_text(t.substr(at + head.size()));
            if (rest.empty() || rest[0] != '{') continue;  // a declaration, or another name that starts with it
            inside = true;
            depth = 0;
        }
        const int before = depth;
        for (const char c : t) depth += c == '{' ? 1 : c == '}' ? -1 : 0;
        if (before == 1 && depth == 1 && !t.empty() && t.rfind("//", 0) != 0) {
            const std::string code = trimmed_text(t.substr(0, t.find("//")));
            if (!code.empty() && code.back() == ';' && code.find('(') == std::string::npos) out.push_back(t);
        }
        if (inside && depth <= 0 && t.find('}') != std::string::npos) break;
    }
    return out;
}

// The specialization: the two conversions to fill in, each with what both sides hold as comments. `members` are the
// type's (empty: not read; `where` says where it is)
std::string adapter_specialization(const std::string& cpp, const std::string& id, const AdapterMsg& m,
                                   const std::vector<std::string>& members, const std::string& where,
                                   const std::vector<std::string>& fields) {
    std::string own = "        //   " + cpp + (where.empty() ? "" : " (" + where + ")") + ":\n";
    for (const auto& f : members) own += "        //     " + f + "\n";
    if (members.empty()) own += "        //     (its fields)\n";
    std::string msg = "        //   " + m.id() + ":\n";
    bool header = false;
    for (const auto& f : fields) {
        const bool h = f == "std_msgs/Header header" || f == "Header header";
        header = header || h;
        msg += "        //     " + f + (h ? "   (leave header.stamp: fw writes it)" : "") + "\n";
    }
    if (fields.empty()) msg += "        //     (its fields: share/" + m.pkg + "/msg/" + m.name + ".msg)\n";
    std::string text =
        "// " + id + " <-> " + m.id() + " (REP 2007):\n// " + id + " crosses boxes and the sim bridges as this message.\n"
        "// Fill in the two conversions. A value the other side cannot hold: throw std::invalid_argument.\n";
    if (header)
        text += "// header.stamp is not set here: fw writes the envelope's stamp into it when sent (§4.3) and reads it back\n"
                "// when received.\n";
    text += "template <>\n"
            "struct rclcpp::TypeAdapter<" + cpp + ", " + m.cpp() + "> {\n"
            "    using is_specialized = std::true_type;\n"
            "    using custom_type = " + cpp + ";\n"
            "    using ros_message_type = " + m.cpp() + ";\n"
            "    static void convert_to_ros_message(const custom_type& src, ros_message_type& dst) {\n"
            "        // TODO: dst from src\n" + own + msg +
            "        (void)src;\n"
            "        (void)dst;\n"
            "    }\n"
            "    static void convert_to_custom(const ros_message_type& src, custom_type& dst) {\n"
            "        // TODO: dst from src\n" + msg + own +
            "        (void)src;\n"
            "        (void)dst;\n"
            "    }\n"
            "};\n";
    return text;
}

// The includes the specialization needs
std::string adapter_includes(const AdapterMsg& m) {
    return "#include <stdexcept>\n#include <type_traits>\n\n#include <" + m.include() + ">\n#include <rclcpp/type_adapter.hpp>\n";
}

// The package finds and links the message's package (CMakeLists.txt, package.xml), as a block's scaffold does
void adapter_build_needs(const std::string& root, const AdapterMsg& m) {
    ScaffoldTypes t;
    t.ros_packages.push_back(m.pkg);
    const BuildNeeds needs = add_build_needs(root, t);
    for (const auto& x : needs.added) std::printf("fw scaffold: %s\n", x.c_str());
    for (const auto& x : needs.left) std::printf("fw scaffold: %s\n", x.c_str());
}

// The type's registration, for its new adapter (plan sim-usability A5): in its header, the one
// FW_REGISTER_TYPE(<type>, "<id>") that starts a line and ends on it, as fw scaffold --kind type writes it, gets the
// message as its third argument, and the adapter's include goes on the line before (FW_REGISTER_TYPE is at the file's
// top level, after the struct, so the include is too). The header in another form (the registration folded over lines,
// written twice, not there) is left as it was: false, and what to do is said instead. So is one that cannot be written.
bool register_adapter(const fs::path& header, const std::string& cpp, const std::string& id, const std::string& include,
                      const std::string& msg_cpp) {
    std::string text;
    {
        std::ifstream in(header, std::ios::binary);
        if (!in) return false;
        std::stringstream ss;
        ss << in.rdbuf();
        text = ss.str();
    }
    auto bare = [](std::string v) {
        v = trimmed_text(v);
        if (v.rfind("::", 0) == 0) v.erase(0, 2);
        return v;
    };
    const std::string head = "FW_REGISTER_TYPE(";
    std::size_t line_at = 0, close_at = 0;  // the registration's line, and its ')'
    int found = 0;
    bool included = false, crlf = false;
    for (std::size_t start = 0; start < text.size();) {
        const std::size_t end = std::min(text.find('\n', start), text.size());
        std::string line = text.substr(start, end - start);
        const bool cr = !line.empty() && line.back() == '\r';
        if (cr) line.pop_back();
        if (trimmed_text(line) == include) included = true;
        const auto comma = line.rfind(head, 0) == 0 ? line.find(',', head.size()) : std::string::npos;
        const auto q1 = comma == std::string::npos ? comma : line.find('"', comma);
        const auto q2 = q1 == std::string::npos ? q1 : line.find('"', q1 + 1);
        const auto shut = q2 == std::string::npos ? q2 : line.find_first_not_of(" \t", q2 + 1);
        if (shut != std::string::npos && line[shut] == ')' && trimmed_text(line.substr(comma + 1, q1 - comma - 1)).empty() &&
            bare(line.substr(head.size(), comma - head.size())) == bare(cpp) && line.substr(q1 + 1, q2 - q1 - 1) == id) {
            std::string rest = trimmed_text(line.substr(shut + 1));
            if (!rest.empty() && rest[0] == ';') rest = trimmed_text(rest.substr(1));
            if (rest.empty() || rest.rfind("//", 0) == 0) {
                ++found;
                line_at = start;
                close_at = start + shut;
                crlf = cr;
            }
        }
        start = end + 1;
    }
    if (found != 1) return false;
    text.insert(close_at, ", " + msg_cpp);
    if (!included) text.insert(line_at, include + (crlf ? "\r\n" : "\n"));
    // Written beside it and moved over it, so that a failed write leaves the header as it was
    const fs::path next = header.string() + ".fw-scaffold";
    std::error_code ignored, moved;
    {
        std::ofstream out(next, std::ios::binary | std::ios::trunc);
        out << text;
        if (!out.flush()) {
            fs::remove(next, ignored);
            return false;
        }
    }
    const auto perms = fs::status(header, ignored).permissions();
    if (perms != fs::perms::unknown) fs::permissions(next, perms, ignored);
    fs::rename(next, header, moved);
    if (!moved) return true;
    fs::remove(next, ignored);
    return false;
}

// The .msg of --to, or why not
std::optional<AdapterMsg> adapter_target(const std::string& to, std::vector<std::string>& fields) {
    const auto m = adapter_msg(to);
    if (!m) {
        std::fprintf(stderr, "fw scaffold: --to %s: a .msg type is written as <package>/msg/<Name>, e.g. sensor_msgs/msg/JointState\n", to.c_str());
        return std::nullopt;
    }
    const fs::path f = msg_file(*m);
    if (f.empty()) {
        std::fprintf(stderr, "fw scaffold: no prefix of AMENT_PREFIX_PATH has %s (share/%s/msg/%s.msg): source the ROS 2 environment that builds it\n",
                     m->id().c_str(), m->pkg.c_str(), m->name.c_str());
        return std::nullopt;
    }
    fields = msg_fields(f);
    return m;
}

int scaffold_adapter(int argc, char** argv) {
    std::string type, to, root;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--kind" && i + 1 < argc) ++i;
        else if (a == "--to" && i + 1 < argc) to = argv[++i];
        else if (a == "--root" && i + 1 < argc) root = argv[++i];
        else if (!a.empty() && a[0] != '-' && type.empty()) type = a;
        else return usage();
    }
    if (type.empty() || to.empty()) {
        std::fprintf(stderr, "fw scaffold: --kind adapter takes the type and the message: fw scaffold <pkg>/<Type> --kind adapter --to <pkg>/msg/<Name>\n");
        return 1;
    }
    root = root.empty() ? project_root_from(fs::current_path()) : project_root_from(root);
    if (root.empty()) {
        std::fprintf(stderr, "fw scaffold: no package.xml in this folder or above; run it in the project or give --root\n");
        return 1;
    }
    const std::string pkg = package_name(root);
    std::vector<std::string> fields;
    const auto m = adapter_target(to, fields);
    if (!m) return 1;
    // The type: its ID (<pkg>/<Name>), its bare name in this package, or its C++ name
    const std::string id = type.find('/') == std::string::npos && type.find("::") == std::string::npos ? pkg + "/" + type : type;
    std::vector<std::string> unread;
    std::optional<TypeRow> row;
    for (const auto& r : collect_types(root, unread))
        if (r.id == id || r.cpp == type || r.cpp == "::" + type) row = r;
    if (!row) {
        std::fprintf(stderr, "fw scaffold: the project has no type %s; a new one with its adapter: fw scaffold <Name> --kind type --to %s\n",
                     id.c_str(), m->id().c_str());
        return 1;
    }
    const bool own = row->source == "package" && (row->group == pkg || row->group == pkg + " (not built)");
    if (!own || row->cpp.empty() || row->header.empty()) {
        std::fprintf(stderr, "fw scaffold: %s is not a type of this project's types/ (%s): its adapter is written where it is declared\n",
                     row->id.c_str(), row->group.c_str());
        return 1;
    }
    if (row->wire == m->id()) {
        std::fprintf(stderr, "fw scaffold: %s crosses as %s already; nothing was written\n", row->id.c_str(), m->id().c_str());
        return 1;
    }
    if (!row->wire.empty()) {
        std::fprintf(stderr, "fw scaffold: %s crosses as %s (its FW_REGISTER_TYPE's third argument); a type has one .msg form; nothing was written\n",
                     row->id.c_str(), row->wire.c_str());
        return 1;
    }
    const std::string name = row->cpp.substr(row->cpp.rfind(':') == std::string::npos ? 0 : row->cpp.rfind(':') + 1);
    const std::string rel = "types/" + message_header(name) + "_ros.hpp";
    const fs::path file = fs::path(root) / rel;
    std::error_code ec;
    if (fs::exists(file, ec)) {
        std::fprintf(stderr, "fw scaffold: %s exists; nothing was written\n", file.string().c_str());
        return 1;
    }
    const auto members = struct_members(fs::path(root) / row->header, name);
    std::string text = "#pragma once\n// The TypeAdapter of " + row->id + ": written by fw scaffold --kind adapter.\n"
                       "// " + row->header + " includes it after the struct, before its FW_REGISTER_TYPE (which names " + m->cpp() + "):\n"
                       "// it needs " + row->cpp + " declared, and does not include its header.\n\n" +
                       adapter_includes(*m) + "\n" + adapter_specialization(row->cpp, row->id, *m, members, row->header, fields);
    std::ofstream f(file, std::ios::binary);
    f << text;
    if (!f.flush()) {
        std::fprintf(stderr, "fw scaffold: cannot write %s\n", file.string().c_str());
        return 1;
    }
    std::printf("fw scaffold: wrote %s\n", file.string().c_str());
    const std::string include = "#include \"" + rel + "\"";
    const std::string registration = "FW_REGISTER_TYPE(" + row->cpp + ", \"" + row->id + "\", " + m->cpp() + ")";
    if (register_adapter(fs::path(root) / row->header, row->cpp, row->id, include, m->cpp()))
        std::printf("fw scaffold: %s includes it now, before its FW_REGISTER_TYPE, which names the message:\n    %s\n    %s\n",
                    row->header.c_str(), include.c_str(), registration.c_str());
    else
        std::printf("fw scaffold: by hand, in %s: include it before the type's FW_REGISTER_TYPE, at the file's top level "
                    "(after its namespace closes), and give that the message:\n    %s\n    %s\n",
                    row->header.c_str(), include.c_str(), registration.c_str());
    adapter_build_needs(root, *m);
    return 0;
}

int scaffold_struct(int argc, char** argv) {
    std::string name, kind, root, to;
    std::vector<ScaffoldField> fields;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--kind" && i + 1 < argc) {
            kind = argv[++i];
        } else if (a == "--to" && i + 1 < argc) {
            to = argv[++i];
        } else if (a == "--root" && i + 1 < argc) {
            root = argv[++i];
        } else if (a == "--field" && i + 1 < argc) {
            // <name>:<type>[=<default>]: the default is everything after the first '='
            const std::string v = argv[++i];
            const auto colon = v.find(':'), eq = v.find('=', colon == std::string::npos ? 0 : colon);
            ScaffoldField f{v.substr(0, colon), colon == std::string::npos ? "" : v.substr(colon + 1, eq == std::string::npos ? eq : eq - colon - 1), ""};
            if (!is_identifier(f.name)) {
                std::fprintf(stderr, "fw scaffold: '%s' cannot be a field's name: letters, digits and _, not starting with a digit\n", f.name.c_str());
                return 1;
            }
            if (f.type != "bool" && f.type != "int" && f.type != "double" && f.type != "string") {
                std::fprintf(stderr, "fw scaffold: --field %s: its type is bool, int, double or string, as %s:double=0.5; another type is written by hand\n",
                             v.c_str(), f.name.c_str());
                return 1;
            }
            if (std::any_of(fields.begin(), fields.end(), [&](const ScaffoldField& o) { return o.name == f.name; })) {
                std::fprintf(stderr, "fw scaffold: field '%s' is given twice\n", f.name.c_str());
                return 1;
            }
            if (eq != std::string::npos) {
                std::string why;
                f.value = field_literal(f.type, v.substr(eq + 1), why);
                if (f.value.empty()) {
                    std::fprintf(stderr, "fw scaffold: --field %s: %s\n", v.c_str(), why.c_str());
                    return 1;
                }
            }
            fields.push_back(std::move(f));
        } else if (!a.empty() && a[0] != '-' && name.empty()) {
            name = a;
        } else if (a == "--input" || a == "--output" || a == "--inout" || a == "--resource" || a == "--period" || a == "--class") {
            std::fprintf(stderr, "fw scaffold: %s is a block's; --kind %s takes --field\n", a.c_str(), kind.empty() ? "params or type" : kind.c_str());
            return 1;
        } else {
            return usage();
        }
    }
    const bool params = kind == "params";
    if (name.empty()) return usage();
    if (params && !to.empty()) {
        std::fprintf(stderr, "fw scaffold: --to is a type's (--kind type): parameters do not cross as a message\n");
        return 1;
    }
    std::vector<std::string> msg_fields_of;
    std::optional<AdapterMsg> msg;
    if (!to.empty() && !(msg = adapter_target(to, msg_fields_of))) return 1;
    if (!is_identifier(name)) {
        std::fprintf(stderr, "fw scaffold: '%s' cannot be a struct's name: it is a C++ name (letters, digits and _, not starting with a digit)\n", name.c_str());
        return 1;
    }
    root = root.empty() ? project_root_from(fs::current_path()) : project_root_from(root);
    if (root.empty()) {
        std::fprintf(stderr, "fw scaffold: no package.xml in this folder or above; run it in the project or give --root\n");
        return 1;
    }
    const std::string pkg = package_name(root);
    if (!is_identifier(pkg)) {
        std::fprintf(stderr, "fw scaffold: the package's name '%s' (package.xml) cannot be the struct's namespace\n", pkg.c_str());
        return 1;
    }
    const std::string cpp = pkg + "::" + name, id = params ? cpp : pkg + "/" + name;
    std::vector<std::string> unread;
    for (const auto& r : collect_types(root, unread))
        if (r.id == id || r.cpp == cpp) {
            std::fprintf(stderr, "fw scaffold: there is a %s already%s; nothing was written\n", r.id.c_str(),
                         r.header.empty() ? "" : (" (" + r.header + ")").c_str());
            return 1;
        }
    const fs::path file = fs::path(root) / (params ? "params" : "types") / (message_header(name) + ".hpp");
    std::error_code ec;
    if (fs::exists(file, ec)) {
        std::fprintf(stderr, "fw scaffold: %s exists; nothing was written\n", file.string().c_str());
        return 1;
    }
    const bool strings = std::any_of(fields.begin(), fields.end(), [](const ScaffoldField& f) { return f.type == "string"; });
    std::string text = "#pragma once\n// " + name + ": written by fw scaffold." +
                       (params ? " RANGE(lo, hi), DESC(\"text\") and GROUP are added to its FW_PARAMS by hand (fw/params.hpp).\n"
                               : " It is a port's or a resource's type as " + id + ".\n") +
                       "\n" + (strings ? "#include <string>\n\n" : "") + (msg ? adapter_includes(*msg) + "\n" : "") +
                       "#include \"fw/fw.hpp\"\n\nnamespace " + pkg + " {\n\nstruct " + name + " {\n";
    std::vector<std::string> members;
    std::string declared;
    for (const auto& f : fields) {
        const std::string zero = f.type == "bool" ? " = false" : f.type == "string" ? "" : " = 0";
        text += "    " + (f.type == "string" ? std::string("std::string") : f.type) + " " + f.name +
                (f.value.empty() ? zero : " = " + f.value) + ";" +
                (params && f.value.empty() ? "  // no DEFAULT: the file must give it" : "") + "\n";
        members.push_back((f.type == "string" ? std::string("std::string") : f.type) + " " + f.name + ";");
        declared += ",\n          FIELD(" + f.name + (f.value.empty() ? "" : ", DEFAULT(" + f.value + ")") + ")";
    }
    if (fields.empty()) text += "    // its fields\n";
    text += "};\n\n}  // namespace " + pkg + "\n\n";
    if (msg) text += adapter_specialization(cpp, id, *msg, members, "", msg_fields_of) + "\n";
    text += params ? "FW_PARAMS(" + cpp + declared + ")\n"
                   : "FW_REGISTER_TYPE(" + cpp + ", \"" + id + "\"" + (msg ? ", " + msg->cpp() : std::string()) + ")\n";
    fs::create_directories(file.parent_path(), ec);
    std::ofstream f(file, std::ios::binary);
    f << text;
    if (!f.flush()) {
        std::fprintf(stderr, "fw scaffold: cannot write %s\n", file.string().c_str());
        return 1;
    }
    std::printf("fw scaffold: wrote %s\n", file.string().c_str());
    std::printf("fw scaffold: its type is %s%s\n", id.c_str(), msg ? (", crossing as " + msg->id()).c_str() : "");
    if (msg) adapter_build_needs(root, *msg);
    return 0;
}

int scaffold(int argc, char** argv) {
    for (int i = 0; i + 1 < argc; ++i)
        if (std::strcmp(argv[i], "--kind") == 0 && (std::strcmp(argv[i + 1], "params") == 0 || std::strcmp(argv[i + 1], "type") == 0))
            return scaffold_struct(argc, argv);
        else if (std::strcmp(argv[i], "--kind") == 0 && std::strcmp(argv[i + 1], "adapter") == 0)
            return scaffold_adapter(argc, argv);
    std::string name, kind, root, period_arg;
    std::vector<ScaffoldPort> inputs, outputs, resources, inouts, emergencies;
    std::vector<std::pair<std::string, std::string>> watchdog_args;  // port, duration as given
    bool as_class = false;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        std::vector<ScaffoldPort>* ports = a == "--input" ? &inputs : a == "--output" ? &outputs : a == "--resource" ? &resources
                                           : a == "--inout" ? &inouts : a == "--emergency" ? &emergencies : nullptr;
        if (ports && i + 1 < argc) {
            // <port>[=<type>][:<role>]: neither a port's name nor a type ID has a ':'; a C++ name's '::' is not a role
            const std::string v = argv[++i];
            auto colon = v.rfind(':');
            if (colon != std::string::npos && colon > 0 && v[colon - 1] == ':') colon = std::string::npos;
            const std::string head = v.substr(0, colon);
            const auto eq = head.find('=');
            ScaffoldPort port{head.substr(0, eq), eq == std::string::npos ? "" : head.substr(eq + 1),
                              colon == std::string::npos ? "" : v.substr(colon + 1)};
            if (!is_identifier(port.name)) {
                std::fprintf(stderr, "fw scaffold: '%s' cannot be a port's name: letters, digits and _, not starting with a digit\n", port.name.c_str());
                return 1;
            }
            const bool role_ok = colon == std::string::npos ||
                                 (ports == &inputs && (port.role == "trigger" || port.role == "latest" || port.role == "sync")) ||
                                 (ports == &outputs && port.role == "device") ||
                                 (ports == &resources && (port.role == "read" || port.role == "write"));
            if (!role_ok) {
                std::fprintf(stderr, "fw scaffold: '%s' of %s: %s\n", port.role.c_str(), port.name.c_str(),
                             ports == &inputs      ? "an input is trigger, latest or sync"
                             : ports == &resources ? "a resource is read or write"
                             : ports == &outputs   ? "an output is :device when it writes a device, else it says nothing"
                                                   : "only an input, an output or a resource says how it is used");
                return 1;
            }
            // Unique within the block, whatever their kind (register.hpp checks it too, in a harder message)
            for (const auto* list : {&inputs, &outputs, &resources, &inouts, &emergencies})
                if (std::any_of(list->begin(), list->end(), [&](const ScaffoldPort& p) { return p.name == port.name; })) {
                    std::fprintf(stderr, "fw scaffold: port '%s' is given twice: a block's ports have names of their own\n", port.name.c_str());
                    return 1;
                }
            ports->push_back(std::move(port));
        } else if (a == "--watchdog" && i + 1 < argc) {  // <port>=<duration>: of an algorithm that writes a device (§4.7)
            const std::string v = argv[++i];
            const auto eq = v.find('=');
            if (eq == std::string::npos || eq == 0) {
                std::fprintf(stderr, "fw scaffold: --watchdog %s: give the command port and its time, as cmd=200ms\n", v.c_str());
                return 1;
            }
            watchdog_args.push_back({v.substr(0, eq), v.substr(eq + 1)});
        } else if (a == "--kind" && i + 1 < argc) {
            kind = argv[++i];
        } else if (a == "--root" && i + 1 < argc) {
            root = argv[++i];
        } else if (a == "--period" && i + 1 < argc) {
            period_arg = argv[++i];
        } else if (a == "--class") {
            as_class = true;
        } else if (!a.empty() && a[0] != '-' && name.empty()) {
            name = a;
        } else {
            return usage();
        }
    }
    const bool bt = kind == "bt_action" || kind == "bt_stateful" || kind == "bt_condition";
    const bool device = kind == "device";
    // An algorithm that writes a device (an actuator, §4.7): one of its outputs is :device
    const bool actuator = std::any_of(outputs.begin(), outputs.end(), [](const ScaffoldPort& p) { return p.role == "device"; });
    if (name.empty() || (kind != "algorithm" && kind != "driver" && !device && !bt)) return usage();
    if (actuator && kind != "algorithm") {
        std::fprintf(stderr, "fw scaffold: :device is an algorithm's output, one that writes a device (§4.7)\n");
        return 1;
    }
    if (!is_identifier(name)) {
        std::fprintf(stderr, "fw scaffold: '%s' cannot be a block's name: it is a C++ name (letters, digits and _, not starting with a digit)\n", name.c_str());
        return 1;
    }
    const std::string period = period_arg.empty() ? "" : chrono_period(period_arg);
    if (!period_arg.empty() && period.empty()) {
        std::fprintf(stderr, "fw scaffold: --period %s: a whole number above 0 and ns, us, ms or s, as 100ms\n", period_arg.c_str());
        return 1;
    }
    if (!actuator && (!emergencies.empty() || !watchdog_args.empty())) {
        std::fprintf(stderr, "fw scaffold: --emergency and --watchdog stop what writes a device: give the output it writes "
                             "as --output <port>=<type>:device (§4.7)\n");
        return 1;
    }
    std::vector<std::pair<std::string, std::string>> watchdogs;  // port, std::chrono expression
    if (actuator) {
        if (!period.empty() || as_class) {
            std::fprintf(stderr, "fw scaffold: %s: an algorithm that writes a device is always a class, run by its commands (§4.7)\n",
                         !period.empty() ? "--period" : "--class");
            return 1;
        }
        if (emergencies.size() > 1) {
            std::fprintf(stderr, "fw scaffold: one --emergency port ('%s' is a second)\n", emergencies[1].name.c_str());
            return 1;
        }
        if (const auto w = std::find_if(inputs.begin(), inputs.end(), [](const ScaffoldPort& p) { return p.role == "sync"; });
            w != inputs.end()) {
            std::fprintf(stderr, "fw scaffold: %s:sync: an algorithm that writes a device has trigger or latest inputs (§4.7)\n", w->name.c_str());
            return 1;
        }
        if (std::none_of(inputs.begin(), inputs.end(), [](const ScaffoldPort& p) { return p.role != "latest"; })) {
            std::fprintf(stderr, "fw scaffold: an algorithm that writes a device needs a command: an --input that is not :latest\n");
            return 1;
        }
        for (const auto& [port, d] : watchdog_args) {
            const auto c = std::find_if(inputs.begin(), inputs.end(), [&](const ScaffoldPort& p) { return p.name == port; });
            if (c == inputs.end() || c->role == "latest") {
                std::fprintf(stderr, "fw scaffold: --watchdog %s: watches a command, an --input that is not :latest\n", port.c_str());
                return 1;
            }
            const std::string chrono = chrono_period(d);
            if (chrono.empty()) {
                std::fprintf(stderr, "fw scaffold: --watchdog %s=%s: a whole number above 0 and ns, us, ms or s, as 200ms\n",
                             port.c_str(), d.c_str());
                return 1;
            }
            if (std::any_of(watchdogs.begin(), watchdogs.end(), [&](const auto& w) { return w.first == port; })) {
                std::fprintf(stderr, "fw scaffold: --watchdog %s is given twice\n", port.c_str());
                return 1;
            }
            watchdogs.push_back({port, chrono});
        }
        for (auto& i : inputs)
            if (i.role.empty()) i.role = "trigger";  // each command has its handler
        for (auto& e : emergencies)
            if (!e.role.empty()) {
                std::fprintf(stderr, "fw scaffold: --emergency %s: it is a trigger port; give no role\n", e.name.c_str());
                return 1;
            }
    }
    if (device) {
        if (as_class) {
            std::fprintf(stderr, "fw scaffold: --class: a device is always a class (§4.7)\n");
            return 1;
        }
        if (!resources.empty()) {
            std::fprintf(stderr, "fw scaffold: a device has no resources ('%s'): it holds its connection itself (§4.7)\n",
                         resources[0].name.c_str());
            return 1;
        }
        if (const auto w = std::find_if(inputs.begin(), inputs.end(), [](const ScaffoldPort& p) { return p.role == "sync"; });
            w != inputs.end()) {
            std::fprintf(stderr, "fw scaffold: %s:sync: what a device writes is a trigger input; its parameters are latest (§4.7)\n",
                         w->name.c_str());
            return 1;
        }
        for (auto& i : inputs)
            if (i.role.empty()) i.role = "trigger";  // each is something it writes
        if (outputs.empty() && std::none_of(inputs.begin(), inputs.end(), [](const ScaffoldPort& p) { return p.role == "trigger"; })) {
            std::fprintf(stderr, "fw scaffold: a device reads (--output), writes (an --input that is not :latest), or both (§4.7)\n");
            return 1;
        }
        if (!period.empty() && outputs.empty()) {
            std::fprintf(stderr, "fw scaffold: --period is how often a device reads; it needs an --output (§4.7)\n");
            return 1;
        }
    }
    if (!bt && !inouts.empty()) {
        std::fprintf(stderr, "fw scaffold: --inout is a BT leaf's port (fw::InOut, §4.13); --kind bt_action or bt_stateful\n");
        return 1;
    }
    if (kind == "bt_condition" && (!outputs.empty() || !inouts.empty())) {
        std::fprintf(stderr, "fw scaffold: a condition writes nothing ('%s'); a leaf that writes is a bt_action\n",
                     (!outputs.empty() ? outputs : inouts)[0].name.c_str());
        return 1;
    }
    if (bt) {
        if (const auto w = std::find_if(inputs.begin(), inputs.end(), [](const ScaffoldPort& p) { return !p.role.empty() && p.role != "latest"; });
            w != inputs.end()) {
            std::fprintf(stderr, "fw scaffold: %s:%s: a BT leaf's inputs are latest; its tree ticks it, not its data (§4.13)\n", w->name.c_str(), w->role.c_str());
            return 1;
        }
        if (!period.empty()) {
            std::fprintf(stderr, "fw scaffold: --period: a BT leaf is ticked by its tree (§4.13)\n");
            return 1;
        }
        if (const auto w = std::find_if(resources.begin(), resources.end(), [](const ScaffoldPort& p) { return p.role == "write"; });
            kind == "bt_condition" && w != resources.end()) {
            std::fprintf(stderr, "fw scaffold: a condition writes nothing ('%s'); a leaf that writes is a bt_action\n", w->name.c_str());
            return 1;
        }
    }
    for (const char* reserved : {"name", "child", "children"})
        for (const auto* list : {&inputs, &outputs, &inouts})
            if (bt && std::any_of(list->begin(), list->end(), [&](const ScaffoldPort& p) { return p.name == reserved; })) {
                std::fprintf(stderr, "fw scaffold: '%s' is a reserved word of tree files and cannot be a BT leaf's port\n", reserved);
                return 1;
            }
    const bool driver = kind == "driver";
    if (driver && as_class) {
        std::fprintf(stderr, "fw scaffold: a driver is a function; --class is for an algorithm\n");
        return 1;
    }
    if (driver && !resources.empty()) {
        std::fprintf(stderr, "fw scaffold: a driver has no resources ('%s')\n", resources[0].name.c_str());
        return 1;
    }
    if (driver && (inputs.size() > 1 || (inputs.size() == 1 && inputs[0].name != "params"))) {
        const auto wrong = std::find_if(inputs.begin(), inputs.end(), [](const ScaffoldPort& p) { return p.name != "params"; });
        std::fprintf(stderr, "fw scaffold: a driver's only input is 'params', not '%s'\n", wrong->name.c_str());
        return 1;
    }
    if (driver && !inputs.empty() && !inputs[0].role.empty()) {
        std::fprintf(stderr, "fw scaffold: a driver's params are not trigger, latest or sync: it reads them when it wants\n");
        return 1;
    }
    if (kind == "algorithm" && !actuator) {  // one that writes a device was checked above: a class run by its commands
        // What starts it (§4.1): the registration's rules, said before a file is written
        auto count = [&](const char* role) {
            return std::count_if(inputs.begin(), inputs.end(), [&](const ScaffoldPort& p) { return p.role == role; });
        };
        const auto syncs = count("sync"), unset = count("");
        if (syncs == 1) {
            std::fprintf(stderr, "fw scaffold: a sync input is paired with another by time stamp: give two or more, or make it trigger\n");
            return 1;
        }
        // Not given: the only input triggers it; in a class each input does
        const auto triggers = count("trigger") + (as_class || inputs.size() == 1 ? unset : 0);
        const auto sources = triggers + (syncs > 0 ? 1 : 0) + (period.empty() ? 0 : 1);
        if (as_class && sources == 0) {
            std::fprintf(stderr, "fw scaffold: --class gives each --input a handler, and there is none to start it: a trigger or sync input, or --period\n");
            return 1;
        }
        if (!as_class && sources > 1) {
            std::fprintf(stderr, "fw scaffold: %ld things start it (trigger inputs, a sync group, --period): a function has one; --class gives each a handler\n",
                         static_cast<long>(sources));
            return 1;
        }
        if (!as_class && !period.empty() && unset > 0) {
            std::fprintf(stderr, "fw scaffold: --period starts an algorithm that no input starts: give its inputs :latest\n");
            return 1;
        }
        if (as_class) {
            for (const auto& [fn, taken] : {std::pair<const char*, bool>{"synced", syncs > 0}, {"period", !period.empty()}})
                if (const auto w = std::find_if(inputs.begin(), inputs.end(), [&](const ScaffoldPort& p) {
                        return p.name == fn && (p.role.empty() || p.role == "trigger"); });
                    taken && w != inputs.end()) {
                    std::fprintf(stderr, "fw scaffold: the handler on_%s is the %s's; the input '%s' needs another name\n", fn,
                                 syncs > 0 && std::string(fn) == "synced" ? "sync group" : "timer", w->name.c_str());
                    return 1;
                }
        }
    }
    root = root.empty() ? project_root_from(fs::current_path()) : project_root_from(root);
    if (root.empty()) {
        std::fprintf(stderr, "fw scaffold: no package.xml in this folder or above; run it in the project or give --root\n");
        return 1;
    }
    // This project's own types (fw types): the header that declares one is included. What could not be read leaves
    // those types unknown, which does not compile, so it is not an error here.
    ScaffoldTypes types;
    std::vector<std::string> unread;
    for (const auto& r : collect_types(root, unread))
        if (r.source == "package" && !r.header.empty() && !r.cpp.empty()) types.own[r.id] = {r.cpp, r.header};
    const fs::path file =
        fs::path(root) / (driver ? "drivers" : device ? "devices" : "algorithms") / name / (name + ".cpp");
    std::error_code ec;
    if (fs::exists(file, ec)) {
        std::fprintf(stderr, "fw scaffold: %s exists; nothing was written\n", file.string().c_str());
        return 1;
    }
    fs::create_directories(file.parent_path(), ec);
    const std::optional<ScaffoldPort> emergency = emergencies.empty() ? std::nullopt : std::optional<ScaffoldPort>(emergencies[0]);
    std::string text = bt         ? bt_scaffold_text(name, kind, as_class, inputs, inouts, outputs, resources, types)
                       : actuator ? actuator_scaffold_text(name, inputs, outputs, emergency, watchdogs, resources, types)
                       : device   ? device_scaffold_text(name, inputs, outputs, period, types)
                                  : scaffold_text(name, driver, as_class, inputs, outputs, resources, period, types);
    // The packages its types come from: added to the build's two files; the file says what it needs only when they
    // could not be
    BuildNeeds needs;
    if (!types.ros_packages.empty()) {
        needs = add_build_needs(root, types);
        if (needs.left.empty()) {
            const std::string said = ros_needs(types);
            if (const auto at = text.find(said); at != std::string::npos) text.erase(at, said.size());
        }
    }
    std::ofstream f(file, std::ios::binary);
    f << text;
    if (!f.flush()) {
        std::fprintf(stderr, "fw scaffold: cannot write %s\n", file.string().c_str());
        return 1;
    }
    std::printf("fw scaffold: wrote %s\n", file.string().c_str());
    if (device && !outputs.empty() && period.empty())
        std::printf("fw scaffold: it has no PERIOD: the graph says how often it reads (period:), or it runs in a group\n");
    for (const auto& a : needs.added) std::printf("fw scaffold: %s\n", a.c_str());
    for (const auto& l : needs.left) std::printf("fw scaffold: %s\n", l.c_str());
    return 0;
}

// ---- fw bt (§4.13, M8 S5): BT.CPP XML <-> tree files ----
fw::btxml::Catalog bt_catalog() {
    std::vector<std::string> manifests;
    for (const auto& p : fw::read_package_index().packages) manifests.push_back(p.json);
    return fw::btxml::catalog_from_manifests(manifests);
}

void print_notes(const char* prefix, const std::vector<fw::btxml::Note>& v) {
    for (const auto& n : v) {
        std::string where = n.file;
        if (!where.empty() && n.line > 0) where += ":" + std::to_string(n.line);
        std::fprintf(stderr, "%s%s%s\n", prefix, where.empty() ? "" : (where + ": ").c_str(), n.message.c_str());
    }
}

void print_report(const fw::btxml::Report& r) {
    print_notes("error: ", r.errors);
    print_notes("warning: ", r.warnings);
    print_notes("not carried over: ", r.dropped);
    for (const auto& [tree, keys] : r.candidates)
        std::fprintf(stderr, "note: %s has no inputs: (BT.CPP trees have no interface); keys read and never written, which "
                             "may be its inputs (with mode and queue): %s\n", tree.c_str(), joined(keys, ", ").c_str());
    if (!r.scaffold.empty()) {
        std::fprintf(stderr, "note: BT algorithms to write, e.g. with:\n");
        for (const auto& c : r.scaffold) std::fprintf(stderr, "  %s\n", c.c_str());
    }
}

// The path of `p` relative to the project's graphs/ folder; empty (and a message) when it is not inside it
std::string under_graphs(const fs::path& p, std::string& graphs, const char* what, const char* tool) {
    std::error_code ec;
    const fs::path abs = fs::absolute(p, ec).lexically_normal();
    const std::string root = project_root_from(abs);
    if (root.empty()) {
        std::fprintf(stderr, "%s: no package.xml above %s; %s is in a project's graphs/ folder\n", tool, abs.string().c_str(), what);
        return {};
    }
    graphs = (fs::path(root) / "graphs").string();
    std::string rel = abs.lexically_relative(fs::path(graphs)).generic_string();
    if (rel.empty() || rel == ".." || rel.rfind("../", 0) == 0) {
        std::fprintf(stderr, "%s: %s is not under %s; %s is in the project's graphs/ folder\n", tool, abs.string().c_str(),
                     graphs.c_str(), what);
        return {};
    }
    return rel;
}

int bt(int argc, char** argv) {
    if (argc < 1) return usage();
    const std::string sub = argv[0];
    if (sub == "trace") return fw::rec::bt_trace_command(argc - 1, argv + 1);  // §6 M9 S1b-3
    std::vector<std::string> args;
    bool force = false, json = false;
    std::string out;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--force" && sub == "import") force = true;
        else if (a == "--json") json = true;
        else if (a == "-o" && sub == "export" && i + 1 < argc) out = argv[++i];
        else if (!a.empty() && a[0] != '-') args.push_back(a);
        else return usage();
    }
    if (sub == "import") {
        if (args.size() != 2) return usage();
        std::string graphs;
        std::string dir = under_graphs(args[1], graphs, "the folder for the tree files", "fw bt");
        if (dir.empty() && graphs.empty()) return 1;
        if (dir.empty()) {
            std::error_code ec;
            if (fs::absolute(args[1], ec).lexically_normal() != fs::path(graphs).lexically_normal()) return 1;
        }
        if (dir == ".") dir.clear();
        auto r = fw::btxml::import_xml(args[0], dir, bt_catalog());
        const auto written = fw::btxml::write_import(r, graphs, force);
        if (json) std::printf("%s\n", fw::btxml::report_json(r.report, written, nullptr).c_str());
        else {
            print_report(r.report);
            for (const auto& w : written) std::printf("fw bt import: wrote %s\n", (fs::path(graphs) / w).string().c_str());
        }
        return r.report.errors.empty() ? 0 : 1;
    }
    if (sub == "export") {
        if (args.size() != 1) return usage();
        std::string graphs;
        const std::string tree = under_graphs(args[0], graphs, "a tree file", "fw bt");
        if (tree.empty()) return 1;
        auto r = fw::btxml::export_tree(graphs, tree, bt_catalog());
        std::vector<std::string> written;
        if (r.report.errors.empty() && !out.empty()) {
            std::ofstream f(out, std::ios::binary | std::ios::trunc);
            f << r.xml;
            if (!f.flush()) r.report.errors.push_back({"", 0, "cannot write " + out});
            else written.push_back(out);
        }
        if (json) {
            std::printf("%s\n", fw::btxml::report_json(r.report, written, out.empty() ? &r.xml : nullptr).c_str());
        } else {
            print_report(r.report);
            if (r.report.errors.empty() && out.empty()) std::fputs(r.xml.c_str(), stdout);
            for (const auto& w : written) std::fprintf(stderr, "fw bt export: wrote %s\n", w.c_str());
        }
        return r.report.errors.empty() ? 0 : 1;
    }
    return usage();
}

// ---- fw data (§4.4): backups of data:// files; restore goes through fw_agent, which knows the boxes using them ----
int data(int argc, char** argv) {
    if (argc < 1) return usage();
    const std::string sub = argv[0];
    std::string root, uri;
    std::optional<long> backup;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--root" && i + 1 < argc) root = argv[++i];
        else if (a == "--backup" && i + 1 < argc) backup = std::strtol(argv[++i], nullptr, 10);
        else if (uri.empty()) uri = a;
        else return usage();
    }
    if ((sub != "backups" && sub != "restore") || uri.empty() || (sub == "restore") != backup.has_value() ||
        (backup && *backup < 0))
        return usage();
    if (uri.rfind("data://", 0) != 0 || uri.size() == 7) {
        std::fprintf(stderr, "fw data: '%s' is not a data:// URI\n", uri.c_str());
        return 1;
    }
    root = root.empty() ? project_root_from(fs::current_path()) : fs::absolute(root).lexically_normal().string();
    if (root.empty()) {
        std::fprintf(stderr, "fw data: no package.xml in this folder or above; run it in the project or give --root\n");
        return 1;
    }
    const std::string path = fw::data::data_path(root, uri);
    std::string error;
    const YAML::Node r = agent_request(sub == "backups" ? "{\"op\":\"data_backups\",\"path\":" + fw::json_string(path) + "}"
                                                        : "{\"op\":\"data_restore\",\"path\":" + fw::json_string(path) +
                                                              ",\"backup\":" + std::to_string(*backup) + "}",
                                       error);
    if (!error.empty() || !r["ok"] || !r["ok"].as<bool>()) {
        std::fprintf(stderr, "fw data %s: %s\n", sub.c_str(), error.empty() ? r["error"].as<std::string>().c_str() : error.c_str());
        return 1;
    }
    if (sub == "restore") {
        std::printf("%s\n", r["note"].as<std::string>().c_str());
        return 0;
    }
    std::size_t n = 0;
    for (const auto& b : r["backups"])  // newest first: the number restore takes
        std::printf("%zu  %s  %s\n", n++, b["name"].as<std::string>().c_str(), b["clean"].as<bool>() ? "clean" : "after_crash");
    if (n == 0) std::printf("no backups of %s\n", path.c_str());
    return 0;
}

int params(int argc, char** argv) {
    if (argc < 1) return usage();
    const std::string sub = argv[0];
    std::string root, group;
    std::vector<std::string> rest;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--root" && i + 1 < argc) root = argv[++i];
        else if (a == "--group" && i + 1 < argc) group = argv[++i];
        else rest.push_back(a);
    }
    if (root.empty()) root = project_root_from(fs::current_path());
    else root = fs::absolute(root).lexically_normal().string();
    if (root.empty()) {
        std::fprintf(stderr, "fw params: no package.xml in this folder or above; run it in the project or give --root\n");
        return 1;
    }
    std::string file, scope;  // config://<file>[#<scope>]
    auto parse_uri = [&](const std::string& u) {
        if (u.rfind("robot://", 0) == 0) {  // plan isaac-sim D10
            std::fprintf(stderr, "fw params: '%s': robot:// is read-only: a robot's hardware is changed in its robot.yaml\n", u.c_str());
            return false;
        }
        if (u.rfind("config://", 0) != 0) {
            std::fprintf(stderr, "fw params: '%s' is not a config:// URI\n", u.c_str());
            return false;
        }
        const std::string r = u.substr(9);
        const auto h = r.find('#');
        file = r.substr(0, h);
        scope = h == std::string::npos ? "" : r.substr(h + 1);
        return !file.empty();
    };
    const std::string base = "\"root\":" + fw::json_string(root);
    std::string error;
    if (sub == "set") {
        if (rest.size() != 2 || !parse_uri(rest[0])) return usage();
        if (scope.empty() || scope[0] != '/') {
            std::fprintf(stderr, "fw params set: name the key with #/... (config://%s#/key)\n", file.c_str());
            return 2;
        }
        const std::string path = (fs::path(root) / "config" / file).string();
        const auto r = agent_request("{\"op\":\"set\"," + base + ",\"path\":" + fw::json_string(path) + ",\"key\":" +
                                         fw::json_string(scope) + ",\"value\":" + fw::json_string(rest[1]) + "}",
                                     error);
        if (!r) {
            std::fprintf(stderr, "fw params set: %s\n", error.c_str());
            return 1;
        }
        if (!r["ok"].as<bool>()) {
            if (r["error"]) std::fprintf(stderr, "fw params set: %s\n", r["error"].as<std::string>().c_str());
            for (const auto& e : r["errors"]) std::fprintf(stderr, "fw params set: %s\n", e.as<std::string>().c_str());
            return 1;
        }
        const std::string g = r["group"].as<std::string>();
        std::printf("%s = %s: applied, pending (group '%s')%s\n", rest[0].c_str(), rest[1].c_str(), g.empty() ? "(default)" : g.c_str(),
                    r["persist"].as<bool>() ? "; fw params commit writes it to the file" : "; PERSIST(never): never written to the file");
        return 0;
    }
    if (sub != "diff" && sub != "commit" && sub != "discard") return usage();
    if (rest.size() > 1 || (rest.size() == 1 && !parse_uri(rest[0]))) return usage();
    const std::string req = "{\"op\":" + fw::json_string(sub) + "," + base + ",\"file\":" + fw::json_string(file) +
                            ",\"scope\":" + fw::json_string(scope) + ",\"group\":" + fw::json_string(group) + "}";
    const auto r = agent_request(req, error);
    if (!r) {
        std::fprintf(stderr, "fw params %s: %s\n", sub.c_str(), error.c_str());
        return 1;
    }
    if (r["error"]) {
        std::fprintf(stderr, "fw params %s: %s\n", sub.c_str(), r["error"].as<std::string>().c_str());
        return 1;
    }
    if (sub == "diff") {
        if (r["lines"].size() == 0) std::printf("no pending changes\n");
        std::string last;
        for (const auto& l : r["lines"]) {
            const std::string w = where_of(l);
            if (w != last) std::printf("%s\n", w.c_str());
            last = w;
            std::printf("  %s: %s -> %s", l["key"].as<std::string>().c_str(),
                        l["now"].IsNull() ? "(not in the file)" : l["now"].as<std::string>().c_str(), l["value"].as<std::string>().c_str());
            if (l["conflict"].as<bool>()) std::printf("   CONFLICT: the file changed since this was set");
            if (!l["persist"].as<bool>()) std::printf("   (PERSIST(never): not saved)");
            if (l["applied"] && !l["applied"].as<bool>()) std::printf("   (proposed by an algorithm: takes effect when committed)");
            std::printf("\n");
        }
        return 0;
    }
    if (sub == "commit") {
        for (const auto& l : r["written"])
            std::printf("written: config/%s %s = %s\n", l["file"].as<std::string>().c_str(), l["key"].as<std::string>().c_str(),
                        l["value"].as<std::string>().c_str());
        for (const auto& n : r["notes"]) std::printf("note: %s\n", n.as<std::string>().c_str());
        for (const auto& e : r["refused"]) std::fprintf(stderr, "not committed: %s\n", e.as<std::string>().c_str());
        if (r["written"].size() == 0 && r["refused"].size() == 0) std::printf("nothing to commit\n");
        return r["refused"].size() == 0 ? 0 : 1;
    }
    for (const auto& l : r["lines"])
        std::printf("discarded: config/%s %s (%s)\n", l["file"].as<std::string>().c_str(), l["key"].as<std::string>().c_str(),
                    l["value"].as<std::string>().c_str());
    if (r["lines"].size() == 0) std::printf("nothing to discard\n");
    return 0;
}

// The user documentation of this fw version (fw docs): the first folder with a README.md of FW_DOCS_DIR, the
// installed share/fw/docs beside this executable's bin/, and the source tree's docs/ for a build tree's fw.
std::optional<std::filesystem::path> docs_dir() {
    namespace fs = std::filesystem;
    std::vector<fs::path> candidates;
    if (const char* env = std::getenv("FW_DOCS_DIR"); env && *env) candidates.emplace_back(env);
    std::error_code ec;
    if (const fs::path exe = fs::read_symlink("/proc/self/exe", ec); !ec)
        candidates.push_back(exe.parent_path().parent_path() / "share" / "fw" / "docs");
#ifdef FW_DOCS_SOURCE_DIR
    candidates.emplace_back(FW_DOCS_SOURCE_DIR);
#endif
    for (const auto& c : candidates)
        if (fs::is_regular_file(c / "README.md", ec)) return fs::weakly_canonical(c, ec);
    return std::nullopt;
}

int docs(int argc, char** argv) {
    if (argc > 1 || (argc == 1 && std::strcmp(argv[0], "--path") != 0)) return usage();
    const auto dir = docs_dir();
    if (!dir) {
        std::fprintf(stderr, "fw docs: the documentation is not installed with this fw (looked for share/fw/docs beside "
                             "the fw executable; FW_DOCS_DIR sets the folder)\n");
        return 1;
    }
    std::printf("%s\n", dir->string().c_str());
    return 0;
}

// fw skill: the Claude Code skill of this fw version; --update writes it to the project's .claude/skills/fw/SKILL.md,
// as fw new did, so a project made with an older fw gets this version's. The file belongs to fw: what a project adds
// for Claude goes in its CLAUDE.md.
// ---- fw robots root (plan isaac-sim D10): the host folder of the robot repositories, at /robots ----
// The project's .devcontainer/devcontainer.json gets (or changes) its one mount of that folder; the container sees it
// after a Rebuild Container.
// The source of a devcontainer.json mount at target, its fields in any order ("source=<folder>,target=/robots,
// type=bind,readonly"); "" when the line has none
std::string mount_source(const std::string& line, const std::string& target) {
    const auto t = line.find("target=" + target);
    if (t == std::string::npos) return {};
    const auto open = line.rfind('"', t), close = line.find('"', t);
    const auto from = open == std::string::npos ? 0 : open + 1;
    std::stringstream item(line.substr(from, close == std::string::npos ? std::string::npos : close - from));
    for (std::string field; std::getline(item, field, ',');)
        if (field.rfind("source=", 0) == 0) return field.substr(7);
    return {};
}

int robots(int argc, char** argv) {
    const std::string target = fw::sim_protocol::robots_root;
    if (argc < 1 || std::strcmp(argv[0], "root") != 0) {
        std::fprintf(stderr, "usage: fw robots root [<host folder> | --json] [--root <project>]   (no folder: shows the one set)\n");
        return 2;
    }
    std::string host, root;
    bool json = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--root" && i + 1 < argc) root = argv[++i];
        else if (a == "--json") json = true;
        else if (host.empty() && !a.empty() && a[0] != '-') host = a;
        else return usage();
    }
    if (json && !host.empty()) return usage();  // --json shows the one set
    root = root.empty() ? project_root_from(fs::current_path()) : project_root_from(root);
    if (root.empty()) {
        std::fprintf(stderr, "fw robots root: no package.xml in this folder or above; run it in the project or give --root\n");
        return 1;
    }
    const fs::path file = fs::path(root) / ".devcontainer" / "devcontainer.json";
    std::string text;
    {
        std::ifstream in(file, std::ios::binary);
        if (!in) {
            std::fprintf(stderr, "fw robots root: %s cannot be read (fw new writes it)\n", file.string().c_str());
            return 1;
        }
        std::stringstream ss;
        ss << in.rdbuf();
        text = ss.str();
    }
    // The line of the mount at the robots root, written or commented out
    std::vector<std::string> lines;
    {
        std::stringstream ss(text);
        for (std::string l; std::getline(ss, l);) lines.push_back(l);
    }
    std::size_t at = lines.size();
    for (std::size_t i = 0; i < lines.size(); ++i)
        if (lines[i].find("target=" + target + ",") != std::string::npos || lines[i].find("target=" + target + "\"") != std::string::npos)
            at = i;
    if (host.empty()) {
        const bool written = at < lines.size() && lines[at].find_first_not_of(" \t") != lines[at].find("//");
        const std::string source = written ? mount_source(lines[at], target) : std::string();
        if (json) {  // the editor's robot node (Set robots root…)
            std::printf("{\"fw_robots_root\":1,\"host\":%s,\"target\":%s,\"file\":%s}\n",
                        source.empty() ? "null" : fw::json_string(source).c_str(), fw::json_string(target).c_str(),
                        fw::json_string(file.string()).c_str());
            return 0;
        }
        if (source.empty()) {
            std::printf("no robots root is set in %s; fw robots root <host folder> sets it\n", file.string().c_str());
            return 0;
        }
        std::printf("%s\n", source.c_str());
        return 0;
    }
    if (host.find_first_of(",\"") != std::string::npos) {
        std::fprintf(stderr, "fw robots root: the folder's path cannot contain ',' or '\"' (a mount is written source=...,target=...)\n");
        return 1;
    }
    const std::string mount = "source=" + host + ",target=" + target + ",type=bind,readonly";
    if (at < lines.size()) {
        const std::string indent = lines[at].substr(0, lines[at].find_first_not_of(" \t"));
        const bool own_line = lines[at].find("\"mounts\"") == std::string::npos;  // an item of a mounts list of its own
        lines[at] = own_line ? indent + "\"" + mount + "\"" + (lines[at].find_last_of(',') > lines[at].find("readonly") ? "," : "")
                             : indent + "\"mounts\": [\"" + mount + "\"],";
    } else {  // not the file fw new writes: said, not guessed
        std::fprintf(stderr, "fw robots root: %s has no mount at %s to set; add this to it (a key of the top object):\n"
                             "  \"mounts\": [\"%s\"],\n", file.string().c_str(), target.c_str(), mount.c_str());
        return 1;
    }
    std::string out;
    for (const auto& l : lines) out += l + "\n";
    std::ofstream o(file, std::ios::binary | std::ios::trunc);
    if (!(o << out).flush()) {
        std::fprintf(stderr, "fw robots root: cannot write %s\n", file.string().c_str());
        return 1;
    }
    std::printf("fw robots root: %s is mounted at %s after Rebuild Container (%s)\n", host.c_str(), target.c_str(),
                file.string().c_str());
    if (!fs::is_directory(host))
        std::printf("fw robots root: %s is not a folder here: it is the host's path; check it on the host\n", host.c_str());
    return 0;
}

int skill(int argc, char** argv) {
    bool update = false;
    std::string root;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--update") update = true;
        else if (a == "--root" && i + 1 < argc) root = argv[++i];
        else return usage();
    }
    const std::string text = claude_skill();
    if (!update) {
        if (!root.empty()) return usage();
        std::fwrite(text.data(), 1, text.size(), stdout);
        return 0;
    }
    root = project_root_from(root.empty() ? fs::current_path() : fs::path(root));
    if (root.empty()) {
        std::fprintf(stderr, "fw skill: no package.xml in this folder or above; run it in the project or give --root\n");
        return 1;
    }
    const fs::path file = fs::path(root) / kClaudeSkillPath;
    std::error_code ec;
    const bool existed = fs::exists(file, ec);
    if (existed) {
        std::ifstream in(file, std::ios::binary);
        const std::string old((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (in.is_open() && old == text) {
            std::printf("fw skill: %s is up to date (fw %s)\n", file.string().c_str(), FW_VERSION);
            return 0;
        }
    }
    fs::create_directories(file.parent_path(), ec);
    const fs::path tmp = file.string() + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary);
        out << text;
        if (!out) {
            std::fprintf(stderr, "fw skill: cannot write %s\n", tmp.string().c_str());
            fs::remove(tmp, ec);
            return 1;
        }
    }
    fs::rename(tmp, file, ec);  // whole or not at all
    if (ec) {
        std::fprintf(stderr, "fw skill: cannot write %s: %s\n", file.string().c_str(), ec.message().c_str());
        fs::remove(tmp, ec);
        return 1;
    }
    std::printf("fw skill: %s %s (fw %s)\n", existed ? "updated" : "wrote", file.string().c_str(), FW_VERSION);
    return 0;
}


#ifdef FW_WITH_ROS_WRITERS
// ---- fw sim world (sim-protocol.md): the world as a box would find it, without starting one ----
int sim_world(int argc, char** argv) {
    std::string graph, instance;
    bool json = false;
    int timeout_s = 10;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--json") json = true;
        else if (a == "--instance" && i + 1 < argc) instance = argv[++i];
        else if (a == "--timeout" && i + 1 < argc) timeout_s = std::atoi(argv[++i]);
        else if (!a.empty() && a[0] != '-' && graph.empty()) graph = a;
        else return usage();
    }
    std::optional<fw::GraphFile> gf;
    if (!graph.empty()) {
        auto parsed = fw::parse_graph_file(graph);
        if (!parsed.graph) {
            print_all("error: ", parsed.errors);
            return 1;
        }
        gf = std::move(parsed.graph);
        if (!gf->spec.sim) {
            std::fprintf(stderr, "fw sim world: %s has no sim target (sim:, or a block bound to the world)\n", graph.c_str());
            return 1;
        }
        if (!instance.empty() && gf->spec.sim_robot()) gf->spec.sim_robot()->instance = instance;
    }
    rclcpp::init(0, nullptr, rclcpp::InitOptions(), rclcpp::SignalHandlerOptions::None);
    const auto p = fw::ros::probe_world(gf ? &gf->spec : nullptr, std::chrono::seconds(timeout_s));
    rclcpp::shutdown();
    const char* domain = std::getenv("ROS_DOMAIN_ID");
    const char* rmw = std::getenv("RMW_IMPLEMENTATION");
    const std::string where = std::string("ROS_DOMAIN_ID ") + (domain && *domain ? domain : "0 (not set)") + ", RMW " +
                              (rmw && *rmw ? rmw : "the default");
    const bool topics_ok = std::all_of(p.topics.begin(), p.topics.end(), [](const auto& t) { return t.peers > 0; });
    // A lockstep world waits for its boxes' done before it steps: a still /clock is how it is, not a pause
    const bool lockstep = [&] {
        try {
            const auto w = YAML::Load(p.world);
            return w.IsMap() && w["mode"] && w["mode"].IsScalar() && w["mode"].Scalar() == "lockstep";
        } catch (const YAML::Exception&) {
            return false;
        }
    }();
    const bool ok = !p.world.empty() && (p.clocks > 0 || lockstep) && p.problem.empty() && topics_ok;
    if (json) {
        std::string topics;
        for (const auto& t : p.topics)
            topics += (topics.empty() ? "" : ",") + ("{\"resource\":" + fw::json_string(t.resource)) + ",\"topic\":" +
                      fw::json_string(t.topic) + ",\"actuator\":" + (t.actuator ? "true" : "false") + ",\"peers\":" +
                      std::to_string(t.peers) + "}";
        char rates[96];
        std::snprintf(rates, sizeof rates, "\"rate\":%.1f,\"rtf\":%.3f", p.clock_rate, p.rtf);
        std::printf("{\"fw_sim_world\":1,\"where\":%s,\"world\":%s,\"problem\":%s,\"instance\":%s,\"clock\":{\"count\":%zu,%s},"
                    "\"topics\":[%s],\"ok\":%s}\n",
                    fw::json_string(where).c_str(), p.world.empty() ? "null" : p.world.c_str(), fw::json_string(p.problem).c_str(),
                    fw::json_string(p.instance).c_str(), p.clocks, rates, topics.c_str(), ok ? "true" : "false");
        return ok ? 0 : 1;
    }
    if (p.world.empty()) {
        std::printf("no simulated world within %d s (nothing on /fw_sim/world, %s): the world is not open, or it uses "
                    "another ROS_DOMAIN_ID or RMW\n", timeout_s, where.c_str());
        return 1;
    }
    YAML::Node w;
    try {
        w = YAML::Load(p.world);
    } catch (const YAML::Exception&) {
    }
    auto str = [](const YAML::Node& n) { return n && n.IsScalar() ? n.Scalar() : std::string("?"); };
    std::printf("world '%s': proto %s, %s, ROS %s, epoch %s (%s)\n", str(w["name"]).c_str(), str(w["proto"]).c_str(),
                str(w["mode"]).c_str(), str(w["ros_distro"]).c_str(), str(w["epoch"]).c_str(), where.c_str());
    if (w["instances"] && w["instances"].IsSequence())
        for (const auto& i : w["instances"]) {
            std::string res;
            for (const char* group : {"sensors", "actuators", "truth"})
                if (i[group] && (i[group].IsMap() || i[group].IsSequence()))
                    for (const auto& r : i[group])
                        res += (res.empty() ? "" : ", ") + std::string(std::strcmp(group, "truth") == 0 ? "truth/" : "") +
                               (i[group].IsMap() ? r.first.Scalar() : r.Scalar());
            std::printf("  %s (%s): %s\n", str(i["ns"]).c_str(), str(i["robot"]).c_str(), res.empty() ? "nothing built yet" : res.c_str());
        }
    if (p.clocks == 0 && lockstep) std::printf("/clock: still: in lockstep the world steps when its boxes are done\n");
    else if (p.clocks == 0) std::printf("/clock: nothing in 2 s: the world is paused, or does not publish it\n");
    else std::printf("/clock: %.0f per second, %.2f x real time\n", p.clock_rate, p.rtf);
    if (gf) {
        if (!p.problem.empty()) std::printf("%s cannot run in it: %s\n", graph.c_str(), p.problem.c_str());
        else std::printf("%s can run in it, driving %s\n", graph.c_str(), p.instance.c_str());
        for (const auto& t : p.topics)
            std::printf("  %-20s %-28s %s\n", t.resource.c_str(), t.topic.c_str(),
                        t.peers > 0 ? (t.actuator ? "the world subscribes" : "the world publishes")
                                    : (t.actuator ? "NOT subscribed by the world" : "NOT published by the world"));
    }
    return ok ? 0 : 1;
}
#endif

}  // namespace

int main(int argc, char** argv) {
#ifdef FW_WITH_ROS_WRITERS
    fw::ros::register_fs_writers();  // out://, state:// (§4.8)
#endif
    if (argc < 2) return usage();
    if (std::strcmp(argv[1], "manifest") == 0) return argc == 2 ? merged() : manifest(argc - 2, argv + 2);
    if (std::strcmp(argv[1], "check") == 0) return check(argc - 2, argv + 2);
    if (std::strcmp(argv[1], "launch") == 0) return launch(argc - 2, argv + 2);
#ifdef FW_WITH_ROS_WRITERS
    if (std::strcmp(argv[1], "sim") == 0 && argc >= 3 && std::strcmp(argv[2], "world") == 0) return sim_world(argc - 3, argv + 3);
#endif
    if (std::strcmp(argv[1], "new") == 0) return new_project(argc - 2, argv + 2);
    if (std::strcmp(argv[1], "docs") == 0) return docs(argc - 2, argv + 2);
    if (std::strcmp(argv[1], "skill") == 0) return skill(argc - 2, argv + 2);
    if (std::strcmp(argv[1], "robots") == 0) return robots(argc - 2, argv + 2);
    if (std::strcmp(argv[1], "scaffold") == 0) return scaffold(argc - 2, argv + 2);
    if (std::strcmp(argv[1], "types") == 0) return types(argc - 2, argv + 2);
    if (std::strcmp(argv[1], "params") == 0) return params(argc - 2, argv + 2);
    if (std::strcmp(argv[1], "data") == 0) return data(argc - 2, argv + 2);
    if (std::strcmp(argv[1], "bt") == 0) return bt(argc - 2, argv + 2);
    if (std::strcmp(argv[1], "rec") == 0) return fw::rec::rec_command(argc - 2, argv + 2, project_root_from(fs::current_path()));
    std::fprintf(stderr, "fw: unknown command '%s'\n", argv[1]);
    return usage();
}
