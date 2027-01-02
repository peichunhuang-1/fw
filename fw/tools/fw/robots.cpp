// fw robots root | list | migrate; diff and sync are in robots_sync.cpp
//
// Shared robot repositories live on the host at ~/<host_assets_rel>/robots (managed by fw_sim) and are mounted at
// /robots in fw's dev container:
//   fw robots root [--json] [--root <project>]     fixed paths, mount status, and devcontainer status
//   fw robots list [--json] [--root <project>]     robots available under the robots root, and the project's own
//   fw robots migrate [--root <project>]           update an older .devcontainer/devcontainer.json to the fixed mount
#include "cli.hpp"

#include "../../src/recording.hpp"
#include "../../src/robots_root.hpp"

namespace fw_cli {
namespace {

bool is_comment_line(const std::string& line) {
    const auto first = line.find_first_not_of(" \t");
    return first != std::string::npos && line.compare(first, 2, "//") == 0;
}

bool has_robots_target(const std::string& line, const std::string& target) {
    return line.find("target=" + target + ",") != std::string::npos ||
           line.find("target=" + target + "\"") != std::string::npos;
}

// The quoted strings of a JSONC line before a // comment: [begin, end) of each one's contents
std::vector<std::pair<std::size_t, std::size_t>> quoted_strings(const std::string& l) {
    std::vector<std::pair<std::size_t, std::size_t>> out;
    for (std::size_t i = 0; i < l.size(); ++i) {
        if (l.compare(i, 2, "//") == 0) break;
        if (l[i] != '"') continue;
        std::size_t j = i + 1;
        while (j < l.size() && l[j] != '"') j += l[j] == '\\' ? 2 : 1;
        if (j >= l.size()) break;
        out.emplace_back(i + 1, j);
        i = j;
    }
    return out;
}

// A mount entry (its string's contents) whose target is the robots root
bool is_robots_entry(const std::string& s, const std::string& target) {
    const std::string t = "target=" + target;
    return s.find(t + ",") != std::string::npos || ends_with(s, t);
}

std::string devcontainer_status(const std::string& root, fs::path& file_out) {
    if (root.empty()) return "none";
    file_out = fs::path(root) / ".devcontainer" / "devcontainer.json";
    std::ifstream in(file_out, std::ios::binary);
    if (!in) return "missing";
    std::string line;
    const std::string fixed_mount = "\"" + fw::internal::fixed_devcontainer_mount() + "\"";  // no option after it
    const std::string target = fw::sim_protocol::robots_root;
    bool compose = false;
    bool has_fixed = false;
    bool has_init = false;
    while (std::getline(in, line)) {
        if (is_comment_line(line)) continue;
        if (line.find("\"dockerComposeFile\"") != std::string::npos) compose = true;
        if (line.find(fixed_mount) != std::string::npos) has_fixed = true;
        if (line.find("\"initializeCommand\"") != std::string::npos) has_init = true;
    }
    if (compose) {
        const fs::path cf = fs::path(root) / ".devcontainer" / "compose.yaml";
        std::ifstream cin(cf, std::ios::binary);
        std::string cl;
        const std::string vol = std::string(fw::sim_protocol::host_assets_rel) + "/robots:" + target;
        while (cin && std::getline(cin, cl)) {
            const auto first = cl.find_first_not_of(" \t");
            if (first != std::string::npos && cl[first] == '#') continue;
            if (cl.find(vol + ":ro") != std::string::npos) return "legacy";  // fw robots sync writes there
            if (cl.find(vol) != std::string::npos) return "fixed";
        }
        return "compose";
    }
    if (has_fixed && has_init) return "fixed";
    return "legacy";
}

int robots_root_cmd(const std::string& root_arg, bool json) {
    const auto info = fw::internal::resolve_robots_root();
    const std::string target = fw::sim_protocol::robots_root;
    const std::string host_rel = std::string(fw::sim_protocol::host_assets_rel) + "/robots";
    const std::string host_display = fw::internal::fixed_host_robots_display();
    const std::string project = root_arg.empty() ? project_root_from(fs::current_path()) : project_root_from(root_arg);
    fs::path dc_file;
    const std::string dc_status = devcontainer_status(project, dc_file);

    if (json) {
        std::printf(
            "{\"fw_robots_root\":1,\"fixed\":true,\"host\":%s,\"host_rel\":%s,\"target\":%s,\"dir\":%s,"
            "\"status\":%s,\"available\":%s,\"in_container\":%s,\"devcontainer\":%s,\"file\":%s}\n",
            fw::json_string(host_display).c_str(), fw::json_string(host_rel).c_str(), fw::json_string(target).c_str(),
            fw::json_string(info.dir.string()).c_str(), fw::json_string(info.status).c_str(),
            info.available ? "true" : "false", info.in_container ? "true" : "false", fw::json_string(dc_status).c_str(),
            dc_file.empty() ? "null" : fw::json_string(dc_file.string()).c_str());
        return 0;
    }

    std::printf("robots root: %s (host: %s, managed by fw_sim)\n", target.c_str(), host_display.c_str());
    std::printf("  resolved:  %s (%s%s)\n", info.dir.string().c_str(), info.status.c_str(),
                info.available ? "" : ", not found");
    if (dc_status == "legacy")
        std::printf("  project:   %s uses an older mount; run 'fw robots migrate' and Rebuild Container\n",
                    dc_file.string().c_str());
    else if (dc_status == "compose")
        std::printf("  project:   %s uses compose; run 'fw robots migrate' to see the volume to add\n",
                    dc_file.string().c_str());
    else if (dc_status == "fixed") std::printf("  project:   %s (up to date)\n", dc_file.string().c_str());
    return 0;
}

int robots_list_cmd(const std::string& root_arg, bool json) {
    const auto info = fw::internal::resolve_robots_root();
    const std::string target = fw::sim_protocol::robots_root;

    struct Entry {
        std::string name;
        std::string path;
        bool valid = false;
        std::vector<std::string> errors;
        std::vector<std::string> warnings;
        std::size_t sensors = 0;
        std::size_t actuators = 0;
        std::size_t truth = 0;
        std::size_t hardware = 0;
        std::string git_commit;
        bool git_dirty = false;
    };
    std::vector<Entry> entries;
    const std::string project = project_root_from(root_arg.empty() ? fs::current_path() : fs::path(root_arg));
    const auto own = own_robots(project);

    std::error_code ec;
    if (info.available) {
        std::vector<fs::path> dirs;
        for (const auto& de : fs::directory_iterator(info.dir, ec)) {
            if (!de.is_directory(ec)) continue;
            const std::string fname = de.path().filename().string();
            if (fname.empty() || fname[0] == '.') continue;
            dirs.push_back(de.path());
        }
        std::sort(dirs.begin(), dirs.end());
        for (const auto& d : dirs) {
            Entry e;
            e.name = d.filename().string();
            e.path = (fs::path(target) / e.name).string();
            const fs::path yaml = d / "robot.yaml";
            if (!fs::is_regular_file(yaml, ec)) {
                e.errors.push_back("no robot.yaml in folder");
            } else {
                auto rf = fw::parse_robot_file(yaml.string());
                if (!rf.robot) {
                    e.errors = std::move(rf.errors);
                } else {
                    if (rf.robot->name != e.name) {
                        e.errors.push_back("folder '" + e.name + "' holds robot.yaml name '" + rf.robot->name + "'");
                    } else {
                        e.valid = true;
                    }
                    for (const auto& d : rf.diagnostics) e.warnings.push_back(d.message);
                    for (const auto& [rname, res] : rf.robot->resources) {
                        (void)rname;
                        if (res.actuator) ++e.actuators;
                        else if (res.kind == "truth") ++e.truth;
                        else if (res.kind != "camera_info") ++e.sensors;
                    }
                    e.hardware = rf.robot->hardware.size();
                }
            }
            e.git_commit = fw::internal::git_commit(d.string(), &e.git_dirty);
            entries.push_back(std::move(e));
        }
    }

    if (json) {
        std::ostringstream out;
        out << "{\"fw_robots_list\":1,\"target\":" << fw::json_string(target)
            << ",\"dir\":" << fw::json_string(info.dir.string()) << ",\"status\":" << fw::json_string(info.status)
            << ",\"available\":" << (info.available ? "true" : "false") << ",\"robots\":[";
        for (std::size_t i = 0; i < entries.size(); ++i) {
            const auto& e = entries[i];
            if (i) out << ",";
            out << "{\"name\":" << fw::json_string(e.name) << ",\"path\":" << fw::json_string(e.path)
                << ",\"valid\":" << (e.valid ? "true" : "false") << ",\"errors\":" << strings_json(e.errors)
                << ",\"warnings\":" << strings_json(e.warnings) << ",\"sensors\":" << e.sensors
                << ",\"actuators\":" << e.actuators << ",\"truth\":" << e.truth << ",\"hardware\":" << e.hardware
                << ",\"git_commit\":" << (e.git_commit.empty() ? "null" : fw::json_string(e.git_commit))
                << ",\"git_dirty\":" << (e.git_dirty ? "true" : "false") << "}";
        }
        out << "],\"project\":[";
        for (std::size_t i = 0; i < own.size(); ++i) {
            const auto s = shared_of(own[i]);
            out << (i ? "," : "") << "{\"name\":" << fw::json_string(own[i].name)
                << ",\"folder\":" << fw::json_string(own[i].folder.string())
                << ",\"state\":" << fw::json_string(fw::internal::to_string(s.state))
                << ",\"differences\":" << s.differences.size() << ",\"why\":" << fw::json_string(s.why) << "}";
        }
        out << "]}\n";
        std::printf("%s", out.str().c_str());
        return 0;
    }

    const auto print_shared = [&] {
        if (!info.available) {
            if (info.in_container && info.status == "unmounted")
                std::printf("%s is not mounted in this container (run 'fw robots migrate' and Rebuild Container)\n",
                            target.c_str());
            else
                std::printf("no robots folder at %s (manage robots with fw_sim; host folder: %s)\n",
                            info.dir.string().c_str(), fw::internal::fixed_host_robots_display().c_str());
            return;
        }
        if (entries.empty()) {
            std::printf("no robots under %s (clone or import robots with fw_sim)\n", info.dir.string().c_str());
            return;
        }
        for (const auto& e : entries) {
            const std::string sha = e.git_commit.empty() ? "-" : e.git_commit.substr(0, 7) + (e.git_dirty ? "*" : "");
            if (e.valid) {
                std::printf("%-20s  %-10s  %zu sensor(s), %zu actuator(s), %zu hardware\n", e.name.c_str(), sha.c_str(),
                            e.sensors, e.actuators, e.hardware);
                for (const auto& w : e.warnings) std::printf("  warning: %s\n", w.c_str());
            } else {
                std::printf("%-20s  %-10s  INVALID: %s\n", e.name.c_str(), sha.c_str(),
                            e.errors.empty() ? "invalid robot.yaml" : e.errors[0].c_str());
            }
        }
    };
    print_shared();
    if (!own.empty()) std::printf("the project's own, against the shared robot of its name:\n");
    for (const auto& o : own) {
        const auto s = shared_of(o);
        using State = fw::internal::SharedRobot::State;
        const std::string name = o.name.empty() ? o.folder.filename().string() : o.name;
        std::string said = "the same";
        if (s.state == State::different)
            said = std::to_string(s.differences.size()) + " difference(s): fw robots diff " + name;
        else if (s.state == State::not_shared) said = "not shared yet: fw robots sync " + name + " --to-shared";
        else if (s.state == State::unknown) said = "cannot be compared: " + s.why;
        std::printf("%-20s  %s\n", name.c_str(), said.c_str());
    }
    return 0;
}

int robots_migrate_cmd(const std::string& root_arg) {
    const std::string target = fw::sim_protocol::robots_root;
    const std::string root = root_arg.empty() ? project_root_from(fs::current_path()) : project_root_from(root_arg);
    if (root.empty()) {
        std::fprintf(
            stderr,
            "fw robots migrate: no package.xml in this folder or above; run it in the project or give --root\n");
        return 1;
    }
    const fs::path file = fs::path(root) / ".devcontainer" / "devcontainer.json";
    std::string text;
    {
        std::ifstream in(file, std::ios::binary);
        if (!in) {
            std::fprintf(stderr, "fw robots migrate: %s cannot be read (fw new writes it)\n", file.string().c_str());
            return 1;
        }
        std::stringstream ss;
        ss << in.rdbuf();
        text = ss.str();
    }

    const bool crlf = text.find("\r\n") != std::string::npos;
    std::vector<std::string> lines;
    {
        std::stringstream ss(text);
        for (std::string l; std::getline(ss, l);) {
            if (!l.empty() && l.back() == '\r') l.pop_back();
            lines.push_back(std::move(l));
        }
    }

    // Edits in place, line by line, so that the file keeps its comments, its other mounts and its layout: the /robots
    // entry is replaced where it is, else the entry goes into the mounts array there is, else a mounts key (and the
    // initializeCommand) goes in after the opening brace, where a trailing comma is always valid
    const std::string fixed_mount = fw::internal::fixed_devcontainer_mount();
    const std::string init_command = json_string(fw::internal::fixed_devcontainer_init_command());
    constexpr std::size_t kNone = std::string::npos;
    bool is_compose = false, has_fixed_mount = false, has_init = false;
    std::size_t open_brace = kNone, mounts_key = kNone, legacy_comment = kNone;
    std::size_t entry_line = kNone, entry_begin = 0, entry_end = 0;  // the active /robots entry: its line, its contents
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const auto& l = lines[i];
        if (is_comment_line(l)) {
            if (l.find("\"mounts\"") != std::string::npos && has_robots_target(l, target)) legacy_comment = i;
            continue;
        }
        const auto first = l.find_first_not_of(" \t");
        if (open_brace == kNone && first != std::string::npos && l[first] == '{') open_brace = i;
        for (const auto& [b, e] : quoted_strings(l)) {
            const std::string s = l.substr(b, e - b);
            const bool key = l.find_first_not_of(" \t", e + 1) != kNone && l[l.find_first_not_of(" \t", e + 1)] == ':';
            if (key && s == "dockerComposeFile") is_compose = true;
            if (key && s == "initializeCommand") has_init = true;
            if (key && s == "mounts") mounts_key = i;
            if (!key && is_robots_entry(s, target)) {
                if (s == fixed_mount) has_fixed_mount = true;
                entry_line = i, entry_begin = b, entry_end = e;
            }
        }
    }

    if (is_compose) {
        fs::path dc_file;
        if (devcontainer_status(root, dc_file) == "fixed") {
            std::printf("fw robots migrate: %s (compose) already mounts %s\n", file.string().c_str(), target.c_str());
            return 0;
        }
        std::fprintf(
            stderr,
            "fw robots migrate: %s uses dockerComposeFile; have this in .devcontainer/compose.yaml under volumes:\n"
            "      - ${HOME}/%s/robots:%s\n"
            "  and ensure the host folders exist in your initializeCommand:\n"
            "      mkdir -p \"$HOME/%s/robots\" \"$HOME/%s/worlds\" && chmod o+rx \"$HOME/%s/robots\" \"$HOME/%s/worlds\"\n",
            file.string().c_str(), fw::sim_protocol::host_assets_rel, target.c_str(), fw::sim_protocol::host_assets_rel,
            fw::sim_protocol::host_assets_rel, fw::sim_protocol::host_assets_rel, fw::sim_protocol::host_assets_rel);
        return 1;
    }

    if (has_fixed_mount && has_init) {
        std::printf("fw robots migrate: %s is already up to date (%s -> %s)\n", file.string().c_str(),
                    fw::internal::fixed_host_robots_display().c_str(), target.c_str());
        return 0;
    }
    if (open_brace == kNone) {
        std::fprintf(stderr, "fw robots migrate: %s is not a JSON object\n", file.string().c_str());
        return 1;
    }

    std::string old_source;  // the host folder the project mounted before, when it was another
    const std::string quoted_mount = "\"" + fixed_mount + "\"";
    const std::string mount_comment = "// The robots this machine's projects and simulated worlds share, at " + target +
                                      "; fw writes there only in fw robots sync.";
    if (!has_fixed_mount) {
        if (entry_line != kNone) {
            auto& l = lines[entry_line];
            const std::string old = l.substr(entry_begin, entry_end - entry_begin);
            if (const auto s = old.find("source="); s != kNone)
                old_source = old.substr(s + 7, old.find(',', s) - s - 7);
            l.replace(entry_begin, entry_end - entry_begin, fixed_mount);
            // and the comment fw new 0.3 wrote above its mount, which said that fw only reads it
            for (std::size_t k = entry_line; k-- > 0 && entry_line - k <= 3;)
                if (is_comment_line(lines[k]) &&
                    lines[k].find("Shared robot repositories (plan 2026-12-20): read-only at") != kNone)
                    lines[k] = lines[k].substr(0, lines[k].find_first_not_of(" \t")) + mount_comment;
        } else if (mounts_key != kNone) {
            // Find the opening '[' of the mounts array on mounts_key's line or on a following non-blank/comment line
            std::size_t bracket_line = mounts_key;
            auto bracket = lines[mounts_key].find('[', lines[mounts_key].find("\"mounts\""));
            if (bracket == kNone) {
                for (std::size_t j = mounts_key + 1; j < lines.size(); ++j) {
                    const auto f = lines[j].find_first_not_of(" \t");
                    if (f == kNone || is_comment_line(lines[j])) continue;
                    if (lines[j][f] == '[') {
                        bracket_line = j;
                        bracket = f;
                    }
                    break;
                }
            }
            if (bracket == kNone) {
                std::fprintf(stderr,
                             "fw robots migrate: %s: the mounts array does not open after its key; add %s to "
                             "it by hand\n",
                             file.string().c_str(), quoted_mount.c_str());
                return 1;
            }
            auto& l = lines[bracket_line];
            const auto next = l.find_first_not_of(" \t", bracket + 1);
            if (next != kNone && l[next] == ']') {
                l.insert(bracket + 1, quoted_mount);  // "mounts": []
            } else if (next != kNone && l.compare(next, 2, "//") != 0) {
                l.insert(bracket + 1, quoted_mount + ", ");  // "mounts": ["a", "b"]
            } else {
                // One entry a line: a line of its own after the opening '[', with a comma unless the array is empty
                std::size_t j = bracket_line + 1;
                while (j < lines.size() && (lines[j].find_first_not_of(" \t") == kNone || is_comment_line(lines[j])))
                    ++j;
                const bool empty = j < lines.size() && lines[j][lines[j].find_first_not_of(" \t")] == ']';
                const std::string indent = l.substr(0, l.find_first_not_of(" \t")) + "  ";
                lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(bracket_line + 1),
                             indent + quoted_mount + (empty ? "" : ","));
            }
        } else if (legacy_comment != kNone) {
            // The commented-out line fw new wrote before: it becomes the mount
            auto& l = lines[legacy_comment];
            const std::string indent = l.substr(0, l.find_first_not_of(" \t"));
            l = indent + "\"mounts\": [" + quoted_mount + "],";
            // and the comment fw new wrote above it, which said to set the root with fw robots root <host folder>
            std::size_t above = legacy_comment;
            while (above > 0 && is_comment_line(lines[above - 1])) --above;
            bool stale = false;
            for (std::size_t k = above; k < legacy_comment; ++k)
                stale = stale || lines[k].find("fw robots root <host folder>") != kNone;
            if (stale) {
                lines.erase(lines.begin() + static_cast<std::ptrdiff_t>(above),
                            lines.begin() + static_cast<std::ptrdiff_t>(legacy_comment));
                lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(above), indent + mount_comment);
            }
        } else {
            lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(open_brace + 1),
                         "  \"mounts\": [" + quoted_mount + "],");
        }
    }
    if (!has_init)
        lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(open_brace + 1),
                     "  \"initializeCommand\": " + init_command + ",");

    std::string out;
    for (const auto& l : lines) out += l + (crlf ? "\r\n" : "\n");
    if (const auto why = write_text(file, out); !why.empty()) {
        std::fprintf(stderr, "fw robots migrate: %s\n", why.c_str());
        return 1;
    }
    std::printf("fw robots migrate: updated %s (%s -> %s); run Dev Containers: Rebuild Container\n",
                file.string().c_str(), fw::internal::fixed_host_robots_display().c_str(), target.c_str());
    if (has_init)
        std::printf(
            "fw robots migrate: note: kept your existing initializeCommand; make sure it creates ~/%s/{robots,worlds}\n",
            fw::sim_protocol::host_assets_rel);
    if (!old_source.empty() && old_source != fw::internal::fixed_host_robots_display() &&
        old_source.find('<') == kNone && old_source.find("${localEnv:HOME}/") != 0)
        std::printf(
            "fw robots migrate: note: %s is no longer mounted; bring its robots into %s with fw sim's Import "
            "(or copy each robot's folder there)\n",
            old_source.c_str(), fw::internal::fixed_host_robots_display().c_str());
    return 0;
}

}  // namespace

int robots(int argc, char** argv) {
    const std::string sub = argc > 0 ? argv[0] : "", command = "robots " + sub;
    if (sub == "diff") return robots_diff(argc - 1, argv + 1);
    if (sub == "sync") return robots_sync(argc - 1, argv + 1);
    if (sub != "root" && sub != "list" && sub != "migrate")
        return bad_usage("robots", argc > 0 ? "there is no '" + sub + "': root, list, diff, sync or migrate"
                                            : "root, list, diff, sync or migrate?");
    std::string root, extra;
    bool json = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--root" && i + 1 < argc) root = argv[++i];
        else if (a == "--json" && sub != "migrate") json = true;
        else if (sub == "root" && extra.empty() && !a.empty() && a[0] != '-') extra = a;
        else return bad_argument(command, a);
    }
    if (sub == "root") {
        if (!extra.empty()) {
            std::fprintf(stderr,
                         "fw robots root: custom host folders are no longer set per project; shared robots live at %s "
                         "(mounted at %s, managed by fw_sim). Run 'fw robots migrate' to update an older "
                         ".devcontainer/devcontainer.json\n",
                         fw::internal::fixed_host_robots_display().c_str(), fw::sim_protocol::robots_root);
            return 1;
        }
        return robots_root_cmd(root, json);
    }
    return sub == "list" ? robots_list_cmd(root, json) : robots_migrate_cmd(root);
}

}  // namespace fw_cli
