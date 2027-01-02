// fw data.
#include "cli.hpp"

namespace fw_cli {
// ---- fw data: backups of data:// files; restore goes through fw_agent, which knows the boxes using them ----
int data(int argc, char** argv) {
    const std::string sub = argc > 0 ? argv[0] : "";
    if (sub != "backups" && sub != "restore")
        return bad_usage("data", argc > 0 ? "there is no '" + sub + "': backups or restore" : "backups or restore?");
    const std::string command = "data " + sub;
    std::string root, uri;
    std::optional<long> backup;
    bool json = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--root" && i + 1 < argc) root = argv[++i];
        else if (a == "--json" && sub == "backups") json = true;
        else if (a == "--backup" && sub == "restore" && i + 1 < argc) {
            std::int64_t n = 0;
            if (!fw::detail::parse_param(argv[++i], n) || n < 0)
                return bad_usage(command,
                                 std::string("--backup ") + argv[i] + ": it takes a number of fw data backups");
            backup = n;
        } else if (uri.empty() && !a.empty() && a[0] != '-') uri = a;
        else return bad_argument(command, a);
    }
    if (uri.empty()) return bad_usage(command, "name the file: data://<file>");
    if (sub == "restore" && !backup)
        return bad_usage(command, "say which with --backup <n> (fw data backups lists them)");
    if (uri.rfind("data://", 0) != 0 || uri.size() == 7) {
        std::fprintf(stderr, "fw data: '%s' is not a data:// URI\n", uri.c_str());
        return 1;
    }
    root = root.empty() ? project_root_from(fs::current_path()) : fw::internal::folder_path(root).string();
    if (root.empty()) {
        std::fprintf(stderr, "fw data: no package.xml in this folder or above; run it in the project or give --root\n");
        return 1;
    }
    const std::string path = fw::data::data_path(root, uri);
    std::string error;
    const auto r = agent_request(sub == "backups" ? "{\"op\":\"data_backups\",\"path\":" + fw::json_string(path) + "}"
                                                  : "{\"op\":\"data_restore\",\"path\":" + fw::json_string(path) +
                                                        ",\"backup\":" + std::to_string(*backup) + "}",
                                 error);
    if (!r || !bool_or(*r, "ok")) {
        std::fprintf(stderr, "fw data %s: %s\n", sub.c_str(), r ? str_or(*r, "error").c_str() : error.c_str());
        return 1;
    }
    if (sub == "restore") {
        std::printf("%s\n", need_str(*r, "note").c_str());
        return 0;
    }
    if (json) {
        Json list = Json::array();
        for (const auto& b : list_of(*r, "backups"))
            list.push_back(Json{{"name", need_str(b, "name")}, {"clean", need_bool(b, "clean")}});
        std::printf("%s\n", Json{{"fw_data_backups", 1}, {"file", path}, {"backups", list}}.dump().c_str());
        return 0;
    }
    std::size_t n = 0;
    for (const auto& b : list_of(*r, "backups"))  // newest first: the number restore takes
        std::printf("%zu  %s  %s\n", n++, need_str(b, "name").c_str(), need_bool(b, "clean") ? "clean" : "after_crash");
    if (n == 0) std::printf("no backups of %s\n", path.c_str());
    return 0;
}
}  // namespace fw_cli
