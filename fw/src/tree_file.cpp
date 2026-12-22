#include "fw/tree_file.hpp"
#include "fw/package_index.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <functional>
#include <set>
#include <sstream>

#include <yaml-cpp/yaml.h>

#include "sha256.hpp"
#include "tree_nodes.hpp"
#include "yaml_reader.hpp"

namespace fw {
namespace {

namespace fs = std::filesystem;
using internal::Builtin;
using internal::find_builtin;

bool identifier(const std::string& s) {
    if (s.empty() || !std::isalpha(static_cast<unsigned char>(s[0]))) return false;
    return std::all_of(s.begin(), s.end(),
                       [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; });
}

// A tree file's path: relative to graphs/ or pkg://<pkg>/<rel>.tree.yaml, ends with .tree.yaml, no ..
std::string path_problem(const std::string& p) {
    const std::string ext = ".tree.yaml";
    if (p.rfind("pkg://", 0) == 0) {
        const std::string rest = p.substr(6);
        const auto slash = rest.find('/');
        if (slash == std::string::npos || slash == 0 || slash + 1 >= rest.size() ||
            rest.find("..") != std::string::npos || rest.find('\\') != std::string::npos)
            return "a pkg:// tree URI has the form pkg://<package>/<rel>.tree.yaml, without ..";
        if (p.size() <= ext.size() || p.compare(p.size() - ext.size(), ext.size(), ext) != 0)
            return "a tree file's name ends with .tree.yaml";
        return {};
    }
    if (p.empty() || p.front() == '/' || p.find("..") != std::string::npos || p.find('\\') != std::string::npos)
        return "a tree file is named relative to the project's graphs/ folder (trees/nav.tree.yaml) or "
               "pkg://<package>/<rel>.tree.yaml, without .. or a leading /";
    if (p.size() <= ext.size() || p.compare(p.size() - ext.size(), ext.size(), ext) != 0)
        return "a tree file's name ends with .tree.yaml";
    return {};
}

std::string chain_text(const std::vector<std::string>& stack, std::size_t from, const std::string& last) {
    std::string s;
    for (std::size_t i = from; i < stack.size(); ++i) s += stack[i] + " -> ";
    return s + last;
}

struct Shared {
    std::string graphs_dir;
    const TreeTexts* unsaved = nullptr;  // read instead of these files
    std::optional<PackageIndex> pkg_index;
    const std::string* text_of(const std::string& rel) const {
        if (!unsaved) return nullptr;
        auto it = unsaved->find(rel);
        return it == unsaved->end() ? nullptr : &it->second;
    }
    std::string disk_path(const std::string& rel, std::string& err) {
        if (rel.rfind("pkg://", 0) == 0) {
            if (!pkg_index) pkg_index = read_package_index();
            auto resolved = resolve_pkg_uri(*pkg_index, rel, "trees", err);
            return resolved ? *resolved : std::string();
        }
        std::error_code ec;
        const fs::path primary = (fs::path(graphs_dir) / rel).lexically_normal();
        if (fs::is_regular_file(primary, ec)) return primary.string();
        // Installed package layout: graphs/trees/foo.tree.yaml is installed at share/<pkg>/trees/foo.tree.yaml
        if (rel.rfind("trees/", 0) == 0) {
            const fs::path installed =
                (fs::path(graphs_dir).parent_path() / "trees" / rel.substr(6)).lexically_normal();
            if (fs::is_regular_file(installed, ec)) return installed.string();
        }
        return primary.string();
    }
    std::map<std::string, std::shared_ptr<const TreeSpec>> done;  // parsed without errors
    std::set<std::string> failed;                                 // parsed, with errors (reported once)
    std::vector<std::string> stack;                               // files being parsed (SubTree cycles)
    TreeFileResult out;
};

class TreeParser : public internal::YamlReader {
public:
    TreeParser(Shared& sh, const std::string& rel)
        : YamlReader(rel.rfind("pkg://", 0) == 0 ? rel : ("graphs/" + rel), rel), sh_(sh), rel_(rel) {}

    // The parsed tree, null when it (or a SubTree) has errors
    std::shared_ptr<const TreeSpec> run(const std::string& text) {
        auto t = std::make_shared<TreeSpec>();
        t->path = rel_;
        std::string derr;
        const std::string dp = sh_.disk_path(rel_, derr);
        t->file = dp.empty() ? rel_ : dp;
        t->sha256 = internal::sha256_hex(text);
        t->text = text;
        YAML::Node root;
        try {
            root = YAML::Load(text);
        } catch (const YAML::ParserException& e) {
            error_at(e.mark, e.msg);
            return finish(nullptr);
        }
        if (!root.IsMap()) {
            error(root,
                  "a tree file is a YAML mapping (version, inputs, outputs, resources, blackboard, tick, sync, root)");
            return finish(nullptr);
        }
        bool has_version = false, has_root = false;
        std::optional<YAML::Node> sync_at;
        for (const auto& [k, v] :
             entries(root, "the tree file",
                     {"version", "inputs", "outputs", "resources", "blackboard", "tick", "sync", "root"})) {
            if (k == "version") {
                has_version = true;
                if (auto n = integer(v, "version"))
                    if (*n != 1)
                        error(v, "version " + std::to_string(*n) + " is not supported; this fw reads version 1");
            } else if (k == "inputs") {
                inputs(v, *t);
            } else if (k == "outputs") {
                ports(v, "outputs", t->outputs, false);
            } else if (k == "resources") {
                ports(v, "resources", t->resources, false);
            } else if (k == "blackboard") {
                ports(v, "blackboard", t->blackboard, true);
            } else if (k == "tick") {
                root_only(*t, "tick", v);
                for (const auto& [tk, tv] : entries(v, "tick", {"period"}))
                    if (auto d = duration(tv, "tick period")) {
                        if (d->count() <= 0) error(tv, "tick period must be greater than 0");
                        else t->tick_period = *d;
                    }
                if (v.IsMap() && !v["period"]) error(v, "tick needs a period (tick: { period: 100ms })");
            } else if (k == "sync") {
                root_only(*t, "sync", v);
                sync_at = v;
                sync(v, *t);
            } else if (k == "root") {
                has_root = true;
                node(v, t->root);
            }
        }
        if (!has_version) error(root, "version is required (version: 1)");
        if (!has_root) error(root, "root is required: the tree's root node (root: { Sequence: { children: [...] } })");
        names(*t);
        const auto syncs = std::count_if(t->inputs.begin(), t->inputs.end(),
                                         [](const TreePort& p) { return p.mode == TreeInputMode::sync; });
        if (syncs == 1)
            for (const auto& p : t->inputs)
                if (p.mode == TreeInputMode::sync)
                    error_line(p.line, p.column,
                               "input '" + p.name +
                                   "' is the only sync input; a sync group has at least 2 "
                                   "inputs (use trigger for one)");
        if (syncs > 0 && !sync_at)
            error(root,
                  "the tree has sync inputs, so it needs sync: { slop: <duration> } or sync: { exact: true } "
                  "(how close their stamps must be)");
        if (syncs == 0 && sync_at) error(*sync_at, "sync: applies to a tree with sync inputs, and this one has none");
        return finish(errors_.empty() ? std::shared_ptr<const TreeSpec>(t) : nullptr);
    }

private:
    Shared& sh_;
    std::string rel_;

    std::shared_ptr<const TreeSpec> finish(std::shared_ptr<const TreeSpec> t) {
        auto& o = sh_.out;
        o.errors.insert(o.errors.end(), errors_.begin(), errors_.end());
        o.warnings.insert(o.warnings.end(), warnings_.begin(), warnings_.end());
        o.diagnostics.insert(o.diagnostics.end(), diagnostics_.begin(), diagnostics_.end());
        return t;
    }

    void error_line(int line, int column, const std::string& msg) {
        YAML::Mark m;
        m.line = line - 1;
        m.column = column - 1;
        error_at(m, msg);
    }

    static std::pair<int, int> pos(const YAML::Node& n) {
        const auto m = n.Mark();
        return {m.line + 1, m.column + 1};
    }

    void root_only(TreeSpec& t, const std::string& what, const YAML::Node& at) {
        t.root_only.emplace_back(what, pos(at));
    }

    // A key, an output, a resource or an input name: an identifier, not the built-in output's
    bool key_name(const YAML::Node& at, const std::string& name, const std::string& what) {
        if (!identifier(name)) {
            error(at, what + " '" + name + "': names are letters, digits and _, starting with a letter");
            return false;
        }
        if (name == "status") {
            error(at, what +
                          " 'status': status is the behavior block's built-in output (the root's result); "
                          "choose another name");
            return false;
        }
        return true;
    }

    void inputs(const YAML::Node& n, TreeSpec& t) {
        for (const auto& [name, v] : entries(n, "inputs", all_keys(n))) {
            const std::string what = "input '" + name + "'";
            TreePort p;
            p.name = name;
            std::tie(p.line, p.column) = pos(v);
            if (!key_name(v, name, "input")) continue;
            bool has_type = false;
            std::optional<YAML::Node> queue_at, init_at;
            for (const auto& [k, x] : entries(v, what, {"type", "mode", "queue", "init"})) {
                if (k == "type") {
                    if (auto s = scalar(x, what + " type")) {
                        p.type = *s;
                        has_type = true;
                    }
                } else if (k == "mode") {
                    root_only(t, "mode", x);
                    if (auto s = choice(x, what + " mode", {"latest", "trigger", "sync", "wake"}))
                        p.mode = *s == "latest"    ? TreeInputMode::latest
                                 : *s == "trigger" ? TreeInputMode::trigger
                                 : *s == "sync"    ? TreeInputMode::sync
                                                   : TreeInputMode::wake;
                } else if (k == "queue") {
                    root_only(t, "queue", x);
                    queue_at = x;
                    if (auto q = queue_value(x, what + " queue"))
                        p.queue = QueueSpec{q->depth, q->policy.value_or(QueuePolicy::drop_oldest)};
                } else {
                    init_at = x;
                    p.init = internal::param_node(x);
                }
            }
            if (!has_type && v.IsMap()) error(v, what + " needs a type (a type ID, as fw manifest lists it)");
            const bool queued = p.mode == TreeInputMode::trigger || p.mode == TreeInputMode::wake;
            if (queued && !queue_at)
                error(v,
                      what + " is " + (p.mode == TreeInputMode::trigger ? "trigger" : "wake") +
                          ", so it needs a queue (queue: { depth: 4, policy: drop_oldest }): each item ticks the tree, "
                          "and the framework does not choose how many may wait");
            if (!queued && queue_at)
                error(*queue_at, what +
                                     ": queue applies to trigger and wake inputs (a latest input keeps its last value; "
                                     "a sync group pairs its items)");
            if (init_at && p.mode != TreeInputMode::latest)
                error(*init_at, what +
                                    ": init applies to latest inputs (a trigger, sync or wake input's value is what "
                                    "arrived; init would make one up)");
            t.inputs.push_back(std::move(p));
        }
    }

    void ports(const YAML::Node& n, const std::string& section, std::vector<TreePort>& out, bool with_init) {
        const std::string one = section == "blackboard" ? "key" : section == "outputs" ? "output" : "resource";
        for (const auto& [name, v] : entries(n, section, all_keys(n))) {
            const std::string what = one + " '" + name + "'";
            TreePort p;
            p.name = name;
            std::tie(p.line, p.column) = pos(v);
            if (!key_name(v, name, one)) continue;
            bool has_type = false;
            std::vector<std::string> known = {"type"};
            if (with_init) known.push_back("init");
            for (const auto& [k, x] : entries(v, what, known)) {
                if (k == "type") {
                    if (auto s = scalar(x, what + " type")) {
                        p.type = *s;
                        has_type = true;
                    }
                } else {
                    p.init = internal::param_node(x);
                }
            }
            if (!has_type && v.IsMap()) error(v, what + " needs a type (a type ID, as fw manifest lists it)");
            out.push_back(std::move(p));
        }
    }

    void sync(const YAML::Node& n, TreeSpec& t) {
        t.has_sync = true;
        bool any = false;
        for (const auto& [k, x] : entries(n, "sync", {"slop", "exact"})) {
            any = true;
            if (k == "slop") {
                if (auto d = duration(x, "sync slop")) {
                    if (d->count() <= 0) error(x, "sync slop must be greater than 0");
                    else t.sync_slop = *d;
                }
            } else if (auto b = boolean(x, "sync exact")) {
                t.sync_exact = *b;
                if (!*b)
                    error(x,
                          "sync exact: false says nothing; write sync: { slop: <duration> } for an approximate group");
            }
        }
        if (n.IsMap() && n["slop"] && n["exact"]) error(n, "sync sets both slop and exact; choose one");
        else if (n.IsMap() && !any) error(n, "sync needs slop: <duration> or exact: true");
    }

    // ---- nodes ----
    // A value: "{key}" or a literal
    TreeValue value(const YAML::Node& x, const std::string& what) {
        TreeValue v;
        std::tie(v.line, v.column) = pos(x);
        if (x.IsScalar()) {
            const std::string s = x.Scalar();
            if (s.size() >= 2 && s.front() == '{' && s.back() == '}') {
                v.is_key = true;
                v.key = s.substr(1, s.size() - 2);
                if (!identifier(v.key))
                    error(x, what + ": '" + s +
                                 "' names a blackboard key, and key names are letters, digits and _, "
                                 "starting with a letter");
                else if (v.key == "status")
                    error(x, what + ": 'status' is the behavior block's built-in output, not a key");
                return v;
            }
        }
        v.literal = internal::param_node(x);
        return v;
    }

    std::optional<std::int64_t> count(const YAML::Node& x, const std::string& what, std::optional<long long> min) {
        if (auto i = integer(x, what, min)) return *i;
        return std::nullopt;
    }

    std::optional<Duration> tree_duration(const YAML::Node& x, const std::string& what) {
        if (x.IsScalar() && x.Scalar() == "0") return Duration(0);  // "no time": needs no unit
        auto d = duration(x, what);
        if (d && d->count() < 0) {
            error(x, what + " must not be negative");
            return std::nullopt;
        }
        return d;
    }

    // A plain key name (entry, output_key: as BT.CPP, without braces)
    std::string plain_key(const YAML::Node& x, const std::string& what, TreeNode& t) {
        auto s = scalar(x, what);
        if (!s) return {};
        std::tie(t.key_line, t.key_column) = pos(x);
        if (s->size() >= 2 && s->front() == '{' && s->back() == '}') {
            error(x, what + " names the key itself: write " + s->substr(1, s->size() - 2) + ", without braces");
            return {};
        }
        if (!identifier(*s)) {
            error(x, what + ": '" + *s + "' is no key name (letters, digits and _, starting with a letter)");
            return {};
        }
        if (*s == "status") {
            error(x, what + ": 'status' is the behavior block's built-in output, not a key");
            return {};
        }
        return *s;
    }

    void node(const YAML::Node& n, TreeNode& t) {
        std::tie(t.line, t.column) = pos(n);
        if (!n.IsMap() || n.size() != 1) {
            error(n,
                  "a node is written { <kind>: { ... } }, one kind per node (e.g. { Sequence: { children: [...] } })");
            return;
        }
        const auto kv = *n.begin();
        t.kind = kv.first.Scalar();
        std::tie(t.line, t.column) = pos(kv.first);
        const YAML::Node body = kv.second;
        const Builtin* b = find_builtin(t.kind);
        t.builtin = b != nullptr;
        t.cls = b ? b->cls : TreeNodeClass::leaf;
        const std::string what = "node " + t.kind;
        if (!body.IsNull() && !body.IsMap()) {
            error(body, what + ": its settings are a mapping ({ name: ..., ... }), or nothing");
            return;
        }
        if (!identifier(t.kind)) {
            error(kv.first, "'" + t.kind + "' is no node kind (a built-in node or a BT algorithm's name)");
            return;
        }
        std::vector<std::string> known = {"name"};
        if (b) {
            known.insert(known.end(), b->params.begin(), b->params.end());
            if (t.cls == TreeNodeClass::control) known.push_back("children");
            if (t.cls == TreeNodeClass::decorator) known.push_back("child");
        }
        std::optional<YAML::Node> children, child;
        std::set<std::string> written;
        if (body.IsMap()) {
            const auto items = b && t.cls != TreeNodeClass::subtree ? entries(body, what, known)
                                                                    : entries(body, what, all_keys(body));
            for (const auto& [k, x] : items) {
                written.insert(k);
                if (k == "name") {
                    if (auto s = scalar(x, what + " name")) {
                        if (!identifier(*s))
                            error(x, what + ": instance name '" + *s +
                                         "' is letters, digits and _, starting with a "
                                         "letter (it names the node's statistics and taps)");
                        else t.name = *s;
                    }
                } else if (k == "children") {
                    children = x;
                } else if (k == "child") {
                    child = x;
                } else if (!b) {  // a BT algorithm: its ports (checked with its descriptor)
                    t.ports.emplace_back(k, value(x, what + " " + k));
                } else if (t.cls == TreeNodeClass::subtree) {
                    if (k == "tree") {
                        if (auto s = scalar(x, what + " tree")) {
                            if (auto why = path_problem(*s); !why.empty())
                                error(x, what + " tree '" + *s + "': " + why);
                            else t.tree_path = in_package(*s);
                        }
                    } else {
                        t.ports.emplace_back(k, value(x, what + " " + k));
                    }
                } else {
                    param(k, x, t, what);
                }
            }
        }
        if (!b) {
            if (body.IsMap())
                for (const auto& kv2 : body) {
                    const std::string k = kv2.first.Scalar();
                    if (k != "child" && k != "children") continue;
                    std::string hint;
                    std::vector<std::string> names = builtin_tree_nodes();
                    if (auto c = detail::closest_name(t.kind, names); !c.empty()) hint = " (did you mean '" + c + "'?)";
                    error(kv2.first, "'" + t.kind +
                                         "' is not a built-in node, so it is a leaf (a BT algorithm), and a "
                                         "leaf has no " +
                                         k + hint);
                }
            return;
        }
        for (const auto& p : b->params) {
            if (internal::param_info(p).required && !written.count(p)) error(n, what + " needs " + p);
        }
        if (t.cls == TreeNodeClass::subtree) {
            for (const auto* c : {&children, &child})
                if (*c) error(**c, "a SubTree has no child or children: its children are in the tree file it names");
            if (!written.count("tree"))
                error(n, what + " needs tree: <file> (relative to graphs/, e.g. trees/approach.tree.yaml)");
            else if (!t.tree_path.empty()) subtree(t, body["tree"]);
            return;
        }
        if (t.cls == TreeNodeClass::decorator) {
            if (!child) error(n, what + " is a decorator and needs one child (child: { <kind>: { ... } })");
            else if (child->IsSequence())
                error(*child, what + ": child is one node; a list of children belongs to a control node");
            else {
                t.children.emplace_back();
                node(*child, t.children.back());
            }
            return;
        }
        if (t.cls == TreeNodeClass::control) {
            if (!children) {
                error(n, what + " is a control node and needs children (children: [ ... ])");
                return;
            }
            if (!children->IsSequence() || children->size() == 0) {
                error(*children, what + ": children is a list of at least one node");
                return;
            }
            for (const auto& c : *children) {
                t.children.emplace_back();
                node(c, t.children.back());
            }
            const auto nc = t.children.size();
            const auto lim = internal::child_limits(*b);
            const bool fits = static_cast<int>(nc) >= lim.min && (lim.max < 0 || static_cast<int>(nc) <= lim.max);
            if (!fits && (t.kind == "IfThenElse" || t.kind == "WhileDoElse"))
                error(*children,
                      what + " has 2 or 3 children (condition, then, optional else), not " + std::to_string(nc));
            else if (!fits && t.kind.rfind("Switch", 0) == 0)
                error(*children, what + " has " + std::to_string(lim.min) +
                                     " children (one per case, then the "
                                     "default), not " +
                                     std::to_string(nc));
            if (t.kind == "Parallel") {
                auto eff = [&](std::int64_t v) { return v < 0 ? static_cast<std::int64_t>(nc) + v + 1 : v; };
                for (const auto& [p, v] : {std::make_pair("success_count", t.success_count),
                                           std::make_pair("failure_count", t.failure_count)})
                    if (eff(v) < 1 || eff(v) > static_cast<std::int64_t>(nc))
                        error(body[p] ? body[p] : n, what + " " + p + " " + std::to_string(v) +
                                                         " cannot be met by its " + std::to_string(nc) +
                                                         " children (-1: all of them, -2: all but one)");
            }
            if (t.kind == "ParallelAll") {
                const auto v = t.max_failures < 0 ? static_cast<std::int64_t>(nc) + t.max_failures + 1 : t.max_failures;
                if (v < 1 || v > static_cast<std::int64_t>(nc))
                    error(body["max_failures"] ? body["max_failures"] : n,
                          what + " max_failures " + std::to_string(t.max_failures) + " cannot be met by its " +
                              std::to_string(nc) + " children");
            }
        }
    }

    void param(const std::string& k, const YAML::Node& x, TreeNode& t, const std::string& what) {
        const std::string pw = what + " " + k;
        if (k == "num_cycles" || k == "num_attempts") {
            if (auto i = count(x, pw, -1)) t.count = *i;
        } else if (k == "success_count") {
            if (auto i = count(x, pw, std::nullopt)) t.success_count = *i;
        } else if (k == "failure_count") {
            if (auto i = count(x, pw, std::nullopt)) t.failure_count = *i;
        } else if (k == "max_failures") {
            if (auto i = count(x, pw, std::nullopt)) t.max_failures = *i;
        } else if (k == "duration" || k == "delay") {
            if (auto d = tree_duration(x, pw)) t.duration = *d;
        } else if (k == "then_skip") {
            if (auto b = boolean(x, pw)) t.then_skip = *b;
        } else if (k == "entry" || k == "output_key") {
            t.key = plain_key(x, pw, t);
        } else if (k == "variable") {
            auto v = value(x, pw);
            if (!v.is_key) {
                error(x, pw + " names the key it switches on: variable: \"{key}\"");
                return;
            }
            t.key = v.key;
            t.key_line = v.line;
            t.key_column = v.column;
        } else if (k == "value") {
            t.value = value(x, pw);
        } else if (k.rfind("case_", 0) == 0) {
            auto v = value(x, pw);
            if (v.is_key) {
                error(x, pw + " is a value of the variable's type, not a key");
                return;
            }
            const auto i = static_cast<std::size_t>(std::stoul(k.substr(5)));
            if (t.cases.size() < i) t.cases.resize(i);
            t.cases[i - 1] = std::move(v);
        }
    }

    // A tree of an installed package (pkg://<pkg>/...) names its SubTrees as its project did, relative to graphs/:
    // they are the package's too (graphs/trees/x.tree.yaml is installed at pkg://<pkg>/x.tree.yaml)
    std::string in_package(const std::string& path) const {
        if (rel_.rfind("pkg://", 0) != 0 || path.rfind("pkg://", 0) == 0) return path;
        const std::string pkg = rel_.substr(6, rel_.find('/', 6) - 6);
        const std::string trees = "trees/";
        return "pkg://" + pkg + "/" + (path.rfind(trees, 0) == 0 ? path.substr(trees.size()) : path);
    }

    void subtree(TreeNode& t, const YAML::Node& at) {
        auto& st = sh_.stack;
        if (auto it = std::find(st.begin(), st.end(), t.tree_path); it != st.end()) {
            error(at, "SubTree '" + t.tree_path + "' refers back to a tree that contains it: " +
                          chain_text(st, static_cast<std::size_t>(it - st.begin()), t.tree_path));
            return;
        }
        if (auto it = sh_.done.find(t.tree_path); it != sh_.done.end()) {
            t.subtree = it->second;
            return;
        }
        if (!sh_.failed.count(t.tree_path)) {
            std::string derr;
            const std::string file = sh_.disk_path(t.tree_path, derr);
            if (!sh_.text_of(t.tree_path) && (file.empty() || !std::ifstream(file, std::ios::binary))) {
                error(at, "SubTree '" + t.tree_path + "': " + (derr.empty() ? ("cannot read " + file) : derr));
                return;
            }
            if ((t.subtree = parse(sh_, t.tree_path))) return;
        }
        // Its errors are reported in its own file; the parent's node says so, for the parent's page
        note(at, "SubTree '" + t.tree_path + "' has errors; they are reported in that file");
    }

    // Instance names: written ones are kept (unique), the others numbered from their kind in preorder
    void names(TreeSpec& t) {
        std::set<std::string> taken;
        std::function<void(TreeNode&)> written = [&](TreeNode& n) {
            if (!n.name.empty() && !taken.insert(n.name).second)
                error_line(n.line, n.column,
                           "node instance name '" + n.name +
                               "' is used twice in this tree file; "
                               "instance names are unique in a tree");
            for (auto& c : n.children) written(c);
        };
        std::function<void(TreeNode&)> number = [&](TreeNode& n) {
            if (n.name.empty() && !n.kind.empty()) {
                std::string name = n.kind;
                for (int i = 2; taken.count(name); ++i) name = n.kind + "_" + std::to_string(i);
                taken.insert(name);
                n.name = name;
            }
            for (auto& c : n.children) number(c);
        };
        written(t.root);
        number(t.root);
    }

public:
    static std::shared_ptr<const TreeSpec> parse(Shared& sh, const std::string& rel,
                                                 const std::string* text = nullptr) {
        std::string body;
        if (!text) text = sh.text_of(rel);
        if (text) {
            body = *text;
        } else {
            std::string derr;
            const std::string file = sh.disk_path(rel, derr);
            std::ifstream f(file, std::ios::binary);
            if (!f) return nullptr;  // the caller reports it where the file is named
            std::stringstream ss;
            ss << f.rdbuf();
            body = ss.str();
        }
        sh.stack.push_back(rel);
        TreeParser p(sh, rel);
        auto t = p.run(body);
        sh.stack.pop_back();
        if (t) sh.done[rel] = t;
        else sh.failed.insert(rel);
        return t;
    }
};

TreeFileResult run(const std::string& graphs_dir, const std::string& path, const std::string* text,
                   const TreeTexts* unsaved) {
    Shared sh;
    sh.graphs_dir = graphs_dir;
    sh.unsaved = unsaved;
    if (!text) text = sh.text_of(path);
    if (auto why = path_problem(path); !why.empty()) {
        sh.out.errors.push_back(path + ": " + why);
        sh.out.diagnostics.push_back({Severity::error, sh.out.errors.back(), {}, 0, 0, path});
        return std::move(sh.out);
    }
    if (!text) {
        std::string derr;
        const std::string file = sh.disk_path(path, derr);
        std::ifstream f(file, std::ios::binary);
        if (!f) {
            sh.out.errors.push_back(derr.empty() ? (file + ": cannot read the tree file") : derr);
            sh.out.diagnostics.push_back({Severity::error, sh.out.errors.back(), {}, 0, 0, path});
            return std::move(sh.out);
        }
    }
    auto t = TreeParser::parse(sh, path, text);
    if (sh.out.errors.empty()) sh.out.tree = t;
    return std::move(sh.out);
}

}  // namespace

TreeFileResult parse_tree_file(const std::string& graphs_dir, const std::string& path, const TreeTexts& unsaved) {
    return run(graphs_dir, path, nullptr, &unsaved);
}

TreeFileResult parse_tree_text(const std::string& text, const std::string& graphs_dir, const std::string& path) {
    return run(graphs_dir, path, &text, nullptr);
}

}  // namespace fw
