// fw params.
#include "cli.hpp"
#include "fw/runtime_dir.hpp"

namespace fw_cli {
namespace {
// fw_agent's answer to a set, said; its exit code. committed_to: where fw params commit writes the value
int print_set(const std::optional<Json>& answer, const std::string& error, const std::string& uri,
              const std::string& value, const char* committed_to) {
    if (!answer) {
        std::fprintf(stderr, "fw params set: %s\n", error.c_str());
        return 1;
    }
    const Json& r = *answer;
    if (!need_bool(r, "ok")) {
        if (has(r, "error")) std::fprintf(stderr, "fw params set: %s\n", need_str(r, "error").c_str());
        for (const auto& e : list_of(r, "errors"))
            std::fprintf(stderr, "fw params set: %s\n", e.get<std::string>().c_str());
        return 1;
    }
    const std::string group = need_str(r, "group");
    std::printf("%s = %s: applied, pending (group '%s'); ", uri.c_str(), value.c_str(),
                group.empty() ? "(default)" : group.c_str());
    if (need_bool(r, "persist")) std::printf("fw params commit writes it to %s\n", committed_to);
    else std::printf("PERSIST(never): never written to the file\n");
    return 0;
}
}  // namespace

int params(int argc, char** argv) {
    const std::string sub = argc > 0 ? argv[0] : "", command = "params " + sub;
    if (sub == "edit") return params_edit(argc - 1, argv + 1);
    if (sub != "set" && sub != "diff" && sub != "commit" && sub != "discard")
        return bad_usage("params", argc > 0 ? "there is no '" + sub + "': set, diff, commit, discard or edit"
                                            : "set, diff, commit, discard or edit?");
    std::string root, group, runtime_dir;
    std::vector<std::string> rest;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--root" && i + 1 < argc) root = argv[++i];
        else if (a == "--group" && sub != "set" && i + 1 < argc) group = argv[++i];
        else if (a == "--runtime-dir" && i + 1 < argc) runtime_dir = argv[++i];
        else if (sub == "set" ? rest.size() == 1 || (rest.empty() && !starts_with(a, "-"))  // a value may be -0.5
                              : rest.empty() && !starts_with(a, "-"))
            rest.push_back(a);
        else return bad_argument(command, a);
    }
    if (sub == "set" && rest.size() != 2)
        return bad_usage(command, "name the parameter, config://<file>#/<key>, and its value");
    if (root.empty()) root = project_root_from(fs::current_path());
    else root = fw::internal::folder_path(root).string();
    if (root.empty()) {
        std::fprintf(stderr,
                     "fw params: no package.xml in this folder or above; run it in the project or give --root\n");
        return 1;
    }
    const std::string rw_root = fw::resolve_runtime_dir(root, runtime_dir);
    std::string file, scope;  // config://<file>[#<scope>]
    std::string instance;     // <instance>:config://...: a sub-graph instance's file, set in its overrides
    auto parse_uri = [&](std::string u) {
        if (const auto c = u.find(":config://"); c != std::string::npos && c > 0) {
            instance = u.substr(0, c);
            u = u.substr(c + 1);
        }
        if (u.rfind("robot://", 0) == 0) {
            std::fprintf(stderr,
                         "fw params: '%s': robot:// is read-only: a robot's hardware is changed in its robot.yaml\n",
                         u.c_str());
            return false;
        }
        if (u.rfind("config://", 0) != 0) {
            std::fprintf(stderr, "fw params: '%s' is not a config:// URI\n", u.c_str());
            return false;
        }
        const std::string r = u.substr(9);
        const auto h = r.find('#');
        file = r.substr(0, h);
        scope = h == std::string::npos ? "" : r.substr(h + 1);
        if (file.empty()) std::fprintf(stderr, "fw params: '%s' names no file: config://<file>\n", u.c_str());
        return !file.empty();
    };
    const std::string base = "\"root\":" + fw::json_string(rw_root);
    std::string error;
    if (sub == "set") {
        if (!parse_uri(rest[0])) return 2;
        if (scope.empty() || scope[0] != '/') {
            std::fprintf(stderr, "fw params set: name the key with #/... (config://%s#/key)\n", file.c_str());
            return 2;
        }
        if (!instance.empty()) {  // fw_agent finds the instance's overrides file and the key in it
            const auto r = agent_request(
                "{\"op\":\"set\"," + base + ",\"path\":\"\",\"instance\":" + fw::json_string(instance) +
                    ",\"file\":" + fw::json_string("config://" + file) + ",\"key\":" + fw::json_string(scope) +
                    ",\"value\":" + fw::json_string(rest[1]) + "}",
                error);
            return print_set(r, error, rest[0], rest[1], "the instance's overrides file");
        }
        if (rw_root != root) {
            std::string rt_err;
            if (!fw::ensure_writable_runtime_dir(rw_root, rt_err) ||
                !fw::seed_runtime_file(root, rw_root, "config", file, rt_err)) {
                std::fprintf(stderr, "fw params set: %s\n", rt_err.c_str());
                return 1;
            }
        }
        const std::string path = (fs::path(rw_root) / "config" / file).string();
        const auto r = agent_request("{\"op\":\"set\"," + base + ",\"path\":" + fw::json_string(path) + ",\"key\":" +
                                         fw::json_string(scope) + ",\"value\":" + fw::json_string(rest[1]) + "}",
                                     error);
        return print_set(r, error, rest[0], rest[1], "the file");
    }
    if (!rest.empty() && !parse_uri(rest[0])) return 2;
    if (!instance.empty()) {
        std::fprintf(stderr,
                     "fw params %s: name the overrides file itself (config://<file>.yaml); an instance's changes are "
                     "pending there\n",
                     sub.c_str());
        return 2;
    }
    const std::string req = "{\"op\":" + fw::json_string(sub) + "," + base + ",\"file\":" + fw::json_string(file) +
                            ",\"scope\":" + fw::json_string(scope) + ",\"group\":" + fw::json_string(group) + "}";
    const auto answer = agent_request(req, error);
    if (!answer) {
        std::fprintf(stderr, "fw params %s: %s\n", sub.c_str(), error.c_str());
        return 1;
    }
    const Json& r = *answer;
    if (has(r, "error")) {
        std::fprintf(stderr, "fw params %s: %s\n", sub.c_str(), need_str(r, "error").c_str());
        return 1;
    }
    if (sub == "diff") {
        if (member(r, "lines").size() == 0) std::printf("no pending changes\n");
        std::string last;
        for (const auto& l : list_of(r, "lines")) {
            const std::string w = where_of(l);
            if (w != last) std::printf("%s\n", w.c_str());
            last = w;
            std::printf("  %s: %s -> %s", need_str(l, "key").c_str(),
                        member(l, "now").is_null() ? "(not in the file)" : need_str(l, "now").c_str(),
                        need_str(l, "value").c_str());
            if (need_bool(l, "conflict")) std::printf("   CONFLICT: the file changed since this was set");
            if (!need_bool(l, "persist")) std::printf("   (PERSIST(never): not saved)");
            if (has(l, "applied") && !need_bool(l, "applied"))
                std::printf("   (proposed by an algorithm: takes effect when committed)");
            std::printf("\n");
        }
        return 0;
    }
    if (sub == "commit") {
        for (const auto& l : list_of(r, "written"))
            std::printf("written: config/%s %s = %s\n", need_str(l, "file").c_str(), need_str(l, "key").c_str(),
                        need_str(l, "value").c_str());
        for (const auto& n : list_of(r, "notes")) std::printf("note: %s\n", n.get<std::string>().c_str());
        for (const auto& e : list_of(r, "refused"))
            std::fprintf(stderr, "not committed: %s\n", e.get<std::string>().c_str());
        if (member(r, "written").size() == 0 && member(r, "refused").size() == 0) std::printf("nothing to commit\n");
        return member(r, "refused").size() == 0 ? 0 : 1;
    }
    for (const auto& l : list_of(r, "lines"))
        std::printf("discarded: config/%s %s (%s)\n", need_str(l, "file").c_str(), need_str(l, "key").c_str(),
                    need_str(l, "value").c_str());
    if (member(r, "lines").size() == 0) std::printf("nothing to discard\n");
    return 0;
}
}  // namespace fw_cli
