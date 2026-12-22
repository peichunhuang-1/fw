// fw data.
#include "cli.hpp"

namespace fw_cli {
// ---- fw data: backups of data:// files; restore goes through fw_agent, which knows the boxes using them ----
int data(int argc, char** argv) {
    if (argc < 1) return usage();
    const std::string sub = argv[0];
    std::string root, uri;
    std::optional<long> backup;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--root" && i + 1 < argc) root = argv[++i];
        else if (a == "--backup" && i + 1 < argc) backup = std::strtol(argv[++i], nullptr, 10);
        else if (uri.empty()) uri = a;
        else return usage();
    }
    if ((sub != "backups" && sub != "restore") || uri.empty() || (sub == "restore") != backup.has_value() ||
        (backup && *backup < 0))
        return usage();
    if (uri.rfind("data://", 0) != 0 || uri.size() == 7) {
        std::fprintf(stderr, "fw data: '%s' is not a data:// URI\n", uri.c_str());
        return 1;
    }
    root = root.empty() ? project_root_from(fs::current_path()) : fs::absolute(root).lexically_normal().string();
    if (root.empty()) {
        std::fprintf(stderr, "fw data: no package.xml in this folder or above; run it in the project or give --root\n");
        return 1;
    }
    const std::string path = fw::data::data_path(root, uri);
    std::string error;
    const YAML::Node r = agent_request(sub == "backups"
                                           ? "{\"op\":\"data_backups\",\"path\":" + fw::json_string(path) + "}"
                                           : "{\"op\":\"data_restore\",\"path\":" + fw::json_string(path) +
                                                 ",\"backup\":" + std::to_string(*backup) + "}",
                                       error);
    if (!error.empty() || !r["ok"] || !r["ok"].as<bool>()) {
        std::fprintf(stderr, "fw data %s: %s\n", sub.c_str(),
                     error.empty() ? r["error"].as<std::string>().c_str() : error.c_str());
        return 1;
    }
    if (sub == "restore") {
        std::printf("%s\n", r["note"].as<std::string>().c_str());
        return 0;
    }
    std::size_t n = 0;
    for (const auto& b : r["backups"])  // newest first: the number restore takes
        std::printf("%zu  %s  %s\n", n++, b["name"].as<std::string>().c_str(),
                    b["clean"].as<bool>() ? "clean" : "after_crash");
    if (n == 0) std::printf("no backups of %s\n", path.c_str());
    return 0;
}
}  // namespace fw_cli
