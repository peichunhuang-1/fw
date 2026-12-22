// File resources and data://: the file is created or must exist, the clean mark, backups and their
// rotation (the newest clean one kept besides), after_crash (use_as_is: degraded; restore_last_clean with a
// validator), copy_on_open, folders, read users, a resource's store:, fw data restore, load-time checks.
#include <chrono>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "check.hpp"
#include "fw/data_file.hpp"
#include "fw/fw.hpp"

using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace {

std::mutex mu;
std::vector<std::string> events;
void note(std::string s) {
    std::lock_guard<std::mutex> lk(mu);
    events.push_back(std::move(s));
}
std::vector<std::string> notes() {
    std::lock_guard<std::mutex> lk(mu);
    return events;
}

bool fail_cleanup = false;

struct DbUser {
    void on_configure(fw::File& db) { note("cfg " + db.path() + " " + db.uri()); }
    void on_x(const int& x, fw::File& db) {
        std::ofstream(db.path(), std::ios::app) << x;
        note("wrote " + std::to_string(x));
    }
    void on_cleanup(fw::File&) {
        if (fail_cleanup) throw std::runtime_error("cleanup failed");
    }
};

void dbread(const int&, const fw::File& db) { note("read " + db.path()); }

// store:
struct Counter {
    int n = 0;
};
void fw_save(const Counter& c, const std::filesystem::path& p) { std::ofstream(p) << c.n; }
void fw_load(Counter& c, const std::filesystem::path& p) {
    std::ifstream in(p);
    if (!(in >> c.n)) throw std::runtime_error("not a number");
}
void count(const int&, fw::Write<Counter> c) { ++c->n; }
struct Plain {
    int n = 0;
};
void plain(const int&, fw::Write<Plain>) {}

std::string not_x(const std::filesystem::path& p) {
    std::ifstream in(p);
    std::string s((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return s == "x" ? "content is x" : "";
}
std::string never(const std::filesystem::path&) { return "never valid"; }

}  // namespace

FW_REGISTER_ALGORITHM_CLASS(DbUser, RESOURCES(("db", fw::File, read_write)),
                            ON(("x", int, trigger), &DbUser::on_x, USES("db")),
                            ON_CONFIGURE(&DbUser::on_configure, USES("db")),
                            ON_CLEANUP(&DbUser::on_cleanup, USES("db")));
FW_REGISTER_ALGORITHM(dbread, INPUTS(("x", int, trigger)), RESOURCES(("db", fw::File, read)));
FW_REGISTER_TYPE(Counter, "test/Counter")
FW_REGISTER_TYPE(Plain, "test/Plain")
FW_REGISTER_ALGORITHM(count, INPUTS(("x", int, trigger)), RESOURCES(("c", Counter, write)));
FW_REGISTER_ALGORITHM(plain, INPUTS(("x", int, trigger)), RESOURCES(("c", Plain, write)));
FW_REGISTER_FILE_VALIDATOR("not_x", &not_x)
FW_REGISTER_FILE_VALIDATOR("never", &never)

namespace {

struct Log {
    std::mutex mu;
    std::vector<std::string> lines;
    fw::LogSink sink() {
        return [this](fw::Severity, const std::string& m) {
            std::lock_guard<std::mutex> lk(mu);
            lines.push_back(m);
        };
    }
    std::vector<std::string> get() {
        std::lock_guard<std::mutex> lk(mu);
        return lines;
    }
};

bool has(const std::vector<std::string>& v, const std::string& part) {
    for (const auto& s : v)
        if (s.find(part) != std::string::npos) return true;
    std::printf("  missing: %s\n", part.c_str());
    for (const auto& s : v) std::printf("    have: %s\n", s.c_str());
    return false;
}

bool seen(const std::string& part) {
    for (const auto& s : notes())
        if (s.find(part) != std::string::npos) return true;
    return false;
}

bool wait_until(const std::function<bool()>& f, std::chrono::milliseconds limit = 3000ms) {
    const auto end = std::chrono::steady_clock::now() + limit;
    while (std::chrono::steady_clock::now() < end) {
        if (f()) return true;
        std::this_thread::sleep_for(2ms);
    }
    return f();
}

std::string fresh_root() {
    static int n = 0;
    const fs::path p = fs::temp_directory_path() /
                       ("fw_files_" + std::to_string(::getpid()) + "_" + std::to_string(n++));
    fs::remove_all(p);
    fs::create_directories(p / "data");
    return p.string();
}

std::string read_file(const std::string& p) {
    std::ifstream in(p);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}
void write_file(const std::string& p, const std::string& s) {
    fs::create_directories(fs::path(p).parent_path());
    std::ofstream(p, std::ios::trunc) << s;
}

fw::GraphSpec db_graph(const std::string& root, const fw::ResourceSpec& spec, const std::string& user = "DbUser") {
    fw::GraphSpec g;
    g.root = root;
    g.box("box").resources["db"] = spec;
    g.add("u", user).connect("db", "u.db");
    return g;
}

fw::ResourceSpec file(const std::string& uri) {
    fw::ResourceSpec s;
    s.plugin = uri;
    return s;
}

std::vector<std::string> errors(const fw::GraphSpec& g) { return fw::Container(g).validate().errors; }
std::vector<std::string> errors_in(const fw::GraphSpec& g, const std::string& box) {
    fw::Container::Options o;
    o.box = box;
    return fw::Container(g, o).validate().errors;
}

fw::Health health_of(fw::Container& c, const std::string& block) {
    for (const auto& h : c.stats().health)
        if (h.block == block) return h.health;
    return fw::Health::ok;
}

}  // namespace

TEST_CASE(a_file_is_created_and_marked_clean) {
    const auto root = fresh_root();
    auto spec = file("data://maps/site.db");
    spec.create_if_missing = true;
    fw::Container c(db_graph(root, spec));
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    const std::string path = root + "/data/maps/site.db";
    CHECK(fs::exists(path));
    CHECK(has(notes(), "cfg " + path + " data://maps/site.db"));
    CHECK(read_file(path + ".backups/state.json").find("\"state\":\"open\"") != std::string::npos);
    CHECK(has(fw::data::data_held_files(), "site.db"));
    c.push("u.x", fw::make_msg(5, fw::Time{1}));
    CHECK(wait_until([] { return seen("wrote 5"); }));
    c.shutdown();
    CHECK(read_file(path) == "5");
    CHECK(read_file(path + ".backups/state.json").find("\"state\":\"clean\"") != std::string::npos);
    CHECK(fw::data::data_held_files().empty());
}

TEST_CASE(a_missing_file_without_create_if_missing_fails_configure) {
    Log log;
    fw::Container::Options o;
    o.log = log.sink();
    fw::Container c(db_graph(fresh_root(), file("data://site.db")), o);
    CHECK(c.configure() == fw::Result::error);
    CHECK(has(log.get(), "site.db does not exist (set create_if_missing: true to start with an empty file)"));
}

TEST_CASE(a_failed_cleanup_leaves_it_open) {
    const auto root = fresh_root();
    auto spec = file("data://site.db");
    spec.create_if_missing = true;
    {
        fw::Container c(db_graph(root, spec));
        CHECK(c.configure() == fw::Result::ok);
        fail_cleanup = true;
        c.shutdown();
        fail_cleanup = false;
    }
    CHECK(read_file(root + "/data/site.db.backups/state.json").find("\"state\":\"open\"") != std::string::npos);
    fw::Container c(db_graph(root, spec));  // after_crash unset: use_as_is, degraded
    CHECK(c.configure() == fw::Result::ok);
    CHECK(health_of(c, "db") == fw::Health::degraded);
    c.shutdown();
}

TEST_CASE(backups_rotate_and_keep_the_newest_clean_one) {
    const auto root = fresh_root();
    const std::string path = root + "/data/site.db";
    write_file(path, "good");
    auto spec = file("data://site.db");
    spec.backup_on_open = true;
    spec.keep = 2;
    {
        fw::Container c(db_graph(root, spec));
        CHECK(c.configure() == fw::Result::ok);
        c.shutdown();
    }
    for (int i = 0; i < 3; ++i) {  // three crashes in a row
        write_file(path + ".backups/state.json", "{\"state\":\"open\"}");
        Log log;
        fw::Container::Options o;
        o.log = log.sink();
        fw::Container c(db_graph(root, spec), o);
        CHECK(c.configure() == fw::Result::ok);
        CHECK(health_of(c, "db") == fw::Health::degraded);
        CHECK(has(log.get(), "backed up " + path + " as "));
        c.shutdown();
    }
    const auto b = fw::data::list_backups(path);
    CHECK(b.size() == 3);  // keep: 2, and the newest clean one
    if (b.size() == 3) {
        CHECK(!b[0].clean && !b[1].clean && b[2].clean);
        CHECK(read_file(b[2].path) == "good");
        CHECK(b[2].name.find("-clean.db") != std::string::npos);
    }
}

TEST_CASE(restore_last_clean_picks_the_newest_valid_clean_backup) {
    const auto root = fresh_root();
    const std::string path = root + "/data/site.db";
    auto spec = file("data://site.db");
    spec.backup_on_open = true;
    spec.keep = 5;
    spec.after_crash = fw::ResourceSpec::AfterCrash::restore_last_clean;
    spec.validate = "not_x";
    for (const char* content : {"good", "x"}) {  // two clean runs: backups "good", then "x"
        write_file(path, content);
        fw::Container c(db_graph(root, spec));
        CHECK(c.configure() == fw::Result::ok);
        c.shutdown();
    }
    write_file(path, "bad");
    write_file(path + ".backups/state.json", "{\"state\":\"open\"}");
    Log log;
    fw::Container::Options o;
    o.log = log.sink();
    {
        fw::Container c(db_graph(root, spec), o);
        CHECK(c.configure() == fw::Result::ok);
        CHECK(health_of(c, "db") == fw::Health::ok);
        c.shutdown();
    }
    CHECK(read_file(path) == "good");  // "x" is clean but fails not_x
    CHECK(has(log.get(), "fails validate: not_x: content is x"));
    CHECK(has(log.get(), "restored the clean backup"));
    CHECK(has(log.get(), "the file the crash left is backup"));
    const auto b = fw::data::list_backups(path);
    CHECK(!b.empty() && !b[0].clean && read_file(b[0].path) == "bad");
    // None passes: configure fails
    write_file(path + ".backups/state.json", "{\"state\":\"open\"}");
    spec.validate = "never";
    Log log2;
    o.log = log2.sink();
    fw::Container c(db_graph(root, spec), o);
    CHECK(c.configure() == fw::Result::error);
    CHECK(has(log2.get(), "no clean backup passes validate: never is there to restore"));
}

TEST_CASE(copy_on_open_leaves_the_file_alone) {
    const auto root = fresh_root();
    const std::string path = root + "/data/site.db";
    write_file(path, "orig");
    auto spec = file("data://site.db");
    spec.copy_on_open = true;
    fw::Container c(db_graph(root, spec));
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    CHECK(has(notes(), "cfg " + path + ".backups/copy-box-"));
    c.push("u.x", fw::make_msg(7, fw::Time{1}));
    CHECK(wait_until([] { return seen("wrote 7"); }));
    c.shutdown();
    CHECK(read_file(path) == "orig");
    bool copies = false;
    for (const auto& e : fs::directory_iterator(path + ".backups"))
        copies = copies || e.path().filename().string().rfind("copy-", 0) == 0;
    CHECK(!copies);
    CHECK(!fs::exists(path + ".backups/state.json"));
}

// The same box may run in two processes at once: each keeps its own copy, and only what a gone process left goes
TEST_CASE(copy_on_open_keeps_a_live_process_s_copy) {
    const auto root = fresh_root();
    const std::string path = root + "/data/site.db";
    write_file(path, "orig");
    const pid_t dead = ::fork();
    if (dead == 0) ::_exit(0);
    ::waitpid(dead, nullptr, 0);  // a pid that is gone
    const std::string side = path + ".backups/";
    fs::create_directories(side);
    write_file(side + "copy-box-p1-20260101T000000.db", "live");  // pid 1 is always there
    write_file(side + "copy-box-p" + std::to_string(dead) + "-20260101T000000.db", "crashed");
    write_file(side + "copy-box-20260101T000000.db", "older fw");
    auto spec = file("data://site.db");
    spec.copy_on_open = true;
    fw::Container c(db_graph(root, spec));
    CHECK(c.configure() == fw::Result::ok);
    CHECK(fs::exists(side + "copy-box-p1-20260101T000000.db"));
    CHECK(!fs::exists(side + "copy-box-p" + std::to_string(dead) + "-20260101T000000.db"));
    CHECK(!fs::exists(side + "copy-box-20260101T000000.db"));
    CHECK(has(notes(), "cfg " + side + "copy-box-p" + std::to_string(::getpid()) + "-"));
    c.shutdown();
}

TEST_CASE(a_folder) {
    const auto root = fresh_root();
    auto spec = file("data://maps/site/");
    spec.create_if_missing = true;
    spec.backup_on_open = true;
    spec.keep = 1;
    {
        fw::Container c(db_graph(root, spec));
        CHECK(c.configure() == fw::Result::ok);
        CHECK(fs::is_directory(root + "/data/maps/site"));
        CHECK(has(notes(), "cfg " + root + "/data/maps/site data://maps/site/"));
        write_file(root + "/data/maps/site/a.bin", "a");
        c.shutdown();
    }
    fw::Container c(db_graph(root, spec));
    CHECK(c.configure() == fw::Result::ok);
    const auto b = fw::data::list_backups(root + "/data/maps/site/");
    CHECK(b.size() == 1 && b[0].clean && read_file(b[0].path + "/a.bin") == "a");
    c.shutdown();
}

TEST_CASE(a_read_user_needs_the_file) {
    const auto root = fresh_root();
    Log log;
    fw::Container::Options o;
    o.log = log.sink();
    {
        fw::Container c(db_graph(root, file("data://site.db"), "dbread"), o);
        CHECK(c.configure() == fw::Result::error);
        CHECK(has(log.get(), "a read user does not create it"));
    }
    write_file(root + "/data/site.db", "");
    fw::Container c(db_graph(root, file("data://site.db"), "dbread"));
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    c.push("u.x", fw::make_msg(1, fw::Time{1}));
    CHECK(wait_until([&] { return seen("read " + root + "/data/site.db"); }));
    c.shutdown();
    CHECK(!fs::exists(root + "/data/site.db.backups/state.json"));  // a reader leaves no mark
}

TEST_CASE(store_loads_and_saves) {
    const auto root = fresh_root();
    auto g = [&](bool create) {
        fw::GraphSpec g;
        g.root = root;
        auto& r = g.box("box").resources["cnt"];
        r.type = "test/Counter";
        r.store = "data://cnt.txt";
        r.create_if_missing = create;
        g.add("k", "count").connect("cnt", "k.c");
        return g;
    };
    {
        Log log;
        fw::Container::Options o;
        o.log = log.sink();
        fw::Container c(g(false), o);
        CHECK(c.configure() == fw::Result::error);
        CHECK(has(log.get(),
                  "cnt.txt does not exist (set create_if_missing: true to start with the type's default value)"));
    }
    for (int run = 1; run <= 2; ++run) {
        fw::Container c(g(true));
        CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
        c.push("k.x", fw::make_msg(1, fw::Time{1}));
        c.push("k.x", fw::make_msg(2, fw::Time{2}));
        CHECK(wait_until([&] { return c.stats().resources.size() == 1 && c.stats().resources[0].writes == 2; }));
        c.shutdown();
        CHECK(read_file(root + "/data/cnt.txt") == std::to_string(2 * run));  // the second run loaded 2
    }
    CHECK(!fs::exists(root + "/data/cnt.txt.backups/state.json"));
}

TEST_CASE(fw_data_restore) {
    const auto root = fresh_root();
    const std::string path = root + "/data/site.db";
    write_file(path, "one");
    auto spec = file("data://site.db");
    spec.backup_on_open = true;
    spec.keep = 3;
    {
        fw::Container c(db_graph(root, spec));
        CHECK(c.configure() == fw::Result::ok);
        c.shutdown();
    }
    write_file(path, "two");
    std::string note;
    CHECK(fw::data::restore_backup(path, 0, note).empty());
    CHECK(read_file(path) == "one");
    CHECK(note.find("the current file is backup") != std::string::npos);
    const auto b = fw::data::list_backups(path);
    CHECK(b.size() == 2 && read_file(b[0].path) == "two");
    CHECK(!fw::data::restore_backup(path, 9, note).empty());
}

// A copy has the source's mode, set by path: Docker Desktop's macOS bind mounts accept fchmod(fd) without applying it.
// Run this file with TMPDIR on such a mount to check it there.
TEST_CASE(copies_keep_the_mode_and_the_owner_can_read_them) {
    const auto mode = [](const std::string& p) { return fs::status(p).permissions() & fs::perms::mask; };
    const auto rw_r = fs::perms::owner_read | fs::perms::owner_write | fs::perms::group_read;
    const auto rw = fs::perms::owner_read | fs::perms::owner_write;
    const auto root = fresh_root();
    const std::string path = root + "/data/site.db";
    write_file(path, "one");
    fs::permissions(path, rw_r);
    auto spec = file("data://site.db");
    spec.backup_on_open = true;
    spec.keep = 3;
    {
        fw::Container c(db_graph(root, spec));
        CHECK(c.configure() == fw::Result::ok);
        c.shutdown();
    }
    auto b = fw::data::list_backups(path);
    CHECK(b.size() == 1 && mode(b[0].path) == rw_r);
    // A backup made the way an older fw (fs::copy_file) made it: on a macOS bind mount it shows 0200 but can be read
    std::string note;
    fs::remove(b[0].path);
    int fd = ::open(b[0].path.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0200);
    CHECK(fd >= 0 && ::fchmod(fd, 0644) == 0 && ::write(fd, "one", 3) == 3);
    ::close(fd);
    CHECK(fw::data::restore_backup(path, 0, note).empty());
    CHECK(read_file(path) == "one" && (mode(path) & fs::perms::owner_read) != fs::perms::none);
    // A write-only source that can still be opened (root on a plain disk) gives a copy its owner can read. Where it
    // cannot be opened, restoring reports it (a real 0200 on a macOS bind mount, or another user).
    b = fw::data::list_backups(path);
    fs::permissions(b[0].path, fs::perms::owner_write);
    fd = ::open(b[0].path.c_str(), O_RDONLY);
    if (fd >= 0) {
        ::close(fd);
        CHECK(fw::data::restore_backup(path, 0, note).empty());
        CHECK(mode(path) == rw);
    } else {
        CHECK(fw::data::restore_backup(path, 0, note).find("Permission denied") != std::string::npos);
    }
    // A folder: its files and subfolders too
    const std::string dir = root + "/data/map";
    fs::create_directories(dir + "/sub");
    write_file(dir + "/sub/tile", "t");
    fs::permissions(dir + "/sub/tile", rw_r);
    auto folder = file("data://map/");
    folder.backup_on_open = true;
    folder.keep = 1;
    {
        fw::Container c(db_graph(root, folder));
        CHECK(c.configure() == fw::Result::ok);
        c.shutdown();
    }
    b = fw::data::list_backups(dir);
    CHECK(b.size() == 1 && mode(b[0].path + "/sub/tile") == rw_r && read_file(b[0].path + "/sub/tile") == "t");
}

TEST_CASE(load_checks) {
    const auto root = fresh_root();
    using AC = fw::ResourceSpec::AfterCrash;
    auto e = [&](std::function<void(fw::ResourceSpec&)> f, const std::string& user = "DbUser") {
        auto s = file("data://site.db");
        f(s);
        return errors(db_graph(root, s, user));
    };
    CHECK(has(e([](auto& s) { s.type = "test/Counter"; }), "a file resource (plugin:) has no type"));
    CHECK(has(e([](auto& s) { s.plugin = "out://site.db"; }), "plugin is a data:// URI, not 'out://site.db'"));
    CHECK(has(e([](auto& s) { s.plugin = "data://site.db#/x"; }), "names a file or a folder: no #fragment or :port"));
    CHECK(has(e([](auto& s) { s.backup_on_open = true; }), "backup_on_open needs keep: N"));
    CHECK(has(e([](auto& s) { s.keep = 2; }), "keep applies with backup_on_open"));
    CHECK(has(e([](auto& s) { s.after_crash = AC::restore_last_clean; }),
              "restore_last_clean restores a backup: it needs backup_on_open"));
    CHECK(
        has(e([](auto& s) { s.copy_on_open = s.create_if_missing = true; }), "copy_on_open leaves the file as it is"));
    CHECK(has(e([](auto& s) {
                  s.backup_on_open = true;
                  s.keep = 1;
                  s.validate = "not_x";
              }),
              "validate picks the backup after_crash: restore_last_clean restores"));
    CHECK(has(e([](auto& s) {
                  s.backup_on_open = true;
                  s.keep = 1;
                  s.after_crash = AC::restore_last_clean;
                  s.validate = "sqlite";
              }),
              "validate: sqlite is not registered"));
    CHECK(has(e([](auto& s) { s.create_if_missing = true; }, "dbread"), "is only read (no read_write user)"));
    CHECK(e([](auto& s) { s.copy_on_open = true; }, "dbread").empty());
    {  // one read_write user per file, in one box: the same resource, also on a copy
        for (bool copy : {false, true}) {
            fw::GraphSpec g;
            g.root = root;
            auto s = file("data://site.db");
            s.copy_on_open = copy;
            g.box("a").resources["db"] = s;
            g.add("u1", "DbUser", "a").add("u2", "DbUser", "a").connect("db", "u1.db").connect("db", "u2.db");
            CHECK(has(errors_in(g, "a"), "'u1' and 'u2' both use resource 'db' read_write"));
        }
        fw::GraphSpec g;  // one writer and a reader stay fine
        g.root = root;
        g.box("a").resources["db"] = file("data://site.db");
        g.add("u1", "DbUser", "a").add("u2", "dbread", "a").connect("db", "u1.db").connect("db", "u2.db");
        CHECK(errors_in(g, "a").empty());
    }
    {  // one read_write user per file, across boxes
        fw::GraphSpec g;
        g.root = root;
        g.box("a").resources["db1"] = file("data://site.db");
        g.box("b").resources["db2"] = file("data://site.db");
        g.add("u1", "DbUser", "a").add("u2", "DbUser", "b").connect("db1", "u1.db").connect("db2", "u2.db");
        CHECK(has(errors_in(g, "a"), "'resource db1' and 'resource db2' both write"));
        fw::Container::Options opts;
        opts.box = "a";
        bool marked = false;
        for (const auto& d : fw::Container(g, opts).validate().diagnostics)  // both, on the graph
            if (d.where.rule == "file_writer") marked = d.where.resources == std::vector<std::string>{"db1", "db2"};
        CHECK(marked);
        g.blocks[1].type = "dbread";  // a reader in the other box is fine
        const auto left = errors_in(g, "b");
        CHECK(left.empty());
        for (const auto& x : left) std::printf("    error: %s\n", x.c_str());
    }
    {
        fw::GraphSpec g;
        g.root = root;
        auto& r = g.box("box").resources["p"];
        r.type = "test/Plain";
        r.store = "data://p.bin";
        g.add("k", "plain").connect("p", "k.c");
        CHECK(has(errors(g), "store: needs fw_save(const test/Plain&"));
        r.store.clear();
        r.create_if_missing = true;
        CHECK(has(errors(g), "apply to a file (plugin: data://...) or a store:"));
        r.type = "test/Counter";
        r.store = "data://c.txt";
        r.after_crash = AC::use_as_is;
        g.blocks[0].type = "count";
        CHECK(has(errors(g), "after_crash does not apply to store:"));
    }
}

int main() { return fwtest::run_all(); }
