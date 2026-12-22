#include "fw/graph_file.hpp"
#include "fw/runtime_dir.hpp"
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

#include "fw/package_index.hpp"
#include "fw/robot_file.hpp"
#include "fw/sim_protocol.hpp"
#include "robots_root.hpp"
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
        gf.runtime_root = resolve_runtime_dir(root_);
        gf.spec.root = root_;  // URIs name files under it
        gf.spec.runtime_root = gf.runtime_root;
        gf.spec.file = fs::absolute(path_).lexically_normal().string();  // recordings carry it
        gf.spec.file_text = text;
        gf.spec.file_sha256 = gf.sha256;
        if (gf.project_root.empty()) {
            errors_.push_back(path_ +
                              ": no package.xml in this folder or above; a graph file lives in a "
                              "project's graphs/ folder");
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
                    if (*n != 1)
                        error(v, "version " + std::to_string(*n) + " is not supported; this fw reads version 1");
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
                edges(v, gf.spec, &edge_src_);
            } else if (k == "taps") {
                taps(v, gf.spec);
            } else if (k == "resources") {
                error(v, "resources are declared in their box (boxes: <box>: resources:)");
            } else if (k == "groups") {
                groups(v, gf.spec);
            } else if (k == "sim") {
                sim(v, gf.spec);
            } else if (k == "robots") {
                robots(v, gf.spec);
            }
        }
        expand_instance_ports(root, gf.spec);
        gf.sub_files = sub_files_;
        if (!gf.sub_files.empty()) {  // the launch file's graph is the graph and the sub-graphs it places
            std::string all = text;
            for (const auto& [file, sha] : gf.sub_files) all += "\n" + file + "\n" + sha;
            gf.sha256 = internal::sha256_hex(all);
        }
        for (auto& [n, inst] : instances_) gf.subgraphs.push_back(std::move(inst));
        gf.origins = std::move(origins_);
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
    std::string root_;                             // the project root, for data URIs
    std::map<std::string, TreeFileResult> trees_;  // tree files read, by path (relative to graphs/)
    const TreeTexts& unsaved_;
    std::map<std::string, YAML::Node> sim_at_;    // where each block's sim: is written
    std::map<std::string, YAML::Node> robot_at_;  // where each block's robot: is written

    // ---- sub-graphs ----
    // The sub-graph file being expanded: its names, and where its instance is written in the graph file
    struct SubCtx {
        std::string prefix;               // "left__", "nav__left__"
        std::vector<std::string> path;    // instance path, outermost first
        std::string ref, file, dir;       // as written, the file read, its folder
        std::string package;              // the installed package it came from (pkg://, or nested in one)
        UriScope scope;                   // where its URIs resolve: the instance, an installed package's share
        YAML::Node anchor;                // the outermost instance's entry in the graph file
        std::set<std::string> blocks;     // as written in the file
        std::set<std::string> instances;  // nested sub-graph instances, as written
        std::set<std::string> resources;  // private resources, as written
    };
    // Where an edge was written: errors about it are told in that file
    struct EdgeSrc {
        std::string path, file;
        YAML::Node at;
    };
    SubCtx* sub_ = nullptr;
    std::vector<std::string> sub_stack_;                          // files being expanded (cycles)
    std::vector<std::pair<std::string, std::string>> sub_files_;  // every file read and its sha256, in order
    std::map<std::string, SubgraphInstance> instances_;           // by flattened name
    struct ProbeTap {
        std::string ref;  // <instance>/<probe>
        bool record = false, publish = false;
        YAML::Node at;
    };
    std::vector<ProbeTap> probe_taps_;  // taps: { probe: ... }, expanded once the instances are read
    std::map<std::string, SubgraphOrigin> origins_;
    std::vector<EdgeSrc> edge_src_;           // one per gf.spec.edges entry
    std::map<std::string, EdgeSrc> pin_src_;  // a config pin's connection, by instance
    std::optional<PackageIndex> pkg_index_;

    // Positions are of the graph file: inside a sub-graph, its blocks are placed at their outermost instance
    void written_at(const std::string& item, const YAML::Node& n) {
        if (!sub_) return YamlReader::written_at(item, n);
        if (item.rfind("block:", 0) == 0 || item.rfind("resource:", 0) == 0) YamlReader::written_at(item, sub_->anchor);
    }
    // The stable code of the diagnostic just reported (fw explain <code>)
    void code(const char* c) {
        if (!diagnostics_.empty()) diagnostics_.back().where.rule = c;
    }
    // An error about something written in another file than the one being read (an edge, in the post-pass)
    void error_in(const EdgeSrc& src, const std::string& msg) {
        const std::string p = path_, f = file_;
        path_ = src.path;
        file_ = src.file;
        error(src.at, msg);
        path_ = p;
        file_ = f;
    }

    // A tree named relative to graphs/ inside an installed package's sub-graph is that package's: its graphs/trees/
    // are installed at share/<pkg>/trees/, pkg://<pkg>/<rel> (graphs/x.tree.yaml at pkg://<pkg>/x.tree.yaml)
    std::string package_tree(const std::string& path) const {
        if (!sub_ || sub_->package.empty() || path.rfind("pkg://", 0) == 0 || path.empty() || path.front() == '/' ||
            path.find("..") != std::string::npos)  // a bad name is reported as written
            return path;
        const std::string trees = "trees/";
        return "pkg://" + sub_->package + "/" + (path.rfind(trees, 0) == 0 ? path.substr(trees.size()) : path);
    }

    // A behavior block's tree: read once per file; its errors are the graph's, each in its own file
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
        if (!it->second.tree)
            note(at, "block '" + block + "': " + path + " has errors; they are reported in that file");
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
            for (const auto& [k, x] :
                 entries(v, what,
                         {"blocks", "workers", "priority", "stop_timeout", "eos_timeout", "connect_timeout",
                          "stats_window", "detection_min_samples", "tap_record", "tap_queue", "on_crash",
                          "restart_backoff", "max_restarts", "restart_window", "resources"})) {
                const std::string kw = what + " " + k;
                if (k == "blocks") blocks(x, name, g);
                else if (k == "workers") {
                    if (auto i = integer(x, kw, 1)) box.workers = static_cast<std::size_t>(*i);
                } else if (k == "priority") priority(x, what, box.priority);
                else if (k == "stop_timeout") {
                    if (auto d = duration(x, kw)) box.stop_timeout = *d;
                } else if (k == "eos_timeout") {
                    if (auto d = duration(x, kw)) box.eos_timeout = *d;
                } else if (k == "connect_timeout") {
                    if (auto d = duration(x, kw)) box.connect_timeout = *d;
                } else if (k == "stats_window") {
                    if (auto d = duration(x, kw)) box.stats_window = *d;
                } else if (k == "detection_min_samples") {
                    if (auto i = integer(x, kw, 1)) box.detection_min_samples = static_cast<std::size_t>(*i);
                } else if (k == "tap_record") {
                    if (auto b = boolean(x, kw)) box.tap_record = *b;
                } else if (k == "tap_queue") {
                    if (auto i = integer(x, kw, 1)) box.tap_queue = static_cast<std::size_t>(*i);
                } else if (k == "on_crash") {
                    if (auto s = choice(x, kw, {"report", "restart"})) box.restart_on_crash = *s == "restart";
                } else if (k == "restart_backoff") {
                    if (auto d = duration(x, kw)) box.restart_backoff = *d;
                } else if (k == "restart_window") {
                    if (auto d = duration(x, kw)) box.restart_window = *d;
                } else if (k == "max_restarts") {
                    if (auto i = integer(x, kw, 0)) box.max_restarts = static_cast<std::size_t>(*i);
                } else if (k == "resources") resources(x, what, box);
            }
        }
    }

    void priority(const YAML::Node& n, const std::string& what, BoxPriority& p) {
        const std::string pw = what + " priority";
        for (const auto& [k, x] : entries(n, pw, {"nice", "realtime", "cpus", "lock_memory"})) {
            if (k == "nice") {
                if (auto i = integer(x, pw + " nice", -20, 19)) p.nice = static_cast<int>(*i);
            } else if (k == "realtime") {
                if (auto i = integer(x, pw + " realtime", 1, 99)) p.realtime = static_cast<int>(*i);
            } else if (k == "lock_memory") {
                if (auto b = boolean(x, pw + " lock_memory")) p.lock_memory = *b;
            } else if (k == "cpus") {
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
        for (const auto& [name, v] :
             entries(n, sub_ ? std::string("the sub-graph's blocks") : "box '" + box + "' blocks", all_keys(n))) {
            const std::string what = "block '" + name + "'";
            const std::string full = sub_ ? sub_->prefix + name : name;
            if (!block_names_.insert(full).second) {
                error(v, what + (sub_ ? " is named " + full + " in the graph, which declares that name already"
                                      : " is declared twice; block names are unique in the whole graph"));
                continue;
            }
            if (sub_ && name.find(kSubgraphSeparator) != std::string::npos) {
                error(v, what + ": inside a sub-graph a name has no '__' (it joins an instance's name to its blocks')");
                continue;
            }
            if (v.IsMap() && v["subgraph"]) {
                instance(name, v, box, g);
                continue;
            }
            if (sub_)
                for (const char* k : {"hardware", "sim", "robot"})
                    if (v.IsMap() && v[k])
                        error(
                            v[k],
                            what + ": " + k +
                                " belongs to the parent graph: it writes hardware: and sim: on the "
                                "instance, through the sub-graph's ports (ports: sim:, an input fed by robot://<robot>/hardware)"),
                            code("subgraph_parent_key");
            if (sub_) origins_[full] = {sub_->path, sub_->ref, sub_->file, name};
            GraphSpec::Block b;
            b.name = full;
            written_at("block:" + full, v);
            b.box = box;
            const auto items = entries(v, what, {"algorithm",
                                                 "driver",
                                                 "device",
                                                 "ros",
                                                 "tree",
                                                 "transport",
                                                 "threads",
                                                 "queue",
                                                 "max_wait",
                                                 "topics",
                                                 "service",
                                                 "file",
                                                 "on_error",
                                                 "restart_backoff",
                                                 "max_restarts",
                                                 "restart_window",
                                                 "input_timeout",
                                                 "init",
                                                 "op",
                                                 "watchdog",
                                                 "actuate",
                                                 "period",
                                                 "sim",
                                                 "targets",
                                                 "hardware",
                                                 "robot"});
            int kinds = 0;
            for (const auto& [k, x] : items) {
                if (k == "algorithm" || k == "driver" || k == "device" || k == "ros" || k == "tree" ||
                    k == "transport") {
                    ++kinds;
                    if (sub_ && k == "ros") {  // its topic and service names are the graph's
                        error(x, what +
                                     ": a ROS boundary belongs to the parent graph: its topic and service names are "
                                     "the graph's, and every instance would use the same ones; expose the port "
                                     "(ports: inputs: / outputs:) and place the ros block in the graph that places "
                                     "the sub-graph"),
                            code("subgraph_parent_key");
                        continue;
                    }
                    if (k == "transport") {
                        error(x, "transport blocks (gRPC / WebSocket) are not implemented yet");
                        continue;
                    }
                    if (k == "tree") {  // a behavior block: its tree file, relative to graphs/
                        if (auto s = scalar(x, what + " tree")) {
                            b.kind = k;
                            b.type = package_tree(*s);
                            b.tree = tree(x, b.type, name);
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
                        b.on_error = *o == "report"    ? OnError::report
                                     : *o == "restart" ? OnError::restart
                                                       : OnError::stop_box;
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
                } else if (k == "watchdog") {  // an actuator's command ports; 0: none
                    for (const auto& [port, t] : entries(x, what + " watchdog", all_keys(x))) {
                        if (t.IsScalar() && t.Scalar() == "0") {
                            b.watchdog[port] = Duration::zero();
                        } else if (auto d = duration(t, what + " watchdog '" + port + "'")) {
                            b.watchdog[port] = *d;
                        }
                    }
                } else if (k == "actuate") {  // a device is opened during a replay or job
                    if (auto a = boolean(x, what + " actuate")) b.actuate = *a;
                } else if (k == "period") {  // how often a device outside a group reads
                    if (auto d = duration(x, what + " period")) b.period = *d;
                } else if (k == "sim") {  // port -> the world's resource (sim-protocol.md)
                    for (const auto& [port, r] : entries(x, what + " sim", all_keys(x)))
                        if (auto s = scalar(r, what + " sim '" + port + "'")) b.sim[port] = *s;
                    sim_at_[name] = x;
                } else if (k == "hardware") {  // its FW_HARDWARE fields under the robot's names
                    for (const auto& [field, entry] : entries(x, what + " hardware", all_keys(x)))
                        if (auto e = scalar(entry, what + " hardware '" + field + "'")) b.hardware[field] = *e;
                } else if (k == "robot") {
                    if (auto r = scalar(x, what + " robot")) b.robot = *r;
                    robot_at_[name] = x;
                } else if (k == "targets") {
                    if (!x.IsSequence()) {
                        error(x, what + " targets is a list of targets, e.g. [sim]");
                        continue;
                    }
                    for (const auto& t : x)
                        if (auto s = choice(t, what + " targets", {"real", "sim"})) {
                            const Target tg = *s == "sim" ? Target::sim : Target::real;
                            if (std::find(b.targets.begin(), b.targets.end(), tg) == b.targets.end())
                                b.targets.push_back(tg);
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
                error(v, what +
                             " names its kind once: algorithm: <type>, driver: <type>, device: <type>, ros: <type> or "
                             "tree: <file>" +
                             std::string(kinds == 0 ? " (a block only in the simulated world has "
                                                      "targets: [sim] and its sim: bindings instead)"
                                                    : ""));
                continue;
            }
            if (b.kind == "tree" && v["queue"])
                error(v["queue"],
                      what + ": a behavior block's input queues are set in its tree file (inputs: <name>: queue:)");
            for (const auto& [k, x] : items) {
                if (k == "file") {  // an mcap driver's data
                    if (b.kind != "driver") {
                        error(x, what + ": file is the data of an mcap driver (driver: <type>)");
                        continue;
                    }
                    if (x.IsSequence()) {
                        for (const auto& f : x)
                            if (auto u = scalar(f, what + " file"))
                                b.files.push_back(uri_path(f, *u, "bags://", "bags"));
                    } else if (auto u = scalar(x, what + " file")) {
                        b.files.push_back(uri_path(x, *u, "bags://", "bags"));
                    }
                    continue;
                }
                if (k != "topics" && k != "service") continue;
                if (k == "topics" && b.kind == "driver") {  // an mcap driver: port -> topic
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

    // ---- sub-graphs ----
    // A block entry { subgraph: <file> }: the file's blocks, resources, groups and edges join box, named
    // <instance>__<name>; its ports are kept for expand_instance_ports
    void instance(const std::string& name, const YAML::Node& v, const std::string& box, GraphSpec& g) {
        const std::string what = "sub-graph instance '" + name + "'";
        const std::string full = sub_ ? sub_->prefix + name : name;
        if (!sub_) YamlReader::written_at("block:" + full, v);
        std::string ref;
        std::map<std::string, std::string> hardware, sim;
        YAML::Node sim_at;
        for (const auto& [k, x] : entries(v, what, {"subgraph", "hardware", "sim"})) {
            if (k == "subgraph") {
                if (auto s = scalar(x, what + " subgraph")) ref = *s;
            } else if (sub_) {  // a world's resource or a robot's entry is the parent graph's to name
                error(x, what + ": " + k +
                             " belongs to the parent graph; the sub-graph passes it on through its ports "
                             "(ports: sim:, or an input fed by robot://<robot>/hardware)");
                code("subgraph_parent_key");
            } else {
                for (const auto& [name, e] : entries(x, what + " " + k, all_keys(x)))
                    if (auto t = scalar(e, what + " " + k + " '" + name + "'"))
                        (k == "sim" ? sim : hardware)[name] = *t;
                if (k == "sim") sim_at = x;
            }
        }
        if (ref.empty()) return;
        const YAML::Node at = v["subgraph"];
        if (const auto problem = subgraph_path_problem(ref); !problem.empty()) {
            error(at, what + ": " + problem);
            code("subgraph_path");
            return;
        }
        const std::string graphs_dir = root_.empty() ? std::string() : (fs::path(root_) / "graphs").string();
        std::string why;
        const auto file = resolve_subgraph_path(ref, graphs_dir, sub_ ? sub_->dir : std::string(), pkg_index_, why);
        if (!file) {
            error(at, what + ": " + why);
            code("subgraph_path");
            return;
        }
        if (std::find(sub_stack_.begin(), sub_stack_.end(), *file) != sub_stack_.end()) {
            std::string chain;
            for (const auto& f : sub_stack_) chain += f + " -> ";
            error(at, what + ": the sub-graph places itself (" + chain + *file + ")");
            code("subgraph_cycle");
            return;
        }
        // Messages name a project's sub-graph as graphs/<rel> (Diagnostic::file: <rel>, as a tree file's), another
        // by its path
        std::string rel;
        if (!graphs_dir.empty()) {
            const auto r = fs::path(*file).lexically_relative(fs::path(graphs_dir).lexically_normal());
            if (!r.empty() && r.string().rfind("..", 0) != 0) rel = r.generic_string();
        }
        std::string text;
        if (auto it = unsaved_.find(rel); !rel.empty() && it != unsaved_.end()) {
            text = it->second;
        } else {
            std::ifstream f(*file, std::ios::binary);
            if (!f) {
                error(at, what + ": cannot read " + *file);
                return;
            }
            std::stringstream ss;
            ss << f.rdbuf();
            text = ss.str();
        }
        SubgraphInstance inst;
        inst.name = full;
        inst.instance_path = sub_ ? sub_->path : std::vector<std::string>{};
        inst.instance_path.push_back(name);
        inst.box = box;
        inst.subgraph = ref;
        inst.subgraph_file = *file;
        inst.sha256 = internal::sha256_hex(text);
        sub_files_.emplace_back(*file, inst.sha256);

        SubCtx ctx;
        ctx.prefix = full + kSubgraphSeparator;
        ctx.path = inst.instance_path;
        ctx.ref = ref;
        ctx.file = *file;
        ctx.dir = fs::path(*file).parent_path().string();
        if (ref.rfind("pkg://", 0) == 0) ctx.package = ref.substr(6, ref.find('/', 6) - 6);
        else if (sub_) ctx.package = sub_->package;
        for (const auto& p : ctx.path) ctx.scope.instance += (ctx.scope.instance.empty() ? "" : "/") + p;
        if (ref.rfind("pkg://", 0) == 0) {  // another package's sub-graph reads that package's files
            if (ctx.package != package_name_from_root(root_)) {
                // share/<package>/subgraphs/<rel>: the package's share folder
                const std::string share = "/share/" + ctx.package;
                const auto at_share = file->rfind(share + "/subgraphs/");
                if (at_share != std::string::npos) ctx.scope.package_root = file->substr(0, at_share + share.size());
            }
        } else if (sub_) {
            ctx.scope.package_root = sub_->scope.package_root;
        }
        ctx.anchor = sub_ ? sub_->anchor : v;
        const std::string saved_path = path_, saved_file = file_;
        SubCtx* const saved = sub_;
        path_ = rel.empty() ? *file : "graphs/" + rel;
        file_ = rel.empty() ? *file : rel;
        sub_ = &ctx;
        sub_stack_.push_back(*file);
        const std::size_t errors_before = errors_.size();
        expand(text, inst, g);
        sub_stack_.pop_back();
        sub_ = saved;
        path_ = saved_path;
        file_ = saved_file;
        if (errors_.size() > errors_before) note(at, what + ": " + ref + " has errors; they are reported in that file");
        inst.hardware = std::move(hardware);
        for (const auto& [port, res] : sim) {  // the world's resource onto the inner device / driver port
            std::string bind = inst.sim.count(port) ? inst.sim.at(port) : std::string();
            for (int depth = 0; !bind.empty() && depth < 64; ++depth) {  // through nested instances' ports: sim:
                const auto dot = bind.find('.');
                const auto n = instances_.find(bind.substr(0, dot));
                if (n == instances_.end()) break;
                const auto b2 = n->second.sim.find(bind.substr(dot + 1));
                bind = b2 == n->second.sim.end() ? std::string() : b2->second;
            }
            GraphSpec::Block* blk = nullptr;
            if (!bind.empty())
                for (auto& b : g.blocks)
                    if (b.name == bind.substr(0, bind.find('.'))) blk = &b;
            if (!blk) {
                std::string list;
                for (const auto& [n, b] : inst.sim) list += (list.empty() ? "" : ", ") + n;
                error(sim_at[port] ? sim_at[port] : sim_at, what + " sim '" + port + "': " + ref +
                                                                " has no ports: sim: '" + port + "' (it has " +
                                                                (list.empty() ? std::string("none") : list) + ")");
                code("subgraph_port");
                continue;
            }
            blk->sim[bind.substr(bind.find('.') + 1)] = res;
            sim_at_[blk->name] = sim_at;
            inst.sim_bindings[port] = res;
        }
        instances_[full] = std::move(inst);
    }

    // The sub-graph file's content, read with sub_ set: forbidden keys, then blocks, resources, groups, ports, edges
    void expand(const std::string& text, SubgraphInstance& inst, GraphSpec& g) {
        YAML::Node root;
        try {
            root = YAML::Load(text);
        } catch (const YAML::ParserException& e) {
            error_at(e.mark, e.msg);
            return;
        }
        if (!root.IsMap()) {
            error(root,
                  "a sub-graph file is a YAML mapping (version, description, blocks, resources, groups, edges, ports)");
            return;
        }
        static const std::vector<std::string> parents = {"boxes", "robots",       "sim",        "mode",
                                                         "cores", "use_sim_time", "ros_distro", "taps"};
        std::vector<std::string> known = {"version", "description", "blocks", "resources",
                                          "groups",  "edges",       "ports",  "probes"};
        known.insert(known.end(), parents.begin(), parents.end());
        std::map<std::string, YAML::Node> at;
        for (const auto& [k, x] : entries(root, "the sub-graph", known)) {
            if (std::find(parents.begin(), parents.end(), k) != parents.end()) {
                error(x, k == "boxes" ? "a sub-graph runs in the box of its instance: it has blocks:, not boxes:"
                         : k == "robots" || k == "sim"
                             ? k + " belongs to the parent graph: a sub-graph drives no robot of its own"
                             : k + " belongs to the parent graph, not to a sub-graph");
                code("subgraph_parent_key");
                continue;
            }
            at[k] = x;
        }
        if (!at.count("version")) {
            error(root, "version is required (version: 1)");
        } else if (auto n = integer(at["version"], "version"); n && *n != 1) {
            error(at["version"],
                  "version " + std::to_string(*n) + " is not supported; this fw reads sub-graph version 1");
        }
        if (at.count("description"))
            if (auto d = scalar(at["description"], "description")) inst.description = *d;
        if (!at.count("blocks") || !at["blocks"].IsMap() || at["blocks"].size() == 0) {
            error(at.count("blocks") ? at["blocks"] : root,
                  "a sub-graph declares its blocks (blocks: <name>: { algorithm: <type> })");
            return;
        }
        for (const auto& kv : at["blocks"]) {
            const auto& v = kv.second;
            (v.IsMap() && v["subgraph"] ? sub_->instances : sub_->blocks).insert(kv.first.Scalar());
        }
        blocks(at["blocks"], inst.box, g);
        if (at.count("resources")) {
            BoxSpec tmp;
            resources(at["resources"], "the sub-graph", tmp);
            BoxSpec& box = g.box(inst.box);
            for (auto& [name, spec] : tmp.resources) {
                const std::string full = sub_->prefix + name;
                sub_->resources.insert(name);
                if (box.resources.count(full)) {
                    error(at["resources"][name], "resource '" + name + "' is named " + full + " in box '" + inst.box +
                                                     "', which declares that name already");
                    continue;
                }
                spec.scope = sub_->scope;
                box.resources[full] = std::move(spec);
                origins_[full] = {sub_->path, sub_->ref, sub_->file, name};
                YamlReader::written_at("resource:" + full, sub_->anchor);
            }
        }
        if (at.count("groups")) {
            GraphSpec tmp;
            groups(at["groups"], tmp);
            for (auto& gr : tmp.groups) {
                const YAML::Node gat = at["groups"][gr.name];
                for (auto& b : gr.blocks) {
                    if (sub_->instances.count(b))
                        error(gat, "group '" + gr.name + "' names the sub-graph instance '" + b +
                                       "': its blocks are in "
                                       "that sub-graph's own groups"),
                            code("subgraph_group");
                    else if (!sub_->blocks.count(b))
                        error(gat, "group '" + gr.name + "' names '" + b + "', which is not a block of this sub-graph");
                    b = sub_->prefix + b;
                }
                origins_[sub_->prefix + gr.name] = {sub_->path, sub_->ref, sub_->file, gr.name};
                gr.name = sub_->prefix + gr.name;
                g.groups.push_back(std::move(gr));
            }
        }
        if (at.count("ports")) ports(at["ports"], inst);
        if (at.count("probes")) probes(at["probes"], inst);
        if (at.count("edges")) {
            GraphSpec tmp;
            std::vector<EdgeSrc> srcs;
            edges(at["edges"], tmp, &srcs);
            for (std::size_t i = 0; i < tmp.edges.size(); ++i) {
                auto e = tmp.edges[i];
                const EdgeSrc& src = srcs[i];
                if (e.from.rfind("robot://", 0) == 0 || e.to.rfind("robot://", 0) == 0) {
                    error(src.at,
                          "edge '" + e.from + " -> " + e.to +
                              "': robot:// belongs to the parent graph: a "
                              "sub-graph drives no robot of its own; take the hardware in through an input (ports: "
                              "inputs: hw: { to: <block>.<port> }) and connect robot://<robot>/hardware -> "
                              "<instance>.hw in the parent"),
                        code("subgraph_parent_key");
                    continue;
                }
                const auto from = inner_ref(e.from, true), to = inner_ref(e.to, false);
                if (!from.second.empty() || !to.second.empty()) {
                    error(src.at,
                          "edge '" + e.from + " -> " + e.to + "': " + (from.second.empty() ? to.second : from.second));
                    continue;
                }
                e.from = from.first;
                e.to = to.first;
                e.scope = sub_->scope;
                YamlReader::written_at("edge:" + e.from + " -> " + e.to, sub_->anchor);
                g.edges.push_back(std::move(e));
                edge_src_.push_back(src);
            }
        }
    }

    // An end of an edge inside the sub-graph, in flattened names; second: what is wrong with it
    std::pair<std::string, std::string> inner_ref(const std::string& ref, bool source) const {
        if (ref.find("://") != std::string::npos) return {ref, {}};  // the parent project's URI (config://, ...)
        const auto dot = ref.find('.');
        if (dot == std::string::npos) {
            if (source && sub_->resources.count(ref)) return {sub_->prefix + ref, {}};
            return {ref, "'" + ref +
                             "' is not a resource of this sub-graph (one of the parent's box comes in through "
                             "ports: resources:)"};
        }
        const std::string b = ref.substr(0, dot);
        if (sub_->blocks.count(b) || sub_->instances.count(b)) return {sub_->prefix + ref, {}};
        return {ref, "'" + b + "' is not a block of this sub-graph"};
    }

    // ports: inputs / outputs / resources: name -> { to: block.port | [..] } or { from: block.port }
    // probes: { <name>: [block.port, block, ...] }: sets of taps a parent turns on by name ({ probe: <instance>/<name>
    // }); an entry with a dot is an output, one without a behavior block's trace. Each names a block of this sub-graph.
    void probes(const YAML::Node& n, SubgraphInstance& inst) {
        for (const auto& [name, list] : entries(n, "probes", all_keys(n))) {
            const std::string pw = "probes '" + name + "'";
            if (name.find('/') != std::string::npos || name.find('.') != std::string::npos) {
                error(list, pw + ": a probe's name has no '/' or '.'");
                code("subgraph_probe");
                continue;
            }
            if (!list.IsSequence()) {
                error(list, pw + " is a list of outputs (block.port) and behavior blocks' traces (block)");
                code("subgraph_probe");
                continue;
            }
            auto& out = inst.probes[name];
            for (const auto& e : list) {
                const auto s = scalar(e, pw);
                if (!s) continue;
                const std::string block = s->substr(0, s->find('.'));
                if (!sub_->blocks.count(block)) {
                    error(e, pw + ": '" + block + "' is not a block of this sub-graph");
                    code("subgraph_probe");
                    continue;
                }
                out.push_back(sub_->prefix + *s);
            }
        }
    }

    void ports(const YAML::Node& n, SubgraphInstance& inst) {
        auto inner = [&](const YAML::Node& x, const std::string& what) -> std::optional<std::string> {
            auto s = scalar(x, what);
            if (!s) return std::nullopt;
            const auto dot = s->find('.');
            if (dot == std::string::npos || dot == 0 || dot + 1 == s->size() ||
                s->find('.', dot + 1) != std::string::npos) {
                error(x, what + ": '" + *s + "' is not block.port");
                return std::nullopt;
            }
            const std::string b = s->substr(0, dot);
            if (!sub_->blocks.count(b) && !sub_->instances.count(b)) {
                error(x, what + ": '" + b + "' is not a block of this sub-graph");
                return std::nullopt;
            }
            return sub_->prefix + *s;
        };
        std::set<std::string> names;
        for (const auto& [k, x] : entries(n, "ports", {"inputs", "outputs", "resources", "calls", "serves", "sim"})) {
            if (x.IsNull()) continue;
            for (const auto& [port, p] : entries(x, "ports " + k, all_keys(x))) {
                const std::string pw = "ports " + k + " '" + port + "'";
                if (!names.insert(port).second) {
                    error(p,
                          pw + ": a port name is used once across inputs, outputs, resources, calls, serves and sim");
                    continue;
                }
                if (port.find('.') != std::string::npos || port.find(kSubgraphSeparator) != std::string::npos) {
                    error(p, pw + ": a port's name has no '.' or '__'");
                    continue;
                }
                if (port == kSubgraphConfigPin) {
                    error(p, pw + ": 'config' is every instance's own input for its config overrides file (connect "
                                  "config://<file> -> <instance>.config); name this port otherwise");
                    code("subgraph_port");
                    continue;
                }
                // One inner port: outputs, calls (from), serves (to), sim (bind); inputs, resources: one or more (to)
                const std::string key = k == "outputs" || k == "calls" ? "from" : k == "sim" ? "bind" : "to";
                const bool single = k != "inputs" && k != "resources";
                for (const auto& [pk, px] : entries(p, pw, {key})) {
                    if (single) {
                        if (auto r = inner(px, pw + " " + key))
                            (k == "outputs"  ? inst.outputs
                             : k == "calls"  ? inst.calls
                             : k == "serves" ? inst.serves
                                             : inst.sim)[port] = *r;
                        continue;
                    }
                    auto& list = k == "inputs" ? inst.inputs[port] : inst.resources[port];
                    if (px.IsSequence()) {
                        for (const auto& t : px)
                            if (auto r = inner(t, pw + " to")) list.push_back(*r);
                    } else if (auto r = inner(px, pw + " to")) {
                        list.push_back(*r);
                    }
                    if (list.empty() && px.IsSequence()) error(px, pw + " to names at least one inner port");
                }
                if (p.IsMap() && !p[key]) error(p, pw + " needs " + key + ": block.port");
            }
        }
    }

    // An instance's overrides file: it exists and reads; its top-level keys are files the instance reads; and
    // its URI feeds nothing else (it is no parameter structure of its own)
    void check_overrides(const SubgraphInstance& inst, const GraphSpec& g) {
        const EdgeSrc& src = pin_src_.at(inst.name);
        const std::string what = "sub-graph instance '" + inst.name + "' config overrides " + inst.config;
        for (const auto& e : g.edges)
            if (e.scope.instance.empty() && (e.from == inst.config || e.from.rfind(inst.config + ":", 0) == 0)) {
                error_in(src, what +
                                  ": a config overrides file feeds only config pins; it is no parameter structure "
                                  "(it also feeds " +
                                  e.to + ")");
                code("subgraph_config");
                return;
            }
        std::string rel = inst.config.substr(9), frag;
        if (const auto h = rel.find('#'); h != std::string::npos) frag = rel.substr(h + 1), rel.resize(h);
        if (g.root.empty()) return;
        const std::string path = resolve_uri_path(g.root, g.runtime_root, "config", rel, false);
        ParamNode doc;
        try {
            doc = load_param_file(path);
        } catch (const std::exception& x) {
            error_in(src, what + ": " + x.what());
            code("subgraph_config");
            return;
        }
        std::string why;
        const ParamNode* part = param_pointer(doc, frag, why);
        if (!part) {
            error_in(src, what + ": " + path + ": #" + frag + ": " + why);
            code("subgraph_config");
            return;
        }
        if (part->kind == ParamNode::Kind::null) return;  // nothing overridden yet
        std::string known;
        for (const auto& f : inst.config_files) known += (known.empty() ? "" : ", ") + f.key;
        if (part->kind != ParamNode::Kind::map) {
            error_in(src, what + ": " + path + ":" + std::to_string(part->line) +
                              ": the overrides are a mapping of the config "
                              "files the instance reads (" +
                              (known.empty() ? "it reads none" : known) + ")");
            code("subgraph_config");
            return;
        }
        for (const auto& k : part->keys)
            if (std::none_of(inst.config_files.begin(), inst.config_files.end(),
                             [&](const auto& f) { return f.key == k.name; })) {
                error_in(src, what + ": " + path + ":" + std::to_string(k.line) + ":" + std::to_string(k.column) +
                                  ": '" + k.name + "' is not a config file that " + inst.subgraph + " reads (" +
                                  (known.empty() ? "it reads none" : "it reads " + known) + ")");
                code("subgraph_config");
            }
    }

    // config://<file> -> <instance>.config: the instance's overrides file. Only config://, and only where the
    // outermost instance is placed: a nested instance's files are keys of the outermost one's (d/drive.yaml)
    void config_pin(const GraphSpec::Edge& e, const EdgeSrc& src) {
        const std::string what = "edge '" + e.from + " -> " + e.to + "'";
        auto& inst = instances_.at(e.to.substr(0, e.to.find('.')));
        if (inst.instance_path.size() != 1) {
            error_in(src,
                     what +
                         ": the config pin is connected where the outermost instance is placed; a nested instance's "
                         "config files are keys of that instance's overrides file (<instance>/<file>.yaml:)");
            code("subgraph_port");
        } else if (e.from.rfind("config://", 0) != 0) {
            error_in(src,
                     what + ": an instance's config pin takes a config overrides file: config://<file>.yaml[#/part]");
            code("subgraph_port");
        } else if (e.from.find(':', 9) != std::string::npos) {
            error_in(src, what + ": a config overrides file has no port (config://<file>.yaml[#/part])");
            code("subgraph_port");
        } else if (!inst.config.empty()) {
            error_in(src, what + ": '" + inst.name + ".config' is connected already (to " + inst.config +
                              "); an instance takes one "
                              "overrides file");
            code("subgraph_port");
        } else {
            inst.config = e.from;
            pin_src_[inst.name] = src;
        }
    }

    // An end of an edge that may be an instance's port, as the inner ports it stands for (several for an input
    // or resource port); the error says what is wrong. Nested instances resolve in turn.
    std::vector<std::string> instance_port(const std::string& ref, bool source, std::string& err, int depth = 0) const {
        if (ref.find("://") != std::string::npos) return {ref};
        const auto dot = ref.find('.');
        if (dot == std::string::npos) return {ref};  // a resource
        const auto it = instances_.find(ref.substr(0, dot));
        if (it == instances_.end() || depth > 64) return {ref};
        const auto& inst = it->second;
        const std::string port = ref.substr(dot + 1);
        auto list = [](const auto& m) {
            std::string s;
            for (const auto& [k, v] : m) s += (s.empty() ? "" : ", ") + k;
            return s.empty() ? std::string("none") : s;
        };
        if (source) {
            if (auto o = inst.outputs.find(port); o != inst.outputs.end())
                return instance_port(o->second, true, err, depth + 1);
            if (auto c = inst.calls.find(port); c != inst.calls.end())
                return instance_port(c->second, true, err, depth + 1);
            err = inst.inputs.count(port) || inst.resources.count(port) || inst.serves.count(port)
                      ? "'" + ref + "' is an input of the sub-graph instance '" + inst.name +
                            "'; connect from one of its outputs (" + list(inst.outputs) + ")"
                      : "the sub-graph instance '" + inst.name + "' (" + inst.subgraph + ") has no output '" + port +
                            "' (its outputs: " + list(inst.outputs) +
                            (inst.calls.empty() ? "" : "; calls: " + list(inst.calls)) + ")";
            return {};
        }
        const std::vector<std::string>* to = nullptr;
        std::vector<std::string> served;
        if (auto i = inst.inputs.find(port); i != inst.inputs.end()) to = &i->second;
        if (auto r = inst.resources.find(port); r != inst.resources.end()) to = &r->second;
        if (auto v = inst.serves.find(port); v != inst.serves.end()) to = &(served = {v->second});
        if (!to) {
            err = inst.outputs.count(port) || inst.calls.count(port)
                      ? "'" + ref + "' is an output of the sub-graph instance '" + inst.name +
                            "'; connect into one of its inputs (" + list(inst.inputs) + ")"
                      : "the sub-graph instance '" + inst.name + "' (" + inst.subgraph + ") has no input '" + port +
                            "' (its inputs: " + list(inst.inputs) +
                            (inst.resources.empty() ? "" : "; resources: " + list(inst.resources)) +
                            (inst.serves.empty() ? "" : "; serves: " + list(inst.serves)) + ")";
            return {};
        }
        std::vector<std::string> out;
        for (const auto& t : *to) {
            auto r = instance_port(t, false, err, depth + 1);
            if (!err.empty()) return {};
            out.insert(out.end(), r.begin(), r.end());
        }
        return out;
    }

    // After the whole graph is read: connections to an instance's ports become connections to its inner ports, taps
    // of its outputs tap the inner output, and a group of the graph cannot name an instance. Nothing changes in a
    // graph without sub-graphs.
    void expand_instance_ports(const YAML::Node& root, GraphSpec& g) {
        if (instances_.empty()) return;
        std::vector<GraphSpec::Edge> out;
        for (std::size_t i = 0; i < g.edges.size(); ++i) {
            const auto& e = g.edges[i];
            const EdgeSrc src = i < edge_src_.size() ? edge_src_[i] : EdgeSrc{path_, file_, root};
            if (const auto dot = e.to.find('.'); dot != std::string::npos && e.to.find("://") == std::string::npos &&
                                                 instances_.count(e.to.substr(0, dot)) &&
                                                 e.to.substr(dot + 1) == kSubgraphConfigPin) {
                config_pin(e, src);
                continue;
            }
            std::string err;
            const auto from = instance_port(e.from, true, err);
            const auto to = err.empty() ? instance_port(e.to, false, err) : std::vector<std::string>{};
            if (!err.empty()) {
                error_in(src, "edge '" + e.from + " -> " + e.to + "': " + err);
                code("subgraph_port");
                continue;
            }
            const bool resource_port = [&] {
                const auto dot = e.to.find('.');
                if (dot == std::string::npos) return false;
                auto it = instances_.find(e.to.substr(0, dot));
                return it != instances_.end() && it->second.resources.count(e.to.substr(dot + 1)) > 0;
            }();
            if (resource_port && e.from.find('.') != std::string::npos) {
                error_in(src, "edge '" + e.from + " -> " + e.to + "': '" + e.to +
                                  "' takes a resource of the box: connect a "
                                  "resource's name (map -> " +
                                  e.to + ")");
                code("subgraph_port");
                continue;
            }
            const auto pos = positions_.find("edge:" + e.from + " -> " + e.to);
            for (const auto& t : to) {
                auto ne = e;
                ne.from = from.front();
                ne.to = t;
                if (pos != positions_.end()) positions_.emplace("edge:" + ne.from + " -> " + ne.to, pos->second);
                out.push_back(std::move(ne));
            }
        }
        g.edges = std::move(out);
        edge_src_.clear();
        // A config pin's overrides reach every config:// inside its instance, nested ones too
        for (const auto& [n, inst] : instances_) {
            if (inst.config.empty()) continue;
            std::string path;
            for (const auto& p : inst.instance_path) path += (path.empty() ? "" : "/") + p;
            for (auto& e : g.edges)
                if (e.scope.instance == path || e.scope.instance.rfind(path + "/", 0) == 0)
                    e.scope.overrides = inst.config;
        }
        // The config files each top-level instance reads: the keys its overrides file may have
        for (auto& [n, inst] : instances_) {
            if (inst.instance_path.size() != 1) continue;
            std::map<std::string, SubgraphInstance::ConfigFile> files;
            for (const auto& e : g.edges)
                for (const std::string* end : {&e.from, &e.to}) {
                    if (end->rfind("config://", 0) != 0) continue;
                    if (e.scope.instance != n && e.scope.instance.rfind(n + "/", 0) != 0) continue;
                    std::string file = end->substr(9);
                    file = file.substr(0, file.find_first_of("#:"));
                    const std::string nested = e.scope.instance.size() > n.size()
                                                   ? e.scope.instance.substr(n.size() + 1) + "/"
                                                   : "";
                    files[nested + file] = {nested + file, file, e.scope.package_root};
                }
            inst.config_files.clear();
            for (auto& [k, f] : files) inst.config_files.push_back(std::move(f));
            if (!inst.config.empty()) check_overrides(inst, g);
        }
        // An instance's hardware: onto each inner block that robot://<robot>/hardware reaches through it
        for (const auto& e : g.edges) {
            if (e.from.rfind("robot://", 0) != 0) continue;
            const std::string to = e.to.substr(0, e.to.find('.'));
            const auto o = origins_.find(to);
            if (o == origins_.end() || o->second.instance_path.empty()) continue;
            const auto inst = instances_.find(o->second.instance_path.front());
            if (inst == instances_.end() || inst->second.hardware.empty()) continue;
            for (auto& b : g.blocks)
                if (b.name == to)
                    for (const auto& [field, entry] : inst->second.hardware) b.hardware.emplace(field, entry);
        }
        for (const auto& [n, inst] : instances_) {  // a hardware: that reaches no block is a mistake
            if (inst.hardware.empty() || inst.instance_path.size() != 1) continue;
            bool used = false;
            for (const auto& e : g.edges)
                if (e.from.rfind("robot://", 0) == 0 && e.to.rfind(n + kSubgraphSeparator, 0) == 0) used = true;
            if (!used) {
                error(root, "sub-graph instance '" + n +
                                "' has hardware:, and no robot://<robot>/hardware connection reaches "
                                "its blocks (connect it to the input of its ports that takes the hardware)");
                code("subgraph_port");
            }
        }
        // A tap of an inner block's output or trace: <instance>/<block>.<port>, <instance>/<block>
        auto inner_block = [&](std::string& ref) {
            if (ref.find('/') == std::string::npos) return true;
            const auto dot = ref.find('.');
            std::string b = ref.substr(0, dot);
            for (std::size_t i; (i = b.find('/')) != std::string::npos;) b.replace(i, 1, kSubgraphSeparator);
            if (!origins_.count(b)) return false;
            ref = b + (dot == std::string::npos ? std::string() : ref.substr(dot));
            return true;
        };
        // A key of an inner behavior block: <instance>/<block>/<key> -> <instance>__<block>/<key>
        auto inner_key = [&](std::string& ref) {
            const auto first = ref.find('/');
            if (first == std::string::npos || !instances_.count(ref.substr(0, first)) ||
                origins_.count(ref.substr(0, first)))
                return true;
            std::string b = ref.substr(0, first);
            for (std::size_t at = first; at != std::string::npos;) {
                const auto next = ref.find('/', at + 1);
                if (next == std::string::npos) return false;
                b += kSubgraphSeparator + ref.substr(at + 1, next - at - 1);
                if (origins_.count(b)) {
                    ref = b + ref.substr(next);
                    return true;
                }
                at = next;
            }
            return false;
        };
        for (auto& t : g.taps) {
            if (!t.key.empty() && !inner_key(t.key)) {
                error(root["taps"] ? root["taps"] : root,
                      "tap key '" + t.key +
                          "': no such behavior block inside a sub-graph instance (<instance>/<block>/<key>)");
                code("subgraph_port");
                continue;
            }
            if ((!t.output.empty() && !inner_block(t.output)) || (!t.trace.empty() && !inner_block(t.trace))) {
                error(root["taps"] ? root["taps"] : root,
                      "tap '" + (t.output.empty() ? t.trace : t.output) +
                          "': no such block inside a sub-graph instance (<instance>/<block>.<port>)");
                code("subgraph_port");
                continue;
            }
            if (t.output.empty()) continue;
            std::string err;
            const auto r = instance_port(t.output, true, err);
            if (!err.empty()) error(root["taps"] ? root["taps"] : root, "tap output: " + err), code("subgraph_port");
            else if (!r.empty()) t.output = r.front();
        }
        // A probe: the taps it names, each with the probe's switches; a tap of the same output or trace (by now in
        // flattened names) takes both
        for (const auto& p : probe_taps_) {
            const auto slash = p.ref.rfind('/');
            std::string inst_name = slash == std::string::npos ? std::string() : p.ref.substr(0, slash);
            for (std::size_t i; (i = inst_name.find('/')) != std::string::npos;)
                inst_name.replace(i, 1, kSubgraphSeparator);
            const auto it = instances_.find(inst_name);
            if (slash == std::string::npos || it == instances_.end()) {
                error(p.at, "tap probe '" + p.ref + "': a probe is named <instance>/<probe>, and '" +
                                (slash == std::string::npos ? p.ref : p.ref.substr(0, slash)) +
                                "' is no sub-graph instance");
                code("subgraph_probe");
                continue;
            }
            const auto probe = it->second.probes.find(p.ref.substr(slash + 1));
            if (probe == it->second.probes.end()) {
                std::string names;
                for (const auto& [k, v] : it->second.probes) names += (names.empty() ? "" : ", ") + k;
                error(p.at, "tap probe '" + p.ref + "': " + it->second.subgraph + " has no probe '" +
                                p.ref.substr(slash + 1) + "' (its probes: " + (names.empty() ? "none" : names) + ")");
                code("subgraph_probe");
                continue;
            }
            for (const auto& e : probe->second) {
                const bool output = e.find('.') != std::string::npos;
                auto same = std::find_if(g.taps.begin(), g.taps.end(),
                                         [&](const TapSpec& t) { return output ? t.output == e : t.trace == e; });
                if (same == g.taps.end()) {
                    TapSpec ts;
                    (output ? ts.output : ts.trace) = e;
                    g.taps.push_back(ts);
                    same = std::prev(g.taps.end());
                }
                same->record = same->record || p.record;
                same->publish = same->publish || p.publish;
            }
        }
        for (const auto& gr : g.groups)
            for (const auto& b : gr.blocks)
                if (instances_.count(b) && !origins_.count(gr.name))
                    error(root["groups"] ? root["groups"] : root,
                          "group '" + gr.name + "' names the sub-graph instance '" + b +
                              "': its blocks are in that sub-graph's own groups"),
                        code("subgraph_group");
    }

    // The world under the sim target (sim-protocol.md): its settings { mode, step_timeout }. The robot it drives is
    // the graph's robots: entry.
    void sim(const YAML::Node& n, GraphSpec& g) {
        SimSpec s;
        for (const auto& [k, x] : entries(n, "sim", {"mode", "step_timeout"})) {
            if (k == "step_timeout") {
                if (auto d = duration(x, "sim step_timeout")) {
                    if (*d <= Duration::zero()) error(x, "sim step_timeout must be greater than 0");
                    else s.step_timeout = *d;
                }
            } else if (auto m = choice(x, "sim mode", {"realtime", "lockstep"})) {
                s.mode = *m == "lockstep" ? SimSpec::Mode::lockstep : SimSpec::Mode::realtime;
            }
        }
        g.sim = std::move(s);
    }

    // A robot with its robot.yaml read: what it offers, known before the world is
    static void take_description(GraphSpec::Robot& r, std::string file, RobotDescription d) {
        r.kind = std::move(d.name);
        r.file = std::move(file);
        r.described = true;
        r.resources = std::move(d.resources);
        r.hardware = std::move(d.hardware);
    }

    // robots:: name -> { kind, path, instance }. One robot: a second is an error.
    void robots(const YAML::Node& n, GraphSpec& g) {
        for (const auto& [name, x] : entries(n, "robots", all_keys(n))) {
            const std::string what = "robot '" + name + "'";
            if (!is_robot_name(name)) {
                error(x, what + ": a robot's name uses only a-z, 0-9 and _");
                continue;
            }
            if (!g.robots.empty()) {
                error(x, what + ": multi-robot is not supported yet; a graph has one robot (robots: " +
                             g.robots[0].name + ")");
                continue;
            }
            GraphSpec::Robot r;
            r.name = name;
            std::string path;
            for (const auto& [k, v] : entries(x, what, {"kind", "path", "instance"})) {
                if (k == "kind") {
                    if (auto t = scalar(v, what + " kind")) {
                        r.kind = *t;
                        if (!is_robot_name(*t)) error(v, what + " kind is robot.yaml's name, of a-z, 0-9 and _");
                    }
                } else if (k == "path") {
                    if (auto t = scalar(v, what + " path")) path = *t;
                } else if (auto t = scalar(v, what + " instance")) {
                    r.instance = *t;
                    if (!is_robot_name(*t))
                        error(v, what + " instance is the world's name for the robot, of a-z, 0-9 and _");
                }
            }
            if (r.kind.empty()) error(x, what + " names its kind: robot.yaml's name (kind: rover)");
            if (!path.empty()) {
                fs::path rp(path);
                if (rp.is_relative()) rp = fs::absolute(fs::path(path_)).parent_path() / rp;
                rp = rp.lexically_normal();
                if (rp.filename() == "robot.yaml") rp = rp.parent_path();
                const std::string root = sim_protocol::robots_root;
                const bool under_robots = rp.parent_path() == root;
                fs::path actual_rp = rp;
                std::optional<internal::RobotsRootInfo> root_info;
                if (under_robots) {
                    root_info = internal::resolve_robots_root();
                    if (root_info->dir != root) actual_rp = root_info->dir / rp.filename();
                }
                auto rf = parse_robot_file((actual_rp / "robot.yaml").string());
                if (!rf.robot && under_robots && root_info && !root_info->available && root_info->in_container &&
                    root_info->status == "unmounted") {
                    // Older dev container without the fixed /robots mount: say how to update it
                    error(x,
                          what + ": " + root + " is not mounted in this container, so " + (rp / "robot.yaml").string() +
                              " cannot be read; update .devcontainer/devcontainer.json with fw robots migrate (or the "
                              "editor's Update .devcontainer…), then Rebuild Container");
                } else if (!rf.robot) {
                    error(x, what + ": " + (actual_rp / "robot.yaml").string() +
                                 " has errors; they are reported in that file");
                    errors_.insert(errors_.end(), rf.errors.begin(), rf.errors.end());
                    diagnostics_.insert(diagnostics_.end(), rf.diagnostics.begin(), rf.diagnostics.end());
                } else {
                    if (!r.kind.empty() && rf.robot->name != r.kind)
                        error(x, what + ": kind is " + r.kind + ", and " + (actual_rp / "robot.yaml").string() +
                                     " is the robot " + rf.robot->name);
                    // Under the robots root a robot's folder is its name: <robots root>/<name> on every side
                    if (under_robots && rp.filename().string() != rf.robot->name)
                        error(x,
                              what + ": the folder " + rp.string() + " holds the robot " + rf.robot->name + "; under " +
                                  root +
                                  " a robot's folder is named as its robot.yaml name: rename the folder or the name");
                    const std::string kind = r.kind;
                    take_description(r, (actual_rp / "robot.yaml").string(), std::move(*rf.robot));
                    if (!kind.empty()) r.kind = kind;  // as the graph writes it (a mismatch is reported above)
                }
            }
            g.robots.push_back(std::move(r));
        }
    }

    // The sim target and its robot: sim: holds the world's settings, robots: names the robot of
    // both targets. A graph has a sim target where it says so: sim:, or a block bound to the world.
    void reconcile_robots(const YAML::Node& root, GraphSpec& g) {
        if (g.sim && g.robots.empty())
            error(root["sim"],
                  "sim needs the robot it drives: the graph names it in robots: (robots: <name>: { kind, path }, "
                  "the editor's Add robot…)");
        const bool bound = std::any_of(g.blocks.begin(), g.blocks.end(),
                                       [](const GraphSpec::Block& b) { return !b.sim.empty(); });
        if (!g.sim && bound && !g.robots.empty()) g.sim = SimSpec{};
        // A block's robot:: the robot its sim: and hardware: belong to, by its name in robots:
        for (const auto& b : g.blocks) {
            if (b.robot.empty() || std::any_of(g.robots.begin(), g.robots.end(),
                                               [&](const GraphSpec::Robot& r) { return r.name == b.robot; }))
                continue;
            std::string names;
            for (const auto& r : g.robots) names += (names.empty() ? "" : ", ") + r.name;
            error(robot_at_.count(b.name) ? robot_at_[b.name] : root,
                  "block '" + b.name + "' robot '" + b.robot + "': the graph has no robot of that name (" +
                      (names.empty() ? std::string("it has no robots:") : "robots: " + names) + ")");
        }
    }

    // Bindings against the robot (sim-protocol.md): every name is one of its resources, in the right direction
    // for the kind of port it binds is checked once the ports are known (when the container is created)
    void sim_blocks(const YAML::Node& root, const GraphSpec& g) {
        std::map<std::string, std::vector<std::string>>
            writers;  // an actuator -> a block.port of each block bound to it
        for (const auto& b : g.blocks) {
            if (b.sim.empty()) continue;
            const YAML::Node& at = sim_at_.count(b.name) ? sim_at_[b.name] : root;
            if (!g.sim) {
                error(at, "block '" + b.name +
                              "': sim binds ports to a simulated world's robot; the graph names it at the "
                              "top (robots: <name>: { kind, path })");
                continue;
            }
            const GraphSpec::Robot* robot = g.sim_robot();
            // None: reported. Named only (or its robot.yaml has errors, reported): the world says what it has, when a
            // box connects
            if (!robot || !robot->described) continue;
            for (const auto& [port, res] : b.sim) {
                const auto found = robot->resources.find(res);
                // per block: one block binding it twice is told by the bridge (an output cannot bind an actuator)
                auto& w = writers[res];
                if (found != robot->resources.end() && found->second.actuator &&
                    std::none_of(w.begin(), w.end(),
                                 [&](const std::string& e) { return e.rfind(b.name + ".", 0) == 0; }))
                    w.push_back(b.name + "." + port);
                if (found != robot->resources.end()) continue;
                std::string list;
                for (const auto& [n, r] : robot->resources) list += (list.empty() ? "" : ", ") + n;
                error(at, "block '" + b.name + "' sim '" + port + "': the robot '" + robot->kind + "' has no '" + res +
                              "' (it has " + (list.empty() ? std::string("nothing to bind") : list) + ")");
            }
        }
        // An actuator has one writer: two blocks (in one box or in two, written by hand or placed by sub-graphs)
        // writing the same joints would fight over them. A sensor may be read by any number of blocks.
        for (const auto& [res, ends] : writers) {
            if (ends.size() < 2) continue;
            std::string list;
            for (const auto& e : ends) list += (list.empty() ? "" : ", ") + e;
            const std::string second = ends[1].substr(0, ends[1].find('.'));
            error(sim_at_.count(second) ? sim_at_[second] : root,
                  "the robot's actuator '" + res + "' is bound by " + list +
                      ": an actuator takes one writer; bind it "
                      "to one block, and send the others' commands to that block");
        }
    }

    // Control-loop groups: name -> { period, blocks, jitter_warn, rt_priority, cpu }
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
                        error(x,
                              what + " jitter_warn is a part of the period, more than 0% and at most 100%, e.g. 10%");
                    else gr.jitter_warn = pct / 100.0;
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
                            {"header", RosStamp::header},
                            {"header_or_receive", RosStamp::header_or_receive},
                            {"receive", RosStamp::receive},
                            {"envelope", RosStamp::envelope},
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
                                    rp.qos.reliability = *s == "reliable" ? Reliability::reliable
                                                                          : Reliability::best_effort;
                            } else if (qk == "depth") {
                                if (auto d = integer(qx, tw + " qos depth", 1))
                                    rp.qos.depth = static_cast<std::size_t>(*d);
                            } else if (auto s = choice(qx, tw + " qos durability", {"volatile", "transient_local"})) {
                                rp.qos.durability = *s == "volatile" ? Durability::volatile_
                                                                     : Durability::transient_local;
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

    // A data URI as a path under the project root: prefix:// -> <root>/<folder>/
    std::string uri_path(const YAML::Node& at, const std::string& uri, const std::string& prefix,
                         const std::string& folder) {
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
    // A box's shared resources: name -> { type, policy, max_retained_tiles, store, file options }, or a file
    // { plugin: data://..., file options }; the combinations are checked with the graph (expand_resources)
    void resources(const YAML::Node& n, const std::string& what, BoxSpec& box) {
        for (const auto& [name, r] : entries(n, what + " resources", all_keys(n))) {
            const std::string rw = what + " resource '" + name + "'";
            ResourceSpec spec;
            bool has_type = false;
            std::optional<YAML::Node> max_retained;
            for (const auto& [k, x] :
                 entries(r, rw,
                         {"type", "policy", "max_retained_tiles", "store", "plugin", "create_if_missing",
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
                        spec.after_crash = *s == "use_as_is" ? ResourceSpec::AfterCrash::use_as_is
                                                             : ResourceSpec::AfterCrash::restore_last_clean;
                } else if (k == "validate") {
                    if (auto s = scalar(x, rw + " validate")) spec.validate = *s;
                } else if (k == "type") {
                    if (auto s = scalar(x, rw + " type")) {
                        spec.type = *s;
                        has_type = true;
                    }
                } else if (k == "policy") {
                    if (auto s = choice(x, rw + " policy", {"writer_pref", "versioned"}))
                        spec.versioned = *s == "versioned";
                } else if (k == "max_retained_tiles") {
                    max_retained = x;
                    if (auto i = integer(x, rw + " max_retained_tiles", 1))
                        spec.max_retained_tiles = static_cast<std::uint64_t>(*i);
                }
            }
            if (!spec.plugin.empty()) {
                if (has_type) error(r, rw + ": a file resource (plugin:) has no type: it is a fw::File");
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

    // block.port; either end of a connection may also be a URI (a plugin's output, or its write / serve port),
    // checked once the plugins are loaded; a source may be a resource name, checked with the boxes
    bool port_ref(const YAML::Node& at, const std::string& ref, const std::string& what, bool source = false) {
        if (ref.find("://") != std::string::npos) return true;
        if (source && !ref.empty() && ref.find('.') == std::string::npos) return true;  // a resource
        const auto dot = ref.find('.');
        if (dot == std::string::npos || dot == 0 || dot + 1 == ref.size() ||
            ref.find('.', dot + 1) != std::string::npos) {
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

    void edges(const YAML::Node& n, GraphSpec& g, std::vector<EdgeSrc>* srcs = nullptr) {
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
                    } else if (k == "link") {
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
                if (srcs) srcs->push_back({path_, file_, e});
                written_at("edge:" + from + " -> " + t, e);
                if (queue && t.find("://") == std::string::npos)
                    error(e, "edge '" + from + " -> " + t +
                                 "': queue applies to a connection into a URI (a plugin's "
                                 "write port); set a block's input queue in the block's queue:");
                else g.edges.back().queue = queue;
                if (link && (from.find("://") != std::string::npos || t.find("://") != std::string::npos))
                    error(e, "edge '" + from + " -> " + t +
                                 "': link applies to connections between boxes, not to a "
                                 "URI");
                else g.edges.back().link = link;
            }
        }
    }

    void taps(const YAML::Node& n, GraphSpec& g) {
        if (!n.IsSequence()) {
            error(n,
                  "taps is a list of { output, record, publish }, { resource, period, record, publish }, "
                  "{ trace, record, publish } or { key, record, publish }");
            return;
        }
        for (const auto& t : n) {
            TapSpec ts;
            bool has_output = false;
            int named = 0;  // output, resource, trace, key, probe: exactly one
            std::string probe;
            for (const auto& [k, x] : entries(
                     t, "a tap",
                     {"output", "resource", "trace", "key", "probe", "period", "checkpoint", "record", "publish"})) {
                if (k == "output" || k == "resource" || k == "trace" || k == "key" || k == "probe") ++named;
                if (k == "probe") {  // a sub-graph instance's probe: <instance>/<name>, expanded once the graph is read
                    if (auto s = scalar(x, "tap probe")) {
                        probe = *s;
                        has_output = true;
                    }
                } else if (k == "trace") {  // a behavior block's trace
                    if (auto s = scalar(x, "tap trace")) {
                        ts.trace = *s;
                        has_output = true;
                    }
                } else if (k == "key") {  // a behavior block's key: block/key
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
                } else if (k == "checkpoint") {  // a trace tap's checkpoint period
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
                if (t.IsMap())
                    error(t,
                          "a tap needs an output (block.port), a resource, a trace (behavior block), a key or a probe");
                continue;
            }
            if (named > 1) {
                error(t, "a tap names one of output, resource, trace, key and probe");
                continue;
            }
            if (!probe.empty()) {
                probe_taps_.push_back({probe, ts.record, ts.publish, t});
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
    } catch (const std::exception&) { return std::nullopt; }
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
    register_config_source();  // the graph's config:// connections
    register_robot_source();   // robot://
    return Parser(path, unsaved_trees).run(text);
}

void GraphFile::locate(Diagnostic& d) const {
    if (!d.file.empty()) return;  // placed in a tree file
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

const SubgraphOrigin* GraphFile::origin_of(const Diagnostic& d) const {
    if (origins.empty()) return nullptr;
    auto find = [&](const std::string& name) -> const SubgraphOrigin* {
        const auto it = origins.find(name);
        return it == origins.end() ? nullptr : &it->second;
    };
    // What the diagnostic is about: its blocks, else its ports and resources; an edge only when it names nothing else
    // (a diagnostic about a graph block whose edge comes from a sub-graph is the graph block's)
    if (!d.where.blocks.empty()) return find(d.where.blocks.front());
    for (const auto& p : d.where.ports)
        if (auto o = find(p.substr(0, p.find('.')))) return o;
    for (const auto& r : d.where.resources)
        if (auto o = find(r)) return o;
    if (!d.where.ports.empty() || !d.where.resources.empty()) return nullptr;
    for (const auto& [from, to] : d.where.edges)
        for (const auto& end : {from, to})
            if (auto o = find(end.substr(0, end.find('.')))) return o;
    return nullptr;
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
