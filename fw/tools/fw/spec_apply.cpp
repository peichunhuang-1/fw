// fw spec apply (block editor plan 2b.1–2b.4): BE7 edit classification, Oracle 4 no-op guarantee, and partial rewrites.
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
        case YAML::NodeType::Undefined:
            return true;
        case YAML::NodeType::Scalar: {
            if (a.Scalar() == b.Scalar()) return true;
            // Compare unquoted JSON numbers numerically (e.g. 0 vs 0.0, 1 vs 1.0)
            if (a.Tag() != "!" && b.Tag() != "!" && json_number(a.Scalar()) && json_number(b.Scalar())) {
                try {
                    return std::stod(a.Scalar()) == std::stod(b.Scalar());
                } catch (...) {
                }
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

// Normalize a spec_json() document for Oracle 4 semantic equality: ignore file & hints, and normalize unordered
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

// ---- Line/UTF-8-byte-column index (D5: 1-based line, 1-based UTF-8 byte column) ----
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
    while (i < clause_text.size() && (std::isalnum(uc(clause_text[i])) || clause_text[i] == '_' || clause_text[i] == ':')) ++i;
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

bool type_same(const ViewType& a, const ViewType& b) {
    return a.id == b.id && a.cpp == b.cpp;
}

bool port_same(const ViewPort& a, const ViewPort& b) {
    return a.name == b.name && type_same(a.type, b.type) && a.role == b.role && a.device == b.device &&
           duration_same(a.watchdog, b.watchdog) && a.queue_depth == b.queue_depth && a.queue_policy == b.queue_policy &&
           duration_same(a.max_wait, b.max_wait) && a.init == b.init && a.stream == b.stream &&
           a.nonblocking == b.nonblocking && a.optional == b.optional && a.coalesce == b.coalesce &&
           a.guaranteed == b.guaranteed;
}

bool call_same(const ViewCall& a, const ViewCall& b) {
    return a.name == b.name && type_same(a.srv, b.srv) && a.max_inflight == b.max_inflight &&
           duration_same(a.timeout, b.timeout);
}

bool use_same(const ViewUse& a, const ViewUse& b) {
    return a.port == b.port && a.optional == b.optional;
}

bool handler_same(const ViewHandler& a, const ViewHandler& b) {
    if (a.kind != b.kind || a.method != b.method || a.triggers != b.triggers || a.emits != b.emits ||
        a.catchup != b.catchup || a.call != b.call || a.serve != b.serve ||
        !duration_same(a.period, b.period) || !duration_same(a.timeout, b.timeout) ||
        !duration_same(a.max_wait, b.max_wait) || a.uses.size() != b.uses.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.uses.size(); ++i)
        if (!use_same(a.uses[i], b.uses[i])) return false;
    return true;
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

std::string spell_type(const ViewType& t, ScaffoldTypes& types) {
    return types.spelled(t.id, t.cpp);
}

std::string spell_srv(const ViewType& t, ScaffoldTypes& types) {
    return types.srv_spelled(t.id, t.cpp);
}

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
        if (h.kind == "data" && !h.triggers.empty())
            return "ON(\"" + h.triggers[0] + "\", " + fn + ")";
        if (h.kind == "serve") {
            const ViewCall* c = find_call(v.serves, h.serve);
            const std::string tup = !preserved_first_arg.empty() ? preserved_first_arg : (c ? format_call_tuple(*c, types) : "");
            return "SERVES(" + tup + ", " + fn + ")";
        }
        return handler_clause_word(h.kind) + "(" + fn + ")";
    }
    if (h.kind == "data" || h.kind == "emergency") {
        const ViewPort* p = h.triggers.empty() ? nullptr : find_port(v.inputs, h.triggers[0]);
        const std::string tup = !preserved_first_arg.empty() ? preserved_first_arg
                                                             : (p ? ("(\"" + p->name + "\", " + spell_type(p->type, types) + ", trigger" + format_port_options(*p) + ")") : "");
        return std::string(h.kind == "emergency" ? "ON_EMERGENCY(" : "ON(") + tup + ", " + fn + format_handler_options(h) + ")";
    }
    if (h.kind == "sync") {
        std::string tup = preserved_first_arg;
        if (tup.empty()) {
            std::vector<std::string> group;
            for (const auto& tn : h.triggers) {
                if (const ViewPort* p = find_port(v.inputs, tn))
                    group.push_back("(\"" + p->name + "\", " + spell_type(p->type, types) + format_port_options(*p) + ")");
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
    if (h.kind == "safe_stop") {
        return "SAFE_STOP(" + fn + format_handler_options(h) + ")";
    }
    if (h.kind == "reply" || h.kind == "serve") {
        const bool reply = h.kind == "reply";
        const ViewCall* c = find_call(reply ? v.calls : v.serves, reply ? h.call : h.serve);
        const std::string tup = !preserved_first_arg.empty() ? preserved_first_arg : (c ? format_call_tuple(*c, types) : "");
        return std::string(reply ? "CALLS(" : "SERVES(") + tup + ", " + fn + format_handler_options(h) + ")";
    }
    return handler_clause_word(h.kind) + "(" + fn + format_handler_options(h) + ")";
}

// ---- Handler parameter slot model (for BE7 signature matching & preservation) ----
struct ParamSlot {
    std::string key;         // semantic identity (e.g. "trigger:imu", "use:params", "emit:out")
    std::string type_sig;    // canonical type/optionality/access signature to detect changes
    std::string formatted;   // freshly formatted C++ parameter (used for new or changed slots)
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
        slots.push_back({"res:" + x.name, "res:" + x.type.id + ":" + t + ":" + x.role + ":" + (x.nonblocking ? "nb" : "b"),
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
                slots.push_back({"trigger:" + p->name, "trigger:" + p->type.id + ":" + t, "const " + t + "& " + p->name});
            }
        } else if (h.kind == "serve") {
            if (const ViewCall* c = find_call(v.serves, h.serve)) {
                const std::string srv = spell_srv(c->srv, types);
                slots.push_back({"serve_req:" + c->name, "serve_req:" + c->srv.id + ":" + srv, "const " + srv + "::Request& request"});
                slots.push_back({"serve_resp:" + c->name, "serve_resp:" + c->srv.id + ":" + srv, "fw::Responder<" + srv + "> responder"});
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
                slots.push_back({"trigger:" + p->name, "trigger:" + p->type.id + ":" + t, "const " + t + "& " + p->name});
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
            slots.push_back({"reply:" + c->name, "reply:" + c->srv.id + ":" + srv, "const fw::Reply<" + srv + ">& reply"});
        }
    } else if (h.kind == "serve") {
        if (const ViewCall* c = find_call(v.serves, h.serve)) {
            const std::string srv = spell_srv(c->srv, types);
            slots.push_back({"serve_req:" + c->name, "serve_req:" + c->srv.id + ":" + srv, "const " + srv + "::Request& request"});
            slots.push_back({"serve_resp:" + c->name, "serve_resp:" + c->srv.id + ":" + srv, "fw::Responder<" + srv + "> responder"});
        }
    }

    for (const auto& u : h.uses) {
        if (find_call(v.calls, u.port)) continue;
        if (const ViewPort* r = find_port(v.resources, u.port)) {
            const std::string t = spell_type(r->type, types);
            slots.push_back({"use:" + r->name, "res:" + r->type.id + ":" + t + ":" + r->role + ":" + (r->nonblocking ? "nb" : "b"),
                             format_resource_param(*r, types)});
        } else if (const ViewPort* in = find_port(v.inputs, u.port)) {
            const std::string t = spell_type(in->type, types);
            if (in->role == "inout") {
                slots.push_back({"use:" + in->name, "inout:" + in->type.id + ":" + t, "fw::InOut<" + t + ">& " + in->name});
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
            slots.push_back({"emit:" + o->name, "out:" + o->type.id + ":" + t + ":" + (plain_emits ? "plain" : "opt"), param});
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

// ---- C++ Class / Function declaration scanner (BE7: exact unique match & arity verification) ----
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

std::vector<std::string> split_cpp_params(const std::string& raw, const std::string& blanked,
                                          std::size_t open, std::size_t close) {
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
std::vector<MethodDecl> scan_methods_in_range(const std::string& raw, const std::string& blanked,
                                              const PosIndex& idx, std::size_t range_start, std::size_t range_end,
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
                                if (ch == '{') { ++depth; ++q; continue; }
                                if (ch == '}') { if (depth > 0) --depth; ++q; continue; }
                                if (depth == 0 && (std::isalpha(uc(ch)) || ch == '_')) {
                                    std::size_t wend = q;
                                    while (wend < close && is_word_char(blanked[wend])) ++wend;
                                    const std::string label = blanked.substr(q, wend - q);
                                    std::size_t col = wend;
                                    while (col < close && std::isspace(uc(blanked[col]))) ++col;
                                    if (col < close && blanked[col] == ':' && (col + 1 >= close || blanked[col + 1] != ':')) {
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
std::string build_preserved_params(const std::vector<ParamSlot>& old_slots,
                                   const std::vector<ParamSlot>& new_slots,
                                   const std::vector<std::string>& orig_params) {
    std::map<std::string, std::size_t> old_by_key;
    for (std::size_t i = 0; i < old_slots.size(); ++i) old_by_key[old_slots[i].key] = i;
    std::vector<std::string> out;
    out.reserve(new_slots.size());
    for (const auto& ns : new_slots) {
        const auto it = old_by_key.find(ns.key);
        if (it != old_by_key.end() && old_slots[it->second].type_sig == ns.type_sig && it->second < orig_params.size()) {
            out.push_back(orig_params[it->second]);
        } else {
            out.push_back(ns.formatted);
        }
    }
    return joined_sep(out, ", ");
}

// Compute removal byte range for a top-level clause inside FW_REGISTER_...(...) (includes leading ',' and indent).
RawEdit remove_clause_edit(const std::string& /*raw*/, const std::string& blanked, std::size_t prev_end, const SourceSpan& span) {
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

// ---- Core Block Partial Rewrite Engine (BE7 Level 1 & Level 2) ----
void plan_block_edits(const std::string& root, const Shown& old_shown, const std::string& raw,
                      const SpecView& new_view, const std::map<std::string, std::string>& unsaved,
                      EditPlan& plan) {
    const SpecView& old_v = old_shown.view;
    const std::string blanked = blank_comments(raw);
    const PosIndex idx(raw);

    // 1) Collect types for formatting new/modified ports, calls, serves, and missing #includes / build files
    ScaffoldTypes types;
    std::vector<std::string> unread;
    for (const auto& t : collect_types(root, unread, unsaved)) {
        if (t.source == "package" && !t.header.empty() && !t.cpp.empty()) types.own[t.id] = {t.cpp, t.header};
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

    const std::size_t name_end = old_shown.spans.count("/name") ? old_shown.spans.at("/name").end : old_shown.reg_span.start;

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
    const bool has_inline_handler_clauses =
        std::any_of(old_shown.clauses.begin(), old_shown.clauses.end(), [](const ClauseSpan& cs) {
            return cs.word == "ON" || cs.word == "ON_SYNC" || cs.word == "ON_EMERGENCY" || cs.word == "ON_PERIOD";
        }) ||
        (new_view.kind == "algorithm" && new_view.form == "class" &&
         std::any_of(new_view.handlers.begin(), new_view.handlers.end(), [](const ViewHandler& h) {
             return h.kind == "data" || h.kind == "sync" || h.kind == "emergency" || h.kind == "period";
         }));
    const bool inline_triggers = (new_view.kind == "algorithm" && new_view.form == "class" && has_inline_handler_clauses);
    const bool is_call_operator = (new_view.kind == "algorithm" && new_view.form == "class" && !has_inline_handler_clauses);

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

        // Check if surviving ports preserve their original relative order
        std::vector<std::string> surviving_old, surviving_new;
        std::set<std::string> new_names, old_names;
        for (const auto& p : new_list) new_names.insert(p.name);
        for (const auto& n : old_order) old_names.insert(n);
        for (const auto& n : old_order)
            if (new_names.count(n)) surviving_old.push_back(n);
        for (const auto& p : new_list)
            if (old_names.count(p.name)) surviving_new.push_back(p.name);

        // If pure in-order modifications / additions at end / deletions without reordering, emit tuple-level edits!
        bool can_tuple_patch = (surviving_old == surviving_new) && !cs.args.empty();
        // Also verify all new ports are either replacing existing or appended at the end
        if (can_tuple_patch) {
            bool seen_new = false;
            for (const auto& p : new_list) {
                if (!old_names.count(p.name)) seen_new = true;
                else if (seen_new) {
                    can_tuple_patch = false;
                    break;
                }
            }
        }
        if (can_tuple_patch && !surviving_old.empty()) {
            // Patch modified tuples, delete removed tuples (zero overlap for any deleted subset), append new tuples
            std::size_t last_surviving_end = 0;
            bool seen_surviving = false;
            for (std::size_t i = 0; i < cs.args.size(); ++i) {
                std::string pname;
                extract_first_quoted(raw.substr(cs.args[i].start, cs.args[i].end - cs.args[i].start), pname);
                const ViewPort* np = find_port(new_list, pname);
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
                    if (!op || !port_same(*op, *np)) {
                        raw_edits.push_back({cs.args[i].start, cs.args[i].end, fmt_tuple(*np)});
                    }
                }
            }
            std::vector<std::string> added;
            for (const auto& p : new_list)
                if (!old_names.count(p.name)) added.push_back(fmt_tuple(p));
            if (!added.empty()) {
                raw_edits.push_back({last_surviving_end, last_surviving_end, ", " + joined_sep(added, ", ")});
            }
            return;
        }

        // Reordered or all-replaced: rewrite inner tuple list while preserving verbatim bytes of unchanged tuples!
        std::vector<std::string> tups;
        for (const auto& np : new_list) {
            const auto it = old_map.find(np.name);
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
                           (!new_view.srv.id.empty() || !new_view.srv.cpp.empty()) ? ("SERVICE(" + spell_srv(new_view.srv, types) + ")") : "");
    }
    if (new_view.kind == "ros_service_in") {
        edit_scalar_clause("ON_ERROR", old_v.on_error == new_view.on_error,
                           new_view.on_error.empty() ? "" : ("ON_ERROR(&" + new_view.on_error + ")"));
    }
    if (!inline_triggers && new_view.kind != "driver") {
        const bool same = duration_same(old_v.period, new_view.period) && old_v.period_catchup == new_view.period_catchup;
        const std::string txt = new_view.period.empty()
                                    ? ""
                                    : ("PERIOD(" + new_view.period + (new_view.period_catchup ? ", catchup" : "") + ")");
        edit_scalar_clause("PERIOD", same, txt);
    }
    edit_scalar_clause("OPTIONS", options_same(old_v.options, new_view.options), format_options_clause(new_view.options));

    // WATCHDOG clauses (one per input with watchdog)
    {
        std::map<std::string, std::string> old_wd, new_wd;
        for (const auto& i : old_v.inputs)
            if (!i.watchdog.empty()) old_wd[i.name] = i.watchdog;
        for (const auto& i : new_view.inputs)
            if (!i.watchdog.empty()) new_wd[i.name] = i.watchdog;
        for (std::size_t ci = 0; ci < old_shown.clauses.size(); ++ci) {
            if (old_shown.clauses[ci].word != "WATCHDOG") continue;
            std::string pname;
            extract_first_quoted(raw.substr(old_shown.clauses[ci].span.start, old_shown.clauses[ci].span.end - old_shown.clauses[ci].span.start), pname);
            if (!new_wd.count(pname)) {
                raw_edits.push_back(remove_clause_edit(raw, blanked, prev_end_of_clause(ci), old_shown.clauses[ci].span));
            } else if (!duration_same(old_wd[pname], new_wd[pname])) {
                raw_edits.push_back({old_shown.clauses[ci].span.start, old_shown.clauses[ci].span.end,
                                     "WATCHDOG(\"" + pname + "\", " + new_wd[pname] + ")"});
            }
        }
        for (const auto& [pname, wd] : new_wd) {
            if (!old_wd.count(pname)) schedule_insert_clause("WATCHDOG", "WATCHDOG(\"" + pname + "\", " + wd + ")");
        }
    }

    // 4) Handler clauses (ON, ON_SYNC, SYNC_TIMEOUT, ON_PERIOD, ON_EOS, ON_CONFIGURE, ..., CALLS, SERVES)
    auto is_handler_clause_word = [](const std::string& w) {
        return w == "ON" || w == "ON_SYNC" || w == "SYNC_TIMEOUT" || w == "ON_PERIOD" || w == "ON_EMERGENCY" ||
               w == "SAFE_STOP" || w == "CALLS" || w == "SERVES" || w == "ON_EOS" || w == "ON_CONFIGURE" ||
               w == "ON_ACTIVATE" || w == "ON_DEACTIVATE" || w == "ON_CLEANUP" || w == "ON_TICK" ||
               w == "ON_START" || w == "ON_RUNNING" || w == "ON_HALTED" || w == "ON_FILE_CHANGED";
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

    auto embedded_tuple_unchanged = [&](const ViewHandler& oh, const ViewHandler& nh) -> bool {
        if ((nh.kind == "data" || nh.kind == "emergency") && new_view.kind != "fs_plugin") {
            if (oh.triggers != nh.triggers || nh.triggers.empty()) return false;
            const ViewPort* op = find_port(old_v.inputs, oh.triggers[0]);
            const ViewPort* np = find_port(new_view.inputs, nh.triggers[0]);
            return op && np && port_same(*op, *np);
        }
        if (nh.kind == "sync") {
            if (oh.triggers != nh.triggers) return false;
            for (const auto& tn : nh.triggers) {
                const ViewPort* op = find_port(old_v.inputs, tn);
                const ViewPort* np = find_port(new_view.inputs, tn);
                if (!op || !np || !port_same(*op, *np)) return false;
            }
            return true;
        }
        if (nh.kind == "period") return duration_same(oh.period, nh.period);
        if (nh.kind == "sync_timeout") return duration_same(oh.timeout, nh.timeout);
        if (nh.kind == "reply") {
            const ViewCall* oc = find_call(old_v.calls, oh.call);
            const ViewCall* nc = find_call(new_view.calls, nh.call);
            return oc && nc && call_same(*oc, *nc);
        }
        if (nh.kind == "serve") {
            const ViewCall* oc = find_call(old_v.serves, oh.serve);
            const ViewCall* nc = find_call(new_view.serves, nh.serve);
            return oc && nc && call_same(*oc, *nc);
        }
        return true;
    };

    for (std::size_t ci = 0; ci < old_shown.clauses.size(); ++ci) {
        const ClauseSpan& cs = old_shown.clauses[ci];
        if (!is_handler_clause_word(cs.word)) continue;
        const ViewHandler* oh = find_matching_old_handler(cs);
        if (!oh) continue;
        // Match against new_view.handlers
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
        const bool tup_same = embedded_tuple_unchanged(*oh, nh);
        if (handler_same(*oh, nh) && tup_same) continue;  // Byte-identical!
        std::string preserved_first;
        if (tup_same && !cs.args.empty() &&
            (nh.kind == "data" || nh.kind == "emergency" || nh.kind == "sync" || nh.kind == "period" ||
             nh.kind == "sync_timeout" || nh.kind == "reply" || nh.kind == "serve")) {
            preserved_first = raw.substr(cs.args[0].start, cs.args[0].end - cs.args[0].start);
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

    // 5) Method signatures & new handler stubs (BE7 Level 1 & Level 2; NEVER delete method bodies!)
    if (old_v.form == "function") {
        const auto old_slots = function_or_operator_slots(old_v, types);
        const auto new_slots = function_or_operator_slots(new_view, types);
        if (!slots_equal(old_slots, new_slots)) {
            const auto fns = scan_methods_in_range(raw, blanked, idx, 0, old_shown.reg_span.start, true);
            std::vector<MethodDecl> matches;
            for (const auto& m : fns)
                if (m.name == old_v.name) matches.push_back(m);
            const std::string ret = new_view.kind == "bt_action" ? "fw::BtStatus"
                                  : new_view.kind == "bt_condition" ? "bool" : "void";
            const std::string expected_sig = format_signature(ret, old_v.name, new_slots);
            if (matches.size() == 1 && matches[0].raw_params.size() == old_slots.size()) {
                raw_edits.push_back({matches[0].param_open + 1, matches[0].param_close,
                                     build_preserved_params(old_slots, new_slots, matches[0].raw_params)});
            } else {
                plan.level = "listed";
                plan.todo.push_back({old_shown.file, matches.empty() ? old_shown.line : matches[0].line,
                                     fmt("cannot auto-update function '%s' (%s); expected signature: %s",
                                         old_v.name.c_str(),
                                         matches.empty() ? "declaration not found"
                                                         : matches.size() > 1 ? "overloaded" : "parameter count mismatch",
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
                plan.todo.push_back({old_shown.file, matches.empty() ? old_shown.line : matches[0].line,
                                     fmt("cannot auto-update '%s::%s' (%s); expected signature: %s",
                                         old_v.name.c_str(), mname.c_str(),
                                         !cls.found ? "class body not found"
                                         : matches.empty() ? "method not found"
                                         : matches.size() > 1 ? "overloaded" : "parameter count mismatch",
                                         expected_sig.c_str())});
            }
        };

        if (is_call_operator) {
            update_class_method("operator()", "void", function_or_operator_slots(old_v, types),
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
                const auto old_slots = handler_param_slots(old_v, *oh, types);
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
                        plan.todo.push_back({old_shown.file, old_shown.line,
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
        // Removed handlers: NEVER delete method bodies; list in todo (Level 2)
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

    // Merge / sort raw_edits for the target file and convert to 1-based UTF-8 byte TextEdits (D5)
    std::sort(raw_edits.begin(), raw_edits.end(), [](const RawEdit& a, const RawEdit& b) {
        return a.start != b.start ? a.start < b.start : a.end < b.end;
    });
    for (const auto& re : raw_edits) {
        plan.edits.push_back({old_shown.file, idx.pos(re.start), idx.pos(re.end), re.text});
    }

    // 7) Build file updates (CMakeLists.txt & package.xml) as surgical TextEdits
    if (!types.ros_packages.empty() || types.ros) {
        std::vector<BuildFileChange> build_changes;
        const BuildNeeds needs = plan_build_needs(root, types, unsaved, build_changes);
        for (const auto& ch : build_changes) {
            plan.edits.push_back(diff_to_edit(ch.rel, ch.before, ch.after));
        }
        for (const auto& l : needs.left) {
            plan.unmodified_notes.push_back(l);
        }
    }
}

bool apply_edits_to_text(const std::string& orig, const std::vector<TextEdit>& edits, std::string& out, std::string& why) {
    // Build 1-based line start byte offsets (UTF-8 byte columns, D5)
    std::vector<std::size_t> lines = {0};
    for (std::size_t i = 0; i < orig.size(); ++i)
        if (orig[i] == '\n') lines.push_back(i + 1);
    auto to_off = [&](TextPos p, std::size_t& off) -> bool {
        if (p.line < 1 || static_cast<std::size_t>(p.line) > lines.size() || p.col < 1) return false;
        const std::size_t base = lines[static_cast<std::size_t>(p.line) - 1];
        const std::size_t limit = static_cast<std::size_t>(p.line) < lines.size() ? lines[static_cast<std::size_t>(p.line)] : orig.size();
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
    std::sort(spans.begin(), spans.end(), [](const SpanEdit& a, const SpanEdit& b) {
        return a.s != b.s ? a.s < b.s : a.e < b.e;
    });
    for (std::size_t i = 1; i < spans.size(); ++i) {
        if (spans[i].s < spans[i - 1].e) {
            why = "overlapping edits generated";
            return false;
        }
    }
    out = orig;
    for (auto it = spans.rbegin(); it != spans.rend(); ++it) {
        out.replace(it->s, it->e - it->s, it->text);
    }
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

bool load_edit_target(const std::string& root, const std::string& target, const std::map<std::string, std::string>& unsaved,
                      Shown& out, std::string& rel_file, std::string& file_text, std::string& why) {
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
        items.erase(std::remove_if(items.begin(), items.end(), [&](const Shown& s) { return s.name != want_name; }), items.end());
    }
    if (items.empty()) {
        why = want_name.empty() ? fmt("no registration found in %s", rel_file.c_str())
                                : fmt("no registration named '%s' in %s", want_name.c_str(), rel_file.c_str());
        return false;
    }
    if (items.size() > 1) {
        std::vector<std::string> names;
        for (const auto& s : items) names.push_back(s.name);
        why = fmt("%s has multiple registrations (%s): specify %s#<name>", rel_file.c_str(), joined_csv(names).c_str(), rel_file.c_str());
        return false;
    }
    if (!items[0].readable) {
        why = fmt("cannot edit %s#%s: %s", rel_file.c_str(), items[0].name.c_str(), items[0].why.c_str());
        return false;
    }
    out = std::move(items[0]);
    return true;
}

void classify_edit(const Shown& old_shown, const SpecView& new_view, const std::vector<RenamePair>& renames,
                   EditPlan& plan, bool& is_noop) {
    is_noop = false;
    const SpecView& old_v = old_shown.view;

    // BE7 Level 3: Refused edits (never touch files)
    if (old_v.kind != new_view.kind) {
        plan.level = "refused";
        plan.problems.push_back({"error", "/kind",
                                 fmt("changing kind from '%s' to '%s' is refused (BE7): create a new file instead",
                                     old_v.kind.c_str(), new_view.kind.c_str())});
    }
    if (old_v.name != new_view.name) {
        plan.level = "refused";
        plan.problems.push_back({"error", "/name",
                                 fmt("renaming '%s' to '%s' is refused (BE7): renaming a block or type touches many C++ files; rename manually",
                                     old_v.name.c_str(), new_view.name.c_str())});
    }
    if ((old_v.kind == "type" || old_v.kind == "enum") && !old_v.id.empty() && !new_view.id.empty() && old_v.id != new_view.id) {
        plan.level = "refused";
        plan.problems.push_back({"error", "/id",
                                 fmt("changing type ID from '%s' to '%s' is refused (BE7): rename manually across C++ and graphs",
                                     old_v.id.c_str(), new_view.id.c_str())});
    }
    if (is_block_kind(old_v.kind) && !old_v.form.empty() && !new_view.form.empty() && old_v.form != new_view.form) {
        plan.level = "refused";
        plan.problems.push_back({"error", "/form",
                                 fmt("switching form from '%s' to '%s' is refused (BE7): convert between function and class manually",
                                     old_v.form.c_str(), new_view.form.c_str())});
    }
    if (plan.level == "refused") return;

    // Oracle 4: semantic no-op -> 0 edits, level "auto"
    if (renames.empty()) {
        const YAML::Node old_norm = normalize_spec_node(old_shown.spec);
        const YAML::Node new_norm = normalize_spec_node(spec_json(new_view));
        if (yaml_equal(old_norm, new_norm)) {
            plan.level = "auto";
            is_noop = true;
            return;
        }
    }

    // BE7 Level 2: Listed edits (method body kept; compiler flags remaining references)
    plan.level = "auto";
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
                                     fmt("removed port '%s': existing method bodies are kept; update body references", p.name.c_str())});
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
                                     fmt("removed port '%s': existing method bodies are kept; update body references", c.name.c_str())});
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
    classify_edit(old_shown, new_view, renames, plan, is_noop);
    if (plan.level == "refused" || is_noop) return plan;

    if (!renames.empty()) {
        plan.problems.push_back({"error", "", "cross-file port/field rename is implemented in 2b.4"});
        return plan;
    }

    if (is_block_kind(old_shown.view.kind)) {
        plan_block_edits(root, old_shown, file_text, new_view, unsaved, plan);
        return plan;
    }

    // Struct editing (params, hardware, type, enum, msg, service, file_validator) is implemented in 2b.3.
    plan.problems.push_back({"error", "", "struct partial rewrite is implemented in 2b.3"});
    return plan;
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
        edits.push_back("{\"file\":" + json_string(e.file) +
                        ",\"start\":{\"line\":" + std::to_string(e.start.line) + ",\"col\":" + std::to_string(e.start.col) +
                        "},\"end\":{\"line\":" + std::to_string(e.end.line) + ",\"col\":" + std::to_string(e.end.col) +
                        "},\"text\":" + json_string(e.text) + "}");
    }
    std::vector<std::string> creates;
    for (const auto& c : plan.creates) {
        creates.push_back("{\"file\":" + json_string(c.file) + ",\"text\":" + json_string(c.text) + "}");
    }
    auto pairs_json = [](const std::vector<RenamePair>& pairs) {
        std::vector<std::string> out;
        for (const auto& p : pairs) out.push_back("{\"from\":" + json_string(p.from) + ",\"to\":" + json_string(p.to) + "}");
        return "[" + joined_csv(out) + "]";
    };
    std::vector<std::string> notes;
    for (const auto& n : plan.unmodified_notes) notes.push_back(json_string(n));
    std::vector<std::string> probs;
    for (const auto& p : plan.problems) {
        probs.push_back("{\"severity\":" + json_string(p.severity) + ",\"path\":" + json_string(p.path) +
                        ",\"message\":" + json_string(p.message) + "}");
    }
    return "{\"fw_spec_apply\":1,\"level\":" + json_string(plan.level) +
           ",\"edits\":[" + joined_csv(edits) +
           "],\"creates\":[" + joined_csv(creates) +
           "],\"renames\":{\"ports\":" + pairs_json(plan.port_renames) + ",\"fields\":" + pairs_json(plan.field_renames) +
           "},\"todo\":" + todos_json(plan.todo) +
           ",\"unmodified_notes\":[" + joined_csv(notes) +
           "],\"problems\":[" + joined_csv(probs) + "]}";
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
                std::printf("fw spec apply: applied %zu edit(s), %zu created (%s)\n",
                            plan.edits.size(), plan.creates.size(), plan.level.c_str());
            }
            for (const auto& t : plan.todo)
                std::fprintf(stderr, "fw spec apply: todo: %s:%d: %s\n", t.file.c_str(), t.line, t.message.c_str());
        } else {
            for (const auto& p : plan.problems)
                std::fprintf(stderr, "fw spec apply: %s: %s\n", p.path.empty() ? "/" : p.path.c_str(), p.message.c_str());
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
            plan.problems.push_back({"error", "", "--stdin-files reads {\"spec\": {...}, \"files\": {...}, \"renames\": [...]}"});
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
                    plan.problems.push_back({"error", "", "--stdin-files: each rename must be {\"from\": ..., \"to\": ...}"});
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

    // Direct CLI write mode (when --edits is NOT given): validate every path strictly under root and write atomically.
    if (!edits_only && (!plan.edits.empty() || !plan.creates.empty())) {
        std::map<std::string, std::vector<TextEdit>> by_file;
        for (const auto& ed : plan.edits) {
            if (!is_under_root(resolved_root, ed.file)) {
                plan.level = "refused";
                plan.problems.push_back({"error", "/file", fmt("refused to edit path outside project root: %s", ed.file.c_str())});
                return emit(1);
            }
            by_file[ed.file].push_back(ed);
        }
        for (const auto& cr : plan.creates) {
            if (!is_under_root(resolved_root, cr.file)) {
                plan.level = "refused";
                plan.problems.push_back({"error", "/file", fmt("refused to create path outside project root: %s", cr.file.c_str())});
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
