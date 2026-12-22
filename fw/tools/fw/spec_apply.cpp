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

#include "spec_apply.hpp"

namespace fw_cli {

void refuse(EditPlan& plan, const std::string& path, const std::string& message) {
    plan.level = "refused";
    plan.edits.clear();
    plan.creates.clear();
    plan.rename_instances.clear();
    plan.rename_prefix.clear();
    plan.problems.push_back({"error", path, message});
}

bool add_edits(EditPlan& plan, const std::string& rel, const std::string& text, std::vector<RawEdit>& edits) {
    std::string why;
    if (!merge_edits(text.size(), edits, why)) {
        refuse(plan, "/file", rel + ": " + why);
        return false;
    }
    const PosIndex at(text);
    for (const auto& e : edits) plan.edits.push_back({rel, at.pos(e.start), at.pos(e.end), e.text});
    return true;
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

bool is_class_block(const SpecView& v) {
    if (v.form == "class") return true;
    if (v.form == "function") return false;
    return v.kind == "device" || v.kind == "driver" || v.kind == "mcap_driver" || v.kind == "fs_plugin" ||
           v.kind == "bt_stateful";
}

std::string map_rename(const std::string& name, const std::map<std::string, std::string>& renamed_to) {
    const auto it = renamed_to.find(name);
    return it != renamed_to.end() ? it->second : name;
}

void know_own_types(const std::string& root, const std::map<std::string, std::string>& unsaved, ScaffoldTypes& types) {
    std::vector<std::string> unread;  // what could not be read leaves those types unknown: no error here
    for (const auto& t : collect_types(root, unread, unsaved)) types.know(t);
}

void add_missing_includes(const std::string& rel, const std::string& raw, std::size_t limit,
                          const std::vector<std::string>& wanted, std::vector<RawEdit>& edits) {
    std::string missing;
    std::set<std::string> seen = {"#include \"" + rel + "\""};
    for (const auto& line : wanted)
        if (!line.empty() && seen.insert(line).second && raw.find(line) == std::string::npos) missing += line + "\n";
    if (missing.empty()) return;
    std::size_t insert_at = 0;
    for (std::size_t at = 0; at < limit;) {
        const std::size_t nl = raw.find('\n', at);
        const std::size_t end = nl == std::string::npos ? raw.size() : nl + 1;
        if (starts_with(trim(raw.substr(at, end - at)), "#include")) insert_at = end;
        if (nl == std::string::npos) break;
        at = end;
    }
    edits.push_back({insert_at, insert_at, missing});
}

void add_build_edits(const BuildNeeds& needs, const std::vector<BuildFileChange>& changes, EditPlan& plan) {
    for (const auto& c : changes) plan.edits.push_back(diff_to_edit(c.rel, c.before, c.after));
    plan.added.insert(plan.added.end(), needs.added.begin(), needs.added.end());
    plan.unmodified_notes.insert(plan.unmodified_notes.end(), needs.left.begin(), needs.left.end());
}

namespace {
std::string joined_csv(const std::vector<std::string>& items) { return joined(items, ","); }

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

// The edits' own lines end with \n; a file whose lines end with \r\n keeps its line ends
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
    if (fw::internal::windows_line_ends(orig)) out = fw::internal::with_windows_line_ends(out);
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
        refuse(plan, "/kind",
               fmt("changing kind from '%s' to '%s' is refused: create a new file instead", old_v.kind.c_str(),
                   new_view.kind.c_str()));
    }
    if (old_v.name != new_view.name) {
        refuse(plan, "/name",
               fmt("renaming '%s' to '%s' is refused: renaming a block or type touches many C++ files; rename manually",
                   old_v.name.c_str(), new_view.name.c_str()));
    }
    if ((old_v.kind == "type" || old_v.kind == "enum") && !old_v.id.empty() && !new_view.id.empty() &&
        old_v.id != new_view.id) {
        refuse(plan, "/id",
               fmt("changing type ID from '%s' to '%s' is refused: rename manually across C++ and graphs",
                   old_v.id.c_str(), new_view.id.c_str()));
    }
    if (is_block_kind(old_v.kind) && !old_v.form.empty() && !new_view.form.empty() && old_v.form != new_view.form) {
        refuse(plan, "/form",
               fmt("switching form from '%s' to '%s' is refused: convert between function and class manually",
                   old_v.form.c_str(), new_view.form.c_str()));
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
            refuse(plan, "", fmt("--stdin-files: not JSON: %s", e.what()));
            return emit(1);
        }
        std::string why;
        if (!env.IsMap() || !env["spec"]) {
            refuse(plan, "", "--stdin-files reads {\"spec\": {...}, \"files\": {...}, \"renames\": [...]}");
            return emit(1);
        }
        if (env["files"] && !read_files_map(env["files"], resolved_root, unsaved, why)) {
            refuse(plan, "", "--stdin-files: " + why);
            return emit(1);
        }
        if (env["renames"] && env["renames"].IsSequence()) {
            for (const auto& rn : env["renames"]) {
                if (!rn.IsMap() || !rn["from"] || !rn["to"]) {
                    refuse(plan, "", "--stdin-files: each rename must be {\"from\": ..., \"to\": ...}");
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
            refuse(plan, "", fmt("not valid YAML/JSON: %s", e.what()));
            return emit(1);
        }
        ok = parse_spec_node(doc, block, structure, is_block, out);
    }

    if (!ok) {
        refuse(plan, out.path, out.problem);
        return emit(1);
    }

    Shown old_shown;
    std::string rel_file, file_text, why;
    if (!load_edit_target(resolved_root, target, unsaved, old_shown, rel_file, file_text, why)) {
        refuse(plan, "/file", why);
        return emit(1);
    }

    block.root = structure.root = root;
    block.edit_mode = structure.edit_mode = true;
    block.edit_file = structure.edit_file = rel_file;
    const int check_rc = is_block ? scaffold_block(block, false, out) : scaffold_struct_request(structure, false, out);
    if (check_rc != 0) {
        refuse(plan, out.path, out.problem);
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
                refuse(plan, "/file", fmt("refused to edit path outside project root: %s", ed.file.c_str()));
                return emit(1);
            }
            by_file[ed.file].push_back(ed);
        }
        for (const auto& cr : plan.creates) {
            if (!is_under_root(resolved_root, cr.file)) {
                refuse(plan, "/file", fmt("refused to create path outside project root: %s", cr.file.c_str()));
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
