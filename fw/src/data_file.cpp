// data:// files: open / close around the users, backups and their rotation, the clean mark,
// restore, copies, validators
#include "fw/data_file.hpp"

#include <fcntl.h>
#include <signal.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <utility>
#include <vector>

#include "fw/file.hpp"
#include "text.hpp"

namespace fs = std::filesystem;

namespace fw {
namespace {
std::mutex validators_mu;
std::map<std::string, FileValidator>& validators() {
    static std::map<std::string, FileValidator> m;
    return m;
}
}  // namespace

void register_file_validator(const std::string& name, FileValidator fn) {
    std::lock_guard<std::mutex> lk(validators_mu);
    validators()[name] = fn;
}

}  // namespace fw

namespace fw::data {
namespace {

bool is_folder(const std::string& p) { return !p.empty() && p.back() == '/'; }
std::string strip(const std::string& p) { return is_folder(p) ? p.substr(0, p.size() - 1) : p; }
std::string ext_of(const std::string& p) { return is_folder(p) ? std::string() : fs::path(p).extension().string(); }

std::string time_text(const char* format) {
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
    localtime_r(&t, &tm);
    char buf[32];
    std::strftime(buf, sizeof buf, format, &tm);
    return buf;
}

std::string copy_bytes(int in, int out) {
    std::vector<char> buffer(1 << 20);
    while (true) {
        const ssize_t got = ::read(in, buffer.data(), buffer.size());
        if (got < 0 && errno == EINTR) continue;
        if (got < 0) return std::string("read: ") + std::strerror(errno);
        if (got == 0) return {};
        for (ssize_t done = 0; done < got;) {
            const ssize_t put = ::write(out, buffer.data() + done, static_cast<std::size_t>(got - done));
            if (put < 0 && errno == EINTR) continue;
            if (put < 0) return std::string("write: ") + std::strerror(errno);
            done += put;
        }
    }
}

// A copy with the source's mode, which its owner can read (a copy is fsynced, validated and restored from). Not with
// fs::copy_file: it creates the file 0200 and then fchmods it, and Docker Desktop's macOS bind mounts apply fchmod to
// the host's mode but not to the one the container sees. The copy shows 0200, and the next copy of that one really is
// 0200 and cannot be opened. The mode is given when the file is created, and set by path past the umask.
std::string copy_tree(const fs::path& src, const fs::path& dst) {
    std::error_code ec;
    const fs::perms mode = fs::status(src, ec).permissions() | fs::perms::owner_read;
    if (ec) return src.string() + ": " + ec.message();
    if (fs::is_directory(src, ec)) {
        fs::create_directory(dst, ec);
        if (ec) return dst.string() + ": " + ec.message();
        for (fs::directory_iterator it(src, ec), end; !ec && it != end; it.increment(ec))
            if (auto why = copy_tree(it->path(), dst / it->path().filename()); !why.empty()) return why;
        if (ec) return src.string() + ": " + ec.message();
        fs::permissions(dst, mode | fs::perms::owner_exec, ec);  // last: a read-only folder has to be filled first
    } else {
        const int in = ::open(src.c_str(), O_RDONLY | O_CLOEXEC);
        if (in < 0) return src.string() + ": " + std::strerror(errno);
        const int out = ::open(dst.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, static_cast<mode_t>(mode));
        if (out < 0) {
            const int err = errno;
            ::close(in);
            return dst.string() + ": " + std::strerror(err);
        }
        const std::string why = copy_bytes(in, out);
        ::close(in);
        if (::close(out) != 0 && why.empty()) return dst.string() + ": " + std::strerror(errno);
        if (!why.empty()) return dst.string() + ": " + why;
        fs::permissions(dst, mode, ec);
    }
    return ec ? dst.string() + ": " + ec.message() : std::string();
}

// A file or folder copied to dst through dst.partial (a crash leaves only the .partial)
std::string copy_into(const std::string& src, const std::string& dst) {
    std::error_code ec;
    const std::string tmp = dst + ".partial";
    fs::remove_all(tmp, ec);
    const bool folder = fs::is_directory(src, ec);
    if (auto why = copy_tree(src, tmp); !why.empty()) return "cannot copy " + src + " to " + tmp + ": " + why;
    if (!folder)
        if (auto why = fsync_path(tmp); !why.empty()) return why;
    if (fs::is_directory(dst, ec)) fs::remove_all(dst, ec);
    fs::rename(tmp, dst, ec);
    if (ec) return "cannot rename " + tmp + " to " + dst + ": " + ec.message();
    return {};
}

std::string read_state(const std::string& sidecar) {
    std::ifstream in(sidecar + "/state.json");
    std::stringstream ss;
    ss << in.rdbuf();
    const std::string s = ss.str();
    if (s.find("\"state\":\"clean\"") != std::string::npos) return "clean";
    if (s.find("\"state\":\"open\"") != std::string::npos) return "open";
    return {};
}

std::string write_state(const std::string& sidecar, const std::string& state, const std::string& box) {
    return atomic_write(sidecar + "/state.json",
                        "{\"state\":" + internal::json_string(state) + ",\"box\":" + internal::json_string(box) +
                            ",\"pid\":" + std::to_string(::getpid()) +
                            ",\"since\":" + internal::json_string(time_text("%Y-%m-%dT%H:%M:%S")) + "}\n");
}

// <YYYYmmdd-HHMMSS>-<clean|after_crash>[-n]<ext>
struct Name {
    std::string stamp;
    int seq = 1;
    bool clean = false;
};
std::optional<Name> parse_name(const std::string& n) {
    if (n.size() < 17 || n[8] != '-' || n[15] != '-' || n.find(".partial") != std::string::npos) return std::nullopt;
    for (std::size_t i = 0; i < 15; ++i)
        if (i != 8 && (n[i] < '0' || n[i] > '9')) return std::nullopt;
    Name r;
    r.stamp = n.substr(0, 15);
    std::string rest = n.substr(16);
    if (rest.rfind("clean", 0) == 0) {
        r.clean = true;
        rest = rest.substr(5);
    } else if (rest.rfind("after_crash", 0) == 0) {
        rest = rest.substr(11);
    } else {
        return std::nullopt;
    }
    if (rest.size() > 1 && rest[0] == '-' && rest[1] >= '0' && rest[1] <= '9') {
        std::size_t i = 1;
        while (i < rest.size() && rest[i] >= '0' && rest[i] <= '9') ++i;
        r.seq = std::stoi(rest.substr(1, i - 1));
    }
    return r;
}

struct Listed {
    Backup b;
    Name n;
};
std::vector<Listed> listed(const std::string& path) {
    std::vector<Listed> out;
    std::error_code ec;
    for (fs::directory_iterator it(sidecar_of(path), ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (auto n = parse_name(name)) out.push_back({{name, it->path().string(), n->clean}, *n});
    }
    std::sort(out.begin(), out.end(), [](const Listed& a, const Listed& b) {
        return a.n.stamp != b.n.stamp ? a.n.stamp > b.n.stamp : a.n.seq > b.n.seq;
    });
    return out;
}

// Keeps the newest `keep`, and the newest clean one besides (crashes in a row never rotate the good one out)
void rotate(const std::string& path, std::size_t keep) {
    bool clean_kept = false;
    std::size_t i = 0;
    for (const auto& l : listed(path)) {
        const bool kept = i++ < keep || (l.b.clean && !clean_kept);
        clean_kept = clean_kept || (kept && l.b.clean);
        if (!kept) {
            std::error_code ec;
            fs::remove_all(l.b.path, ec);
        }
    }
}

std::string make_backup(const std::string& path, bool clean, std::size_t keep, std::string& name) {
    const std::string sidecar = sidecar_of(path);
    std::error_code ec;
    fs::create_directories(sidecar, ec);
    if (ec) return "cannot make " + sidecar + ": " + ec.message();
    const std::string stamp = time_text("%Y%m%d-%H%M%S");
    int seq = 0;
    for (const auto& l : listed(path))
        if (l.n.stamp == stamp) seq = std::max(seq, l.n.seq);
    name = stamp + (clean ? "-clean" : "-after_crash") + (seq ? "-" + std::to_string(seq + 1) : std::string()) +
           ext_of(path);
    if (auto why = copy_into(strip(path), sidecar + "/" + name); !why.empty()) return why;
    rotate(path, keep);
    return {};
}

std::mutex held_mu;
std::set<std::string>& held_set() {
    static std::set<std::string> s;
    return s;
}

std::string resolved(const std::string& path) {
    std::error_code ec;
    auto r = fs::weakly_canonical(fs::path(strip(path)), ec);
    return ec ? fs::path(strip(path)).lexically_normal().string() : r.string();
}

}  // namespace

std::string data_path(const std::string& root, const std::string& uri) { return root + "/data/" + uri.substr(7); }
std::string sidecar_of(const std::string& path) { return strip(path) + ".backups"; }

bool file_validator_known(const std::string& name) {
    std::lock_guard<std::mutex> lk(validators_mu);
    return validators().count(name) > 0;
}

std::vector<std::string> file_validators() {
    std::lock_guard<std::mutex> lk(validators_mu);
    std::vector<std::string> names;
    for (const auto& [name, _] : validators()) names.push_back(name);
    return names;
}

DataOpen open_data_file(const std::string& path, const ResourceSpec& spec, bool writer, bool store,
                        const std::string& box, const std::string& start) {
    DataOpen r;
    const std::string target = strip(path);
    const bool folder = is_folder(path);
    r.path = target;
    std::error_code ec;
    const bool exists = fs::exists(target, ec);
    if (exists && folder != fs::is_directory(target, ec)) {
        r.error = target + (folder ? " is a file, the URI names a folder (it ends in '/')"
                                   : " is a folder, the URI names a file");
        return r;
    }
    const std::string sidecar = sidecar_of(path);
    if (spec.copy_on_open) {  // the users get a copy; the file is only read
        if (!exists) {
            r.error = target + " does not exist; copy_on_open copies an existing file";
            return r;
        }
        fs::create_directories(sidecar, ec);
        // copy-<box>-p<pid>-<start>: the same box may run twice at once (two launches of one graph), and each has
        // its own copy. Only what a crash left goes: a copy of this process, or of one that is gone (or of an older
        // fw, which put no pid in the name)
        const std::string prefix = "copy-" + box + "-";
        for (fs::directory_iterator it(sidecar, ec), end; !ec && it != end; it.increment(ec)) {
            const std::string name = it->path().filename().string();
            if (name.rfind(prefix, 0) != 0) continue;
            if (name.size() > prefix.size() && name[prefix.size()] == 'p') {
                char* stop = nullptr;
                const long pid = std::strtol(name.c_str() + prefix.size() + 1, &stop, 10);
                if (stop && *stop == '-' && pid > 0 && pid != ::getpid() &&
                    !(::kill(static_cast<pid_t>(pid), 0) != 0 && errno == ESRCH))
                    continue;  // a live process's copy
            }
            std::error_code e2;
            fs::remove_all(it->path(), e2);
        }
        r.copy = sidecar + "/" + prefix + "p" + std::to_string(::getpid()) + "-" + start + ext_of(path);
        if (auto why = copy_into(target, r.copy); !why.empty()) {
            r.error = why;
            return r;
        }
        r.path = r.copy;
        return r;
    }
    if (!writer) {
        if (!exists)
            r.error = target +
                      " does not exist; a read user does not create it (the read_write user's create_if_missing does)";
        return r;
    }
    fs::create_directories(sidecar, ec);
    if (ec) {
        r.error = "cannot make " + sidecar + ": " + ec.message();
        return r;
    }
    const std::string state = store ? std::string("clean") : read_state(sidecar);
    bool crashed = state == "open";
    if (!exists) {
        if (!spec.create_if_missing) {
            r.error = target + " does not exist (set create_if_missing: true to start with " +
                      (store    ? "the type's default value)"
                       : folder ? "an empty folder)"
                                : "an empty file)");
            return r;
        }
        if (crashed) r.notes.push_back(target + " was not closed cleanly and is gone; starting anew");
        crashed = false;
        if (store) {
            r.fresh = true;
        } else {
            fs::create_directories(folder ? fs::path(target) : fs::path(target).parent_path(), ec);
            if (!folder && !ec) std::ofstream(target, std::ios::app);
            if (ec || !fs::exists(target)) {
                r.error = "cannot create " + target + (ec ? ": " + ec.message() : std::string());
                return r;
            }
            r.notes.push_back("created " + target);
        }
    } else if (spec.backup_on_open) {
        std::string name;
        if (auto why = make_backup(path, !crashed, spec.keep.value_or(1), name); !why.empty()) {
            r.error = "backup of " + target + ": " + why;
            return r;
        }
        r.notes.push_back("backed up " + target + " as " + name);
    }
    if (crashed) {
        if (spec.after_crash == ResourceSpec::AfterCrash::restore_last_clean) {
            FileValidator check = nullptr;
            if (!spec.validate.empty()) {
                std::lock_guard<std::mutex> lk(validators_mu);
                auto it = validators().find(spec.validate);
                if (it != validators().end()) check = it->second;
            }
            const Backup* chosen = nullptr;
            const auto all = listed(path);
            for (const auto& l : all) {
                if (!l.b.clean) continue;
                if (check) {
                    std::string why;
                    try {
                        why = check(fs::path(l.b.path));
                    } catch (const std::exception& e) { why = std::string("threw: ") + e.what(); }
                    if (!why.empty()) {
                        r.notes.push_back("backup " + l.b.name + " fails validate: " + spec.validate + ": " + why);
                        continue;
                    }
                }
                chosen = &l.b;
                break;
            }
            if (!chosen) {
                r.error =
                    "the last run did not close " + target + " cleanly, and no clean backup" +
                    (check ? " passes validate: " + spec.validate : std::string()) +
                    " is there to restore (after_crash: restore_last_clean); restore one with fw data restore, or "
                    "set after_crash: use_as_is";
                return r;
            }
            if (auto why = copy_into(chosen->path, target); !why.empty()) {
                r.error = "restoring " + chosen->name + ": " + why;
                return r;
            }
            r.notes.push_back(
                "the last run did not close " + target + " cleanly: restored the clean backup " + chosen->name +
                (all.empty() || all.front().b.clean ? std::string()
                                                    : "; the file the crash left is backup " + all.front().b.name));
        } else {
            r.degraded = "the last run did not close " + target + " cleanly; it is used as is (after_crash: use_as_is)";
        }
    }
    if (!store)
        if (auto why = write_state(sidecar, "open", box); !why.empty()) {
            r.error = why;
            return r;
        }
    hold_data_file(target, true);
    return r;
}

void close_data_file(const std::string& path, bool writer, bool store, bool clean, const std::string& copy) {
    std::error_code ec;
    if (!copy.empty()) fs::remove_all(copy, ec);
    if (!writer || !copy.empty()) return;
    if (clean && !store) write_state(sidecar_of(path), "clean", {});
    hold_data_file(strip(path), false);
}

std::vector<Backup> list_backups(const std::string& path) {
    std::vector<Backup> out;
    for (auto& l : listed(path)) out.push_back(std::move(l.b));
    return out;
}

std::string restore_backup(const std::string& path, std::size_t n, std::string& note) {
    const auto all = list_backups(path);
    if (n >= all.size())
        return "there is no backup " + std::to_string(n) + " of " + strip(path) + " (" + std::to_string(all.size()) +
               " backups)";
    const Backup chosen = all[n];
    std::error_code ec;
    if (fs::exists(strip(path), ec)) {
        std::string name;
        if (auto why = make_backup(path, read_state(sidecar_of(path)) != "open",
                                   std::numeric_limits<std::size_t>::max(), name);
            !why.empty())
            return "backup of the current file: " + why;
        note = "the current file is backup " + name + "; ";
    }
    if (auto why = copy_into(chosen.path, strip(path)); !why.empty()) return why;
    note += "restored " + chosen.name;
    return {};
}

void hold_data_file(const std::string& path, bool held) {
    std::lock_guard<std::mutex> lk(held_mu);
    if (held) held_set().insert(resolved(path));
    else held_set().erase(resolved(path));
}

std::vector<std::string> data_held_files() {
    std::lock_guard<std::mutex> lk(held_mu);
    return {held_set().begin(), held_set().end()};
}

std::string fsync_path(const std::string& path) {
    const int fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0) return "cannot open " + path + ": " + std::strerror(errno);
    const int rc = ::fsync(fd);
    const int err = errno;
    ::close(fd);
    return rc == 0 ? std::string() : "fsync " + path + ": " + std::strerror(err);
}

std::string atomic_write(const std::string& path, const std::string& head, const void* data, std::size_t size) {
    const fs::path folder = fs::path(path).parent_path();
    std::error_code ec;
    if (!folder.empty()) fs::create_directories(folder, ec);  // not made: the open below says why
    const std::string tmp = path + ".partial";
    const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
    if (fd < 0) return "cannot create " + tmp + ": " + std::strerror(errno);
    std::string why;
    for (const auto& [bytes, count] : {std::pair<const void*, std::size_t>{head.data(), head.size()}, {data, size}}) {
        const char* p = static_cast<const char*>(bytes);
        for (std::size_t left = count; left > 0 && why.empty();) {
            const ssize_t n = ::write(fd, p, left);
            if (n < 0 && errno == EINTR) continue;
            if (n < 0) why = "cannot write " + tmp + ": " + std::strerror(errno);
            else p += n, left -= static_cast<std::size_t>(n);
        }
    }
    if (why.empty() && ::fsync(fd) != 0) why = "cannot sync " + tmp + ": " + std::strerror(errno);
    ::close(fd);
    if (why.empty() && ::rename(tmp.c_str(), path.c_str()) != 0)
        why = "cannot rename " + tmp + " to " + path + ": " + std::strerror(errno);
    if (!why.empty()) {
        ::unlink(tmp.c_str());
        return why;
    }
    if (!folder.empty()) (void)fsync_path(folder.string());  // the new name itself; the file is whole either way
    return {};
}

std::string atomic_write(const std::string& path, const std::string& content) {
    return atomic_write(path, {}, content.data(), content.size());
}

OutputFile::~OutputFile() {
    if (!out_) return;
    out_->close();
    std::error_code ec;
    fs::remove(partial_, ec);
}

std::ostream& OutputFile::stream(const std::string& path) {
    if (ended_)
        throw std::logic_error("fw: ctx.output() after the end: " + path +
                               " got its name when its data ended; what comes last is written in ON_EOS");
    if (out_) return *out_;
    if (is_folder(path)) throw std::logic_error("fw: ctx.output() writes a file, and " + path + " is a folder");
    path_ = path;
    partial_ = path + ".partial";
    std::error_code ec;
    if (const fs::path folder = fs::path(path).parent_path(); !folder.empty()) fs::create_directories(folder, ec);
    errno = 0;
    std::ofstream out(partial_, std::ios::binary | std::ios::trunc);
    if (!out) throw std::runtime_error("cannot create " + partial_ + ": " + std::strerror(errno));
    out_ = std::move(out);
    counted_ = 0;
    failed_ = false;
    return *out_;
}

void OutputFile::replace(const std::string& path, std::string_view content) {
    if (out_)
        throw std::logic_error("fw: ctx.write_file() replaces the whole file that ctx.output() is writing: " + path);
    if (const std::string why = atomic_write(path, {}, content.data(), content.size()); !why.empty())
        throw std::runtime_error(why);
    replaced_ += content.size();
}

std::size_t OutputFile::take_written() {
    std::size_t n = std::exchange(replaced_, 0);
    if (!out_) return n;
    const std::streamoff at = out_->tellp();  // -1 once it has failed
    if (at > counted_) n += static_cast<std::size_t>(at - std::exchange(counted_, at));
    return n;
}

std::string OutputFile::take_failure() {
    if (!out_ || out_->good() || std::exchange(failed_, true)) return {};
    return "cannot write " + partial_ + ": is the disk full?";
}

std::string OutputFile::end(bool complete) {
    if (!out_) return {};
    out_->close();
    const bool written = out_->good();
    out_.reset();
    ended_ = true;
    std::string why = !complete ? "the callback that ends it threw" : written ? fsync_path(partial_) : "a write failed";
    if (why.empty() && ::rename(partial_.c_str(), path_.c_str()) != 0)
        why = std::string("cannot rename it: ") + std::strerror(errno);
    if (!why.empty()) return partial_ + " is not complete (" + why + "); " + path_ + " is as it was before";
    if (const fs::path folder = fs::path(path_).parent_path(); !folder.empty()) (void)fsync_path(folder.string());
    return {};
}

}  // namespace fw::data
