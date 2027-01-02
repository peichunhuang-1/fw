// fw spec apply: a block's registration and class, rewritten where the changed spec differs
#include <algorithm>
#include <cctype>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "cpp_scan.hpp"
#include "spec_apply.hpp"

namespace fw_cli {
namespace {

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

// What a port's tuple says: not its device and watchdog, which clauses of their own say (SAFE_STOP, WATCHDOG)
bool port_same_ignoring_name(const ViewPort& a, const ViewPort& b) {
    return type_same(a.type, b.type) && a.role == b.role && a.queue_depth == b.queue_depth &&
           a.queue_policy == b.queue_policy && duration_same(a.max_wait, b.max_wait) && a.init == b.init &&
           a.stream == b.stream && a.nonblocking == b.nonblocking && a.optional == b.optional &&
           a.coalesce == b.coalesce && a.guaranteed == b.guaranteed;
}

bool port_same(const ViewPort& a, const ViewPort& b) { return a.name == b.name && port_same_ignoring_name(a, b); }

bool call_same_ignoring_name(const ViewCall& a, const ViewCall& b) {
    return type_same(a.srv, b.srv) && a.max_inflight == b.max_inflight && duration_same(a.timeout, b.timeout);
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
        a.sync_exact != b.sync_exact || !duration_same(a.sync_slop, b.sync_slop) || a.uses.size() != b.uses.size()) {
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
                    if (literal_at(blanked, k)) {
                        k = after_literal(blanked, k);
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
        if (blanked[i] == '"') {
            const std::size_t end = after_literal(blanked, i);
            if (end > i + 1 && end <= span.end && raw[end - 1] == '"') {
                const std::string val = raw.substr(i + 1, end - i - 2);
                const auto it = renamed_to.find(val);
                if (it != renamed_to.end()) { raw_edits.push_back({i + 1, end - 1, it->second}); }
            }
            i = end;
            continue;
        }
        if (literal_at(blanked, i)) {
            i = after_literal(blanked, i);
            continue;
        }
        ++i;
    }
}

bool options_same(const SpecOptions& a, const SpecOptions& b) {
    return a.threads == b.threads && a.reentrant == b.reentrant && a.restart_process == b.restart_process &&
           a.sync_exact == b.sync_exact && duration_same(a.sync_slop, b.sync_slop) &&
           duration_same(a.max_wait, b.max_wait);
}

// ---- Formatting helpers for block clauses and handler stubs (matches block_text.cpp) ----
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
    if (!u.empty()) s += ", USES(" + joined(u, ", ") + ")";
    if (!e.empty()) s += ", EMITS(" + joined(e, ", ") + ")";
    if (!h.max_wait.empty()) s += ", MAX_WAIT(" + h.max_wait + ")";
    if (h.sync_exact) s += ", SYNC_EXACT";
    if (!h.sync_slop.empty()) s += ", SYNC_SLOP(" + h.sync_slop + ")";
    return s;
}

std::string handler_clause_word(const std::string& kind) {
    static const std::map<std::string, std::string> words = {
        {"read", "ON_READ"},
        {"data", "ON"},
        {"sync", "ON_SYNC"},
        {"sync_timeout", "SYNC_TIMEOUT"},
        {"period", "ON_PERIOD"},
        {"emergency", "ON_EMERGENCY"},
        {"safe_stop", "SAFE_STOP"},
        {"reply", "CALLS"},
        {"serve", "SERVES"},
        {"eos", "ON_EOS"},
        {"configure", "ON_CONFIGURE"},
        {"activate", "ON_ACTIVATE"},
        {"deactivate", "ON_DEACTIVATE"},
        {"cleanup", "ON_CLEANUP"},
        {"tick", "ON_TICK"},
        {"start", "ON_START"},
        {"running", "ON_RUNNING"},
        {"halted", "ON_HALTED"},
        {"file_changed", "ON_FILE_CHANGED"},
    };
    const auto it = words.find(kind);
    return it == words.end() ? std::string() : it->second;
}

// The place of a clause in a registration, as fw scaffold orders them
int clause_rank(const std::string& word) {
    static const std::vector<std::string> order = {
        "PREFIX",       "ONE_INSTANCE", "SERVICE",       "PARAMS",     "INPUTS",          "PERIOD",
        "RESOURCES",    "OUTPUTS",      "ON_READ",       "ON",         "ON_SYNC",         "SYNC_TIMEOUT",
        "ON_PERIOD",    "ON_EMERGENCY", "WATCHDOG",      "SAFE_STOP",  "ON_TICK",         "ON_START",
        "ON_RUNNING",   "ON_HALTED",    "CALLS",         "SERVES",     "ON_FILE_CHANGED", "ON_EOS",
        "ON_CONFIGURE", "ON_ACTIVATE",  "ON_DEACTIVATE", "ON_CLEANUP", "ON_ERROR",        "",
        "OPTIONS"};  // "": any other word
    const auto place = [](const std::string& w) { return std::find(order.begin(), order.end(), w) - order.begin(); };
    const auto at = place(word);
    return static_cast<int>(at == static_cast<std::ptrdiff_t>(order.size()) ? place("") : at);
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
    return said.empty() ? "" : ("OPTIONS(" + joined(said, ", ") + ")");
}

std::string format_handler_clause(const SpecView& v, const ViewHandler& h, ScaffoldTypes& types,
                                  const std::string& preserved_first_arg = "") {
    const std::string fn = "&" + v.name + "::" + h.method;
    if (v.kind == "fs_plugin") {
        if (h.kind == "serve") {
            const ViewCall* c = find_call(v.serves, h.serve);
            const std::string tup = !preserved_first_arg.empty() ? preserved_first_arg
                                                                 : (c ? format_call_tuple(*c, types) : "");
            return "SERVES(" + tup + ", " + fn + ")";
        }
        if (h.kind != "data") return handler_clause_word(h.kind) + "(" + fn + ")";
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
            tup = "(" + joined(group, ", ") + ")";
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

constexpr const char* kLeafStatus = "fw::bt::Status";

std::string handler_return_type(const ViewHandler& h) {
    if (h.kind == "emergency") return "bool";
    if (h.kind == "tick" || h.kind == "start" || h.kind == "running") return kLeafStatus;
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
    } else if (h.kind == "read") {
        slots.push_back({"ctx", "ctx", "fw::ReadContext& ctx"});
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
    const bool plain_emits = h.kind == "tick";  // a leaf's tick always sends them; the others as they decide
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
    return ret + " " + name + "(" + joined(ps, ", ") + ")";
}

std::string format_handler_stub(const ViewHandler& h, const std::vector<ParamSlot>& slots) {
    const std::string ret = handler_return_type(h);
    const std::string sig = format_signature(ret, h.method, slots);
    std::string body = "    " + sig + " {\n        // TODO: " + h.kind + " handler\n";
    if (ret == "bool") body += "        return false;\n";
    else if (ret == kLeafStatus)
        body += "        return " + ret + (h.kind == "start" ? "::RUNNING" : "::SUCCESS") + ";\n";
    body += "    }\n";
    return body;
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
    return joined(out, ", ");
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

// Whether the inputs that start a handler are written in its clause (ON, ON_EMERGENCY, ON_SYNC) or in INPUTS
bool triggers_in_clauses(const Shown& shown, const SpecView& now) {
    if (now.kind == "device" || now.kind == "fs_plugin") return true;
    if (now.kind != "algorithm" || now.form != "class") return false;
    return std::any_of(shown.clauses.begin(), shown.clauses.end(),
                       [](const ClauseSpan& c) {
                           return c.word == "ON" || c.word == "ON_SYNC" || c.word == "ON_EMERGENCY" ||
                                  c.word == "ON_PERIOD";
                       }) ||
           std::any_of(now.handlers.begin(), now.handlers.end(), [](const ViewHandler& h) {
               return h.kind == "data" || h.kind == "sync" || h.kind == "emergency" || h.kind == "period";
           });
}
bool starts(const ViewPort& input) { return input.role == "trigger" || input.role == "sync"; }
// The handler whose clause declares an input; null: none, so it stands in INPUTS. SYNC_TIMEOUT declares nothing,
// though its handler has the sync group as its triggers
const ViewHandler* declared_by(const std::vector<ViewHandler>& handlers, const ViewPort& input) {
    for (const auto& h : handlers)
        if ((h.kind == "data" || h.kind == "emergency" || h.kind == "sync") &&
            std::find(h.triggers.begin(), h.triggers.end(), input.name) != h.triggers.end())
            return &h;
    return nullptr;
}
// A file's handlers for the ports that a changed spec still has, by their names now
std::vector<ViewHandler> kept_handlers(const SpecView& before, const SpecView& now,
                                       const std::map<std::string, std::string>& renamed_to) {
    // The only sync handler of the file pairs every sync input there is now; one of several, those it had that are
    // still sync
    const bool one_group = std::count_if(before.handlers.begin(), before.handlers.end(),
                                         [](const ViewHandler& h) { return h.kind == "sync"; }) < 2;
    const auto group_of = [&](const ViewHandler& h) {
        std::vector<std::string> group;
        for (const auto& i : now.inputs)
            if (i.role == "sync" &&
                (one_group || std::find(h.triggers.begin(), h.triggers.end(), i.name) != h.triggers.end()))
                group.push_back(i.name);
        return group;
    };
    const auto usable = [&](const std::string& port) {
        const ViewPort* in = find_port(now.inputs, port);
        return in ? !starts(*in) : find_port(now.resources, port) || find_call(now.calls, port);
    };
    std::vector<ViewHandler> out;
    for (ViewHandler h : before.handlers) {
        for (auto* name : {&h.call, &h.serve}) *name = map_rename(*name, renamed_to);
        for (auto* list : {&h.triggers, &h.emits})
            for (auto& port : *list) port = map_rename(port, renamed_to);
        if (h.kind == "sync" || h.kind == "sync_timeout") h.triggers = group_of(h);

        const ViewPort* first = h.triggers.empty() ? nullptr : find_port(now.inputs, h.triggers[0]);
        const bool data = h.kind == "data" || h.kind == "emergency",
                   synced = h.kind == "sync" || h.kind == "sync_timeout";
        if ((data && !(first && first->role == "trigger")) || (synced && !first) ||
            (h.kind == "reply" && !find_call(now.calls, h.call)) ||
            (h.kind == "serve" && !find_call(now.serves, h.serve)))
            continue;
        std::vector<ViewUse> uses;
        for (ViewUse u : h.uses) {
            u.port = map_rename(u.port, renamed_to);
            if (usable(u.port)) uses.push_back(std::move(u));
        }
        h.uses = std::move(uses);
        h.emits.erase(std::remove_if(h.emits.begin(), h.emits.end(),
                                     [&](const std::string& port) { return !find_port(now.outputs, port); }),
                      h.emits.end());
        out.push_back(std::move(h));
    }
    return out;
}

// What the file has and a spec that leaves handlers out would lose: fw's own take the place of those it leaves out, and
// a class with one start left has operator(), which no clause declares
class LeftOut {
public:
    LeftOut(const Shown& shown, const SpecView& now, const std::vector<RenamePair>& renames)
        : shown_(shown), before_(shown.view), now_(now) {
        for (const auto& rn : renames) {
            renamed_to_[rn.from] = rn.to;
            renamed_from_[rn.to] = rn.from;
        }
        kept_ = kept_handlers(before_, now_, renamed_to_);
    }

    // An input that the file declares in its handler's clause, and the spec has no handler for
    bool inputs(EditPlan& plan) const {
        if (!triggers_in_clauses(shown_, now_)) return false;
        // fw writes its own handlers for several starts: only one of them, an input or a sync group, can have none
        std::vector<std::string> lost;
        std::size_t at = 0;  // the first one in inputs
        for (std::size_t i = 0; i < now_.inputs.size(); ++i) {
            const ViewPort& input = now_.inputs[i];
            if (!starts(input) || declared_by(now_.handlers, input)) continue;
            const ViewPort* was = find_port(before_.inputs, map_rename(input.name, renamed_from_));
            if (was && starts(*was) && !declared_by(before_.handlers, *was)) continue;  // in INPUTS, where it stays
            if (lost.empty()) at = i;
            lost.push_back(input.name);
        }
        if (lost.empty()) return false;
        std::vector<ViewHandler> give = kept_;
        if (!declared_by(give, now_.inputs[at])) give.insert(give.begin(), operator_as_handler(now_));
        refuse(plan, "/inputs/" + std::to_string(at),
               fmt("'%s' would be lost: this file declares what starts a handler in that handler's clause, and the "
                   "spec has no handler for it. Give these in handlers: [%s]",
                   joined(lost, "', '").c_str(), as_json(give).c_str()));
        return true;
    }

    // A handler that the spec gives none for: fw's own calls another function; or the spec gives none at all, which
    // says nothing of those that fw does not write, or wires otherwise
    void handlers(EditPlan& plan) const {
        const auto given = [](const ViewHandler& h) { return !h.path.empty(); };
        const bool gives_some = std::any_of(now_.handlers.begin(), now_.handlers.end(), given);
        // An empty list does say that there is none, where fw writes none either
        const bool unsaid = !gives_some && (!now_.handlers_given || !now_.handlers.empty());
        const auto loses = [&](const ViewHandler& h) {
            const auto at = std::find_if(now_.handlers.begin(), now_.handlers.end(),
                                         [&](const ViewHandler& x) { return same_source(x, h); });
            if (at == now_.handlers.end()) return unsaid;
            return !given(*at) && (at->method != h.method || (unsaid && !wired_as(h, *at)));
        };
        std::vector<std::string> lost;
        for (const auto& h : kept_)
            if (loses(h)) lost.push_back(h.method);
        if (lost.empty()) return;
        refuse(
            plan, "/handlers",
            fmt("the spec leaves out '%s', which the file has: fw would write handlers of its own in their place, or "
                "none. To keep them, give these in handlers: [%s]",
                joined(lost, "', '").c_str(), as_json(kept_).c_str()));
    }

private:
    // These handlers of the file, as the spec has those that it gives, and the spec's others
    std::string as_json(std::vector<ViewHandler> file) const {
        for (const auto& h : now_.handlers) {
            if (h.path.empty()) continue;  // fw's own
            const auto at = std::find_if(file.begin(), file.end(),
                                         [&](const ViewHandler& f) { return same_source(f, h); });
            if (at == file.end()) file.push_back(h);
            else *at = h;
        }
        std::vector<std::string> items;
        for (const auto& h : file) items.push_back(handler_json(h));
        return joined(items, ",");
    }

    // Whether fw's own handler takes and sends what the file's does, of the ports that the file has
    bool wired_as(const ViewHandler& file, const ViewHandler& own) const {
        const auto had = [&](const std::string& port) {
            const std::string was = map_rename(port, renamed_from_);
            return find_port(before_.inputs, was) || find_port(before_.outputs, was) ||
                   find_port(before_.resources, was) || find_call(before_.calls, was);
        };
        const auto wires = [&](const ViewHandler& h) {
            std::set<std::string> out;
            for (const auto& u : h.uses)
                if (had(u.port)) out.insert((u.optional ? "may use " : "uses ") + u.port);
            for (const auto& port : h.emits)
                if (had(port) && h.kind != "safe_stop")
                    out.insert("emits " + port);  // SAFE_STOP's: the outputs' device
            return out;
        };
        return wires(file) == wires(own) && duration_same(file.max_wait, own.max_wait);
    }

    const Shown& shown_;
    const SpecView &before_, &now_;
    std::map<std::string, std::string> renamed_to_, renamed_from_;
    std::vector<ViewHandler> kept_;  // the file's that still hold, by their ports' names now
};

// The part of a block's text that a changed spec changes. A method's body is never deleted, a C++ parameter never
// renamed.
class BlockRewrite {
public:
    BlockRewrite(const std::string& root, const Shown& shown, const std::string& raw, const SpecView& wanted,
                 const std::map<std::string, std::string>& unsaved, EditPlan& plan)
        : root_(root),
          shown_(shown),
          raw_(raw),
          blanked_(blank_comments(raw)),
          at_(raw),
          old_(shown.view),
          new_(wanted),
          unsaved_(unsaved),
          plan_(plan),
          indent_(detect_clause_indent(raw, shown)),
          name_end_(shown.spans.count("/name") ? shown.spans.at("/name").end : shown.reg_span.start) {
        for (const auto& rn : plan.port_renames) {
            renamed_to_[rn.from] = rn.to;
            renamed_from_[rn.to] = rn.from;
        }
    }

    void run() {
        know_types();
        place_triggers();
        stop_outputs();
        port_lists();
        single_clauses();
        watchdogs();
        handler_clauses();
        place_new_clauses();
        if (old_.form == "function") function_signature();
        else if (is_class_block(old_) && old_.kind != "driver" && old_.kind != "mcap_driver") class_methods();
        includes();
        if (!add_edits(plan_, shown_.file, raw_, edits_)) return;
        if (!types_.links_anything()) return;
        std::vector<BuildFileChange> changes;
        const auto needs = plan_build_needs(root_, types_, unsaved_, changes);
        add_build_edits(needs, changes, plan_);
    }

private:
    // ---- Types: what new and changed clauses spell, and the headers and libraries that brings ----
    void know_types() {
        know_own_types(root_, unsaved_, types_);
        types_.ros = new_.kind == "ros_input" || new_.kind == "ros_output" || new_.kind == "tf_output" ||
                     new_.kind == "ros_service_in" || new_.kind == "ros_service_out";
        for (const auto* list : {&new_.inputs, &new_.outputs, &new_.resources})
            for (const auto& p : *list) spell_type(p.type, types_);
        for (const auto* list : {&new_.calls, &new_.serves})
            for (const auto& c : *list) spell_srv(c.srv, types_);
        if (given(new_.params)) spell_type(new_.params, types_);
        if (given(new_.srv)) spell_srv(new_.srv, types_);
    }
    static bool given(const ViewType& t) { return !t.id.empty() || !t.cpp.empty(); }

    void place_triggers() {
        inline_triggers_ = triggers_in_clauses(shown_, new_);
        call_operator_ = new_.kind == "algorithm" && new_.form == "class" && !inline_triggers_;
    }

    // What SAFE_STOP EMITS is the outputs that write a device: a spec says so on the outputs, and its handler names
    // none. Here both handlers name them, in the order of the file's clause, then of the outputs
    void stop_outputs() {
        std::vector<std::string> sent, now;
        if (const std::size_t ci = clause("SAFE_STOP"); ci < shown_.clauses.size())
            for (const auto& arg : shown_.clauses[ci].args)
                if (starts_with(text(arg), "EMITS")) sent = quoted_names(arg);
        for (const auto& port : sent)
            if (const ViewPort* o = find_port(new_.outputs, renamed(port)); o && o->device) now.push_back(o->name);
        for (const auto& o : new_.outputs)
            if (o.device && std::find(now.begin(), now.end(), o.name) == now.end()) now.push_back(o.name);
        for (auto* view : {&old_, &new_})
            for (auto& h : view->handlers)
                if (h.kind == "safe_stop") h.emits = view == &old_ ? sent : now;
    }
    std::vector<std::string> quoted_names(const SourceSpan& s) const {
        std::vector<std::string> out;
        for (std::size_t i = s.start; i < s.end; ++i)
            if (blanked_[i] == '"') {
                const std::size_t end = after_literal(blanked_, i);
                out.push_back(raw_.substr(i + 1, end - i - 2));
                i = end - 1;
            }
        return out;
    }

    // ---- Clauses ----
    std::string text(const SourceSpan& s) const { return raw_.substr(s.start, s.end - s.start); }
    void replace(const SourceSpan& s, std::string with) { edits_.push_back({s.start, s.end, std::move(with)}); }
    std::string renamed(const std::string& port) const { return map_rename(port, renamed_to_); }

    // The first clause of that word, or their number when there is none
    std::size_t clause(const std::string& word) const {
        std::size_t i = 0;
        while (i < shown_.clauses.size() && shown_.clauses[i].word != word) ++i;
        return i;
    }
    void remove_clause(std::size_t i) {
        const std::size_t before = i == 0 ? name_end_ : shown_.clauses[i - 1].span.end;
        edits_.push_back(remove_clause_edit(raw_, blanked_, before, shown_.clauses[i].span));
    }
    // After the last clause of the same word, an ON_SYNC after the SYNC_TIMEOUT that follows the last one; with none,
    // after the last clause that comes before it in the usual order
    void add_clause(const std::string& word, const std::string& clause_text) {
        const int rank = clause_rank(word);
        std::size_t same = 0, before = name_end_;
        std::string previous;
        for (const auto& c : shown_.clauses) {
            if (c.word == word || (word == "ON_SYNC" && c.word == "SYNC_TIMEOUT" && previous == word))
                same = c.span.end;
            if (clause_rank(c.word) <= rank) before = c.span.end;
            previous = c.word;
        }
        new_clauses_[same ? same : before].push_back({rank, clause_text});
    }
    void place_new_clauses() {
        for (auto& [at, list] : new_clauses_) {
            std::stable_sort(list.begin(), list.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
            std::string added;
            for (const auto& [rank, clause_text] : list) added += ",\n" + indent_ + clause_text;
            edits_.push_back({at, at, added});
        }
    }

    // ---- INPUTS, OUTPUTS, RESOURCES ----
    using Spell = std::function<std::string(const ViewPort&)>;

    void port_lists() {
        port_list("INPUTS", listed_inputs(old_), listed_inputs(new_),
                  [&](const ViewPort& p) { return format_input_tuple(p, new_.kind, types_); });
        port_list("RESOURCES", old_.resources, new_.resources,
                  [&](const ViewPort& p) { return format_resource_tuple(p, types_); });
        port_list("OUTPUTS", old_.outputs, new_.outputs,
                  [&](const ViewPort& p) { return format_output_tuple(p, types_); });
    }
    std::vector<ViewPort> listed_inputs(const SpecView& v) const {
        std::vector<ViewPort> out;
        if (v.kind == "driver") return out;
        for (const auto& i : v.inputs)
            if (!inline_triggers_ || (i.role != "trigger" && i.role != "sync")) out.push_back(i);
        return out;
    }

    void port_list(const std::string& word, const std::vector<ViewPort>& before, const std::vector<ViewPort>& after,
                   const Spell& spell) {
        if (before.size() == after.size() && std::equal(before.begin(), before.end(), after.begin(), port_same)) return;
        const std::size_t ci = clause(word);
        if (ci == shown_.clauses.size()) {
            std::vector<std::string> tuples;
            for (const auto& p : after) tuples.push_back(spell(p));
            if (!tuples.empty()) add_clause(word, word + "(" + joined(tuples, ", ") + ")");
        } else if (after.empty()) {
            remove_clause(ci);
        } else if (!patch_tuples(shown_.clauses[ci], before, after, spell)) {
            rewrite_tuples(shown_.clauses[ci], before, after, spell);
        }
    }
    std::string port_of(const SourceSpan& tuple) const {
        std::string name;
        extract_first_quoted(text(tuple), name);
        return name;
    }

    // One edit for each tuple that changed, went or came. False, with no edit made, when the ports that stay changed
    // their order or a new one stands among them
    bool patch_tuples(const ClauseSpan& c, const std::vector<ViewPort>& before, const std::vector<ViewPort>& after,
                      const Spell& spell) {
        std::vector<std::string> stay;
        std::set<std::string> known;  // the ports of the clause, by their names now
        for (const auto& tuple : c.args) {
            std::string name = port_of(tuple);
            if (name.empty()) continue;
            name = renamed(name);
            known.insert(name);
            if (find_port(after, name)) stay.push_back(name);
        }
        std::vector<std::string> added;
        std::size_t next = 0;
        for (const auto& p : after) {
            if (!known.count(p.name)) added.push_back(spell(p));
            else if (!added.empty() || next == stay.size() || stay[next++] != p.name) return false;
        }
        if (stay.empty() || next != stay.size()) return false;

        std::size_t last_end = 0;  // of the last tuple that stays
        for (std::size_t i = 0; i < c.args.size(); ++i) {
            const SourceSpan& tuple = c.args[i];
            const std::string name = port_of(tuple);
            const ViewPort* now = find_port(after, renamed(name));
            if (now) {
                last_end = tuple.end;
                patch_tuple(tuple, find_port(before, name), *now, spell);
            } else if (last_end) {  // with the comma before it
                std::size_t start = tuple.start;
                while (start > c.span.start && std::isspace(uc(blanked_[start - 1]))) --start;
                if (start > c.span.start && blanked_[start - 1] == ',') --start;
                edits_.push_back({start, tuple.end, ""});
            } else if (i + 1 < c.args.size()) {  // with the comma after it
                edits_.push_back({tuple.start, c.args[i + 1].start, ""});
            }
        }
        if (!added.empty()) edits_.push_back({last_end, last_end, ", " + joined(added, ", ")});
        return true;
    }
    void patch_tuple(const SourceSpan& tuple, const ViewPort* was, const ViewPort& now, const Spell& spell) {
        if (!was || !port_same_ignoring_name(*was, now)) replace(tuple, spell(now));
        else if (was->name != now.name) patch_quoted_port_names(raw_, blanked_, tuple, {{was->name, now.name}}, edits_);
    }
    // The whole clause again, with the tuples nobody changed as they are written
    void rewrite_tuples(const ClauseSpan& c, const std::vector<ViewPort>& before, const std::vector<ViewPort>& after,
                        const Spell& spell) {
        std::map<std::string, SourceSpan> written;
        for (const auto& tuple : c.args)
            if (const std::string name = port_of(tuple); !name.empty()) written[name] = tuple;
        std::vector<std::string> tuples;
        for (const auto& p : after) {
            const ViewPort* was = find_port(before, map_rename(p.name, renamed_from_));
            const auto it = was ? written.find(was->name) : written.end();
            tuples.push_back(it != written.end() && port_same(*was, p) ? text(it->second) : spell(p));
        }
        replace(c.span, c.word + "(" + joined(tuples, ", ") + ")");
    }

    // ---- Clauses a block has once: PARAMS, PREFIX, ONE_INSTANCE, SERVICE, ON_ERROR, PERIOD, OPTIONS ----
    void single_clause(const std::string& word, bool same, const std::string& wanted) {
        if (same) return;
        const std::size_t ci = clause(word);
        if (ci == shown_.clauses.size()) {
            if (!wanted.empty()) add_clause(word, wanted);
        } else if (wanted.empty()) remove_clause(ci);
        else replace(shown_.clauses[ci].span, wanted);
    }
    void single_clauses() {
        const std::string& kind = new_.kind;
        if (kind == "driver" || kind == "fs_plugin")
            single_clause("PARAMS", type_same(old_.params, new_.params),
                          given(new_.params) ? "PARAMS(" + spell_type(new_.params, types_) + ")" : "");
        if (kind == "fs_plugin") {
            single_clause("PREFIX", old_.prefix == new_.prefix,
                          new_.prefix.empty() ? "" : "PREFIX(\"" + new_.prefix + "\")");
            single_clause("ONE_INSTANCE", old_.one_instance == new_.one_instance,
                          new_.one_instance ? "ONE_INSTANCE" : "");
        }
        if (kind == "ros_service_in" || kind == "ros_service_out")
            single_clause("SERVICE", type_same(old_.srv, new_.srv),
                          given(new_.srv) ? "SERVICE(" + spell_srv(new_.srv, types_) + ")" : "");
        if (kind == "ros_service_in")
            single_clause("ON_ERROR", old_.on_error == new_.on_error,
                          new_.on_error.empty() ? "" : "ON_ERROR(&" + new_.on_error + ")");
        if ((!inline_triggers_ || kind == "device") && kind != "driver")
            single_clause(
                "PERIOD", duration_same(old_.period, new_.period) && old_.period_catchup == new_.period_catchup,
                new_.period.empty() ? "" : "PERIOD(" + new_.period + (new_.period_catchup ? ", catchup" : "") + ")");
        single_clause("OPTIONS", options_same(old_.options, new_.options), format_options_clause(new_.options));
    }

    // One WATCHDOG(...) for each input that has one
    void watchdogs() {
        std::map<std::string, std::string> before, after;
        for (const auto& i : old_.inputs)
            if (!i.watchdog.empty()) before[i.name] = i.watchdog;
        for (const auto& i : new_.inputs)
            if (!i.watchdog.empty()) after[i.name] = i.watchdog;
        const auto written = [](const std::string& port, const std::string& time) {
            return "WATCHDOG(\"" + port + "\", " + time + ")";
        };
        for (std::size_t ci = 0; ci < shown_.clauses.size(); ++ci) {
            const auto& c = shown_.clauses[ci];
            if (c.word != "WATCHDOG") continue;
            const std::string port = port_of(c.span), now = renamed(port);
            if (!after.count(now)) remove_clause(ci);
            else if (!duration_same(before[port], after[now])) replace(c.span, written(now, after[now]));
            else if (port != now) patch_quoted_port_names(raw_, blanked_, c.span, {{port, now}}, edits_);
        }
        for (const auto& [port, was] : before) after.erase(renamed(port));
        for (const auto& [port, time] : after) add_clause("WATCHDOG", written(port, time));
    }

    // ---- Handler clauses: ON, ON_SYNC, ON_PERIOD, ON_CONFIGURE, CALLS, SERVES ... ----
    void handler_clauses() {
        struct Has {
            std::size_t clause;
            const ViewHandler* was;
        };
        std::map<const ViewHandler*, Has> kept;  // the handlers that the file has already
        for (std::size_t ci = 0; ci < shown_.clauses.size(); ++ci) {
            const auto& c = shown_.clauses[ci];
            const ViewHandler* was = handler_of(c);
            if (!was) continue;
            const auto now = std::find_if(new_.handlers.begin(), new_.handlers.end(), [&](const ViewHandler& h) {
                return !kept.count(&h) && h.kind == was->kind && h.method == was->method;
            });
            if (now == new_.handlers.end()) {
                remove_clause(ci);
                continue;
            }
            kept[&*now] = {ci, was};
        }
        // With several groups, a SYNC_TIMEOUT stands right after the ON_SYNC whose group it waits for: those that do
        // not yet are written there
        std::map<const ViewHandler*, std::string> after_sync;
        std::set<const ViewHandler*> placed;
        for (const auto& h : new_.handlers) {
            const ViewHandler* group = group_of_several(h);
            if (!group) continue;
            const auto has = kept.find(&h), of = kept.find(group);
            if (has == kept.end()) {
                after_sync[group] = format_handler_clause(new_, h, types_);
            } else if (of == kept.end() || has->second.clause != of->second.clause + 1) {
                after_sync[group] = clause_now(shown_.clauses[has->second.clause], *has->second.was, h);
                remove_clause(has->second.clause);
            } else {
                continue;
            }
            placed.insert(&h);
        }
        for (const auto& h : new_.handlers) {
            const std::string word = handler_clause_word(h.kind);
            if (word.empty() || placed.count(&h)) continue;
            const auto has = kept.find(&h);
            const auto next = after_sync.find(&h);
            if (has != kept.end()) {
                const ClauseSpan& c = shown_.clauses[has->second.clause];
                handler_clause(c, *has->second.was, h);
                if (next != after_sync.end()) new_clauses_[c.span.end].push_back({kDirectlyAfter, next->second});
            } else {
                add_clause(word, format_handler_clause(new_, h, types_) +
                                     (next == after_sync.end() ? "" : ",\n" + indent_ + next->second));
            }
        }
    }
    // The sync handler whose group a sync_timeout handler waits for, in a block with several groups; else null
    const ViewHandler* group_of_several(const ViewHandler& h) const {
        const auto is_sync = [](const ViewHandler& x) { return x.kind == "sync"; };
        if (h.kind != "sync_timeout" || std::count_if(new_.handlers.begin(), new_.handlers.end(), is_sync) < 2)
            return nullptr;
        const auto g = std::find_if(new_.handlers.begin(), new_.handlers.end(),
                                    [&](const ViewHandler& x) { return is_sync(x) && x.triggers == h.triggers; });
        return g == new_.handlers.end() ? nullptr : &*g;
    }
    // The handler that a clause registers; null for a clause that is no handler's
    const ViewHandler* handler_of(const ClauseSpan& c) const {
        const std::string method = extract_handler_method_from_clause(text(c.span));
        for (const auto& h : old_.handlers)
            if (handler_clause_word(h.kind) == c.word && h.method == method) return &h;
        return nullptr;
    }
    void handler_clause(const ClauseSpan& c, const ViewHandler& was, const ViewHandler& now) {
        if (!same_clause(was, now)) replace(c.span, clause_now(c, was, now));
        else if (!renamed_to_.empty()) patch_quoted_port_names(raw_, blanked_, c.span, renamed_to_, edits_);
    }
    bool same_clause(const ViewHandler& was, const ViewHandler& now) const {  // but for the names of ports
        return first_argument_same(was, now) && handler_same_renamed(was, now, renamed_to_);
    }
    // The text that says what the handler is now, with the parts nobody changed as they are written
    std::string clause_now(const ClauseSpan& c, const ViewHandler& was, const ViewHandler& now) {
        if (same_clause(was, now)) return renamed_text(c.span);
        // Its first argument (the ports, the period, the time) as it is written, when it says the same
        static const std::set<std::string> with_argument = {"data",         "emergency", "sync", "period",
                                                            "sync_timeout", "reply",     "serve"};
        std::string first;
        if (first_argument_same(was, now) && !c.args.empty() && with_argument.count(now.kind))
            first = renamed_text(c.args[0]);
        ViewHandler h = now;
        if (duration_same(was.max_wait, now.max_wait)) h.max_wait = was.max_wait;  // 20ms stays 20ms
        if (duration_same(was.sync_slop, now.sync_slop)) h.sync_slop = was.sync_slop;
        return format_handler_clause(new_, h, types_, first);
    }
    // A part of the file, with the ports' names now
    std::string renamed_text(const SourceSpan& s) const {
        std::vector<RawEdit> names;
        patch_quoted_port_names(raw_, blanked_, s, renamed_to_, names);
        for (auto& e : names) {
            e.start -= s.start;
            e.end -= s.start;
        }
        return with_edits(text(s), names);
    }
    // Whether the port, call or time in the clause's first argument is the same, but for the names of ports
    bool first_argument_same(const ViewHandler& was, const ViewHandler& now) const {
        const auto same_input = [&](const std::string& before, const std::string& after) {
            const ViewPort *op = find_port(old_.inputs, before), *np = find_port(new_.inputs, after);
            return renamed(before) == after && op && np && port_same_ignoring_name(*op, *np);
        };
        const auto same_call = [&](const std::vector<ViewCall>& old_list, const std::string& before,
                                   const std::vector<ViewCall>& new_list, const std::string& after) {
            const ViewCall *oc = find_call(old_list, before), *nc = find_call(new_list, after);
            return renamed(before) == after && oc && nc && call_same_ignoring_name(*oc, *nc);
        };
        const std::string& kind = now.kind;
        if (kind == "data" || kind == "emergency")
            return !now.triggers.empty() && was.triggers.size() == now.triggers.size() &&
                   same_input(was.triggers[0], now.triggers[0]);
        if (kind == "sync")
            return was.triggers.size() == now.triggers.size() &&
                   std::equal(was.triggers.begin(), was.triggers.end(), now.triggers.begin(), same_input);
        if (kind == "period") return duration_same(was.period, now.period);
        if (kind == "sync_timeout") return duration_same(was.timeout, now.timeout);
        if (kind == "reply") return same_call(old_.calls, was.call, new_.calls, now.call);
        if (kind == "serve") return same_call(old_.serves, was.serve, new_.serves, now.serve);
        return true;
    }

    // ---- Signatures and stubs ----
    // A method's parameters again, with the ones nobody changed as they are written; listed when its declaration is not
    // the one place it must be
    void signature(const std::string& what, const std::string& name, const std::string& result,
                   const std::vector<MethodDecl>& declared, const char* none, const std::vector<ParamSlot>& before,
                   const std::vector<ParamSlot>& after) {
        if (slots_equal(before, after)) return;
        std::vector<MethodDecl> found;
        for (const auto& m : declared)
            if (m.name == name) found.push_back(m);
        if (found.size() == 1 && found[0].raw_params.size() == before.size()) {
            edits_.push_back({found[0].param_open + 1, found[0].param_close,
                              build_preserved_params(before, after, found[0].raw_params)});
            return;
        }
        list(found.empty() ? shown_.line : found[0].line,
             fmt("cannot auto-update %s (%s); expected signature: %s", what.c_str(),
                 found.empty()      ? none
                 : found.size() > 1 ? "overloaded"
                                    : "parameter count mismatch",
                 format_signature(result, name, after).c_str()));
    }
    void list(int line, const std::string& what) {
        plan_.level = "listed";
        plan_.todo.push_back({shown_.file, line, what});
    }

    void function_signature() {
        signature("function '" + old_.name + "'", old_.name, is_bt_kind(new_.kind) ? kLeafStatus : "void",
                  scan_methods_in_range(raw_, blanked_, at_, 0, shown_.reg_span.start, true), "declaration not found",
                  rename_slots(function_or_operator_slots(old_, types_), renamed_to_),
                  function_or_operator_slots(new_, types_));
    }

    void class_methods() {
        const ClassScope cls = find_class_scope(raw_, blanked_, at_, old_.name, shown_.reg_span.start);
        const auto method = [&](const std::string& name, const std::string& result,
                                const std::vector<ParamSlot>& before, const std::vector<ParamSlot>& after) {
            signature("'" + old_.name + "::" + name + "'", name, result, cls.methods,
                      cls.found ? "method not found" : "class body not found", before, after);
        };
        if (call_operator_)
            method("operator()", "void", rename_slots(function_or_operator_slots(old_, types_), renamed_to_),
                   function_or_operator_slots(new_, types_));

        std::set<std::string> methods;
        std::string stubs;
        for (const auto& h : new_.handlers) {
            methods.insert(h.method);
            const auto after = handler_param_slots(new_, h, types_);
            const auto was = std::find_if(old_.handlers.begin(), old_.handlers.end(), [&](const ViewHandler& o) {
                return o.kind == h.kind && o.method == h.method;
            });
            if (was != old_.handlers.end())
                method(h.method, handler_return_type(h),
                       rename_slots(handler_param_slots(old_, *was, types_), renamed_to_), after);
            else if (!line_of(cls, h.method)) {
                if (cls.found) stubs += format_handler_stub(h, after);
                else
                    list(shown_.line, fmt("add handler method '%s'",
                                          format_signature(handler_return_type(h), h.method, after).c_str()));
            }
        }
        if (!stubs.empty())
            edits_.push_back(
                {cls.public_insert_at, cls.public_insert_at, (cls.needs_public_label ? "  public:\n" : "") + stubs});
        for (const auto& h : old_.handlers)
            if (!methods.count(h.method))
                list(line_of(cls, h.method).value_or(shown_.line),
                     fmt("removed handler '%s' from registration: method body kept", h.method.c_str()));
    }
    static std::optional<int> line_of(const ClassScope& cls, const std::string& method) {
        for (const auto& m : cls.methods)
            if (m.name == method) return m.line;
        return std::nullopt;
    }

    void includes() {
        std::vector<std::string> wanted;
        for (const auto& e : edits_)
            if (e.text.find("std::chrono") != std::string::npos) {
                wanted.push_back("#include <chrono>");
                break;
            }
        wanted.insert(wanted.end(), types_.includes.begin(), types_.includes.end());
        add_missing_includes(shown_.file, raw_, shown_.reg_span.start, wanted, edits_);
    }

    const std::string& root_;
    const Shown& shown_;
    const std::string& raw_;
    const std::string blanked_;
    const PosIndex at_;
    SpecView old_, new_;
    const std::map<std::string, std::string>& unsaved_;
    EditPlan& plan_;
    std::map<std::string, std::string> renamed_to_, renamed_from_;
    ScaffoldTypes types_;
    const std::string indent_;    // of a clause
    const std::size_t name_end_;  // where the clauses start
    bool inline_triggers_ = false;
    bool call_operator_ = false;  // its one handler is operator()
    std::vector<RawEdit> edits_;
    static constexpr int kDirectlyAfter = -1;  // before every clause that has a rank
    std::map<std::size_t, std::vector<std::pair<int, std::string>>> new_clauses_;  // by where they go: rank, text
};

}  // namespace

void refuse_left_out(const Shown& old_shown, const SpecView& new_view, EditPlan& plan) {
    const LeftOut left(old_shown, new_view, plan.port_renames);
    if (left.inputs(plan)) return;
    left.handlers(plan);
}

void plan_block_edits(const std::string& root, const Shown& old_shown, const std::string& raw, const SpecView& new_view,
                      const std::map<std::string, std::string>& unsaved, EditPlan& plan) {
    BlockRewrite(root, old_shown, raw, new_view, unsaved, plan).run();
}

}  // namespace fw_cli
