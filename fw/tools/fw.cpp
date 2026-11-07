// The fw command line tool (§5): one executable, one subcommand per function.
//
//   fw manifest --package <pkg> --source-dir <dir> -o <file> <lib.so>...
//       The manifest of one package (§4.9), written by fw_add_blocks() after the build. Exits non-zero on any load
//       error (ABI mismatch, duplicate block names, dlopen failure), so the build fails.
//   fw manifest
//       All packages' manifests found through AMENT_PREFIX_PATH, as one document (the editor reads it).
//   fw check <graph>
//       Parses the graph file and runs the whole graph's load-time checks without starting anything.
//   fw launch <graph> [-o <file>] [--no-run]
//       Checks the graph as fw check does, writes its ROS 2 launch file (default: <name>.launch.py next to the
//       graph) and runs it with ros2 launch (--no-run: only writes it). Exits with the worst exit code of the
//       boxes (0 when all are 0).
//
//   fw new <name> [--path <dir>]
//       A new project (§5 project structure): an ament_cmake package with fw_add_blocks(), the fixed folders and
//       a runnable example (graphs/example.graph.yaml, graphs/example_job.graph.yaml).
//
//   fw scaffold <name> --kind algorithm|driver [--input <port>[=<type>]]... [--output <port>[=<type>]]...
//               [--resource <port>[=<type>]]... [--class] [--root <project>]
//       A block's source file with its registration (§4.9), under algorithms/<name>/ or drivers/<name>/; a file that
//       exists stays as it is. What it cannot know is written so that it does not compile. --class writes an algorithm
//       as a class with one trigger handler per --input.

#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <csignal>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <optional>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <fstream>
#include <string>
#include <vector>

#include <yaml-cpp/yaml.h>

#ifdef FW_WITH_ROS_WRITERS
#include "fw/ros/fs_writers.hpp"
#endif
#include "fw/container.hpp"
#include "fw/graph_file.hpp"
#include "fw/agent.hpp"
#include "fw/data_file.hpp"
#include "fw/launch_file.hpp"
#include "fw/loader.hpp"
#include "fw/manifest.hpp"
#include "fw/package_index.hpp"

extern char** environ;

namespace {

int usage() {
    std::fprintf(stderr,
                 "usage: fw manifest --package <pkg> [--source-dir <dir>] [--install-dir <dir>] -o <file> <lib.so>...\n"
                 "       fw manifest\n"
                 "       fw check [--json [--stdin]] <graph>\n"
                 "       fw launch <graph> [-o <file>] [--no-run]\n"
                 "       fw new <name> [--path <dir>]\n"
                 "       fw scaffold <name> --kind algorithm|driver [--input <port>[=<type>]]... [--output <port>[=<type>]]...\n"
                 "                   [--resource <port>[=<type>]]... [--class] [--root <project>]\n"
                 "       fw params set config://<file>#/<key> <value>   (YAML: 2.5, true, [1, 2], \"text\")\n"
                 "       fw params diff|commit|discard [--group <g>] [config://<file>[#/<scope>]]\n"
                 "       fw data backups data://<file>\n"
                 "       fw data restore data://<file> --backup <n>   (n from fw data backups; the boxes using it are stopped)\n"
                 "         (options: --root <project>; default: the package.xml above this folder)\n");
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
pid_t launch_child = 0;

void forward_signal(int sig) {
    if (launch_child > 0) kill(launch_child, sig);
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
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    // SIGINT / SIGTERM back to their defaults: a shell starts background jobs with SIGINT ignored, and ros2 launch
    // (Python) would then ignore the forwarded stop
    sigset_t defaults;
    sigemptyset(&defaults);
    sigaddset(&defaults, SIGINT);
    sigaddset(&defaults, SIGTERM);
    posix_spawnattr_setsigdefault(&attr, &defaults);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_SETSIGDEF);
    posix_spawnattr_setpgroup(&attr, 0);
    const char* args[] = {"ros2", "launch", file.c_str(), nullptr};
    const int e = posix_spawnp(&launch_child, "ros2", nullptr, &attr, const_cast<char* const*>(args), environ);
    posix_spawnattr_destroy(&attr);
    if (e != 0) {
        std::remove(status_path);
        std::fprintf(stderr, "fw launch: cannot run ros2 launch (%s); source the ROS 2 setup, or run the file with "
                             "ros2 launch yourself\n", std::strerror(e));
        return 1;
    }
    std::signal(SIGINT, forward_signal);
    std::signal(SIGTERM, forward_signal);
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
std::optional<fw::GraphFile> checked_graph(const std::string& path) {
    auto parsed = fw::parse_graph_file(path);
    print_all("warning: ", parsed.warnings);
    print_all("error: ", parsed.errors);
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
    // The whole graph's checks (appendix C), as every box runs them at configure
    fw::Container::Options opts;
    opts.box = gf.spec.boxes.begin()->first;
    opts.log = [](fw::Severity, const std::string&) {};
    const auto report = fw::Container(gf.spec, opts).validate();
    print_all("warning: ", report.warnings);
    print_all("error: ", report.errors);
    if (!report.ok()) return std::nullopt;
    return parsed.graph;
}

// ---- fw check --json (§4.9): what the editor reads ----
std::string strings_json(const std::vector<std::string>& v) {
    std::string s = "[";
    for (std::size_t i = 0; i < v.size(); ++i) s += (i ? "," : "") + fw::json_string(v[i]);
    return s + "]";
}

std::string diagnostic_json(const fw::Diagnostic& d) {
    std::string edges = "[";
    for (std::size_t i = 0; i < d.where.edges.size(); ++i)
        edges += (i ? ",{\"from\":" : "{\"from\":") + fw::json_string(d.where.edges[i].first) + ",\"to\":" +
                 fw::json_string(d.where.edges[i].second) + "}";
    return std::string("{\"severity\":\"") + (d.severity == fw::Severity::error ? "error" : "warning") +
           "\",\"code\":" + fw::json_string(d.where.rule) + ",\"message\":" + fw::json_string(d.message) +
           ",\"line\":" + std::to_string(d.line) + ",\"column\":" + std::to_string(d.column) +
           ",\"blocks\":" + strings_json(d.where.blocks) + ",\"ports\":" + strings_json(d.where.ports) + ",\"edges\":" + edges + "]" +
           ",\"boxes\":" + strings_json(d.where.boxes) + ",\"resources\":" + strings_json(d.where.resources) + "}";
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

// The same checks as checked_graph, every message kept with its place. `text` is the editor's unsaved content; path
// still names the file, for its project root. Blocks may print when loaded: stdout carries the JSON only.
int check_json(const std::string& path, const std::optional<std::string>& text) {
    std::fflush(stdout);
    const int json_out = ::dup(1);
    ::dup2(2, 1);
    auto parsed = text ? fw::parse_graph_text(*text, path) : fw::parse_graph_file(path);
    std::vector<fw::Diagnostic> all = parsed.diagnostics;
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
            fw::Container::Options opts;
            opts.box = gf.spec.boxes.begin()->first;
            opts.log = [](fw::Severity, const std::string&) {};
            auto report = fw::Container(gf.spec, opts).validate();
            budget = report.budget;
            for (auto& d : report.diagnostics) {
                gf.locate(d);
                all.push_back(std::move(d));
            }
        }
    }
    bool ok = true;
    std::string out = "{\"fw_check\":1,\"sha256\":" + fw::json_string(sha) + ",\"diagnostics\":[";
    for (std::size_t i = 0; i < all.size(); ++i) {
        ok = ok && all[i].severity != fw::Severity::error;
        out += (i ? "," : "") + diagnostic_json(all[i]);
    }
    out += "],\"budget\":" + budget_json(budget) + ",\"ok\":" + std::string(ok ? "true" : "false") + "}\n";
    for (std::size_t off = 0; off < out.size();) {
        const ssize_t n = ::write(json_out, out.data() + off, out.size() - off);
        if (n <= 0) return 1;
        off += static_cast<std::size_t>(n);
    }
    return ok ? 0 : 1;
}

int check(int argc, char** argv) {
    bool json = false, from_stdin = false;
    std::string path;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--json") json = true;
        else if (a == "--stdin") from_stdin = true;
        else if (!a.empty() && a[0] != '-' && path.empty()) path = a;
        else return usage();
    }
    if (path.empty() || (from_stdin && !json)) return usage();
    if (json) {
        std::optional<std::string> text;
        if (from_stdin) {
            std::stringstream ss;
            ss << std::cin.rdbuf();
            text = ss.str();
        }
        return check_json(path, text);
    }
    const auto gf = checked_graph(path);
    if (!gf) return 1;
    std::printf("%s: ok (%zu box(es), %zu block(s))\n", path.c_str(), gf->spec.boxes.size(), gf->spec.blocks.size());
    return 0;
}

int launch(int argc, char** argv) {
    std::string graph, out;
    bool run = true;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "-o" && i + 1 < argc) out = argv[++i];
        else if (a == "--no-run") run = false;
        else if (!a.empty() && a[0] != '-' && graph.empty()) graph = a;
        else return usage();
    }
    if (graph.empty()) return usage();
    const auto gf = checked_graph(graph);
    if (!gf) return 1;
    if (out.empty()) {
        std::string stem = std::filesystem::path(graph).filename().string();
        for (const char* ext : {".graph.yaml", ".yaml"})
            if (stem.size() > std::strlen(ext) && stem.compare(stem.size() - std::strlen(ext), std::string::npos, ext) == 0) {
                stem.resize(stem.size() - std::strlen(ext));
                break;
            }
        out = (std::filesystem::path(graph).parent_path() / (stem + ".launch.py")).string();
    }
    {
        std::ofstream f(out, std::ios::binary | std::ios::trunc);
        f << fw::launch_file(*gf, out);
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

# Builds every block under drivers/, algorithms/, types/, params/ and filesystem/plugins/ and writes the package's manifest.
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
  "customizations": { "vscode": { "extensions": ["/usr/local/share/fw/fw-editor.vsix"] } }
}
)";

const char* kExampleCount = R"(// An example finite driver (§4.7): counts to 20, then sends EOS (graphs/example_job.graph.yaml)
#include <chrono>

#include "fw/fw.hpp"

namespace {
void example_count(fw::DriverContext& ctx) {
    for (int k = 1; k <= 20; ++k) {
        if (!ctx.sleep_for(std::chrono::milliseconds(100))) return;  // stopped: not the end of the data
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
    for (int k = 1; ctx.sleep_for(std::chrono::milliseconds(500)); ++k)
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
        return t;
    };
    const std::vector<std::pair<std::string, std::string>> files = {
        {"package.xml", subst(kPackageXml)},
        {"CMakeLists.txt", subst(kCMakeLists)},
        {".gitignore", kGitignore},
        {".devcontainer/Dockerfile", subst(kDevDockerfile)},
        {".devcontainer/devcontainer.json", subst(kDevContainerJson)},
        {"drivers/example_count/example_count.cpp", kExampleCount},  // the folder is the driver's name (§4.7)
        {"drivers/example_pulse/example_pulse.cpp", kExamplePulse},
        {"algorithms/example/example_print.cpp", kExampleAlgorithm},
        {"graphs/example.graph.yaml", kExampleGraph},
        {"graphs/example_job.graph.yaml", kExampleJobGraph},
    };
    for (const char* d : {"drivers", "algorithms", "types", "params", "config", "bags", "data", "graphs"}) fs::create_directories(root / d, ec);
    for (const char* d : {"types", "params", "config", "bags"}) std::ofstream(root / d / ".gitkeep");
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
                "  run:    fw launch graphs/example.graph.yaml\n",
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

YAML::Node agent_request(const std::string& request, std::string& error) {
    auto c = fw::AgentConnection::open(error);
    if (!c) return {};
    std::string line;
    if (!c->send(request) || !c->receive(line, 15000)) {
        error = "fw_agent did not answer";
        return {};
    }
    try {
        return YAML::Load(line);
    } catch (const std::exception& e) {
        error = std::string("fw_agent's answer is not JSON: ") + e.what();
        return {};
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

std::string joined(const std::vector<std::string>& parts, const std::string& by) {
    std::string out;
    for (std::size_t i = 0; i < parts.size(); ++i) out += (i ? by : "") + parts[i];
    return out;
}

std::string scaffold_text(const std::string& name, bool driver, bool as_class, const std::vector<ScaffoldPort>& inputs,
                          const std::vector<ScaffoldPort>& outputs, const std::vector<ScaffoldPort>& resources) {
    ScaffoldTypes types;
    std::vector<std::string> clauses, outs;
    for (const auto& i : inputs) types.cpp(i.type);  // the headers in the order of the ports, inputs first
    for (const auto& o : outputs) outs.push_back("(\"" + o.name + "\", " + types.cpp(o.type) + ")");
    std::string body;
    if (driver) {
        if (!inputs.empty()) clauses.push_back("PARAMS(" + types.cpp(inputs[0].type) + ")");
        clauses.push_back("OUTPUTS(" + joined(outs, ", ") + ")");
        std::string params = inputs.empty() ? "" : "    // Its parameters: ctx.params<" + types.cpp(inputs[0].type) + ">()\n";
        std::string send;
        for (const auto& o : outputs) send += "    // ctx.emit(\"" + o.name + "\", value, stamp);\n";
        body = "void " + name + "(fw::DriverContext& ctx) {\n" + params + send +
               "    while (ctx.sleep_for(std::chrono::milliseconds(100))) {\n        // TODO: read the source and send what it gives\n    }\n}\n";
    } else if (as_class) {
        // Every input triggers its own handler. Which handler sends what is the block's design, so each may send every
        // output, as an Optional: a handler left as it is sends nothing rather than a default-constructed value.
        std::vector<std::string> shared_args, res, uses, emits;
        for (const auto& i : inputs) types.cpp(i.type);
        for (const auto& r : resources) {
            const std::string t = types.cpp(r.type);
            shared_args.push_back("TODO_Read_or_Write<" + t + "> " + r.name);
            res.push_back("(\"" + r.name + "\", " + t + ", TODO_read_or_write)");
            uses.push_back("\"" + r.name + "\"");
        }
        for (const auto& o : outputs) {
            shared_args.push_back("fw::Optional<" + types.cpp(o.type) + ">& " + o.name);
            emits.push_back("\"" + o.name + "\"");
        }
        if (!resources.empty()) clauses.push_back("RESOURCES(" + joined(res, ", ") + ")");
        if (!outputs.empty()) clauses.push_back("OUTPUTS(" + joined(outs, ", ") + ")");
        body = "class " + name + " {\n  public:\n"
               "    // One handler of a block runs at a time, so members need no lock. Parameters: its trigger, then USES, then EMITS.\n"
               "    // An Optional output sends nothing while it stays empty; a handler that never sends one drops it here and from EMITS.\n";
        for (const auto& i : inputs) {
            std::vector<std::string> args{"const " + types.cpp(i.type) + "& " + i.name};
            args.insert(args.end(), shared_args.begin(), shared_args.end());
            body += "    void on_" + i.name + "(" + joined(args, ", ") + ") {\n        // TODO: the handler's work\n    }\n";
            std::string on = "ON((\"" + i.name + "\", " + types.cpp(i.type) + ", trigger), &" + name + "::on_" + i.name;
            if (!uses.empty()) on += ", USES(" + joined(uses, ", ") + ")";
            if (!emits.empty()) on += ", EMITS(" + joined(emits, ", ") + ")";
            clauses.push_back(on + ")");
        }
        body += "};\n";
    } else {
        std::vector<std::string> args, ins, res;
        // One input can only be what starts it; of several, which ones do is the block's design
        const std::string role = inputs.size() == 1 ? "trigger" : "TODO_trigger_or_latest";
        for (const auto& i : inputs) {
            const std::string t = types.cpp(i.type);
            args.push_back("const " + t + "& " + i.name);
            ins.push_back("(\"" + i.name + "\", " + t + ", " + role + ")");
        }
        for (const auto& r : resources) {
            const std::string t = types.cpp(r.type);
            args.push_back("TODO_Read_or_Write<" + t + "> " + r.name);
            res.push_back("(\"" + r.name + "\", " + t + ", TODO_read_or_write)");
        }
        for (const auto& o : outputs) args.push_back(types.cpp(o.type) + "& " + o.name);
        if (inputs.empty()) clauses.push_back("PERIOD(TODO_period)");
        else clauses.push_back("INPUTS(" + joined(ins, ", ") + ")");
        if (!resources.empty()) clauses.push_back("RESOURCES(" + joined(res, ", ") + ")");
        if (!outputs.empty()) clauses.push_back("OUTPUTS(" + joined(outs, ", ") + ")");
        body = "void " + name + "(" + joined(args, ", ") + ") {\n    // TODO: the block's work\n}\n";
    }
    std::string out = "// " + name + ": written by fw scaffold. Each TODO_ name stops the build until it is replaced.\n";
    if (!types.ros_packages.empty()) {
        std::string vars;
        for (const auto& p : types.ros_packages) vars += " ${" + p + "_TARGETS}";
        out += "// CMakeLists.txt needs find_package() of " + joined(types.ros_packages, ", ") + " and fw_add_blocks(LIBRARIES fw::ros" + (types.image ? " fw::image" : "") + vars + ");\n"
               "// package.xml needs its <depend>.\n";
    }
    if (driver) out += "#include <chrono>\n\n";
    out += "#include \"fw/fw.hpp\"\n";
    for (const auto& i : types.includes) out += i + "\n";
    out += "\nnamespace {\n" + body + "}  // namespace\n\n";
    out += std::string(driver ? "FW_REGISTER_DRIVER(" : as_class ? "FW_REGISTER_ALGORITHM_CLASS(" : "FW_REGISTER_ALGORITHM(") + name;
    for (const auto& c : clauses) out += ",\n    " + c;
    return out + ");\n";
}

int scaffold(int argc, char** argv) {
    std::string name, kind, root;
    std::vector<ScaffoldPort> inputs, outputs, resources;
    bool as_class = false;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        std::vector<ScaffoldPort>* ports = a == "--input" ? &inputs : a == "--output" ? &outputs : a == "--resource" ? &resources : nullptr;
        if (ports && i + 1 < argc) {
            const std::string v = argv[++i];
            const auto eq = v.find('=');
            ScaffoldPort port{v.substr(0, eq), eq == std::string::npos ? "" : v.substr(eq + 1)};
            if (!is_identifier(port.name)) {
                std::fprintf(stderr, "fw scaffold: '%s' cannot be a port's name: letters, digits and _, not starting with a digit\n", port.name.c_str());
                return 1;
            }
            // Unique within the block, whatever their kind (register.hpp checks it too, in a harder message)
            for (const auto* list : {&inputs, &outputs, &resources})
                if (std::any_of(list->begin(), list->end(), [&](const ScaffoldPort& p) { return p.name == port.name; })) {
                    std::fprintf(stderr, "fw scaffold: port '%s' is given twice: a block's ports have names of their own\n", port.name.c_str());
                    return 1;
                }
            ports->push_back(std::move(port));
        } else if (a == "--kind" && i + 1 < argc) {
            kind = argv[++i];
        } else if (a == "--root" && i + 1 < argc) {
            root = argv[++i];
        } else if (a == "--class") {
            as_class = true;
        } else if (!a.empty() && a[0] != '-' && name.empty()) {
            name = a;
        } else {
            return usage();
        }
    }
    if (name.empty() || (kind != "algorithm" && kind != "driver")) return usage();
    if (!is_identifier(name)) {
        std::fprintf(stderr, "fw scaffold: '%s' cannot be a block's name: it is a C++ name (letters, digits and _, not starting with a digit)\n", name.c_str());
        return 1;
    }
    const bool driver = kind == "driver";
    if (driver && as_class) {
        std::fprintf(stderr, "fw scaffold: a driver is a function; --class is for an algorithm\n");
        return 1;
    }
    if (as_class && inputs.empty()) {
        std::fprintf(stderr, "fw scaffold: --class gives each --input a handler, and there is none\n");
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
    root = root.empty() ? project_root_from(fs::current_path()) : project_root_from(root);
    if (root.empty()) {
        std::fprintf(stderr, "fw scaffold: no package.xml in this folder or above; run it in the project or give --root\n");
        return 1;
    }
    const fs::path file = fs::path(root) / (driver ? "drivers" : "algorithms") / name / (name + ".cpp");
    std::error_code ec;
    if (fs::exists(file, ec)) {
        std::fprintf(stderr, "fw scaffold: %s exists; nothing was written\n", file.string().c_str());
        return 1;
    }
    fs::create_directories(file.parent_path(), ec);
    std::ofstream f(file, std::ios::binary);
    f << scaffold_text(name, driver, as_class, inputs, outputs, resources);
    if (!f.flush()) {
        std::fprintf(stderr, "fw scaffold: cannot write %s\n", file.string().c_str());
        return 1;
    }
    std::printf("fw scaffold: wrote %s\n", file.string().c_str());
    return 0;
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
    std::string root, group, uri, value;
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

}  // namespace

int main(int argc, char** argv) {
#ifdef FW_WITH_ROS_WRITERS
    fw::ros::register_fs_writers();  // out://, state:// (§4.8)
#endif
    if (argc < 2) return usage();
    if (std::strcmp(argv[1], "manifest") == 0) return argc == 2 ? merged() : manifest(argc - 2, argv + 2);
    if (std::strcmp(argv[1], "check") == 0) return check(argc - 2, argv + 2);
    if (std::strcmp(argv[1], "launch") == 0) return launch(argc - 2, argv + 2);
    if (std::strcmp(argv[1], "new") == 0) return new_project(argc - 2, argv + 2);
    if (std::strcmp(argv[1], "scaffold") == 0) return scaffold(argc - 2, argv + 2);
    if (std::strcmp(argv[1], "params") == 0) return params(argc - 2, argv + 2);
    if (std::strcmp(argv[1], "data") == 0) return data(argc - 2, argv + 2);
    std::fprintf(stderr, "fw: unknown command '%s'\n", argv[1]);
    return usage();
}
