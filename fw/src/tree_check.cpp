// Load-time checks of behavior blocks and the descriptor each gets from its tree's interface.

#include <algorithm>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <set>
#include <tuple>

#include "fw/bt_msgs.hpp"
#include "fw/detail/wire_codec.hpp"
#include "fw/literal.hpp"
#include "fw/registry.hpp"
#include "fw/tree_file.hpp"
#include "bt_plan.hpp"
#include "model.hpp"
#include "tree_nodes.hpp"

namespace fw::internal {
namespace {

// What the registry knows of a type: a port that has it (its .msg form, codec, view, parameters, resource ops)
struct TypeEntry {
    TypeId id;
    const InputPortDesc* in = nullptr;
    const OutputPortDesc* out = nullptr;
    const ResourcePortDesc* res = nullptr;
    const ParamsSchema* params = nullptr;
};

class Types {
public:
    Types() {
        auto& r = Registry::instance();
        for (TypeId t : {type_id<bool>(), type_id<std::int32_t>(), type_id<std::int64_t>(), type_id<float>(),
                         type_id<double>(), type_id<std::string>()})
            entry(t);
        for (TypeId t : r.enum_types()) entry(t);
        for (const auto& name : r.names()) {
            const auto* d = r.find(name);
            if (!d) continue;
            for (const auto& p : d->inputs) {
                if (p.generic) continue;
                auto& e = entry(p.type);
                if (!e.in) e.in = &p;
                if (!e.params) e.params = p.params;
            }
            for (const auto& p : d->outputs) {
                if (p.generic) continue;
                auto& e = entry(p.type);
                if (!e.out) e.out = &p;
                if (!e.params) e.params = p.params;
            }
            for (const auto& p : d->resources) {
                auto& e = entry(p.type);
                if (!e.res) e.res = &p;
            }
        }
    }
    const TypeEntry* find(const std::string& name) const {
        auto it = by_name_.find(name);
        return it == by_name_.end() ? nullptr : &it->second;
    }
    std::vector<std::string> names() const {
        std::vector<std::string> r;
        for (const auto& [n, e] : by_name_) r.push_back(n);
        return r;
    }

private:
    std::map<std::string, TypeEntry> by_name_;
    TypeEntry& entry(TypeId t) {
        auto& e = by_name_[std::string(t)];
        if (e.id.empty()) e.id = t;
        return e;
    }
};

// One blackboard key's storage: a SubTree's interface key is an alias of its parent's
struct Slot {
    std::string name;  // as the tree that owns it writes it (SubTree keys: instance/key)
    TypeId type;
    std::string type_from;  // where its type comes from, for messages
    const ParamsSchema* params = nullptr;
    bool declared = false;  // inputs, outputs, blackboard, or a SubTree's interface key it owns
    bool written = false;   // something writes it (a leaf, SetBlackboard, the graph for inputs, a literal, init)
    bool used = false;
    std::shared_ptr<const void> init;  // its value at activate (inputs / blackboard init, a SubTree node's literal)
};

struct Use {
    std::size_t slot;
    TypeId type;  // empty: untyped (Switch variable, SetBlackboard)
    const ParamsSchema* params = nullptr;
    bool write = false;
    bool read = false;
    bool required = false;  // a const T& / Msg<T> input: a tick without a value fails
    std::string who;        // node.port, for messages
    std::string file;
    std::string node;
    int line = 0, column = 0;
};

struct Scope {
    const TreeSpec* spec = nullptr;
    std::string prefix;  // node names: instance path of the SubTree ("approach/")
    std::map<std::string, std::size_t> keys;
    std::map<std::string, std::size_t> resources;  // name -> root resource
    std::set<std::string> inputs;                  // read-only in this tree
};

struct RootResource {
    std::string name;
    TypeId type;
    const ResourcePortDesc* port = nullptr;  // the first leaf port using it
    bool write = false;
};

BtNode node_kind(const TreeNode& n) {
    if (!n.builtin) return BtNode::leaf;
    if (n.kind.rfind("Switch", 0) == 0) return BtNode::switch_n;
    static const std::map<std::string, BtNode> kinds = {
        {"Sequence", BtNode::sequence},
        {"AsyncSequence", BtNode::async_sequence},
        {"SequenceWithMemory", BtNode::sequence_with_memory},
        {"ReactiveSequence", BtNode::reactive_sequence},
        {"Fallback", BtNode::fallback},
        {"AsyncFallback", BtNode::async_fallback},
        {"ReactiveFallback", BtNode::reactive_fallback},
        {"Parallel", BtNode::parallel},
        {"ParallelAll", BtNode::parallel_all},
        {"IfThenElse", BtNode::if_then_else},
        {"WhileDoElse", BtNode::while_do_else},
        {"Inverter", BtNode::inverter},
        {"ForceSuccess", BtNode::force_success},
        {"ForceFailure", BtNode::force_failure},
        {"Repeat", BtNode::repeat},
        {"RetryUntilSuccessful", BtNode::retry},
        {"KeepRunningUntilFailure", BtNode::keep_running},
        {"Timeout", BtNode::timeout},
        {"Delay", BtNode::delay},
        {"RunOnce", BtNode::run_once},
        {"SkipUnlessUpdated", BtNode::skip_unless_updated},
        {"WaitValueUpdate", BtNode::wait_value_update},
        {"SubTree", BtNode::subtree},
        {"AlwaysSuccess", BtNode::always_success},
        {"AlwaysFailure", BtNode::always_failure},
        {"Sleep", BtNode::sleep},
        {"SetBlackboard", BtNode::set_blackboard},
    };
    return kinds.at(n.kind);
}

class Checker {
public:
    Checker(const Types& types, LoadReport& report, std::vector<std::string> blocks)
        : types_(types), report_(report), blocks_(std::move(blocks)) {}

    std::shared_ptr<const BlockDescriptor> run(const TreeSpec& t) {
        const std::size_t errors = report_.errors.size();
        Scope root;
        root.spec = &t;
        declare(root, t, true);
        for (std::size_t i = 0; i < t.resources.size(); ++i) {
            const auto& r = t.resources[i];
            const auto* e = type(r.type, t.path, r.line, r.column, "resource '" + r.name + "'", true);
            res_.push_back({r.name, e ? e->id : TypeId{}, nullptr, false});
            root.resources[r.name] = i;
        }
        visit(root, t.root);
        types_and_readers();
        for (auto& [scope, node, me] : builtins_) builtin(*scope, *node, me);
        // Each tree file's keys and their types, for the editor (fw check --json); a SubTree used twice has the same
        keys_of(root);
        for (const auto& s : scopes_) keys_of(s);
        // A tick source
        const bool ticks = t.tick_period || std::any_of(t.inputs.begin(), t.inputs.end(), [](const TreePort& p) {
                               return p.mode != TreeInputMode::latest;
                           });
        if (!ticks)
            error(t.path, t.root.line, t.root.column, {}, {},
                  "the tree has no tick source: give it a trigger, sync or wake input, or tick: "
                  "{ period: <duration> }");
        if (report_.errors.size() != errors) return nullptr;
        finish_plan(t, root);
        return descriptor(t);
    }

    // The compiled tree; set when run() returned a descriptor
    std::shared_ptr<const TreePlan> plan() const { return plan_; }

private:
    const Types& types_;
    LoadReport& report_;
    std::vector<std::string> blocks_;
    std::deque<Slot> slots_;
    std::vector<Use> uses_;
    std::vector<RootResource> res_;
    std::vector<std::tuple<Scope*, const TreeNode*, std::size_t>> builtins_;  // checked once the keys' types are known
    std::shared_ptr<TreePlan> plan_ = std::make_shared<TreePlan>();
    std::deque<Scope> scopes_;     // SubTrees' scopes (builtins_ point into them)
    std::set<std::string> noted_;  // SubTree files told their root-only keys do nothing
    std::size_t threads_ = 1;
    std::map<std::size_t, std::shared_ptr<const void>> init_;  // root input -> its decoded init

    std::set<std::string> said_;  // a SubTree used twice says each problem once

    void diag(Severity s, const std::string& file, int line, int column, const std::string& node,
              const std::string& key, const std::string& msg) {
        if (!said_.insert(file + ":" + std::to_string(line) + ":" + std::to_string(column) + msg).second) return;
        Diagnostic d;
        d.severity = s;
        d.message = "graphs/" + file +
                    (line ? ":" + std::to_string(line) + ":" + std::to_string(column) : std::string()) + ": " + msg;
        d.where.blocks = blocks_;
        d.where.tree = file;
        if (!node.empty()) d.where.nodes.push_back(node);
        if (!key.empty()) d.where.keys.push_back(key);
        d.line = line;
        d.column = column;
        d.file = file;
        report_.add(std::move(d));
    }
    void error(const std::string& file, int line, int column, const std::string& node, const std::string& key,
               const std::string& msg) {
        diag(Severity::error, file, line, column, node, key, msg);
    }

    const TypeEntry* type(const std::string& name, const std::string& file, int line, int column,
                          const std::string& what, bool resource = false) {
        const auto* e = types_.find(name);
        if (e && (!resource || e->res)) return e;
        std::string msg = what + ": no registered " + std::string(resource ? "resource " : "") + "type '" + name + "'";
        if (auto c = detail::closest_name(name, types_.names()); !c.empty()) msg += "; did you mean '" + c + "'?";
        else msg += " (types are named by their ID, as fw manifest lists them)";
        error(file, line, column, {}, name, msg);
        return nullptr;
    }

    void keys_of(const Scope& s) {
        auto& m = report_.tree_keys[s.spec->path];
        for (const auto& [name, slot] : s.keys) m.emplace(name, std::string(slots_[slot].type));
    }

    std::size_t new_slot(std::string name) {
        slots_.push_back({});
        slots_.back().name = std::move(name);
        return slots_.size() - 1;
    }

    // A tree's own keys: inputs, outputs, blackboard. A SubTree's interface keys are set up by its node.
    void declare(Scope& s, const TreeSpec& t, bool root) {
        std::map<std::string, std::string> seen;  // key -> section
        auto key = [&](const TreePort& p, const char* section, bool written, bool interface) {
            if (auto it = seen.find(p.name); it != seen.end()) {
                error(t.path, p.line, p.column, {}, p.name,
                      "key '" + p.name + "' is declared in " + it->second + " and in " + section +
                          "; the names of inputs, outputs and blackboard keys "
                          "are the tree's keys, one each");
                return;
            }
            seen[p.name] = section;
            const auto* e = type(p.type, t.path, p.line, p.column, std::string(section) + " '" + p.name + "'");
            std::shared_ptr<const void> init;
            if (e && p.init) init = literal(*e, *p.init, t.path, {}, "the init of '" + p.name + "'");
            if (interface && !root) return;  // aliased or made by the SubTree node
            const auto i = new_slot(s.prefix + p.name);
            auto& sl = slots_[i];
            sl.init = init;
            sl.declared = true;
            sl.written = written || p.init.has_value();
            sl.type_from = std::string(section) + " of " + t.path;
            if (e) {
                sl.type = e->id;
                sl.params = e->params;
            }
            s.keys[p.name] = i;
        };
        for (const auto& p : t.inputs) {
            key(p, "inputs", true, true);
            s.inputs.insert(p.name);
        }
        for (const auto& p : t.outputs) key(p, "outputs", false, true);
        for (const auto& p : t.blackboard) key(p, "blackboard", false, false);
        if (root)
            for (std::size_t i = 0; i < t.inputs.size(); ++i)
                if (t.inputs[i].init)
                    if (const auto* e = types_.find(t.inputs[i].type)) {
                        ParamDecoder dec("graphs/" + t.path);
                        if (auto v = decode_literal(e->id, e->params, *t.inputs[i].init, dec)) init_[i] = v;
                    }
    }

    // Decodes a literal of the type; false (reported at the value) when it is none
    std::shared_ptr<const void> literal(const TypeEntry& e, const ParamNode& n, const std::string& file,
                                        const std::string& node, const std::string& what) {
        ParamDecoder dec("graphs/" + file);
        if (auto v = decode_literal(e.id, e.params, n, dec)) return v;
        for (const auto& m : dec.errors()) {
            if (!said_.insert(file + ":" + m + what).second) continue;
            Diagnostic d;
            d.severity = Severity::error;
            d.message = m + " (" + what + ")";
            d.where.blocks = blocks_;
            d.where.tree = file;
            if (!node.empty()) d.where.nodes.push_back(node);
            d.line = n.line;
            d.column = n.column;
            d.file = file;
            report_.add(std::move(d));
        }
        return nullptr;
    }

    std::size_t key_slot(Scope& s, const std::string& key) {
        if (auto it = s.keys.find(key); it != s.keys.end()) return it->second;
        const auto i = new_slot(s.prefix + key);
        s.keys[key] = i;
        return i;
    }

    void use(Scope& s, const std::string& key, Use u) {
        u.slot = key_slot(s, key);
        if (u.write && s.inputs.count(key)) {
            error(u.file, u.line, u.column, u.node, key,
                  u.who + " writes '" + key + "', an input of " + s.spec->path +
                      "; a tree's inputs are read-only inside "
                      "it (their values come from outside)");
            return;
        }
        auto& sl = slots_[u.slot];
        sl.used = true;
        if (u.write) sl.written = true;
        uses_.push_back(std::move(u));
    }

    static std::vector<std::string> port_names(const BlockDescriptor& d) {
        std::vector<std::string> r;
        for (const auto& p : d.inputs) r.push_back(p.name);
        for (const auto& p : d.outputs) r.push_back(p.name);
        for (const auto& p : d.resources) r.push_back(p.name);
        return r;
    }

    // A node of the plan, in preorder; its children are added by the caller
    std::size_t plan_node(const Scope& s, const TreeNode& n) {
        BtPlanNode p;
        p.kind = node_kind(n);
        p.type = n.kind;
        p.path = s.prefix + n.name;
        p.count = n.count;
        p.duration = n.duration.value_or(Duration{0});
        p.success_count = n.success_count;
        p.failure_count = n.failure_count;
        p.max_failures = n.max_failures;
        p.then_skip = n.then_skip;
        plan_->nodes.push_back(std::move(p));
        return plan_->nodes.size() - 1;
    }

    std::size_t visit(Scope& s, const TreeNode& n) {
        const std::string file = s.spec->path;
        const std::string node = s.prefix + n.name;
        const std::size_t me = plan_node(s, n);
        if (n.builtin) {
            if (n.cls == TreeNodeClass::subtree) {
                subtree(s, n, me);
                return me;
            }
            if (n.kind.rfind("Switch", 0) == 0 || n.kind == "SetBlackboard" || n.kind == "SkipUnlessUpdated" ||
                n.kind == "WaitValueUpdate") {
                builtins_.emplace_back(&s, &n, me);
                // SetBlackboard writes, Switch reads: their uses count now (types later)
                if (n.kind == "SetBlackboard" && !n.key.empty())
                    use(s, n.key,
                        {0,
                         {},
                         nullptr,
                         true,
                         false,
                         false,
                         node + ".output_key",
                         file,
                         node,
                         n.key_line,
                         n.key_column});
                if (n.kind == "SetBlackboard" && n.value.is_key)
                    use(s, n.value.key,
                        {0, {}, nullptr, false, true, true, node + ".value", file, node, n.value.line, n.value.column});
                if (n.kind.rfind("Switch", 0) == 0 && !n.key.empty())
                    use(s, n.key,
                        {0, {}, nullptr, false, true, false, node + ".variable", file, node, n.key_line, n.key_column});
            }
            for (const auto& c : n.children) {
                const std::size_t ci = visit(s, c);
                plan_->nodes[me].children.push_back(ci);
            }
            return me;
        }
        leaf(s, n, file, node, me);
        return me;
    }

    void leaf(Scope& s, const TreeNode& n, const std::string& file, const std::string& node, std::size_t me) {
        const auto* d = Registry::instance().find(n.kind);
        if (!d) {
            std::vector<std::string> names = builtin_tree_nodes();
            for (const auto& name : Registry::instance().names())
                if (const auto* x = Registry::instance().find(name); x && x->bt_kind != BtKind::none)
                    names.push_back(name);
            std::string msg = "node '" + n.kind + "' is neither a built-in node nor a registered BT algorithm";
            if (auto c = detail::closest_name(n.kind, names); !c.empty()) msg += "; did you mean '" + c + "'?";
            error(file, n.line, n.column, node, {}, msg);
            return;
        }
        if (d->bt_kind == BtKind::none) {
            error(file, n.line, n.column, node, {},
                  "'" + n.kind +
                      "' is an ordinary block, not a BT algorithm; it goes in "
                      "the graph (a tree's leaves are registered with FW_REGISTER_BT_*)");
            return;
        }
        threads_ = std::max(threads_, d->options.threads);
        {
            auto& p = plan_->nodes[me];
            p.desc = d;
            p.in_slots.assign(d->inputs.size(), kNoSlot);
            p.in_values.resize(d->inputs.size());
            p.out_slots.assign(d->outputs.size(), kNoSlot);
            p.resources.assign(d->resources.size(), kNoSlot);
        }
        auto& plan = plan_->nodes[me];
        auto required = [&](std::size_t i) {
            for (const auto& h : d->handlers)
                if (h.kind == HandlerKind::bt_tick || h.kind == HandlerKind::bt_start ||
                    h.kind == HandlerKind::bt_running)
                    for (const auto& u : h.uses)
                        if (u.input == i && !u.optional) return true;
            return false;
        };
        std::set<std::string> written;
        for (const auto& [port, v] : n.ports) {
            written.insert(port);
            const std::string who = node + "." + port;
            auto in = std::find_if(d->inputs.begin(), d->inputs.end(),
                                   [&](const InputPortDesc& p) { return p.name == port; });
            auto out = std::find_if(d->outputs.begin(), d->outputs.end(),
                                    [&](const OutputPortDesc& p) { return p.name == port; });
            auto rp = std::find_if(d->resources.begin(), d->resources.end(),
                                   [&](const ResourcePortDesc& p) { return p.name == port; });
            if (in != d->inputs.end()) {
                const auto i = static_cast<std::size_t>(in - d->inputs.begin());
                if (v.is_key) {
                    use(s, v.key,
                        {0, in->type, in->params, in->inout, true, required(i) && !in->init, who, file, node, v.line,
                         v.column});
                    plan.in_slots[i] = key_slot(s, v.key);
                } else if (in->inout) {
                    error(file, v.line, v.column, node, {},
                          who +
                              " is an inout port (fw::InOut): it reads and writes a key, "
                              "so it is connected to one (\"{key}\"), not given a value");
                } else {
                    TypeEntry e{in->type, &*in, nullptr, nullptr, in->params};
                    if (auto x = literal(e, v.literal, file, node, who))
                        plan.in_values[i] = AnyMsg{in->type, Time{0}, nullptr, x};
                }
            } else if (out != d->outputs.end()) {
                if (v.is_key) {
                    use(s, v.key, {0, out->type, out->params, true, false, false, who, file, node, v.line, v.column});
                    plan.out_slots[static_cast<std::size_t>(out - d->outputs.begin())] = key_slot(s, v.key);
                } else
                    error(file, v.line, v.column, node, {},
                          who +
                              " is an output: it writes a key (\"{key}\"); a value "
                              "makes no sense there");
            } else if (rp != d->resources.end()) {
                if (!v.is_key) {
                    error(file, v.line, v.column, node, {},
                          who +
                              " is a resource port: name the tree's resource "
                              "(\"{map}\"), or leave it out to use the one of the same name");
                    continue;
                }
                plan.resources[static_cast<std::size_t>(rp - d->resources.begin())] = resource(
                    s, *rp, v.key, file, node, who, v.line, v.column);
            } else {
                std::string msg = "'" + n.kind + "' has no port '" + port + "'";
                if (auto c = detail::closest_name(port, port_names(*d)); !c.empty())
                    msg += "; did you mean '" + c + "'?";
                error(file, v.line, v.column, node, {}, msg);
            }
        }
        for (std::size_t i = 0; i < d->inputs.size(); ++i) {
            const auto& in = d->inputs[i];
            if (written.count(in.name)) continue;
            const std::string who = node + "." + in.name;
            if (in.inout)
                error(file, n.line, n.column, node, {},
                      who +
                          " is an inout port (fw::InOut) and is not connected; connect "
                          "it to the key it reads and writes (" +
                          in.name + ": \"{key}\")");
            else if (in.params) {
                std::string missing;
                for (const auto& f : in.params->fields)
                    if (!f.default_text) missing += (missing.empty() ? "" : ", ") + f.key;
                if (!missing.empty()) {
                    error(file, n.line, n.column, node, {},
                          "parameter port " + who + " is not connected, and " + std::string(in.params->type) +
                              " has fields without DEFAULT (" + missing +
                              "); connect it to a key (an input fed by config://) "
                              "or give its value");
                } else {  // its DEFAULTs, as an unconnected parameter port of the graph
                    ParamNode empty;
                    empty.kind = ParamNode::Kind::map;
                    ParamDecoder dec(who + " (DEFAULTs)");
                    if (auto v = in.params->decode(empty, dec))
                        plan.in_values[i] = AnyMsg{in.type, Time{0}, nullptr, std::move(v)};
                }
            } else if (required(i) && !in.init) {
                error(file, n.line, n.column, node, {},
                      who +
                          " is a const T& input with no INIT, and the tree neither "
                          "connects it nor gives a value: every tick of it would fail; "
                          "connect it (\"{key}\"), give a value, or take it as fw::Optional");
            }
        }
        for (std::size_t r = 0; r < d->resources.size(); ++r) {
            const auto& rp = d->resources[r];
            if (!written.count(rp.name))
                plan.resources[r] = resource(s, rp, rp.name, file, node, node + "." + rp.name, n.line, n.column);
        }
    }

    // The tree's resource the port uses; kNoSlot when there is none (reported)
    std::size_t resource(Scope& s, const ResourcePortDesc& rp, const std::string& name, const std::string& file,
                         const std::string& node, const std::string& who, int line, int column) {
        auto it = s.resources.find(name);
        if (it == s.resources.end()) {
            std::vector<std::string> names;
            for (const auto& [n, r] : s.resources) names.push_back(n);
            std::string msg = who + " uses resource '" + name + "', which " + s.spec->path +
                              " does not declare (resources: " + name + ": { type: " + std::string(rp.type) + " })";
            if (auto c = detail::closest_name(name, names); !c.empty()) msg += "; did you mean '" + c + "'?";
            error(file, line, column, node, {}, msg);
            return kNoSlot;
        }
        auto& r = res_[it->second];
        if (!r.type.empty() && r.type != rp.type) {
            error(file, line, column, node, {},
                  who + " is " + std::string(rp.type) + ", but resource '" + r.name + "' is " + std::string(r.type));
            return kNoSlot;
        }
        if (!r.port) r.port = &rp;
        if (rp.write) r.write = true;
        return it->second;
    }

    void subtree(Scope& s, const TreeNode& n, std::size_t me) {
        const std::string file = s.spec->path;
        const std::string node = s.prefix + n.name;
        if (!n.subtree) return;
        const TreeSpec& t = *n.subtree;
        if (!t.root_only.empty() && noted_.insert(t.path).second)
            for (const auto& [k, p] : t.root_only)
                diag(Severity::info, t.path, p.first, p.second, {}, {},
                     k + " has no effect here: " + t.path + " is used as a SubTree (in " + file +
                         "), and a SubTree's "
                         "ticks come from its parent");
        scopes_.emplace_back();
        Scope& c = scopes_.back();
        c.spec = &t;
        c.prefix = node + "/";
        // Its interface (inputs, outputs, resources) from the node; its blackboard keys, one per instance
        std::set<std::string> written;
        for (const auto& [port, v] : n.ports) {
            written.insert(port);
            const std::string who = node + "." + port;
            auto in = std::find_if(t.inputs.begin(), t.inputs.end(), [&](const TreePort& p) { return p.name == port; });
            auto out = std::find_if(t.outputs.begin(), t.outputs.end(),
                                    [&](const TreePort& p) { return p.name == port; });
            auto rs = std::find_if(t.resources.begin(), t.resources.end(),
                                   [&](const TreePort& p) { return p.name == port; });
            if (rs != t.resources.end()) {
                if (!v.is_key) {
                    error(file, v.line, v.column, node, {},
                          who + " is a resource of " + t.path +
                              ": name the parent's "
                              "resource (\"{map}\"), or leave it out to use the one of the same name");
                    continue;
                }
                sub_resource(s, c, *rs, v.key, file, node, who, v.line, v.column);
                continue;
            }
            if (in == t.inputs.end() && out == t.outputs.end()) {
                std::vector<std::string> names;
                for (const auto* list : {&t.inputs, &t.outputs, &t.resources})
                    for (const auto& p : *list) names.push_back(p.name);
                std::string msg = t.path + " has no input, output or resource '" + port + "'";
                if (auto cn = detail::closest_name(port, names); !cn.empty()) msg += "; did you mean '" + cn + "'?";
                error(file, v.line, v.column, node, {}, msg);
                continue;
            }
            const TreePort& p = in != t.inputs.end() ? *in : *out;
            const auto* e = types_.find(p.type);
            if (v.is_key) {  // an alias of the parent's key
                use(s, v.key,
                    {0, e ? e->id : TypeId{}, e ? e->params : nullptr, out != t.outputs.end(), in != t.inputs.end(),
                     false, who, file, node, v.line, v.column});
                c.keys[port] = key_slot(s, v.key);
            } else if (out != t.outputs.end()) {
                error(file, v.line, v.column, node, {},
                      who + " is an output of " + t.path +
                          ": it writes a key "
                          "(\"{key}\"); a value makes no sense there");
            } else {
                const auto i = new_slot(c.prefix + port);
                slots_[i].declared = slots_[i].written = true;
                slots_[i].type_from = "inputs of " + t.path;
                if (e) {
                    slots_[i].type = e->id;
                    slots_[i].params = e->params;
                    slots_[i].init = literal(*e, v.literal, file, node, who);
                }
                c.keys[port] = i;
            }
        }
        for (const auto* list : {&t.inputs, &t.outputs})
            for (const auto& p : *list) {
                if (written.count(p.name)) continue;
                const auto i = new_slot(c.prefix + p.name);  // the instance's own key
                slots_[i].declared = true;
                slots_[i].written = list == &t.inputs;  // read-only inside, so no writer is expected
                slots_[i].type_from = (list == &t.inputs ? "inputs of " : "outputs of ") + t.path;
                if (const auto* e = types_.find(p.type)) {
                    slots_[i].type = e->id;
                    slots_[i].params = e->params;
                    if (list == &t.inputs && p.init) {  // reported by declare() when it is no value of the type
                        ParamDecoder dec("graphs/" + t.path);
                        slots_[i].init = decode_literal(e->id, e->params, *p.init, dec);
                    }
                }
                c.keys[p.name] = i;
            }
        for (const auto& r : t.resources)
            if (!written.count(r.name))
                sub_resource(s, c, r, r.name, file, node, node + "." + r.name, n.line, n.column);
        declare(c, t, false);
        const std::size_t ci = visit(c, t.root);
        plan_->nodes[me].children.push_back(ci);
    }

    void sub_resource(Scope& parent, Scope& c, const TreePort& r, const std::string& name, const std::string& file,
                      const std::string& node, const std::string& who, int line, int column) {
        auto it = parent.resources.find(name);
        if (it == parent.resources.end()) {
            error(file, line, column, node, {},
                  who + ": " + parent.spec->path + " declares no resource '" + name + "' for it (resources: " + name +
                      ": { type: " + r.type + " })");
            return;
        }
        if (res_[it->second].type != r.type) {
            error(file, line, column, node, {},
                  who + " is " + r.type + ", but resource '" + name + "' is " + std::string(res_[it->second].type));
            return;
        }
        c.resources[r.name] = it->second;
    }

    // Key types and keys nothing writes
    void types_and_readers() {
        for (std::size_t i = 0; i < slots_.size(); ++i) {
            auto& sl = slots_[i];
            if (!sl.type.empty() || sl.declared) continue;
            for (int pass = 0; pass < 2 && sl.type.empty(); ++pass)
                for (const auto& u : uses_)
                    if (u.slot == i && !u.type.empty() && (pass == 1 || u.write)) {
                        sl.type = u.type;
                        sl.params = u.params;
                        sl.type_from = u.who;
                        break;
                    }
        }
        std::set<std::size_t> told;
        for (const auto& u : uses_) {
            const auto& sl = slots_[u.slot];
            if (!u.type.empty() && !sl.type.empty() && u.type != sl.type) {
                error(u.file, u.line, u.column, u.node, sl.name,
                      "key '" + sl.name + "' is " + std::string(sl.type) + " (" + sl.type_from + "), but " + u.who +
                          " is " + std::string(u.type) + "; a key has one type");
                continue;
            }
            if (!u.read || sl.written || sl.declared) continue;
            std::vector<std::string> keys;
            for (const auto& other : slots_)
                if (&other != &sl && (other.written || other.declared)) keys.push_back(other.name);
            std::string hint;
            if (auto c = detail::closest_name(sl.name, keys); !c.empty()) hint = "; did you mean '" + c + "'?";
            if (u.required)
                error(u.file, u.line, u.column, u.node, sl.name,
                      u.who + " reads key '" + sl.name +
                          "', which nothing "
                          "writes or declares, so every tick of it would fail" +
                          hint);
            else if (told.insert(u.slot).second)
                diag(Severity::warning, u.file, u.line, u.column, u.node, sl.name,
                     u.who + " reads key '" + sl.name + "', which nothing writes or declares: it never has a value" +
                         hint);
        }
    }

    void builtin(Scope& s, const TreeNode& n, std::size_t me) {
        const std::string file = s.spec->path;
        const std::string node = s.prefix + n.name;
        auto slot_of = [&](const std::string& key) -> const Slot* {
            auto it = s.keys.find(key);
            return it == s.keys.end() ? nullptr : &slots_[it->second];
        };
        auto& plan = plan_->nodes[me];
        if (auto it = s.keys.find(n.key); !n.key.empty() && it != s.keys.end()) plan.key = it->second;
        if (n.kind == "SkipUnlessUpdated" || n.kind == "WaitValueUpdate") {
            if (!n.key.empty() && !slot_of(n.key)) {
                std::vector<std::string> keys;
                for (const auto& [k, i] : s.keys) keys.push_back(k);
                std::string msg = node + " entry '" + n.key + "' is no key of " + file;
                if (auto c = detail::closest_name(n.key, keys); !c.empty()) msg += "; did you mean '" + c + "'?";
                error(file, n.key_line, n.key_column, node, n.key, msg);
            }
            return;
        }
        if (n.key.empty()) return;  // reported when parsed
        const Slot* sl = slot_of(n.key);
        if (!sl) return;
        if (sl->type.empty()) {
            error(file, n.key_line, n.key_column, node, n.key,
                  "key '" + n.key + "' has no type: declare it (blackboard: " + n.key +
                      ": { type: ... }) or connect it to a leaf's port");
            return;
        }
        const auto* e = types_.find(std::string(sl->type));
        if (!e) return;
        if (n.kind == "SetBlackboard") {
            if (n.value.is_key) {
                if (auto it = s.keys.find(n.value.key); it != s.keys.end()) plan.value_slot = it->second;
                const Slot* from = slot_of(n.value.key);
                if (from && !from->type.empty() && from->type != sl->type)
                    error(file, n.value.line, n.value.column, node, n.value.key,
                          node + " copies '" + n.value.key + "' (" + std::string(from->type) + ") into '" + n.key +
                              "' (" + std::string(sl->type) + "); they must be of one type");
            } else if (auto v = literal(*e, n.value.literal, file, node, node + ".value")) {
                plan.value = AnyMsg{sl->type, Time{0}, nullptr, v};
            }
            return;
        }
        // SwitchN: the variable's type compares its cases
        if (!literal_form(sl->type, sl->params).variable) {
            error(file, n.key_line, n.key_column, node, n.key,
                  node + " switches on '" + n.key + "' (" + std::string(sl->type) +
                      "), which a Switch cannot compare: "
                      "use fw/bool, fw/int32, fw/int64, fw/float32, fw/float64, fw/string or a FW_ENUM type");
            return;
        }
        plan.key_type = sl->type;
        for (std::size_t i = 0; i < n.cases.size(); ++i)
            plan.cases.push_back(
                AnyMsg{sl->type, Time{0}, nullptr,
                       literal(*e, n.cases[i].literal, file, node, node + ".case_" + std::to_string(i + 1))});
    }

    // The plan's keys and the root tree's interface, once everything checked out
    void finish_plan(const TreeSpec& t, const Scope& root) {
        plan_->path = t.path;
        for (const auto& sl : slots_) plan_->slots.push_back({sl.name, sl.type, sl.init, kNoSlot, kNoSlot, {}});
        // A SubTree's interface keys remapped to the parent's have no slot of their own: they are its aliases
        plan_->files.push_back({t.path, t.sha256});
        for (const auto& s : scopes_) {
            for (const auto& [name, k] : s.keys) {
                const std::string full = s.prefix + name;
                auto& sl = plan_->slots[k];
                if (full != sl.name && std::find(sl.aliases.begin(), sl.aliases.end(), full) == sl.aliases.end())
                    sl.aliases.push_back(full);
            }
            const auto have = [&](const BtPlanFile& f) { return f.path == s.spec->path; };
            if (std::none_of(plan_->files.begin(), plan_->files.end(), have))
                plan_->files.push_back({s.spec->path, s.spec->sha256});
        }
        for (std::size_t i = 0; i < t.inputs.size(); ++i) {
            const std::size_t k = root.keys.at(t.inputs[i].name);
            plan_->input_slots.push_back(k);
            plan_->slots[k].input = i;
        }
        for (std::size_t o = 0; o < t.outputs.size(); ++o) {
            const std::size_t k = root.keys.at(t.outputs[o].name);
            plan_->output_slots.push_back(k);
            plan_->slots[k].output = o;
        }
        for (const auto& r : res_) plan_->resources.push_back(r.name);
    }

    std::shared_ptr<const BlockDescriptor> descriptor(const TreeSpec& t) {
        auto d = std::make_shared<BlockDescriptor>();
        d->name = "tree:" + t.path;
        d->kind = BlockKind::behavior;
        d->source_file = t.file;
        for (std::size_t i = 0; i < t.inputs.size(); ++i) {
            const auto& p = t.inputs[i];
            const auto* e = types_.find(p.type);
            InputPortDesc in;
            in.name = p.name;
            in.type = e->id;
            if (e->in) {
                in.wire = e->in->wire;
                in.stamped = e->in->stamped;
                in.codec = e->in->codec;
            } else if (e->out) {
                in.wire = e->out->wire;
                in.stamped = e->out->stamped;
                in.codec = e->out->codec;
            }
            in.params = e->params;
            // wake: latest on the descriptor (R1 / R6 / EOS treat it so); S4 ticks the tree on it
            in.trigger = p.mode == TreeInputMode::trigger ? Trigger::trigger
                         : p.mode == TreeInputMode::sync  ? Trigger::sync
                                                          : Trigger::latest;
            if (p.mode == TreeInputMode::trigger) in.queue = p.queue;
            if (auto it = init_.find(i); it != init_.end()) in.init = AnyMsg{in.type, Time{0}, nullptr, it->second};
            d->inputs.push_back(std::move(in));
        }
        auto add_out = [&](const std::string& name, TypeId type, const TypeEntry* e) {
            OutputPortDesc out;
            out.name = name;
            out.type = type;
            if (e && e->out) {
                out.wire = e->out->wire;
                out.stamped = e->out->stamped;
                out.codec = e->out->codec;
                out.view = e->out->view;
                out.view_codec = e->out->view_codec;
            } else if (e && e->in) {
                out.wire = e->in->wire;
                out.stamped = e->in->stamped;
                out.codec = e->in->codec;
            }
            if (e) out.params = e->params;
            d->outputs.push_back(std::move(out));
        };
        for (const auto& p : t.outputs) {
            const auto* e = types_.find(p.type);
            add_out(p.name, e->id, e);
        }
        {  // the root's result: fw::BtStatus, encoded by fw itself
            const TypeInfo ti = type_info<BtStatus>();
            OutputPortDesc out;
            out.name = "status";
            out.type = ti.id;
            out.wire = ti.wire;
            out.codec = detail::codec_for<BtStatus>();
            d->outputs.push_back(std::move(out));
        }
        for (const auto& r : res_) {
            const auto* e = types_.find(std::string(r.type));
            ResourcePortDesc rp = r.port ? *r.port : *e->res;
            rp.name = r.name;
            rp.write = r.write;
            rp.nonblocking = false;
            d->resources.push_back(std::move(rp));
        }
        HandlerDesc proto;
        proto.kind = HandlerKind::data;
        for (std::size_t i = 0; i < d->inputs.size(); ++i)
            if (d->inputs[i].trigger == Trigger::latest) proto.uses.push_back({i, true});
        for (std::size_t o = 0; o < d->outputs.size(); ++o) proto.emits.push_back(o);
        for (std::size_t r = 0; r < d->resources.size(); ++r) proto.resources.push_back(r);
        std::vector<std::size_t> sync;
        for (std::size_t i = 0; i < d->inputs.size(); ++i) {
            if (d->inputs[i].trigger == Trigger::sync) sync.push_back(i);
            if (d->inputs[i].trigger != Trigger::trigger) continue;
            auto h = proto;
            h.name = "tick(" + d->inputs[i].name + ")";
            h.trigger_ports = {i};
            d->handlers.push_back(std::move(h));
        }
        if (!sync.empty()) {
            auto h = proto;
            h.name = "tick(sync)";
            h.trigger_ports = sync;
            d->handlers.push_back(std::move(h));
        }
        if (t.tick_period) {
            auto h = proto;
            h.name = "tick(period)";
            h.kind = HandlerKind::period;
            h.period = PeriodSpec{*t.tick_period, false};
            d->handlers.push_back(std::move(h));
        }
        d->options.threads = threads_;
        d->options.sync_exact = t.sync_exact;
        d->options.sync_slop = t.sync_slop;
        return d;
    }
};

}  // namespace

const BlockDescriptor* descriptor_of(const GraphSpec::Block& b) {
    if (b.bridge) return b.bridge.get();
    if (b.behavior) return b.behavior.get();
    if (b.tree || b.kind == "tree") return nullptr;
    return Registry::instance().find(b.type);
}

void expand_trees(GraphSpec& g, LoadReport& report) {
    struct Done {
        std::shared_ptr<const BlockDescriptor> desc;
        std::shared_ptr<const TreePlan> plan;
    };
    std::map<const TreeSpec*, Done> done;
    std::unique_ptr<Types> types;
    for (auto& b : g.blocks) {
        if (!b.tree) continue;
        auto it = done.find(b.tree.get());
        if (it == done.end()) {
            if (!types) types = std::make_unique<Types>();
            std::vector<std::string> users;
            for (const auto& x : g.blocks)
                if (x.tree == b.tree) users.push_back(x.name);
            Checker c(*types, report, users);
            auto desc = c.run(*b.tree);
            it = done.emplace(b.tree.get(), Done{desc, desc ? c.plan() : nullptr}).first;
        }
        b.behavior = it->second.desc;
        b.plan = it->second.plan;
    }
}

}  // namespace fw::internal

namespace fw {

GraphSpec& GraphSpec::add_tree(std::string name, std::shared_ptr<const TreeSpec> tree, std::string box) {
    Block b;
    b.name = std::move(name);
    b.kind = "tree";
    b.type = tree ? tree->path : std::string();
    b.tree = std::move(tree);
    b.box = std::move(box);
    blocks.push_back(std::move(b));
    return *this;
}

bool is_builtin_tree_node(const std::string& kind) { return internal::find_builtin(kind) != nullptr; }

std::vector<std::string> builtin_tree_nodes() {
    std::vector<std::string> r;
    for (const auto& b : internal::builtins()) r.emplace_back(b.kind);
    return r;
}

}  // namespace fw
