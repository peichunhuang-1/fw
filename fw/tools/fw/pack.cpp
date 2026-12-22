// fw pack: export an fw project as a reproducible Debian package (.deb) installing under /opt/ros/<ROS_DISTRO>.
//
//   fw pack [--root <project>] [-o <out-dir>] [--prefix /opt/ros/$ROS_DISTRO] [--version <ver>]
//           [--no-build] [--allow-todo] [--verify]
#include "cli.hpp"
#include "fw/package_deps.hpp"
#include "fw/package_index.hpp"

#include <poll.h>
#include <sys/stat.h>
#include <utime.h>

#include <algorithm>
#include <cctype>
#include <atomic>
#include <cstdlib>
#include <ctime>
#include <thread>

extern char** environ;

namespace fw_cli {
namespace {

struct ProcOut {
    int code = -1;
    std::string out;
    std::string err;
};

ProcOut run_cmd(const std::vector<std::string>& args, const fs::path& cwd = {},
                const std::map<std::string, std::string>& env_overrides = {}) {
    ProcOut res;
    if (args.empty()) return res;

    int out_p[2] = {-1, -1}, err_p[2] = {-1, -1};
    if (pipe(out_p) != 0) return res;
    if (pipe(err_p) != 0) {
        close(out_p[0]);
        close(out_p[1]);
        return res;
    }

    // Build environment vector
    std::map<std::string, std::string> env_map;
    for (char** e = environ; e && *e; ++e) {
        const std::string s(*e);
        const auto eq = s.find('=');
        if (eq != std::string::npos) env_map[s.substr(0, eq)] = s.substr(eq + 1);
    }
    for (const auto& [k, v] : env_overrides) env_map[k] = v;
    std::vector<std::string> env_strs;
    std::vector<char*> envp;
    env_strs.reserve(env_map.size());
    envp.reserve(env_map.size() + 1);
    for (const auto& [k, v] : env_map) {
        env_strs.push_back(k + "=" + v);
        envp.push_back(const_cast<char*>(env_strs.back().c_str()));
    }
    envp.push_back(nullptr);

    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);

    // Fork+execvp so cwd change works cleanly on every POSIX platform
    const pid_t pid = fork();
    if (pid < 0) {
        close(out_p[0]);
        close(out_p[1]);
        close(err_p[0]);
        close(err_p[1]);
        res.err = std::strerror(errno);
        return res;
    }
    if (pid == 0) {
        dup2(out_p[1], STDOUT_FILENO);
        dup2(err_p[1], STDERR_FILENO);
        close(out_p[0]);
        close(out_p[1]);
        close(err_p[0]);
        close(err_p[1]);
        if (!cwd.empty() && chdir(cwd.c_str()) != 0) _exit(126);
        environ = envp.data();
        execvp(argv[0], argv.data());
        _exit(127);
    }

    close(out_p[1]);
    close(err_p[1]);
    // Both pipes at once: read to its end one after the other, a child that fills the second (a build's warnings on
    // stderr, past the pipe's 64 KB) waits for it to be read while we wait for the first to end, and both hang
    pollfd fds[2] = {{out_p[0], POLLIN, 0}, {err_p[0], POLLIN, 0}};
    std::string* into[2] = {&res.out, &res.err};
    for (int open_n = 2; open_n > 0;) {
        if (poll(fds, 2, -1) < 0) {
            if (errno == EINTR) continue;
            break;
        }
        for (int i = 0; i < 2; ++i) {
            if (fds[i].fd < 0 || fds[i].revents == 0) continue;
            char buf[4096];
            const ssize_t n = read(fds[i].fd, buf, sizeof(buf));
            if (n > 0) into[i]->append(buf, static_cast<std::size_t>(n));
            else if (n < 0 && errno == EINTR) continue;
            else {
                close(fds[i].fd);
                fds[i].fd = -1;  // poll skips it
                --open_n;
            }
        }
    }
    for (const auto& f : fds)
        if (f.fd >= 0) close(f.fd);
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    res.code = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    return res;
}

std::string trim_ws(std::string_view s) {
    const auto b = s.find_first_not_of(" \t\r\n");
    if (b == std::string_view::npos) return {};
    return std::string(s.substr(b, s.find_last_not_of(" \t\r\n") - b + 1));
}

std::string to_lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string to_kebab(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (c == '_') c = '-';
    }
    return s;
}

bool contains_todo(const std::string& s) { return to_lower(s).find("todo") != std::string::npos; }

struct PackageMeta {
    std::string name;
    std::string version;
    std::string description;
    std::string maintainer;
    std::string maintainer_email;
    std::string license;
    std::vector<std::string> deps;  // <depend>, <exec_depend>, <build_export_depend>
};

std::string strip_xml_comments(const std::string& xml) {
    std::string out;
    std::size_t pos = 0;
    while (pos < xml.size()) {
        const auto c = xml.find("<!--", pos);
        if (c == std::string::npos) {
            out += xml.substr(pos);
            break;
        }
        out += xml.substr(pos, c - pos);
        const auto end = xml.find("-->", c + 4);
        if (end == std::string::npos) break;
        pos = end + 3;
    }
    return out;
}

std::string first_tag_text(const std::string& xml, const std::string& tag, std::string* attr_email = nullptr) {
    const std::string open = "<" + tag;
    std::size_t pos = 0;
    while ((pos = xml.find(open, pos)) != std::string::npos) {
        const std::size_t after = pos + open.size();
        if (after >= xml.size() || !(xml[after] == '>' || std::isspace(static_cast<unsigned char>(xml[after])))) {
            pos = after;
            continue;
        }
        const auto gt = xml.find('>', after);
        if (gt == std::string::npos) return {};
        const auto close = xml.find("</" + tag + ">", gt + 1);
        if (close == std::string::npos) return {};
        if (attr_email) {
            const std::string attrs = xml.substr(after, gt - after);
            const auto em = attrs.find("email=\"");
            if (em != std::string::npos) {
                const auto q2 = attrs.find('"', em + 7);
                if (q2 != std::string::npos) *attr_email = attrs.substr(em + 7, q2 - em - 7);
            }
        }
        return trim_ws(xml.substr(gt + 1, close - gt - 1));
    }
    return {};
}

std::vector<std::string> all_tag_texts(const std::string& xml, const std::string& tag) {
    std::vector<std::string> out;
    const std::string open = "<" + tag;
    std::size_t pos = 0;
    while ((pos = xml.find(open, pos)) != std::string::npos) {
        const std::size_t after = pos + open.size();
        if (after >= xml.size() || !(xml[after] == '>' || std::isspace(static_cast<unsigned char>(xml[after])))) {
            pos = after;
            continue;
        }
        const auto gt = xml.find('>', after);
        if (gt == std::string::npos) break;
        const auto close = xml.find("</" + tag + ">", gt + 1);
        if (close == std::string::npos) break;
        const std::string v = trim_ws(xml.substr(gt + 1, close - gt - 1));
        if (!v.empty()) out.push_back(v);
        pos = close + tag.size() + 3;
    }
    return out;
}

bool parse_package_xml(const fs::path& xml_path, PackageMeta& out, std::string& error) {
    std::string raw;
    if (!read_text(xml_path, raw)) {
        error = "cannot read " + xml_path.string();
        return false;
    }
    const std::string xml = strip_xml_comments(raw);
    out.name = first_tag_text(xml, "name");
    out.version = first_tag_text(xml, "version");
    out.description = first_tag_text(xml, "description");
    out.maintainer = first_tag_text(xml, "maintainer", &out.maintainer_email);
    out.license = first_tag_text(xml, "license");
    std::set<std::string> seen;
    for (const char* tag : {"depend", "exec_depend", "build_export_depend"}) {
        for (const auto& d : all_tag_texts(xml, tag))
            if (seen.insert(d).second) out.deps.push_back(d);
    }
    if (out.name.empty()) {
        error = xml_path.string() + ": missing <name>";
        return false;
    }
    if (out.version.empty()) {
        error = xml_path.string() + ": missing <version>";
        return false;
    }
    return true;
}

bool is_elf_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    char magic[4] = {};
    in.read(magic, 4);
    return in.gcount() == 4 && magic[0] == 0x7f && magic[1] == 'E' && magic[2] == 'L' && magic[3] == 'F';
}

struct TempWorkspace {
    fs::path path;
    ~TempWorkspace() {
        if (!path.empty()) {
            std::error_code ec;
            fs::remove_all(path, ec);
        }
    }
};

TempWorkspace make_pack_temp() {
    static std::atomic<unsigned long> seq{0};
    TempWorkspace tw;
    std::error_code ec;
    const fs::path base = fs::temp_directory_path(ec);
    const fs::path root = ec ? fs::path("/tmp") : base;
    for (int i = 0; i < 100; ++i) {
        fs::path cand = root / ("fw_pack_" + std::to_string(getpid()) + "_" + std::to_string(seq.fetch_add(1)));
        if (fs::create_directories(cand, ec) && !ec) {
            tw.path = cand;
            return tw;
        }
    }
    return tw;
}

// why: rosdep's first line when it gives no apt name (not installed, not initialized, the key unknown)
std::string resolve_rosdep_apt(const std::string& dep, const std::string& distro, std::string& why) {
    const auto r = run_cmd({"rosdep", "resolve", dep, "--rosdistro", distro});
    if (r.code != 0) {
        std::istringstream lines(r.err + "\n" + r.out);
        for (std::string line; std::getline(lines, line) && why.empty();) why = trim_ws(line);
        if (why.empty()) why = r.code < 0 ? "rosdep could not be run" : "rosdep resolve failed";
        return {};
    }
    std::istringstream in(r.out);
    bool after_apt = false;
    for (std::string line; std::getline(in, line);) {
        const std::string t = trim_ws(line);
        if (t == "#apt") {
            after_apt = true;
            continue;
        }
        if (after_apt && !t.empty() && t[0] != '#') {
            std::istringstream tok(t);
            std::string first;
            tok >> first;
            return first;
        }
    }
    why = "rosdep gives no apt package for it";
    return {};
}

// A package.xml dependency rosdep cannot name is a ROS package of this distro only when one is installed under that
// name (share/<dep>/package.xml in /opt/ros/<distro> or on AMENT_PREFIX_PATH): ros-<distro>-<dep>. Anything else
// would be a guessed name that makes the .deb uninstallable (eigen is libeigen3-dev, not ros-humble-eigen).
bool installed_ros_package(const std::string& dep, const std::string& distro) {
    std::vector<fs::path> prefixes = {fs::path("/opt/ros") / distro};
    if (const char* a = std::getenv("AMENT_PREFIX_PATH"); a && *a) {
        std::istringstream in(a);
        for (std::string p; std::getline(in, p, ':');)
            if (!p.empty()) prefixes.emplace_back(p);
    }
    std::error_code ec;
    for (const auto& p : prefixes)
        if (fs::exists(p / "share" / dep / "package.xml", ec)) return true;
    return false;
}

std::string self_exe() {
    std::error_code ec;
    const fs::path p = fs::read_symlink("/proc/self/exe", ec);
    return ec ? std::string("fw") : p.string();
}

void normalize_mtimes(const fs::path& dir, std::time_t epoch) {
    std::error_code ec;
    for (const auto& e : fs::recursive_directory_iterator(dir, ec)) {
        if (e.is_symlink(ec)) continue;
        utimbuf tb{epoch, epoch};
        ::utime(e.path().c_str(), &tb);
    }
}

// The uses of installed packages package.xml does not name, in every graph, sub-graph and tree file under graphs/ (what
// the package installs; systems/ is not), one line per package; empty when there are none
std::string undeclared_in_project(const std::string& root) {
    const auto xml = fw::read_package_xml((fs::path(root) / "package.xml").string());
    if (!xml) return {};
    const auto index = fw::read_package_index();
    std::map<std::string, std::vector<std::string>> by_package;  // package -> "file: what (block)"
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(fs::path(root) / "graphs", ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (it->is_directory(ec)) continue;
        const auto ends = [&](const std::string& suffix) {
            return name.size() > suffix.size() && name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0;
        };
        const bool tree = ends(".tree.yaml");
        if (!tree && !ends(".graph.yaml") && !ends(".subgraph.yaml")) continue;
        std::string text;
        if (!read_text(it->path(), text)) continue;
        const std::string rel = fs::relative(it->path(), root, ec).string();
        for (const auto& u : fw::undeclared_uses(fw::package_uses(text, tree, index), *xml))
            by_package[u.package].push_back(rel + ": " + u.what + (u.block.empty() ? "" : " (" + u.block + ")"));
    }
    std::string out;
    for (const auto& [pkg, wheres] : by_package) {
        out += "  " + pkg + ":";
        for (std::size_t i = 0; i < wheres.size(); ++i) out += (i ? "; " : " ") + wheres[i];
        out += "\n";
    }
    return out;
}

}  // namespace

// The fw a .deb works with (docs/concepts/versioning.md): from the fw it is built with to the next minor version, which
// is the one allowed to break the ABI. The lower bound is the installed fw-<distro> package's own version (0.2.0~rc.1
// for a pre-release), or this fw's when it is not installed as a package (a source build). "<< 0.3~" leaves out 0.3.0's
// pre-releases too: ~ sorts before everything.
struct FwPin {
    std::string lower, upper;
};
FwPin fw_pin(const std::string& distro) {
    std::string v = FW_VERSION;
    const auto q = run_cmd({"dpkg-query", "-W", "-f=${Version}", "fw-" + distro});
    if (q.code == 0 && !trim_ws(q.out).empty()) v = trim_ws(q.out);
    // X.Y from the version: digits, a dot, digits
    std::size_t i = 0;
    auto digits = [&] {
        const std::size_t s = i;
        while (i < v.size() && std::isdigit(static_cast<unsigned char>(v[i]))) ++i;
        return v.substr(s, i - s);
    };
    const std::string major = digits();
    std::string minor;
    if (i < v.size() && v[i] == '.') {
        ++i;
        minor = digits();
    }
    if (major.empty() || minor.empty()) return {v, ""};  // not X.Y...: the lower bound alone
    return {v, major + "." + std::to_string(std::stoul(minor) + 1) + "~"};
}
std::string pin_text(const std::string& distro, const FwPin& p) {
    std::string s = "fw-" + distro + " (>= " + p.lower + ")";
    if (!p.upper.empty()) s += ", fw-" + distro + " (<< " + p.upper + ")";
    return s;
}

int pack(int argc, char** argv) {
    std::string root, out_dir, prefix, version_override;
    bool no_build = false, allow_todo = false, verify = false;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--root" && i + 1 < argc) root = argv[++i];
        else if (a == "-o" && i + 1 < argc) out_dir = argv[++i];
        else if (a == "--prefix" && i + 1 < argc) prefix = argv[++i];
        else if (a == "--version" && i + 1 < argc) version_override = argv[++i];
        else if (a == "--no-build") no_build = true;
        else if (a == "--allow-todo") allow_todo = true;
        else if (a == "--verify") verify = true;
        else {
            std::fprintf(stderr, "fw pack: unknown option '%s'\n", a.c_str());
            return usage();
        }
    }
    if (root.empty()) root = project_root_from(fs::current_path());
    else root = fs::absolute(root).lexically_normal().string();
    if (root.empty()) {
        std::fprintf(stderr, "fw pack: not inside an fw project (no package.xml above here; pass --root <project>)\n");
        return 1;
    }

    // 1. Read & validate package.xml metadata
    PackageMeta meta;
    std::string err;
    if (!parse_package_xml(fs::path(root) / "package.xml", meta, err)) {
        std::fprintf(stderr, "fw pack: %s\n", err.c_str());
        return 1;
    }
    if (!version_override.empty()) meta.version = version_override;
    if (!allow_todo) {
        std::vector<std::string> todos;
        if (meta.maintainer.empty() || contains_todo(meta.maintainer) || contains_todo(meta.maintainer_email))
            todos.push_back("<maintainer> still contains placeholder/TODO");
        if (meta.license.empty() || contains_todo(meta.license))
            todos.push_back("<license> still contains placeholder/TODO");
        if (!todos.empty()) {
            for (const auto& t : todos) std::fprintf(stderr, "fw pack: package.xml: %s\n", t.c_str());
            std::fprintf(
                stderr,
                "fw pack: fill in package.xml metadata before packaging (or pass --allow-todo for local testing)\n");
            return 1;
        }
    }

    // The installed fw packages the graph, sub-graph and tree files under graphs/ use must be package.xml dependencies:
    // a pkg:// sub-graph or a block type written only in YAML is linked by nothing, so the build would not tell
    if (const auto undeclared = undeclared_in_project(root); !undeclared.empty()) {
        std::fprintf(stderr,
                     "fw pack: package.xml does not name these installed packages, which the project uses; the .deb "
                     "would install without them:\n%s(add <exec_depend>..</exec_depend> for each, <depend> when the "
                     "project also builds against it; fw explain package_depend)\n",
                     undeclared.c_str());
        return 1;
    }

    std::string distro = "humble";
    if (const char* d = std::getenv("ROS_DISTRO"); d && *d) distro = d;
#ifdef FW_ROS_DISTRO
    else if (std::strlen(FW_ROS_DISTRO) > 0) distro = FW_ROS_DISTRO;
#endif
    if (prefix.empty()) prefix = "/opt/ros/" + distro;
    while (prefix.size() > 1 && prefix.back() == '/') prefix.pop_back();
    if (prefix.empty() || prefix[0] != '/') {
        std::fprintf(stderr, "fw pack: --prefix must be an absolute path (got '%s')\n", prefix.c_str());
        return 1;
    }

    const auto arch_r = run_cmd({"dpkg", "--print-architecture"});
    if (arch_r.code != 0 || trim_ws(arch_r.out).empty()) {
        std::fprintf(stderr, "fw pack: cannot determine dpkg architecture (is dpkg installed?): %s\n",
                     arch_r.err.c_str());
        return 1;
    }
    const std::string arch = trim_ws(arch_r.out);
    const std::string deb_pkg = "ros-" + distro + "-" + to_kebab(meta.name);
    if (out_dir.empty()) out_dir = root;
    fs::path out_dir_p = fs::absolute(out_dir).lexically_normal();
    std::error_code ec;
    fs::create_directories(out_dir_p, ec);
    const fs::path deb_path = out_dir_p / (deb_pkg + "_" + meta.version + "_" + arch + ".deb");

    // package.xml dependencies as Debian packages, before the build: one that cannot be named stops here, not after
    // ten minutes of building, and never as a guessed name the .deb could not be installed with
    static const std::set<std::string> kSkipXmlDeps = {"fw", "ament_cmake", "rosidl_default_generators",
                                                       "ament_lint_auto", "ament_lint_common"};
    std::vector<std::string> xml_debs;
    {
        std::string unresolved;
        for (const auto& d : meta.deps) {
            if (d == meta.name || kSkipXmlDeps.count(d)) continue;
            std::string why;
            std::string deb = resolve_rosdep_apt(d, distro, why);
            if (deb.empty() && installed_ros_package(d, distro)) deb = "ros-" + distro + "-" + to_kebab(d);
            if (deb.empty()) {
                unresolved += "\n  " + d + " (" + why + ")";
                continue;
            }
            xml_debs.push_back(deb);
        }
        if (!unresolved.empty()) {
            std::fprintf(stderr,
                         "fw pack: cannot tell the Debian package of these package.xml dependencies, which are not ROS "
                         "packages installed here:%s\nrosdep names them: run 'rosdep update' (and 'sudo rosdep init' "
                         "once on this machine), then pack again.\n",
                         unresolved.c_str());
            return 1;
        }
    }

    // 2. Clean Release build & staged install into temporary directory
    const TempWorkspace tmp = make_pack_temp();
    if (tmp.path.empty()) {
        std::fprintf(stderr, "fw pack: cannot create temporary staging directory\n");
        return 1;
    }
    const fs::path stage = tmp.path / "stage";
    fs::create_directories(stage, ec);

    fs::path build_dir;
    if (no_build) {
        const fs::path colcon_b = fs::path(root) / "build" / meta.name;
        const fs::path plain_b = fs::path(root) / "build";
        if (fs::is_regular_file(colcon_b / "CMakeCache.txt", ec)) build_dir = colcon_b;
        else if (fs::is_regular_file(plain_b / "CMakeCache.txt", ec)) build_dir = plain_b;
        else {
            std::fprintf(stderr, "fw pack: --no-build given, but no CMakeCache.txt found in %s or %s\n",
                         colcon_b.c_str(), plain_b.c_str());
            return 1;
        }
    } else {
        build_dir = tmp.path / "build";
        fs::create_directories(build_dir, ec);
        std::printf("fw pack: configuring %s (Release, prefix=%s)...\n", meta.name.c_str(), prefix.c_str());
        const auto cfg = run_cmd({"cmake", "-S", root, "-B", build_dir.string(), "-DCMAKE_BUILD_TYPE=Release",
                                  "-DCMAKE_INSTALL_PREFIX=" + prefix, "-DBUILD_TESTING=OFF"});
        if (cfg.code != 0) {
            std::fprintf(stderr, "fw pack: cmake configure failed:\n%s\n%s\n", cfg.out.c_str(), cfg.err.c_str());
            return 1;
        }
        std::printf("fw pack: building %s...\n", meta.name.c_str());
        // As many jobs as cores (colcon's default): a bare --parallel is make -j, no limit, and a package with
        // many Release translation units runs the machine out of memory. CMAKE_BUILD_PARALLEL_LEVEL overrides it.
        std::vector<std::string> build_cmd{"cmake", "--build", build_dir.string()};
        if (const char* level = std::getenv("CMAKE_BUILD_PARALLEL_LEVEL"); !level || !*level)
            build_cmd.insert(build_cmd.end(),
                             {"--parallel", std::to_string(std::max(1u, std::thread::hardware_concurrency()))});
        const auto bld = run_cmd(build_cmd);
        if (bld.code != 0) {
            std::fprintf(stderr, "fw pack: cmake build failed:\n%s\n%s\n", bld.out.c_str(), bld.err.c_str());
            return 1;
        }
    }

    std::printf("fw pack: staging install to %s...\n", prefix.c_str());
    const auto inst = run_cmd({"cmake", "--install", build_dir.string(), "--prefix", prefix}, {},
                              {{"DESTDIR", stage.string()}});
    if (inst.code != 0) {
        std::fprintf(stderr, "fw pack: cmake --install failed:\n%s\n%s\n", inst.out.c_str(), inst.err.c_str());
        return 1;
    }

    const fs::path staged_prefix = stage / prefix.substr(1);
    const fs::path staged_share = staged_prefix / "share" / meta.name;
    // Remove any accidental .fw/ directory from staged tree
    fs::remove_all(staged_share / ".fw", ec);
    // Ensure package.xml is present in share/<pkg>/ (ament_cmake installs it, plain CMake may not)
    if (!fs::is_regular_file(staged_share / "package.xml", ec)) {
        fs::create_directories(staged_share, ec);
        fs::copy_file(fs::path(root) / "package.xml", staged_share / "package.xml",
                      fs::copy_options::overwrite_existing, ec);
    }

    const fs::path staged_manifest = staged_share / "fw_manifest.json";
    const fs::path staged_marker = staged_prefix / "share" / "ament_index" / "resource_index" / "fw_blocks" / meta.name;
    if (!fs::is_regular_file(staged_manifest, ec) || !fs::is_regular_file(staged_marker, ec)) {
        std::fprintf(stderr,
                     "fw pack: staged install is missing fw_manifest.json or fw_blocks ament marker "
                     "(does CMakeLists.txt call fw_add_blocks()?)\n");
        return 1;
    }

    // 3. Pre-pack validation of staged graphs & trees
    const std::string fw_exe = self_exe();
    const char* cur_ament = std::getenv("AMENT_PREFIX_PATH");
    const char* cur_ld = std::getenv("LD_LIBRARY_PATH");
    const std::string check_ament = staged_prefix.string() +
                                    (cur_ament && *cur_ament ? (std::string(":") + cur_ament) : "");
    const std::string check_ld = (staged_prefix / "lib").string() + ":" + (staged_prefix / "lib" / meta.name).string() +
                                 (cur_ld && *cur_ld ? (std::string(":") + cur_ld) : "");
    const std::map<std::string, std::string> check_env = {{"AMENT_PREFIX_PATH", check_ament},
                                                          {"LD_LIBRARY_PATH", check_ld}};

    if (fs::is_directory(staged_share / "trees", ec)) {
        for (const auto& e : fs::recursive_directory_iterator(staged_share / "trees", ec)) {
            if (!e.is_regular_file(ec)) continue;
            const std::string fn = e.path().filename().string();
            if (fn.size() > 10 && fn.compare(fn.size() - 10, 10, ".tree.yaml") == 0) {
                const auto chk = run_cmd({fw_exe, "check", "--json", "--tree", e.path().string()}, {}, check_env);
                if (chk.code != 0) {
                    std::fprintf(stderr, "fw pack: pre-pack check failed for tree %s:\n%s\n%s\n", e.path().c_str(),
                                 chk.out.c_str(), chk.err.c_str());
                    return 1;
                }
            }
        }
    }
    if (fs::is_directory(staged_share / "graphs", ec)) {
        for (const auto& e : fs::directory_iterator(staged_share / "graphs", ec)) {
            if (!e.is_regular_file(ec)) continue;
            const std::string fn = e.path().filename().string();
            if (fn.size() > 11 && fn.compare(fn.size() - 11, 11, ".graph.yaml") == 0) {
                const auto chk = run_cmd({fw_exe, "check", e.path().string()}, {}, check_env);
                if (chk.code != 0) {
                    std::fprintf(stderr, "fw pack: pre-pack check failed for graph %s:\n%s\n%s\n", e.path().c_str(),
                                 chk.out.c_str(), chk.err.c_str());
                    return 1;
                }
            }
        }
    }

    // 4. Derive Debian Depends: ABI pin + dpkg-shlibdeps + package.xml deps + ldd/dpkg -S cross-check
    std::vector<std::string> elfs;
    for (const auto& e : fs::recursive_directory_iterator(staged_prefix, ec)) {
        if (e.is_regular_file(ec) && !e.is_symlink(ec) && is_elf_file(e.path()))
            elfs.push_back(fs::relative(e.path(), stage, ec).string());
    }

    std::set<std::string> dep_set;
    std::set<std::string> dep_names_bare;  // bare deb names (without version constraint) for deduplication
    auto add_dep = [&](const std::string& raw_dep) {
        const std::string d = trim_ws(raw_dep);
        if (d.empty()) return;
        const std::string bare = trim_ws(d.substr(0, d.find_first_of(" (|")));
        if (bare.empty() || bare == deb_pkg) return;
        if (dep_names_bare.insert(bare).second) dep_set.insert(d);
    };

    // 4a. Framework pin: this fw up to the next minor version (fw_pin). Both bounds in one item, so they stay in this
    // order and the name is in dep_names_bare once
    add_dep(pin_text(distro, fw_pin(distro)));

    // 4b. package.xml dependencies
    std::set<std::string> xml_deb_names;
    for (const auto& deb : xml_debs) {  // resolved before the build
        xml_deb_names.insert(deb);
        add_dep(deb);
    }

    // 4c. dpkg-shlibdeps on staged ELF files
    if (!elfs.empty()) {
        fs::create_directories(stage / "debian", ec);
        {
            std::ofstream ctl(stage / "debian" / "control");
            ctl << "Source: " << deb_pkg << "\n";
        }
        std::vector<std::string> sh_args = {"dpkg-shlibdeps", "-O", "-l" + (staged_prefix / "lib").string(),
                                            "--ignore-missing-info"};
        for (const auto& e : elfs) sh_args.push_back(e);
        const auto sh = run_cmd(sh_args, stage, {{"LD_LIBRARY_PATH", check_ld}});
        fs::remove_all(stage / "debian", ec);
        if (sh.code == 0) {
            std::istringstream in(sh.out);
            for (std::string line; std::getline(in, line);) {
                if (line.rfind("shlibs:Depends=", 0) == 0) {
                    std::stringstream ss(line.substr(15));
                    for (std::string item; std::getline(ss, item, ',');) add_dep(item);
                }
            }
        }

        // 4d. ldd + dpkg -S cross-check for /opt/ros/<distro> and /opt/fw libraries
        std::set<std::string> ros_sos;
        const std::string ros_pfx = "/opt/ros/" + distro + "/";
        for (const auto& e : elfs) {
            const auto ld = run_cmd({"ldd", (stage / e).string()}, {}, {{"LD_LIBRARY_PATH", check_ld}});
            std::istringstream in(ld.out);
            for (std::string line; std::getline(in, line);) {
                const auto arrow = line.find("=> ");
                if (arrow == std::string::npos) continue;
                std::string rest = trim_ws(line.substr(arrow + 3));
                const auto sp = rest.find(' ');
                if (sp != std::string::npos) rest.resize(sp);
                if (rest.rfind(ros_pfx, 0) == 0) ros_sos.insert(rest);
            }
        }
        if (!ros_sos.empty()) {
            // What fw's own package depends on comes with it: libraries reached through libfw (rclcpp, ...) are
            // not this package's to declare
            std::set<std::string> fw_deps;
            {
                const auto q = run_cmd({"dpkg-query", "-W", "-f=${Depends}", "fw-" + distro});
                std::istringstream ss(q.out);
                for (std::string item; std::getline(ss, item, ',');) {
                    std::string name = trim_ws(item);
                    const auto cut = name.find_first_of(" (:");
                    if (cut != std::string::npos) name.resize(cut);
                    if (!name.empty()) fw_deps.insert(name);
                }
            }
            std::vector<std::string> dp_args = {"dpkg", "-S"};
            for (const auto& so : ros_sos) dp_args.push_back(so);
            const auto dp = run_cmd(dp_args);
            std::istringstream in(dp.out);
            for (std::string line; std::getline(in, line);) {
                const auto colon = line.find(':');
                if (colon == std::string::npos) continue;
                const std::string pkg = trim_ws(line.substr(0, colon));
                if (pkg.empty() || pkg == "ros-" + distro + "-ros-base" || pkg == "fw-" + distro || pkg == deb_pkg)
                    continue;
                if (!xml_deb_names.count(pkg) && !dep_names_bare.count(pkg) && !fw_deps.count(pkg)) {
                    std::fprintf(
                        stderr,
                        "fw pack: warning: implicit runtime dependency '%s' found via ldd (not listed in package.xml)\n",
                        pkg.c_str());
                }
                add_dep(pkg);
            }
        }
    }

    // 5. Write DEBIAN/control and build reproducible .deb
    std::string depends_str;
    for (const auto& d : dep_set) depends_str += (depends_str.empty() ? "" : ", ") + d;

    fs::create_directories(stage / "DEBIAN", ec);
    {
        std::ofstream ctl(stage / "DEBIAN" / "control", std::ios::binary | std::ios::trunc);
        const std::string maint = meta.maintainer.empty()
                                      ? "fw user <noreply@example.com>"
                                      : (meta.maintainer_email.empty()
                                             ? meta.maintainer
                                             : (meta.maintainer + " <" + meta.maintainer_email + ">"));
        const std::string desc = meta.description.empty() ? ("fw robotics package " + meta.name) : meta.description;
        ctl << "Package: " << deb_pkg << "\n"
            << "Version: " << meta.version << "\n"
            << "Architecture: " << arch << "\n"
            << "Maintainer: " << maint << "\n"
            << "Depends: " << depends_str << "\n"
            << "Section: devel\n"
            << "Priority: optional\n"
            << "Description: " << desc << "\n"
            << " Exported by fw pack (fw " << FW_VERSION << ", install prefix " << prefix << ").\n";
    }

    if (const char* sde = std::getenv("SOURCE_DATE_EPOCH"); sde && *sde) {
        const std::time_t epoch = static_cast<std::time_t>(std::strtoll(sde, nullptr, 10));
        if (epoch > 0) normalize_mtimes(stage, epoch);
    }

    const auto deb = run_cmd({"dpkg-deb", "--build", "--root-owner-group", stage.string(), deb_path.string()});
    if (deb.code != 0) {
        std::fprintf(stderr, "fw pack: dpkg-deb failed:\n%s\n%s\n", deb.out.c_str(), deb.err.c_str());
        return 1;
    }

    // 6. Optional --verify
    if (verify) {
        const auto info = run_cmd({"dpkg-deb", "--info", deb_path.string()});
        const auto contents = run_cmd({"dpkg-deb", "--contents", deb_path.string()});
        if (info.code != 0 || contents.code != 0) {
            std::fprintf(stderr, "fw pack: --verify failed reading %s\n", deb_path.c_str());
            return 1;
        }
        const std::string want_mf = "share/" + meta.name + "/fw_manifest.json";
        const std::string want_mk = "share/ament_index/resource_index/fw_blocks/" + meta.name;
        if (contents.out.find(want_mf) == std::string::npos || contents.out.find(want_mk) == std::string::npos) {
            std::fprintf(stderr, "fw pack: --verify failed: missing %s or %s in %s\n", want_mf.c_str(), want_mk.c_str(),
                         deb_path.c_str());
            return 1;
        }
        const FwPin pin = fw_pin(distro);
        const std::string lower = "fw-" + distro + " (>= " + pin.lower + ")";
        const std::string upper = "fw-" + distro + " (<< " + pin.upper + ")";
        if (info.out.find(lower) == std::string::npos ||
            (!pin.upper.empty() && info.out.find(upper) == std::string::npos)) {
            std::fprintf(stderr, "fw pack: --verify failed: the control file does not pin fw to %s\n",
                         pin_text(distro, pin).c_str());
            return 1;
        }
        std::printf("fw pack: verified %s\n", deb_path.c_str());
    }

    std::printf("package: %s\n", deb_path.c_str());
    std::printf("Depends: %s\n", depends_str.c_str());
    return 0;
}

}  // namespace fw_cli
