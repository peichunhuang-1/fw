// Hot reload: a parameter file that changed is read once its writing is done (closed, or renamed into
// place) and sent when the instance's own fragment changed; a broken or removed file keeps the last value and
// reports degraded until it is fixed; ON_FILE_CHANGED of a user plugin; a change while inactive
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

#include "check.hpp"
#include "fw/config_source.hpp"
#include "fw/fw.hpp"
#include "fw/param_file.hpp"
#include "fw/pending.hpp"
#include "../src/file_watch.hpp"

using namespace std::chrono_literals;

namespace {
struct Gain {
    double k = 0;
};
}  // namespace

FW_PARAMS(Gain, FIELD(k))

namespace {

std::mutex mu;
std::vector<double> ks;  // the gain each call saw
void record(double k) {
    std::lock_guard<std::mutex> lk(mu);
    ks.push_back(k);
}
double last_k() {
    std::lock_guard<std::mutex> lk(mu);
    return ks.empty() ? -1 : ks.back();
}
void clear() {
    std::lock_guard<std::mutex> lk(mu);
    ks.clear();
}

void scaled(const int&, const Gain& g) { record(g.k); }

std::atomic<int> plugin_changes{0};
struct Watched {
    void on_configure(fw::PluginContext& ctx) { ctx.emit("v", 1); }
    void on_changed(fw::PluginContext& ctx) { ctx.emit("v", 100 + ++plugin_changes); }
};
std::atomic<int> watched_v{0};
void take(const int&, const int& v) { watched_v = v; }

}  // namespace

FW_REGISTER_ALGORITHM(scaled, INPUTS(("x", int, trigger, QUEUE(8, drop_oldest)), ("gain", Gain, latest)));
FW_REGISTER_FS_PLUGIN(Watched, PREFIX("watched"), OUTPUTS(("v", int, GUARANTEED)), ON_CONFIGURE(&Watched::on_configure),
                      ON_FILE_CHANGED(&Watched::on_changed));
FW_REGISTER_ALGORITHM(take, INPUTS(("x", int, trigger, QUEUE(8, drop_oldest)), ("v", int, latest)));

namespace {

namespace fs = std::filesystem;

struct Project {
    fs::path root;
    Project() {
        root = fs::temp_directory_path() / ("fw_reload_" + std::to_string(::getpid()));
        fs::remove_all(root);
        fs::create_directories(root / "config");
        fs::create_directories(root / "watched");
    }
    ~Project() { fs::remove_all(root); }
    std::string file(const std::string& rel) const { return (root / rel).string(); }
    // In place: open, write, close (the writer's close is the change)
    void write(const std::string& rel, const std::string& text) const { std::ofstream(file(rel)) << text; }
    // As editors save: a new file renamed over the old one
    void save(const std::string& rel, const std::string& text) const {
        const auto tmp = file(rel) + ".tmp~";
        std::ofstream(tmp) << text;
        fs::rename(tmp, file(rel));
    }
};

bool wait_until(const std::function<bool()>& f, std::chrono::milliseconds limit = 5000ms) {
    const auto end = std::chrono::steady_clock::now() + limit;
    while (std::chrono::steady_clock::now() < end) {
        if (f()) return true;
        std::this_thread::sleep_for(5ms);
    }
    return f();
}

std::uint64_t sent(fw::Container& c, const std::string& block) {
    for (const auto& o : c.stats().outputs)
        if (o.block == block) return o.sent;
    return 0;
}

const fw::BlockHealth* health_of(const fw::BoxStats& s, const std::string& block) {
    for (const auto& h : s.health)
        if (h.block == block) return &h;
    return nullptr;
}

// The gain the block sees now: sends an input until a call reports `want`
bool sees(fw::Container& c, double want) {
    return wait_until([&] {
        c.push("s.x", fw::make_msg(1, fw::Time{1}));
        std::this_thread::sleep_for(10ms);
        return last_k() == want;
    });
}

// The macOS fallback polls: a change shows within about a second; a second change must not land in the same poll
void settle() { std::this_thread::sleep_for(1200ms); }

}  // namespace

TEST_CASE(in_place_and_rename_saves) {
    clear();
    Project p;
    p.write("config/g.yaml", "k: 1\n");
    fw::GraphSpec g;
    g.root = p.root.string();
    g.add("s", "scaled").connect("config://g.yaml", "s.gain");
    fw::Container c(g);
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    CHECK(sees(c, 1));
    p.write("config/g.yaml", "k: 2\n");
    CHECK(sees(c, 2));
    settle();
    p.save("config/g.yaml", "k: 3\n");
    CHECK(sees(c, 3));
    CHECK(sent(c, "config://g.yaml") == 3);  // configure, and one per change
    c.shutdown();
}

TEST_CASE(only_real_changes_of_its_own_part_are_sent) {
    clear();
    Project p;
    p.write("config/all.yaml", "left: {k: 1}\nright: {k: 5}\n");
    fw::GraphSpec g;
    g.root = p.root.string();
    g.add("s", "scaled").add("r", "scaled");
    g.connect("config://all.yaml#/left", "s.gain").connect("config://all.yaml#/right", "r.gain");
    fw::Container c(g);
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    p.write("config/all.yaml", "# a comment\nleft: {k: 2}\nright:\n  k: 5   # same value, other layout\n");
    CHECK(sees(c, 2));
    settle();
    CHECK(sent(c, "config://all.yaml#/left") == 2 && sent(c, "config://all.yaml#/right") == 1);
    p.write("config/all.yaml", "# only comments changed\nleft: {k: 2}\nright: {k: 5}\n");
    settle();
    CHECK(sent(c, "config://all.yaml#/left") == 2 && sent(c, "config://all.yaml#/right") == 1);
    c.shutdown();
}

TEST_CASE(broken_or_removed_file_keeps_the_last_value) {
    clear();
    Project p;
    p.write("config/g.yaml", "k: 1\n");
    fw::GraphSpec g;
    g.root = p.root.string();
    g.add("s", "scaled").connect("config://g.yaml", "s.gain");
    fw::Container c(g);
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    auto health = [&] {
        const auto st = c.stats();
        const auto* h = health_of(st, "config://g.yaml");
        return h ? std::make_pair(h->health, h->message) : std::make_pair(fw::Health::error, std::string("none"));
    };
    p.write("config/g.yaml", "k: [1\n");  // a YAML syntax error
    CHECK(wait_until([&] { return health().first == fw::Health::degraded; }));
    CHECK(health().second.find("keeping the last value") != std::string::npos);
    CHECK(sees(c, 1));
    settle();
    p.write("config/g.yaml", "k: fast\n");  // decodes wrong: every error, with its position
    CHECK(wait_until(
        [&] { return health().second.find("g.yaml:1:4: /k: expected float64, got 'fast'") != std::string::npos; }));
    settle();
    p.write("config/g.yaml", "k: 4\n");  // fixed
    CHECK(sees(c, 4));
    CHECK(wait_until([&] { return health().first == fw::Health::ok; }));
    settle();
    fs::remove(p.file("config/g.yaml"));
    CHECK(wait_until(
        [&] { return health().second.find("cannot be read; keeping the last value") != std::string::npos; }));
    CHECK(sees(c, 4));
    settle();
    p.save("config/g.yaml", "k: 6\n");  // back again
    CHECK(sees(c, 6));
    CHECK(wait_until([&] { return health().first == fw::Health::ok; }));
    c.shutdown();
}

#ifdef __linux__
TEST_CASE(a_slow_writer_is_read_once_it_closes) {
    // Writing takes longer than any fixed wait: nothing is read until the writer closes the file
    clear();
    Project p;
    p.write("config/g.yaml", "k: 1\n");
    fw::GraphSpec g;
    g.root = p.root.string();
    g.add("s", "scaled").connect("config://g.yaml", "s.gain");
    fw::Container c(g);
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    {
        std::FILE* f = std::fopen(p.file("config/g.yaml").c_str(), "w");
        std::fputs("k: ", f);
        std::fflush(f);
        std::this_thread::sleep_for(400ms);  // half written, flushed, still open
        const auto st = c.stats();
        CHECK(health_of(st, "config://g.yaml")->health == fw::Health::ok);
        std::fputs("7\n", f);
        std::fclose(f);
    }
    CHECK(sees(c, 7));
    CHECK(sent(c, "config://g.yaml") == 2);  // no intermediate value
    const auto st = c.stats();
    CHECK(health_of(st, "config://g.yaml")->health == fw::Health::ok);
    c.shutdown();
}
#endif

TEST_CASE(user_plugin_on_file_changed) {
    plugin_changes = 0;
    watched_v = 0;
    Project p;
    p.write("watched/w.bin", "a");
    fw::GraphSpec g;
    g.root = p.root.string();
    g.add("t", "take").connect("watched://w.bin", "t.v");
    fw::Container c(g);
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    p.write("watched/w.bin", "b");
    CHECK(wait_until([&] {
        c.push("t.x", fw::make_msg(1, fw::Time{1}));
        std::this_thread::sleep_for(10ms);
        return watched_v == 101;
    }));
    c.shutdown();
}

TEST_CASE(a_change_while_inactive_is_there_after_activate) {
    clear();
    Project p;
    p.write("config/g.yaml", "k: 1\n");
    fw::GraphSpec g;
    g.root = p.root.string();
    g.add("s", "scaled").connect("config://g.yaml", "s.gain");
    fw::Container c(g);
    CHECK(c.configure() == fw::Result::ok);  // inactive: watched, nothing runs
    p.write("config/g.yaml", "k: 8\n");
    CHECK(wait_until([&] { return sent(c, "config://g.yaml") == 2; }));
    CHECK(c.activate() == fw::Result::ok);
    CHECK(sees(c, 8));
    c.shutdown();
}

#ifdef __linux__
// Linux file times are coarse: a same-size rewrite within one tick keeps size, mtime and inode. Made certain here by
// putting the old mtime back; the change must still be seen (inotify tells it, the content decides it). macOS
// polling (development only) can only see what the file's stamp shows.
TEST_CASE(a_same_size_rewrite_with_the_same_stamp_is_seen) {
    for (int round = 0; round < 10; ++round) {
        clear();
        Project p;
        p.write("config/g.yaml", "k: 1\n");
        fw::GraphSpec g;
        g.root = p.root.string();
        g.add("s", "scaled").connect("config://g.yaml", "s.gain");
        fw::Container c(g);
        CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
        CHECK(sees(c, 1));
        const auto file = p.file("config/g.yaml");
        const auto t = fs::last_write_time(file);
        p.write("config/g.yaml", "k: " + std::to_string(2 + round % 7) + "\n");
        fs::last_write_time(file, t);
        CHECK(sees(c, 2 + round % 7));
        c.shutdown();
    }
}
#endif

TEST_CASE(pending_overlay_and_the_set_check) {
    // The process side of fw params set: the block's own structure checks a value; the overlay is the
    // effective value on top of the YAML; clearing it returns to the file
    clear();
    Project p;
    p.write("config/g.yaml", "k: 1   # gain\n");
    fw::GraphSpec g;
    g.root = p.root.string();
    g.add("s", "scaled").connect("config://g.yaml", "s.gain");
    fw::Container c(g);
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    const std::string path = p.file("config/g.yaml");
    auto ok = fw::config_check_set(path, "/k", "2.5");
    CHECK(ok.held && ok.errors.empty() && ok.scope.empty() && ok.group.empty() && ok.persist && ok.has_base &&
          ok.base == "1");
    auto bad = fw::config_check_set(path, "/k", "fast");
    CHECK(bad.held && bad.errors.size() == 1 &&
          bad.errors[0].find("/k: expected float64, got 'fast'") != std::string::npos);
    auto unknown = fw::config_check_set(path, "/kk", "1");
    CHECK(unknown.held && !unknown.errors.empty() &&
          unknown.errors[0].find("unknown key 'kk' in Gain (did you mean 'k'?)") != std::string::npos);
    CHECK(!fw::config_check_set(p.file("config/other.yaml"), "/k", "1").held);
    // the overlay: applied by reloading, removed the same way
    fw::config_set_overlay(path, {{"/k", "2.5"}});
    c.reload_file(path);
    CHECK(sees(c, 2.5));
    fw::config_set_overlay(path, {});
    c.reload_file(path);
    CHECK(sees(c, 1));
    const auto files = fw::config_held_files();
    CHECK(files.size() == 1 && files[0].first == path && files[0].second == p.root.string());
    c.shutdown();
}

TEST_CASE(a_start_says_pending_changes_wait) {
    Project p;
    p.write("config/g.yaml", "k: 1\n");
    fw::write_pending(p.root.string(), "g.yaml", {{"/k", "3", std::string("1"), "", "", true}});
    std::vector<std::string> log;
    std::mutex lm;
    fw::GraphSpec g;
    g.root = p.root.string();
    g.add("s", "scaled").connect("config://g.yaml", "s.gain");
    fw::Container c(g, {nullptr, [&](fw::Severity, const std::string& m) {
                            std::lock_guard<std::mutex> lk(lm);
                            log.push_back(m);
                        }});
    CHECK(c.configure() == fw::Result::ok);
    bool told = false;
    {
        std::lock_guard<std::mutex> lk(lm);
        for (const auto& m : log)
            told = told ||
                   m == "plugin 'config://g.yaml': 1 pending change(s) of this file are not applied (a start reads "
                        "the YAML file only); review them with fw params diff";
    }
    CHECK(told);
    c.shutdown();
}

// A file whose folder cannot be watched (here: it is not there yet) is not left without a word: it is polled, as
// where there is no inotify, while the others are watched as ever
TEST_CASE(a_file_whose_folder_cannot_be_watched_is_polled) {
    const fs::path dir = fs::temp_directory_path() / ("fw_watch_test_" + std::to_string(::getpid()));
    fs::remove_all(dir);
    fs::create_directories(dir / "here");
    const std::string late = (dir / "later" / "a.yaml").string(), there = (dir / "here" / "b.yaml").string();
    std::ofstream(there) << "k: 1\n";
    std::mutex mu;
    std::map<std::string, int> told;
    const auto count = [&](const std::string& path) {
        std::lock_guard<std::mutex> lk(mu);
        return told[path];
    };
    {
        fw::internal::FileWatcher w({late, there}, [&](const std::string& path) {
            std::lock_guard<std::mutex> lk(mu);
            ++told[path];
        });
        fs::create_directories(dir / "later");
        std::ofstream(late) << "k: 1\n";
        CHECK(wait_until([&] { return count(late) == 1; }));
        std::ofstream(there) << "k: 22\n";
        CHECK(wait_until([&] { return count(there) >= 1; }));
        std::ofstream(late) << "k: 333\n";
        CHECK(wait_until([&] { return count(late) == 2; }));
    }
    fs::remove_all(dir);
}

// A sub-graph instance's config overrides: its config:// is its own plugin instance, the
// overrides merged key by key on the file; a change of either file reloads; a mistake in the overrides is told at
// the overrides file's line; fw params' check takes keys of the overrides file
TEST_CASE(a_sub_graph_instance_s_config_overrides) {
    clear();
    Project p;
    p.write("config/g.yaml", "k: 1\n");
    p.write("config/over.yaml", "left:\n  g.yaml:\n    k: 5\n");
    fw::GraphSpec g;
    g.root = p.root.string();
    g.add("left__s", "scaled").add("right__s", "scaled");
    fw::GraphSpec::Edge e;
    e.from = "config://g.yaml";
    e.to = "left__s.gain";
    e.scope.instance = "left";
    e.scope.overrides = "config://over.yaml#/left";
    g.edges.push_back(e);
    e.to = "right__s.gain";  // no pin: the file's own value
    e.scope = {};
    e.scope.instance = "right";
    g.edges.push_back(e);
    auto left_sees = [&](fw::Container& c, double want) {
        return wait_until([&] {
            c.push("left__s.x", fw::make_msg(1, fw::Time{1}));
            std::this_thread::sleep_for(10ms);
            return last_k() == want;
        });
    };
    {
        fw::Container c(g);
        CHECK(c.validate().ok());
        for (const auto& x : c.validate().errors) std::printf("  %s\n", x.c_str());
        CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
        CHECK(left_sees(c, 5));
        CHECK(sent(c, "left:config://g.yaml") > 0 && sent(c, "config://g.yaml") > 0);
        settle();
        p.write("config/over.yaml", "left:\n  g.yaml:\n    k: 7\n");
        CHECK(left_sees(c, 7));
        settle();
        p.write("config/over.yaml", "left: {}\n");  // nothing overridden: the file's value
        CHECK(left_sees(c, 1));
        settle();
        p.write("config/g.yaml", "k: 3\n");
        CHECK(left_sees(c, 3));
        // fw params set left:'config://g.yaml#/k': the key of the overrides file, checked on the merged value
        const std::string over = p.file("config/over.yaml");
        auto r = fw::config_check_set(over, "/left/g.yaml/k", "9");
        CHECK(r.held && r.errors.empty() && r.scope == "/left/g.yaml");
        for (const auto& x : r.errors) std::printf("  %s\n", x.c_str());
        r = fw::config_check_set(over, "/left/g.yaml/k", "fast");
        CHECK(r.held && !r.errors.empty() && r.errors[0].find("over.yaml") != std::string::npos);
        bool listed = false;
        for (const auto& o : fw::config_held_overrides())
            listed = listed || (o.instance == "left" && o.file == "config://g.yaml" && o.path == over &&
                                o.pointer == "/left/g.yaml");
        CHECK(listed);
        c.deactivate();
        c.cleanup();
    }
    // A wrong type in the overrides: told at the overrides file's line
    p.write("config/over.yaml", "left:\n  g.yaml:\n    k: fast\n");
    const auto report = fw::Container(g).validate();
    bool at_line = false;
    for (const auto& x : report.errors) at_line = at_line || x.find("over.yaml:3:") != std::string::npos;
    CHECK(at_line);
    for (const auto& x : report.errors) std::printf("  %s\n", x.c_str());
}

int main() {
    fw::register_config_source();
    return fwtest::run_all();
}
