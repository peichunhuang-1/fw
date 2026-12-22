// Where an installed package's files are read and written: the package itself is read-only, what a run writes goes to
// the runtime folder (fw/runtime_dir.hpp), and a sub-graph's instance has its own out://, state:// and data://.

#include <cstdlib>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <unistd.h>

#include "box_test.hpp"
#include "check.hpp"
#include "fw/runtime_dir.hpp"

namespace fs = std::filesystem;
using fwtest::TempFolder;

namespace {

// An environment variable for one case, put back afterwards
struct Env {
    std::string name;
    std::optional<std::string> was;
    Env(std::string n, const char* value) : name(std::move(n)) {
        if (const char* v = std::getenv(name.c_str())) was = v;
        if (value) ::setenv(name.c_str(), value, 1);
        else ::unsetenv(name.c_str());
    }
    ~Env() {
        if (was) ::setenv(name.c_str(), was->c_str(), 1);
        else ::unsetenv(name.c_str());
    }
    Env(const Env&) = delete;
    Env& operator=(const Env&) = delete;
};

struct Read {
    std::string prefix, file, to;  // to: relative to the test's folder
    bool for_write = false;
};
void resolves(const TempFolder& t, const std::string& package, const std::string& runtime,
              const std::vector<Read>& wanted, const fw::UriScope& scope = {}) {
    for (const auto& w : wanted) {
        const std::string got = fw::resolve_uri_path(t.path(package), t.path(runtime), w.prefix, w.file, w.for_write,
                                                     scope);
        if (got != t.path(w.to))
            std::printf("    %s://%s%s: %s\n", w.prefix.c_str(), w.file.c_str(), w.for_write ? " (to write)" : "",
                        got.c_str());
        CHECK(got == t.path(w.to));
    }
}

}  // namespace

TEST_CASE(a_project_run_in_place_reads_and_writes_its_own_files) {
    TempFolder t("runtime_dir");
    t.write("nav/config/slam.yaml", "a: 1\n");
    for (const bool write : {false, true})
        resolves(t, "nav", "nav",
                 {{"config", "slam.yaml", "nav/config/slam.yaml", write},
                  {"data", "map", "nav/data/map", write},
                  {"out", "log.txt", "nav/out/log.txt", write},
                  {"state", "pose.bin", "nav/state/pose.bin", write}});
}

TEST_CASE(an_installed_package_is_read_and_the_runtime_folder_written) {
    TempFolder t("runtime_dir");
    t.write("share/nav/config/slam.yaml", "a: 1\n");
    t.write("share/nav/data/map/tiles.bin", "tiles");
    resolves(t, "share/nav", "home/nav",
             {{"config", "slam.yaml", "share/nav/config/slam.yaml"},
              {"config", "slam.yaml", "home/nav/config/slam.yaml", true},
              {"config", "none.yaml", "share/nav/config/none.yaml"},  // the error then names the package's
              {"data", "map/tiles.bin", "share/nav/data/map/tiles.bin"},
              {"data", "map/tiles.bin", "home/nav/data/map/tiles.bin", true},
              {"data", "new.bin", "home/nav/data/new.bin"},
              {"out", "log.txt", "home/nav/out/log.txt"},
              {"state", "pose.bin", "home/nav/state/pose.bin"},
              {"bags", "run.mcap", "home/nav/bags/run.mcap"}});

    // A default is copied before its first write and read from there on; a copy that was changed stays
    std::string why;
    CHECK(fw::seed_runtime_file(t.path("share/nav"), t.path("home/nav"), "config", "slam.yaml", why) && why.empty());
    CHECK(t.read("home/nav/config/slam.yaml") == "a: 1\n");
    t.write("home/nav/config/slam.yaml", "a: 2\n");
    CHECK(fw::seed_runtime_file(t.path("share/nav"), t.path("home/nav"), "config", "slam.yaml", why));
    CHECK(t.read("home/nav/config/slam.yaml") == "a: 2\n" && t.read("share/nav/config/slam.yaml") == "a: 1\n");
    resolves(t, "share/nav", "home/nav", {{"config", "slam.yaml", "home/nav/config/slam.yaml"}});
    // Nothing to copy is no error: the block that reads it says what is missing
    CHECK(fw::seed_runtime_file(t.path("share/nav"), t.path("home/nav"), "config", "none.yaml", why) && why.empty());
    CHECK(!fs::exists(t.path("home/nav/config/none.yaml")));
}

TEST_CASE(a_default_that_was_installed_read_only_is_copied_to_be_written) {
    TempFolder t("runtime_dir");
    t.write("share/nav/config/slam.yaml", "a: 1\n");
    fs::permissions(t.path("share/nav/config/slam.yaml"), fs::perms::owner_read | fs::perms::others_read);
    std::string why;
    CHECK(fw::seed_runtime_file(t.path("share/nav"), t.path("home/nav"), "config", "slam.yaml", why));
    const auto mode = fs::status(t.path("home/nav/config/slam.yaml")).permissions();
    CHECK((mode & fs::perms::owner_write) != fs::perms::none);
    // Where nothing can be made: said with the path
    t.write("home/file", "");
    CHECK(!fw::seed_runtime_file(t.path("share/nav"), t.path("home/file"), "config", "slam.yaml", why));
    CHECK(why.find("cannot create " + t.path("home/file/config")) == 0);
}

TEST_CASE(each_instance_of_a_sub_graph_has_its_own_files) {
    TempFolder t("runtime_dir");
    t.write("share/nav/config/slam.yaml", "a: 1\n");
    t.write("share/nav/data/map.bin", "the package's");
    fw::UriScope left;
    left.instance = "nav/left";
    resolves(t, "share/nav", "home/nav",
             {{"out", "log.txt", "home/nav/out/nav/left/log.txt"},
              {"state", "pose.bin", "home/nav/state/nav/left/pose.bin"},
              {"data", "map.bin", "share/nav/data/map.bin"},
              {"data", "map.bin", "home/nav/data/nav/left/map.bin", true},
              {"data", "new.bin", "home/nav/data/nav/left/new.bin"},
              {"config", "slam.yaml", "share/nav/config/slam.yaml"}},  // every instance's: its overrides differ
             left);
    t.write("home/nav/data/map.bin", "the robot's");  // what the robot has comes before the package's
    resolves(t, "share/nav", "home/nav", {{"data", "map.bin", "home/nav/data/map.bin"}}, left);

    std::string why;
    CHECK(fw::seed_instance_data(t.path("share/nav"), t.path("home/nav"), "map.bin", left, why) ==
          t.path("home/nav/data/nav/left/map.bin"));
    CHECK(why.empty() && t.read("home/nav/data/nav/left/map.bin") == "the robot's");
    t.write("home/nav/data/nav/left/map.bin", "its own");
    CHECK(!fw::seed_instance_data(t.path("share/nav"), t.path("home/nav"), "map.bin", left, why).empty());
    CHECK(t.read("home/nav/data/nav/left/map.bin") == "its own");
    resolves(t, "share/nav", "home/nav", {{"data", "map.bin", "home/nav/data/nav/left/map.bin"}}, left);
}

TEST_CASE(a_sub_graph_of_another_package_reads_that_package) {
    TempFolder t("runtime_dir");
    t.write("share/slam/config/slam.yaml", "a: 1\n");
    t.write("share/slam/data/words/a.bin", "a");
    t.write("share/slam/data/words/b/c.bin", "c");
    fw::UriScope scope;
    scope.instance = "slam";
    scope.package_root = t.path("share/slam");
    resolves(t, "nav", "nav",
             {{"config", "slam.yaml", "share/slam/config/slam.yaml"},
              {"config", "slam.yaml", "share/slam/config/slam.yaml", true},  // read-only: the write then fails
              {"data", "words", "share/slam/data/words"},
              {"data", "words", "nav/data/slam/words", true},
              {"out", "log.txt", "nav/out/slam/log.txt"},
              {"bags", "run.mcap", "nav/bags/run.mcap"},
              {"models", "net.onnx", "nav/models/net.onnx"}},
             scope);
    t.write("share/slam/models/net.onnx", "");
    resolves(t, "nav", "nav", {{"models", "net.onnx", "share/slam/models/net.onnx"}}, scope);

    std::string why;  // a folder is copied whole
    CHECK(fw::seed_instance_data(t.path("nav"), t.path("nav"), "words/", scope, why) == t.path("nav/data/slam/words/"));
    CHECK(why.empty() && t.read("nav/data/slam/words/a.bin") == "a" && t.read("nav/data/slam/words/b/c.bin") == "c");
}

TEST_CASE(which_folder_a_run_writes_to) {
    TempFolder t("runtime_dir");
    t.write("share/nav/fw_manifest.json", "{}");
    t.write("share/nav/package.xml", "<package><name>my_nav</name></package>");
    t.write("ws/nav/fw_manifest.json", "{}");
    t.write("ws/nav/CMakeLists.txt", "");
    const std::string installed = t.path("share/nav"), source = t.path("ws/nav");
    CHECK(fw::is_installed_package_root(installed) && !fw::is_installed_package_root(source));
    Env no_dir("FW_RUNTIME_DIR", nullptr), xdg("XDG_DATA_HOME", nullptr), home("HOME", t.path("home").c_str());
    CHECK(fw::resolve_runtime_dir(source) == source);
    CHECK(fw::resolve_runtime_dir(installed) == t.path("home/.local/share/fw/my_nav"));
    CHECK(fw::resolve_runtime_dir("").empty());
    {
        Env data("XDG_DATA_HOME", t.path("data").c_str());
        CHECK(fw::resolve_runtime_dir(installed) == t.path("data/fw/my_nav"));
        Env dir("FW_RUNTIME_DIR", t.path("elsewhere/x/..").c_str());
        CHECK(fw::resolve_runtime_dir(installed) == t.path("elsewhere/"));
        CHECK(fw::resolve_runtime_dir(source) == t.path("elsewhere/"));
        CHECK(fw::resolve_runtime_dir(installed, t.path("given")) == t.path("given"));
    }
    Env nowhere("HOME", nullptr);
    CHECK(fw::resolve_runtime_dir(installed) == "/tmp/fw/my_nav");
}

TEST_CASE(a_runtime_folder_that_cannot_be_written_says_what_to_set) {
    TempFolder t("runtime_dir");
    std::string why;
    CHECK(fw::ensure_writable_runtime_dir(t.path("a/b/c"), why) && fs::is_directory(t.path("a/b/c")));
    CHECK(!fw::ensure_writable_runtime_dir("", why) && why.find("--runtime-dir") != std::string::npos);
    t.write("file", "");
    CHECK(!fw::ensure_writable_runtime_dir(t.path("file/sub"), why));
    CHECK(why.find(t.path("file/sub")) != std::string::npos && why.find("FW_RUNTIME_DIR") != std::string::npos);
    if (::geteuid() == 0) return;  // root writes everywhere
    fs::permissions(t.path("a"), fs::perms::owner_read | fs::perms::owner_exec);
    CHECK(!fw::ensure_writable_runtime_dir(t.path("a"), why) && why.find("is not writable") != std::string::npos);
    fs::permissions(t.path("a"), fs::perms::owner_all);
}

int main() { return fwtest::run_all(); }
