// Renames a port or a field in every file of the project that names it:
//   - Uses fw's own graph_file / tree_file / param_file parsers (never text grep).
//   - Refuses the rename if ANY *.graph.yaml or *.tree.yaml in the project fails to parse.
//   - Replaces only exact YAML byte spans (preserving comments, quoting, formatting, and UTF-8).
//   - Applies edits in memory and re-parses to verify 100% structural equivalence before emitting TextEdits.
#include "spec.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <yaml-cpp/yaml.h>

#include "fw/graph_file.hpp"
#include "fw/param_file.hpp"
#include "fw/tree_file.hpp"

namespace fw_cli {
namespace {
namespace fs = std::filesystem;

inline unsigned char uc(char c) { return static_cast<unsigned char>(c); }

std::string trim(std::string s) {
    std::size_t a = 0;
    while (a < s.size() && std::isspace(uc(s[a]))) ++a;
    std::size_t b = s.size();
    while (b > a && std::isspace(uc(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

bool read_file_text(const fs::path& p, std::string& out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}

bool is_under_root(const std::string& root, const std::string& rel) {
    if (root.empty() || rel.empty()) return false;
    const fs::path rp(rel);
    if (rp.is_absolute()) return false;
    const fs::path base = fs::weakly_canonical(fs::path(root));
    const fs::path full = (base / rp).lexically_normal();
    auto bi = base.begin(), fi = full.begin();
    for (; bi != base.end() && fi != full.end(); ++bi, ++fi)
        if (*bi != *fi) return false;
    return bi == base.end() && fi != full.end();
}

bool ends_with(const std::string& s, const std::string& suf) {
    return s.size() >= suf.size() && s.compare(s.size() - suf.size(), suf.size(), suf) == 0;
}

bool is_block_kind(const std::string& k) {
    return k == "algorithm" || k == "driver" || k == "device" || k == "mcap_driver" || k == "fs_plugin" ||
           k == "ros_input" || k == "ros_output" || k == "tf_output" || k == "ros_service_in" ||
           k == "ros_service_out" || k == "bt_action" || k == "bt_condition" || k == "bt_async_action";
}

bool is_bt_kind(const std::string& k) { return k == "bt_action" || k == "bt_condition" || k == "bt_async_action"; }

bool graph_kind_matches(const std::string& spec_kind, const std::string& graph_kind) {
    if (spec_kind == "algorithm") return graph_kind == "algorithm";
    if (spec_kind == "driver" || spec_kind == "mcap_driver") return graph_kind == "driver";
    if (spec_kind == "device") return graph_kind == "device";
    if (spec_kind == "ros_input" || spec_kind == "ros_output" || spec_kind == "tf_output" ||
        spec_kind == "ros_service_in" || spec_kind == "ros_service_out") {
        return graph_kind == "ros";
    }
    return false;
}

// ---- UTF-8 byte offset -> 1-based line, 1-based UTF-8 byte column ----
struct PosIndex {
    std::vector<std::size_t> line_starts;
    explicit PosIndex(const std::string& s) {
        line_starts.push_back(0);
        for (std::size_t i = 0; i < s.size(); ++i)
            if (s[i] == '\n') line_starts.push_back(i + 1);
    }
    TextPos pos(std::size_t off) const {
        auto it = std::upper_bound(line_starts.begin(), line_starts.end(), off);
        const std::size_t idx = (it == line_starts.begin()) ? 0
                                                            : static_cast<std::size_t>(it - line_starts.begin() - 1);
        return {static_cast<int>(idx + 1), static_cast<int>(off - line_starts[idx] + 1)};
    }
};

struct RawEdit {
    std::size_t start = 0, end = 0;
    std::string text;
};

bool apply_raw_edits(const std::string& orig, std::vector<RawEdit>& edits, std::string& out, std::string& why) {
    std::sort(edits.begin(), edits.end(), [](const RawEdit& a, const RawEdit& b) {
        return a.start != b.start ? a.start < b.start : a.end < b.end;
    });
    // Coalesce adjacent/same-boundary edits so VS Code WorkspaceEdit never receives two edits at the same Position
    std::vector<RawEdit> merged;
    for (auto& e : edits) {
        if (e.start > e.end || e.end > orig.size()) {
            why = "internal edit offset out of range";
            return false;
        }
        if (!merged.empty()) {
            auto& prev = merged.back();
            if (e.start < prev.end) {
                why = "overlapping YAML edits generated";
                return false;
            }
            if (e.start == prev.end) {
                prev.end = e.end;
                prev.text += e.text;
                continue;
            }
        }
        merged.push_back(std::move(e));
    }
    edits = std::move(merged);
    out = orig;
    for (auto it = edits.rbegin(); it != edits.rend(); ++it) { out.replace(it->start, it->end - it->start, it->text); }
    return true;
}

void emit_raw_edits(const std::string& rel, const std::string& orig, const std::vector<RawEdit>& edits,
                    EditPlan& plan) {
    const PosIndex idx(orig);
    for (const auto& e : edits) { plan.edits.push_back({rel, idx.pos(e.start), idx.pos(e.end), e.text}); }
}

// ---- YAML byte-span helpers (same proven approach as fw/src/yaml_edit.cpp) ----
std::size_t line_start_of(const std::string& s, std::size_t pos) {
    const auto nl = s.rfind('\n', pos == 0 ? 0 : pos - 1);
    return pos == 0 || nl == std::string::npos ? 0 : nl + 1;
}

std::size_t line_end_of(const std::string& s, std::size_t pos) {
    const auto nl = s.find('\n', pos);
    return nl == std::string::npos ? s.size() : nl;
}

std::size_t indent_of(const std::string& s, std::size_t ls) {
    std::size_t i = ls;
    while (i < s.size() && s[i] == ' ') ++i;
    return i - ls;
}

bool blank_or_comment_line(const std::string& s, std::size_t ls) {
    const std::size_t i = ls + indent_of(s, ls);
    return i >= s.size() || s[i] == '\n' || s[i] == '#' || s[i] == '\r';
}

struct ScalarSpan {
    std::size_t outer_start = 0, outer_end = 0;  // includes quotes if quoted
    std::size_t inner_start = 0, inner_end = 0;  // inside quotes if quoted
    char quote = '\0';                           // '\0', '"', or '\''
    bool ok = false;
};

// Locate exact byte span of a YAML scalar node (either a map key or a value).
ScalarSpan locate_yaml_scalar(const std::string& s, const YAML::Node& n, bool in_flow, bool is_key) {
    ScalarSpan sp;
    if (!n.IsScalar()) return sp;
    const auto mark = n.Mark();
    if (mark.pos < 0 || static_cast<std::size_t>(mark.pos) >= s.size()) return sp;
    const std::size_t start = static_cast<std::size_t>(mark.pos);
    const char c = s[start];
    if (c == '"') {
        for (std::size_t i = start + 1; i < s.size(); ++i) {
            if (s[i] == '\\') {
                ++i;
                continue;
            }
            if (s[i] == '"') {
                sp.outer_start = start;
                sp.outer_end = i + 1;
                sp.inner_start = start + 1;
                sp.inner_end = i;
                sp.quote = '"';
                // Only accept simple double-quoted strings without escape shifts when matching exact scalar bytes
                sp.ok = (s.substr(sp.inner_start, sp.inner_end - sp.inner_start) == n.Scalar());
                return sp;
            }
        }
        return sp;
    }
    if (c == '\'') {
        for (std::size_t i = start + 1; i < s.size(); ++i) {
            if (s[i] == '\'' && i + 1 < s.size() && s[i + 1] == '\'') {
                ++i;
                continue;
            }
            if (s[i] == '\'') {
                sp.outer_start = start;
                sp.outer_end = i + 1;
                sp.inner_start = start + 1;
                sp.inner_end = i;
                sp.quote = '\'';
                sp.ok = (s.substr(sp.inner_start, sp.inner_end - sp.inner_start) == n.Scalar());
                return sp;
            }
        }
        return sp;
    }
    if (c == '|' || c == '>') return sp;
    std::size_t i = start;
    while (i < s.size() && s[i] != '\n' && s[i] != '\r') {
        if (in_flow && (s[i] == ',' || s[i] == ']' || s[i] == '}')) break;
        if (s[i] == '#' && i > start && (s[i - 1] == ' ' || s[i - 1] == '\t')) break;
        if (is_key && s[i] == ':') {
            const bool next_delim = (i + 1 >= s.size()) || s[i + 1] == ' ' || s[i + 1] == '\t' || s[i + 1] == '\n' ||
                                    s[i + 1] == '\r' ||
                                    (in_flow && (s[i + 1] == ',' || s[i + 1] == '}' || s[i + 1] == ']'));
            if (next_delim) break;
        }
        ++i;
    }
    while (i > start && (s[i - 1] == ' ' || s[i - 1] == '\t' || s[i - 1] == '\r')) --i;
    sp.outer_start = sp.inner_start = start;
    sp.outer_end = sp.inner_end = i;
    sp.ok = (s.substr(sp.inner_start, sp.inner_end - sp.inner_start) == n.Scalar());
    return sp;
}

// Find closing '}' or ']' of a flow collection starting at `start` (returns index of closing bracket, or npos).
std::size_t find_flow_close(const std::string& s, std::size_t start) {
    if (start >= s.size() || (s[start] != '{' && s[start] != '[')) return std::string::npos;
    int depth = 0;
    for (std::size_t i = start; i < s.size(); ++i) {
        const char c = s[i];
        if (c == '"') {
            for (++i; i < s.size(); ++i) {
                if (s[i] == '\\') ++i;
                else if (s[i] == '"') break;
            }
            continue;
        }
        if (c == '\'') {
            for (++i; i < s.size(); ++i) {
                if (s[i] == '\'' && i + 1 < s.size() && s[i + 1] == '\'') ++i;
                else if (s[i] == '\'') break;
            }
            continue;
        }
        if (c == '{' || c == '[') ++depth;
        else if (c == '}' || c == ']') {
            if (--depth == 0) return i;
        }
    }
    return std::string::npos;
}

// End of a block map's content region (byte offset of '\n' or EOF of its last content line).
std::size_t block_map_content_end(const std::string& s, const YAML::Node& map_node, std::size_t& out_indent) {
    std::size_t first_key_pos = std::string::npos;
    out_indent = 0;
    for (auto it = map_node.begin(); it != map_node.end(); ++it) {
        const auto m = it->first.Mark();
        if (m.pos >= 0) {
            first_key_pos = static_cast<std::size_t>(m.pos);
            out_indent = indent_of(s, line_start_of(s, first_key_pos));
            break;
        }
    }
    if (first_key_pos == std::string::npos) return std::string::npos;
    const std::size_t first_ls = line_start_of(s, first_key_pos);
    std::size_t end = line_end_of(s, first_ls);
    for (std::size_t ls = end + 1; ls < s.size(); ls = line_end_of(s, ls) + 1) {
        if (blank_or_comment_line(s, ls)) continue;
        const std::size_t ind = indent_of(s, ls);
        if (out_indent > 0 && ind < out_indent) break;
        end = line_end_of(s, ls);
    }
    return end;
}

// ---- Project file discovery ----
void discover_project_yaml(const std::string& root, const std::map<std::string, std::string>& unsaved,
                           std::vector<std::string>& graphs, std::vector<std::string>& trees) {
    std::set<std::string> graph_set, tree_set;
    const fs::path base = fs::weakly_canonical(fs::path(root));
    std::error_code ec;
    static const std::set<std::string> skip_dirs = {".git",         "build", "install",    "log",
                                                    "node_modules", ".venv", "__pycache__"};
    if (fs::exists(base, ec)) {
        for (fs::recursive_directory_iterator it(base, fs::directory_options::skip_permission_denied, ec), end;
             it != end; it.increment(ec)) {
            if (ec) continue;
            const auto name = it->path().filename().string();
            if (it->is_directory(ec)) {
                if (skip_dirs.count(name) || (!name.empty() && name[0] == '.')) it.disable_recursion_pending();
                continue;
            }
            if (!it->is_regular_file(ec)) continue;
            const std::string rel = fs::relative(it->path(), base, ec).generic_string();
            if (ec || !is_under_root(root, rel)) continue;
            if (ends_with(rel, ".graph.yaml")) graph_set.insert(rel);
            else if (ends_with(rel, ".tree.yaml")) tree_set.insert(rel);
        }
    }
    for (const auto& [rel, _] : unsaved) {
        if (!is_under_root(root, rel)) continue;
        if (ends_with(rel, ".graph.yaml")) graph_set.insert(rel);
        else if (ends_with(rel, ".tree.yaml")) tree_set.insert(rel);
    }
    graphs.assign(graph_set.begin(), graph_set.end());
    trees.assign(tree_set.begin(), tree_set.end());
}

bool load_project_text(const std::string& root, const std::string& rel,
                       const std::map<std::string, std::string>& unsaved, std::string& out) {
    if (const auto it = unsaved.find(rel); it != unsaved.end()) {
        out = it->second;
        return true;
    }
    if (!is_under_root(root, rel)) return false;
    return read_file_text(fs::path(root) / rel, out);
}

fw::TreeTexts build_unsaved_trees(const std::map<std::string, std::string>& unsaved) {
    fw::TreeTexts out;
    for (const auto& [rel, text] : unsaved) {
        if (rel.rfind("graphs/", 0) == 0 && ends_with(rel, ".tree.yaml")) { out[rel.substr(7)] = text; }
    }
    return out;
}

// ---- URI parser matching fw/src/sources.cpp::parse_uri ----
struct ParsedUri {
    std::string scheme, path, fragment, port;
    std::size_t port_rel_start = 0, port_rel_end = 0;  // relative to input string
    bool has_port = false;
    bool ok = false;
};

ParsedUri parse_fw_uri(const std::string& s) {
    ParsedUri u;
    const auto sep = s.find("://");
    if (sep == std::string::npos) return u;
    u.scheme = s.substr(0, sep);
    std::string rest = s.substr(sep + 3);
    if (const auto c = rest.rfind(':'); c != std::string::npos) {
        if (rest.substr(0, c).find(':') != std::string::npos) return u;
        u.port = rest.substr(c + 1);
        if (u.port.empty()) return u;
        u.has_port = true;
        u.port_rel_start = sep + 3 + c + 1;
        u.port_rel_end = s.size();
        rest = rest.substr(0, c);
    }
    if (const auto h = rest.find('#'); h != std::string::npos) {
        u.fragment = rest.substr(h + 1);
        rest = rest.substr(0, h);
    }
    u.path = rest;
    u.ok = !u.scheme.empty() && !u.path.empty();
    return u;
}

// ---- Structural equality, for the check that a rename changed nothing but the name ----
bool queue_ov_eq(const fw::QueueOverride& a, const fw::QueueOverride& b) {
    return a.depth == b.depth && a.policy == b.policy;
}
bool opt_queue_ov_eq(const std::optional<fw::QueueOverride>& a, const std::optional<fw::QueueOverride>& b) {
    if (a.has_value() != b.has_value()) return false;
    return !a || queue_ov_eq(*a, *b);
}
bool qos_ov_eq(const std::optional<fw::QosOverride>& a, const std::optional<fw::QosOverride>& b) {
    if (a.has_value() != b.has_value()) return false;
    return !a || (a->reliability == b->reliability && a->depth == b->depth);
}
bool max_wait_eq(const fw::MaxWait& a, const fw::MaxWait& b) {
    return a.unbounded == b.unbounded && a.value == b.value;
}
bool ros_port_eq(const fw::RosPort& a, const fw::RosPort& b) {
    return a.topic == b.topic && a.stamp == b.stamp && a.static_ == b.static_ &&
           a.qos.reliability == b.qos.reliability && a.qos.depth == b.qos.depth && a.qos.durability == b.qos.durability;
}
bool ros_service_eq(const fw::RosService& a, const fw::RosService& b) {
    return a.name == b.name && a.timeout == b.timeout && a.max_inflight == b.max_inflight;
}
template <typename V, typename Eq>
bool map_eq(const std::map<std::string, V>& a, const std::map<std::string, V>& b, Eq eq) {
    if (a.size() != b.size()) return false;
    auto ia = a.begin(), ib = b.begin();
    for (; ia != a.end(); ++ia, ++ib)
        if (ia->first != ib->first || !eq(ia->second, ib->second)) return false;
    return true;
}
bool box_priority_eq(const fw::BoxPriority& a, const fw::BoxPriority& b) {
    return a.nice == b.nice && a.realtime == b.realtime && a.cpus == b.cpus && a.lock_memory == b.lock_memory;
}
bool resource_spec_eq(const fw::ResourceSpec& a, const fw::ResourceSpec& b) {
    return a.type == b.type && a.versioned == b.versioned && a.max_retained_tiles == b.max_retained_tiles &&
           a.plugin == b.plugin && a.store == b.store && a.create_if_missing == b.create_if_missing &&
           a.backup_on_open == b.backup_on_open && a.keep == b.keep && a.after_crash == b.after_crash &&
           a.copy_on_open == b.copy_on_open && a.validate == b.validate;
}
bool box_spec_eq(const fw::BoxSpec& a, const fw::BoxSpec& b) {
    return a.workers == b.workers && a.stop_timeout == b.stop_timeout && a.stats_window == b.stats_window &&
           a.detection_min_samples == b.detection_min_samples && a.tap_record == b.tap_record &&
           a.tap_queue == b.tap_queue && box_priority_eq(a.priority, b.priority) && a.eos_timeout == b.eos_timeout &&
           a.connect_timeout == b.connect_timeout && map_eq(a.resources, b.resources, resource_spec_eq) &&
           a.restart_on_crash == b.restart_on_crash && a.restart_backoff == b.restart_backoff &&
           a.max_restarts == b.max_restarts && a.restart_window == b.restart_window;
}
bool block_spec_eq(const fw::GraphSpec::Block& a, const fw::GraphSpec::Block& b) {
    return a.name == b.name && a.type == b.type && a.box == b.box && a.kind == b.kind &&
           map_eq(a.queue, b.queue, queue_ov_eq) && map_eq(a.max_wait, b.max_wait, max_wait_eq) &&
           map_eq(a.ros, b.ros, ros_port_eq) && ros_service_eq(a.service, b.service) && a.threads == b.threads &&
           a.on_error == b.on_error && a.restart_backoff == b.restart_backoff && a.max_restarts == b.max_restarts &&
           a.restart_window == b.restart_window && a.input_timeout == b.input_timeout && a.init == b.init &&
           a.op == b.op && a.watchdog == b.watchdog && a.actuate == b.actuate && a.period == b.period &&
           a.files == b.files && a.sim == b.sim && a.targets == b.targets && a.hardware == b.hardware &&
           a.robot == b.robot;
}
bool edge_spec_eq(const fw::GraphSpec::Edge& a, const fw::GraphSpec::Edge& b) {
    return a.from == b.from && a.to == b.to && qos_ov_eq(a.qos, b.qos) && opt_queue_ov_eq(a.queue, b.queue) &&
           a.link == b.link;
}
bool tap_spec_eq(const fw::TapSpec& a, const fw::TapSpec& b) {
    return a.output == b.output && a.record == b.record && a.publish == b.publish && a.resource == b.resource &&
           a.period == b.period && a.trace == b.trace && a.key == b.key && a.checkpoint == b.checkpoint;
}
bool group_spec_eq(const fw::GraphSpec::Group& a, const fw::GraphSpec::Group& b) {
    return a.name == b.name && a.period == b.period && a.blocks == b.blocks && a.jitter_warn == b.jitter_warn &&
           a.rt_priority == b.rt_priority && a.cpu == b.cpu;
}
bool graph_specs_equal(const fw::GraphSpec& a, const fw::GraphSpec& b) {
    if (a.mode != b.mode || a.use_sim_time != b.use_sim_time || a.cores != b.cores) return false;
    if (!map_eq(a.boxes, b.boxes, box_spec_eq)) return false;
    if (a.blocks.size() != b.blocks.size()) return false;
    for (std::size_t i = 0; i < a.blocks.size(); ++i)
        if (!block_spec_eq(a.blocks[i], b.blocks[i])) return false;
    if (a.edges.size() != b.edges.size()) return false;
    for (std::size_t i = 0; i < a.edges.size(); ++i)
        if (!edge_spec_eq(a.edges[i], b.edges[i])) return false;
    if (a.taps.size() != b.taps.size()) return false;
    for (std::size_t i = 0; i < a.taps.size(); ++i)
        if (!tap_spec_eq(a.taps[i], b.taps[i])) return false;
    if (a.groups.size() != b.groups.size()) return false;
    for (std::size_t i = 0; i < a.groups.size(); ++i)
        if (!group_spec_eq(a.groups[i], b.groups[i])) return false;
    if (a.robots.size() != b.robots.size()) return false;
    for (std::size_t i = 0; i < a.robots.size(); ++i)
        if (a.robots[i].name != b.robots[i].name || a.robots[i].kind != b.robots[i].kind ||
            a.robots[i].instance != b.robots[i].instance)
            return false;
    if (a.sim.has_value() != b.sim.has_value()) return false;
    if (a.sim && (a.sim->mode != b.sim->mode || a.sim->step_timeout != b.sim->step_timeout)) return false;
    return true;
}

bool tree_value_eq(const fw::TreeValue& a, const fw::TreeValue& b) {
    if (a.is_key != b.is_key) return false;
    if (a.is_key) return a.key == b.key;
    return fw::param_canonical(a.literal) == fw::param_canonical(b.literal);
}
bool tree_port_eq(const fw::TreePort& a, const fw::TreePort& b) {
    if (a.name != b.name || a.type != b.type || a.mode != b.mode) return false;
    if (a.queue.has_value() != b.queue.has_value()) return false;
    if (a.queue && (a.queue->depth != b.queue->depth || a.queue->policy != b.queue->policy)) return false;
    if (a.init.has_value() != b.init.has_value()) return false;
    if (a.init && fw::param_canonical(*a.init) != fw::param_canonical(*b.init)) return false;
    return true;
}
bool tree_node_eq(const fw::TreeNode& a, const fw::TreeNode& b) {
    if (a.kind != b.kind || a.cls != b.cls || a.builtin != b.builtin || a.name != b.name || a.count != b.count ||
        a.duration != b.duration || a.success_count != b.success_count || a.failure_count != b.failure_count ||
        a.max_failures != b.max_failures || a.then_skip != b.then_skip || a.key != b.key ||
        !tree_value_eq(a.value, b.value) || a.tree_path != b.tree_path) {
        return false;
    }
    if (a.ports.size() != b.ports.size()) return false;
    for (std::size_t i = 0; i < a.ports.size(); ++i)
        if (a.ports[i].first != b.ports[i].first || !tree_value_eq(a.ports[i].second, b.ports[i].second)) return false;
    if (a.cases.size() != b.cases.size()) return false;
    for (std::size_t i = 0; i < a.cases.size(); ++i)
        if (!tree_value_eq(a.cases[i], b.cases[i])) return false;
    if (a.children.size() != b.children.size()) return false;
    for (std::size_t i = 0; i < a.children.size(); ++i)
        if (!tree_node_eq(a.children[i], b.children[i])) return false;
    return true;
}
bool tree_specs_equal(const fw::TreeSpec& a, const fw::TreeSpec& b) {
    auto vec_eq = [](const std::vector<fw::TreePort>& x, const std::vector<fw::TreePort>& y) {
        if (x.size() != y.size()) return false;
        for (std::size_t i = 0; i < x.size(); ++i)
            if (!tree_port_eq(x[i], y[i])) return false;
        return true;
    };
    return vec_eq(a.inputs, b.inputs) && vec_eq(a.outputs, b.outputs) && vec_eq(a.resources, b.resources) &&
           vec_eq(a.blackboard, b.blackboard) && a.tick_period == b.tick_period && a.has_sync == b.has_sync &&
           a.sync_exact == b.sync_exact && a.sync_slop == b.sync_slop && tree_node_eq(a.root, b.root);
}

// ---- Simultaneous map-key rename helper ----
template <typename V>
std::map<std::string, V> rename_map_keys(const std::map<std::string, V>& in,
                                         const std::map<std::string, std::string>& renamed_to) {
    std::map<std::string, V> out;
    for (const auto& [k, v] : in) {
        const auto it = renamed_to.find(k);
        out[it != renamed_to.end() ? it->second : k] = v;
    }
    return out;
}

std::string rewrite_endpoint_string(const std::string& ep, const std::set<std::string>& matching_instances,
                                    const std::string& plugin_prefix,
                                    const std::map<std::string, std::string>& renamed_to) {
    if (ep.find("://") != std::string::npos) {
        if (plugin_prefix.empty()) return ep;
        const ParsedUri u = parse_fw_uri(ep);
        if (!u.ok || !u.has_port || u.scheme != plugin_prefix) return ep;
        const auto it = renamed_to.find(u.port);
        if (it == renamed_to.end()) return ep;
        return ep.substr(0, u.port_rel_start) + it->second;
    }
    const auto dot = ep.find('.');
    if (dot == std::string::npos || dot == 0 || dot + 1 >= ep.size()) return ep;
    const std::string blk = ep.substr(0, dot);
    const std::string port = ep.substr(dot + 1);
    if (!matching_instances.count(blk)) return ep;
    const auto it = renamed_to.find(port);
    if (it == renamed_to.end()) return ep;
    return blk + "." + it->second;
}

// Collect exact byte-span replacement for one endpoint slice [tok_s, tok_e) inside raw YAML text `s`.
void collect_endpoint_edit(const std::string& s, std::size_t tok_s, std::size_t tok_e,
                           const std::set<std::string>& matching_instances, const std::string& plugin_prefix,
                           const std::map<std::string, std::string>& renamed_to, std::vector<RawEdit>& edits) {
    while (tok_s < tok_e && (s[tok_s] == ' ' || s[tok_s] == '\t')) ++tok_s;
    while (tok_e > tok_s && (s[tok_e - 1] == ' ' || s[tok_e - 1] == '\t')) --tok_e;
    if (tok_s >= tok_e) return;
    const std::string ep = s.substr(tok_s, tok_e - tok_s);
    if (ep.find("://") != std::string::npos) {
        if (plugin_prefix.empty()) return;
        const ParsedUri u = parse_fw_uri(ep);
        if (!u.ok || !u.has_port || u.scheme != plugin_prefix) return;
        const auto it = renamed_to.find(u.port);
        if (it == renamed_to.end()) return;
        edits.push_back({tok_s + u.port_rel_start, tok_s + u.port_rel_end, it->second});
        return;
    }
    const auto dot = ep.find('.');
    if (dot == std::string::npos || dot == 0 || dot + 1 >= ep.size() || ep.find('.', dot + 1) != std::string::npos)
        return;
    const std::string blk = ep.substr(0, dot);
    const std::string port = ep.substr(dot + 1);
    if (!matching_instances.count(blk)) return;
    const auto it = renamed_to.find(port);
    if (it == renamed_to.end()) return;
    edits.push_back({tok_s + dot + 1, tok_e, it->second});
}

// Collect exact byte-span edits for a YAML scalar holding a single endpoint (`from:`, `to:`, `taps[].output`).
bool collect_single_endpoint_node(const std::string& s, const YAML::Node& n, bool in_flow,
                                  const std::set<std::string>& matching_instances, const std::string& plugin_prefix,
                                  const std::map<std::string, std::string>& renamed_to, std::vector<RawEdit>& edits,
                                  std::string& why) {
    if (!n.IsScalar()) return true;
    const std::string val = n.Scalar();
    if (rewrite_endpoint_string(val, matching_instances, plugin_prefix, renamed_to) == val) return true;
    const ScalarSpan sp = locate_yaml_scalar(s, n, in_flow, false);
    if (!sp.ok) {
        why = fmt("cannot locate YAML scalar '%s' for surgical rename", val.c_str());
        return false;
    }
    collect_endpoint_edit(s, sp.inner_start, sp.inner_end, matching_instances, plugin_prefix, renamed_to, edits);
    return true;
}

// Collect exact byte-span edits for a YAML arrow edge scalar ("a.p -> b.q" or "a.p -> [b.q, c.r]").
bool collect_arrow_edge_node(const std::string& s, const YAML::Node& n, bool in_flow,
                             const std::set<std::string>& matching_instances, const std::string& plugin_prefix,
                             const std::map<std::string, std::string>& renamed_to, std::vector<RawEdit>& edits,
                             std::string& why) {
    const std::string val = n.Scalar();
    const auto arrow = val.find("->");
    if (arrow == std::string::npos) return true;
    // Check quickly if any endpoint in this edge actually changes
    bool any_change = false;
    const std::string lhs = trim(val.substr(0, arrow));
    if (rewrite_endpoint_string(lhs, matching_instances, plugin_prefix, renamed_to) != lhs) any_change = true;
    const std::string rhs = trim(val.substr(arrow + 2));
    if (!any_change) {
        if (!rhs.empty() && rhs.front() == '[' && rhs.back() == ']') {
            std::stringstream ss(rhs.substr(1, rhs.size() - 2));
            for (std::string item; std::getline(ss, item, ',');) {
                const std::string t = trim(item);
                if (rewrite_endpoint_string(t, matching_instances, plugin_prefix, renamed_to) != t) {
                    any_change = true;
                    break;
                }
            }
        } else if (rewrite_endpoint_string(rhs, matching_instances, plugin_prefix, renamed_to) != rhs) {
            any_change = true;
        }
    }
    if (!any_change) return true;

    const ScalarSpan sp = locate_yaml_scalar(s, n, in_flow, false);
    if (!sp.ok) {
        why = fmt("cannot locate YAML edge scalar '%s' for surgical rename", val.c_str());
        return false;
    }
    const std::size_t raw_arrow = s.find("->", sp.inner_start);
    if (raw_arrow == std::string::npos || raw_arrow >= sp.inner_end) {
        why = fmt("cannot locate '->' inside YAML edge '%s'", val.c_str());
        return false;
    }
    // Left endpoint
    collect_endpoint_edit(s, sp.inner_start, raw_arrow, matching_instances, plugin_prefix, renamed_to, edits);
    // Right endpoint(s)
    std::size_t rs = raw_arrow + 2;
    std::size_t re = sp.inner_end;
    while (rs < re && (s[rs] == ' ' || s[rs] == '\t')) ++rs;
    while (re > rs && (s[re - 1] == ' ' || s[re - 1] == '\t')) --re;
    if (rs < re && s[rs] == '[' && s[re - 1] == ']') {
        std::size_t cur = rs + 1;
        const std::size_t end_list = re - 1;
        while (cur <= end_list) {
            const auto comma = s.find(',', cur);
            const std::size_t seg_end = (comma == std::string::npos || comma > end_list) ? end_list : comma;
            collect_endpoint_edit(s, cur, seg_end, matching_instances, plugin_prefix, renamed_to, edits);
            if (comma == std::string::npos || comma >= end_list) break;
            cur = comma + 1;
        }
    } else {
        collect_endpoint_edit(s, rs, re, matching_instances, plugin_prefix, renamed_to, edits);
    }
    return true;
}

// Collect exact byte-span edits for map keys in a YAML mapping that appear in `renamed_to`.
bool collect_map_key_renames(const std::string& s, const YAML::Node& map_node,
                             const std::map<std::string, std::string>& renamed_to, std::vector<RawEdit>& edits,
                             std::string& why) {
    if (!map_node.IsMap()) return true;
    const bool flow = (map_node.Style() == YAML::EmitterStyle::Flow);
    // Check collisions: target key already present and NOT itself being renamed away
    std::set<std::string> existing_keys;
    for (const auto& kv : map_node)
        if (kv.first.IsScalar()) existing_keys.insert(kv.first.Scalar());
    for (const auto& kv : map_node) {
        if (!kv.first.IsScalar()) continue;
        const std::string k = kv.first.Scalar();
        const auto it = renamed_to.find(k);
        if (it == renamed_to.end()) continue;
        if (existing_keys.count(it->second) && !renamed_to.count(it->second)) {
            why = fmt("cannot rename YAML key '%s' to '%s': key '%s' already exists in the same mapping", k.c_str(),
                      it->second.c_str(), it->second.c_str());
            return false;
        }
        const ScalarSpan sp = locate_yaml_scalar(s, kv.first, flow, true);
        if (!sp.ok) {
            why = fmt("cannot locate YAML key '%s' for surgical rename", k.c_str());
            return false;
        }
        edits.push_back({sp.inner_start, sp.inner_end, it->second});
    }
    return true;
}

// ---- Insert key: value entries into an existing YAML map (flow or block) ----
bool collect_map_insertions(const std::string& s, const YAML::Node& map_node,
                            const std::vector<std::pair<std::string, std::string>>& entries,
                            std::vector<RawEdit>& edits, std::string& why) {
    if (entries.empty()) return true;
    if (!map_node.IsMap()) {
        why = "expected a YAML mapping for insertion";
        return false;
    }
    const bool flow = (map_node.Style() == YAML::EmitterStyle::Flow);
    if (flow) {
        const auto mark = map_node.Mark();
        if (mark.pos < 0) {
            why = "cannot locate flow map start";
            return false;
        }
        const std::size_t open = static_cast<std::size_t>(mark.pos);
        const std::size_t close = find_flow_close(s, open);
        if (close == std::string::npos) {
            why = "unterminated flow YAML mapping";
            return false;
        }
        std::size_t back = close;
        while (back > open + 1 &&
               (s[back - 1] == ' ' || s[back - 1] == '\t' || s[back - 1] == '\n' || s[back - 1] == '\r'))
            --back;
        const bool empty = (back == open + 1);
        const bool trailing_comma = !empty && s[back - 1] == ',';
        std::string ins;
        for (std::size_t i = 0; i < entries.size(); ++i) {
            if (i > 0 || (!empty && !trailing_comma)) ins += ", ";
            else if (trailing_comma) ins += " ";
            ins += entries[i].first + ": " + entries[i].second;
        }
        edits.push_back({back, back, ins});
        return true;
    }
    std::size_t indent = 0;
    const std::size_t end = block_map_content_end(s, map_node, indent);
    if (end == std::string::npos) {
        why = "cannot extend an empty block YAML mapping in place";
        return false;
    }
    std::string ins;
    for (const auto& [k, v] : entries) { ins += "\n" + std::string(indent, ' ') + k + ": " + v; }
    edits.push_back({end, end, ins});
    return true;
}

// Insert a brand-new `hardware: { ... }` entry into a block's YAML mapping (flow or block).
bool collect_insert_hardware_section(const std::string& s, const YAML::Node& block_node,
                                     const std::vector<std::pair<std::string, std::string>>& entries,
                                     std::vector<RawEdit>& edits, std::string& why) {
    if (entries.empty()) return true;
    if (!block_node.IsMap()) {
        why = "expected a block YAML mapping";
        return false;
    }
    const bool flow = (block_node.Style() == YAML::EmitterStyle::Flow);
    if (flow) {
        std::string hw_val = "{ ";
        for (std::size_t i = 0; i < entries.size(); ++i) {
            if (i > 0) hw_val += ", ";
            hw_val += entries[i].first + ": " + entries[i].second;
        }
        hw_val += " }";
        return collect_map_insertions(s, block_node, {{"hardware", hw_val}}, edits, why);
    }
    std::size_t indent = 0;
    const std::size_t end = block_map_content_end(s, block_node, indent);
    if (end == std::string::npos) {
        why = "cannot insert hardware mapping into empty block mapping";
        return false;
    }
    std::string ins = "\n" + std::string(indent, ' ') + "hardware:";
    for (const auto& [k, v] : entries) { ins += "\n" + std::string(indent + 2, ' ') + k + ": " + v; }
    edits.push_back({end, end, ins});
    return true;
}

// ---- Tree YAML recursive walker ----
bool collect_tree_node_renames(const std::string& s, const YAML::Node& n, const std::string& leaf_type,
                               const std::map<std::string, std::string>& renamed_to, std::vector<RawEdit>& edits,
                               std::string& why) {
    if (!n.IsMap() || n.size() != 1) return true;
    const auto kv = *n.begin();
    const std::string kind = kv.first.IsScalar() ? kv.first.Scalar() : "";
    const YAML::Node body = kv.second;
    if (!body.IsMap()) return true;
    if (!fw::is_builtin_tree_node(kind) && kind == leaf_type) {
        // Every key other than name/child/children/tree is a leaf port key
        std::map<std::string, std::string> filtered;
        for (const auto& [from, to] : renamed_to) {
            if (from != "name" && from != "child" && from != "children" && from != "tree") filtered[from] = to;
        }
        if (!collect_map_key_renames(s, body, filtered, edits, why)) return false;
        return true;
    }
    if (const YAML::Node child = body["child"]; child && child.IsMap()) {
        if (!collect_tree_node_renames(s, child, leaf_type, renamed_to, edits, why)) return false;
    }
    if (const YAML::Node children = body["children"]; children && children.IsSequence()) {
        for (const auto& c : children) {
            if (!collect_tree_node_renames(s, c, leaf_type, renamed_to, edits, why)) return false;
        }
    }
    return true;
}

void transform_tree_node_ports(fw::TreeNode& n, const std::string& leaf_type,
                               const std::map<std::string, std::string>& renamed_to) {
    if (!n.builtin && n.cls == fw::TreeNodeClass::leaf && n.kind == leaf_type) {
        for (auto& [pname, _] : n.ports) {
            if (const auto it = renamed_to.find(pname); it != renamed_to.end()) pname = it->second;
        }
    }
    for (auto& c : n.children) transform_tree_node_ports(c, leaf_type, renamed_to);
}

// ---- JSON Pointer tokens (for config://...#/scope) ----
bool split_json_pointer(const std::string& pointer, std::vector<std::string>& out, std::string& why) {
    out.clear();
    if (pointer.empty()) return true;
    if (pointer[0] != '/') {
        why = fmt("invalid config URI fragment '#%s' (must start with '/')", pointer.c_str());
        return false;
    }
    std::size_t i = 0;
    while (i < pointer.size()) {
        const auto next = pointer.find('/', i + 1);
        std::string t = pointer.substr(i + 1, next == std::string::npos ? std::string::npos : next - i - 1);
        for (std::size_t p = 0; (p = t.find("~1", p)) != std::string::npos;) t.replace(p, 2, "/");
        for (std::size_t p = 0; (p = t.find("~0", p)) != std::string::npos;) t.replace(p, 2, "~");
        out.push_back(std::move(t));
        if (next == std::string::npos) break;
        i = next;
    }
    return true;
}

void rename_param_node_at(fw::ParamNode& root, const std::vector<std::string>& toks, std::size_t k,
                          const std::map<std::string, std::string>& renamed_to) {
    if (k == toks.size()) {
        if (root.kind != fw::ParamNode::Kind::map) return;
        for (auto& key : root.keys) {
            if (const auto it = renamed_to.find(key.name); it != renamed_to.end()) key.name = it->second;
        }
        return;
    }
    if (root.kind != fw::ParamNode::Kind::map) return;
    for (std::size_t i = 0; i < root.keys.size(); ++i) {
        if (root.keys[i].name == toks[k]) {
            rename_param_node_at(root.items[i], toks, k + 1, renamed_to);
            return;
        }
    }
}

// Match a ViewType against a params / hardware struct View (handles ns::Name, ::ns::Name, pkg/Name).
bool view_type_matches_struct(const ViewType& vt, const SpecView& st, const std::string& pkg) {
    auto strip_leading = [](std::string s) {
        s = trim(std::move(s));
        if (s.rfind("::", 0) == 0) s = s.substr(2);
        return s;
    };
    const std::string full_cpp = st.ns.empty() ? st.name : (st.ns + "::" + st.name);
    const std::string pkg_id = pkg.empty() ? st.name : (pkg + "/" + st.name);
    const std::string id = strip_leading(vt.id);
    const std::string cpp = strip_leading(vt.cpp);
    auto hit = [&](const std::string& cand) {
        if (cand.empty()) return false;
        if (cand == full_cpp || cand == pkg_id) return true;
        if (st.ns.empty() && cand == st.name) return true;
        if (!st.id.empty() && cand == st.id) return true;
        return false;
    };
    return hit(id) || hit(cpp);
}

// ---- Refuse helper: never leave partial edits/creates on refusal ----
void refuse(EditPlan& plan, const std::string& path, const std::string& msg) {
    plan.level = "refused";
    plan.edits.clear();
    plan.creates.clear();
    plan.rename_instances.clear();
    plan.rename_prefix.clear();
    plan.problems.push_back({"error", path, msg});
}

// ---- Port Rename across all *.graph.yaml and *.tree.yaml ----
void plan_port_renames_cross_file(const std::string& root, const Shown& old_shown,
                                  const std::map<std::string, std::string>& unsaved, EditPlan& plan) {
    const SpecView& old_v = old_shown.view;
    std::map<std::string, std::string> renamed_to;
    for (const auto& rn : plan.port_renames) renamed_to[rn.from] = rn.to;
    if (renamed_to.empty()) return;

    std::vector<std::string> graph_files, tree_files;
    discover_project_yaml(root, unsaved, graph_files, tree_files);
    const fw::TreeTexts unsaved_trees = build_unsaved_trees(unsaved);
    const std::string graphs_dir = (fs::path(root) / "graphs").string();

    // Step 1: Parse EVERY *.graph.yaml and EVERY *.tree.yaml first (refuse if ANY fails to parse!)
    struct LoadedGraph {
        std::string rel, abs, text;
        fw::GraphSpec spec;
    };
    std::vector<LoadedGraph> loaded_graphs;
    for (const auto& rel : graph_files) {
        std::string text;
        if (!load_project_text(root, rel, unsaved, text)) {
            refuse(plan, "/file", fmt("cannot read graph file %s during port rename", rel.c_str()));
            return;
        }
        const std::string abs = (fs::path(root) / rel).lexically_normal().string();
        const fw::GraphFileResult res = fw::parse_graph_text(text, abs, unsaved_trees);
        if (!res.errors.empty() || !res.graph) {
            const std::string detail = res.errors.empty() ? "parse failed" : res.errors[0];
            refuse(plan, "/file",
                   fmt("port rename refused because %s failed to parse: %s", rel.c_str(), detail.c_str()));
            return;
        }
        loaded_graphs.push_back({rel, abs, std::move(text), std::move(res.graph->spec)});
    }

    struct LoadedTree {
        std::string rel, rel_from_graphs, text;
        std::shared_ptr<const fw::TreeSpec> spec;
    };
    std::vector<LoadedTree> loaded_trees;
    for (const auto& rel : tree_files) {
        std::string text;
        if (!load_project_text(root, rel, unsaved, text)) {
            refuse(plan, "/file", fmt("cannot read tree file %s during port rename", rel.c_str()));
            return;
        }
        const std::string rel_from_graphs = (rel.rfind("graphs/", 0) == 0) ? rel.substr(7) : rel;
        fw::TreeTexts overlay = unsaved_trees;
        overlay[rel_from_graphs] = text;
        const fw::TreeFileResult res = fw::parse_tree_file(graphs_dir, rel_from_graphs, overlay);
        if (!res.errors.empty() || !res.tree) {
            const std::string detail = res.errors.empty() ? "parse failed" : res.errors[0];
            refuse(plan, "/file",
                   fmt("port rename refused because %s failed to parse: %s", rel.c_str(), detail.c_str()));
            return;
        }
        loaded_trees.push_back({rel, rel_from_graphs, std::move(text), res.tree});
    }

    // Step 2: Collect surgical YAML edits for *.graph.yaml
    const bool is_fs = (old_v.kind == "fs_plugin");
    const std::string plugin_prefix = is_fs ? old_v.prefix : "";
    if (is_fs && !plugin_prefix.empty()) plan.rename_prefix = plugin_prefix;

    for (const auto& lg : loaded_graphs) {
        std::set<std::string> matching_instances;
        if (!is_fs && !is_bt_kind(old_v.kind)) {
            for (const auto& b : lg.spec.blocks) {
                if (b.type == old_v.name && graph_kind_matches(old_v.kind, b.kind)) {
                    matching_instances.insert(b.name);
                }
            }
        }
        if (!matching_instances.empty()) {
            plan.rename_instances[lg.rel].assign(matching_instances.begin(), matching_instances.end());
        } else if (is_fs && !plugin_prefix.empty()) {
            // Expose every project graph path to the editor so it can check *.graph.layout.json for prefix://...:port
            plan.rename_instances[lg.rel] = {};
        }
        if (matching_instances.empty() && !is_fs) continue;

        YAML::Node doc;
        try {
            doc = YAML::Load(lg.text);
        } catch (const YAML::Exception& e) {
            refuse(plan, "/file", fmt("port rename refused: %s: %s", lg.rel.c_str(), e.what()));
            return;
        }
        std::vector<RawEdit> raw_edits;
        std::string why;

        // 2a) Block port-keyed maps: queue, max_wait, input_timeout, watchdog, sim, topics
        if (!matching_instances.empty() && doc["boxes"] && doc["boxes"].IsMap()) {
            static const std::vector<std::string> port_maps = {"queue",    "max_wait", "input_timeout",
                                                               "watchdog", "sim",      "topics"};
            for (const auto& box_kv : doc["boxes"]) {
                const YAML::Node blocks = box_kv.second["blocks"];
                if (!blocks || !blocks.IsMap()) continue;
                for (const auto& blk_kv : blocks) {
                    if (!blk_kv.first.IsScalar()) continue;
                    const std::string inst = blk_kv.first.Scalar();
                    if (!matching_instances.count(inst)) continue;
                    const YAML::Node bnode = blk_kv.second;
                    if (!bnode.IsMap()) continue;
                    for (const auto& mkey : port_maps) {
                        if (const YAML::Node pm = bnode[mkey]; pm && pm.IsMap()) {
                            if (!collect_map_key_renames(lg.text, pm, renamed_to, raw_edits, why)) {
                                refuse(plan, "/file", fmt("%s: %s", lg.rel.c_str(), why.c_str()));
                                return;
                            }
                        }
                    }
                }
            }
        }

        // 2b) Edges (all 3 YAML syntaxes + scheme://...:port)
        if (const YAML::Node edges = doc["edges"]; edges && edges.IsSequence()) {
            const bool seq_flow = (edges.Style() == YAML::EmitterStyle::Flow);
            for (const auto& e : edges) {
                if (e.IsScalar()) {
                    if (!collect_arrow_edge_node(lg.text, e, seq_flow, matching_instances, plugin_prefix, renamed_to,
                                                 raw_edits, why)) {
                        refuse(plan, "/file", fmt("%s: %s", lg.rel.c_str(), why.c_str()));
                        return;
                    }
                } else if (e.IsMap()) {
                    const bool map_flow = (e.Style() == YAML::EmitterStyle::Flow);
                    if (const YAML::Node fn = e["from"]; fn && fn.IsScalar()) {
                        if (!collect_single_endpoint_node(lg.text, fn, map_flow, matching_instances, plugin_prefix,
                                                          renamed_to, raw_edits, why)) {
                            refuse(plan, "/file", fmt("%s: %s", lg.rel.c_str(), why.c_str()));
                            return;
                        }
                    }
                    if (const YAML::Node tn = e["to"]; tn) {
                        if (tn.IsScalar()) {
                            if (!collect_single_endpoint_node(lg.text, tn, map_flow, matching_instances, plugin_prefix,
                                                              renamed_to, raw_edits, why)) {
                                refuse(plan, "/file", fmt("%s: %s", lg.rel.c_str(), why.c_str()));
                                return;
                            }
                        } else if (tn.IsSequence()) {
                            const bool to_flow = (tn.Style() == YAML::EmitterStyle::Flow);
                            for (const auto& item : tn) {
                                if (!collect_single_endpoint_node(lg.text, item, to_flow, matching_instances,
                                                                  plugin_prefix, renamed_to, raw_edits, why)) {
                                    refuse(plan, "/file", fmt("%s: %s", lg.rel.c_str(), why.c_str()));
                                    return;
                                }
                            }
                        }
                    }
                }
            }
        }

        // 2c) Taps (`output: block.port`)
        if (!matching_instances.empty() && doc["taps"] && doc["taps"].IsSequence()) {
            for (const auto& t : doc["taps"]) {
                if (!t.IsMap()) continue;
                const bool t_flow = (t.Style() == YAML::EmitterStyle::Flow);
                if (const YAML::Node on = t["output"]; on && on.IsScalar()) {
                    if (!collect_single_endpoint_node(lg.text, on, t_flow, matching_instances, "", renamed_to,
                                                      raw_edits, why)) {
                        refuse(plan, "/file", fmt("%s: %s", lg.rel.c_str(), why.c_str()));
                        return;
                    }
                }
            }
        }

        if (raw_edits.empty()) continue;

        // Step 2d: read the edited text again, in memory: it must be the same graph but for the name
        std::string after_text;
        if (!apply_raw_edits(lg.text, raw_edits, after_text, why)) {
            refuse(plan, "/file", fmt("%s: %s", lg.rel.c_str(), why.c_str()));
            return;
        }
        const fw::GraphFileResult after_res = fw::parse_graph_text(after_text, lg.abs, unsaved_trees);
        if (!after_res.errors.empty() || !after_res.graph) {
            const std::string detail = after_res.errors.empty() ? "parse failed" : after_res.errors[0];
            refuse(plan, "/file",
                   fmt("%s: edited graph failed re-parse verification: %s", lg.rel.c_str(), detail.c_str()));
            return;
        }
        fw::GraphSpec expected = lg.spec;
        for (auto& b : expected.blocks) {
            if (!matching_instances.count(b.name)) continue;
            b.queue = rename_map_keys(b.queue, renamed_to);
            b.max_wait = rename_map_keys(b.max_wait, renamed_to);
            b.input_timeout = rename_map_keys(b.input_timeout, renamed_to);
            b.watchdog = rename_map_keys(b.watchdog, renamed_to);
            b.sim = rename_map_keys(b.sim, renamed_to);
            b.ros = rename_map_keys(b.ros, renamed_to);
        }
        for (auto& e : expected.edges) {
            e.from = rewrite_endpoint_string(e.from, matching_instances, plugin_prefix, renamed_to);
            e.to = rewrite_endpoint_string(e.to, matching_instances, plugin_prefix, renamed_to);
        }
        for (auto& t : expected.taps) {
            if (!t.output.empty()) t.output = rewrite_endpoint_string(t.output, matching_instances, "", renamed_to);
        }
        if (!graph_specs_equal(expected, after_res.graph->spec)) {
            refuse(plan, "/file",
                   fmt("%s: re-parse equivalence check failed after port rename; refusing to modify", lg.rel.c_str()));
            return;
        }
        emit_raw_edits(lg.rel, lg.text, raw_edits, plan);
    }

    // Step 3: Collect surgical YAML edits for *.tree.yaml (BT leaves)
    if (is_bt_kind(old_v.kind)) {
        struct PendingTreeEdit {
            const LoadedTree* lt;
            std::vector<RawEdit> raw_edits;
            std::string after_text;
        };
        std::vector<PendingTreeEdit> pending;
        fw::TreeTexts after_unsaved_trees = unsaved_trees;

        for (const auto& lt : loaded_trees) {
            YAML::Node doc;
            try {
                doc = YAML::Load(lt.text);
            } catch (const YAML::Exception& e) {
                refuse(plan, "/file", fmt("port rename refused: %s: %s", lt.rel.c_str(), e.what()));
                return;
            }
            std::vector<RawEdit> raw_edits;
            std::string why;
            if (doc["root"]) {
                if (!collect_tree_node_renames(lt.text, doc["root"], old_v.name, renamed_to, raw_edits, why)) {
                    refuse(plan, "/file", fmt("%s: %s", lt.rel.c_str(), why.c_str()));
                    return;
                }
            }
            if (raw_edits.empty()) continue;
            std::string after_text;
            if (!apply_raw_edits(lt.text, raw_edits, after_text, why)) {
                refuse(plan, "/file", fmt("%s: %s", lt.rel.c_str(), why.c_str()));
                return;
            }
            after_unsaved_trees[lt.rel_from_graphs] = after_text;
            pending.push_back({&lt, std::move(raw_edits), std::move(after_text)});
        }

        // Re-parse every modified tree with updated SubTree texts and verify equivalence
        for (const auto& pt : pending) {
            const fw::TreeFileResult after_res = fw::parse_tree_file(graphs_dir, pt.lt->rel_from_graphs,
                                                                     after_unsaved_trees);
            if (!after_res.errors.empty() || !after_res.tree) {
                const std::string detail = after_res.errors.empty() ? "parse failed" : after_res.errors[0];
                refuse(plan, "/file",
                       fmt("%s: edited tree failed re-parse verification: %s", pt.lt->rel.c_str(), detail.c_str()));
                return;
            }
            fw::TreeSpec expected = *pt.lt->spec;
            transform_tree_node_ports(expected.root, old_v.name, renamed_to);
            if (!tree_specs_equal(expected, *after_res.tree)) {
                refuse(plan, "/file",
                       fmt("%s: re-parse equivalence check failed after port rename; refusing to modify",
                           pt.lt->rel.c_str()));
                return;
            }
            emit_raw_edits(pt.lt->rel, pt.lt->text, pt.raw_edits, plan);
        }
    }

    // Step 4: what is not renamed
    plan.unmodified_notes.push_back(
        "Recordings (/fw/tap/<box>/<block>/<port>) and viewer saved layouts are not modified by port rename.");
    plan.unmodified_notes.push_back(
        "Graphs and trees outside this project (other workspace packages) are not modified.");
}

// ---- Field Rename across config:// YAML (params) and *.graph.yaml (hardware) ----
void plan_field_renames_cross_file(const std::string& root, const Shown& old_shown,
                                   const std::map<std::string, std::string>& unsaved, EditPlan& plan) {
    const SpecView& old_v = old_shown.view;
    if (plan.field_renames.empty()) return;

    if (old_v.kind == "type") {
        plan.unmodified_notes.push_back(fmt(
            "Saved data:// files for '%s' cannot be migrated automatically; update any C++ uses and regenerate saved data files if needed.",
            old_v.name.c_str()));
        return;
    }
    if (old_v.kind == "msg" || old_v.kind == "service") {
        plan.unmodified_notes.push_back(fmt(
            "Existing C++ code, recordings, and external packages referencing renamed fields of '%s' are not modified automatically.",
            old_v.name.c_str()));
        return;
    }
    if (old_v.kind != "params" && old_v.kind != "hardware") return;

    const std::string pkg = package_name(root);

    // Build effective rename map (for params, skip fields that have explicit KEY("..."))
    std::map<std::string, const ViewField*> old_fields_by_name;
    for (const auto& f : old_v.fields) old_fields_by_name[f.name] = &f;

    std::map<std::string, std::string> effective_renames;
    for (const auto& rn : plan.field_renames) {
        if (old_v.kind == "params") {
            const auto it = old_fields_by_name.find(rn.from);
            if (it != old_fields_by_name.end() && !it->second->key.empty()) {
                // Field has KEY("k") -> YAML key is "k", do NOT touch config:// files!
                continue;
            }
        }
        effective_renames[rn.from] = rn.to;
    }

    if (effective_renames.empty()) {
        // All renamed params fields had KEY("..."); nothing to change in config:// files
        return;
    }

    // Discover all project blocks that have a port of this params / hardware struct type
    // Map: block_name -> (spec_kind, set of port names of this struct type)
    struct BlockMatch {
        std::string spec_kind;
        std::set<std::string> ports;
    };
    std::map<std::string, BlockMatch> matching_blocks;
    for (const auto& item : list_project(root, unsaved)) {
        if (!item.readable || !is_block_kind(item.view.kind)) continue;
        std::set<std::string> ports;
        for (const auto& inp : item.view.inputs) {
            if (view_type_matches_struct(inp.type, old_v, pkg)) ports.insert(inp.name);
        }
        if ((item.view.kind == "driver" || item.view.kind == "fs_plugin") &&
            view_type_matches_struct(item.view.params, old_v, pkg)) {
            ports.insert("params");
        }
        if (!ports.empty()) { matching_blocks[item.view.name] = {item.view.kind, std::move(ports)}; }
    }

    // Parse ALL project *.graph.yaml (refuse if ANY graph fails to parse)
    std::vector<std::string> graph_files, tree_files;
    discover_project_yaml(root, unsaved, graph_files, tree_files);
    const fw::TreeTexts unsaved_trees = build_unsaved_trees(unsaved);

    struct LoadedGraph {
        std::string rel, abs, text;
        fw::GraphSpec spec;
    };
    std::vector<LoadedGraph> loaded_graphs;
    for (const auto& rel : graph_files) {
        std::string text;
        if (!load_project_text(root, rel, unsaved, text)) {
            refuse(plan, "/file", fmt("cannot read graph file %s during field rename", rel.c_str()));
            return;
        }
        const std::string abs = (fs::path(root) / rel).lexically_normal().string();
        const fw::GraphFileResult res = fw::parse_graph_text(text, abs, unsaved_trees);
        if (!res.errors.empty() || !res.graph) {
            const std::string detail = res.errors.empty() ? "parse failed" : res.errors[0];
            refuse(plan, "/file",
                   fmt("field rename refused because %s failed to parse: %s", rel.c_str(), detail.c_str()));
            return;
        }
        loaded_graphs.push_back({rel, abs, std::move(text), std::move(res.graph->spec)});
    }

    // ---- Case A: params field rename -> update config://<path>[#/<scope>] files ----
    if (old_v.kind == "params") {
        // Map: rel_config_path -> set of JSON Pointer scopes ("" or "/a/b")
        std::map<std::string, std::set<std::string>> config_scopes;

        for (const auto& lg : loaded_graphs) {
            // Map instance name -> set of port names of this params type
            std::map<std::string, std::set<std::string>> inst_ports;
            for (const auto& b : lg.spec.blocks) {
                if (b.kind == "tree" && b.tree) {
                    for (const auto& tp : b.tree->inputs) {
                        ViewType vt{tp.type, tp.type};
                        if (view_type_matches_struct(vt, old_v, pkg)) inst_ports[b.name].insert(tp.name);
                    }
                    continue;
                }
                const auto it = matching_blocks.find(b.type);
                if (it != matching_blocks.end() && graph_kind_matches(it->second.spec_kind, b.kind)) {
                    inst_ports[b.name] = it->second.ports;
                }
            }
            for (const auto& e : lg.spec.edges) {
                if (e.from.rfind("config://", 0) != 0) continue;
                const auto dot = e.to.find('.');
                if (dot == std::string::npos) continue;
                const std::string blk = e.to.substr(0, dot);
                const std::string port = e.to.substr(dot + 1);
                const auto it = inst_ports.find(blk);
                if (it == inst_ports.end() || !it->second.count(port)) continue;
                const ParsedUri u = parse_fw_uri(e.from);
                if (!u.ok || u.scheme != "config") continue;
                const std::string rel_cfg = "config/" + u.path;
                if (!is_under_root(root, rel_cfg)) {
                    refuse(plan, "/file",
                           fmt("%s: config URI '%s' escapes project root", lg.rel.c_str(), e.from.c_str()));
                    return;
                }
                config_scopes[rel_cfg].insert(u.fragment);
            }
        }

        for (const auto& [rel_cfg, scopes] : config_scopes) {
            std::string cfg_text;
            if (!load_project_text(root, rel_cfg, unsaved, cfg_text)) {
                // Config file referenced by graph does not exist on disk yet: note and continue
                plan.unmodified_notes.push_back(fmt("%s: file not found; skipped", rel_cfg.c_str()));
                continue;
            }
            fw::ParamNode before_param;
            try {
                before_param = fw::parse_param_yaml(cfg_text, rel_cfg);
            } catch (const std::exception& e) {
                refuse(plan, "/file",
                       fmt("field rename refused because %s failed to parse: %s", rel_cfg.c_str(), e.what()));
                return;
            }
            YAML::Node doc;
            try {
                doc = YAML::Load(cfg_text);
            } catch (const YAML::Exception& e) {
                refuse(plan, "/file",
                       fmt("field rename refused because %s failed to parse: %s", rel_cfg.c_str(), e.what()));
                return;
            }
            if (!doc.IsMap()) continue;

            std::vector<RawEdit> raw_edits;
            std::string why;
            std::vector<std::vector<std::string>> applied_scopes;

            for (const auto& scope : scopes) {
                std::vector<std::string> toks;
                if (!split_json_pointer(scope, toks, why)) {
                    refuse(plan, "/file", fmt("%s: %s", rel_cfg.c_str(), why.c_str()));
                    return;
                }
                YAML::Node cur = doc;
                bool found = true;
                for (const auto& t : toks) {
                    if (!cur.IsMap() || !cur[t]) {
                        found = false;
                        break;
                    }
                    cur = cur[t];
                }
                if (!found || !cur.IsMap()) continue;
                const std::size_t before_count = raw_edits.size();
                if (!collect_map_key_renames(cfg_text, cur, effective_renames, raw_edits, why)) {
                    refuse(plan, "/file", fmt("%s: %s", rel_cfg.c_str(), why.c_str()));
                    return;
                }
                if (raw_edits.size() > before_count) applied_scopes.push_back(std::move(toks));
            }
            if (raw_edits.empty()) continue;

            // Read the edited text again, in memory: the same parameters but for the name
            std::string after_text;
            if (!apply_raw_edits(cfg_text, raw_edits, after_text, why)) {
                refuse(plan, "/file", fmt("%s: %s", rel_cfg.c_str(), why.c_str()));
                return;
            }
            fw::ParamNode after_param;
            try {
                after_param = fw::parse_param_yaml(after_text, rel_cfg);
            } catch (const std::exception& e) {
                refuse(plan, "/file",
                       fmt("%s: edited config failed re-parse verification: %s", rel_cfg.c_str(), e.what()));
                return;
            }
            fw::ParamNode expected_param = before_param;
            for (const auto& toks : applied_scopes) {
                rename_param_node_at(expected_param, toks, 0, effective_renames);
            }
            if (fw::param_canonical(after_param) != fw::param_canonical(expected_param)) {
                refuse(plan, "/file",
                       fmt("%s: re-parse equivalence check failed after field rename; refusing to modify",
                           rel_cfg.c_str()));
                return;
            }
            emit_raw_edits(rel_cfg, cfg_text, raw_edits, plan);
        }

        plan.unmodified_notes.push_back(
            "Config files outside this project (or not connected to this params type in project graphs) are not modified.");
        return;
    }

    // ---- Case B: hardware field rename -> update hardware: map + insert implicit { new: old } ----
    if (old_v.kind == "hardware") {
        for (const auto& lg : loaded_graphs) {
            std::set<std::string> matching_instances;
            for (const auto& b : lg.spec.blocks) {
                const auto it = matching_blocks.find(b.type);
                if (it != matching_blocks.end() && graph_kind_matches(it->second.spec_kind, b.kind)) {
                    matching_instances.insert(b.name);
                }
            }
            if (matching_instances.empty()) continue;

            YAML::Node doc;
            try {
                doc = YAML::Load(lg.text);
            } catch (const YAML::Exception& e) {
                refuse(plan, "/file", fmt("field rename refused: %s: %s", lg.rel.c_str(), e.what()));
                return;
            }
            std::vector<RawEdit> raw_edits;
            std::string why;

            if (doc["boxes"] && doc["boxes"].IsMap()) {
                for (const auto& box_kv : doc["boxes"]) {
                    const YAML::Node blocks = box_kv.second["blocks"];
                    if (!blocks || !blocks.IsMap()) continue;
                    for (const auto& blk_kv : blocks) {
                        if (!blk_kv.first.IsScalar()) continue;
                        const std::string inst = blk_kv.first.Scalar();
                        if (!matching_instances.count(inst)) continue;
                        const YAML::Node bnode = blk_kv.second;
                        if (!bnode.IsMap()) continue;

                        const YAML::Node hw_node = bnode["hardware"];
                        if (hw_node && hw_node.IsMap()) {
                            // Rename existing explicit keys `old -> new`
                            if (!collect_map_key_renames(lg.text, hw_node, effective_renames, raw_edits, why)) {
                                refuse(plan, "/file",
                                       fmt("%s: block '%s': %s", lg.rel.c_str(), inst.c_str(), why.c_str()));
                                return;
                            }
                            // A renamed field that is not listed relied on having the same name: add `new: old`
                            std::set<std::string> existing_hw_keys;
                            for (const auto& hkv : hw_node)
                                if (hkv.first.IsScalar()) existing_hw_keys.insert(hkv.first.Scalar());
                            std::vector<std::pair<std::string, std::string>> to_insert;
                            for (const auto& rn : plan.field_renames) {
                                if (existing_hw_keys.count(rn.from)) continue;
                                if (existing_hw_keys.count(rn.to) && !effective_renames.count(rn.to)) {
                                    refuse(
                                        plan, "/file",
                                        fmt("%s: block '%s': cannot insert implicit hardware mapping '%s: %s' because '%s' already exists",
                                            lg.rel.c_str(), inst.c_str(), rn.to.c_str(), rn.from.c_str(),
                                            rn.to.c_str()));
                                    return;
                                }
                                to_insert.emplace_back(rn.to, rn.from);
                            }
                            if (!collect_map_insertions(lg.text, hw_node, to_insert, raw_edits, why)) {
                                refuse(plan, "/file",
                                       fmt("%s: block '%s': %s", lg.rel.c_str(), inst.c_str(), why.c_str()));
                                return;
                            }
                        } else {
                            // No `hardware:` yet: every renamed field relied on having the same name
                            std::vector<std::pair<std::string, std::string>> to_insert;
                            for (const auto& rn : plan.field_renames) to_insert.emplace_back(rn.to, rn.from);
                            if (!collect_insert_hardware_section(lg.text, bnode, to_insert, raw_edits, why)) {
                                refuse(plan, "/file",
                                       fmt("%s: block '%s': %s", lg.rel.c_str(), inst.c_str(), why.c_str()));
                                return;
                            }
                        }
                    }
                }
            }

            if (raw_edits.empty()) continue;

            // Read the edited text again, in memory: the same graph but for the name
            std::string after_text;
            if (!apply_raw_edits(lg.text, raw_edits, after_text, why)) {
                refuse(plan, "/file", fmt("%s: %s", lg.rel.c_str(), why.c_str()));
                return;
            }
            const fw::GraphFileResult after_res = fw::parse_graph_text(after_text, lg.abs, unsaved_trees);
            if (!after_res.errors.empty() || !after_res.graph) {
                const std::string detail = after_res.errors.empty() ? "parse failed" : after_res.errors[0];
                refuse(plan, "/file",
                       fmt("%s: edited graph failed re-parse verification: %s", lg.rel.c_str(), detail.c_str()));
                return;
            }
            fw::GraphSpec expected = lg.spec;
            for (auto& b : expected.blocks) {
                if (!matching_instances.count(b.name)) continue;
                std::map<std::string, std::string> next_hw = rename_map_keys(b.hardware, effective_renames);
                for (const auto& rn : plan.field_renames) {
                    if (!b.hardware.count(rn.from)) next_hw[rn.to] = rn.from;
                }
                b.hardware = std::move(next_hw);
            }
            if (!graph_specs_equal(expected, after_res.graph->spec)) {
                refuse(plan, "/file",
                       fmt("%s: re-parse equivalence check failed after hardware field rename; refusing to modify",
                           lg.rel.c_str()));
                return;
            }
            emit_raw_edits(lg.rel, lg.text, raw_edits, plan);
        }

        plan.unmodified_notes.push_back(
            "robot.yaml entries are kept unchanged; blocks without an explicit mapping received hardware: { new: old }.");
        plan.unmodified_notes.push_back("Graphs outside this project are not modified.");
    }
}

}  // namespace

bool validate_and_record_renames(const SpecView& old_v, const SpecView& new_view,
                                 const std::vector<RenamePair>& renames, EditPlan& plan) {
    plan.port_renames.clear();
    plan.field_renames.clear();
    if (renames.empty()) return true;

    std::set<std::string> seen_from, seen_to;
    std::vector<RenamePair> active;
    for (const auto& rn : renames) {
        if (rn.from.empty() || rn.to.empty()) {
            refuse(plan, "", "rename pair must have non-empty 'from' and 'to'");
            return false;
        }
        if (rn.from == rn.to) continue;  // harmless no-op rename
        if (!seen_from.insert(rn.from).second) {
            refuse(plan, "", fmt("duplicate rename source '%s'", rn.from.c_str()));
            return false;
        }
        if (!seen_to.insert(rn.to).second) {
            refuse(plan, "", fmt("duplicate rename target '%s'", rn.to.c_str()));
            return false;
        }
        active.push_back(rn);
    }
    if (active.empty()) return true;

    if (is_block_kind(old_v.kind)) {
        auto category_of = [](const SpecView& v, const std::string& name) -> std::string {
            for (const auto& p : v.inputs)
                if (p.name == name) return "input";
            for (const auto& p : v.outputs)
                if (p.name == name) return "output";
            for (const auto& p : v.resources)
                if (p.name == name) return "resource";
            for (const auto& c : v.calls)
                if (c.name == name) return "call";
            for (const auto& s : v.serves)
                if (s.name == name) return "serve";
            return "";
        };
        for (const auto& rn : active) {
            const std::string oc = category_of(old_v, rn.from);
            const std::string nc = category_of(new_view, rn.to);
            if (oc.empty()) {
                refuse(plan, "",
                       fmt("rename source port '%s' does not exist on %s", rn.from.c_str(), old_v.name.c_str()));
                return false;
            }
            if (nc.empty()) {
                refuse(plan, "",
                       fmt("rename target port '%s' does not exist in the new spec of %s", rn.to.c_str(),
                           old_v.name.c_str()));
                return false;
            }
            if (oc != nc) {
                refuse(plan, "",
                       fmt("cannot rename %s port '%s' to %s port '%s'", oc.c_str(), rn.from.c_str(), nc.c_str(),
                           rn.to.c_str()));
                return false;
            }
        }
        plan.port_renames = std::move(active);
        return true;
    }

    if (old_v.kind == "params" || old_v.kind == "hardware" || old_v.kind == "type" || old_v.kind == "msg") {
        std::set<std::string> old_names, new_names;
        for (const auto& f : old_v.fields) old_names.insert(f.name);
        for (const auto& f : new_view.fields) new_names.insert(f.name);
        for (const auto& rn : active) {
            if (!old_names.count(rn.from)) {
                refuse(plan, "",
                       fmt("rename source field '%s' does not exist on %s", rn.from.c_str(), old_v.name.c_str()));
                return false;
            }
            if (!new_names.count(rn.to)) {
                refuse(plan, "",
                       fmt("rename target field '%s' does not exist in the new spec of %s", rn.to.c_str(),
                           old_v.name.c_str()));
                return false;
            }
        }
        plan.field_renames = std::move(active);
        return true;
    }

    if (old_v.kind == "service") {
        std::set<std::string> old_req, new_req, old_res, new_res;
        for (const auto& f : old_v.request) old_req.insert(f.name);
        for (const auto& f : new_view.request) new_req.insert(f.name);
        for (const auto& f : old_v.response) old_res.insert(f.name);
        for (const auto& f : new_view.response) new_res.insert(f.name);
        for (const auto& rn : active) {
            const bool req_qual = rn.from.rfind("Request.", 0) == 0 && rn.to.rfind("Request.", 0) == 0;
            const bool res_qual = rn.from.rfind("Response.", 0) == 0 && rn.to.rfind("Response.", 0) == 0;
            if (req_qual) {
                if (!old_req.count(rn.from.substr(8)) || !new_req.count(rn.to.substr(8))) {
                    refuse(plan, "", fmt("invalid Request field rename '%s' -> '%s'", rn.from.c_str(), rn.to.c_str()));
                    return false;
                }
            } else if (res_qual) {
                if (!old_res.count(rn.from.substr(9)) || !new_res.count(rn.to.substr(9))) {
                    refuse(plan, "", fmt("invalid Response field rename '%s' -> '%s'", rn.from.c_str(), rn.to.c_str()));
                    return false;
                }
            } else {
                const bool in_req = old_req.count(rn.from) && new_req.count(rn.to);
                const bool in_res = old_res.count(rn.from) && new_res.count(rn.to);
                if (!in_req && !in_res) {
                    refuse(plan, "",
                           fmt("field rename '%s' -> '%s' does not match Request or Response fields on %s",
                               rn.from.c_str(), rn.to.c_str(), old_v.name.c_str()));
                    return false;
                }
            }
        }
        plan.field_renames = std::move(active);
        return true;
    }

    refuse(plan, "", fmt("renames are not supported for kind '%s'", old_v.kind.c_str()));
    return false;
}

void plan_cross_file_renames(const std::string& root, const Shown& old_shown, const SpecView& /*new_view*/,
                             const std::map<std::string, std::string>& unsaved, EditPlan& plan) {
    if (!plan.port_renames.empty()) {
        plan_port_renames_cross_file(root, old_shown, unsaved, plan);
    } else if (!plan.field_renames.empty()) {
        plan_field_renames_cross_file(root, old_shown, unsaved, plan);
    }
}

}  // namespace fw_cli
