// fw spec apply: a struct (params, hardware, a type, a service), a .msg, an enum or a file validator, rewritten where
// the changed spec differs
#include <algorithm>
#include <cctype>
#include <cstring>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "cpp_scan.hpp"
#include "spec_apply.hpp"

namespace fw_cli {
namespace {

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
                if (literal_at(inner, i)) {
                    i = after_literal(inner, i) - 1;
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
        if (literal_at(blanked, k)) {
            k = after_literal(blanked, k);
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
                            if (literal_at(d, j)) {
                                j = after_literal(d, j) - 1;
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
                if (literal_at(blanked, k)) {
                    k = after_literal(blanked, k);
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

// ---- .msg files ----
struct MsgLine {
    enum Kind { other, constant, field } kind = other;
    std::string text;
    std::string name, type, value;  // of a constant or a field
};

MsgLine read_msg_line(std::string text) {
    MsgLine line;
    line.text = std::move(text);
    const std::string t = trim(line.text);
    const auto space = t.find_first_of(" \t");
    if (t.empty() || t[0] == '#' || space == std::string::npos) return line;
    line.type = t.substr(0, space);
    const std::string rest = trim(t.substr(space));
    const auto equals = rest.find('='), comment = rest.find('#');
    if (equals == std::string::npos || comment < equals) {
        const std::string name = trim(rest.substr(0, comment));
        line.kind = MsgLine::field;
        line.name = name.substr(0, name.find_first_of(" \t"));
        return line;
    }
    line.kind = MsgLine::constant;
    line.name = trim(rest.substr(0, equals));
    std::string value = trim(rest.substr(equals + 1));
    const bool quoted = starts_with(value, "\"");
    if (!quoted) value = trim(value.substr(0, value.find('#')));
    else if (const auto end = value.find('"', 1); end != std::string::npos) value = value.substr(1, end - 1);
    std::string why;
    line.value = msg_constant_value(line.type, value, quoted, why);
    return line;
}

std::vector<MsgLine> read_msg_lines(const std::string& text) {
    std::vector<MsgLine> lines;
    std::istringstream in(text);
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(read_msg_line(std::move(line)));
    }
    return lines;
}

// The part of a type's text that a changed spec changes
class StructRewrite {
public:
    StructRewrite(const std::string& root, const Shown& shown, const std::string& raw, const SpecView& wanted,
                  const std::map<std::string, std::string>& unsaved, EditPlan& plan)
        : root_(root),
          shown_(shown),
          raw_(raw),
          blanked_(blank_comments(raw)),
          old_(shown.view),
          new_(wanted),
          unsaved_(unsaved),
          plan_(plan) {}

    void run() {
        const std::string& kind = old_.kind;
        if (kind == "msg") return message();
        if (kind == "enum") enumeration();
        else if (kind == "file_validator") validator();
        else {
            know_own_types(root_, unsaved_, types_);
            if (!(kind == "service" ? service() : structure())) return;
        }
        if (!add_edits(plan_, shown_.file, raw_, edits_)) return;
        if (types_.ros_packages.empty() && types_.fw_packages.empty() && !types_.ros) return;
        std::vector<BuildFileChange> changes;
        const auto needs = plan_build_needs(root_, types_, unsaved_, changes);
        add_build_edits(needs, changes, plan_);
    }

private:
    std::string text(const SourceSpan& s) const { return raw_.substr(s.start, s.end - s.start); }
    void replace(const SourceSpan& s, std::string with) { edits_.push_back({s.start, s.end, std::move(with)}); }
    std::size_t line_start(std::size_t at) const {
        while (at > 0 && raw_[at - 1] != '\n') --at;
        return at;
    }
    bool has(const std::string& what) const { return raw_.find(what) != std::string::npos; }
    void list(const std::string& file, int line, const std::string& what) {
        plan_.level = "listed";
        plan_.todo.push_back({file, line, what});
    }
    bool read_project_file(const std::string& rel, std::string& content) const {
        if (const auto it = unsaved_.find(rel); it != unsaved_.end()) {
            content = it->second;
            return true;
        }
        return read_text(fs::path(root_) / rel, content);
    }

    // ---- A .msg: written again line by line, the lines nobody changed as they are ----
    void message() {
        const auto lines = read_msg_lines(raw_);
        std::map<std::string, const MsgLine*> constants, fields;
        for (const auto& l : lines)
            if (l.kind == MsgLine::constant) constants[l.name] = &l;
            else if (l.kind == MsgLine::field) fields[l.name] = &l;

        std::string updated;
        for (std::size_t i = 0; i < lines.size() && lines[i].kind == MsgLine::other; ++i) {  // the comment at its top
            if (i > 0 && trim(lines[i].text).empty()) break;
            updated += lines[i].text + "\n";
        }
        for (const auto& c : new_.constants) {
            const auto it = constants.find(c.name);
            const bool same = it != constants.end() && it->second->type == c.type && it->second->value == c.value;
            updated += (same ? it->second->text : c.type + " " + c.name + "=" + c.value) + "\n";
        }
        if (!new_.constants.empty() && !new_.fields.empty()) updated += "\n";

        const std::string own = package_name(root_);
        std::map<std::string, std::string> renamed_from;
        for (const auto& rn : plan_.field_renames) renamed_from[rn.to] = rn.from;
        std::vector<std::string> packages;  // its fields' types come from
        for (const auto& f : new_.fields) {
            const std::string type = starts_with(f.type.id, own + "/") ? f.type.id.substr(own.size() + 1) : f.type.id;
            std::string package, why;
            msg_field_type(type, own, package, why);
            if (!package.empty() && std::find(packages.begin(), packages.end(), package) == packages.end())
                packages.push_back(package);
            const std::string was = map_rename(f.name, renamed_from);
            const auto it = fields.find(was);
            const bool same = it != fields.end() && (it->second->type == type || it->second->type == own + "/" + type);
            updated += (same ? renamed_field(it->second->text, was, f.name) : type + " " + f.name) + "\n";
        }
        if (updated != raw_) plan_.edits.push_back(diff_to_edit(shown_.file, raw_, updated));
        std::vector<BuildFileChange> changes;
        const auto needs = plan_message_build(root_, shown_.file, packages, unsaved_, changes);
        add_build_edits(needs, changes, plan_);
    }
    static std::string renamed_field(std::string line, const std::string& was, const std::string& now) {
        if (was == now) return line;
        const auto type_end = line.find_first_of(" \t");
        const auto at = type_end == std::string::npos ? type_end : line.find(was, type_end);
        if (at != std::string::npos) line.replace(at, was.size(), now);
        return line;
    }

    // ---- enum class and its FW_ENUM ----
    void enumeration() {
        const std::string head = "enum class " + old_.name, values = joined(new_.values, ", ");
        for (std::size_t i = blanked_.find(head); i != std::string::npos; i = blanked_.find(head, i + 1)) {
            const std::size_t after = i + head.size();
            if (after < blanked_.size() && is_word_char(blanked_[after])) continue;
            const auto open = blanked_.find_first_of("{;", after);
            if (open == std::string::npos || blanked_[open] == ';') continue;
            const auto close = blanked_.find('}', open);
            if (close == std::string::npos) continue;
            edits_.push_back({open + 1, close, " " + values + " "});
            break;
        }
        const auto args = registration_arguments();
        if (args.size() >= 2)
            replace(shown_.reg_span, "FW_ENUM(" + text(args[0]) + ", " + text(args[1]) + ", " + values + ")");
    }
    std::vector<SourceSpan> registration_arguments() const {
        return macro_arg_spans(blanked_, shown_.reg_span.start, shown_.reg_span.end);
    }

    // ---- FW_REGISTER_FILE_VALIDATOR: a function that is not there yet gets a stub, the one before stays ----
    void validator() {
        if (old_.function == new_.function) return;
        const auto args = registration_arguments();
        if (!args.empty())
            replace(shown_.reg_span, "FW_REGISTER_FILE_VALIDATOR(" + text(args[0]) + ", &" + new_.function + ")");
        const auto declared = scan_methods_in_range(raw_, blanked_, PosIndex(raw_), 0, shown_.reg_span.start, true);
        if (std::any_of(declared.begin(), declared.end(), [&](const MethodDecl& m) { return m.name == new_.function; }))
            return;
        // Inside the namespace that closes before the registration, if one does
        std::size_t at = line_start(shown_.reg_span.start);
        if (const auto close = blanked_.rfind('}', at); close != std::string::npos) at = line_start(close);
        edits_.push_back({at, at,
                          "\nstd::string " + new_.function +
                              "(const std::filesystem::path& file) {\n"
                              "    // TODO: open the file and check it\n"
                              "    (void)file;\n"
                              "    return {};\n"
                              "}\n"});
    }

    // ---- C++ structs ----
    void missing_includes(std::size_t before) {
        std::vector<std::string> wanted;
        for (const auto& h : std_headers_) wanted.push_back("#include <" + h + ">");
        wanted.insert(wanted.end(), types_.includes.begin(), types_.includes.end());
        add_missing_includes(shown_.file, raw_, before, wanted, edits_);
    }
    // False, with the plan refused, when the struct is not in the file
    bool find_struct(std::size_t& open, std::size_t& close) {
        if (find_struct_body_in(blanked_, 0, blanked_.size(), old_.name, open, close)) return true;
        refuse(plan_, "/name", fmt("struct %s not found in %s", old_.name.c_str(), shown_.file.c_str()));
        return false;
    }

    // A service: its nested structs Request and Response. A rename names the one it is in, or neither
    bool service() {
        std::size_t open = 0, close = 0;
        if (!find_struct(open, close)) return false;
        const auto part = [&](const std::string& name, const std::vector<ViewField>& before,
                              const std::vector<ViewField>& after) {
            std::map<std::string, std::string> renamed;
            const std::string prefix = name + ".";
            for (const auto& rn : plan_.field_renames) {
                if (starts_with(rn.from, prefix) && starts_with(rn.to, prefix))
                    renamed[rn.from.substr(prefix.size())] = rn.to.substr(prefix.size());
                else if (rn.from.find('.') == std::string::npos) renamed[rn.from] = rn.to;
            }
            std::size_t part_open = 0, part_close = 0;
            if (find_struct_body_in(blanked_, open + 1, close, name, part_open, part_close))
                patch_struct_body(raw_, blanked_, part_open, part_close, before, after, "service", "        ", renamed,
                                  types_, std_headers_, edits_);
        };
        part("Request", old_.request, new_.request);
        part("Response", old_.response, new_.response);
        missing_includes(open);
        return true;
    }

    // params, hardware, type
    bool structure() {
        std::size_t open = 0, close = 0;
        if (!find_struct(open, close)) return false;
        std::map<std::string, std::string> renamed;
        for (const auto& rn : plan_.field_renames) renamed[rn.from] = rn.to;
        patch_struct_body(raw_, blanked_, open, close, old_.fields, new_.fields, old_.kind, "    ", renamed, types_,
                          std_headers_, edits_);
        if (old_.kind == "type") type_registration(open, close);
        else field_list();
        missing_includes(open);
        return true;
    }

    std::string cpp_name() const { return new_.ns.empty() ? new_.name : new_.ns + "::" + new_.name; }

    // FW_PARAMS and FW_HARDWARE name every field with its options
    void field_list() {
        const bool params = old_.kind == "params";
        const bool same = std::equal(
                              old_.fields.begin(), old_.fields.end(), new_.fields.begin(), new_.fields.end(),
                              [&](const ViewField& a, const ViewField& b) { return field_same(a, b, params); }) &&
                          std::equal(old_.groups.begin(), old_.groups.end(), new_.groups.begin(), new_.groups.end(),
                                     group_same);
        if (same) return;
        const auto args = registration_arguments();
        replace(shown_.reg_span, format_params_or_hw_macro(params ? "FW_PARAMS" : "FW_HARDWARE",
                                                           args.empty() ? cpp_name() : text(args[0]), new_));
    }

    // FW_REGISTER_TYPE, and what goes with a type: its TypeAdapter (wire), its view, its store, its traits. The parts
    // gather their text in declarations_, before_registration_ and bodies_
    void type_registration(std::size_t open, std::size_t close) {
        const bool wire_changed = !type_same(old_.wire, new_.wire);
        const bool view_changed = old_.view_fn != new_.view_fn || !type_same(old_.view_msg, new_.view_msg);
        const std::string crosses_as = wire(wire_changed);
        const std::string recorded_as = view(view_changed);
        store();
        source_file();
        if (wire_changed || view_changed) {
            const auto args = registration_arguments();
            std::string text_now = "FW_REGISTER_TYPE(" + (args.empty() ? cpp_name() : text(args[0])) + ", " +
                                   (args.size() < 2 ? "\"" + type_id() + "\"" : text(args[1]));
            if (!crosses_as.empty()) text_now += ", " + crosses_as;
            else if (!recorded_as.empty()) text_now += ", " + recorded_as;
            replace(shown_.reg_span, text_now + ")");
        }
        traits();
        if (!declarations_.empty()) {
            const std::size_t at = after_struct(open, close);
            edits_.push_back({at, at, declarations_ + "\n"});
        }
        if (!before_registration_.empty()) {
            const std::size_t at = line_start(shown_.reg_span.start);
            edits_.push_back({at, at, before_registration_});
        }
    }
    std::string type_id() const { return new_.id.empty() ? package_name(root_) + "/" + new_.name : new_.id; }
    // Before its namespace closes; in the global namespace after the struct's line
    std::size_t after_struct(std::size_t open, std::size_t close) const {
        if (const auto end = find_enclosing_ns_close(blanked_, open); end != std::string::npos) return line_start(end);
        const std::size_t semicolon = std::min(blanked_.find(';', close + 1), raw_.size());
        const std::size_t line_end = raw_.find('\n', semicolon);
        return line_end == std::string::npos ? raw_.size() : line_end + 1;
    }

    // The .msg it crosses boxes as, "" without one
    std::string wire(bool changed) {
        if (new_.wire.id.empty()) return new_.wire.cpp;
        std::vector<std::string> msg_fields;
        std::string why;
        const auto m = adapter_target(new_.wire.id, msg_fields, &why);
        if (!m) return new_.wire.cpp.empty() ? types_.cpp(new_.wire.id) : new_.wire.cpp;
        types_.needs(types_.ros_packages, m->pkg);
        if (changed) adapter(*m, msg_fields);
        return m->cpp();
    }
    // Its TypeAdapter in types/<name>_ros.hpp: written when the project has none, else for whoever wrote it to change
    void adapter(const AdapterMsg& m, const std::vector<std::string>& msg_fields) {
        const std::string file = "types/" + message_header(new_.name) + "_ros.hpp";
        const std::string include = "#include \"" + file + "\"";
        std::string existing;
        const bool exists = read_project_file(file, existing);
        if (!exists && has("rclcpp::TypeAdapter")) return;
        if (!has(include)) before_registration_ += include + "\n";
        if (exists) {
            list(file, 1,
                 fmt("wire changed to %s: existing %s was kept; update its TypeAdapter conversions", m.id().c_str(),
                     file.c_str()));
            return;
        }
        std::vector<std::string> members;
        ScaffoldTypes unused = types_;
        std::set<std::string> unused_headers;
        for (const auto& f : new_.fields) members.push_back(format_member_decl(f, unused, unused_headers) + ";");
        plan_.creates.push_back({file, adapter_file(cpp_name(), type_id(), shown_.file, m, members, msg_fields)});
    }

    // VIEW(msg, &fn), "" without one
    std::string view(bool changed) {
        if (new_.view_fn.empty()) return {};
        const std::string msg = new_.view_msg.cpp.empty() ? types_.cpp(new_.view_msg.id) : new_.view_msg.cpp;
        if (!new_.view_msg.id.empty()) types_.cpp(new_.view_msg.id);  // its include and its package
        const bool qualified = new_.view_fn.find("::") != std::string::npos || new_.ns.empty();
        const std::string function = qualified ? new_.view_fn : new_.ns + "::" + new_.view_fn;
        const std::string written = "VIEW(" + msg + ", &" + function + ")";
        if (old_.view_fn.empty()) {
            const auto scope = function.rfind("::");
            add_stubs(view_stubs(new_.name, scope == std::string::npos ? function : function.substr(scope + 2), msg));
        } else if (changed) {
            list(shown_.file, shown_.line,
                 fmt("VIEW changed to %s: update view declaration and implementation", written.c_str()));
        }
        return written;
    }
    void store() {
        if (old_.store || !new_.store) return;
        std_headers_.insert("filesystem");
        add_stubs(store_stubs(new_.name));
    }
    void add_stubs(const TypeStubs& s) {
        declarations_ += s.declared;
        bodies_ += s.bodies;
    }
    // The bodies go to types/<name>.cpp: a new file, or before its namespace closes
    void source_file() {
        if (bodies_.empty()) return;
        const std::string file = "types/" + message_header(new_.name) + ".cpp";
        std::string before;
        if (!read_project_file(file, before)) {
            plan_.creates.push_back(
                {file, type_source(new_.name, new_.ns, shown_.file, !new_.view_fn.empty(), new_.store, bodies_)});
            return;
        }
        std::size_t at = std::string::npos;
        if (!new_.ns.empty()) {
            at = before.rfind("}  // namespace");
            if (at == std::string::npos) at = before.rfind('}');
        }
        if (at == std::string::npos) at = before.size();
        else
            while (at > 0 && before[at - 1] != '\n') --at;
        std::string after = before;
        after.insert(at, bodies_ + "\n");
        plan_.edits.push_back(diff_to_edit(file, before, after));
    }

    // FW_COW_TYPE, FW_TILE_TYPE and FW_TILE_UNCHECKED: the first two name the fields
    void traits() {
        std::vector<std::string> before, after;
        for (const auto& f : old_.fields) before.push_back(f.name);
        for (const auto& f : new_.fields) after.push_back(f.name);
        const auto written = find_trait_macros(raw_, blanked_, new_.name, cpp_name());
        const TraitMacroHit *cow = nullptr, *tile = nullptr;
        for (const auto& t : written) (t.macro == "FW_COW_TYPE" ? cow : tile) = &t;

        const std::string fields = joined(after, ", ");
        if (new_.cow) {
            const std::string call = "FW_COW_TYPE(" + (cow ? cow->arg0 : cpp_name()) + ", " + fields + ")";
            if (!cow) before_registration_ += call + ";\n";
            else if (before != after) edits_.push_back({cow->call_start, cow->call_end, call});
        } else if (cow) edits_.push_back({cow->line_start, cow->line_end, ""});

        const bool checked = new_.tile == "checked";
        if (!new_.tile.empty()) {
            const std::string type = tile ? tile->arg0 : new_.name;
            const std::string call = checked ? "FW_TILE_TYPE(" + type + ", " + fields + ")"
                                             : "FW_TILE_UNCHECKED(" + type + ")";
            if (!tile) declarations_ += "\n" + call + ";\n";
            else if (old_.tile != new_.tile || (checked && before != after))
                edits_.push_back({tile->call_start, tile->call_end, call});
        } else if (tile) edits_.push_back({tile->line_start, tile->line_end, ""});
    }

    const std::string& root_;
    const Shown& shown_;
    const std::string& raw_;
    const std::string blanked_;
    const SpecView &old_, &new_;
    const std::map<std::string, std::string>& unsaved_;
    EditPlan& plan_;
    ScaffoldTypes types_;
    std::set<std::string> std_headers_;
    std::vector<RawEdit> edits_;
    std::string declarations_;         // after the struct, in its namespace
    std::string before_registration_;  // outside any namespace
    std::string bodies_;               // of the declarations, for types/<name>.cpp
};

}  // namespace

void plan_struct_edits(const std::string& root, const Shown& old_shown, const std::string& raw,
                       const SpecView& new_view, const std::map<std::string, std::string>& unsaved, EditPlan& plan) {
    StructRewrite(root, old_shown, raw, new_view, unsaved, plan).run();
}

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
            refuse(
                plan, "/fields/" + std::to_string(i) + "/default",
                fmt("default of '%s' differs between struct member initializer (%s) and DEFAULT(%s): reconcile them manually before changing this default",
                    nf.name.c_str(), mem_init.empty() ? "none" : mem_init.c_str(), of.value.c_str()));
        }
    }
}

}  // namespace fw_cli
