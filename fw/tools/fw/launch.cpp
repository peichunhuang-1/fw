// fw launch.
//
//   fw launch <graph> [-o <file>] [--no-run] [--profile dev|prod]
//       --profile (default dev) is the launch file's default for its launch argument profile.
//       Checks the graph as fw check does, writes its ROS 2 launch file and runs it with ros2 launch (--no-run: only
//       writes it). Without -o a run's file is .fw/launch/<the graph's folder in the project>/<name>.launch.py of
//       the project; with --no-run, or outside a project, it is <name>.launch.py next to the graph. Exits with the
//       worst exit code of the boxes.
#include "cli.hpp"
#include "ros_env.hpp"
#include "fw/runtime_dir.hpp"

extern char** environ;

namespace fw_cli {
namespace {
// ros2 launch as a child (its own process group: a terminal's Ctrl-C reaches it once, through us). Every box
// writes its exit code to FW_LAUNCH_STATUS; we exit with the worst (ros2 launch itself exits 0).
std::atomic<pid_t> launch_child{0};  // read by the signal handler

// Every stop reaches ros2 launch as SIGINT: SIGTERM, and SIGHUP (the terminal closed, an ssh session lost) too.
// ros2 launch stops its processes in order only on SIGINT; on SIGTERM it ends at once and leaves them running.
void forward_signal(int) {
    if (launch_child > 0) kill(launch_child, SIGINT);
}

int run_launch(const std::string& file) {
    std::error_code tmp_ec;
    fs::path tmp_dir = fs::temp_directory_path(tmp_ec);
    if (tmp_ec || tmp_dir.empty()) tmp_dir = "/tmp";
    std::string status_buf = (tmp_dir / "fw-launch-status-XXXXXX").string();
    const int fd = mkstemp(status_buf.data());
    if (fd < 0) {
        std::fprintf(stderr, "fw launch: cannot create a status file: %s\n", std::strerror(errno));
        return 1;
    }
    const char* status_path = status_buf.c_str();
    close(fd);
    setenv("FW_LAUNCH_STATUS", status_path, 1);
    setenv("FW_LAUNCH_PID", std::to_string(getpid()).c_str(), 1);  // the boxes report it: the editor stops us by it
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
            while ((n = read(report[0], &err, sizeof err)) < 0 && errno == EINTR) {}
            close(report[0]);
            if (n == static_cast<ssize_t>(sizeof err)) {
                e = err;
                while (waitpid(launch_child, nullptr, 0) < 0 && errno == EINTR) {}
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
        std::fprintf(stderr,
                     "fw launch: cannot run ros2 launch (%s); source the ROS 2 setup, or run the file with "
                     "ros2 launch yourself\n",
                     std::strerror(e));
        return 1;
    }
    std::signal(SIGINT, forward_signal);
    std::signal(SIGTERM, forward_signal);
    // Started with SIGHUP ignored (nohup): it stays ignored, the graph is meant to outlive the terminal
    if (std::signal(SIGHUP, forward_signal) == SIG_IGN) std::signal(SIGHUP, SIG_IGN);
    int st = 0;
    while (waitpid(launch_child, &st, 0) < 0 && errno == EINTR) {}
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
}  // namespace

int launch(int argc, char** argv) {
    std::string graph, out, runtime_dir;
    bool run = true, for_install = false;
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
        } else if (a == "--runtime-dir" && i + 1 < argc) {
            runtime_dir = argv[++i];
        } else if (a == "--for-install") {
            for_install = true;
            run = false;
        } else if (a == "-o" && i + 1 < argc) out = argv[++i];
        else if (a == "--no-run") run = false;
        else if (!a.empty() && a[0] != '-' && graph.empty()) graph = a;
        else return bad_argument("launch", a);
    }
    if (graph.empty()) return bad_usage("launch", "name the graph file");
    if (run)  // a domain above 101 starts most times, and fails now and then: say it before it does
        if (const auto d = fw::cli::domain_id_problem(); !d.empty())
            std::fprintf(stderr, "fw launch: warning: %s\n", d.c_str());
    if (!target.instance.empty() && target.target != fw::Target::sim) {
        std::fprintf(stderr, "fw launch: --instance names a robot in the simulated world; it goes with --target sim\n");
        return 2;
    }
    std::optional<fw::GraphFile> gf;
    if (for_install) {
        auto parsed = fw::parse_graph_file(graph);
        print_all("warning: ", parsed.warnings);
        print_all("error: ", parsed.errors);
        if (!parsed.graph) return 1;
        gf = std::move(*parsed.graph);
    } else {
        gf = checked_graph(graph, target.target);
        if (!gf) return 1;
    }
    if (out.empty()) {
        std::string stem = std::filesystem::path(graph).filename().string();
        for (const char* ext : {".graph.yaml", ".yaml"})
            if (stem.size() > std::strlen(ext) &&
                stem.compare(stem.size() - std::strlen(ext), std::string::npos, ext) == 0) {
                stem.resize(stem.size() - std::strlen(ext));
                break;
            }
        // A run's file is this machine's, like its log: under .fw/launch/ of the project, with what ros2 launch
        // leaves beside it (__pycache__). The file that was asked for (--no-run) is next to the graph.
        namespace fs = std::filesystem;
        std::error_code ec;
        // Under it the graph's folder as it is in the project: graphs of one name in two folders keep their own files.
        const fs::path folder = fw::internal::folder_path(fs::absolute(graph, ec).parent_path());
        const std::string root = run ? project_root_from(folder) : std::string();
        const std::string rw_root = run ? fw::resolve_runtime_dir(root, runtime_dir) : std::string();
        fs::path dir = fs::path(graph).parent_path();
        if (!rw_root.empty()) {
            const fs::path top = fs::path(rw_root) / ".fw" / "launch";
            const fs::path rel = !root.empty() ? folder.lexically_relative(root) : fs::path();
            dir = (!rel.empty() && *rel.begin() != "..") ? (top / rel) : top;
            fs::create_directories(dir, ec);
            if (!fs::exists(top / ".gitignore", ec)) std::ofstream(top / ".gitignore") << "*\n";
        }
        out = (dir / (stem + ".launch.py")).string();
    }
    if (!runtime_dir.empty()) {
        std::string rt_err;
        if (!fw::ensure_writable_runtime_dir(runtime_dir, rt_err)) {
            std::fprintf(stderr, "fw launch: %s\n", rt_err.c_str());
            return 1;
        }
        setenv("FW_RUNTIME_DIR", fw::internal::folder_path(runtime_dir).c_str(), 1);
    }
    const std::string layout_path = for_install && !gf->project_root.empty()
                                        ? (fs::path(gf->project_root) / "launch" / fs::path(out).filename()).string()
                                        : out;
    if (const auto why = write_text(out, fw::launch_file(*gf, layout_path, profile, target)); !why.empty()) {
        std::fprintf(stderr, "fw launch: %s\n", why.c_str());
        return 1;
    }
    std::printf("fw launch: wrote %s\n", out.c_str());
    if (!run) return 0;
    std::fflush(stdout);
    return run_launch(out);
}
}  // namespace fw_cli
