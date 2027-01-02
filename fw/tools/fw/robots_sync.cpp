// fw robots diff | sync: a project's own robot (robots/<name>/) and the shared one of its name in the robots root,
// which the simulated world reads. diff says whether they are the same robot and where not; sync makes one of the two
// folders the other's copy.
//
// A sync never touches git's own files, never deletes a file, and writes over a file only when what is in it can be
// had again: it is committed, or fw wrote it in an earlier sync (fw-synced.json in the repository's .git says so).
#include "cli.hpp"

#include "../../src/robots_root.hpp"
#include "../../src/run_exec.hpp"
#include "../../src/sha256.hpp"

namespace fw_cli {
namespace {

using fw::internal::RobotDifference;
using fw::internal::SharedRobot;

constexpr const char* kRecord = "fw-synced.json";

bool same_bytes(const fs::path& a, const fs::path& b) {
    std::error_code ec;
    if (fs::file_size(a, ec) != fs::file_size(b, ec) || ec) return false;
    std::string x, y;
    return read_text(a, x) && read_text(b, y) && x == y;
}

std::string sha_of(const fs::path& file) {
    std::string bytes;
    return read_text(file, bytes) ? fw::internal::sha256_hex(bytes) : std::string();
}

// The files of a robot's folder, relative to it and in order; git's own (.git, .gitattributes, .gitignore) are each
// side's. A linked file is the file it names; why is set for what cannot be copied.
std::set<std::string> files_of(const fs::path& folder, std::string& why) {
    std::set<std::string> out;
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(folder, ec); !ec && it != fs::recursive_directory_iterator();
         it.increment(ec)) {
        if (starts_with(it->path().filename().string(), ".git")) {
            it.disable_recursion_pending();
            continue;
        }
        if (it->is_directory(ec) && !it->is_symlink(ec)) continue;
        if (!it->is_regular_file(ec)) {
            why = it->path().string() + " is neither a file nor a folder of its own: it cannot be copied";
            return out;
        }
        out.insert(it->path().lexically_relative(folder).generic_string());
    }
    if (ec) why = folder.string() + " cannot be read: " + ec.message();
    return out;
}

OwnRobot own_robot(const fs::path& folder) {
    OwnRobot o;
    o.folder = folder.lexically_normal();
    auto r = fw::parse_robot_file((folder / "robot.yaml").string());
    if (r.robot) o.name = r.robot->name;
    else o.errors = std::move(r.errors);
    return o;
}

// The project's robot `what` means: one's name, or a folder with a robot.yaml. None: why, when that is an error, or
// empty for a name the project does not have.
std::optional<OwnRobot> find_own(const std::string& root, const std::string& what, std::string& why) {
    std::error_code ec;
    if (what.find('/') != std::string::npos || what == ".") {
        fs::path folder = fs::absolute(what, ec).lexically_normal();
        if (!folder.has_filename()) folder = folder.parent_path();
        if (!fs::is_regular_file(folder / "robot.yaml", ec)) {
            why = folder.string() + " has no robot.yaml";
            return std::nullopt;
        }
        return own_robot(folder);
    }
    std::optional<OwnRobot> found;
    for (auto& o : own_robots(root)) {
        if (o.name != what && !(o.name.empty() && o.folder.filename() == what)) continue;
        if (found) {
            why = "the project has two robots named " + what + ": " + found->folder.string() + " and " +
                  o.folder.string() + "; name the folder";
            return std::nullopt;
        }
        found = std::move(o);
    }
    return found;
}

// The files the two folders do not have alike, byte for byte: more than what makes them another robot (a mesh, a
// comment in robot.yaml)
std::vector<std::string> other_files(const fs::path& a, const fs::path& b) {
    std::string why;
    const auto x = files_of(a, why), y = files_of(b, why);
    std::set<std::string> out;
    for (const auto& f : x)
        if (!y.count(f) || !same_bytes(a / f, b / f)) out.insert(f);
    for (const auto& f : y)
        if (!x.count(f)) out.insert(f);
    return {out.begin(), out.end()};
}

// "" when fw may write into folder, else why not and what to do
std::string not_writable(const fs::path& folder, const fw::internal::RobotsRootInfo& root) {
    if (::access(folder.c_str(), W_OK) == 0) return {};
    if (errno == EROFS || root.status == "mounted_ro")
        return root.dir.string() +
               " is mounted read-only in this container: run fw robots migrate, then Dev Containers: Rebuild Container";
    return "cannot write " + folder.string() + ": " + std::strerror(errno);
}

// ---------------------------------------------------------------- what is kept in git

bool git(const fs::path& dir, std::vector<const char*> args, std::string& out) {
    const std::string at = dir.string();
    // A file kept in LFS is compared as it is when this machine has no git-lfs: then it counts as changed
    std::vector<const char*> argv = {
        "git", "-C", at.c_str(), "-c", "filter.lfs.required=false", "-c", "core.quotePath=false"};
    argv.insert(argv.end(), args.begin(), args.end());
    argv.push_back(nullptr);
    return fw::internal::run_exec(argv, out);
}

std::set<std::string> names(const std::string& z) {  // what -z prints
    std::set<std::string> out;
    for (std::size_t i = 0; i < z.size();) {
        const auto end = std::min(z.find('\0', i), z.size());
        if (end > i) out.insert(z.substr(i, end - i));
        i = end + 1;
    }
    return out;
}

// What fw wrote into the repository that holds `folder`: a file's path in the repository, and the SHA-256 of what fw
// put there
struct Record {
    fs::path file;  // empty: the folder is in no repository
    std::string prefix;
    Json written = Json::object();
};
Record record_of(const fs::path& folder) {
    Record r;
    std::string file;
    if (!git(folder, {"rev-parse", "--show-prefix"}, r.prefix) ||
        !git(folder, {"rev-parse", "--git-path", kRecord}, file))
        return r;
    r.file = fs::path(file).is_absolute() ? fs::path(file) : folder / file;
    std::string text;
    if (read_text(r.file, text))
        if (auto j = parse_json(text); j && j->is_object()) r.written = std::move(*j);
    return r;
}

// The files of `over` whose content in `folder` is in no commit and did not come from fw: written over, it is gone
std::vector<std::string> would_be_lost(const fs::path& folder, const std::vector<std::string>& over) {
    if (over.empty()) return {};
    const Record r = record_of(folder);
    std::string tracked, changed;
    const bool committed = !r.file.empty() && git(folder, {"ls-files", "-z", "--", "."}, tracked) &&
                           git(folder, {"diff", "--name-only", "--relative", "-z", "HEAD", "--", "."}, changed);
    const auto in_git = names(tracked), dirty = names(changed);
    std::vector<std::string> out;
    for (const auto& f : over) {
        if (committed && in_git.count(f) && !dirty.count(f)) continue;
        if (const std::string sha = str_or(r.written, r.prefix + f); !sha.empty() && sha == sha_of(folder / f))
            continue;
        out.push_back(f);
    }
    return out;
}

void remember(const fs::path& folder, const std::vector<std::string>& written) {
    Record r = record_of(folder);
    if (r.file.empty()) return;
    for (const auto& f : written) r.written[r.prefix + f] = sha_of(folder / f);
    write_text(r.file, r.written.dump(1) + "\n");  // without it the next sync asks for --force: nothing is lost
}

// ---------------------------------------------------------------- copying

// The world runs as another user in its container: what fw puts into the robots root, others may read
void open_to_others(const fs::path& p) {
    std::error_code ec;
    const auto more = fs::is_directory(p, ec) ? fs::perms::others_read | fs::perms::others_exec
                                              : fs::perms::others_read;
    fs::permissions(p, more, fs::perm_options::add, ec);
}

// Copies each file beside its place, and when all of them are there, moves them into it. Returns why it could not.
std::string copy_files(const fs::path& from, const fs::path& to, const std::vector<std::string>& files, bool shared) {
    std::vector<fs::path> beside;
    std::error_code ec;
    const auto failed = [&](const fs::path& p, const std::error_code& e) {
        const std::string why = "cannot write " + p.string() + ": " + e.message();
        std::error_code ignored;
        for (const auto& b : beside) fs::remove(b, ignored);
        return why;
    };
    for (const auto& f : files) {
        const fs::path dest = to / f;
        std::vector<fs::path> made;
        for (fs::path d = dest.parent_path(); !fs::exists(d, ec) && d != to.parent_path(); d = d.parent_path())
            made.push_back(d);
        fs::create_directories(dest.parent_path(), ec);
        if (ec) return failed(dest.parent_path(), ec);
        const fs::path b = dest.string() + ".fw-new";
        fs::copy_file(from / f, b, fs::copy_options::overwrite_existing, ec);
        if (ec) return failed(dest, ec);
        beside.push_back(b);
        if (shared) {
            open_to_others(b);
            for (const auto& d : made) open_to_others(d);
        }
    }
    for (std::size_t i = 0; i < files.size(); ++i) {
        fs::rename(beside[i], to / files[i], ec);
        if (ec) return failed(to / files[i], ec);
    }
    return {};
}

// A robot the robots root does not have yet: put together beside its place, a repository of its own as fw_sim makes
// one, and moved there when it is whole
std::string create_shared(const fs::path& from, const fs::path& to, const std::vector<std::string>& files,
                          std::string& note) {
    const fs::path staging = to.parent_path() / (".fw-tmp-sync-" + std::to_string(::getpid()));
    std::error_code ec;
    fs::remove_all(staging, ec);
    fs::create_directories(staging, ec);
    std::string why = ec ? "cannot write " + staging.string() + ": " + ec.message()
                         : copy_files(from, staging, files, true);
    if (why.empty()) {
        open_to_others(staging);
        std::string out;
        const bool repository = git(staging, {"init", "-q", "-b", "main"}, out);
        if (repository) remember(staging, files);
        std::string name, email;
        std::vector<const char*> commit;
        if (!git(staging, {"config", "user.name"}, name) || !git(staging, {"config", "user.email"}, email))
            commit = {"-c", "user.name=fw", "-c", "user.email=fw@local"};
        for (const char* a : {"commit", "-q", "-m", "Initial import (fw robots sync)"}) commit.push_back(a);
        if (!repository) note = "it is no git repository yet (git init did not run)";
        else if (!git(staging, {"add", "-A"}, out) || !git(staging, commit, out))
            note = "its files are not committed yet: commit them in fw sim";
        fs::rename(staging, to, ec);
        if (ec) why = "cannot write " + to.string() + ": " + ec.message();
    }
    if (!why.empty()) fs::remove_all(staging, ec);
    return why;
}

// ---------------------------------------------------------------- the commands

void print_files(const char* what, const std::vector<std::string>& files) {
    if (files.empty()) return;
    std::printf("  %s:\n", what);
    for (const auto& f : files) std::printf("    %s\n", f.c_str());
}

int diff(const std::string& root, const std::string& what, bool json) {
    std::vector<OwnRobot> robots;
    if (what.empty()) {
        robots = own_robots(root);
    } else {
        std::string why;
        auto o = find_own(root, what, why);
        if (!o) {
            std::fprintf(stderr, "fw robots diff: %s\n",
                         why.empty() ? ("the project has no robot '" + what + "' in robots/").c_str() : why.c_str());
            return 2;
        }
        robots.push_back(std::move(*o));
    }
    bool all_same = true;
    std::string out;
    for (const auto& o : robots) {
        const SharedRobot s = shared_of(o);
        using State = SharedRobot::State;
        const bool both = s.state == State::same || s.state == State::different;
        const auto files = both ? other_files(o.folder, s.folder) : std::vector<std::string>{};
        all_same = all_same && (s.state == State::same || s.state == State::shared);
        const std::string name = o.name.empty() ? o.folder.filename().string() : o.name;
        if (json) {
            out += std::string(out.empty() ? "" : ",") + "{\"name\":" + json_string(name) +
                   ",\"folder\":" + json_string(o.folder.string()) +
                   ",\"shared_folder\":" + json_string(s.folder.string()) +
                   ",\"state\":" + json_string(fw::internal::to_string(s.state)) +
                   ",\"differences\":" + robot_differences_json(s.differences) + ",\"files\":" + strings_json(files) +
                   ",\"why\":" + json_string(s.why) + "}";
            continue;
        }
        std::printf("%s (%s): ", name.c_str(), o.folder.string().c_str());
        switch (s.state) {
            case State::shared: std::printf("is the shared robot itself\n"); break;
            case State::same: std::printf("the same robot as %s\n", s.folder.string().c_str()); break;
            case State::not_shared:
                std::printf("%s is not there: the simulation has no such robot\n", s.folder.string().c_str());
                break;
            case State::unknown: std::printf("cannot be compared: %s\n", s.why.c_str()); break;
            case State::different:
                std::printf("not the robot in %s\n", s.folder.string().c_str());
                for (const auto& d : s.differences)
                    std::printf("  %s: %s | %s\n", d.path.c_str(), d.ours.empty() ? "-" : d.ours.c_str(),
                                d.theirs.empty() ? "-" : d.theirs.c_str());
                break;
        }
        print_files("files that are not alike (project | shared)", files);
        if (s.state == State::different || s.state == State::not_shared || !files.empty())
            std::printf("  fw robots sync %s --to-shared%s\n", name.c_str(), both ? " | --from-shared" : "");
    }
    if (json) std::printf("{\"fw_robots_diff\":1,\"robots\":[%s]}\n", out.c_str());
    else if (robots.empty()) std::printf("the project has no robot of its own (robots/<name>/robot.yaml)\n");
    return all_same ? 0 : 1;
}

struct SyncArgs {
    std::string what;
    bool to_shared = false, dry_run = false, force = false, json = false;
};

int sync(const std::string& root, const SyncArgs& a) {
    std::string name, note, why;
    fs::path from, to;
    std::vector<std::string> written, fresh, only_there, lost;
    bool done = false;
    const auto answer = [&]() {
        if (a.json) {
            std::printf(
                "{\"fw_robots_sync\":1,\"name\":%s,\"from\":%s,\"to\":%s,\"dry_run\":%s,\"done\":%s,\"written\":%s,"
                "\"new\":%s,\"only_there\":%s,\"lost\":%s,\"note\":%s,\"error\":%s}\n",
                json_string(name).c_str(), json_string(from.string()).c_str(), json_string(to.string()).c_str(),
                a.dry_run ? "true" : "false", done ? "true" : "false", strings_json(written).c_str(),
                strings_json(fresh).c_str(), strings_json(only_there).c_str(), strings_json(lost).c_str(),
                json_string(note).c_str(), json_string(why).c_str());
        } else if (!why.empty()) {
            std::fprintf(stderr, "fw robots sync: %s\n", why.c_str());
        }
        return why.empty() ? 0 : 1;
    };

    const auto shared = fw::internal::resolve_robots_root();
    const auto own = find_own(root, a.what, why);
    if (!why.empty()) return answer();
    if (!own && a.to_shared) {
        why = "the project has no robot '" + a.what + "' in robots/";
        return answer();
    }
    name = own ? own->name : a.what;
    if (own && own->name.empty()) {
        if (a.to_shared) {
            why = joined(own->errors, "; ");
            return answer();
        }
        name = own->folder.filename().string();  // its robot.yaml is broken: the shared one of its folder's name
    }
    if (!fw::is_robot_name(name)) {
        why = "'" + name + "' is no robot's name (a-z, 0-9 and _)";
        return answer();
    }
    const bool unmounted = shared.status == "unmounted";
    if (!shared.available && (unmounted || !a.to_shared)) {
        why =
            unmounted
                ? shared.dir.string() +
                      " is not mounted in this container: run fw robots migrate, then Dev Containers: Rebuild Container"
                : "there is no robots folder at " + shared.dir.string();
        return answer();
    }
    const fs::path project = own ? own->folder : fs::path(root) / "robots" / name;
    from = a.to_shared ? project : shared.dir / name;
    to = a.to_shared ? shared.dir / name : project;

    // What is copied is a robot, whole, and of this name: a broken one is not spread
    std::error_code ec;
    if (fs::equivalent(from, to, ec)) {
        why = from.string() + " is the shared robot itself: there is nothing to copy";
        return answer();
    }
    const auto robot = fw::parse_robot_file((from / "robot.yaml").string());
    if (!robot.robot) why = joined(robot.errors, "; ");
    else if (robot.robot->name != name)
        why = (from / "robot.yaml").string() + " names it " + robot.robot->name + ", not " + name;
    if (!why.empty()) return answer();
    const auto files = files_of(from, why);
    if (!why.empty()) return answer();
    const bool creates = !fs::exists(to, ec);
    const auto there = creates ? std::set<std::string>{} : files_of(to, why);
    if (!why.empty()) return answer();
    std::vector<std::string> over;
    for (const auto& f : files) {
        if (!there.count(f)) fresh.push_back(f);
        else if (!same_bytes(from / f, to / f)) over.push_back(f);
        else continue;
        written.push_back(f);
        std::string head(40, '\0');
        std::ifstream(from / f, std::ios::binary).read(&head[0], static_cast<std::streamsize>(head.size()));
        if (starts_with(head, "version https://git-lfs.github.com/")) {
            why = (from / f).string() + " is only Git LFS's pointer to the file: fetch it first (git lfs pull)";
            return answer();
        }
    }
    for (const auto& f : there)
        if (!files.count(f)) only_there.push_back(f);
    lost = would_be_lost(to, over);
    if (!written.empty()) {
        if (a.to_shared && creates) fs::create_directories(shared.dir, ec);
        // The folder it goes into: the robot's own when it is there, else the first one above it that is
        fs::path into = to;
        while (!fs::exists(into, ec) && into.has_parent_path()) into = into.parent_path();
        why = not_writable(into, shared);
        if (why.empty() && !lost.empty() && !a.force && !a.dry_run)
            why = "what is in these files of " + to.string() +
                  " is committed nowhere and would be lost: " + joined(lost, ", ") + "; commit them first, or --force";
    }
    if (why.empty() && !written.empty() && !a.dry_run) {
        why = a.to_shared && creates ? create_shared(from, to, {files.begin(), files.end()}, note)
                                     : copy_files(from, to, written, a.to_shared);
        done = why.empty();
        if (done && !(a.to_shared && creates)) remember(to, written);
    }
    if (a.json || !why.empty()) return answer();

    if (written.empty()) {
        std::printf("fw robots sync: %s already has the files of %s\n", to.string().c_str(), from.string().c_str());
    } else {
        std::printf("fw robots sync: %s %zu file(s) of %s into %s%s\n", a.dry_run ? "would copy" : "copied",
                    written.size(), from.string().c_str(), to.string().c_str(), creates ? " (new)" : "");
        for (const auto& f : written) {
            const bool is_new = std::find(fresh.begin(), fresh.end(), f) != fresh.end();
            const bool gone = std::find(lost.begin(), lost.end(), f) != lost.end();
            std::printf("  %s%s%s\n", f.c_str(), is_new ? " (new)" : "",
                        gone ? " (what was there is committed nowhere)" : "");
        }
    }
    print_files("only there, left as they are", only_there);
    if (!note.empty()) std::printf("  note: %s\n", note.c_str());
    if (done && a.to_shared) std::printf("  a world that is open has the robot from before: reload it in fw sim\n");
    return 0;
}

}  // namespace

std::vector<OwnRobot> own_robots(const std::string& root) {
    std::vector<OwnRobot> out;
    if (root.empty()) return out;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(fs::path(root) / "robots", ec))
        if (fs::is_regular_file(e.path() / "robot.yaml", ec)) out.push_back(own_robot(e.path()));
    std::sort(out.begin(), out.end(), [](const OwnRobot& a, const OwnRobot& b) { return a.folder < b.folder; });
    return out;
}

std::string robot_differences_json(const std::vector<RobotDifference>& differences) {
    std::string out = "[";
    for (const auto& d : differences)
        out += std::string(out.size() > 1 ? "," : "") + "{\"path\":" + json_string(d.path) +
               ",\"project\":" + json_string(d.ours) + ",\"shared\":" + json_string(d.theirs) + "}";
    return out + "]";
}

SharedRobot shared_of(const OwnRobot& robot) {
    if (!robot.name.empty()) return fw::internal::compare_with_shared(robot.folder, robot.name);
    SharedRobot s;
    s.why = joined(robot.errors, "; ");
    return s;
}

int robots_diff(int argc, char** argv) {
    std::string root, what;
    bool json = false;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--json") json = true;
        else if (a == "--root" && i + 1 < argc) root = argv[++i];
        else if (what.empty() && !a.empty() && a[0] != '-') what = a;
        else return bad_argument("robots diff", a);
    }
    root = project_root_from(root.empty() ? fs::current_path() : fs::path(root));
    if (root.empty()) {
        std::fprintf(stderr,
                     "fw robots diff: no package.xml in this folder or above; run it in the project or give --root\n");
        return 2;
    }
    return diff(root, what, json);
}

int robots_sync(int argc, char** argv) {
    std::string root;
    SyncArgs a;
    bool from_shared = false;
    for (int i = 0; i < argc; ++i) {
        const std::string x = argv[i];
        if (x == "--json") a.json = true;
        else if (x == "--to-shared") a.to_shared = true;
        else if (x == "--from-shared") from_shared = true;
        else if (x == "--dry-run") a.dry_run = true;
        else if (x == "--force") a.force = true;
        else if (x == "--root" && i + 1 < argc) root = argv[++i];
        else if (a.what.empty() && !x.empty() && x[0] != '-') a.what = x;
        else return bad_argument("robots sync", x);
    }
    if (a.what.empty()) return bad_usage("robots sync", "which robot? its name, or its folder in the project");
    if (a.to_shared == from_shared)
        return bad_usage("robots sync", "--to-shared or --from-shared: which of the two is copied");
    root = project_root_from(root.empty() ? fs::current_path() : fs::path(root));
    if (root.empty()) {
        std::fprintf(stderr,
                     "fw robots sync: no package.xml in this folder or above; run it in the project or give --root\n");
        return 1;
    }
    return sync(root, a);
}

}  // namespace fw_cli
