#include "fw/graph_file.hpp"
#include "fw/param_file.hpp"
#include "fw/robot_hardware.hpp"

#include <cstdlib>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <regex>
#include <set>
#include <sstream>

#include <yaml-cpp/yaml.h>

#include "fw/robot_file.hpp"
#include "fw/tree_file.hpp"
#include "sha256.hpp"
#include "yaml_reader.hpp"

namespace fw {
namespace {

namespace fs = std::filesystem;


class Parser : public internal::YamlReader {
public:
    Parser(std::string path, const TreeTexts& unsaved) : YamlReader(std::move(path)), unsaved_(unsaved) {}

    GraphFileResult run(const std::string& text) {
        GraphFile gf;
        gf.path = path_;
        gf.sha256 = internal::sha256_hex(text);
        YAML::Node root;
        try {
            root = YAML::Load(text);
        } catch (const YAML::ParserException& e) {
            error_at(e.mark, e.msg);
            return finish(std::move(gf));
        }
        if (!root.IsMap()) {
            error(root, "the graph file is a YAML mapping (version, ros_distro, boxes, edges, taps)");
            return finish(std::move(gf));
        }
        gf.project_root = root_ = find_project_root();
        gf.spec.root = root_;  // URIs name files under it (§4.8)
        gf.spec.file = fs::absolute(path_).lexically_normal().string();  // recordings carry it (§6 M9 D4)
        gf.spec.file_text = text;
        gf.spec.file_sha256 = gf.sha256;
        if (gf.project_root.empty()) {
            errors_.push_back(path_ + ": no package.xml in this folder or above; a graph file lives in a "
                                     "project's graphs/ folder (§5 project structure)");
            diagnostics_.push_back({Severity::error, errors_.back(), {}});
        }

        bool has_version = false, has_distro = false, has_boxes = false;
        for (const auto& [k, v] : entries(root, "the graph",
                                          {"version", "ros_distro", "use_sim_time", "mode", "cores", "boxes", "edges",
                                           "taps", "resources", "groups", "sim", "robots"})) {
            if (k == "version") {
                has_version = true;
                if (auto n = integer(v, "version")) {
                    gf.version = static_cast<int>(*n);
                    if (*n != 1) error(v, "version " + std::to_string(*n) + " is not supported; this fw reads version 1");
                }
            } else if (k == "ros_distro") {
                has_distro = true;
                if (auto s = scalar(v, "ros_distro")) gf.ros_distro = *s;
            } else if (k == "use_sim_time") {
                if (auto b = boolean(v, "use_sim_time")) gf.use_sim_time = gf.spec.use_sim_time = *b;
            } else if (k == "mode") {
                if (auto s = choice(v, "mode", {"service", "job"})) {
                    gf.mode = *s;
                    gf.spec.mode = *s == "job" ? Mode::job : Mode::service;
                }
            } else if (k == "cores") {
                if (auto n = integer(v, "cores", 1)) gf.spec.cores = static_cast<std::size_t>(*n);
            } else if (k == "boxes") {
                has_boxes = true;
                boxes(v, gf.spec);
            } else if (k == "edges") {
                edges(v, gf.spec);
            } else if (k == "taps") {
                taps(v, gf.spec);
            } else if (k == "resources") {
                error(v, "resources are declared in their box (boxes: <box>: resources:, §4.4)");
            } else if (k == "groups") {
                groups(v, gf.spec);
            } else if (k == "sim") {
                sim(v, gf.spec);
            } else if (k == "robots") {
                robots(v, gf.spec);
            }
        }
        reconcile_robots(root, gf.spec);
        sim_blocks(root, gf.spec);
        if (!has_version) error(root, "version is required (version: 1)");
        if (!has_distro) error(root, "ros_distro is required (e.g. ros_distro: humble)");
        if (!has_boxes) error(root, "boxes is required: every block belongs to a declared box");

        return finish(std::move(gf));
    }

private:
    GraphFileResult result_;
    std::set<std::string> block_names_;
    std::string root_;  // the project root, for data URIs
    std::map<std::string, TreeFileResult> trees_;  // tree files read, by path (relative to graphs/)
    const TreeTexts& unsaved_;  // tree files' unsaved text
    std::map<std::string, YAML::Node> sim_at_;  // where each block's sim: is written ("<top>": the graph's)
    bool sim_has_robot_ = false;                 // sim: names its robot (sim: { robot: ... })
    YAML::Node robots_at_;                       // the graph's robots:
    std::map<std::string, SimSpec> robot_file_;  // robots: with a path: its robot.yaml, read

    // A behavior block's tree (§4.13): read once per file; its errors are the graph's, each in its own file
    std::shared_ptr<const TreeSpec> tree(const YAML::Node& at, const std::string& path, const std::string& block) {
        if (root_.empty()) return nullptr;  // reported: no project root
        auto it = trees_.find(path);
        if (it == trees_.end()) {
            it = trees_.emplace(path, parse_tree_file((fs::path(root_) / "graphs").string(), path, unsaved_)).first;
            const auto& r = it->second;
            errors_.insert(errors_.end(), r.errors.begin(), r.errors.end());
            warnings_.insert(warnings_.end(), r.warnings.begin(), r.warnings.end());
            for (auto d : r.diagnostics) {
                if (d.where.tree.empty()) d.where.tree = d.file;
                diagnostics_.push_back(std::move(d));
            }
        }
        if (!it->second.tree) note(at, "block '" + block + "': " + path + " has errors; they are reported in that file");
        return it->second.tree;
    }

    GraphFileResult finish(GraphFile gf) {
        gf.positions = std::move(positions_);
        result_.errors = std::move(errors_);
        result_.warnings = std::move(warnings_);
        result_.diagnostics = std::move(diagnostics_);
        for (const auto& [p, r] : trees_)
            if (r.tree) result_.trees[p] = r.tree;
        if (result_.errors.empty()) result_.graph = std::move(gf);
        return std::move(result_);
    }

    std::string find_project_root() const {
        std::error_code ec;
        fs::path dir = fs::absolute(fs::path(path_), ec).parent_path();
        for (; !dir.empty(); dir = dir.parent_path()) {
            if (fs::exists(dir / "package.xml", ec)) return dir.lexically_normal().string();
            if (dir == dir.root_path()) break;
        }
        return {};
    }


    // ---- boxes ----
    void boxes(const YAML::Node& n, GraphSpec& g) {
        if (!n.IsMap() || n.size() == 0) {
            error(n, "boxes maps box names to their settings, and declares at least one box");
            return;
        }
        for (const auto& [name, v] : entries(n, "boxes", all_keys(n))) {
            written_at("box:" + name, v);
            BoxSpec& box = g.box(name);
            const std::string what = "box '" + name + "'";
            for (const auto& [k, x] : entries(v, what,
                                              {"blocks", "workers", "priority", "stop_timeout", "eos_timeout", "connect_timeout", "stats_window",
                                               "detection_min_samples", "tap_record", "tap_queue", "on_crash",
                                               "restart_backoff", "max_restarts", "restart_window", "resources"})) {
                const std::string kw = what + " " + k;
                if (k == "blocks") blocks(x, name, g);
                else if (k == "workers") { if (auto i = integer(x, kw, 1)) box.workers = static_cast<std::size_t>(*i); }
                else if (k == "priority") priority(x, what, box.priority);
                else if (k == "stop_timeout") { if (auto d = duration(x, kw)) box.stop_timeout = *d; }
                else if (k == "eos_timeout") { if (auto d = duration(x, kw)) box.eos_timeout = *d; }
                else if (k == "connect_timeout") { if (auto d = duration(x, kw)) box.connect_timeout = *d; }
                else if (k == "stats_window") { if (auto d = duration(x, kw)) box.stats_window = *d; }
                else if (k == "detection_min_samples") { if (auto i = integer(x, kw, 1)) box.detection_min_samples = static_cast<std::size_t>(*i); }
                else if (k == "tap_record") {  // true / false (§6 M9 R2); the M4 out:// form is gone
                    if (auto s = scalar(x, kw); s && s->rfind("out://", 0) == 0)
                        error(x, kw + " is true or false: recordings go to out://runs/<session>/<box>-<run>.mcap "
                                      "(§6 M9 R2); write tap_record: true instead of '" + *s + "'");
                    else if (auto b = boolean(x, kw)) box.tap_record = *b;
                }
                else if (k == "tap_queue") { if (auto i = integer(x, kw, 1)) box.tap_queue = static_cast<std::size_t>(*i); }
                else if (k == "on_crash") {
                    if (auto s = choice(x, kw, {"report", "restart"})) box.restart_on_crash = *s == "restart";
                }
                else if (k == "restart_backoff") { if (auto d = duration(x, kw)) box.restart_backoff = *d; }
                else if (k == "restart_window") { if (auto d = duration(x, kw)) box.restart_window = *d; }
                else if (k == "max_restarts") { if (auto i = integer(x, kw, 0)) box.max_restarts = static_cast<std::size_t>(*i); }
                else if (k == "resources") resources(x, what, box);
            }
        }
    }


    void priority(const YAML::Node& n, const std::string& what, BoxPriority& p) {
        const std::string pw = what + " priority";
        for (const auto& [k, x] : entries(n, pw, {"nice", "realtime", "cpus", "lock_memory"})) {
            if (k == "nice") { if (auto i = integer(x, pw + " nice", -20, 19)) p.nice = static_cast<int>(*i); }
            else if (k == "realtime") { if (auto i = integer(x, pw + " realtime", 1, 99)) p.realtime = static_cast<int>(*i); }
            else if (k == "lock_memory") { if (auto b = boolean(x, pw + " lock_memory")) p.lock_memory = *b; }
            else if (k == "cpus") {
                if (!x.IsSequence()) {
                    error(x, pw + " cpus is a list of CPU numbers, e.g. [2, 3]");
                    continue;
                }
                for (const auto& c : x)
                    if (auto i = integer(c, pw + " cpus", 0)) p.cpus.push_back(static_cast<int>(*i));
            }
        }
        if (p.nice && p.realtime) error(n, pw + " sets both nice and realtime; choose one");
    }

    // ---- blocks ----
    void blocks(const YAML::Node& n, const std::string& box, GraphSpec& g) {
        for (const auto& [name, v] : entries(n, "box '" + box + "' blocks", all_keys(n))) {
            const std::string what = "block '" + name + "'";
            if (!block_names_.insert(name).second) {
                error(v, what + " is declared twice; block names are unique in the whole graph");
                continue;
            }
            GraphSpec::Block b;
            b.name = name;
            written_at("block:" + name, v);
            b.box = box;
            const auto items = entries(v, what, {"algorithm", "driver", "device", "ros", "tree", "transport", "threads",
                                                 "queue", "max_wait", "topics", "service", "file", "on_error",
                                                 "restart_backoff", "max_restarts", "restart_window", "input_timeout", "init", "op",
                                                 "watchdog", "actuate", "period", "sim", "targets", "hardware", "robot"});
            int kinds = 0;
            for (const auto& [k, x] : items) {
                if (k == "algorithm" || k == "driver" || k == "device" || k == "ros" || k == "tree" ||
                    k == "transport") {
                    ++kinds;
                    if (k == "transport") {
                        error(x, "transport blocks (gRPC / WebSocket) are not implemented yet");
                        continue;
                    }
                    if (k == "tree") {  // a behavior block (§4.13): its tree file, relative to graphs/
                        if (auto s = scalar(x, what + " tree")) {
                            b.kind = k;
                            b.type = *s;
                            b.tree = tree(x, *s, name);
                        }
                        continue;
                    }
                    if (auto s = scalar(x, what + " " + k)) {
                        b.kind = k;
                        b.type = *s;
                    }
                } else if (k == "threads") {
                    if (auto i = integer(x, what + " threads", 1)) b.threads = static_cast<std::size_t>(*i);
                } else if (k == "queue") {
                    queue(x, what, b);
                } else if (k == "max_wait") {
                    for (const auto& [port, w] : entries(x, what + " max_wait", all_keys(x))) {
                        if (w.IsScalar() && w.Scalar() == "unbounded") {
                            b.max_wait[port] = MaxWait{true, {}};
                        } else if (auto d = duration(w, what + " max_wait '" + port + "'")) {
                            b.max_wait[port] = MaxWait{false, *d};
                        }
                    }
                } else if (k == "file") {
                    continue;  // an mcap driver's binding: below, once the kind is known
                } else if (k == "on_error") {
                    if (auto o = choice(x, what + " on_error", {"report", "restart", "stop_box"}))
                        b.on_error = *o == "report" ? OnError::report : *o == "restart" ? OnError::restart : OnError::stop_box;
                } else if (k == "restart_backoff") {
                    if (auto d = duration(x, what + " restart_backoff")) b.restart_backoff = *d;
                } else if (k == "restart_window") {
                    if (auto d = duration(x, what + " restart_window")) b.restart_window = *d;
                } else if (k == "max_restarts") {
                    if (auto i = integer(x, what + " max_restarts", 1)) b.max_restarts = static_cast<std::size_t>(*i);
                } else if (k == "input_timeout") {
                    for (const auto& [port, t] : entries(x, what + " input_timeout", all_keys(x)))
                        if (auto d = duration(t, what + " input_timeout '" + port + "'")) b.input_timeout[port] = *d;
                } else if (k == "init") {
                    for (const auto& [port, i] : entries(x, what + " init", all_keys(x)))
                        if (auto iv = boolean(i, what + " init '" + port + "'")) b.init[port] = *iv;
                } else if (k == "op") {
                    if (auto s = scalar(x, what + " op")) b.op = *s;
                } else if (k == "watchdog") {  // an actuator's command ports (§4.7); 0: none
                    for (const auto& [port, t] : entries(x, what + " watchdog", all_keys(x))) {
                        if (t.IsScalar() && t.Scalar() == "0") {
                            b.watchdog[port] = Duration::zero();
                        } else if (auto d = duration(t, what + " watchdog '" + port + "'")) {
                            b.watchdog[port] = *d;
                        }
                    }
                } else if (k == "actuate") {  // a device is opened during a replay or job (§4.7)
                    if (auto a = boolean(x, what + " actuate")) b.actuate = *a;
                } else if (k == "period") {  // how often a device outside a group reads (§4.7)
                    if (auto d = duration(x, what + " period")) b.period = *d;
                } else if (k == "sim") {  // port -> the world's resource (sim-protocol.md)
                    for (const auto& [port, r] : entries(x, what + " sim", all_keys(x)))
                        if (auto s = scalar(r, what + " sim '" + port + "'")) b.sim[port] = *s;
                    sim_at_[name] = x;
                } else if (k == "hardware") {  // its FW_HARDWARE fields under the robot's names (plan isaac-sim D10)
                    for (const auto& [field, entry] : entries(x, what + " hardware", all_keys(x)))
                        if (auto e = scalar(entry, what + " hardware '" + field + "'")) b.hardware[field] = *e;
                } else if (k == "robot") {
                    if (auto r = scalar(x, what + " robot")) b.robot = *r;
                } else if (k == "targets") {
                    if (!x.IsSequence()) {
                        error(x, what + " targets is a list of targets, e.g. [sim]");
                        continue;
                    }
                    for (const auto& t : x)
                        if (auto s = choice(t, what + " targets", {"real", "sim"})) {
                            const Target tg = *s == "sim" ? Target::sim : Target::real;
                            if (std::find(b.targets.begin(), b.targets.end(), tg) == b.targets.end()) b.targets.push_back(tg);
                        }
                    if (b.targets.empty()) error(x, what + " targets names at least one target (real, sim)");
                }
            }
            const bool sim_only = b.targets.size() == 1 && b.targets[0] == Target::sim;
            if (kinds == 0 && sim_only && !b.sim.empty()) {  // only in the world: the bridge is all there is
                g.blocks.push_back(std::move(b));
                continue;
            }
            if (kinds != 1) {
                error(v, what + " names its kind once: algorithm: <type>, driver: <type>, device: <type>, ros: <type> or "
                                "tree: <file>" + std::string(kinds == 0 ? " (a block only in the simulated world has "
                                                                          "targets: [sim] and its sim: bindings instead)" : ""));
                continue;
            }
            if (b.kind == "tree" && v["queue"])
                error(v["queue"], what + ": a behavior block's input queues are set in its tree file (inputs: <name>: queue:)");
            for (const auto& [k, x] : items) {
                if (k == "file") {  // an mcap driver's data (§4.7)
                    if (b.kind != "driver") {
                        error(x, what + ": file is the data of an mcap driver (driver: <type>)");
                        continue;
                    }
                    if (x.IsSequence()) {
                        for (const auto& f : x)
                            if (auto u = scalar(f, what + " file")) b.files.push_back(uri_path(f, *u, "bags://", "bags"));
                    } else if (auto u = scalar(x, what + " file")) {
                        b.files.push_back(uri_path(x, *u, "bags://", "bags"));
                    }
                    continue;
                }
                if (k != "topics" && k != "service") continue;
                if (k == "topics" && b.kind == "driver") {  // an mcap driver: port -> topic (§4.7)
                    for (const auto& [port, t] : entries(x, what + " topics", all_keys(x)))
                        if (auto s2 = scalar(t, what + " topics '" + port + "'")) b.ros[port].topic = *s2;
                    continue;
                }
                if (b.kind != "ros") {
                    error(x, what + ": " + k + " binds the ports of ROS boundary blocks (ros: <type>)");
                    continue;
                }
                if (k == "topics") topics(x, what, b);
                else service(x, what, b);
            }
            g.blocks.push_back(std::move(b));
        }
    }

    // The world under the sim target (sim-protocol.md): { robot: <robot.yaml>, instance, mode }
    void sim(const YAML::Node& n, GraphSpec& g) {
        SimSpec s;
        bool has_robot = false;
        for (const auto& [k, x] : entries(n, "sim", {"robot", "instance", "mode", "step_timeout"})) {
            if (k == "robot") {
                auto p = scalar(x, "sim robot");
                if (!p) continue;
                has_robot = true;
                // A name alone (robot: rover): the world says what the robot has, when a box connects
                static const std::regex name_re("[A-Za-z][A-Za-z0-9_-]*");
                if (std::regex_match(*p, name_re) &&
                    !fs::exists(fs::absolute(fs::path(path_)).parent_path() / *p)) {
                    s.robot.clear();
                    s.robot_name = *p;
                    s.described = false;
                    s.resources.clear();
                    continue;
                }
                // relative to the graph file: the robot lives in its own repository, beside or above the project
                fs::path rp(*p);
                if (rp.is_relative()) rp = fs::absolute(fs::path(path_)).parent_path() / rp;
                if (fs::is_directory(rp)) rp /= "robot.yaml";
                rp = rp.lexically_normal();
                auto r = parse_robot_file(rp.string());
                if (!r.robot) {
                    error(x, "sim robot: " + rp.string() + " has errors; they are reported in that file");
                    errors_.insert(errors_.end(), r.errors.begin(), r.errors.end());
                    diagnostics_.insert(diagnostics_.end(), r.diagnostics.begin(), r.diagnostics.end());
                    continue;
                }
                const std::string inst = s.instance;
                const auto mode = s.mode;
                const auto step_timeout = s.step_timeout;
                s = std::move(*r.robot);
                s.instance = inst, s.mode = mode, s.step_timeout = step_timeout;
            } else if (k == "instance") {
                if (auto i = scalar(x, "sim instance")) {
                    s.instance = *i;
                    static const std::regex re("[a-z0-9_]+");
                    if (!std::regex_match(*i, re)) error(x, "sim instance is the world's name for the robot, of a-z, 0-9 and _");
                }
            } else if (k == "step_timeout") {
                if (auto d = duration(x, "sim step_timeout")) {
                    if (*d <= Duration::zero()) error(x, "sim step_timeout must be greater than 0");
                    else s.step_timeout = *d;
                }
            } else if (auto m = choice(x, "sim mode", {"realtime", "lockstep"})) {
                s.mode = *m == "lockstep" ? SimSpec::Mode::lockstep : SimSpec::Mode::realtime;
            }
        }
        sim_has_robot_ = has_robot;
        sim_at_["<top>"] = n;
        g.sim = std::move(s);
    }

    // robots: (plan isaac-sim D10): name -> { kind, path, instance }. One for now.
    void robots(const YAML::Node& n, GraphSpec& g) {
        static const std::regex name_re("[a-z0-9_]+");
        robots_at_ = n;
        for (const auto& [name, x] : entries(n, "robots", all_keys(n))) {
            const std::string what = "robot '" + name + "'";
            if (!std::regex_match(name, name_re)) {
                error(x, what + ": a robot's name uses a-z, 0-9 and _");
                continue;
            }
            if (!g.robots.empty()) {
                error(x, what + ": multi-robot is not supported yet; a graph has one robot (robots: " + g.robots[0].name + ")");
                continue;
            }
            GraphSpec::Robot r;
            r.name = name;
            std::string path;
            for (const auto& [k, v] : entries(x, what, {"kind", "path", "instance"})) {
                if (k == "kind") {
                    if (auto t = scalar(v, what + " kind")) r.kind = *t;
                } else if (k == "path") {
                    if (auto t = scalar(v, what + " path")) path = *t;
                } else if (auto t = scalar(v, what + " instance")) {
                    r.instance = *t;
                    if (!std::regex_match(*t, name_re)) error(v, what + " instance is the world's name for the robot, of a-z, 0-9 and _");
                }
            }
            if (r.kind.empty()) error(x, what + " names its kind: robot.yaml's name (kind: rover)");
            if (!path.empty()) {
                fs::path rp(path);
                if (rp.is_relative()) rp = fs::absolute(fs::path(path_)).parent_path() / rp;
                rp = rp.lexically_normal();
                if (rp.filename() == "robot.yaml") rp = rp.parent_path();
                auto rf = parse_robot_file((rp / "robot.yaml").string());
                std::error_code ec;
                if (!rf.robot && rp.parent_path() == "/robots" && !fs::is_directory("/robots", ec)) {
                    // The robots root is not mounted here: what to do, not only that the file is not there
                    error(x, what + ": /robots is not mounted in this container, so " + (rp / "robot.yaml").string() +
                                 " cannot be read; set the robots root with fw robots root <host folder> (or the editor's "
                                 "Set robots root…), then Rebuild Container");
                } else if (!rf.robot) {
                    error(x, what + ": " + (rp / "robot.yaml").string() + " has errors; they are reported in that file");
                    errors_.insert(errors_.end(), rf.errors.begin(), rf.errors.end());
                    diagnostics_.insert(diagnostics_.end(), rf.diagnostics.begin(), rf.diagnostics.end());
                } else {
                    if (!r.kind.empty() && rf.robot->robot_name != r.kind)
                        error(x, what + ": kind is " + r.kind + ", and " + (rp / "robot.yaml").string() + " is the robot " +
                                     rf.robot->robot_name);
                    // Under the robots root a robot's folder is its name: /robots/<name> on every side
                    if (rp.parent_path() == "/robots" && rp.filename().string() != rf.robot->robot_name)
                        error(x, what + ": the folder " + rp.string() + " holds the robot " + rf.robot->robot_name +
                                     "; under /robots a robot's folder is named as its robot.yaml name: rename the folder or the name");
                    r.file = (rp / "robot.yaml").string();
                    robot_file_[name] = std::move(*rf.robot);
                }
            }
            g.robots.push_back(std::move(r));
        }
    }

    // sim: and robots: together. robots: names the robot of both targets; sim: then has the world's settings only.
    // A graph with sim: { robot } alone has that robot as its one robots: entry.
    void reconcile_robots(const YAML::Node& root, GraphSpec& g) {
        if (g.robots.empty()) {
            if (g.sim && !sim_has_robot_) error(root["sim"], "sim needs the robot it drives (robot: <its name in the world>, or <path to robot.yaml>), "
                                                             "or the graph's robots:");
            if (g.sim && sim_has_robot_)
                g.robots.push_back({g.sim->robot_name.empty() ? std::string("robot") : g.sim->robot_name, g.sim->robot_name, g.sim->robot,
                                    g.sim->instance});
            return;
        }
        const GraphSpec::Robot& r = g.robots[0];
        if (g.sim && sim_has_robot_) {
            if (g.sim->robot_name != r.kind)
                error(root["sim"], "sim robot is " + g.sim->robot_name + ", and robots: " + r.name + " is a " + r.kind +
                                       "; name the robot once, in robots:");
            if (!r.instance.empty() && !g.sim->instance.empty() && r.instance != g.sim->instance)
                error(root["sim"], "sim instance is " + g.sim->instance + ", and robots: " + r.name + " has instance " + r.instance);
            return;
        }
        // The sim target only where the graph has one: sim:, or a block bound to the world
        const bool bound = std::any_of(g.blocks.begin(), g.blocks.end(), [](const GraphSpec::Block& b) { return !b.sim.empty(); });
        if (!g.sim && !bound) return;
        SimSpec s;
        if (auto it = robot_file_.find(r.name); it != robot_file_.end()) {
            s = it->second;
        } else {  // named only: the world says what it has, when a box connects
            s.robot_name = r.kind;
            s.described = false;
        }
        if (g.sim) {  // sim: { mode, step_timeout }
            s.mode = g.sim->mode;
            s.step_timeout = g.sim->step_timeout;
            s.instance = g.sim->instance;
        }
        if (!r.instance.empty()) s.instance = r.instance;
        g.sim = std::move(s);
        sim_at_["<top>"] = g.sim && root["sim"] ? root["sim"] : robots_at_;
    }

    // Bindings against the robot (sim-protocol.md): every name is one of its resources, in the right direction
    // for the kind of port it binds is checked once the ports are known (when the container is created)
    void sim_blocks(const YAML::Node& root, const GraphSpec& g) {
        for (const auto& b : g.blocks) {
            if (b.sim.empty()) continue;
            const YAML::Node& at = sim_at_.count(b.name) ? sim_at_[b.name] : root;
            if (!g.sim) {
                error(at, "block '" + b.name + "': sim binds ports to a simulated world; the graph names it at the top "
                          "(sim: { robot: <robot.yaml> })");
                continue;
            }
            if (!g.sim->described) continue;  // the world says what the robot has, when a box connects
            if (g.sim->resources.empty() && g.sim->robot.empty()) continue;  // the robot has errors, reported
            for (const auto& [port, res] : b.sim) {
                if (g.sim->resources.count(res)) continue;
                std::string list;
                for (const auto& [n, r] : g.sim->resources) list += (list.empty() ? "" : ", ") + n;
                error(at, "block '" + b.name + "' sim '" + port + "': the robot '" + g.sim->robot_name + "' has no '" + res +
                              "' (it has " + (list.empty() ? std::string("nothing to bind") : list) + ")");
            }
        }
    }

    // Control-loop groups (§4.3 groups): name -> { period, blocks, jitter_warn, rt_priority, cpu }
    void groups(const YAML::Node& n, GraphSpec& g) {
        for (const auto& [name, v] : entries(n, "groups", all_keys(n))) {
            const std::string what = "group '" + name + "'";
            GraphSpec::Group gr;
            gr.name = name;
            bool has_period = false, has_blocks = false;
            for (const auto& [k, x] : entries(v, what, {"period", "blocks", "jitter_warn", "rt_priority", "cpu"})) {
                if (k == "period") {
                    if (auto d = duration(x, what + " period")) {
                        has_period = true;
                        gr.period = *d;
                        if (*d <= Duration::zero()) error(x, what + " period must be greater than 0");
                    }
                } else if (k == "blocks") {
                    has_blocks = true;
                    if (!x.IsSequence()) {
                        error(x, what + " blocks is a list of block names, e.g. [encoder, pid, motor]");
                        continue;
                    }
                    for (const auto& b : x)
                        if (auto s = scalar(b, what + " blocks")) gr.blocks.push_back(*s);
                } else if (k == "jitter_warn") {  // 10% (or 10): a part of the period
                    std::string t = x.IsScalar() ? x.Scalar() : std::string();
                    if (!t.empty() && t.back() == '%') t.pop_back();
                    char* end = nullptr;
                    const double pct = t.empty() ? -1 : std::strtod(t.c_str(), &end);
                    if (t.empty() || *end != '\0' || pct <= 0 || pct > 100)
                        error(x, what + " jitter_warn is a part of the period, more than 0% and at most 100%, e.g. 10%");
                    else
                        gr.jitter_warn = pct / 100.0;
                } else if (k == "rt_priority") {
                    if (auto i = integer(x, what + " rt_priority", 1, 99)) gr.rt_priority = static_cast<int>(*i);
                } else if (k == "cpu") {
                    if (auto i = integer(x, what + " cpu", 0)) gr.cpu = static_cast<int>(*i);
                }
            }
            if (!has_period) error(v, what + " needs a period (e.g. period: 2ms)");
            if (!has_blocks || gr.blocks.empty()) error(v, what + " needs blocks: the devices and blocks it runs");
            g.groups.push_back(std::move(gr));
        }
    }

    void queue(const YAML::Node& n, const std::string& what, GraphSpec::Block& b) {
        for (const auto& [port, q] : entries(n, what + " queue", all_keys(n)))
            if (auto o = queue_value(q, what + " queue '" + port + "'")) b.queue[port] = *o;
    }


    void topics(const YAML::Node& n, const std::string& what, GraphSpec::Block& b) {
        for (const auto& [port, t] : entries(n, what + " topics", all_keys(n))) {
            const std::string tw = what + " topics '" + port + "'";
            RosPort rp;
            if (t.IsScalar()) {
                rp.topic = t.Scalar();
            } else {
                for (const auto& [k, x] : entries(t, tw, {"topic", "stamp", "qos", "static"})) {
                    if (k == "topic") {
                        if (auto s = scalar(x, tw + " topic")) rp.topic = *s;
                    } else if (k == "static") {
                        if (auto s = boolean(x, tw + " static")) rp.static_ = *s;
                    } else if (k == "stamp") {
                        static const std::vector<std::pair<std::string, RosStamp>> stamps = {
                            {"header", RosStamp::header},     {"header_or_receive", RosStamp::header_or_receive},
                            {"receive", RosStamp::receive},   {"envelope", RosStamp::envelope},
                            {"message", RosStamp::message}};
                        std::vector<std::string> names;
                        for (const auto& s : stamps) names.push_back(s.first);
                        if (auto s = choice(x, tw + " stamp", names))
                            for (const auto& [sn, sv] : stamps)
                                if (sn == *s) rp.stamp = sv;
                    } else {
                        for (const auto& [qk, qx] : entries(x, tw + " qos", {"reliability", "depth", "durability"})) {
                            if (qk == "reliability") {
                                if (auto s = choice(qx, tw + " qos reliability", {"reliable", "best_effort"}))
                                    rp.qos.reliability = *s == "reliable" ? Reliability::reliable : Reliability::best_effort;
                            } else if (qk == "depth") {
                                if (auto d = integer(qx, tw + " qos depth", 1)) rp.qos.depth = static_cast<std::size_t>(*d);
                            } else if (auto s = choice(qx, tw + " qos durability", {"volatile", "transient_local"})) {
                                rp.qos.durability = *s == "volatile" ? Durability::volatile_ : Durability::transient_local;
                            }
                        }
                    }
                }
            }
            b.ros[port] = rp;
        }
    }

    void service(const YAML::Node& n, const std::string& what, GraphSpec::Block& b) {
        const std::string sw = what + " service";
        bool has_name = false;
        for (const auto& [k, x] : entries(n, sw, {"name", "timeout", "max_inflight"})) {
            if (k == "name") {
                if (auto s = scalar(x, sw + " name")) {
                    b.service.name = *s;
                    has_name = true;
                }
            } else if (k == "timeout") {
                if (auto d = duration(x, sw + " timeout")) b.service.timeout = *d;
            } else if (auto i = integer(x, sw + " max_inflight", 1)) {
                b.service.max_inflight = static_cast<std::size_t>(*i);
            }
        }
        if (!has_name && n.IsMap()) error(n, sw + " needs a name");
    }

    // A data URI as a path under the project root (§5 project structure): prefix:// -> <root>/<folder>/
    std::string uri_path(const YAML::Node& at, const std::string& uri, const std::string& prefix, const std::string& folder) {
        if (uri.rfind(prefix, 0) != 0) {
            error(at, "'" + uri + "' is not a " + prefix + " URI");
            return {};
        }
        const std::string rel = uri.substr(prefix.size());
        if (rel.empty() || rel.find("..") != std::string::npos || rel.front() == '/') {
            error(at, "'" + uri + "' must name a file inside the project's " + folder + "/ folder");
            return {};
        }
        if (root_.empty()) return {};  // reported: no project root
        return (fs::path(root_) / folder / rel).lexically_normal().string();
    }

    // ---- edges ----
    // A box's shared resources (§4.4): name -> { type, policy, max_retained_tiles, store, file options }, or a file
    // { plugin: data://..., file options }; the combinations are checked with the graph (expand_resources)
    void resources(const YAML::Node& n, const std::string& what, BoxSpec& box) {
        for (const auto& [name, r] : entries(n, what + " resources", all_keys(n))) {
            const std::string rw = what + " resource '" + name + "'";
            ResourceSpec spec;
            bool has_type = false;
            std::optional<YAML::Node> max_retained;
            for (const auto& [k, x] : entries(r, rw, {"type", "policy", "max_retained_tiles", "store", "plugin", "create_if_missing",
                                                      "backup_on_open", "keep", "after_crash", "copy_on_open", "validate"})) {
                if (k == "plugin") {
                    if (auto s = scalar(x, rw + " plugin")) spec.plugin = *s;
                } else if (k == "store") {
                    if (auto s = scalar(x, rw + " store")) spec.store = *s;
                } else if (k == "create_if_missing") {
                    if (auto b = boolean(x, rw + " create_if_missing")) spec.create_if_missing = *b;
                } else if (k == "backup_on_open") {
                    if (auto b = boolean(x, rw + " backup_on_open")) spec.backup_on_open = *b;
                } else if (k == "copy_on_open") {
                    if (auto b = boolean(x, rw + " copy_on_open")) spec.copy_on_open = *b;
                } else if (k == "keep") {
                    if (auto i = integer(x, rw + " keep", 1)) spec.keep = static_cast<std::size_t>(*i);
                } else if (k == "after_crash") {
                    if (auto s = choice(x, rw + " after_crash", {"use_as_is", "restore_last_clean"}))
                        spec.after_crash = *s == "use_as_is" ? ResourceSpec::AfterCrash::use_as_is : ResourceSpec::AfterCrash::restore_last_clean;
                } else if (k == "validate") {
                    if (auto s = scalar(x, rw + " validate")) spec.validate = *s;
                } else if (k == "type") {
                    if (auto s = scalar(x, rw + " type")) {
                        spec.type = *s;
                        has_type = true;
                    }
                } else if (k == "policy") {
                    if (auto s = choice(x, rw + " policy", {"writer_pref", "versioned"})) spec.versioned = *s == "versioned";
                } else if (k == "max_retained_tiles") {
                    max_retained = x;
                    if (auto i = integer(x, rw + " max_retained_tiles", 1)) spec.max_retained_tiles = static_cast<std::uint64_t>(*i);
                }
            }
            if (!spec.plugin.empty()) {
                if (has_type) error(r, rw + ": a file resource (plugin:) has no type: it is a fw::File (§4.4)");
                spec.type = "fw/File";
                has_type = true;
            }
            if (!has_type && r.IsMap()) error(r, rw + " needs a type (or plugin: data://... for a file)");
            if (max_retained && !spec.versioned)
                error(*max_retained, rw + ": max_retained_tiles applies to policy: versioned (a writer_pref resource "
                                          "keeps no old versions)");
            box.resources[name] = spec;
            written_at("resource:" + name, r);
        }
    }

    // block.port; either end of a connection may also be a URI (§4.8: a plugin's output, or its write / serve port),
    // checked once the plugins are loaded; a source may be a resource name (§4.4), checked with the boxes
    bool port_ref(const YAML::Node& at, const std::string& ref, const std::string& what, bool source = false) {
        if (ref.find("://") != std::string::npos) return true;
        if (source && !ref.empty() && ref.find('.') == std::string::npos) return true;  // a resource
        const auto dot = ref.find('.');
        if (dot == std::string::npos || dot == 0 || dot + 1 == ref.size() || ref.find('.', dot + 1) != std::string::npos) {
            error(at, what + ": '" + ref + "' is not block.port");
            return false;
        }
        return true;
    }

    static std::string trim(std::string s) {
        const auto b = s.find_first_not_of(" \t");
        if (b == std::string::npos) return {};
        const auto e = s.find_last_not_of(" \t");
        return s.substr(b, e - b + 1);
    }

    void edges(const YAML::Node& n, GraphSpec& g) {
        if (!n.IsSequence()) {
            error(n, "edges is a list: '- a.out -> b.in', '- a.out -> [b.in, c.in]' or '- { from, to, qos }'");
            return;
        }
        for (const auto& e : n) {
            std::string from;
            std::vector<std::string> to;
            std::optional<QosOverride> qos;
            std::optional<QueueOverride> queue;
            std::optional<Link> link;
            if (e.IsScalar()) {
                const std::string s = e.Scalar();
                const auto arrow = s.find("->");
                if (arrow == std::string::npos) {
                    error(e, "edge '" + s + "' is written 'a.out -> b.in'");
                    continue;
                }
                from = trim(s.substr(0, arrow));
                std::string rhs = trim(s.substr(arrow + 2));
                if (!rhs.empty() && rhs.front() == '[') {
                    if (rhs.back() != ']') {
                        error(e, "edge '" + s + "': a list of targets is written [b.in, c.in]");
                        continue;
                    }
                    std::stringstream ss(rhs.substr(1, rhs.size() - 2));
                    for (std::string item; std::getline(ss, item, ',');) to.push_back(trim(item));
                } else {
                    to.push_back(rhs);
                }
            } else {
                bool has_from = false, has_to = false;
                for (const auto& [k, x] : entries(e, "an edge", {"from", "to", "qos", "queue", "link"})) {
                    if (k == "from") {
                        if (auto s = scalar(x, "edge from")) {
                            from = *s;
                            has_from = true;
                        }
                    } else if (k == "to") {
                        has_to = true;
                        if (x.IsSequence()) {
                            for (const auto& t : x)
                                if (auto s = scalar(t, "edge to")) to.push_back(*s);
                        } else if (auto s = scalar(x, "edge to")) {
                            to.push_back(*s);
                        }
                    } else if (k == "queue") {
                        queue = queue_value(x, "edge queue");
                    } else if (k == "link") {  // §4.3 同機快速連線
                        if (auto l = choice(x, "edge link", {"shm", "ros"})) link = *l == "shm" ? Link::shm : Link::ros;
                    } else {
                        QosOverride q;
                        for (const auto& [qk, qx] : entries(x, "edge qos", {"reliability", "depth"})) {
                            if (qk == "reliability") {
                                if (auto s = choice(qx, "edge qos reliability", {"reliable", "best_effort"}))
                                    q.reliability = *s == "reliable" ? Reliability::reliable : Reliability::best_effort;
                            } else if (auto d = integer(qx, "edge qos depth", 1)) {
                                q.depth = static_cast<std::size_t>(*d);
                            }
                        }
                        qos = q;
                    }
                }
                if (!has_from || !has_to) {
                    error(e, "an edge needs from and to");
                    continue;
                }
            }
            if (!port_ref(e, from, "edge", true)) continue;
            for (const auto& t : to) {
                if (!port_ref(e, t, "edge")) continue;
                g.connect(from, t, qos);
                written_at("edge:" + from + " -> " + t, e);
                if (queue && t.find("://") == std::string::npos)
                    error(e, "edge '" + from + " -> " + t + "': queue applies to a connection into a URI (a plugin's "
                             "write port); set a block's input queue in the block's queue:");
                else
                    g.edges.back().queue = queue;
                if (link && (from.find("://") != std::string::npos || t.find("://") != std::string::npos))
                    error(e, "edge '" + from + " -> " + t + "': link applies to connections between boxes, not to a "
                             "URI (§4.3)");
                else
                    g.edges.back().link = link;
            }
        }
    }

    void taps(const YAML::Node& n, GraphSpec& g) {
        if (!n.IsSequence()) {
            error(n, "taps is a list of { output, record, publish }, { resource, period, record, publish }, "
                     "{ trace, record, publish } or { key, record, publish }");
            return;
        }
        for (const auto& t : n) {
            TapSpec ts;
            bool has_output = false;
            int named = 0;  // output, resource, trace, key: exactly one
            for (const auto& [k, x] : entries(t, "a tap", {"output", "resource", "trace", "key", "period", "checkpoint", "record", "publish"})) {
                if (k == "output" || k == "resource" || k == "trace" || k == "key") ++named;
                if (k == "trace") {  // a behavior block's trace (§4.13)
                    if (auto s = scalar(x, "tap trace")) {
                        ts.trace = *s;
                        has_output = true;
                    }
                } else if (k == "key") {  // a behavior block's key: block/key (§4.13)
                    if (auto s = scalar(x, "tap key")) {
                        ts.key = *s;
                        has_output = true;
                    }
                } else if (k == "resource") {
                    if (auto s = scalar(x, "tap resource")) {
                        ts.resource = *s;
                        has_output = true;
                    }
                } else if (k == "period") {
                    if (auto d = duration(x, "tap period")) ts.period = *d;
                } else if (k == "checkpoint") {  // a trace tap's checkpoint period (§6 M9 C4)
                    if (auto d = duration(x, "tap checkpoint")) ts.checkpoint = *d;
                } else if (k == "output") {
                    if (auto s = scalar(x, "tap output"); s && port_ref(x, *s, "tap output")) {
                        ts.output = *s;
                        has_output = true;
                    }
                } else if (k == "record") {
                    if (auto b = boolean(x, "tap record")) ts.record = *b;
                } else if (auto b = boolean(x, "tap publish")) {
                    ts.publish = *b;
                }
            }
            if (!has_output) {
                if (t.IsMap()) error(t, "a tap needs an output (block.port), a resource, a trace (behavior block) or a key");
                continue;
            }
            if (named > 1) {
                error(t, "a tap names one of output, resource, trace and key");
                continue;
            }
            g.taps.push_back(ts);
        }
    }
};

}  // namespace

std::optional<Duration> parse_duration(const std::string& text) {
    std::size_t i = 0;
    while (i < text.size() && (std::isdigit(static_cast<unsigned char>(text[i])) || text[i] == '.')) ++i;
    if (i == 0 || i == text.size()) return std::nullopt;
    double v = 0;
    try {
        std::size_t used = 0;
        v = std::stod(text.substr(0, i), &used);
        if (used != i) return std::nullopt;
    } catch (const std::exception&) {
        return std::nullopt;
    }
    const std::string unit = text.substr(i);
    double scale = 0;
    if (unit == "ns") scale = 1;
    else if (unit == "us") scale = 1e3;
    else if (unit == "ms") scale = 1e6;
    else if (unit == "s") scale = 1e9;
    else if (unit == "m") scale = 60e9;
    else if (unit == "h") scale = 3600e9;
    else return std::nullopt;
    return Duration(static_cast<std::int64_t>(std::llround(v * scale)));
}

GraphFileResult parse_graph_text(const std::string& text, const std::string& path,
                                 const std::map<std::string, std::string>& unsaved_trees) {
    register_config_source();  // the graph's config:// connections (§4.8)
    register_robot_source();   // robot:// (plan isaac-sim D10)
    return Parser(path, unsaved_trees).run(text);
}

void GraphFile::locate(Diagnostic& d) const {
    if (!d.file.empty()) return;  // placed in a tree file (§4.13)
    auto at = [&](const std::string& item) {
        const auto it = positions.find(item);
        if (it == positions.end() || d.line) return;
        d.line = it->second.first;
        d.column = it->second.second;
    };
    for (const auto& [from, to] : d.where.edges) at("edge:" + from + " -> " + to);
    for (const auto& b : d.where.blocks) at("block:" + b);
    for (const auto& r : d.where.resources) at("resource:" + r);
    for (const auto& b : d.where.boxes) at("box:" + b);
}

GraphFileResult parse_graph_file(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        GraphFileResult r;
        r.errors.push_back(path + ": cannot read the graph file");
        r.diagnostics.push_back({Severity::error, r.errors.back(), {}});
        return r;
    }
    std::stringstream ss;
    ss << f.rdbuf();
    return parse_graph_text(ss.str(), path);
}

}  // namespace fw
