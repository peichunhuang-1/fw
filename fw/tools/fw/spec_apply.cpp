// fw spec apply: classifies the edit a changed spec asks for and rewrites only the parts of the source it changes; a
// spec that changes nothing leaves the file byte for byte as it is.
//
//   fw spec apply <file>[#<name>] [--json] [--stdin-files] [--edits] [--rename <old>=<new>]... [--root <project>]
//
// Security: every target path, --stdin-files path, and emitted edit/create path is strictly validated under
// <projectRoot> via is_under_root() before reading or writing.
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "spec.hpp"

namespace fw_cli {
using fw::internal::json_string;

namespace {
unsigned char uc(char c) { return static_cast<unsigned char>(c); }

std::string trim(const std::string& s) {
    const auto b = s.find_first_not_of(" \t\r\n"), e = s.find_last_not_of(" \t\r\n");
    return b == std::string::npos ? "" : s.substr(b, e - b + 1);
}

std::string joined_sep(const std::vector<std::string>& items, const std::string& sep) {
    std::string out;
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i) out += sep;
        out += items[i];
    }
    return out;
}

std::string joined_csv(const std::vector<std::string>& items) { return joined_sep(items, ","); }

bool yaml_equal(const YAML::Node& a, const YAML::Node& b) {
    if (a.Type() != b.Type()) return false;
    switch (a.Type()) {
        case YAML::NodeType::Null:
        case YAML::NodeType::Undefined: return true;
        case YAML::NodeType::Scalar: {
            if (a.Scalar() == b.Scalar()) return true;
            // Compare unquoted JSON numbers numerically (e.g. 0 vs 0.0, 1 vs 1.0)
            if (a.Tag() != "!" && b.Tag() != "!" && json_number(a.Scalar()) && json_number(b.Scalar())) {
                try {
                    return std::stod(a.Scalar()) == std::stod(b.Scalar());
                } catch (...) {}
            }
            return false;
        }
        case YAML::NodeType::Sequence:
            if (a.size() != b.size()) return false;
            for (std::size_t i = 0; i < a.size(); ++i)
                if (!yaml_equal(a[i], b[i])) return false;
            return true;
        case YAML::NodeType::Map: {
            if (a.size() != b.size()) return false;
            for (const auto& kv : a) {
                const std::string k = kv.first.Scalar();
                if (!b[k] || !yaml_equal(kv.second, b[k])) return false;
            }
            return true;
        }
    }
    return false;
}

// Normalize a spec_json() document to compare two specs by meaning: ignore file & hints, and normalize unordered
// port/handler collections by their identity keys while preserving field/constant/value order.
YAML::Node normalize_spec_node(const std::string& json_text) {
    YAML::Node root = YAML::Load(json_text);
    if (!root.IsMap()) return root;
    root.remove("file");
    root.remove("hints");
    for (const char* key : {"inputs", "outputs", "resources", "calls", "serves"}) {
        if (root[key] && root[key].IsSequence()) {
            YAML::Node by_name(YAML::NodeType::Map);
            for (const YAML::Node& item : root[key]) {
                if (item.IsMap() && item["name"]) by_name[item["name"].Scalar()] = YAML::Clone(item);
            }
            root[key] = by_name;
        }
    }
    if (root["handlers"] && root["handlers"].IsSequence()) {
        YAML::Node by_key(YAML::NodeType::Map);
        for (const YAML::Node& h : root["handlers"]) {
            if (h.IsMap() && h["kind"]) {
                const std::string k = h["kind"].Scalar() + ":" + (h["method"] ? h["method"].Scalar() : "");
                by_key[k] = YAML::Clone(h);
            }
        }
        root["handlers"] = by_key;
    }
    return root;
}

bool is_block_kind(const std::string& kind) {
    return kind != "params" && kind != "hardware" && kind != "type" && kind != "enum" && kind != "msg" &&
           kind != "service" && kind != "file_validator";
}

bool is_class_block(const SpecView& v) {
    if (v.form == "class") return true;
    if (v.form == "function") return false;
    return v.kind == "device" || v.kind == "driver" || v.kind == "mcap_driver" || v.kind == "fs_plugin" ||
           v.kind == "bt_stateful";
}

// ---- Line/UTF-8-byte-column index (1-based line, 1-based UTF-8 byte column) ----
struct PosIndex {
    const std::string& text;
    std::vector<std::size_t> lines;

    explicit PosIndex(const std::string& t) : text(t), lines({0}) {
        for (std::size_t i = 0; i < t.size(); ++i)
            if (t[i] == '\n') lines.push_back(i + 1);
    }

    TextPos pos(std::size_t off) const {
        if (off > text.size()) off = text.size();
        const auto line = static_cast<std::size_t>(std::upper_bound(lines.begin(), lines.end(), off) - lines.begin());
        return {static_cast<int>(line), static_cast<int>(off - lines[line - 1] + 1)};
    }
};

struct RawEdit {
    std::size_t start = 0, end = 0;
    std::string text;
};

// Sort and coalesce adjacent/same-position RawEdits so emitted TextEdits never touch the same boundary (VS Code safe).
void finalize_raw_edits(std::vector<RawEdit>& edits) {
    std::sort(edits.begin(), edits.end(), [](const RawEdit& a, const RawEdit& b) {
        return a.start != b.start ? a.start < b.start : a.end < b.end;
    });
    std::vector<RawEdit> merged;
    merged.reserve(edits.size());
    for (auto& e : edits) {
        if (!merged.empty() && merged.back().end == e.start) {
            merged.back().end = e.end;
            merged.back().text += e.text;
        } else {
            merged.push_back(std::move(e));
        }
    }
    edits = std::move(merged);
}

TextEdit diff_to_edit(const std::string& rel, const std::string& before, const std::string& after) {
    std::size_t p = 0;
    const std::size_t min_len = std::min(before.size(), after.size());
    while (p < min_len && before[p] == after[p]) ++p;
    std::size_t s = 0;
    while (s < min_len - p && before[before.size() - 1 - s] == after[after.size() - 1 - s]) ++s;
    const PosIndex idx(before);
    return {rel, idx.pos(p), idx.pos(before.size() - s), after.substr(p, after.size() - p - s)};
}

// ---- Lightweight comment-blanking & literal skipping (matches spec_show.cpp) ----
bool is_digit_sep(const std::string& s, std::size_t i) { return s[i] == '\'' && i > 0 && std::isdigit(uc(s[i - 1])); }

std::size_t skip_literal(const std::string& s, std::size_t i) {
    if (s[i] == '"' && i > 0 && s[i - 1] == 'R') {
        const auto open = s.find('(', i);
        if (open == std::string::npos) return s.size();
        const std::string end = ")" + s.substr(i + 1, open - i - 1) + "\"";
        const auto close = s.find(end, open);
        return close == std::string::npos ? s.size() : close + end.size();
    }
    for (std::size_t j = i + 1; j < s.size(); ++j) {
        if (s[j] == '\\') ++j;
        else if (s[j] == s[i] || s[j] == '\n') return j + 1;
    }
    return s.size();
}

std::string blank_comments(const std::string& raw) {
    std::string s = raw;
    for (std::size_t i = 0; i < s.size();) {
        if ((s[i] == '"' || s[i] == '\'') && !is_digit_sep(s, i)) {
            i = skip_literal(s, i);
        } else if (s.compare(i, 2, "//") == 0) {
            while (i < s.size() && s[i] != '\n') s[i++] = ' ';
        } else if (s.compare(i, 2, "/*") == 0) {
            const auto end = s.find("*/", i + 2);
            for (const std::size_t stop = end == std::string::npos ? s.size() : end + 2; i < stop; ++i)
                if (s[i] != '\n') s[i] = ' ';
        } else {
            ++i;
        }
    }
    return s;
}

bool extract_first_quoted(const std::string& s, std::string& out) {
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '"') {
            out.clear();
            for (std::size_t j = i + 1; j < s.size(); ++j) {
                if (s[j] == '\\' && j + 1 < s.size()) {
                    out += s[++j];
                } else if (s[j] == '"') {
                    return true;
                } else {
                    out += s[j];
                }
            }
            return false;
        }
    }
    return false;
}

std::string extract_handler_method_from_clause(const std::string& clause_text) {
    const auto amp = clause_text.find('&');
    if (amp == std::string::npos) return {};
    std::size_t i = amp + 1;
    while (i < clause_text.size() && std::isspace(uc(clause_text[i]))) ++i;
    const std::size_t start = i;
    while (i < clause_text.size() &&
           (std::isalnum(uc(clause_text[i])) || clause_text[i] == '_' || clause_text[i] == ':'))
        ++i;
    const std::string full = clause_text.substr(start, i - start);
    const auto cc = full.rfind("::");
    return cc == std::string::npos ? full : full.substr(cc + 2);
}

// ---- Semantic comparison helpers for ports / calls / handlers / options ----
bool duration_same(const std::string& a, const std::string& b) {
    if (a == b) return true;
    if (a.empty() || b.empty()) return false;
    return duration_json(a) == duration_json(b);
}

bool type_same(const ViewType& a, const ViewType& b) { return a.id == b.id && a.cpp == b.cpp; }

bool port_same_ignoring_name(const ViewPort& a, const ViewPort& b) {
    return type_same(a.type, b.type) && a.role == b.role && a.device == b.device &&
           duration_same(a.watchdog, b.watchdog) && a.queue_depth == b.queue_depth &&
           a.queue_policy == b.queue_policy && duration_same(a.max_wait, b.max_wait) && a.init == b.init &&
           a.stream == b.stream && a.nonblocking == b.nonblocking && a.optional == b.optional &&
           a.coalesce == b.coalesce && a.guaranteed == b.guaranteed;
}

bool port_same(const ViewPort& a, const ViewPort& b) { return a.name == b.name && port_same_ignoring_name(a, b); }

bool call_same_ignoring_name(const ViewCall& a, const ViewCall& b) {
    return type_same(a.srv, b.srv) && a.max_inflight == b.max_inflight && duration_same(a.timeout, b.timeout);
}

std::string map_rename(const std::string& name, const std::map<std::string, std::string>& renamed_to) {
    const auto it = renamed_to.find(name);
    return it != renamed_to.end() ? it->second : name;
}

bool use_same_renamed(const ViewUse& a, const ViewUse& b, const std::map<std::string, std::string>& renamed_to) {
    return map_rename(a.port, renamed_to) == b.port && a.optional == b.optional;
}

bool handler_same_renamed(const ViewHandler& a, const ViewHandler& b,
                          const std::map<std::string, std::string>& renamed_to) {
    if (a.kind != b.kind || a.method != b.method || a.triggers.size() != b.triggers.size() ||
        a.emits.size() != b.emits.size() || a.catchup != b.catchup || map_rename(a.call, renamed_to) != b.call ||
        map_rename(a.serve, renamed_to) != b.serve || !duration_same(a.period, b.period) ||
        !duration_same(a.timeout, b.timeout) || !duration_same(a.max_wait, b.max_wait) ||
        a.uses.size() != b.uses.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.triggers.size(); ++i)
        if (map_rename(a.triggers[i], renamed_to) != b.triggers[i]) return false;
    for (std::size_t i = 0; i < a.emits.size(); ++i)
        if (map_rename(a.emits[i], renamed_to) != b.emits[i]) return false;
    for (std::size_t i = 0; i < a.uses.size(); ++i)
        if (!use_same_renamed(a.uses[i], b.uses[i], renamed_to)) return false;
    return true;
}

// Surgically replace quoted port name literals inside [span.start, span.end), skipping INIT(...) arguments!
void patch_quoted_port_names(const std::string& raw, const std::string& blanked, const SourceSpan& span,
                             const std::map<std::string, std::string>& renamed_to, std::vector<RawEdit>& raw_edits) {
    if (renamed_to.empty()) return;
    for (std::size_t i = span.start; i < span.end;) {
        // Skip INIT(...) completely so string default values are never confused with port names
        if (blanked.compare(i, 4, "INIT") == 0 &&
            (i == span.start || (!std::isalnum(uc(blanked[i - 1])) && blanked[i - 1] != '_'))) {
            std::size_t j = i + 4;
            while (j < span.end && std::isspace(uc(blanked[j]))) ++j;
            if (j < span.end && blanked[j] == '(') {
                int depth = 0;
                for (std::size_t k = j; k < span.end;) {
                    if ((blanked[k] == '"' || blanked[k] == '\'') && !is_digit_sep(blanked, k)) {
                        k = skip_literal(blanked, k);
                        continue;
                    }
                    if (blanked[k] == '(') ++depth;
                    else if (blanked[k] == ')' && --depth == 0) {
                        i = k + 1;
                        break;
                    }
                    ++k;
                }
                if (depth == 0) continue;
            }
        }
        if (blanked[i] == '"' && !is_digit_sep(blanked, i)) {
            const std::size_t end = skip_literal(blanked, i);
            if (end > i + 1 && end <= span.end && raw[end - 1] == '"') {
                const std::string val = raw.substr(i + 1, end - i - 2);
                const auto it = renamed_to.find(val);
                if (it != renamed_to.end()) { raw_edits.push_back({i + 1, end - 1, it->second}); }
            }
            i = end;
            continue;
        }
        if (blanked[i] == '\'' && !is_digit_sep(blanked, i)) {
            i = skip_literal(blanked, i);
            continue;
        }
        ++i;
    }
}

bool handler_same(const ViewHandler& a, const ViewHandler& b) {
    static const std::map<std::string, std::string> none;
    return handler_same_renamed(a, b, none);
}

bool options_same(const SpecOptions& a, const SpecOptions& b) {
    return a.threads == b.threads && a.reentrant == b.reentrant && a.restart_process == b.restart_process &&
           a.sync_exact == b.sync_exact && duration_same(a.sync_slop, b.sync_slop) &&
           duration_same(a.max_wait, b.max_wait);
}

// ---- Formatting helpers for block clauses and handler stubs (matches scaffold.cpp) ----
std::string format_port_options(const ViewPort& p) {
    std::string s;
    if (!p.queue_depth.empty()) s += ", QUEUE(" + p.queue_depth + ", " + p.queue_policy + ")";
    if (!p.max_wait.empty()) s += ", MAX_WAIT(" + p.max_wait + ")";
    if (!p.init.empty()) s += ", INIT(" + p.init + ")";
    if (!p.stream.empty()) s += ", STREAM(" + p.stream + ")";
    if (p.nonblocking) s += ", NONBLOCKING";
    if (p.coalesce) s += ", COALESCE";
    if (p.guaranteed) s += ", GUARANTEED";
    return s;
}

std::string spell_type(const ViewType& t, ScaffoldTypes& types) { return types.spelled(t.id, t.cpp); }

std::string spell_srv(const ViewType& t, ScaffoldTypes& types) { return types.srv_spelled(t.id, t.cpp); }

std::string format_input_tuple(const ViewPort& p, const std::string& block_kind, ScaffoldTypes& types) {
    const std::string t = spell_type(p.type, types);
    if (block_kind == "fs_plugin" || block_kind == "ros_output" || block_kind == "tf_output") {
        return "(\"" + p.name + "\", " + t + format_port_options(p) + ")";
    }
    if (p.role.empty()) return "(\"" + p.name + "\", " + t + format_port_options(p) + ")";
    return "(\"" + p.name + "\", " + t + ", " + p.role + format_port_options(p) + ")";
}

std::string format_output_tuple(const ViewPort& p, ScaffoldTypes& types) {
    return "(\"" + p.name + "\", " + spell_type(p.type, types) + format_port_options(p) + ")";
}

std::string format_resource_tuple(const ViewPort& p, ScaffoldTypes& types) {
    return "(\"" + p.name + "\", " + spell_type(p.type, types) + ", " + p.role + format_port_options(p) + ")";
}

std::string format_call_tuple(const ViewCall& c, ScaffoldTypes& types) {
    std::string s = "(\"" + c.name + "\", " + spell_srv(c.srv, types);
    if (!c.max_inflight.empty()) s += ", MAX_INFLIGHT(" + c.max_inflight + ")";
    if (!c.timeout.empty()) s += ", TIMEOUT(" + c.timeout + ")";
    return s + ")";
}

std::string format_handler_options(const ViewHandler& h) {
    std::string s;
    if (h.catchup) s += ", catchup";
    std::vector<std::string> u, e;
    for (const auto& x : h.uses) u.push_back("\"" + x.port + "\"");
    for (const auto& x : h.emits) e.push_back("\"" + x + "\"");
    if (!u.empty()) s += ", USES(" + joined_sep(u, ", ") + ")";
    if (!e.empty()) s += ", EMITS(" + joined_sep(e, ", ") + ")";
    if (!h.max_wait.empty()) s += ", MAX_WAIT(" + h.max_wait + ")";
    return s;
}

std::string handler_clause_word(const std::string& kind) {
    if (kind == "data") return "ON";
    if (kind == "sync") return "ON_SYNC";
    if (kind == "sync_timeout") return "SYNC_TIMEOUT";
    if (kind == "period") return "ON_PERIOD";
    if (kind == "emergency") return "ON_EMERGENCY";
    if (kind == "safe_stop") return "SAFE_STOP";
    if (kind == "reply") return "CALLS";
    if (kind == "serve") return "SERVES";
    if (kind == "eos") return "ON_EOS";
    if (kind == "configure") return "ON_CONFIGURE";
    if (kind == "activate") return "ON_ACTIVATE";
    if (kind == "deactivate") return "ON_DEACTIVATE";
    if (kind == "cleanup") return "ON_CLEANUP";
    if (kind == "tick") return "ON_TICK";
    if (kind == "start") return "ON_START";
    if (kind == "running") return "ON_RUNNING";
    if (kind == "halted") return "ON_HALTED";
    if (kind == "file_changed") return "ON_FILE_CHANGED";
    return {};
}

int clause_rank(const std::string& word) {
    if (word == "PREFIX") return 10;
    if (word == "ONE_INSTANCE") return 11;
    if (word == "SERVICE") return 12;
    if (word == "PARAMS") return 13;
    if (word == "INPUTS") return 20;
    if (word == "PERIOD") return 25;
    if (word == "RESOURCES") return 30;
    if (word == "OUTPUTS") return 40;
    if (word == "ON") return 50;
    if (word == "ON_SYNC") return 55;
    if (word == "SYNC_TIMEOUT") return 56;
    if (word == "ON_PERIOD") return 60;
    if (word == "ON_EMERGENCY") return 65;
    if (word == "WATCHDOG") return 66;
    if (word == "SAFE_STOP") return 67;
    if (word == "ON_TICK") return 70;
    if (word == "ON_START") return 71;
    if (word == "ON_RUNNING") return 72;
    if (word == "ON_HALTED") return 73;
    if (word == "CALLS") return 80;
    if (word == "SERVES") return 81;
    if (word == "ON_FILE_CHANGED") return 85;
    if (word == "ON_EOS") return 90;
    if (word == "ON_CONFIGURE") return 91;
    if (word == "ON_ACTIVATE") return 92;
    if (word == "ON_DEACTIVATE") return 93;
    if (word == "ON_CLEANUP") return 94;
    if (word == "ON_ERROR") return 95;
    if (word == "OPTIONS") return 100;
    return 99;
}

const ViewPort* find_port(const std::vector<ViewPort>& list, const std::string& name) {
    for (const auto& p : list)
        if (p.name == name) return &p;
    return nullptr;
}

const ViewCall* find_call(const std::vector<ViewCall>& list, const std::string& name) {
    for (const auto& c : list)
        if (c.name == name) return &c;
    return nullptr;
}

std::string format_options_clause(const SpecOptions& o) {
    std::vector<std::string> said;
    if (!o.threads.empty()) said.push_back("THREADS(" + o.threads + ")");
    if (o.reentrant) said.push_back("FW_REENTRANT");
    if (o.restart_process) said.push_back("RESTART_PROCESS");
    if (o.sync_exact) said.push_back("SYNC_EXACT");
    if (!o.sync_slop.empty()) said.push_back("SYNC_SLOP(" + o.sync_slop + ")");
    if (!o.max_wait.empty()) said.push_back("MAX_WAIT(" + o.max_wait + ")");
    return said.empty() ? "" : ("OPTIONS(" + joined_sep(said, ", ") + ")");
}

std::string format_handler_clause(const SpecView& v, const ViewHandler& h, ScaffoldTypes& types,
                                  const std::string& preserved_first_arg = "") {
    const std::string fn = "&" + v.name + "::" + h.method;
    if (v.kind == "fs_plugin") {
        if (h.kind == "data" && !h.triggers.empty()) return "ON(\"" + h.triggers[0] + "\", " + fn + ")";
        if (h.kind == "serve") {
            const ViewCall* c = find_call(v.serves, h.serve);
            const std::string tup = !preserved_first_arg.empty() ? preserved_first_arg
                                                                 : (c ? format_call_tuple(*c, types) : "");
            return "SERVES(" + tup + ", " + fn + ")";
        }
        return handler_clause_word(h.kind) + "(" + fn + ")";
    }
    if (h.kind == "data" || h.kind == "emergency") {
        const ViewPort* p = h.triggers.empty() ? nullptr : find_port(v.inputs, h.triggers[0]);
        const std::string tup = !preserved_first_arg.empty()
                                    ? preserved_first_arg
                                    : (p ? ("(\"" + p->name + "\", " + spell_type(p->type, types) + ", trigger" +
                                            format_port_options(*p) + ")")
                                         : "");
        return std::string(h.kind == "emergency" ? "ON_EMERGENCY(" : "ON(") + tup + ", " + fn +
               format_handler_options(h) + ")";
    }
    if (h.kind == "sync") {
        std::string tup = preserved_first_arg;
        if (tup.empty()) {
            std::vector<std::string> group;
            for (const auto& tn : h.triggers) {
                if (const ViewPort* p = find_port(v.inputs, tn))
                    group.push_back("(\"" + p->name + "\", " + spell_type(p->type, types) + format_port_options(*p) +
                                    ")");
            }
            tup = "(" + joined_sep(group, ", ") + ")";
        }
        return "ON_SYNC(" + tup + ", " + fn + format_handler_options(h) + ")";
    }
    if (h.kind == "sync_timeout") {
        const std::string t = !preserved_first_arg.empty() ? preserved_first_arg : h.timeout;
        return "SYNC_TIMEOUT(" + t + ", " + fn + format_handler_options(h) + ")";
    }
    if (h.kind == "period") {
        const std::string t = !preserved_first_arg.empty() ? preserved_first_arg : h.period;
        return "ON_PERIOD(" + t + ", " + fn + format_handler_options(h) + ")";
    }
    if (h.kind == "safe_stop") { return "SAFE_STOP(" + fn + format_handler_options(h) + ")"; }
    if (h.kind == "reply" || h.kind == "serve") {
        const bool reply = h.kind == "reply";
        const ViewCall* c = find_call(reply ? v.calls : v.serves, reply ? h.call : h.serve);
        const std::string tup = !preserved_first_arg.empty() ? preserved_first_arg
                                                             : (c ? format_call_tuple(*c, types) : "");
        return std::string(reply ? "CALLS(" : "SERVES(") + tup + ", " + fn + format_handler_options(h) + ")";
    }
    return handler_clause_word(h.kind) + "(" + fn + format_handler_options(h) + ")";
}

// ---- Handler parameter slots, to match a method's signature and keep what is the user's ----
struct ParamSlot {
    std::string key;        // semantic identity (e.g. "trigger:imu", "use:params", "emit:out")
    std::string type_sig;   // canonical type/optionality/access signature to detect changes
    std::string formatted;  // freshly formatted C++ parameter (used for new or changed slots)
};

std::string format_resource_param(const ViewPort& r, ScaffoldTypes& types) {
    const std::string t = spell_type(r.type, types);
    if (r.type.id == "fw/File") return (r.role == "read_write" ? "fw::File& " : "const fw::File& ") + r.name;
    if (r.nonblocking) return "fw::Optional<fw::Read<" + t + ">> " + r.name;
    return (r.role == "read" ? "fw::Read<" : "fw::Write<") + t + "> " + r.name;
}

std::string format_input_param(const ViewPort& i, bool optional, ScaffoldTypes& types) {
    const std::string t = spell_type(i.type, types);
    return optional ? ("fw::Optional<const " + t + "&> " + i.name) : ("const " + t + "& " + i.name);
}

std::vector<ParamSlot> function_or_operator_slots(const SpecView& v, ScaffoldTypes& types) {
    std::vector<ParamSlot> slots;
    for (const auto& i : v.inputs) {
        const std::string t = spell_type(i.type, types);
        if (i.role == "inout") {
            slots.push_back({"inout:" + i.name, "inout:" + i.type.id + ":" + t, "fw::InOut<" + t + ">& " + i.name});
        } else {
            slots.push_back({"in:" + i.name, "in:" + i.type.id + ":" + t + ":" + (i.optional ? "opt" : "req"),
                             format_input_param(i, i.optional, types)});
        }
    }
    for (const auto& x : v.resources) {
        const std::string t = spell_type(x.type, types);
        slots.push_back({"res:" + x.name,
                         "res:" + x.type.id + ":" + t + ":" + x.role + ":" + (x.nonblocking ? "nb" : "b"),
                         format_resource_param(x, types)});
    }
    for (const auto& o : v.outputs) {
        const std::string t = spell_type(o.type, types);
        slots.push_back({"out:" + o.name, "out:" + o.type.id + ":" + t, t + "& " + o.name});
    }
    return slots;
}

std::string handler_return_type(const SpecView& v, const ViewHandler& h) {
    if (h.kind == "emergency") return "bool";
    if (v.kind == "bt_action" || v.kind == "bt_stateful") {
        if (h.kind == "tick" || h.kind == "start" || h.kind == "running") return "fw::BtStatus";
    }
    if (v.kind == "bt_condition" && h.kind == "tick") return "bool";
    return "void";
}

std::vector<ParamSlot> handler_param_slots(const SpecView& v, const ViewHandler& h, ScaffoldTypes& types) {
    std::vector<ParamSlot> slots;
    if (v.kind == "fs_plugin") {
        slots.push_back({"plugin_ctx", "plugin_ctx", "fw::PluginContext& ctx"});
        if (h.kind == "data" && !h.triggers.empty()) {
            if (const ViewPort* p = find_port(v.inputs, h.triggers[0])) {
                const std::string t = spell_type(p->type, types);
                slots.push_back(
                    {"trigger:" + p->name, "trigger:" + p->type.id + ":" + t, "const " + t + "& " + p->name});
            }
        } else if (h.kind == "serve") {
            if (const ViewCall* c = find_call(v.serves, h.serve)) {
                const std::string srv = spell_srv(c->srv, types);
                slots.push_back({"serve_req:" + c->name, "serve_req:" + c->srv.id + ":" + srv,
                                 "const " + srv + "::Request& request"});
                slots.push_back({"serve_resp:" + c->name, "serve_resp:" + c->srv.id + ":" + srv,
                                 "fw::Responder<" + srv + "> responder"});
            }
        }
        return slots;
    }

    const bool uses_call = std::any_of(h.uses.begin(), h.uses.end(),
                                       [&](const ViewUse& u) { return find_call(v.calls, u.port) != nullptr; });
    if (uses_call) slots.push_back({"ctx", "ctx", "fw::Context& ctx"});

    if (h.kind == "data" || h.kind == "emergency") {
        for (const auto& tn : h.triggers) {
            if (const ViewPort* p = find_port(v.inputs, tn)) {
                const std::string t = spell_type(p->type, types);
                slots.push_back(
                    {"trigger:" + p->name, "trigger:" + p->type.id + ":" + t, "const " + t + "& " + p->name});
            }
        }
    } else if (h.kind == "sync" || h.kind == "sync_timeout") {
        const bool opt = h.kind == "sync_timeout";
        for (const auto& tn : h.triggers) {
            if (const ViewPort* p = find_port(v.inputs, tn)) {
                const std::string t = spell_type(p->type, types);
                slots.push_back({"trigger:" + p->name, "trigger:" + p->type.id + ":" + t + ":" + (opt ? "opt" : "req"),
                                 format_input_param(*p, opt, types)});
            }
        }
    } else if (h.kind == "safe_stop") {
        slots.push_back({"stop_reason", "stop_reason", "fw::StopReason why"});
    } else if (h.kind == "reply") {
        if (const ViewCall* c = find_call(v.calls, h.call)) {
            const std::string srv = spell_srv(c->srv, types);
            slots.push_back(
                {"reply:" + c->name, "reply:" + c->srv.id + ":" + srv, "const fw::Reply<" + srv + ">& reply"});
        }
    } else if (h.kind == "serve") {
        if (const ViewCall* c = find_call(v.serves, h.serve)) {
            const std::string srv = spell_srv(c->srv, types);
            slots.push_back(
                {"serve_req:" + c->name, "serve_req:" + c->srv.id + ":" + srv, "const " + srv + "::Request& request"});
            slots.push_back({"serve_resp:" + c->name, "serve_resp:" + c->srv.id + ":" + srv,
                             "fw::Responder<" + srv + "> responder"});
        }
    }

    for (const auto& u : h.uses) {
        if (find_call(v.calls, u.port)) continue;
        if (const ViewPort* r = find_port(v.resources, u.port)) {
            const std::string t = spell_type(r->type, types);
            slots.push_back({"use:" + r->name,
                             "res:" + r->type.id + ":" + t + ":" + r->role + ":" + (r->nonblocking ? "nb" : "b"),
                             format_resource_param(*r, types)});
        } else if (const ViewPort* in = find_port(v.inputs, u.port)) {
            const std::string t = spell_type(in->type, types);
            if (in->role == "inout") {
                slots.push_back(
                    {"use:" + in->name, "inout:" + in->type.id + ":" + t, "fw::InOut<" + t + ">& " + in->name});
            } else {
                const bool opt = u.optional || h.kind == "safe_stop";
                slots.push_back({"use:" + in->name, "in:" + in->type.id + ":" + t + ":" + (opt ? "opt" : "req"),
                                 format_input_param(*in, opt, types)});
            }
        }
    }
    const bool plain_emits = (v.kind == "bt_action" || v.kind == "bt_stateful" || v.kind == "bt_condition") &&
                             (h.kind == "tick" || h.kind == "start" || h.kind == "running");
    for (const auto& en : h.emits) {
        if (const ViewPort* o = find_port(v.outputs, en)) {
            const std::string t = spell_type(o->type, types);
            const std::string param = plain_emits ? (t + "& " + o->name) : ("fw::Optional<" + t + ">& " + o->name);
            slots.push_back(
                {"emit:" + o->name, "out:" + o->type.id + ":" + t + ":" + (plain_emits ? "plain" : "opt"), param});
        }
    }
    return slots;
}

bool slots_equal(const std::vector<ParamSlot>& a, const std::vector<ParamSlot>& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (a[i].key != b[i].key || a[i].type_sig != b[i].type_sig) return false;
    return true;
}

std::vector<ParamSlot> rename_slots(std::vector<ParamSlot> slots,
                                    const std::map<std::string, std::string>& renamed_to) {
    if (renamed_to.empty()) return slots;
    for (auto& s : slots) {
        const auto col = s.key.find(':');
        if (col == std::string::npos) continue;
        const std::string port = s.key.substr(col + 1);
        const auto it = renamed_to.find(port);
        if (it != renamed_to.end()) s.key = s.key.substr(0, col + 1) + it->second;
    }
    return slots;
}

std::string format_signature(const std::string& ret, const std::string& name, const std::vector<ParamSlot>& slots) {
    std::vector<std::string> ps;
    for (const auto& s : slots) ps.push_back(s.formatted);
    return ret + " " + name + "(" + joined_sep(ps, ", ") + ")";
}

std::string format_handler_stub(const SpecView& v, const ViewHandler& h, const std::vector<ParamSlot>& slots) {
    const std::string ret = handler_return_type(v, h);
    const std::string sig = format_signature(ret, h.method, slots);
    std::string body = "    " + sig + " {\n        // TODO: " + h.kind + " handler\n";
    if (ret == "bool") body += "        return false;\n";
    else if (ret == "fw::BtStatus") body += "        return fw::BtStatus::Success;\n";
    body += "    }\n";
    return body;
}

// ---- C++ Class / Function declaration scanner (exact unique match & arity verification) ----
struct MethodDecl {
    std::string name;
    std::size_t param_open = 0, param_close = 0;
    int line = 0;
    std::vector<std::string> raw_params;
};

struct ClassScope {
    bool found = false;
    std::size_t open_brace = 0, close_brace = 0;
    std::size_t public_insert_at = 0;
    bool needs_public_label = false;
    std::vector<MethodDecl> methods;
};

std::vector<std::string> split_cpp_params(const std::string& raw, const std::string& blanked, std::size_t open,
                                          std::size_t close) {
    std::vector<std::string> out;
    int paren = 0, angle = 0, brace = 0, bracket = 0;
    std::size_t start = open + 1;
    for (std::size_t i = open + 1; i < close; ++i) {
        const char c = blanked[i];
        if ((c == '"' || c == '\'') && !is_digit_sep(blanked, i)) {
            i = skip_literal(blanked, i) - 1;
            continue;
        }
        if (c == '(') ++paren;
        else if (c == ')' && paren > 0) --paren;
        else if (c == '<') ++angle;
        else if (c == '>' && angle > 0) --angle;
        else if (c == '{') ++brace;
        else if (c == '}' && brace > 0) --brace;
        else if (c == '[') ++bracket;
        else if (c == ']' && bracket > 0) --bracket;
        else if (c == ',' && paren == 0 && angle == 0 && brace == 0 && bracket == 0) {
            out.push_back(trim(raw.substr(start, i - start)));
            start = i + 1;
        }
    }
    const std::string last = trim(raw.substr(start, close - start));
    if (!last.empty() || !out.empty()) out.push_back(last);
    if (out.size() == 1 && out[0] == "void") out.clear();
    return out;
}

std::size_t find_matching(const std::string& s, std::size_t open, char oc, char cc) {
    int depth = 0;
    for (std::size_t i = open; i < s.size(); ++i) {
        const char c = s[i];
        if ((c == '"' || c == '\'') && !is_digit_sep(s, i)) {
            i = skip_literal(s, i) - 1;
            continue;
        }
        if (c == oc) ++depth;
        else if (c == cc && --depth == 0) return i;
    }
    return std::string::npos;
}

bool is_word_char(char c) { return std::isalnum(uc(c)) || c == '_'; }

// Scan method declarations at depth 1 inside [range_start, range_end) (for a class body or free functions).
std::vector<MethodDecl> scan_methods_in_range(const std::string& raw, const std::string& blanked, const PosIndex& idx,
                                              std::size_t range_start, std::size_t range_end,
                                              bool skip_top_namespaces = false) {
    std::vector<MethodDecl> out;
    int brace_depth = 0;
    for (std::size_t i = range_start; i < range_end;) {
        const char c = blanked[i];
        if ((c == '"' || c == '\'') && !is_digit_sep(blanked, i)) {
            i = skip_literal(blanked, i);
            continue;
        }
        if (c == '{') {
            // If scanning free functions, enter anonymous/named namespace bodies without incrementing depth
            if (skip_top_namespaces && brace_depth == 0) {
                ++i;
                continue;
            }
            ++brace_depth;
            ++i;
            continue;
        }
        if (c == '}') {
            if (brace_depth > 0) --brace_depth;
            ++i;
            continue;
        }
        if (brace_depth > 0) {
            ++i;
            continue;
        }
        if (std::isalpha(uc(c)) || c == '_') {
            std::size_t j = i;
            while (j < range_end && is_word_char(blanked[j])) ++j;
            std::string word = blanked.substr(i, j - i);
            // Skip keywords that take parentheses
            if (word == "if" || word == "for" || word == "while" || word == "switch" || word == "catch" ||
                word == "return" || word == "sizeof" || word == "alignof" || word == "decltype" ||
                word == "static_assert" || word == "namespace" || word == "class" || word == "struct" ||
                word == "enum" || word == "using" || word == "template") {
                i = j;
                continue;
            }
            std::size_t k = j;
            while (k < range_end && std::isspace(uc(blanked[k]))) ++k;
            // Handle operator()
            if (word == "operator" && k + 1 < range_end && blanked[k] == '(' && blanked[k + 1] == ')') {
                word = "operator()";
                k += 2;
                while (k < range_end && std::isspace(uc(blanked[k]))) ++k;
            }
            if (k < range_end && blanked[k] == '(') {
                const std::size_t close = find_matching(blanked, k, '(', ')');
                if (close != std::string::npos && close < range_end) {
                    // Check what follows ')' (skipping const / noexcept / override / final / trailing attrs)
                    std::size_t after = close + 1;
                    while (after < range_end) {
                        while (after < range_end && std::isspace(uc(blanked[after]))) ++after;
                        if (after < range_end && (std::isalpha(uc(blanked[after])) || blanked[after] == '_')) {
                            std::size_t wend = after;
                            while (wend < range_end && is_word_char(blanked[wend])) ++wend;
                            const std::string q = blanked.substr(after, wend - after);
                            if (q == "const" || q == "noexcept" || q == "override" || q == "final") {
                                after = wend;
                                continue;
                            }
                        }
                        break;
                    }
                    // A function/method has '{' or ';' (or ':' for ctor initializer) after its signature
                    if (after < range_end && (blanked[after] == '{' || blanked[after] == ';')) {
                        MethodDecl md;
                        md.name = word;
                        md.param_open = k;
                        md.param_close = close;
                        md.line = idx.pos(i).line;
                        md.raw_params = split_cpp_params(raw, blanked, k, close);
                        out.push_back(std::move(md));
                        if (blanked[after] == '{') {
                            const std::size_t body_end = find_matching(blanked, after, '{', '}');
                            i = (body_end != std::string::npos) ? body_end + 1 : after + 1;
                        } else {
                            i = after + 1;
                        }
                        continue;
                    }
                }
            }
            i = j;
            continue;
        }
        ++i;
    }
    return out;
}

ClassScope find_class_scope(const std::string& raw, const std::string& blanked, const PosIndex& idx,
                            const std::string& name, std::size_t limit) {
    ClassScope cs;
    for (std::size_t i = 0; i < limit;) {
        const char c = blanked[i];
        if ((c == '"' || c == '\'') && !is_digit_sep(blanked, i)) {
            i = skip_literal(blanked, i);
            continue;
        }
        if (std::isalpha(uc(c)) || c == '_') {
            std::size_t j = i;
            while (j < limit && is_word_char(blanked[j])) ++j;
            const std::string kw = blanked.substr(i, j - i);
            if (kw == "class" || kw == "struct") {
                std::size_t k = j;
                while (k < limit && std::isspace(uc(blanked[k]))) ++k;
                std::size_t nend = k;
                while (nend < limit && is_word_char(blanked[nend])) ++nend;
                if (blanked.substr(k, nend - k) == name) {
                    std::size_t p = nend;
                    while (p < limit && blanked[p] != '{' && blanked[p] != ';') ++p;
                    if (p < limit && blanked[p] == '{') {
                        const std::size_t close = find_matching(blanked, p, '{', '}');
                        if (close != std::string::npos) {
                            cs.found = true;
                            cs.open_brace = p;
                            cs.close_brace = close;
                            cs.methods = scan_methods_in_range(raw, blanked, idx, p + 1, close, false);
                            // Choose insertion point for new public handler stubs: right before the first
                            // private:/protected: section after public:, or before close_brace
                            bool is_public = (kw == "struct");
                            cs.public_insert_at = close;
                            cs.needs_public_label = !is_public;
                            int depth = 0;
                            for (std::size_t q = p + 1; q < close;) {
                                const char ch = blanked[q];
                                if ((ch == '"' || ch == '\'') && !is_digit_sep(blanked, q)) {
                                    q = skip_literal(blanked, q);
                                    continue;
                                }
                                if (ch == '{') {
                                    ++depth;
                                    ++q;
                                    continue;
                                }
                                if (ch == '}') {
                                    if (depth > 0) --depth;
                                    ++q;
                                    continue;
                                }
                                if (depth == 0 && (std::isalpha(uc(ch)) || ch == '_')) {
                                    std::size_t wend = q;
                                    while (wend < close && is_word_char(blanked[wend])) ++wend;
                                    const std::string label = blanked.substr(q, wend - q);
                                    std::size_t col = wend;
                                    while (col < close && std::isspace(uc(blanked[col]))) ++col;
                                    if (col < close && blanked[col] == ':' &&
                                        (col + 1 >= close || blanked[col + 1] != ':')) {
                                        if (label == "public") {
                                            is_public = true;
                                            cs.needs_public_label = false;
                                            cs.public_insert_at = close;
                                        } else if (label == "private" || label == "protected") {
                                            if (is_public && cs.public_insert_at == close) {
                                                // Insert at the start of the line holding private:/protected:
                                                std::size_t line_start = q;
                                                while (line_start > p + 1 && raw[line_start - 1] != '\n') --line_start;
                                                cs.public_insert_at = line_start;
                                            }
                                            is_public = false;
                                        }
                                    }
                                    q = wend;
                                    continue;
                                }
                                ++q;
                            }
                            return cs;
                        }
                    }
                }
            }
            i = j;
            continue;
        }
        ++i;
    }
    return cs;
}

// Build updated parameter list string preserving unchanged user parameter text (names, fw::Msg<T>, T&).
std::string build_preserved_params(const std::vector<ParamSlot>& old_slots, const std::vector<ParamSlot>& new_slots,
                                   const std::vector<std::string>& orig_params) {
    std::map<std::string, std::size_t> old_by_key;
    for (std::size_t i = 0; i < old_slots.size(); ++i) old_by_key[old_slots[i].key] = i;
    std::vector<std::string> out;
    out.reserve(new_slots.size());
    for (const auto& ns : new_slots) {
        const auto it = old_by_key.find(ns.key);
        if (it != old_by_key.end() && old_slots[it->second].type_sig == ns.type_sig &&
            it->second < orig_params.size()) {
            out.push_back(orig_params[it->second]);
        } else {
            out.push_back(ns.formatted);
        }
    }
    return joined_sep(out, ", ");
}

// Compute removal byte range for a top-level clause inside FW_REGISTER_...(...) (includes leading ',' and indent).
RawEdit remove_clause_edit(const std::string& /*raw*/, const std::string& blanked, std::size_t prev_end,
                           const SourceSpan& span) {
    // Walk backwards from span.start across whitespace to find the preceding comma
    std::size_t del_start = span.start;
    while (del_start > prev_end && std::isspace(uc(blanked[del_start - 1]))) --del_start;
    if (del_start > prev_end && blanked[del_start - 1] == ',') --del_start;
    return {del_start, span.end, ""};
}

// Detect indentation used by existing clauses in the registration macro (defaults to 4 spaces).
std::string detect_clause_indent(const std::string& raw, const Shown& shown) {
    if (!shown.clauses.empty()) {
        std::size_t s = shown.clauses[0].span.start;
        std::size_t ls = s;
        while (ls > 0 && raw[ls - 1] != '\n') --ls;
        bool all_ws = true;
        for (std::size_t i = ls; i < s; ++i)
            if (raw[i] != ' ' && raw[i] != '\t') all_ws = false;
        if (all_ws && s > ls) return raw.substr(ls, s - ls);
    }
    return "    ";
}

// ---- Partial rewrite of a block's registration and class ----
void plan_block_edits(const std::string& root, const Shown& old_shown, const std::string& raw, const SpecView& new_view,
                      const std::map<std::string, std::string>& unsaved, EditPlan& plan) {
    const SpecView& old_v = old_shown.view;
    const std::string blanked = blank_comments(raw);
    const PosIndex idx(raw);
    std::map<std::string, std::string> renamed_to, renamed_from;
    for (const auto& rn : plan.port_renames) {
        renamed_to[rn.from] = rn.to;
        renamed_from[rn.to] = rn.from;
    }

    // 1) Collect types for formatting new/modified ports, calls, serves, and missing #includes / build files
    ScaffoldTypes types;
    std::vector<std::string> unread;
    for (const auto& t : collect_types(root, unread, unsaved)) {
        if (t.source == "package" && !t.header.empty() && !t.cpp.empty()) {
            types.own[t.id] = {t.cpp, t.header};
            if (!t.cmake_package.empty()) types.own_pkg[t.id] = {t.cmake_package, t.cmake_target};
        }
    }
    if (new_view.kind == "ros_input" || new_view.kind == "ros_output" || new_view.kind == "tf_output" ||
        new_view.kind == "ros_service_in" || new_view.kind == "ros_service_out") {
        types.ros = true;
    }
    for (const auto& i : new_view.inputs) spell_type(i.type, types);
    for (const auto& o : new_view.outputs) spell_type(o.type, types);
    for (const auto& r : new_view.resources) spell_type(r.type, types);
    for (const auto& c : new_view.calls) spell_srv(c.srv, types);
    for (const auto& s : new_view.serves) spell_srv(s.srv, types);
    if (!new_view.params.id.empty() || !new_view.params.cpp.empty()) spell_type(new_view.params, types);
    if (!new_view.srv.id.empty() || !new_view.srv.cpp.empty()) spell_srv(new_view.srv, types);

    std::vector<RawEdit> raw_edits;
    // Map anchor byte offset -> ordered list of (rank, clause_text) insertions
    std::map<std::size_t, std::vector<std::pair<int, std::string>>> clause_inserts;
    const std::string indent = detect_clause_indent(raw, old_shown);

    const std::size_t name_end = old_shown.spans.count("/name") ? old_shown.spans.at("/name").end
                                                                : old_shown.reg_span.start;

    auto schedule_insert_clause = [&](const std::string& word, const std::string& clause_text) {
        const int rk = clause_rank(word);
        std::size_t anchor = name_end;
        // Rule 1: after the last existing clause with the same word
        bool matched_same = false;
        for (const auto& cs : old_shown.clauses) {
            if (cs.word == word) {
                anchor = cs.span.end;
                matched_same = true;
            }
        }
        // Rule 2: if no same-word clause, after the last existing clause whose standard rank <= rk
        if (!matched_same) {
            for (const auto& cs : old_shown.clauses) {
                if (clause_rank(cs.word) <= rk) anchor = cs.span.end;
            }
        }
        clause_inserts[anchor].push_back({rk, clause_text});
    };

    auto prev_end_of_clause = [&](std::size_t ci) -> std::size_t {
        return ci == 0 ? name_end : old_shown.clauses[ci - 1].span.end;
    };

    // Determine whether trigger/sync inputs live inline in ON/ON_EMERGENCY/ON_SYNC vs in INPUTS(...)
    const bool has_inline_handler_clauses = std::any_of(old_shown.clauses.begin(), old_shown.clauses.end(),
                                                        [](const ClauseSpan& cs) {
                                                            return cs.word == "ON" || cs.word == "ON_SYNC" ||
                                                                   cs.word == "ON_EMERGENCY" || cs.word == "ON_PERIOD";
                                                        }) ||
                                            (new_view.kind == "algorithm" && new_view.form == "class" &&
                                             std::any_of(new_view.handlers.begin(), new_view.handlers.end(),
                                                         [](const ViewHandler& h) {
                                                             return h.kind == "data" || h.kind == "sync" ||
                                                                    h.kind == "emergency" || h.kind == "period";
                                                         }));
    const bool inline_triggers = (new_view.kind == "algorithm" && new_view.form == "class" &&
                                  has_inline_handler_clauses);
    const bool is_call_operator = (new_view.kind == "algorithm" && new_view.form == "class" &&
                                   !has_inline_handler_clauses);

    // 2) Port-list clauses: INPUTS, OUTPUTS, RESOURCES
    auto filter_inputs_for_clause = [&](const SpecView& v) -> std::vector<ViewPort> {
        std::vector<ViewPort> out;
        if (v.kind == "driver") return out;
        for (const auto& i : v.inputs) {
            if (inline_triggers && (i.role == "trigger" || i.role == "sync")) continue;
            out.push_back(i);
        }
        return out;
    };

    auto edit_port_list_clause = [&](const std::string& word, const std::vector<ViewPort>& old_list,
                                     const std::vector<ViewPort>& new_list,
                                     const std::function<std::string(const ViewPort&)>& fmt_tuple) {
        // Check if unchanged
        bool same = (old_list.size() == new_list.size());
        for (std::size_t i = 0; same && i < old_list.size(); ++i)
            if (!port_same(old_list[i], new_list[i])) same = false;
        if (same) return;

        // Locate existing clause
        std::size_t ci = old_shown.clauses.size();
        for (std::size_t i = 0; i < old_shown.clauses.size(); ++i) {
            if (old_shown.clauses[i].word == word) {
                ci = i;
                break;
            }
        }
        if (ci == old_shown.clauses.size()) {
            if (!new_list.empty()) {
                std::vector<std::string> tups;
                for (const auto& p : new_list) tups.push_back(fmt_tuple(p));
                schedule_insert_clause(word, word + "(" + joined_sep(tups, ", ") + ")");
            }
            return;
        }
        const ClauseSpan& cs = old_shown.clauses[ci];
        if (new_list.empty()) {
            raw_edits.push_back(remove_clause_edit(raw, blanked, prev_end_of_clause(ci), cs.span));
            return;
        }

        // Map existing tuple spans by port name
        std::map<std::string, std::pair<const ViewPort*, SourceSpan>> old_map;
        std::vector<std::string> old_order;
        for (const auto& arg : cs.args) {
            std::string pname;
            if (extract_first_quoted(raw.substr(arg.start, arg.end - arg.start), pname)) {
                old_order.push_back(pname);
                old_map[pname] = {find_port(old_list, pname), arg};
            }
        }

        // Check if surviving ports preserve their original relative order (mapping explicit renames)
        std::vector<std::string> surviving_old, surviving_new;
        std::set<std::string> new_names, old_mapped_names;
        for (const auto& p : new_list) new_names.insert(p.name);
        for (const auto& n : old_order) old_mapped_names.insert(map_rename(n, renamed_to));
        for (const auto& n : old_order) {
            const std::string mn = map_rename(n, renamed_to);
            if (new_names.count(mn)) surviving_old.push_back(mn);
        }
        for (const auto& p : new_list)
            if (old_mapped_names.count(p.name)) surviving_new.push_back(p.name);

        // Without reordering (changes, renames and deletions in place, additions at the end): one edit per tuple
        bool can_tuple_patch = (surviving_old == surviving_new) && !cs.args.empty();
        // Also verify all new ports are either replacing/renaming existing or appended at the end
        if (can_tuple_patch) {
            bool seen_new = false;
            for (const auto& p : new_list) {
                if (!old_mapped_names.count(p.name)) seen_new = true;
                else if (seen_new) {
                    can_tuple_patch = false;
                    break;
                }
            }
        }
        if (can_tuple_patch && !surviving_old.empty()) {
            // Patch the changed and renamed tuples, delete the removed ones (edits never overlap), append the new ones
            std::size_t last_surviving_end = 0;
            bool seen_surviving = false;
            for (std::size_t i = 0; i < cs.args.size(); ++i) {
                std::string pname;
                extract_first_quoted(raw.substr(cs.args[i].start, cs.args[i].end - cs.args[i].start), pname);
                const std::string mapped = map_rename(pname, renamed_to);
                const ViewPort* np = find_port(new_list, mapped);
                const ViewPort* op = find_port(old_list, pname);
                if (!np) {
                    if (seen_surviving) {
                        std::size_t ds = cs.args[i].start;
                        while (ds > cs.span.start && std::isspace(uc(blanked[ds - 1]))) --ds;
                        if (ds > cs.span.start && blanked[ds - 1] == ',') --ds;
                        raw_edits.push_back({ds, cs.args[i].end, ""});
                    } else if (i + 1 < cs.args.size()) {
                        raw_edits.push_back({cs.args[i].start, cs.args[i + 1].start, ""});
                    }
                } else {
                    seen_surviving = true;
                    last_surviving_end = cs.args[i].end;
                    if (op && port_same_ignoring_name(*op, *np)) {
                        if (pname != mapped) {
                            // Pure port rename: surgically replace only the quoted port name inside the tuple!
                            patch_quoted_port_names(raw, blanked, cs.args[i], {{pname, mapped}}, raw_edits);
                        }
                    } else if (!op || !port_same(*op, *np)) {
                        raw_edits.push_back({cs.args[i].start, cs.args[i].end, fmt_tuple(*np)});
                    }
                }
            }
            std::vector<std::string> added;
            for (const auto& p : new_list)
                if (!old_mapped_names.count(p.name)) added.push_back(fmt_tuple(p));
            if (!added.empty()) {
                raw_edits.push_back({last_surviving_end, last_surviving_end, ", " + joined_sep(added, ", ")});
            }
            return;
        }

        // Reordered or all-replaced: rewrite inner tuple list while preserving verbatim bytes of unchanged tuples!
        std::vector<std::string> tups;
        for (const auto& np : new_list) {
            const std::string orig_name = renamed_from.count(np.name) ? renamed_from[np.name] : np.name;
            const auto it = old_map.find(orig_name);
            if (it != old_map.end() && it->second.first && port_same(*it->second.first, np)) {
                tups.push_back(raw.substr(it->second.second.start, it->second.second.end - it->second.second.start));
            } else {
                tups.push_back(fmt_tuple(np));
            }
        }
        raw_edits.push_back({cs.span.start, cs.span.end, word + "(" + joined_sep(tups, ", ") + ")"});
    };

    edit_port_list_clause("INPUTS", filter_inputs_for_clause(old_v), filter_inputs_for_clause(new_view),
                          [&](const ViewPort& p) { return format_input_tuple(p, new_view.kind, types); });
    edit_port_list_clause("RESOURCES", old_v.resources, new_view.resources,
                          [&](const ViewPort& p) { return format_resource_tuple(p, types); });
    edit_port_list_clause("OUTPUTS", old_v.outputs, new_view.outputs,
                          [&](const ViewPort& p) { return format_output_tuple(p, types); });

    // 3) Scalar block clauses: PARAMS, PREFIX, ONE_INSTANCE, PERIOD, OPTIONS, SERVICE, ON_ERROR, WATCHDOG
    auto edit_scalar_clause = [&](const std::string& word, bool same, const std::string& new_text) {
        if (same) return;
        std::size_t ci = old_shown.clauses.size();
        for (std::size_t i = 0; i < old_shown.clauses.size(); ++i) {
            if (old_shown.clauses[i].word == word) {
                ci = i;
                break;
            }
        }
        if (ci == old_shown.clauses.size()) {
            if (!new_text.empty()) schedule_insert_clause(word, new_text);
        } else if (new_text.empty()) {
            raw_edits.push_back(remove_clause_edit(raw, blanked, prev_end_of_clause(ci), old_shown.clauses[ci].span));
        } else {
            raw_edits.push_back({old_shown.clauses[ci].span.start, old_shown.clauses[ci].span.end, new_text});
        }
    };

    if (new_view.kind == "driver" || new_view.kind == "fs_plugin") {
        const bool same = type_same(old_v.params, new_view.params);
        const std::string txt = (!new_view.params.id.empty() || !new_view.params.cpp.empty())
                                    ? ("PARAMS(" + spell_type(new_view.params, types) + ")")
                                    : "";
        edit_scalar_clause("PARAMS", same, txt);
    }
    if (new_view.kind == "fs_plugin") {
        edit_scalar_clause("PREFIX", old_v.prefix == new_view.prefix,
                           new_view.prefix.empty() ? "" : ("PREFIX(\"" + new_view.prefix + "\")"));
        edit_scalar_clause("ONE_INSTANCE", old_v.one_instance == new_view.one_instance,
                           new_view.one_instance ? "ONE_INSTANCE" : "");
    }
    if (new_view.kind == "ros_service_in" || new_view.kind == "ros_service_out") {
        edit_scalar_clause("SERVICE", type_same(old_v.srv, new_view.srv),
                           (!new_view.srv.id.empty() || !new_view.srv.cpp.empty())
                               ? ("SERVICE(" + spell_srv(new_view.srv, types) + ")")
                               : "");
    }
    if (new_view.kind == "ros_service_in") {
        edit_scalar_clause("ON_ERROR", old_v.on_error == new_view.on_error,
                           new_view.on_error.empty() ? "" : ("ON_ERROR(&" + new_view.on_error + ")"));
    }
    if (!inline_triggers && new_view.kind != "driver") {
        const bool same = duration_same(old_v.period, new_view.period) &&
                          old_v.period_catchup == new_view.period_catchup;
        const std::string txt = new_view.period.empty() ? ""
                                                        : ("PERIOD(" + new_view.period +
                                                           (new_view.period_catchup ? ", catchup" : "") + ")");
        edit_scalar_clause("PERIOD", same, txt);
    }
    edit_scalar_clause("OPTIONS", options_same(old_v.options, new_view.options),
                       format_options_clause(new_view.options));

    // WATCHDOG clauses (one per input with watchdog)
    {
        std::map<std::string, std::string> old_wd, new_wd;
        for (const auto& i : old_v.inputs)
            if (!i.watchdog.empty()) old_wd[i.name] = i.watchdog;
        for (const auto& i : new_view.inputs)
            if (!i.watchdog.empty()) new_wd[i.name] = i.watchdog;
        std::set<std::string> old_wd_mapped;
        for (const auto& [pname, _] : old_wd) old_wd_mapped.insert(map_rename(pname, renamed_to));
        for (std::size_t ci = 0; ci < old_shown.clauses.size(); ++ci) {
            if (old_shown.clauses[ci].word != "WATCHDOG") continue;
            std::string pname;
            extract_first_quoted(raw.substr(old_shown.clauses[ci].span.start,
                                            old_shown.clauses[ci].span.end - old_shown.clauses[ci].span.start),
                                 pname);
            const std::string mapped = map_rename(pname, renamed_to);
            if (!new_wd.count(mapped)) {
                raw_edits.push_back(
                    remove_clause_edit(raw, blanked, prev_end_of_clause(ci), old_shown.clauses[ci].span));
            } else if (!duration_same(old_wd[pname], new_wd[mapped])) {
                raw_edits.push_back({old_shown.clauses[ci].span.start, old_shown.clauses[ci].span.end,
                                     "WATCHDOG(\"" + mapped + "\", " + new_wd[mapped] + ")"});
            } else if (pname != mapped) {
                patch_quoted_port_names(raw, blanked, old_shown.clauses[ci].span, {{pname, mapped}}, raw_edits);
            }
        }
        for (const auto& [pname, wd] : new_wd) {
            if (!old_wd_mapped.count(pname))
                schedule_insert_clause("WATCHDOG", "WATCHDOG(\"" + pname + "\", " + wd + ")");
        }
    }

    // 4) Handler clauses (ON, ON_SYNC, SYNC_TIMEOUT, ON_PERIOD, ON_EOS, ON_CONFIGURE, ..., CALLS, SERVES)
    auto is_handler_clause_word = [](const std::string& w) {
        return w == "ON" || w == "ON_SYNC" || w == "SYNC_TIMEOUT" || w == "ON_PERIOD" || w == "ON_EMERGENCY" ||
               w == "SAFE_STOP" || w == "CALLS" || w == "SERVES" || w == "ON_EOS" || w == "ON_CONFIGURE" ||
               w == "ON_ACTIVATE" || w == "ON_DEACTIVATE" || w == "ON_CLEANUP" || w == "ON_TICK" || w == "ON_START" ||
               w == "ON_RUNNING" || w == "ON_HALTED" || w == "ON_FILE_CHANGED";
    };

    std::set<std::size_t> matched_new_handlers;
    auto find_matching_old_handler = [&](const ClauseSpan& cs) -> const ViewHandler* {
        const std::string clause_txt = raw.substr(cs.span.start, cs.span.end - cs.span.start);
        const std::string method = extract_handler_method_from_clause(clause_txt);
        for (const auto& h : old_v.handlers) {
            if (handler_clause_word(h.kind) == cs.word && h.method == method) return &h;
        }
        return nullptr;
    };

    auto embedded_tuple_unchanged_renamed = [&](const ViewHandler& oh, const ViewHandler& nh) -> bool {
        if ((nh.kind == "data" || nh.kind == "emergency") && new_view.kind != "fs_plugin") {
            if (oh.triggers.size() != nh.triggers.size() || nh.triggers.empty()) return false;
            if (map_rename(oh.triggers[0], renamed_to) != nh.triggers[0]) return false;
            const ViewPort* op = find_port(old_v.inputs, oh.triggers[0]);
            const ViewPort* np = find_port(new_view.inputs, nh.triggers[0]);
            return op && np && port_same_ignoring_name(*op, *np);
        }
        if (nh.kind == "sync") {
            if (oh.triggers.size() != nh.triggers.size()) return false;
            for (std::size_t i = 0; i < nh.triggers.size(); ++i) {
                if (map_rename(oh.triggers[i], renamed_to) != nh.triggers[i]) return false;
                const ViewPort* op = find_port(old_v.inputs, oh.triggers[i]);
                const ViewPort* np = find_port(new_view.inputs, nh.triggers[i]);
                if (!op || !np || !port_same_ignoring_name(*op, *np)) return false;
            }
            return true;
        }
        if (nh.kind == "period") return duration_same(oh.period, nh.period);
        if (nh.kind == "sync_timeout") return duration_same(oh.timeout, nh.timeout);
        if (nh.kind == "reply") {
            if (map_rename(oh.call, renamed_to) != nh.call) return false;
            const ViewCall* oc = find_call(old_v.calls, oh.call);
            const ViewCall* nc = find_call(new_view.calls, nh.call);
            return oc && nc && call_same_ignoring_name(*oc, *nc);
        }
        if (nh.kind == "serve") {
            if (map_rename(oh.serve, renamed_to) != nh.serve) return false;
            const ViewCall* oc = find_call(old_v.serves, oh.serve);
            const ViewCall* nc = find_call(new_view.serves, nh.serve);
            return oc && nc && call_same_ignoring_name(*oc, *nc);
        }
        return true;
    };

    for (std::size_t ci = 0; ci < old_shown.clauses.size(); ++ci) {
        const ClauseSpan& cs = old_shown.clauses[ci];
        if (!is_handler_clause_word(cs.word)) continue;
        const ViewHandler* oh = find_matching_old_handler(cs);
        if (!oh) continue;
        std::size_t match_idx = new_view.handlers.size();
        for (std::size_t ni = 0; ni < new_view.handlers.size(); ++ni) {
            if (matched_new_handlers.count(ni)) continue;
            if (new_view.handlers[ni].kind == oh->kind && new_view.handlers[ni].method == oh->method) {
                match_idx = ni;
                break;
            }
        }
        if (match_idx == new_view.handlers.size()) {
            // Handler removed from registration (method body is NEVER deleted!)
            raw_edits.push_back(remove_clause_edit(raw, blanked, prev_end_of_clause(ci), cs.span));
            continue;
        }
        matched_new_handlers.insert(match_idx);
        const ViewHandler& nh = new_view.handlers[match_idx];
        const bool tup_same = embedded_tuple_unchanged_renamed(*oh, nh);
        if (handler_same(*oh, nh) && tup_same) {
            // Check if embedded port itself (or SAFE_STOP's device outputs) had a name rename
            bool any_renamed_here = false;
            for (const auto& t : oh->triggers)
                if (renamed_to.count(t)) any_renamed_here = true;
            if (renamed_to.count(oh->call) || renamed_to.count(oh->serve)) any_renamed_here = true;
            if (nh.kind == "safe_stop") {
                for (const auto& o : old_v.outputs)
                    if (o.device && renamed_to.count(o.name)) any_renamed_here = true;
            }
            if (!any_renamed_here) continue;  // Byte-identical!
            patch_quoted_port_names(raw, blanked, cs.span, renamed_to, raw_edits);
            continue;
        }
        if (handler_same_renamed(*oh, nh, renamed_to) && tup_same) {
            // Pure port rename(s) inside this handler clause: surgically patch quoted port strings!
            patch_quoted_port_names(raw, blanked, cs.span, renamed_to, raw_edits);
            continue;
        }
        std::string preserved_first;
        if (tup_same && !cs.args.empty() &&
            (nh.kind == "data" || nh.kind == "emergency" || nh.kind == "sync" || nh.kind == "period" ||
             nh.kind == "sync_timeout" || nh.kind == "reply" || nh.kind == "serve")) {
            preserved_first = raw.substr(cs.args[0].start, cs.args[0].end - cs.args[0].start);
            if (!renamed_to.empty()) {
                // Apply port renames inside preserved_first copy
                std::vector<RawEdit> tmp;
                patch_quoted_port_names(raw, blanked, cs.args[0], renamed_to, tmp);
                if (!tmp.empty()) {
                    std::sort(tmp.begin(), tmp.end(),
                              [](const RawEdit& a, const RawEdit& b) { return a.start > b.start; });
                    for (const auto& re : tmp) {
                        preserved_first.replace(re.start - cs.args[0].start, re.end - re.start, re.text);
                    }
                }
            }
        }
        raw_edits.push_back({cs.span.start, cs.span.end, format_handler_clause(new_view, nh, types, preserved_first)});
    }

    // Added handlers (new clauses)
    for (std::size_t ni = 0; ni < new_view.handlers.size(); ++ni) {
        if (matched_new_handlers.count(ni)) continue;
        const ViewHandler& nh = new_view.handlers[ni];
        const std::string word = handler_clause_word(nh.kind);
        if (!word.empty()) schedule_insert_clause(word, format_handler_clause(new_view, nh, types));
    }

    // Materialize grouped clause insertions in standard rank order at each anchor
    for (auto& [anchor, list] : clause_inserts) {
        std::stable_sort(list.begin(), list.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        std::string ins;
        for (const auto& [rk, text] : list) ins += ",\n" + indent + text;
        raw_edits.push_back({anchor, anchor, ins});
    }

    // 5) Method signatures & new handler stubs. A method's body is never deleted, a C++ parameter never renamed
    if (old_v.form == "function") {
        const auto old_slots = rename_slots(function_or_operator_slots(old_v, types), renamed_to);
        const auto new_slots = function_or_operator_slots(new_view, types);
        if (!slots_equal(old_slots, new_slots)) {
            const auto fns = scan_methods_in_range(raw, blanked, idx, 0, old_shown.reg_span.start, true);
            std::vector<MethodDecl> matches;
            for (const auto& m : fns)
                if (m.name == old_v.name) matches.push_back(m);
            const std::string ret = new_view.kind == "bt_action"      ? "fw::BtStatus"
                                    : new_view.kind == "bt_condition" ? "bool"
                                                                      : "void";
            const std::string expected_sig = format_signature(ret, old_v.name, new_slots);
            if (matches.size() == 1 && matches[0].raw_params.size() == old_slots.size()) {
                raw_edits.push_back({matches[0].param_open + 1, matches[0].param_close,
                                     build_preserved_params(old_slots, new_slots, matches[0].raw_params)});
            } else {
                plan.level = "listed";
                plan.todo.push_back(
                    {old_shown.file, matches.empty() ? old_shown.line : matches[0].line,
                     fmt("cannot auto-update function '%s' (%s); expected signature: %s", old_v.name.c_str(),
                         matches.empty()      ? "declaration not found"
                         : matches.size() > 1 ? "overloaded"
                                              : "parameter count mismatch",
                         expected_sig.c_str())});
            }
        }
    } else if (is_class_block(old_v) && old_v.kind != "driver" && old_v.kind != "mcap_driver") {
        const ClassScope cls = find_class_scope(raw, blanked, idx, old_v.name, old_shown.reg_span.start);

        auto update_class_method = [&](const std::string& mname, const std::string& ret,
                                       const std::vector<ParamSlot>& old_slots,
                                       const std::vector<ParamSlot>& new_slots) {
            if (slots_equal(old_slots, new_slots)) return;
            std::vector<MethodDecl> matches;
            for (const auto& m : cls.methods)
                if (m.name == mname) matches.push_back(m);
            const std::string expected_sig = format_signature(ret, mname, new_slots);
            if (cls.found && matches.size() == 1 && matches[0].raw_params.size() == old_slots.size()) {
                raw_edits.push_back({matches[0].param_open + 1, matches[0].param_close,
                                     build_preserved_params(old_slots, new_slots, matches[0].raw_params)});
            } else {
                plan.level = "listed";
                plan.todo.push_back(
                    {old_shown.file, matches.empty() ? old_shown.line : matches[0].line,
                     fmt("cannot auto-update '%s::%s' (%s); expected signature: %s", old_v.name.c_str(), mname.c_str(),
                         !cls.found           ? "class body not found"
                         : matches.empty()    ? "method not found"
                         : matches.size() > 1 ? "overloaded"
                                              : "parameter count mismatch",
                         expected_sig.c_str())});
            }
        };

        if (is_call_operator) {
            update_class_method("operator()", "void",
                                rename_slots(function_or_operator_slots(old_v, types), renamed_to),
                                function_or_operator_slots(new_view, types));
        }

        // Track existing vs added vs removed handlers
        std::set<std::string> new_handler_methods;
        std::string new_stubs;
        for (const auto& nh : new_view.handlers) {
            new_handler_methods.insert(nh.method);
            const ViewHandler* oh = nullptr;
            for (const auto& h : old_v.handlers)
                if (h.kind == nh.kind && h.method == nh.method) {
                    oh = &h;
                    break;
                }
            const auto new_slots = handler_param_slots(new_view, nh, types);
            if (oh) {
                const auto old_slots = rename_slots(handler_param_slots(old_v, *oh, types), renamed_to);
                update_class_method(nh.method, handler_return_type(new_view, nh), old_slots, new_slots);
            } else {
                // Brand-new handler: insert stub if method does not already exist in class
                const bool exists = std::any_of(cls.methods.begin(), cls.methods.end(),
                                                [&](const MethodDecl& m) { return m.name == nh.method; });
                if (!exists) {
                    if (cls.found) {
                        new_stubs += format_handler_stub(new_view, nh, new_slots);
                    } else {
                        plan.level = "listed";
                        plan.todo.push_back(
                            {old_shown.file, old_shown.line,
                             fmt("add handler method '%s'",
                                 format_signature(handler_return_type(new_view, nh), nh.method, new_slots).c_str())});
                    }
                }
            }
        }
        if (!new_stubs.empty() && cls.found) {
            std::string prefix;
            if (cls.needs_public_label) prefix = "  public:\n";
            raw_edits.push_back({cls.public_insert_at, cls.public_insert_at, prefix + new_stubs});
        }
        // Removed handlers: never delete method bodies; list them in todo
        for (const auto& oh : old_v.handlers) {
            if (new_handler_methods.count(oh.method)) continue;
            int mline = old_shown.line;
            for (const auto& m : cls.methods)
                if (m.name == oh.method) {
                    mline = m.line;
                    break;
                }
            plan.level = "listed";
            plan.todo.push_back({old_shown.file, mline,
                                 fmt("removed handler '%s' from registration: method body kept", oh.method.c_str())});
        }
    }

    // 6) Missing #include lines in the target file
    {
        std::vector<std::string> wanted_includes;
        bool need_chrono = false;
        for (const auto& e : raw_edits)
            if (e.text.find("std::chrono") != std::string::npos) need_chrono = true;
        if (need_chrono) wanted_includes.push_back("#include <chrono>");
        for (const auto& inc : types.includes) wanted_includes.push_back(inc);

        std::vector<std::string> missing;
        for (const auto& inc : wanted_includes) {
            if (raw.find(inc) == std::string::npos) missing.push_back(inc);
        }
        if (!missing.empty()) {
            // Find end of last #include line before the registration macro
            std::size_t insert_at = 0;
            std::size_t pos = 0;
            while (pos < old_shown.reg_span.start) {
                const std::size_t nl = raw.find('\n', pos);
                const std::size_t end = nl == std::string::npos ? raw.size() : nl + 1;
                const std::string line = trim(raw.substr(pos, end - pos));
                if (line.rfind("#include", 0) == 0) insert_at = end;
                if (nl == std::string::npos) break;
                pos = end;
            }
            std::string block;
            for (const auto& m : missing) block += m + "\n";
            raw_edits.push_back({insert_at, insert_at, block});
        }
    }

    // Merge / sort raw_edits for the target file and convert to 1-based UTF-8 byte TextEdits
    finalize_raw_edits(raw_edits);
    for (const auto& re : raw_edits) {
        plan.edits.push_back({old_shown.file, idx.pos(re.start), idx.pos(re.end), re.text});
    }

    // 7) Build file updates (CMakeLists.txt & package.xml) as surgical TextEdits
    if (!types.ros_packages.empty() || !types.fw_packages.empty() || types.ros) {
        std::vector<BuildFileChange> build_changes;
        const BuildNeeds needs = plan_build_needs(root, types, unsaved, build_changes);
        for (const auto& ch : build_changes) { plan.edits.push_back(diff_to_edit(ch.rel, ch.before, ch.after)); }
        for (const auto& a : needs.added) plan.added.push_back(a);
        for (const auto& l : needs.left) { plan.unmodified_notes.push_back(l); }
    }
}

// =================================================================================================
// Struct partial rewrites (params, hardware, type, enum, msg, service, file_validator)
// =================================================================================================

bool values_equivalent(const std::string& a_in, const std::string& b_in) {
    const std::string a = trim(a_in), b = trim(b_in);
    if (a == b) return true;
    if (a.empty() || b.empty()) return false;
    if (json_number(a) && json_number(b)) {
        try {
            return std::stod(a) == std::stod(b);
        } catch (...) {}
    }
    // Compare brace-enclosed initializer lists element-by-element ({0, 0} == {0.0, 0.0})
    if (a.size() >= 2 && a.front() == '{' && a.back() == '}' && b.size() >= 2 && b.front() == '{' && b.back() == '}') {
        auto split_top = [](const std::string& inner) {
            std::vector<std::string> parts;
            int depth = 0;
            std::size_t start = 0;
            for (std::size_t i = 0; i < inner.size(); ++i) {
                if ((inner[i] == '"' || inner[i] == '\'') && !is_digit_sep(inner, i)) {
                    i = skip_literal(inner, i) - 1;
                    continue;
                }
                if (inner[i] == '{' || inner[i] == '(' || inner[i] == '[') ++depth;
                else if (inner[i] == '}' || inner[i] == ')' || inner[i] == ']') --depth;
                else if (inner[i] == ',' && depth == 0) {
                    parts.push_back(trim(inner.substr(start, i - start)));
                    start = i + 1;
                }
            }
            const std::string tail = trim(inner.substr(start));
            if (!tail.empty() || !parts.empty()) parts.push_back(tail);
            return parts;
        };
        const auto pa = split_top(a.substr(1, a.size() - 2));
        const auto pb = split_top(b.substr(1, b.size() - 2));
        if (pa.size() != pb.size()) return false;
        for (std::size_t i = 0; i < pa.size(); ++i)
            if (!values_equivalent(pa[i], pb[i])) return false;
        return true;
    }
    return false;
}

bool field_same(const ViewField& a, const ViewField& b, bool compare_value) {
    return a.name == b.name && type_same(a.type, b.type) && (!compare_value || values_equivalent(a.value, b.value)) &&
           a.unit == b.unit && values_equivalent(a.min, b.min) && values_equivalent(a.max, b.max) && a.desc == b.desc &&
           a.key == b.key && a.group == b.group;
}

bool group_same(const ViewGroup& a, const ViewGroup& b) {
    return a.name == b.name && a.persist == b.persist && a.apply_immediate == b.apply_immediate;
}

// Find `struct <name> { ... }` inside [from, to) of blanked code.
bool find_struct_body_in(const std::string& blanked, std::size_t from, std::size_t to, const std::string& name,
                         std::size_t& open_brace, std::size_t& close_brace) {
    const std::string pat = "struct " + name;
    for (std::size_t i = blanked.find(pat, from); i != std::string::npos && i < to; i = blanked.find(pat, i + 1)) {
        if (i > 0 && (std::isalnum(uc(blanked[i - 1])) || blanked[i - 1] == '_')) continue;
        std::size_t j = i + pat.size();
        if (j < to && (std::isalnum(uc(blanked[j])) || blanked[j] == '_')) continue;
        while (j < to && std::isspace(uc(blanked[j]))) ++j;
        if (j >= to || blanked[j] != '{') continue;
        int depth = 0;
        for (std::size_t k = j; k < to;) {
            if ((blanked[k] == '"' || blanked[k] == '\'') && !is_digit_sep(blanked, k)) {
                k = skip_literal(blanked, k);
                continue;
            }
            if (blanked[k] == '{') ++depth;
            else if (blanked[k] == '}') {
                --depth;
                if (depth == 0) {
                    open_brace = j;
                    close_brace = k;
                    return true;
                }
            }
            ++k;
        }
        return false;
    }
    return false;
}

struct ParsedMember {
    std::string name;
    std::string type_spelling;
    std::string init_expr;
    bool brace_init = false;
    bool multi_decl = false;
    std::size_t line_start = 0;  // byte offset of start of line
    std::size_t line_end = 0;    // byte offset past '\n' (or end of statement if shared line)
    std::size_t decl_start = 0;  // first non-ws byte of statement
    std::size_t semi_pos = 0;    // byte offset of ';'
    std::size_t name_start = 0;  // exact byte offset of member identifier start
    std::size_t name_end = 0;    // exact byte offset of member identifier end
    std::size_t init_start = 0;  // byte offset of '=' or '{' (0 if none)
    std::size_t init_end = 0;    // byte offset after initializer (0 if none)
    std::string indent;
};

// The simple member declarations directly inside struct `{ ... }`
std::vector<ParsedMember> parse_struct_members(const std::string& raw, const std::string& blanked,
                                               std::size_t open_brace, std::size_t close_brace) {
    std::vector<ParsedMember> out;
    int depth = 0;
    std::size_t from = open_brace + 1;
    for (std::size_t k = open_brace + 1; k < close_brace;) {
        if ((blanked[k] == '"' || blanked[k] == '\'') && !is_digit_sep(blanked, k)) {
            k = skip_literal(blanked, k);
            continue;
        }
        const char c = blanked[k];
        if (c == '{' || c == '(' || c == '[') ++depth;
        else if (c == '}' || c == ')' || c == ']') --depth;
        if (c == ';' && depth == 0) {
            const std::size_t semi = k;
            std::size_t ds = from;
            while (ds < semi && std::isspace(uc(blanked[ds]))) ++ds;
            // Skip optional access label (`public:`, etc.)
            for (const char* label : {"public:", "private:", "protected:"}) {
                const std::size_t ln = std::strlen(label);
                if (blanked.compare(ds, ln, label) == 0) {
                    ds += ln;
                    while (ds < semi && std::isspace(uc(blanked[ds]))) ++ds;
                }
            }
            const std::string d = trim(blanked.substr(ds, semi - ds));
            from = k + 1;
            if (!d.empty()) {
                // Find enclosing line boundaries (safe when statement owns its line)
                std::size_t ls = ds;
                while (ls > open_brace + 1 && raw[ls - 1] != '\n') --ls;
                std::size_t le = semi + 1;
                while (le < close_brace && raw[le] != '\n') ++le;
                if (le < close_brace && raw[le] == '\n') ++le;
                // Check if another statement follows on the same line after ';'
                const bool trailing_code = !trim(blanked.substr(semi + 1, le - (semi + 1))).empty();
                if (trailing_code) le = semi + 1;
                std::string indent;
                for (std::size_t p = ls; p < ds && (raw[p] == ' ' || raw[p] == '\t'); ++p) indent += raw[p];

                // Parse declarators matching spec_show.cpp's member_declarators
                std::size_t i = 0;
                int angle = 0;
                for (; i < d.size(); ++i) {
                    const char ch = d[i];
                    if (ch == '<') ++angle;
                    else if (ch == '>') --angle;
                    else if (angle == 0 && (ch == '=' || ch == ',' || ch == '[' || ch == '{')) break;
                }
                const std::string head = trim(d.substr(0, i));
                std::size_t n = head.size();
                while (n > 0 && (std::isalnum(uc(head[n - 1])) || head[n - 1] == '_')) --n;
                const std::string base_type = trim(head.substr(0, n));
                std::string mname = head.substr(n);
                std::size_t mname_s = ds + n;
                std::size_t mname_e = ds + head.size();
                const std::size_t before = out.size();
                for (;;) {
                    std::string dims, init;
                    bool brace_init = false;
                    std::size_t init_s = 0, init_e = 0;
                    while (i < d.size() && d[i] == '[') {
                        const auto close_b = d.find(']', i);
                        if (close_b == std::string::npos) break;
                        dims += d.substr(i, close_b - i + 1);
                        i = close_b + 1;
                        while (i < d.size() && std::isspace(uc(d[i]))) ++i;
                    }
                    const bool brace = i < d.size() && d[i] == '{';
                    if (i < d.size() && (d[i] == '=' || brace)) {
                        brace_init = brace;
                        init_s = ds + i;
                        std::size_t j = brace ? i : i + 1;
                        int id = 0;
                        for (; j < d.size(); ++j) {
                            if ((d[j] == '"' || d[j] == '\'') && !is_digit_sep(d, j)) {
                                j = skip_literal(d, j) - 1;
                                continue;
                            }
                            if (d[j] == '(' || d[j] == '{' || d[j] == '[') ++id;
                            else if (d[j] == ')' || d[j] == '}' || d[j] == ']') --id;
                            if (id == 0 && (d[j] == ',' || (brace && d[j] == '}'))) break;
                        }
                        if (brace && j < d.size()) ++j;
                        init_e = ds + j;
                        init = trim(d.substr(brace ? i : i + 1, j - (brace ? i : i + 1)));
                        i = j;
                    }
                    ParsedMember pm;
                    pm.name = mname;
                    pm.type_spelling = base_type + dims;
                    pm.init_expr = init;
                    pm.brace_init = brace_init;
                    pm.line_start = ls;
                    pm.line_end = le;
                    pm.decl_start = ds;
                    pm.semi_pos = semi;
                    pm.name_start = mname_s;
                    pm.name_end = mname_e;
                    pm.init_start = init_s;
                    pm.init_end = init_e;
                    pm.indent = indent.empty() ? "    " : indent;
                    out.push_back(std::move(pm));
                    while (i < d.size() && std::isspace(uc(d[i]))) ++i;
                    if (i >= d.size() || d[i] != ',') break;
                    std::size_t j = ++i;
                    while (j < d.size() && std::isspace(uc(d[j]))) ++j;
                    i = j;
                    while (i < d.size() && (std::isalnum(uc(d[i])) || d[i] == '_')) ++i;
                    mname = d.substr(j, i - j);
                    mname_s = ds + j;
                    mname_e = ds + i;
                    while (i < d.size() && std::isspace(uc(d[i]))) ++i;
                }
                if (out.size() - before > 1) {
                    for (std::size_t idx = before; idx < out.size(); ++idx) out[idx].multi_decl = true;
                }
            }
        }
        ++k;
    }
    return out;
}

// A FW_PARAMS field has two defaults, its member initializer and DEFAULT(...): refuse changing a field's default if the
// two disagreed before.
void check_params_dual_defaults(const Shown& old_shown, const std::string& file_text, const SpecView& new_view,
                                const std::vector<RenamePair>& renames, EditPlan& plan) {
    if (old_shown.view.kind != "params" || file_text.empty()) return;
    const std::string blanked = blank_comments(file_text);
    std::size_t ob = 0, cb = 0;
    if (!find_struct_body_in(blanked, 0, blanked.size(), old_shown.view.name, ob, cb)) return;
    const auto members = parse_struct_members(file_text, blanked, ob, cb);
    std::map<std::string, ParsedMember> mem_by_name;
    for (const auto& m : members) mem_by_name[m.name] = m;

    std::map<std::string, const ViewField*> old_by_name;
    for (const auto& f : old_shown.view.fields) old_by_name[f.name] = &f;
    std::map<std::string, std::string> renamed_from;
    for (const auto& rn : renames) renamed_from[rn.to] = rn.from;

    for (std::size_t i = 0; i < new_view.fields.size(); ++i) {
        const auto& nf = new_view.fields[i];
        const std::string orig_name = renamed_from.count(nf.name) ? renamed_from[nf.name] : nf.name;
        const auto oit = old_by_name.find(orig_name);
        if (oit == old_by_name.end()) continue;
        const ViewField& of = *oit->second;
        if (of.value.empty()) continue;                       // had no DEFAULT(...): no disagreement possible
        if (values_equivalent(of.value, nf.value)) continue;  // default unchanged
        const auto mit = mem_by_name.find(orig_name);
        if (mit == mem_by_name.end()) continue;
        const std::string& mem_init = mit->second.init_expr;
        if (mem_init.empty() || !values_equivalent(mem_init, of.value)) {
            plan.level = "refused";
            plan.problems.push_back(
                {"error", "/fields/" + std::to_string(i) + "/default",
                 fmt("default of '%s' differs between struct member initializer (%s) and DEFAULT(%s): reconcile them manually before changing this default",
                     nf.name.c_str(), mem_init.empty() ? "none" : mem_init.c_str(), of.value.c_str())});
        }
    }
}

void collect_missing_includes(const std::string& raw, std::size_t limit_pos, const std::vector<std::string>& wanted,
                              std::vector<RawEdit>& raw_edits) {
    std::vector<std::string> missing;
    std::set<std::string> seen;
    for (const auto& inc : wanted) {
        if (inc.empty() || seen.count(inc)) continue;
        seen.insert(inc);
        if (raw.find(inc) == std::string::npos) missing.push_back(inc);
    }
    if (missing.empty()) return;
    std::size_t insert_at = 0;
    std::size_t pos = 0;
    while (pos < limit_pos) {
        const std::size_t nl = raw.find('\n', pos);
        const std::size_t end = nl == std::string::npos ? raw.size() : nl + 1;
        const std::string line = trim(raw.substr(pos, end - pos));
        if (line.rfind("#include", 0) == 0) insert_at = end;
        if (nl == std::string::npos) break;
        pos = end;
    }
    std::string block;
    for (const auto& m : missing) block += m + "\n";
    raw_edits.push_back({insert_at, insert_at, block});
}

// Find matching closing '}' of the innermost namespace enclosing `pos`, or npos if global scope.
std::size_t find_enclosing_ns_close(const std::string& blanked, std::size_t pos) {
    std::vector<std::pair<std::size_t, bool>> stack;  // (open_brace, is_namespace)
    for (std::size_t i = 0; i < pos;) {
        if ((blanked[i] == '"' || blanked[i] == '\'') && !is_digit_sep(blanked, i)) {
            i = skip_literal(blanked, i);
            continue;
        }
        if (blanked[i] == '{') {
            // Look backwards to check if preceded by `namespace ...`
            std::size_t b = i;
            while (b > 0 && blanked[b - 1] != ';' && blanked[b - 1] != '{' && blanked[b - 1] != '}') --b;
            const std::string hdr = trim(blanked.substr(b, i - b));
            const bool is_ns = hdr.rfind("namespace", 0) == 0 &&
                               (hdr.size() == 9 || std::isspace(uc(hdr[9])) || hdr[9] == '{');
            stack.push_back({i, is_ns});
        } else if (blanked[i] == '}' && !stack.empty()) {
            stack.pop_back();
        }
        ++i;
    }
    std::size_t ns_open = std::string::npos;
    for (auto it = stack.rbegin(); it != stack.rend(); ++it) {
        if (it->second) {
            ns_open = it->first;
            break;
        }
    }
    if (ns_open == std::string::npos) return std::string::npos;
    int depth = 0;
    for (std::size_t k = ns_open; k < blanked.size();) {
        if ((blanked[k] == '"' || blanked[k] == '\'') && !is_digit_sep(blanked, k)) {
            k = skip_literal(blanked, k);
            continue;
        }
        if (blanked[k] == '{') ++depth;
        else if (blanked[k] == '}') {
            --depth;
            if (depth == 0) return k;
        }
        ++k;
    }
    return std::string::npos;
}

// Extract the raw argument spans of a top-level macro invocation starting at `macro_pos` (e.g. FW_REGISTER_TYPE(...)).
std::vector<SourceSpan> macro_arg_spans(const std::string& blanked, std::size_t macro_start, std::size_t macro_end) {
    std::vector<SourceSpan> out;
    const std::size_t open = blanked.find('(', macro_start);
    if (open == std::string::npos || open >= macro_end) return out;
    int depth = 0;
    std::size_t arg_s = open + 1;
    for (std::size_t i = open + 1; i < macro_end;) {
        if ((blanked[i] == '"' || blanked[i] == '\'') && !is_digit_sep(blanked, i)) {
            i = skip_literal(blanked, i);
            continue;
        }
        const char c = blanked[i];
        if (c == '(') ++depth;
        else if (c == ')') {
            if (depth == 0) {
                std::size_t s = arg_s, e = i;
                while (s < e && std::isspace(uc(blanked[s]))) ++s;
                while (e > s && std::isspace(uc(blanked[e - 1]))) --e;
                if (s < e) out.push_back({s, e});
                break;
            }
            --depth;
        } else if (c == ',' && depth == 0) {
            std::size_t s = arg_s, e = i;
            while (s < e && std::isspace(uc(blanked[s]))) ++s;
            while (e > s && std::isspace(uc(blanked[e - 1]))) --e;
            out.push_back({s, e});
            arg_s = i + 1;
        }
        ++i;
    }
    return out;
}

struct TraitMacroHit {
    std::string macro;
    std::size_t call_start = 0, call_end = 0;  // FW_...(...)
    std::size_t line_start = 0, line_end = 0;  // full line including trailing ';' and '\n'
    std::string arg0;
};

// Locate FW_COW_TYPE / FW_TILE_TYPE / FW_TILE_UNCHECKED for this struct in blanked code.
std::vector<TraitMacroHit> find_trait_macros(const std::string& raw, const std::string& blanked,
                                             const std::string& name, const std::string& cpp_full) {
    std::vector<TraitMacroHit> hits;
    auto bare = [](std::string s) {
        s = trim(s);
        if (s.rfind("::", 0) == 0) s = s.substr(2);
        return s;
    };
    const std::string target_cpp = bare(cpp_full);
    for (const char* macro : {"FW_COW_TYPE", "FW_TILE_TYPE", "FW_TILE_UNCHECKED"}) {
        const std::size_t mlen = std::strlen(macro);
        for (std::size_t i = blanked.find(macro); i != std::string::npos; i = blanked.find(macro, i + 1)) {
            if (i > 0 && (std::isalnum(uc(blanked[i - 1])) || blanked[i - 1] == '_')) continue;
            std::size_t j = i + mlen;
            while (j < blanked.size() && std::isspace(uc(blanked[j]))) ++j;
            if (j >= blanked.size() || blanked[j] != '(') continue;
            int depth = 0;
            std::size_t close = std::string::npos;
            for (std::size_t k = j; k < blanked.size();) {
                if ((blanked[k] == '"' || blanked[k] == '\'') && !is_digit_sep(blanked, k)) {
                    k = skip_literal(blanked, k);
                    continue;
                }
                if (blanked[k] == '(') ++depth;
                else if (blanked[k] == ')') {
                    --depth;
                    if (depth == 0) {
                        close = k;
                        break;
                    }
                }
                ++k;
            }
            if (close == std::string::npos) continue;
            const auto args = macro_arg_spans(blanked, i, close + 1);
            if (args.empty()) continue;
            const std::string a0 = raw.substr(args[0].start, args[0].end - args[0].start);
            const std::string b0 = bare(a0);
            if (b0 != name && b0 != target_cpp) continue;
            std::size_t ls = i;
            while (ls > 0 && raw[ls - 1] != '\n') --ls;
            std::size_t le = close + 1;
            while (le < blanked.size() && (blanked[le] == ' ' || blanked[le] == '\t')) ++le;
            if (le < blanked.size() && blanked[le] == ';') ++le;
            while (le < raw.size() && raw[le] != '\n') ++le;
            if (le < raw.size() && raw[le] == '\n') ++le;
            hits.push_back({macro, i, close + 1, ls, le, a0});
        }
    }
    return hits;
}

std::string quoted_cpp_string(const std::string& v) {
    std::string why;
    return field_literal("string", v, why);
}

std::string format_member_decl(const ViewField& f, ScaffoldTypes& types, std::set<std::string>& std_headers) {
    FieldShape shape;
    std::string why;
    const bool shaped = !f.type.id.empty() && field_shape(f.type.id, shape, why);
    const std::string c = shaped ? field_cpp(shape, types) : types.spelled("", f.type.cpp);
    const std::string decl = member_declaration(f.type.cpp.empty() ? c : f.type.cpp, f.name);
    for (const auto& [word, header] : std::vector<std::pair<const char*, const char*>>{{"std::array<", "array"},
                                                                                       {"std::int", "cstdint"},
                                                                                       {"std::uint", "cstdint"},
                                                                                       {"std::string", "string"},
                                                                                       {"std::vector<", "vector"}})
        if (decl.find(word) != std::string::npos) std_headers.insert(header);
    return decl;
}

std::string format_new_member_line(const ViewField& f, const std::string& kind, const std::string& indent,
                                   ScaffoldTypes& types, std::set<std::string>& std_headers) {
    const std::string decl = format_member_decl(f, types, std_headers);
    StructField sf;
    sf.name = f.name;
    sf.type = f.type.id;
    sf.cpp = f.type.cpp;
    sf.value = f.value;
    const std::string zero = zero_value(sf);
    const bool params = (kind == "params");
    return indent + decl +
           (!f.value.empty() ? " = " + f.value
            : zero.empty()   ? ""
                             : " = " + zero) +
           ";" + (params && f.value.empty() ? "  // no DEFAULT: the file must give it" : "") +
           (f.unit.empty() ? "" : "  // " + f.unit) + "\n";
}

// Patch a struct body's members between `{` and `}`: lines and comments nobody changed stay as they are.
void patch_struct_body(const std::string& raw, const std::string& blanked, std::size_t open_brace,
                       std::size_t close_brace, const std::vector<ViewField>& old_fields,
                       const std::vector<ViewField>& new_fields, const std::string& kind,
                       const std::string& default_indent, const std::map<std::string, std::string>& renamed_to,
                       ScaffoldTypes& types, std::set<std::string>& std_headers, std::vector<RawEdit>& raw_edits) {
    const auto members = parse_struct_members(raw, blanked, open_brace, close_brace);
    std::map<std::string, std::string> renamed_from;
    for (const auto& [from, to] : renamed_to) renamed_from[to] = from;

    std::map<std::string, const ViewField*> old_map;
    for (const auto& f : old_fields) old_map[f.name] = &f;
    std::map<std::string, const ParsedMember*> mem_map;
    bool any_multi = false;
    std::string indent = default_indent;
    for (const auto& m : members) {
        mem_map[m.name] = &m;
        if (m.multi_decl) any_multi = true;
        if (!m.indent.empty()) indent = m.indent;
    }

    // Resolve all new fields' declarations/includes/std_headers first
    auto build_updated_line = [&](const ViewField& nf) -> std::string {
        const std::string orig_name = renamed_from.count(nf.name) ? renamed_from[nf.name] : nf.name;
        const auto oit = old_map.find(orig_name);
        const auto mit = mem_map.find(orig_name);
        // Always run format_member_decl so types.includes / types.ros_packages / std_headers stay accurate
        const std::string formatted = format_new_member_line(nf, kind, indent, types, std_headers);
        if (oit == old_map.end() || mit == mem_map.end() || mit->second->multi_decl) return formatted;
        const ViewField& of = *oit->second;
        const ParsedMember& pm = *mit->second;
        const bool type_unchanged = type_same(of.type, nf.type);
        const bool val_unchanged = values_equivalent(of.value, nf.value);
        if (type_unchanged && val_unchanged) {
            std::string line = raw.substr(pm.line_start, pm.line_end - pm.line_start);
            if (orig_name != nf.name && pm.name_start >= pm.line_start && pm.name_end <= pm.line_end &&
                raw.substr(pm.name_start, pm.name_end - pm.name_start) == orig_name) {
                line.replace(pm.name_start - pm.line_start, pm.name_end - pm.name_start, nf.name);
            }
            return line;
        }
        if (type_unchanged && !val_unchanged) {
            // Preserve user's C++ type spelling and any custom trailing comment; update initializer (and renamed name)
            StructField sf;
            sf.name = nf.name;
            sf.type = nf.type.id;
            sf.cpp = nf.type.cpp;
            sf.value = nf.value;
            const std::string zero = zero_value(sf);
            const std::string new_val = !nf.value.empty() ? nf.value : zero;
            std::string line = raw.substr(pm.line_start, pm.line_end - pm.line_start);
            const std::size_t rel_semi = pm.semi_pos - pm.line_start;
            if (pm.init_start > 0 && pm.init_end >= pm.init_start && pm.init_end <= pm.semi_pos) {
                const std::size_t rel_is = pm.init_start - pm.line_start;
                const std::size_t rel_ie = pm.init_end - pm.line_start;
                const std::string rep = new_val.empty() ? ""
                                                        : (pm.brace_init && !new_val.empty() && new_val.front() == '{'
                                                               ? new_val
                                                               : "= " + new_val);
                if (new_val.empty()) {
                    std::size_t trim_s = rel_is;
                    while (trim_s > 0 && (line[trim_s - 1] == ' ' || line[trim_s - 1] == '\t')) --trim_s;
                    line.replace(trim_s, rel_ie - trim_s, "");
                } else {
                    line.replace(rel_is, rel_ie - rel_is, rep);
                }
            } else if (!new_val.empty()) {
                line.insert(rel_semi, " = " + new_val);
            }
            if (orig_name != nf.name && pm.name_start >= pm.line_start && pm.name_end <= pm.semi_pos &&
                raw.substr(pm.name_start, pm.name_end - pm.name_start) == orig_name) {
                line.replace(pm.name_start - pm.line_start, pm.name_end - pm.name_start, nf.name);
            }
            // Strip scaffold's "// no DEFAULT: the file must give it" when a default was added
            if (kind == "params" && !nf.value.empty()) {
                const std::string marker = "  // no DEFAULT: the file must give it";
                if (const auto mp = line.find(marker); mp != std::string::npos) line.erase(mp, marker.size());
            }
            return line;
        }
        return formatted;
    };

    // Check if member list is completely unchanged (same names, types, values, order)
    bool body_unchanged = (old_fields.size() == new_fields.size());
    for (std::size_t i = 0; body_unchanged && i < old_fields.size(); ++i) {
        if (old_fields[i].name != new_fields[i].name || !type_same(old_fields[i].type, new_fields[i].type) ||
            !values_equivalent(old_fields[i].value, new_fields[i].value))
            body_unchanged = false;
    }
    if (body_unchanged) { return; }

    // Check if surgical per-line edits are possible (no multi_decl, surviving order preserved, additions only at end)
    std::vector<std::string> surviving_old, surviving_new;
    std::set<std::string> old_mapped_names, new_names;
    for (const auto& m : members) old_mapped_names.insert(map_rename(m.name, renamed_to));
    for (const auto& nf : new_fields) new_names.insert(nf.name);
    for (const auto& m : members) {
        const std::string mn = map_rename(m.name, renamed_to);
        if (new_names.count(mn)) surviving_old.push_back(mn);
    }
    for (const auto& nf : new_fields)
        if (old_mapped_names.count(nf.name)) surviving_new.push_back(nf.name);

    bool can_line_patch = !any_multi && (surviving_old == surviving_new);
    if (can_line_patch) {
        bool seen_new = false;
        for (const auto& nf : new_fields) {
            if (!old_mapped_names.count(nf.name)) seen_new = true;
            else if (seen_new) {
                can_line_patch = false;
                break;
            }
        }
    }

    if (can_line_patch && !members.empty()) {
        std::map<std::string, const ViewField*> new_map;
        for (const auto& nf : new_fields) new_map[nf.name] = &nf;
        std::size_t append_at = members.back().line_end;
        for (const auto& m : members) {
            const std::string mapped = map_rename(m.name, renamed_to);
            const auto nit = new_map.find(mapped);
            if (nit == new_map.end()) {
                raw_edits.push_back({m.line_start, m.line_end, ""});
            } else {
                const std::string orig_line = raw.substr(m.line_start, m.line_end - m.line_start);
                const std::string updated = build_updated_line(*nit->second);
                if (updated != orig_line) { raw_edits.push_back({m.line_start, m.line_end, updated}); }
            }
        }
        std::string appended;
        for (const auto& nf : new_fields) {
            if (!old_mapped_names.count(nf.name)) appended += build_updated_line(nf);
        }
        if (!appended.empty()) { raw_edits.push_back({append_at, append_at, appended}); }
        return;
    }

    // Reordered, inserted in middle, empty struct, or multi-declarator: replace body inside `{ ... }`
    std::size_t body_start = open_brace + 1;
    if (body_start < close_brace && raw[body_start] == '\r') ++body_start;
    if (body_start < close_brace && raw[body_start] == '\n') ++body_start;
    std::size_t body_end = close_brace;
    while (body_end > body_start && (raw[body_end - 1] == ' ' || raw[body_end - 1] == '\t')) --body_end;

    std::string rebuilt;
    if (new_fields.empty()) {
        rebuilt = indent + "// its fields\n";
    } else {
        for (const auto& nf : new_fields) rebuilt += build_updated_line(nf);
    }
    raw_edits.push_back({body_start, body_end, rebuilt});
}

std::string format_params_or_hw_macro(const std::string& macro_name, const std::string& arg0, const SpecView& v) {
    std::string declared;
    for (std::size_t k = 0; k < v.fields.size(); ++k) {
        const auto& f = v.fields[k];
        const std::string item = "FIELD(" + f.name + (f.value.empty() ? "" : ", DEFAULT(" + f.value + ")") +
                                 (f.min.empty() ? "" : ", RANGE(" + f.min + ", " + f.max + ")") +
                                 (f.unit.empty() ? "" : ", UNIT(" + quoted_cpp_string(f.unit) + ")") +
                                 (f.desc.empty() ? "" : ", DESC(" + quoted_cpp_string(f.desc) + ")") +
                                 (f.key.empty() ? "" : ", KEY(" + quoted_cpp_string(f.key) + ")") + ")";
        if (f.group.empty()) {
            declared += ",\n          " + item;
            continue;
        }
        const bool first = (k == 0 || v.fields[k - 1].group != f.group);
        const bool last = (k + 1 == v.fields.size() || v.fields[k + 1].group != f.group);
        if (first) {
            const auto g = std::find_if(v.groups.begin(), v.groups.end(),
                                        [&](const ViewGroup& x) { return x.name == f.group; });
            const std::string persist = (g != v.groups.end()) ? g->persist : "ask";
            const bool immediate = (g != v.groups.end()) ? g->apply_immediate : false;
            declared += ",\n          GROUP(" + quoted_cpp_string(f.group) +
                        (persist == "never" ? ", PERSIST(never)" : "") + (immediate ? ", APPLY(immediate)" : "");
        }
        declared += ",\n                " + item + (last ? ")" : "");
    }
    return macro_name + "(" + arg0 + declared + ")";
}

void plan_struct_edits(const std::string& root, const Shown& old_shown, const std::string& raw,
                       const SpecView& new_view, const std::map<std::string, std::string>& unsaved, EditPlan& plan) {
    const SpecView& old_v = old_shown.view;
    const std::string pkg = package_name(root);
    const PosIndex idx(raw);

    // ---- 1) .msg files (msg/<Name>.msg + CMakeLists.txt + package.xml) ----
    if (old_v.kind == "msg") {
        // Parse existing lines preserving leading comment block and per-item trailing comments
        struct MsgLine {
            std::string raw_line;
            std::string kind;  // "other", "const", "field"
            std::string name, type, value;
        };
        std::vector<MsgLine> lines;
        std::istringstream in(raw);
        for (std::string line; std::getline(in, line);) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            MsgLine ml{line, "other", "", "", ""};
            const std::string t = trim(line);
            if (!t.empty() && t[0] != '#') {
                const auto sp = t.find_first_of(" \t");
                if (sp != std::string::npos) {
                    const std::string typ = t.substr(0, sp);
                    std::string rest = trim(t.substr(sp));
                    const auto eq = rest.find('='), hash = rest.find('#');
                    if (eq != std::string::npos && (hash == std::string::npos || eq < hash)) {
                        ml.kind = "const";
                        ml.type = typ;
                        ml.name = trim(rest.substr(0, eq));
                        std::string val = trim(rest.substr(eq + 1));
                        const bool q = !val.empty() && val[0] == '"';
                        if (q) {
                            const auto c2 = val.find('"', 1);
                            if (c2 != std::string::npos) val = val.substr(1, c2 - 1);
                        } else if (const auto h = val.find('#'); h != std::string::npos) {
                            val = trim(val.substr(0, h));
                        }
                        std::string why;
                        ml.value = msg_constant_value(typ, val, q, why);
                    } else {
                        if (hash != std::string::npos) rest = trim(rest.substr(0, hash));
                        ml.kind = "field";
                        ml.type = typ;
                        ml.name = rest.substr(0, rest.find_first_of(" \t"));
                    }
                }
            }
            lines.push_back(std::move(ml));
        }

        // Preserve leading header comments
        std::string updated;
        std::size_t header_end = 0;
        while (header_end < lines.size() && lines[header_end].kind == "other") {
            const std::string t = trim(lines[header_end].raw_line);
            if (t.empty() && header_end > 0) break;
            updated += lines[header_end].raw_line + "\n";
            ++header_end;
        }
        std::map<std::string, const MsgLine*> old_consts, old_fields_l;
        for (const auto& ml : lines) {
            if (ml.kind == "const") old_consts[ml.name] = &ml;
            else if (ml.kind == "field") old_fields_l[ml.name] = &ml;
        }
        for (const auto& c : new_view.constants) {
            const auto it = old_consts.find(c.name);
            if (it != old_consts.end() && it->second->type == c.type && it->second->value == c.value) {
                updated += it->second->raw_line + "\n";
            } else {
                updated += c.type + " " + c.name + "=" + c.value + "\n";
            }
        }
        if (!new_view.constants.empty() && !new_view.fields.empty()) updated += "\n";
        std::vector<std::string> deps;
        std::map<std::string, std::string> msg_renamed_from;
        for (const auto& rn : plan.field_renames) msg_renamed_from[rn.to] = rn.from;
        for (const auto& f : new_view.fields) {
            std::string ftype = f.type.id;
            if (ftype.rfind(pkg + "/", 0) == 0) ftype = ftype.substr(pkg.size() + 1);
            std::string dep_pkg, why;
            msg_field_type(ftype, pkg, dep_pkg, why);
            if (!dep_pkg.empty() && std::find(deps.begin(), deps.end(), dep_pkg) == deps.end()) deps.push_back(dep_pkg);

            const std::string orig_fname = msg_renamed_from.count(f.name) ? msg_renamed_from[f.name] : f.name;
            const auto it = old_fields_l.find(orig_fname);
            if (it != old_fields_l.end() && (it->second->type == ftype || it->second->type == pkg + "/" + ftype)) {
                std::string line_out = it->second->raw_line;
                if (orig_fname != f.name) {
                    const auto sp = line_out.find_first_of(" \t");
                    if (sp != std::string::npos) {
                        const auto pos = line_out.find(orig_fname, sp);
                        if (pos != std::string::npos) line_out.replace(pos, orig_fname.size(), f.name);
                    }
                }
                updated += line_out + "\n";
            } else {
                updated += ftype + " " + f.name + "\n";
            }
        }
        if (updated != raw) { plan.edits.push_back(diff_to_edit(old_shown.file, raw, updated)); }
        std::vector<BuildFileChange> build_changes;
        const BuildNeeds needs = plan_message_build(root, old_shown.file, deps, unsaved, build_changes);
        for (const auto& ch : build_changes) plan.edits.push_back(diff_to_edit(ch.rel, ch.before, ch.after));
        for (const auto& a : needs.added) plan.added.push_back(a);
        for (const auto& l : needs.left) plan.unmodified_notes.push_back(l);
        return;
    }

    const std::string blanked = blank_comments(raw);
    std::vector<RawEdit> raw_edits;

    // ---- 2) enum (enum class + FW_ENUM) ----
    if (old_v.kind == "enum") {
        const std::string pat = "enum class " + old_v.name;
        for (std::size_t i = blanked.find(pat); i != std::string::npos; i = blanked.find(pat, i + 1)) {
            std::size_t j = i + pat.size();
            if (j < blanked.size() && (std::isalnum(uc(blanked[j])) || blanked[j] == '_')) continue;
            const auto open = blanked.find_first_of("{;", j);
            if (open == std::string::npos || blanked[open] == ';') continue;
            const auto close = blanked.find('}', open);
            if (close != std::string::npos) {
                raw_edits.push_back({open + 1, close, " " + joined_sep(new_view.values, ", ") + " "});
                break;
            }
        }
        // Update FW_ENUM(arg0, arg1, values...)
        const auto args = macro_arg_spans(blanked, old_shown.reg_span.start, old_shown.reg_span.end);
        if (args.size() >= 2) {
            const std::string a0 = raw.substr(args[0].start, args[0].end - args[0].start);
            const std::string a1 = raw.substr(args[1].start, args[1].end - args[1].start);
            raw_edits.push_back({old_shown.reg_span.start, old_shown.reg_span.end,
                                 "FW_ENUM(" + a0 + ", " + a1 + ", " + joined_sep(new_view.values, ", ") + ")"});
        }
        std::sort(raw_edits.begin(), raw_edits.end(), [](const RawEdit& a, const RawEdit& b) {
            return a.start != b.start ? a.start < b.start : a.end < b.end;
        });
        for (const auto& re : raw_edits)
            plan.edits.push_back({old_shown.file, idx.pos(re.start), idx.pos(re.end), re.text});
        return;
    }

    // ---- 3) file_validator (FW_REGISTER_FILE_VALIDATOR) ----
    if (old_v.kind == "file_validator") {
        if (old_v.function != new_view.function) {
            const auto args = macro_arg_spans(blanked, old_shown.reg_span.start, old_shown.reg_span.end);
            if (args.size() >= 1) {
                const std::string a0 = raw.substr(args[0].start, args[0].end - args[0].start);
                raw_edits.push_back({old_shown.reg_span.start, old_shown.reg_span.end,
                                     "FW_REGISTER_FILE_VALIDATOR(" + a0 + ", &" + new_view.function + ")"});
            }
            // Insert stub if new function is not declared yet (keep old function body intact)
            const auto fns = scan_methods_in_range(raw, blanked, idx, 0, old_shown.reg_span.start, true);
            const bool has_fn = std::any_of(fns.begin(), fns.end(),
                                            [&](const MethodDecl& m) { return m.name == new_view.function; });
            if (!has_fn) {
                std::size_t insert_at = old_shown.reg_span.start;
                while (insert_at > 0 && raw[insert_at - 1] != '\n') --insert_at;
                // Prefer before closing anon namespace if present before registration
                const auto ns_close = blanked.rfind('}', insert_at);
                if (ns_close != std::string::npos) {
                    std::size_t ns_line = ns_close;
                    while (ns_line > 0 && raw[ns_line - 1] != '\n') --ns_line;
                    insert_at = ns_line;
                }
                const std::string stub = "\nstd::string " + new_view.function +
                                         "(const std::filesystem::path& file) {\n"
                                         "    // TODO: open the file and check it\n"
                                         "    (void)file;\n"
                                         "    return {};\n"
                                         "}\n";
                raw_edits.push_back({insert_at, insert_at, stub});
            }
        }
        std::sort(raw_edits.begin(), raw_edits.end(), [](const RawEdit& a, const RawEdit& b) {
            return a.start != b.start ? a.start < b.start : a.end < b.end;
        });
        for (const auto& re : raw_edits)
            plan.edits.push_back({old_shown.file, idx.pos(re.start), idx.pos(re.end), re.text});
        return;
    }

    // ---- Shared setup for C++ struct kinds: params, hardware, type, service ----
    ScaffoldTypes types;
    std::vector<std::string> unread;
    for (const auto& t : collect_types(root, unread, unsaved)) {
        if (t.source == "package" && !t.header.empty() && !t.cpp.empty()) {
            types.own[t.id] = {t.cpp, t.header};
            if (!t.cmake_package.empty()) types.own_pkg[t.id] = {t.cmake_package, t.cmake_target};
        }
    }
    std::set<std::string> std_headers;
    auto load_existing_file = [&](const std::string& rel, std::string& content) -> bool {
        if (const auto it = unsaved.find(rel); it != unsaved.end()) {
            content = it->second;
            return true;
        }
        return read_text(fs::path(root) / rel, content);
    };

    // ---- 4) service (nested struct Request + struct Response) ----
    if (old_v.kind == "service") {
        std::map<std::string, std::string> req_renames, res_renames;
        for (const auto& rn : plan.field_renames) {
            if (rn.from.rfind("Request.", 0) == 0 && rn.to.rfind("Request.", 0) == 0) {
                req_renames[rn.from.substr(8)] = rn.to.substr(8);
            } else if (rn.from.rfind("Response.", 0) == 0 && rn.to.rfind("Response.", 0) == 0) {
                res_renames[rn.from.substr(9)] = rn.to.substr(9);
            } else {
                req_renames[rn.from] = rn.to;
                res_renames[rn.from] = rn.to;
            }
        }
        std::size_t outer_o = 0, outer_c = 0;
        if (!find_struct_body_in(blanked, 0, blanked.size(), old_v.name, outer_o, outer_c)) {
            plan.level = "refused";
            plan.problems.push_back(
                {"error", "/name", fmt("struct %s not found in %s", old_v.name.c_str(), old_shown.file.c_str())});
            return;
        }
        std::size_t req_o = 0, req_c = 0, res_o = 0, res_c = 0;
        if (find_struct_body_in(blanked, outer_o + 1, outer_c, "Request", req_o, req_c)) {
            patch_struct_body(raw, blanked, req_o, req_c, old_v.request, new_view.request, "service", "        ",
                              req_renames, types, std_headers, raw_edits);
        }
        if (find_struct_body_in(blanked, outer_o + 1, outer_c, "Response", res_o, res_c)) {
            patch_struct_body(raw, blanked, res_o, res_c, old_v.response, new_view.response, "service", "        ",
                              res_renames, types, std_headers, raw_edits);
        }
        std::vector<std::string> wanted_inc;
        for (const auto& h : std_headers) wanted_inc.push_back("#include <" + h + ">");
        for (const auto& inc : types.includes) wanted_inc.push_back(inc);
        collect_missing_includes(raw, outer_o, wanted_inc, raw_edits);

        std::sort(raw_edits.begin(), raw_edits.end(), [](const RawEdit& a, const RawEdit& b) {
            return a.start != b.start ? a.start < b.start : a.end < b.end;
        });
        for (const auto& re : raw_edits)
            plan.edits.push_back({old_shown.file, idx.pos(re.start), idx.pos(re.end), re.text});
        if (!types.ros_packages.empty() || !types.fw_packages.empty()) {
            std::vector<BuildFileChange> build_changes;
            const BuildNeeds needs = plan_build_needs(root, types, unsaved, build_changes);
            for (const auto& ch : build_changes) plan.edits.push_back(diff_to_edit(ch.rel, ch.before, ch.after));
            for (const auto& a : needs.added) plan.added.push_back(a);
            for (const auto& l : needs.left) plan.unmodified_notes.push_back(l);
        }
        return;
    }

    // ---- 5) params, hardware, type ----
    std::map<std::string, std::string> field_renamed_to;
    for (const auto& rn : plan.field_renames) field_renamed_to[rn.from] = rn.to;
    std::size_t ob = 0, cb = 0;
    if (!find_struct_body_in(blanked, 0, blanked.size(), old_v.name, ob, cb)) {
        plan.level = "refused";
        plan.problems.push_back(
            {"error", "/name", fmt("struct %s not found in %s", old_v.name.c_str(), old_shown.file.c_str())});
        return;
    }
    patch_struct_body(raw, blanked, ob, cb, old_v.fields, new_view.fields, old_v.kind, "    ", field_renamed_to, types,
                      std_headers, raw_edits);

    const auto reg_args = macro_arg_spans(blanked, old_shown.reg_span.start, old_shown.reg_span.end);
    const std::string cpp_arg0 = !reg_args.empty()
                                     ? raw.substr(reg_args[0].start, reg_args[0].end - reg_args[0].start)
                                     : (!new_view.ns.empty() ? new_view.ns + "::" + new_view.name : new_view.name);

    if (old_v.kind == "params" || old_v.kind == "hardware") {
        bool macro_same = (old_v.fields.size() == new_view.fields.size() &&
                           old_v.groups.size() == new_view.groups.size());
        for (std::size_t i = 0; macro_same && i < old_v.fields.size(); ++i)
            if (!field_same(old_v.fields[i], new_view.fields[i], old_v.kind == "params")) macro_same = false;
        for (std::size_t i = 0; macro_same && i < old_v.groups.size(); ++i)
            if (!group_same(old_v.groups[i], new_view.groups[i])) macro_same = false;
        if (!macro_same) {
            const std::string macro_name = old_v.kind == "params" ? "FW_PARAMS" : "FW_HARDWARE";
            raw_edits.push_back({old_shown.reg_span.start, old_shown.reg_span.end,
                                 format_params_or_hw_macro(macro_name, cpp_arg0, new_view)});
        }
    } else if (old_v.kind == "type") {
        const std::string cpp_full = !new_view.ns.empty() ? (new_view.ns + "::" + new_view.name) : new_view.name;
        const std::string id_str = !new_view.id.empty() ? new_view.id : (pkg + "/" + new_view.name);
        const std::string id_arg1 = reg_args.size() >= 2
                                        ? raw.substr(reg_args[1].start, reg_args[1].end - reg_args[1].start)
                                        : ("\"" + id_str + "\"");
        const std::string snake = message_header(new_view.name);
        const std::string ns_name = !new_view.ns.empty() ? new_view.ns : pkg;

        // Inserted (a) before the enclosing namespace closes (or after the struct), (b) before FW_REGISTER_TYPE
        std::size_t ns_insert_at = find_enclosing_ns_close(blanked, ob);
        if (ns_insert_at != std::string::npos) {
            while (ns_insert_at > 0 && raw[ns_insert_at - 1] != '\n') --ns_insert_at;
        } else {
            // Global namespace: right after `struct Name { ... };\n`
            std::size_t after = cb + 1;
            while (after < blanked.size() && blanked[after] != ';') ++after;
            if (after < blanked.size()) ++after;
            while (after < raw.size() && raw[after] != '\n') ++after;
            if (after < raw.size() && raw[after] == '\n') ++after;
            ns_insert_at = after;
        }
        std::size_t reg_line_start = old_shown.reg_span.start;
        while (reg_line_start > 0 && raw[reg_line_start - 1] != '\n') --reg_line_start;

        std::string ns_insert_text;
        std::string before_reg_text;
        std::string cpp_bodies;  // new stubs for types/<snake>.cpp

        // (a) wire + adapter: create types/<snake>_ros.hpp, add #include before FW_REGISTER_TYPE, add ROS build deps
        std::string wire_cpp;
        const bool wire_changed = !type_same(old_v.wire, new_view.wire);
        if (!new_view.wire.id.empty() || !new_view.wire.cpp.empty()) {
            if (!new_view.wire.id.empty()) {
                std::vector<std::string> msg_fields;
                std::string why;
                const auto m = adapter_target(new_view.wire.id, msg_fields, &why);
                if (m) {
                    wire_cpp = m->cpp();
                    if (std::find(types.ros_packages.begin(), types.ros_packages.end(), m->pkg) ==
                        types.ros_packages.end())
                        types.ros_packages.push_back(m->pkg);
                    if (wire_changed) {
                        const std::string ros_rel = "types/" + snake + "_ros.hpp";
                        const std::string ros_inc = "#include \"" + ros_rel + "\"";
                        std::string existing_ros;
                        const bool ros_exists = load_existing_file(ros_rel, existing_ros);
                        if (!ros_exists && raw.find("rclcpp::TypeAdapter") == std::string::npos) {
                            std::vector<std::string> member_lines;
                            ScaffoldTypes scratch = types;
                            std::set<std::string> scratch_std;
                            for (const auto& f : new_view.fields) {
                                member_lines.push_back(format_member_decl(f, scratch, scratch_std) + ";");
                            }
                            const std::string ros_text =
                                "#pragma once\n// The TypeAdapter of " + id_str +
                                ": written by fw scaffold --kind adapter.\n"
                                "// " +
                                old_shown.file +
                                " includes it after the struct, before its FW_REGISTER_TYPE (which names " + m->cpp() +
                                "):\n"
                                "// it needs " +
                                cpp_full + " declared, and does not include its header.\n\n" + adapter_includes(*m) +
                                "\n" +
                                adapter_specialization(cpp_full, id_str, *m, member_lines, old_shown.file, msg_fields);
                            plan.creates.push_back({ros_rel, ros_text});
                            if (raw.find(ros_inc) == std::string::npos) { before_reg_text += ros_inc + "\n"; }
                        } else if (ros_exists) {
                            if (raw.find(ros_inc) == std::string::npos) { before_reg_text += ros_inc + "\n"; }
                            plan.level = "listed";
                            plan.todo.push_back(
                                {ros_rel, 1,
                                 fmt("wire changed to %s: existing %s was kept; update its TypeAdapter conversions",
                                     m->id().c_str(), ros_rel.c_str())});
                        }
                    }
                } else {
                    wire_cpp = !new_view.wire.cpp.empty() ? new_view.wire.cpp : types.cpp(new_view.wire.id);
                }
            } else {
                wire_cpp = new_view.wire.cpp;
            }
        }

        // (b) VIEW(msg, &fn)
        const bool had_view = !old_v.view_fn.empty();
        const bool has_view = !new_view.view_fn.empty();
        const bool view_changed = (old_v.view_fn != new_view.view_fn) || !type_same(old_v.view_msg, new_view.view_msg);
        std::string view_msg_cpp;
        std::string full_view_fn = new_view.view_fn;
        if (has_view) {
            view_msg_cpp = !new_view.view_msg.cpp.empty() ? new_view.view_msg.cpp : types.cpp(new_view.view_msg.id);
            if (!new_view.view_msg.id.empty()) types.cpp(new_view.view_msg.id);  // ensure include + ros_package
            if (full_view_fn.find("::") == std::string::npos && !new_view.ns.empty())
                full_view_fn = new_view.ns + "::" + full_view_fn;
            const std::string bare_vfn = full_view_fn.substr(
                full_view_fn.rfind("::") == std::string::npos ? 0 : full_view_fn.rfind("::") + 2);
            if (!had_view) {
                const std::string sig = "void " + bare_vfn + "(const " + new_view.name + "& t, " + view_msg_cpp +
                                        "& out)";
                ns_insert_text += "\n// What a tap records of a " + new_view.name + " (VIEW)\n" + sig + ";\n";
                cpp_bodies += "\n// What a tap records of a " + new_view.name + " (VIEW)\n" + sig +
                              " {\n    // TODO: fill out from t\n    (void)t;\n    (void)out;\n}\n";
            } else if (view_changed) {
                plan.level = "listed";
                plan.todo.push_back({old_shown.file, old_shown.line,
                                     fmt("VIEW changed to VIEW(%s, &%s): update view declaration and implementation",
                                         view_msg_cpp.c_str(), full_view_fn.c_str())});
            }
        }

        // (c) store (fw_save / fw_load)
        if (!old_v.store && new_view.store) {
            std_headers.insert("filesystem");
            const std::string save = "void fw_save(const " + new_view.name + "& t, const std::filesystem::path& file)";
            const std::string load = "void fw_load(" + new_view.name + "& t, const std::filesystem::path& file)";
            ns_insert_text += "\n// Saved to data:// between runs (store): fw_save writes it, fw_load reads it back\n" +
                              save + ";\n" + load + ";\n";
            cpp_bodies +=
                "\n// Saved to data:// between runs (store)\n" + save +
                " {\n    // TODO: write t to file\n    (void)t;\n    (void)file;\n}\n\n" + load +
                " {\n    // TODO: read t back from file; throw when it is not one\n    (void)t;\n    (void)file;\n}\n";
        }

        // Create or append types/<snake>.cpp for new view / store stubs
        if (!cpp_bodies.empty()) {
            const std::string src_rel = "types/" + snake + ".cpp";
            std::string existing_src;
            if (!load_existing_file(src_rel, existing_src)) {
                const std::string label = (!has_view) ? "store" : (new_view.store ? "view and store" : "view");
                std::string src_text = "// " + new_view.name + "'s " + label +
                                       ": written by fw scaffold.\n#include \"" + old_shown.file + "\"\n\n";
                if (!new_view.ns.empty()) {
                    src_text += "namespace " + ns_name + " {\n" + cpp_bodies + "\n}  // namespace " + ns_name + "\n";
                } else {
                    src_text += cpp_bodies;
                }
                plan.creates.push_back({src_rel, src_text});
            } else {
                // Append stubs before closing namespace (or EOF)
                std::size_t at = existing_src.size();
                if (!new_view.ns.empty()) {
                    const auto ns_end = existing_src.rfind("}  // namespace");
                    const auto brace_end = ns_end != std::string::npos ? ns_end : existing_src.rfind('}');
                    if (brace_end != std::string::npos) {
                        at = brace_end;
                        while (at > 0 && existing_src[at - 1] != '\n') --at;
                    }
                }
                std::string after_src = existing_src;
                after_src.insert(at, cpp_bodies + "\n");
                plan.edits.push_back(diff_to_edit(src_rel, existing_src, after_src));
            }
        }

        // (d) FW_REGISTER_TYPE update
        if (wire_changed || view_changed) {
            std::string reg = "FW_REGISTER_TYPE(" + cpp_arg0 + ", " + id_arg1;
            if (!wire_cpp.empty()) reg += ", " + wire_cpp;
            else if (has_view) reg += ", VIEW(" + view_msg_cpp + ", &" + full_view_fn + ")";
            reg += ")";
            raw_edits.push_back({old_shown.reg_span.start, old_shown.reg_span.end, reg});
        }

        // (e) Trait macros: FW_COW_TYPE, FW_TILE_TYPE, FW_TILE_UNCHECKED
        std::vector<std::string> old_fnames, new_fnames;
        for (const auto& f : old_v.fields) old_fnames.push_back(f.name);
        for (const auto& f : new_view.fields) new_fnames.push_back(f.name);
        const bool fnames_changed = (old_fnames != new_fnames);
        const auto traits = find_trait_macros(raw, blanked, new_view.name, cpp_full);
        const TraitMacroHit* cow_hit = nullptr;
        const TraitMacroHit* tile_hit = nullptr;
        for (const auto& t : traits) {
            if (t.macro == "FW_COW_TYPE") cow_hit = &t;
            else tile_hit = &t;
        }
        if (new_view.cow) {
            const std::string cow_a0 = cow_hit ? cow_hit->arg0 : cpp_full;
            const std::string cow_call = "FW_COW_TYPE(" + cow_a0 + ", " + joined_sep(new_fnames, ", ") + ")";
            if (cow_hit) {
                if (fnames_changed) raw_edits.push_back({cow_hit->call_start, cow_hit->call_end, cow_call});
            } else {
                before_reg_text += cow_call + ";\n";
            }
        } else if (cow_hit) {
            raw_edits.push_back({cow_hit->line_start, cow_hit->line_end, ""});
        }

        if (!new_view.tile.empty()) {
            const std::string tile_a0 = tile_hit ? tile_hit->arg0 : new_view.name;
            const std::string tile_call = new_view.tile == "checked"
                                              ? ("FW_TILE_TYPE(" + tile_a0 + ", " + joined_sep(new_fnames, ", ") + ")")
                                              : ("FW_TILE_UNCHECKED(" + tile_a0 + ")");
            if (tile_hit) {
                if (old_v.tile != new_view.tile || (new_view.tile == "checked" && fnames_changed)) {
                    raw_edits.push_back({tile_hit->call_start, tile_hit->call_end, tile_call});
                }
            } else {
                ns_insert_text += "\n" + tile_call + ";\n";
            }
        } else if (tile_hit) {
            raw_edits.push_back({tile_hit->line_start, tile_hit->line_end, ""});
        }

        if (!ns_insert_text.empty()) { raw_edits.push_back({ns_insert_at, ns_insert_at, ns_insert_text + "\n"}); }
        if (!before_reg_text.empty()) { raw_edits.push_back({reg_line_start, reg_line_start, before_reg_text}); }
    }

    // Missing #include lines in header
    std::vector<std::string> wanted_inc;
    for (const auto& h : std_headers) wanted_inc.push_back("#include <" + h + ">");
    for (const auto& inc : types.includes) wanted_inc.push_back(inc);
    collect_missing_includes(raw, ob, wanted_inc, raw_edits);

    // Sort, coalesce & emit non-overlapping TextEdits for the header
    finalize_raw_edits(raw_edits);
    for (const auto& re : raw_edits) {
        plan.edits.push_back({old_shown.file, idx.pos(re.start), idx.pos(re.end), re.text});
    }

    // Build file updates (CMakeLists.txt & package.xml)
    if (!types.ros_packages.empty() || !types.fw_packages.empty() || types.ros) {
        std::vector<BuildFileChange> build_changes;
        const BuildNeeds needs = plan_build_needs(root, types, unsaved, build_changes);
        for (const auto& ch : build_changes) plan.edits.push_back(diff_to_edit(ch.rel, ch.before, ch.after));
        for (const auto& a : needs.added) plan.added.push_back(a);
        for (const auto& l : needs.left) plan.unmodified_notes.push_back(l);
    }
}

bool apply_edits_to_text(const std::string& orig, const std::vector<TextEdit>& edits, std::string& out,
                         std::string& why) {
    // Build 1-based line start byte offsets (UTF-8 byte columns)
    std::vector<std::size_t> lines = {0};
    for (std::size_t i = 0; i < orig.size(); ++i)
        if (orig[i] == '\n') lines.push_back(i + 1);
    auto to_off = [&](TextPos p, std::size_t& off) -> bool {
        if (p.line < 1 || static_cast<std::size_t>(p.line) > lines.size() || p.col < 1) return false;
        const std::size_t base = lines[static_cast<std::size_t>(p.line) - 1];
        const std::size_t limit = static_cast<std::size_t>(p.line) < lines.size()
                                      ? lines[static_cast<std::size_t>(p.line)]
                                      : orig.size();
        off = base + static_cast<std::size_t>(p.col - 1);
        return off <= limit;
    };
    struct SpanEdit {
        std::size_t s, e;
        std::string text;
    };
    std::vector<SpanEdit> spans;
    spans.reserve(edits.size());
    for (const auto& ed : edits) {
        std::size_t s = 0, e = 0;
        if (!to_off(ed.start, s) || !to_off(ed.end, e) || s > e) {
            why = "edit range is out of bounds";
            return false;
        }
        spans.push_back({s, e, ed.text});
    }
    std::sort(spans.begin(), spans.end(),
              [](const SpanEdit& a, const SpanEdit& b) { return a.s != b.s ? a.s < b.s : a.e < b.e; });
    for (std::size_t i = 1; i < spans.size(); ++i) {
        if (spans[i].s < spans[i - 1].e) {
            why = "overlapping edits generated";
            return false;
        }
    }
    out = orig;
    for (auto it = spans.rbegin(); it != spans.rend(); ++it) { out.replace(it->s, it->e - it->s, it->text); }
    return true;
}

bool write_file_atomic(const fs::path& path, const std::string& content, std::string& why) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    const fs::path tmp = path.string() + ".fw_tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) {
            why = "cannot open temporary file for " + path.string();
            return false;
        }
        f.write(content.data(), static_cast<std::streamsize>(content.size()));
        if (!f.flush()) {
            why = "failed writing " + path.string();
            fs::remove(tmp, ec);
            return false;
        }
    }
    fs::rename(tmp, path, ec);
    if (ec) {
        why = "failed renaming temporary file to " + path.string() + ": " + ec.message();
        fs::remove(tmp, ec);
        return false;
    }
    return true;
}
}  // namespace

bool load_edit_target(const std::string& root, const std::string& target,
                      const std::map<std::string, std::string>& unsaved, Shown& out, std::string& rel_file,
                      std::string& file_text, std::string& why) {
    if (root.empty()) {
        why = "no package.xml in this folder or above; run it in the project or give --root";
        return false;
    }
    const auto hash = target.find('#');
    rel_file = hash == std::string::npos ? target : target.substr(0, hash);
    const std::string want_name = hash == std::string::npos ? "" : target.substr(hash + 1);
    if (!is_under_root(root, rel_file)) {
        why = fmt("target path '%s' escapes the project root", rel_file.c_str());
        return false;
    }
    if (const auto it = unsaved.find(rel_file); it != unsaved.end()) {
        file_text = it->second;
    } else if (!read_text(fs::path(root) / rel_file, file_text)) {
        why = fmt("cannot read %s", rel_file.c_str());
        return false;
    }
    auto items = show_file(root, rel_file, file_text, unsaved);
    if (!want_name.empty()) {
        items.erase(std::remove_if(items.begin(), items.end(), [&](const Shown& s) { return s.name != want_name; }),
                    items.end());
    }
    if (items.empty()) {
        why = want_name.empty() ? fmt("no registration found in %s", rel_file.c_str())
                                : fmt("no registration named '%s' in %s", want_name.c_str(), rel_file.c_str());
        return false;
    }
    if (items.size() > 1) {
        std::vector<std::string> names;
        for (const auto& s : items) names.push_back(s.name);
        why = fmt("%s has multiple registrations (%s): specify %s#<name>", rel_file.c_str(), joined_csv(names).c_str(),
                  rel_file.c_str());
        return false;
    }
    if (!items[0].readable) {
        why = fmt("cannot edit %s#%s: %s", rel_file.c_str(), items[0].name.c_str(), items[0].why.c_str());
        return false;
    }
    out = std::move(items[0]);
    return true;
}

void classify_edit(const Shown& old_shown, const std::string& file_text, const SpecView& new_view,
                   const std::vector<RenamePair>& renames, EditPlan& plan, bool& is_noop) {
    is_noop = false;
    const SpecView& old_v = old_shown.view;

    // Refused edits (never touch files)
    if (old_v.kind != new_view.kind) {
        plan.level = "refused";
        plan.problems.push_back({"error", "/kind",
                                 fmt("changing kind from '%s' to '%s' is refused: create a new file instead",
                                     old_v.kind.c_str(), new_view.kind.c_str())});
    }
    if (old_v.name != new_view.name) {
        plan.level = "refused";
        plan.problems.push_back(
            {"error", "/name",
             fmt("renaming '%s' to '%s' is refused: renaming a block or type touches many C++ files; rename manually",
                 old_v.name.c_str(), new_view.name.c_str())});
    }
    if ((old_v.kind == "type" || old_v.kind == "enum") && !old_v.id.empty() && !new_view.id.empty() &&
        old_v.id != new_view.id) {
        plan.level = "refused";
        plan.problems.push_back(
            {"error", "/id",
             fmt("changing type ID from '%s' to '%s' is refused: rename manually across C++ and graphs",
                 old_v.id.c_str(), new_view.id.c_str())});
    }
    if (is_block_kind(old_v.kind) && !old_v.form.empty() && !new_view.form.empty() && old_v.form != new_view.form) {
        plan.level = "refused";
        plan.problems.push_back(
            {"error", "/form",
             fmt("switching form from '%s' to '%s' is refused: convert between function and class manually",
                 old_v.form.c_str(), new_view.form.c_str())});
    }
    if (plan.level == "refused") return;

    // Semantic no-op -> 0 edits, level "auto"
    if (renames.empty()) {
        const YAML::Node old_norm = normalize_spec_node(old_shown.spec);
        const YAML::Node new_norm = normalize_spec_node(spec_json(new_view));
        if (yaml_equal(old_norm, new_norm)) {
            plan.level = "auto";
            is_noop = true;
            return;
        }
    }

    // Validate explicit renames (never guess renames)
    if (!validate_and_record_renames(old_v, new_view, renames, plan)) return;

    // Refuse editing a FW_PARAMS field's default if its member initializer and DEFAULT(...) disagreed
    check_params_dual_defaults(old_shown, file_text, new_view, renames, plan);
    if (plan.level == "refused") return;

    // Listed edits (method body kept; the compiler flags the references left)
    plan.level = "auto";
    if (!is_block_kind(old_v.kind)) {
        if (old_v.kind == "type") {
            const std::string snake = message_header(old_v.name);
            if (old_v.store && !new_view.store) {
                plan.level = "listed";
                plan.todo.push_back(
                    {old_shown.file, old_shown.line,
                     fmt("removed store (fw_save / fw_load): existing declarations and types/%s.cpp bodies are kept",
                         snake.c_str())});
            }
            if (!old_v.view_fn.empty() && new_view.view_fn.empty()) {
                plan.level = "listed";
                plan.todo.push_back({old_shown.file, old_shown.line,
                                     fmt("removed VIEW(&%s): existing declaration and types/%s.cpp body are kept",
                                         old_v.view_fn.c_str(), snake.c_str())});
            }
        } else if (old_v.kind == "file_validator" && old_v.function != new_view.function) {
            plan.level = "listed";
            plan.todo.push_back({old_shown.file, old_shown.line,
                                 fmt("validator function changed %s -> %s: previous function body is kept",
                                     old_v.function.c_str(), new_view.function.c_str())});
        }
        return;
    }
    if (is_block_kind(old_v.kind)) {
        std::map<std::string, std::string> renamed_to;
        for (const auto& rn : renames) renamed_to[rn.from] = rn.to;

        auto check_removed_ports = [&](const std::vector<ViewPort>& old_list, const std::vector<ViewPort>& new_list) {
            std::set<std::string> new_names;
            for (const auto& p : new_list) new_names.insert(p.name);
            for (const auto& p : old_list) {
                if (new_names.count(p.name)) continue;
                if (auto it = renamed_to.find(p.name); it != renamed_to.end() && new_names.count(it->second)) continue;
                plan.level = "listed";
                plan.todo.push_back({old_shown.file, old_shown.line,
                                     fmt("removed port '%s': existing method bodies are kept; update body references",
                                         p.name.c_str())});
            }
        };
        auto check_removed_calls = [&](const std::vector<ViewCall>& old_list, const std::vector<ViewCall>& new_list) {
            std::set<std::string> new_names;
            for (const auto& c : new_list) new_names.insert(c.name);
            for (const auto& c : old_list) {
                if (new_names.count(c.name)) continue;
                if (auto it = renamed_to.find(c.name); it != renamed_to.end() && new_names.count(it->second)) continue;
                plan.level = "listed";
                plan.todo.push_back({old_shown.file, old_shown.line,
                                     fmt("removed port '%s': existing method bodies are kept; update body references",
                                         c.name.c_str())});
            }
        };
        check_removed_ports(old_v.inputs, new_view.inputs);
        check_removed_ports(old_v.outputs, new_view.outputs);
        check_removed_ports(old_v.resources, new_view.resources);
        check_removed_calls(old_v.calls, new_view.calls);
        check_removed_calls(old_v.serves, new_view.serves);

        if (is_class_block(old_v)) {
            std::map<std::string, std::string> new_roles;
            for (const auto& p : new_view.inputs) new_roles[p.name] = p.role;
            for (const auto& p : old_v.inputs) {
                const std::string target_name = renamed_to.count(p.name) ? renamed_to[p.name] : p.name;
                const auto it = new_roles.find(target_name);
                if (it == new_roles.end()) continue;
                const bool swapped = (p.role == "trigger" && it->second == "latest") ||
                                     (p.role == "latest" && it->second == "trigger");
                if (swapped) {
                    plan.level = "listed";
                    plan.todo.push_back({old_shown.file, old_shown.line,
                                         fmt("input '%s' switched role %s -> %s: update handler body access",
                                             target_name.c_str(), p.role.c_str(), it->second.c_str())});
                }
            }
        }
    }
}

EditPlan plan_spec_apply(const std::string& root, const Shown& old_shown, const std::string& file_text,
                         const SpecView& new_view, const std::vector<RenamePair>& renames,
                         const std::map<std::string, std::string>& unsaved) {
    EditPlan plan;
    bool is_noop = false;
    classify_edit(old_shown, file_text, new_view, renames, plan, is_noop);
    if (plan.level == "refused" || is_noop) return plan;

    if (is_block_kind(old_shown.view.kind)) {
        plan_block_edits(root, old_shown, file_text, new_view, unsaved, plan);
    } else {
        plan_struct_edits(root, old_shown, file_text, new_view, unsaved, plan);
    }
    if (plan.level == "refused") return plan;

    if (!plan.port_renames.empty() || !plan.field_renames.empty()) {
        plan_cross_file_renames(root, old_shown, new_view, unsaved, plan);
    }
    return plan;
}

TextEdit diff_to_text_edit(const std::string& rel, const std::string& before, const std::string& after) {
    return diff_to_edit(rel, before, after);
}

std::string todos_json(const std::vector<ApplyTodo>& todos) {
    std::vector<std::string> items;
    items.reserve(todos.size());
    for (const auto& t : todos) {
        items.push_back("{\"file\":" + json_string(t.file) + ",\"line\":" + std::to_string(t.line) +
                        ",\"message\":" + json_string(t.message) + "}");
    }
    return "[" + joined_csv(items) + "]";
}

std::string apply_plan_json(const EditPlan& plan) {
    std::vector<std::string> edits;
    for (const auto& e : plan.edits) {
        edits.push_back("{\"file\":" + json_string(e.file) + ",\"start\":{\"line\":" + std::to_string(e.start.line) +
                        ",\"col\":" + std::to_string(e.start.col) +
                        "},\"end\":{\"line\":" + std::to_string(e.end.line) + ",\"col\":" + std::to_string(e.end.col) +
                        "},\"text\":" + json_string(e.text) + "}");
    }
    std::vector<std::string> creates;
    for (const auto& c : plan.creates) {
        creates.push_back("{\"file\":" + json_string(c.file) + ",\"text\":" + json_string(c.text) + "}");
    }
    auto pairs_json = [](const std::vector<RenamePair>& pairs) {
        std::vector<std::string> out;
        for (const auto& p : pairs)
            out.push_back("{\"from\":" + json_string(p.from) + ",\"to\":" + json_string(p.to) + "}");
        return "[" + joined_csv(out) + "]";
    };
    std::vector<std::string> added;
    for (const auto& a : plan.added) added.push_back(json_string(a));
    std::vector<std::string> notes;
    for (const auto& n : plan.unmodified_notes) notes.push_back(json_string(n));
    std::vector<std::string> probs;
    for (const auto& p : plan.problems) {
        probs.push_back("{\"severity\":" + json_string(p.severity) + ",\"path\":" + json_string(p.path) +
                        ",\"message\":" + json_string(p.message) + "}");
    }
    std::string rename_extra;
    if (!plan.rename_instances.empty()) {
        std::vector<std::string> inst_entries;
        for (const auto& [grel, insts] : plan.rename_instances) {
            std::vector<std::string> quoted;
            for (const auto& nm : insts) quoted.push_back(json_string(nm));
            inst_entries.push_back(json_string(grel) + ":[" + joined_csv(quoted) + "]");
        }
        rename_extra += ",\"instances\":{" + joined_csv(inst_entries) + "}";
    }
    if (!plan.rename_prefix.empty()) { rename_extra += ",\"prefix\":" + json_string(plan.rename_prefix); }
    return "{\"fw_spec_apply\":1,\"level\":" + json_string(plan.level) + ",\"edits\":[" + joined_csv(edits) +
           "],\"creates\":[" + joined_csv(creates) + "],\"renames\":{\"ports\":" + pairs_json(plan.port_renames) +
           ",\"fields\":" + pairs_json(plan.field_renames) + rename_extra + "},\"todo\":" + todos_json(plan.todo) +
           ",\"added\":[" + joined_csv(added) + "],\"unmodified_notes\":[" + joined_csv(notes) + "],\"problems\":[" +
           joined_csv(probs) + "]}";
}

int spec_apply(const std::string& target, bool json, bool stdin_files, bool edits_only,
               const std::vector<RenamePair>& cli_renames, const std::string& root) {
    const std::string resolved_root = root.empty() ? project_root_from(fs::current_path()) : project_root_from(root);
    const std::string text(std::istreambuf_iterator<char>(std::cin), std::istreambuf_iterator<char>{});
    BlockRequest block;
    StructRequest structure;
    bool is_block = false;
    SpecResult out;
    EditPlan plan;
    std::map<std::string, std::string> unsaved;
    std::vector<RenamePair> renames = cli_renames;
    bool ok = false;

    auto emit = [&](int rc) -> int {
        if (json || edits_only) {
            std::printf("%s\n", apply_plan_json(plan).c_str());
        } else if (rc == 0) {
            if (plan.edits.empty() && plan.creates.empty()) {
                std::printf("fw spec apply: no changes (%s)\n", target.c_str());
            } else {
                std::printf("fw spec apply: applied %zu edit(s), %zu created (%s)\n", plan.edits.size(),
                            plan.creates.size(), plan.level.c_str());
            }
            for (const auto& t : plan.todo)
                std::fprintf(stderr, "fw spec apply: todo: %s:%d: %s\n", t.file.c_str(), t.line, t.message.c_str());
            for (const auto& n : plan.unmodified_notes) std::fprintf(stderr, "fw spec apply: note: %s\n", n.c_str());
        } else {
            for (const auto& p : plan.problems)
                std::fprintf(stderr, "fw spec apply: %s: %s\n", p.path.empty() ? "/" : p.path.c_str(),
                             p.message.c_str());
        }
        return rc;
    };

    if (stdin_files) {
        YAML::Node env;
        try {
            env = YAML::Load(text);
        } catch (const YAML::Exception& e) {
            plan.level = "refused";
            plan.problems.push_back({"error", "", fmt("--stdin-files: not JSON: %s", e.what())});
            return emit(1);
        }
        std::string why;
        if (!env.IsMap() || !env["spec"]) {
            plan.level = "refused";
            plan.problems.push_back(
                {"error", "", "--stdin-files reads {\"spec\": {...}, \"files\": {...}, \"renames\": [...]}"});
            return emit(1);
        }
        if (env["files"] && !read_files_map(env["files"], resolved_root, unsaved, why)) {
            plan.level = "refused";
            plan.problems.push_back({"error", "", "--stdin-files: " + why});
            return emit(1);
        }
        if (env["renames"] && env["renames"].IsSequence()) {
            for (const auto& rn : env["renames"]) {
                if (!rn.IsMap() || !rn["from"] || !rn["to"]) {
                    plan.level = "refused";
                    plan.problems.push_back(
                        {"error", "", "--stdin-files: each rename must be {\"from\": ..., \"to\": ...}"});
                    return emit(1);
                }
                renames.push_back({rn["from"].as<std::string>(), rn["to"].as<std::string>()});
            }
        }
        block.unsaved_files = structure.unsaved_files = unsaved;
        ok = parse_spec_node(env["spec"], block, structure, is_block, out);
    } else {
        YAML::Node doc;
        try {
            doc = YAML::Load(text);
        } catch (const YAML::Exception& e) {
            plan.level = "refused";
            plan.problems.push_back({"error", "", fmt("not valid YAML/JSON: %s", e.what())});
            return emit(1);
        }
        ok = parse_spec_node(doc, block, structure, is_block, out);
    }

    if (!ok) {
        plan.level = "refused";
        plan.problems.push_back({"error", out.path, out.problem});
        return emit(1);
    }

    Shown old_shown;
    std::string rel_file, file_text, why;
    if (!load_edit_target(resolved_root, target, unsaved, old_shown, rel_file, file_text, why)) {
        plan.level = "refused";
        plan.problems.push_back({"error", "/file", why});
        return emit(1);
    }

    block.root = structure.root = root;
    block.edit_mode = structure.edit_mode = true;
    block.edit_file = structure.edit_file = rel_file;
    const int check_rc = is_block ? scaffold_block(block, false, out) : scaffold_struct_request(structure, false, out);
    if (check_rc != 0) {
        plan.level = "refused";
        plan.problems.push_back({"error", out.path, out.problem});
        return emit(1);
    }

    const std::string pkg = package_name(resolved_root);
    const SpecView new_view = is_block ? block_view(block, out) : struct_view(structure, out, pkg);
    plan = plan_spec_apply(resolved_root, old_shown, file_text, new_view, renames, unsaved);

    bool has_error = plan.level == "refused";
    for (const auto& p : plan.problems)
        if (p.severity == "error") has_error = true;
    if (has_error) return emit(1);

    // CLI direct mode does not modify *.graph.layout.json (editor updates them via --edits); explain to the user.
    if (!edits_only && !plan.port_renames.empty()) {
        plan.unmodified_notes.push_back(
            "*.graph.layout.json files are not updated by the CLI; edge routes will re-layout automatically and exposed group pins must be re-selected in the editor.");
    }

    // Direct CLI write mode (when --edits is NOT given): validate every path strictly under root and write atomically.
    if (!edits_only && (!plan.edits.empty() || !plan.creates.empty())) {
        std::map<std::string, std::vector<TextEdit>> by_file;
        for (const auto& ed : plan.edits) {
            if (!is_under_root(resolved_root, ed.file)) {
                plan.level = "refused";
                plan.problems.push_back(
                    {"error", "/file", fmt("refused to edit path outside project root: %s", ed.file.c_str())});
                return emit(1);
            }
            by_file[ed.file].push_back(ed);
        }
        for (const auto& cr : plan.creates) {
            if (!is_under_root(resolved_root, cr.file)) {
                plan.level = "refused";
                plan.problems.push_back(
                    {"error", "/file", fmt("refused to create path outside project root: %s", cr.file.c_str())});
                return emit(1);
            }
        }
        for (const auto& [rel, file_edits] : by_file) {
            std::string orig, updated, err;
            if (const auto it = unsaved.find(rel); it != unsaved.end()) orig = it->second;
            else if (!read_text(fs::path(resolved_root) / rel, orig)) {
                plan.problems.push_back({"error", "/file", fmt("cannot read %s", rel.c_str())});
                return emit(1);
            }
            if (!apply_edits_to_text(orig, file_edits, updated, err) ||
                !write_file_atomic(fs::path(resolved_root) / rel, updated, err)) {
                plan.problems.push_back({"error", "/file", err});
                return emit(1);
            }
        }
        for (const auto& cr : plan.creates) {
            std::string err;
            if (!write_file_atomic(fs::path(resolved_root) / cr.file, cr.text, err)) {
                plan.problems.push_back({"error", "/file", err});
                return emit(1);
            }
        }
    }
    return emit(0);
}
}  // namespace fw_cli
