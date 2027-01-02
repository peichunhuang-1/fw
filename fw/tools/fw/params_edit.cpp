// fw params edit: values written into a file of config/, with no graph that runs. What fw params set and commit do for
// one that does, and what the editor's form of a config file writes with.
#include "cli.hpp"
#include "edit_operations.hpp"
#include "fw/param_file.hpp"
#include "fw/runtime_dir.hpp"
#include "fw/yaml_edit.hpp"

namespace fw_cli {
namespace {
namespace yt = yaml_text;

struct ParamEdit {
    std::string key;                   // a JSON Pointer into the file
    std::optional<std::string> value;  // YAML flow text; none: the key goes out of the file
};

// The names on the way to a key. A key that is an item of a list has no name to take out
std::vector<std::string> names_of(const std::string& key) {
    std::vector<std::string> out;
    for (const auto& part : split(key.substr(1), '/')) {
        std::string name;
        for (std::size_t i = 0; i < part.size(); ++i) {
            const bool escape = part[i] == '~' && i + 1 < part.size();
            if (escape && part[i + 1] == '1') name += '/', ++i;
            else if (escape && part[i + 1] == '0') name += '~', ++i;
            else name += part[i];
        }
        out.push_back(name);
    }
    return out;
}

// The text without the key, and without the comments that are its own (yaml_text.hpp); as it is when it has no such
// key. What the file begins with is about the file: it stays when its first key goes
std::string without(const std::string& text, const std::string& key) {
    const yt::Doc d(text);
    const yt::Node* in = d.root();
    const yt::Node* named = nullptr;  // the key of the map that the last name is in
    const auto names = names_of(key);
    for (std::size_t i = 0; i < names.size(); ++i) {
        const yt::Pair* p = yt::pair_of(in, names[i]);
        if (!p) return text;
        if (i + 1 == names.size()) {
            yt::Splices cut = d.cut(*in, named, *p);
            if (in == d.root() && p == &in->pairs.front())
                for (auto& s : cut) s.start = std::max(s.start, d.line_start(p->key.start));
            return yt::spliced(text, std::move(cut));
        }
        named = &p->key;
        in = &p->value;
    }
    return text;
}

std::string edited(std::string text, const std::vector<ParamEdit>& edits, const std::string& file,
                   std::vector<std::string>* notes) {
    const yt::Form form(text);
    for (const auto& e : edits) {
        if (e.key.size() < 2 || e.key[0] != '/') throw EditError("'" + e.key + "' is no key: /<key>, or /<map>/<key>");
        text = e.value ? fw::edit_yaml(text, {{e.key, *e.value}}, file, notes) : without(text, e.key);
    }
    return form.back(text);
}

std::vector<ParamEdit> edits_of(const Json& in) {
    std::vector<ParamEdit> out;
    for (const auto& e : list_of(in, "edits")) {
        const Json& v = member(e, "value");
        if (!v.is_string() && !v.is_null())
            throw EditError("an edit is {\"key\": ..., \"value\": <YAML text> or null}");
        out.push_back({need_str(e, "key"), v.is_string() ? std::optional(v.get<std::string>()) : std::nullopt});
    }
    return out;
}

int answer() {  // the text and the edits on stdin, for a program that has the file open
    try {
        const auto in = parse_json(all_of_stdin());
        if (!in || !member(*in, "text").is_string())
            return edit_answer(Json{{"error", "stdin is {\"text\": ..., \"edits\": [{\"key\", \"value\"}]}"}});
        std::vector<std::string> notes;
        const std::string now = edited(need_str(*in, "text"), edits_of(*in), "the file", &notes);
        return edit_answer(Json{{"text", now}, {"notes", notes}});
    } catch (const std::exception& e) { return edit_answer(Json{{"error", e.what()}}); }
}
}  // namespace

int params_edit(int argc, char** argv) {
    const std::string command = "params edit";
    std::string root, runtime_dir, uri;
    std::vector<std::string> args;
    bool json = false;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--json") json = true;
        else if (a == "--root" && i + 1 < argc) root = argv[++i];
        else if (a == "--runtime-dir" && i + 1 < argc) runtime_dir = argv[++i];
        else if (a.empty() || a[0] == '-') return bad_argument(command, a);
        else if (uri.empty()) uri = a;
        else args.push_back(a);
    }
    if (json) return uri.empty() && args.empty() ? answer() : bad_usage(command, "--json takes everything on stdin");
    if (uri.empty() || args.empty())
        return bad_usage(command, "name the file, config://<file>, and what to write: <key>=<value>");
    static const std::string scheme = "config://";
    if (!starts_with(uri, scheme)) return edit_failed(command, "'" + uri + "' is not a config:// URI");
    const auto hash = uri.find('#');
    const std::string file = uri.substr(scheme.size(), hash == std::string::npos ? hash : hash - scheme.size());
    const std::string scope = hash == std::string::npos ? "" : uri.substr(hash + 1);
    if (!scope.empty() && scope[0] != '/')
        return bad_usage(command, "a part of a file is config://" + file + "#/<key>");
    const fs::path inside = fs::path(file).lexically_normal();
    if (file.empty() || inside.is_absolute() || *inside.begin() == "..")
        return edit_failed(command, "'" + uri + "' names no file of config/");
    std::vector<ParamEdit> edits;
    for (const auto& a : args) {
        const auto eq = a.find('=');
        if (eq == 0 || eq == std::string::npos) return bad_usage(command, "'" + a + "' is not <key>=<value>");
        std::string key = scope;
        if (a[0] != '/') key += '/';
        key += a.substr(0, eq);
        edits.push_back({key, eq + 1 == a.size() ? std::nullopt : std::optional(a.substr(eq + 1))});
    }
    root = root.empty() ? project_root_from(fs::current_path()) : fw::internal::folder_path(root).string();
    if (root.empty())
        return edit_failed(command, "no package.xml in this folder or above; run it in the project or give --root");
    const std::string rw_root = fw::resolve_runtime_dir(root, runtime_dir);
    try {
        std::string why;
        if (rw_root != root && (!fw::ensure_writable_runtime_dir(rw_root, why) ||
                                !fw::seed_runtime_file(root, rw_root, "config", file, why)))
            return edit_failed(command, why);
        const fs::path path = fs::path(rw_root) / "config" / inside;
        std::error_code ec;
        std::string text;
        const bool there = fs::exists(path, ec);
        if (there && !read_text(path, text)) return edit_failed(command, "cannot read " + path.string());
        std::vector<std::string> notes;
        const std::string now = edited(text, edits, path.string(), &notes);
        if (there && now == text) {
            std::printf("%s: nothing to change\n", path.string().c_str());
            return 0;
        }
        fs::create_directories(path.parent_path(), ec);
        if (const auto failed = write_text(path, now); !failed.empty()) return edit_failed(command, failed);
        for (const auto& n : notes) std::printf("note: %s\n", n.c_str());
        std::printf("%s: %s\n", path.string().c_str(), there ? "changed" : "written");
        return 0;
    } catch (const std::exception& e) { return edit_failed(command, e.what()); }
}
}  // namespace fw_cli
