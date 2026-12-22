// The pending layer: entries per config file, diff against the YAML now (conflicts), commit of whole groups
// into the file (comments kept, backup in .fw/history), PERSIST(never), discard
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include <unistd.h>

#include "check.hpp"
#include "fw/pending.hpp"

namespace {

namespace fs = std::filesystem;

struct Project {
    fs::path root;
    Project() {
        root = fs::temp_directory_path() / ("fw_pending_" + std::to_string(::getpid()));
        fs::remove_all(root);
        fs::create_directories(root / "config" / "sub");
    }
    ~Project() { fs::remove_all(root); }
    std::string r() const { return root.string(); }
    void write(const std::string& rel, const std::string& text) const { std::ofstream(root / rel) << text; }
    std::string read(const std::string& rel) const {
        std::ifstream f(root / rel);
        std::ostringstream ss;
        ss << f.rdbuf();
        return ss.str();
    }
};

fw::PendingEntry entry(std::string key, std::string value, std::optional<std::string> base, std::string group,
                       std::string scope = {}, bool persist = true) {
    return {std::move(key), std::move(value), std::move(base), std::move(scope), std::move(group), persist};
}

}  // namespace

TEST_CASE(entries_round_trip_and_files_are_listed) {
    Project p;
    const std::vector<fw::PendingEntry> es = {entry("/kp", "2.5", "1.0", "gains"),
                                              entry("/name", "\"a \\\"b\\\"\"", std::nullopt, "")};
    fw::write_pending(p.r(), "sub/cam.yaml", es);
    const auto back = fw::read_pending(p.r(), "sub/cam.yaml");
    CHECK(back.size() == 2 && back[0].key == "/kp" && back[0].value == "2.5" && back[0].base == std::string("1.0") &&
          back[0].group == "gains" && back[0].persist && back[1].value == "\"a \\\"b\\\"\"" && !back[1].base);
    CHECK(fw::pending_files(p.r()) == std::vector<std::string>{"sub/cam.yaml"});
    fw::write_pending(p.r(), "sub/cam.yaml", {});  // empty: the file goes
    CHECK(fw::pending_files(p.r()).empty() && fw::read_pending(p.r(), "sub/cam.yaml").empty());
}

TEST_CASE(diff_shows_the_yaml_value_and_conflicts) {
    Project p;
    p.write("config/g.yaml", "kp: 1.0   # gain\nki: 0.2\n");
    fw::write_pending(p.r(), "g.yaml",
                      {entry("/kp", "2.5", "1.0", "gains"), entry("/ki", "0.3", "0.1", "gains"),
                       entry("/kd", "0.05", std::nullopt, "gains")});
    const auto d = fw::diff_pending(p.r());
    CHECK(d.size() == 3);
    CHECK(d[0].now == std::string("1.0") && !d[0].conflict);  // same as when it was made
    CHECK(d[1].now == std::string("0.2") && d[1].conflict);   // the file says 0.2, the change was made against 0.1
    CHECK(!d[2].now && !d[2].conflict);                       // not in the file then, not now
}

TEST_CASE(commit_writes_whole_groups_keeping_comments) {
    Project p;
    p.write("config/g.yaml", "# tuning\nkp: 1.0   # gain\nki: 0.2\ndebug: false\n");
    fw::write_pending(p.r(), "g.yaml",
                      {entry("/kp", "2.5", "1.0", "gains"), entry("/kd", "0.05", std::nullopt, "gains"),
                       entry("/debug", "true", "false", "debug", "", false)});
    const auto r = fw::commit_pending(p.r(), {"", "", "gains", std::nullopt});
    CHECK(r.refused.empty() && r.written.size() == 2);
    CHECK(p.read("config/g.yaml") == "# tuning\nkp: 2.5   # gain\nki: 0.2\ndebug: false\nkd: 0.05\n");
    // the old file is in .fw/history; the PERSIST(never) entry stays pending, never written
    std::size_t backups = 0;
    for (const auto& e : fs::directory_iterator(p.root / ".fw" / "history"))
        backups += e.path().filename().string().rfind("g.yaml.", 0) == 0 ? 1 : 0;
    CHECK(backups == 1);
    const auto left = fw::read_pending(p.r(), "g.yaml");
    CHECK(left.size() == 1 && left[0].key == "/debug");
    CHECK(fw::commit_pending(p.r()).written.empty());  // PERSIST(never): skipped by any commit
}

TEST_CASE(a_conflict_refuses_its_whole_group) {
    Project p;
    p.write("config/g.yaml", "kp: 1.0\nki: 0.9\nrate: 10\n");
    fw::write_pending(
        p.r(), "g.yaml",
        {entry("/kp", "2.5", "1.0", "gains"), entry("/ki", "0.3", "0.2", "gains"), entry("/rate", "20", "10", "")});
    const auto r = fw::commit_pending(p.r());
    CHECK(r.written.size() == 1 && r.written[0].entry.key == "/rate");  // the default group went in
    CHECK(r.refused.size() == 1 &&
          r.refused[0] ==
              "g.yaml group 'gains': the file was edited meanwhile (/ki is 0.9 in the file, the change was "
              "made against 0.2); discard or set it again");
    CHECK(p.read("config/g.yaml") == "kp: 1.0\nki: 0.9\nrate: 20\n");  // kp not written: its group was refused
    CHECK(fw::read_pending(p.r(), "g.yaml").size() == 2);
}

TEST_CASE(scopes_and_discard) {
    Project p;
    p.write("config/all.yaml", "left: {kp: 1}\nright: {kp: 1}\n");
    fw::write_pending(p.r(), "all.yaml",
                      {entry("/left/kp", "2", "1", "gains", "/left"), entry("/right/kp", "3", "1", "gains", "/right")});
    const auto r = fw::commit_pending(p.r(), {"all.yaml", "/left", "", std::nullopt});
    CHECK(r.written.size() == 1 && p.read("config/all.yaml") == "left: {kp: 2}\nright: {kp: 1}\n");
    const auto gone = fw::discard_pending(p.r(), {"all.yaml", "", "gains", std::nullopt});
    CHECK(gone.size() == 1 && gone[0].entry.key == "/right/kp" && fw::pending_files(p.r()).empty());
}

TEST_CASE(an_edit_that_cannot_be_made_writes_nothing) {
    Project p;
    p.write("config/g.yaml", "note: |\n  long text\nkp: 1\n");
    fw::write_pending(p.r(), "g.yaml", {entry("/note", "\"short\"", "\"long text\\n\"", "")});
    auto r = fw::commit_pending(p.r());
    CHECK(r.written.empty() && r.refused.size() == 1 && r.refused[0].find("block scalar") != std::string::npos);
    CHECK(p.read("config/g.yaml") == "note: |\n  long text\nkp: 1\n" && fw::read_pending(p.r(), "g.yaml").size() == 1);
}

int main() { return fwtest::run_all(); }
