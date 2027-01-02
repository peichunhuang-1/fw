// fw check, and the checked graph fw launch uses too.
//
//   fw check <graph> [--profile dev|prod]
//       Parses the graph file and runs the whole graph's load-time checks without starting anything. --profile:
//       also lists each cross-box connection's transport under that profile.
//       --json: the result for the editor; --stdin: the graph's text on stdin; --stdin-files: {"graph": text,
//       "files": {path under graphs/: text}} on stdin; --tree <tree.yaml>: parse a tree file alone
#include "cli.hpp"
#include "fw/package_deps.hpp"
#include "fw/param_file.hpp"
#include "fw/runtime_dir.hpp"

namespace fw_cli {
namespace {
// Parses the graph and runs the whole graph's checks (fw check, and fw launch before it writes anything)
// The whole graph's checks, as every box runs them at configure, under each target it runs in: the one
// asked for, else real and, when the graph names a world (sim:), sim too (sim-protocol.md). What only the sim target
// finds is marked so: in the message for the command line, else (fw check --json) in only_in, one
// entry per diagnostic of the report: "real", "sim", or "" when both found it.
// A tap's message names the output by the name it runs under, slam__tracking.pose, which is nowhere in the user's file:
// said as the graph can write it, by the instance's output port (slam.pose) when it is one, else by the
// block inside the instance (slam/tracking.pose). Only tap messages: they are the ones about a name the user wrote.
std::string tap_as_written(const fw::GraphFile& gf, std::string m) {
    if (gf.subgraphs.empty() || m.rfind("tap", 0) != 0) return m;
    auto replace_all = [&](const std::string& from, const std::string& to) {
        for (auto at = m.find(from); at != std::string::npos; at = m.find(from, at + to.size()))
            m.replace(at, from.size(), to);
    };
    for (const auto& inst : gf.subgraphs)
        if (inst.instance_path.size() == 1)
            for (const auto& [port, inner] : inst.outputs)
                replace_all("'" + inner + "'", "'" + inst.name + "." + port + "'");
    const std::string sep = fw::kSubgraphSeparator;
    for (auto open = m.find('\''); open != std::string::npos;) {
        const auto close = m.find('\'', open + 1);
        if (close == std::string::npos) break;
        std::string name = m.substr(open + 1, close - open - 1);
        if (name.find(sep) != std::string::npos && name.find(' ') == std::string::npos) {
            for (auto at = name.find(sep); at != std::string::npos; at = name.find(sep, at + 1))
                name.replace(at, sep.size(), "/");
            m.replace(open + 1, close - open - 1, name);
        }
        open = m.find('\'', open + 1 + name.size() + 1);
    }
    return m;
}

// The graph's robot and the shared one of its name, which the simulated world reads, are not the same: a box will not
// start in that world. A warning: the world may be another one, and the real target needs no shared robot.
void warn_of_another_robot(const fw::GraphFile& gf, fw::LoadReport& r) {
    const auto* robot = gf.spec.sim_robot();
    if (!robot || robot->file.empty() || !robot->described) return;
    const auto s = fw::internal::compare_with_shared(fs::path(robot->file).parent_path(), robot->kind);
    if (s.state != fw::internal::SharedRobot::State::different) return;
    fw::Diagnostic d;
    d.severity = fw::Severity::warning;
    d.message = "robot '" + robot->name + "' is not the robot of " + s.folder.string() +
                ", which the simulated world reads: " +
                fw::internal::differences_text(s.differences, "the project's", "the shared one") + "; fw robots sync " +
                robot->kind + " --to-shared or --from-shared makes them the same";
    d.where.code("robot_differs");
    r.add(std::move(d));
}

fw::LoadReport checked_targets(const fw::GraphFile& gf, std::optional<fw::Target> only,
                               std::vector<std::string>* only_in = nullptr) {
    auto run = [&](fw::Target t) {
        auto spec = gf.spec;
        spec.target = t;
        fw::Container::Options opts;
        opts.box = spec.boxes.begin()->first;
        opts.log = [](fw::Severity, const std::string&) {};
        auto r = fw::Container(std::move(spec), opts).validate();
        for (auto* list : {&r.errors, &r.warnings, &r.notes})
            for (auto& m : *list) m = tap_as_written(gf, m);
        for (auto& d : r.diagnostics) d.message = tap_as_written(gf, d.message);
        if (t == fw::Target::sim) warn_of_another_robot(gf, r);
        return r;
    };
    if (only) return run(*only);
    auto real = run(fw::Target::real);
    if (!gf.spec.sim) return real;
    // Both targets: what only one of them finds says which (a graph whose sensors are only in the world has
    // nothing feeding them under real, and that reads as a broken graph unless it says so)
    auto sim = run(fw::Target::sim);
    std::set<std::string> in_real, in_sim;
    for (const auto& d : real.diagnostics) in_real.insert(d.message);
    for (const auto& d : sim.diagnostics) in_sim.insert(d.message);
    fw::LoadReport report;
    report.budget = real.budget;
    report.tree_keys = real.tree_keys;
    report.connections = real.connections;                         // the target does not change which boxes talk
    auto add = [&](fw::Diagnostic d, const std::string& target) {  // target: "" when both found it
        if (only_in) {
            only_in->resize(report.diagnostics.size());
            only_in->push_back(target);
        } else if (!target.empty()) {
            d.message = target + " target: " + d.message;
        }
        report.add(std::move(d));
    };
    for (const auto& d : real.diagnostics) add(d, in_sim.count(d.message) ? "" : "real");
    for (const auto& d : sim.diagnostics)
        if (!in_real.count(d.message)) add(d, "sim");
    return report;
}

// The installed packages the project's own files use that its package.xml does not name (code package_depend): the
// graph file (graph_text), its sub-graphs that are the project's files, and its tree files (unsaved text in trees).
// Only for a graph under the project's graphs/, which is installed with the package: one under systems/ is run from
// source and may use packages the project does not depend on. Nothing when the graph is in no project with a
// package.xml.
std::vector<fw::Diagnostic> package_depends(const fw::GraphFile& gf, const fw::PackageIndex& idx,
                                            const std::string& graph_text,
                                            const std::map<std::string, std::shared_ptr<const fw::TreeSpec>>& trees,
                                            const fw::TreeTexts& unsaved = {}) {
    if (gf.project_root.empty()) return {};
    const auto xml = fw::read_package_xml((std::filesystem::path(gf.project_root) / "package.xml").string());
    if (!xml) return {};
    auto read = [](const std::filesystem::path& p) {
        std::ifstream in(p);
        std::stringstream ss;
        ss << in.rdbuf();
        return ss.str();
    };
    const std::string root = (std::filesystem::path(gf.project_root) / "graphs" / "").string();
    if (std::filesystem::absolute(gf.path).lexically_normal().string().rfind(root, 0) != 0) return {};
    auto uses = fw::package_uses(graph_text, false, idx);
    for (const auto& s : gf.subgraphs) {
        if (s.subgraph_file.rfind(root, 0) != 0) continue;  // another package's: its own package.xml names what it uses
        for (auto u : fw::package_uses(read(s.subgraph_file), false, idx)) {
            if (!u.block.empty()) u.block = s.name + fw::kSubgraphSeparator + u.block;
            uses.push_back(std::move(u));
        }
    }
    for (const auto& [rel, _] : trees) {
        if (rel.rfind("pkg://", 0) == 0) continue;
        const auto it = unsaved.find(rel);
        auto in_tree = fw::package_uses(
            it != unsaved.end() ? it->second : read(std::filesystem::path(gf.project_root) / "graphs" / rel), true,
            idx);
        for (auto& u : in_tree) u.what += " in " + rel;
        uses.insert(uses.end(), in_tree.begin(), in_tree.end());
    }
    return fw::package_depend_warnings(fw::undeclared_uses(uses, *xml));
}
}  // namespace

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

std::optional<fw::GraphFile> checked_graph(const std::string& path, std::optional<fw::Target> target, bool explain) {
    auto parsed = fw::parse_graph_file(path);
    print_all("warning: ", parsed.warnings);
    print_all("error: ", parsed.errors);
    if (explain && !parsed.graph)
        for (const auto& d : parsed.diagnostics)
            if (const char* cause = explanation_cause(d.where.rule))
                std::fprintf(stderr, "\n[%s] %s\n  why: %s\n  fix: %s\n", d.where.rule.c_str(), d.message.c_str(),
                             cause, explanation_fix(d.where.rule));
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
    {
        std::ifstream file(path);
        std::stringstream text;
        text << file.rdbuf();
        std::vector<std::string> undeclared;
        for (const auto& d : package_depends(gf, idx, text.str(), parsed.trees))
            undeclared.push_back(path + ": " + d.message);
        print_all("warning: ", undeclared);
    }
    if (target == fw::Target::sim && !gf.spec.sim) {
        std::fprintf(stderr,
                     "error: %s: --target sim: the graph has no sim target (sim:, or a block bound to the world; "
                     "its robot in robots: <name>: { kind, path })\n",
                     path.c_str());
        return std::nullopt;
    }
    const auto report = checked_targets(gf, target);
    print_all("note: ", report.notes);
    print_all("warning: ", report.warnings);
    print_all("error: ", report.errors);
    if (explain) {  // --explain: each diagnostic with a code, what it means here and how to fix it
        std::set<std::string> told;
        auto tell = [&](const fw::Diagnostic& d) {
            const char* cause = explanation_cause(d.where.rule);
            if (!cause) return;
            std::string where;
            if (const auto* o = gf.origin_of(d)) {
                for (const auto& p : o->instance_path) where += (where.empty() ? "" : "/") + p;
                where = " (in sub-graph instance " + where + ", block '" + o->inner_name + "' of " + o->subgraph + ")";
            }
            std::fprintf(stderr, "\n[%s] %s%s\n  why: %s\n", d.where.rule.c_str(), d.message.c_str(), where.c_str(),
                         cause);
            if (told.insert(d.where.rule).second) std::fprintf(stderr, "  fix: %s\n", explanation_fix(d.where.rule));
        };
        for (const auto& d : parsed.diagnostics) tell(d);
        for (const auto& d : report.diagnostics) tell(d);
        std::fprintf(stderr, "\nchecked target(s): %s\n",
                     target        ? (*target == fw::Target::sim ? "sim" : "real")
                     : gf.spec.sim ? "real, sim"
                                   : "real");
    }
    if (!report.ok()) return std::nullopt;
    return parsed.graph;
}
namespace {
// ---- fw check --json: what the editor reads ----
// gf: the graph, when it parsed: a diagnostic about a block of a sub-graph names its instance path and file
// targets: the targets under which it was found (all checked ones unless only one found it)
std::string diagnostic_json(const fw::Diagnostic& d, const fw::GraphFile* gf, const std::vector<std::string>& targets) {
    std::string origin;
    // The code's cause and a minimal fix (fw explain <code>): the same for every diagnostic of that code
    if (const char* cause = explanation_cause(d.where.rule))
        origin = ",\"cause\":" + fw::json_string(cause) +
                 ",\"suggestion\":" + fw::json_string(explanation_fix(d.where.rule));
    if (const fw::SubgraphOrigin* o = gf ? gf->origin_of(d) : nullptr)
        origin += ",\"instance_path\":" + strings_json(o->instance_path) +
                  ",\"subgraph\":" + fw::json_string(o->subgraph) +
                  ",\"subgraph_file\":" + fw::json_string(o->subgraph_file) +
                  ",\"inner_name\":" + fw::json_string(o->inner_name);
    std::string edges = "[";
    for (std::size_t i = 0; i < d.where.edges.size(); ++i)
        edges += (i ? ",{\"from\":" : "{\"from\":") + fw::json_string(d.where.edges[i].first) +
                 ",\"to\":" + fw::json_string(d.where.edges[i].second) + "}";
    const char* severity = d.severity == fw::Severity::error     ? "error"
                           : d.severity == fw::Severity::warning ? "warning"
                                                                 : "info";
    return std::string("{\"severity\":\"") + severity + "\",\"code\":" + fw::json_string(d.where.rule) +
           ",\"message\":" + fw::json_string(d.message) + ",\"line\":" + std::to_string(d.line) +
           ",\"column\":" + std::to_string(d.column) + ",\"blocks\":" + strings_json(d.where.blocks) +
           ",\"ports\":" + strings_json(d.where.ports) + ",\"edges\":" + edges + "]" +
           ",\"boxes\":" + strings_json(d.where.boxes) + ",\"resources\":" + strings_json(d.where.resources) +
           ",\"file\":" + fw::json_string(d.file) + ",\"tree\":" + fw::json_string(d.where.tree) +
           ",\"nodes\":" + strings_json(d.where.nodes) + ",\"keys\":" + strings_json(d.where.keys) +
           ",\"targets\":" + strings_json(targets) + origin + "}";
}

// The leaf keys under a node, as JSON Pointers relative to it ("/nfeatures", "/lens/k1")
void leaf_keys(const fw::ParamNode& n, const std::string& at, std::vector<std::string>& out) {
    if (n.kind != fw::ParamNode::Kind::map || n.keys.empty()) {
        if (!at.empty()) out.push_back(at);
        return;
    }
    for (std::size_t i = 0; i < n.keys.size() && i < n.items.size(); ++i) {
        std::string k = n.keys[i].name;
        for (std::size_t p = 0; (p = k.find_first_of("~/", p)) != std::string::npos; p += 2)
            k.replace(p, 1, k[p] == '~' ? "~0" : "~1");
        leaf_keys(n.items[i], at + "/" + k, out);
    }
}

// An instance's config pin: the overrides URI, and each config file it reads, where its
// defaults are and which of its keys the overrides file sets
std::string instance_config_json(const fw::GraphFile& gf, const fw::SubgraphInstance& s) {
    if (s.instance_path.size() != 1) return "null";
    const fw::ParamNode* part = nullptr;
    fw::ParamNode doc;
    if (s.config.rfind("config://", 0) == 0) {
        std::string rel = s.config.substr(9), frag;
        if (const auto h = rel.find('#'); h != std::string::npos) frag = rel.substr(h + 1), rel.resize(h);
        try {
            doc = fw::load_param_file(fw::resolve_uri_path(gf.project_root, gf.runtime_root, "config", rel, false));
            std::string why;
            part = fw::param_pointer(doc, frag, why);
        } catch (const std::exception&) {  // fw check reports it
        }
    }
    std::string files = "[";
    for (const auto& f : s.config_files) {
        std::vector<std::string> overridden;
        if (part && part->kind == fw::ParamNode::Kind::map)
            for (std::size_t i = 0; i < part->keys.size() && i < part->items.size(); ++i)
                if (part->keys[i].name == f.key) leaf_keys(part->items[i], "", overridden);
        const std::string default_path = fw::resolve_uri_path(gf.project_root, gf.runtime_root, "config", f.file, false,
                                                              fw::UriScope{"", f.package_root, ""});
        files += (files.size() > 1 ? "," : "") + std::string("{\"key\":") + fw::json_string(f.key) +
                 ",\"uri\":" + fw::json_string("config://" + f.file) +
                 ",\"default_path\":" + fw::json_string(default_path) +
                 ",\"read_only\":" + (f.package_root.empty() ? "false" : "true") +
                 ",\"overridden_keys\":" + strings_json(overridden) + "}";
    }
    return "{\"overrides\":" + (s.config.empty() ? std::string("null") : fw::json_string(s.config)) +
           ",\"files\":" + files + "]}";
}

// The sub-graph instances the graph places: name, path, file and ports in flattened names
std::string subgraphs_json(const fw::GraphFile& gf) {
    auto lists = [](const std::map<std::string, std::vector<std::string>>& m) {
        std::string o = "{";
        for (const auto& [k, v] : m) o += (o.size() > 1 ? "," : "") + fw::json_string(k) + ":" + strings_json(v);
        return o + "}";
    };
    std::string out = "[";
    for (const auto& s : gf.subgraphs) {
        std::string outs = "{";
        for (const auto& [k, v] : s.outputs)
            outs += (outs.size() > 1 ? "," : "") + fw::json_string(k) + ":" + fw::json_string(v);
        // Its own behavior blocks (flattened) and the tree file each runs, as the graph's trees name it: a tree view of
        // an installed sub-graph binds to one of them
        std::string trees = "{";
        const std::string prefix = s.name + fw::kSubgraphSeparator;
        for (const auto& b : gf.spec.blocks)
            if (b.tree && b.name.rfind(prefix, 0) == 0 &&
                b.name.find(fw::kSubgraphSeparator, prefix.size()) == std::string::npos)
                trees += (trees.size() > 1 ? "," : "") + fw::json_string(b.name) + ":" + fw::json_string(b.tree->path);
        trees += "}";
        out += (out.size() > 1 ? "," : "") + std::string("{\"name\":") + fw::json_string(s.name) +
               ",\"instance_path\":" + strings_json(s.instance_path) + ",\"box\":" + fw::json_string(s.box) +
               ",\"subgraph\":" + fw::json_string(s.subgraph) + ",\"file\":" + fw::json_string(s.subgraph_file) +
               ",\"sha256\":" + fw::json_string(s.sha256) + ",\"probes\":" + lists(s.probes) + ",\"trees\":" + trees +
               ",\"description\":" + fw::json_string(s.description) + ",\"inputs\":" + lists(s.inputs) +
               ",\"outputs\":" + outs + "},\"resources\":" + lists(s.resources) +
               ",\"config\":" + instance_config_json(gf, s) + "}";
    }
    return out + "]";
}

// Every sub-graph file the graph's sha256 takes, in its order: the editor makes that sha256 from its own text
std::string sub_files_json(const fw::GraphFile& gf) {
    std::string out = "[";
    for (const auto& [file, sha] : gf.sub_files)
        out += (out.size() > 1 ? "," : "") + std::string("{\"file\":") + fw::json_string(file) +
               ",\"sha256\":" + fw::json_string(sha) + "}";
    return out + "]";
}

// Each cross-box connection's QoS as resolved: what the editor shows and lets the graph override
std::string connections_json(const std::vector<fw::ConnectionQos>& cs) {
    const auto rel = [](fw::Reliability r) {
        return fw::json_string(r == fw::Reliability::reliable ? "reliable" : "best_effort");
    };
    std::string out = "[";
    for (std::size_t i = 0; i < cs.size(); ++i) {
        const auto& c = cs[i];
        std::string over = "null";
        if (c.overridden)
            over = std::string("{\"reliability\":") +
                   (c.overridden->reliability ? rel(*c.overridden->reliability) : "null") +
                   ",\"depth\":" + (c.overridden->depth ? std::to_string(*c.overridden->depth) : "null") + "}";
        out += std::string(i ? "," : "") + "{\"from\":" + fw::json_string(c.from) + ",\"to\":" + fw::json_string(c.to) +
               ",\"from_box\":" + fw::json_string(c.from_box) + ",\"to_box\":" + fw::json_string(c.to_box) +
               ",\"link\":" + (c.link ? fw::json_string(fw::to_string(*c.link)) : std::string("null")) +
               ",\"reliability\":" + rel(c.reliability) + ",\"depth\":" + std::to_string(c.depth) +
               ",\"latest\":" + (c.latest ? "true" : "false") + ",\"override\":" + over +
               ",\"stream\":" + (c.stream ? std::to_string(*c.stream) : std::string("null")) +
               ",\"job\":" + (c.job ? "true" : "false") + "}";
    }
    return out + "]";
}

std::string budget_json(const std::optional<fw::ThreadBudget>& b) {
    if (!b) return "null";
    std::string boxes;
    for (const auto& box : b->boxes)
        boxes += (boxes.empty() ? "" : ",") + ("{\"name\":" + fw::json_string(box.name)) +
                 ",\"workers\":" + std::to_string(box.workers) + ",\"threads\":" + std::to_string(box.threads) + "}";
    return "{\"cores\":" + std::to_string(b->cores) + ",\"cores_declared\":" + (b->cores_declared ? "true" : "false") +
           ",\"total\":" + std::to_string(b->total) + ",\"boxes\":[" + boxes + "]}";
}

const char* node_class_json(fw::TreeNodeClass c) {
    switch (c) {
        case fw::TreeNodeClass::control: return "control";
        case fw::TreeNodeClass::decorator: return "decorator";
        case fw::TreeNodeClass::subtree: return "subtree";
        case fw::TreeNodeClass::leaf: break;
    }
    return "leaf";
}

// The tree files read, SubTrees included: each file's interface, its nodes in preorder (instance names as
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
                const char* m = p.mode == fw::TreeInputMode::trigger ? "trigger"
                                : p.mode == fw::TreeInputMode::sync  ? "sync"
                                : p.mode == fw::TreeInputMode::wake  ? "wake"
                                                                     : "latest";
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
            nodes += (me == 0 ? "{\"name\":" : ",{\"name\":") + fw::json_string(n.name) +
                     ",\"kind\":" + fw::json_string(n.kind) + ",\"class\":\"" + node_class_json(n.cls) +
                     "\",\"builtin\":" + (n.builtin ? "true" : "false") + ",\"parent\":" + std::to_string(parent) +
                     ",\"line\":" + std::to_string(n.line) + ",\"column\":" + std::to_string(n.column) +
                     ",\"tree\":" + fw::json_string(n.tree_path) + "}";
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
        out += (first ? "{\"path\":" : ",{\"path\":") + fw::json_string(path) +
               ",\"sha256\":" + fw::json_string(t->sha256) + ",\"inputs\":" + ports(t->inputs, true) +
               ",\"outputs\":" + ports(t->outputs, false) + ",\"resources\":" + ports(t->resources, false) +
               ",\"blackboard\":" + ports(t->blackboard, false) + ",\"nodes\":[" + nodes + "],\"keys\":" + keys + "}";
        first = false;
    }
    return out + "]";
}

// The simulated world a graph with sim: connects to (sim-protocol.md), for the editor's world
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
                      ",\"instance\":" + fw::json_string(s.instance) +
                      ",\"described\":" + (s.described ? "true" : "false") + ",\"mode\":\"" +
                      (mode == fw::SimSpec::Mode::lockstep ? "lockstep" : "realtime") + "\",\"resources\":[";
    bool first = true;
    for (const auto& [name, r] : s.resources) {
        out += std::string(first ? "" : ",") + "{\"name\":" + fw::json_string(name) +
               ",\"kind\":" + fw::json_string(r.kind) + ",\"type\":" + fw::json_string(r.type) +
               ",\"actuator\":" + (r.actuator ? "true" : "false") + "}";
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
            ports += std::string(ports.empty() ? "" : ",") + "{\"port\":" + fw::json_string(name) + ",\"dir\":\"" +
                     dir + "\",\"type\":" + fw::json_string(type) + ",\"wire\":" + fw::json_string(wire) +
                     ",\"cpp\":" + fw::json_string(cpp) + "}";
        };
        for (const auto& o : d->outputs)
            port(o.name, "output", std::string(o.type), std::string(o.wire), std::string(o.type_cpp));
        if (d->kind == fw::BlockKind::device)
            for (const auto& in : d->inputs)
                if (in.trigger == fw::Trigger::trigger)
                    port(in.name, "input", std::string(in.type), std::string(in.wire), std::string(in.type_cpp));
        out += std::string(first ? "" : ",") + fw::json_string(b.name) + ":[" + ports + "]";
        first = false;
    }
    return out + "}}";
}

// The graph's robots, for the editor's robot node: its name in the graph, its kind, file and
// instance, whether it is the shared robot of its name, and the hardware its robot.yaml gives (each entry's value as
// text, its unit and doc). A robot named only has no file and no hardware here: the world says, when a box connects.
std::string robots_json(const fw::GraphFile& gf) {
    std::string out = "[";
    for (std::size_t i = 0; i < gf.spec.robots.size(); ++i) {
        const auto& r = gf.spec.robots[i];
        out += std::string(i ? "," : "") + "{\"name\":" + fw::json_string(r.name) +
               ",\"kind\":" + fw::json_string(r.kind) + ",\"file\":" + fw::json_string(r.file) +
               ",\"instance\":" + fw::json_string(r.instance);
        if (r.file.empty() || !r.described) {  // named only, or its robot.yaml has errors (reported)
            out += ",\"shared\":null,\"hardware\":null}";
            continue;
        }
        const auto shared = fw::internal::compare_with_shared(fs::path(r.file).parent_path(), r.kind);
        out += ",\"shared\":{\"state\":" + json_string(fw::internal::to_string(shared.state)) +
               ",\"folder\":" + json_string(shared.folder.string()) +
               ",\"differences\":" + robot_differences_json(shared.differences) +
               ",\"why\":" + json_string(shared.why) + "},\"hardware\":";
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
            hw += std::string(hw.empty() ? "" : ",") + "{\"name\":" + fw::json_string(name) +
                  ",\"value\":" + fw::json_string(value) + ",\"unit\":" + fw::json_string(e.unit) +
                  ",\"doc\":" + fw::json_string(e.doc) + "}";
        }
        out += "[" + hw + "]}";
    }
    return out + "]";
}

// Each block's FW_HARDWARE inputs, field by field as its robot fills them, for the editor's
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
                    fits += std::string(fits.empty() ? "" : ",") + "{\"entry\":" + fw::json_string(entry) +
                            ",\"value\":" + fw::json_string(value) + "}";
                fields += std::string(fields.empty() ? "" : ",") + "{\"field\":" + fw::json_string(f.field) +
                          ",\"unit\":" + fw::json_string(f.unit) + ",\"entry\":" + fw::json_string(f.entry) +
                          ",\"mapped\":" + (f.mapped ? "true" : "false") + ",\"value\":" + fw::json_string(f.value) +
                          ",\"problem\":" + fw::json_string(f.problem) + ",\"closest\":" + fw::json_string(f.closest) +
                          ",\"fits\":[" + fits + "]}";
            }
            out += std::string(out.empty() ? "" : ",") + "{\"block\":" + fw::json_string(b.name) +
                   ",\"port\":" + fw::json_string(in.name) +
                   ",\"type\":" + fw::json_string(std::string(in.params->type)) +
                   ",\"robot\":" + fw::json_string(robot->name) + ",\"fields\":[" + fields + "]}";
        }
    }
    return "[" + out + "]";
}

// What fw check --json reads besides the file: the editor's unsaved text of the graph and of tree files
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
    const fw::GraphFile* graph = nullptr;      // set once the graph parsed
    std::vector<std::string> targets_checked;  // set once the load-time checks ran
    std::vector<std::string> only_in;  // per diagnostic of all: the one target that found it, or "" (all checked)
    std::string connections = "[]";    // once the load-time checks ran
    auto finish = [&](const std::string& sha, const std::vector<fw::Diagnostic>& all, const std::string& budget,
                      const std::string& trees, const std::string& sim = "null", const std::string& robots = "[]",
                      const std::string& hardware = "[]") {
        bool ok = true;
        std::string out = "{\"fw_check\":1,\"sha256\":" + fw::json_string(sha) + ",\"diagnostics\":[";
        for (std::size_t i = 0; i < all.size(); ++i) {
            ok = ok && all[i].severity != fw::Severity::error;
            const std::string one = i < only_in.size() ? only_in[i] : std::string();
            out += (i ? "," : "") +
                   diagnostic_json(all[i], graph, one.empty() ? targets_checked : std::vector<std::string>{one});
        }
        out += "],\"budget\":" + budget + ",\"trees\":" + trees + ",\"sim\":" + sim + ",\"robots\":" + robots +
               ",\"hardware\":" + hardware + ",\"subgraphs\":" + (graph ? subgraphs_json(*graph) : std::string("[]")) +
               ",\"sub_files\":" + (graph ? sub_files_json(*graph) : std::string("[]")) +
               ",\"targets_checked\":" + strings_json(targets_checked) + ",\"connections\":" + connections +
               ",\"ok\":" + std::string(ok ? "true" : "false") + "}\n";
        if (!emit(out)) return 1;
        return ok ? 0 : 1;
    };
    if (in.tree_only) {  // no graph: syntax only, since a tree's load-time checks depend on whether it is a root
        std::string graphs;
        const std::string rel = under_graphs(path, graphs, "a tree file", "fw check");
        if (rel.empty())
            return finish({}, {{fw::Severity::error, path + ": not a tree file under a project's graphs/", {}}}, "null",
                          "[]");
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
        graph = &gf;
        sha = gf.sha256;
        bool ready = true;
#ifdef FW_ROS_DISTRO
        if (gf.ros_distro != FW_ROS_DISTRO) {
            plain_errors(
                {path + ": ros_distro '" + gf.ros_distro + "', but this fw is built for '" + FW_ROS_DISTRO + "'"});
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
            std::string text;
            if (in.graph_text) {
                text = *in.graph_text;
            } else {
                std::ifstream file(path);
                std::stringstream ss;
                ss << file.rdbuf();
                text = ss.str();
            }
            for (auto& d : package_depends(gf, idx, text, parsed.trees, in.tree_texts)) {
                gf.locate(d);
                all.push_back(std::move(d));
            }
        }
        if (ready) {
            std::vector<std::string> found_in;
            auto report = checked_targets(gf, target, &found_in);
            only_in.resize(all.size());  // what came before: found before any target ran
            only_in.insert(only_in.end(), found_in.begin(), found_in.end());
            if (target) targets_checked = {*target == fw::Target::sim ? "sim" : "real"};
            else
                targets_checked = gf.spec.sim ? std::vector<std::string>{"real", "sim"}
                                              : std::vector<std::string>{"real"};
            budget = report.budget;
            for (auto& d : report.diagnostics) {
                gf.locate(d);
                all.push_back(std::move(d));
            }
            connections = connections_json(report.connections);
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
    std::string why;
    const auto doc = parse_json(ss.str(), &why);
    if (!doc) return "--stdin-files: stdin is not JSON: " + why;
    if (!doc->is_object()) return "--stdin-files: stdin is a JSON object {\"graph\": ..., \"files\": {...}}";
    for (auto kv = doc->begin(); kv != doc->end(); ++kv) {
        const std::string& k = kv.key();
        if (k == "graph" && !in.tree_only && kv.value().is_string()) {
            in.graph_text = kv.value().get<std::string>();
        } else if (k == "files" && kv.value().is_object()) {
            for (auto f = kv.value().begin(); f != kv.value().end(); ++f) {
                if (!f.value().is_string()) return "--stdin-files: files maps a path (relative to graphs/) to its text";
                in.tree_texts[f.key()] = f.value().get<std::string>();
            }
        } else {
            return "--stdin-files: unexpected '" + k +
                   "' (graph: the graph's text, without --tree; files: path -> text)";
        }
    }
    return std::nullopt;
}
}  // namespace

// --profile dev|prod; false on another value
bool profile_arg(const char* v, fw::Profile& p) {
    const std::string s = v;
    if (s != "dev" && s != "prod") {
        std::fprintf(stderr, "fw: --profile is dev or prod, not '%s'\n", v);
        return false;
    }
    p = s == "prod" ? fw::Profile::prod : fw::Profile::dev;
    return true;
}
namespace {
// Each cross-box connection of the graph and how it travels under profile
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
}  // namespace

int check(int argc, char** argv) {
    bool json = false, from_stdin = false, stdin_files = false, explain = false;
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
        else if (a == "--explain") explain = true;
        else if (a == "--stdin") from_stdin = true;
        else if (a == "--stdin-files") stdin_files = true;
        else if (a == "--tree") in.tree_only = true;
        else if (!a.empty() && a[0] != '-' && path.empty()) path = a;
        else return bad_argument("check", a);
    }
    if (path.empty()) return bad_usage("check", in.tree_only ? "name the tree file" : "name the graph file");
    if ((from_stdin || stdin_files || in.tree_only) && !json)
        return bad_usage("check", "--stdin, --stdin-files and --tree go with --json");
    if (from_stdin && (stdin_files || in.tree_only))
        return bad_usage("check", "--stdin is a graph's text alone: not with --stdin-files or --tree");
    if (explain && json) return bad_usage("check", "--explain is for people: not with --json");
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
    const auto gf = checked_graph(path, target, explain);
    if (!gf) return 1;
    std::printf("%s: ok (%zu box(es), %zu block(s))\n", path.c_str(), gf->spec.boxes.size(), gf->spec.blocks.size());
    if (profile) print_links(*gf, *profile);
    return 0;
}
}  // namespace fw_cli
