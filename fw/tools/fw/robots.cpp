// fw robots root.
#include "cli.hpp"

namespace fw_cli {
namespace {
// ---- fw robots root (plan isaac-sim D10): the host folder of the robot repositories, at /robots ----
// The project's .devcontainer/devcontainer.json gets (or changes) its one mount of that folder; the container sees it
// after a Rebuild Container.
// The source of a devcontainer.json mount at target, its fields in any order ("source=<folder>,target=/robots,
// type=bind,readonly"); "" when the line has none
std::string mount_source(const std::string& line, const std::string& target) {
    const auto t = line.find("target=" + target);
    if (t == std::string::npos) return {};
    const auto open = line.rfind('"', t), close = line.find('"', t);
    const auto from = open == std::string::npos ? 0 : open + 1;
    std::stringstream item(line.substr(from, close == std::string::npos ? std::string::npos : close - from));
    for (std::string field; std::getline(item, field, ',');)
        if (field.rfind("source=", 0) == 0) return field.substr(7);
    return {};
}
}  // namespace

int robots(int argc, char** argv) {
    const std::string target = fw::sim_protocol::robots_root;
    if (argc < 1 || std::strcmp(argv[0], "root") != 0) {
        std::fprintf(stderr, "usage: fw robots root [<host folder> | --json] [--root <project>]   (no folder: shows the one set)\n");
        return 2;
    }
    std::string host, root;
    bool json = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--root" && i + 1 < argc) root = argv[++i];
        else if (a == "--json") json = true;
        else if (host.empty() && !a.empty() && a[0] != '-') host = a;
        else return usage();
    }
    if (json && !host.empty()) return usage();  // --json shows the one set
    root = root.empty() ? project_root_from(fs::current_path()) : project_root_from(root);
    if (root.empty()) {
        std::fprintf(stderr, "fw robots root: no package.xml in this folder or above; run it in the project or give --root\n");
        return 1;
    }
    const fs::path file = fs::path(root) / ".devcontainer" / "devcontainer.json";
    std::string text;
    {
        std::ifstream in(file, std::ios::binary);
        if (!in) {
            std::fprintf(stderr, "fw robots root: %s cannot be read (fw new writes it)\n", file.string().c_str());
            return 1;
        }
        std::stringstream ss;
        ss << in.rdbuf();
        text = ss.str();
    }
    // The line of the mount at the robots root, written or commented out
    std::vector<std::string> lines;
    {
        std::stringstream ss(text);
        for (std::string l; std::getline(ss, l);) lines.push_back(l);
    }
    std::size_t at = lines.size();
    for (std::size_t i = 0; i < lines.size(); ++i)
        if (lines[i].find("target=" + target + ",") != std::string::npos || lines[i].find("target=" + target + "\"") != std::string::npos)
            at = i;
    if (host.empty()) {
        const bool written = at < lines.size() && lines[at].find_first_not_of(" \t") != lines[at].find("//");
        const std::string source = written ? mount_source(lines[at], target) : std::string();
        if (json) {  // the editor's robot node (Set robots root…)
            std::printf("{\"fw_robots_root\":1,\"host\":%s,\"target\":%s,\"file\":%s}\n",
                        source.empty() ? "null" : fw::json_string(source).c_str(), fw::json_string(target).c_str(),
                        fw::json_string(file.string()).c_str());
            return 0;
        }
        if (source.empty()) {
            std::printf("no robots root is set in %s; fw robots root <host folder> sets it\n", file.string().c_str());
            return 0;
        }
        std::printf("%s\n", source.c_str());
        return 0;
    }
    if (host.find_first_of(",\"") != std::string::npos) {
        std::fprintf(stderr, "fw robots root: the folder's path cannot contain ',' or '\"' (a mount is written source=...,target=...)\n");
        return 1;
    }
    const std::string mount = "source=" + host + ",target=" + target + ",type=bind,readonly";
    if (at < lines.size()) {
        const std::string indent = lines[at].substr(0, lines[at].find_first_not_of(" \t"));
        const bool own_line = lines[at].find("\"mounts\"") == std::string::npos;  // an item of a mounts list of its own
        lines[at] = own_line ? indent + "\"" + mount + "\"" + (lines[at].find_last_of(',') > lines[at].find("readonly") ? "," : "")
                             : indent + "\"mounts\": [\"" + mount + "\"],";
    } else {  // not the file fw new writes: said, not guessed
        std::fprintf(stderr, "fw robots root: %s has no mount at %s to set; add this to it (a key of the top object):\n"
                             "  \"mounts\": [\"%s\"],\n", file.string().c_str(), target.c_str(), mount.c_str());
        return 1;
    }
    std::string out;
    for (const auto& l : lines) out += l + "\n";
    std::ofstream o(file, std::ios::binary | std::ios::trunc);
    if (!(o << out).flush()) {
        std::fprintf(stderr, "fw robots root: cannot write %s\n", file.string().c_str());
        return 1;
    }
    std::printf("fw robots root: %s is mounted at %s after Rebuild Container (%s)\n", host.c_str(), target.c_str(),
                file.string().c_str());
    if (!fs::is_directory(host))
        std::printf("fw robots root: %s is not a folder here: it is the host's path; check it on the host\n", host.c_str());
    return 0;
}
}  // namespace fw_cli
