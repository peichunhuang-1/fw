// fw_agent and fw params end to end (§4.8, §4.11, M4 S3): a box keeps a link; set is checked by the box's own
// structure, applied at once and kept pending; diff, commit (comments kept), discard, a conflict; the agent started
// again by the box when it went away; a box ending without goodbye; the agent leaving when idle
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <signal.h>
#include <sstream>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "check.hpp"
#include "fw/agent.hpp"
#include "fw/fw.hpp"
#include "fw/param_file.hpp"
#include "fw/pending.hpp"

using namespace std::chrono_literals;

namespace {
struct Gain {
    double k = 0;
};
}  // namespace

FW_PARAMS(Gain, FIELD(k))

namespace {
struct Calib {  // an algorithm proposes it (§4.8): ext waits for commit, bias applies at once
    double ext = 0;
    double bias = 0;
};
}  // namespace

FW_PARAMS(Calib, FIELD(ext), GROUP("live", APPLY(immediate), FIELD(bias, DEFAULT(0))))

namespace {
std::mutex mu;
double seen_k = -1;
void scaled(const int&, const Gain& g) {
    std::lock_guard<std::mutex> lk(mu);
    seen_k = g.k;
}
double k_now() {
    std::lock_guard<std::mutex> lk(mu);
    return seen_k;
}
}  // namespace

FW_REGISTER_ALGORITHM(scaled, INPUTS(("x", int, trigger, QUEUE(8, drop_oldest)), ("gain", Gain, latest)));

namespace {
double seen_ext = -1, seen_bias = -1;
void calibrated(const int&, const Calib& c) {
    std::lock_guard<std::mutex> lk(mu);
    seen_ext = c.ext;
    seen_bias = c.bias;
}
void calibrate(const int& x, Calib& out) {
    out.ext = x;
    out.bias = x * 0.5;
}
void regain(const int& x, Gain& out) { out.k = x; }
}  // namespace

FW_REGISTER_ALGORITHM(calibrated, INPUTS(("x", int, trigger, QUEUE(8, drop_oldest)), ("cal", Calib, latest)));
FW_REGISTER_ALGORITHM(calibrate, INPUTS(("x", int, trigger, QUEUE(8, drop_oldest))), OUTPUTS(("cal", Calib)));
void keepdb(const int&, fw::File&) {}
FW_REGISTER_ALGORITHM(keepdb, INPUTS(("x", int, trigger)), RESOURCES(("db", fw::File, read_write)));
FW_REGISTER_ALGORITHM(regain, INPUTS(("x", int, trigger, QUEUE(8, drop_oldest))), OUTPUTS(("g", Gain)));

namespace {

namespace fs = std::filesystem;

const fs::path tmp = fs::temp_directory_path() / ("fw_agent_test_" + std::to_string(::getpid()));
const fs::path project = tmp / "proj";

std::string read(const fs::path& p) {
    std::ifstream f(p);
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

bool wait_until(const std::function<bool()>& f, std::chrono::milliseconds limit = 8000ms) {
    const auto end = std::chrono::steady_clock::now() + limit;
    while (std::chrono::steady_clock::now() < end) {
        if (f()) return true;
        std::this_thread::sleep_for(20ms);
    }
    return f();
}

// fw params ..., run in the project: its exit code and what it printed
struct Out {
    int code;
    std::string text;
};
Out run_fw(const std::string& args) {
    const std::string cmd = "cd '" + project.string() + "' && '" FW_BIN_DIR "/fw' " + args + " 2>&1";
    Out o{0, {}};
    FILE* p = ::popen(cmd.c_str(), "r");
    std::array<char, 512> b;
    while (std::fgets(b.data(), b.size(), p)) o.text += b.data();
    const int st = ::pclose(p);
    o.code = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    return o;
}
Out params(const std::string& args) { return run_fw("params " + args); }

bool has_quiet(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }
bool has(const std::string& text, const std::string& part) {
    if (text.find(part) != std::string::npos) return true;
    std::printf("  missing: %s\n  in: %s\n", part.c_str(), text.c_str());
    return false;
}

long agent_pid() {
    long pid = 0;
    std::istringstream log(read(fs::path(fw::agent_dir()) / "agent.log"));
    for (std::string line; std::getline(log, line);)
        if (auto at = line.find("fw_agent (pid "); at != std::string::npos) pid = std::atol(line.c_str() + at + 14);
    return pid;
}

bool sees(fw::Container& c, double k) {
    return wait_until([&] {
        c.push("s.x", fw::make_msg(1, fw::Time{1}));
        std::this_thread::sleep_for(10ms);
        return k_now() == k;
    });
}

}  // namespace

TEST_CASE(set_diff_commit_discard_through_the_agent) {
    std::ofstream(project / "config" / "g.yaml") << "# tuning\nk: 1   # gain\n";
    fw::GraphSpec g;
    g.root = project.string();
    g.add("s", "scaled").connect("config://g.yaml", "s.gain");
    fw::Container c(g);
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    fw::AgentLink link("box", [&](const std::string& path) { c.reload_file(path); });
    // The link starts the agent and says hello; until then no box reads the file
    Out o;
    CHECK(wait_until([&] { return (o = params("set config://g.yaml#/k 2.5")).code == 0; }));
    CHECK(has(o.text, "config://g.yaml#/k = 2.5: applied, pending (group '(default)'); fw params commit writes it to the file"));
    CHECK(sees(c, 2.5));
    CHECK(read(project / "config" / "g.yaml") == "# tuning\nk: 1   # gain\n");  // not written yet
    // The box's own structure says no
    o = params("set config://g.yaml#/k fast");
    CHECK(o.code == 1 && has(o.text, "/k: expected float64, got 'fast'"));
    o = params("set config://g.yaml#/kk 1");
    CHECK(o.code == 1 && has(o.text, "unknown key 'kk' in Gain (did you mean 'k'?)"));
    o = params("set config://other.yaml#/k 1");
    CHECK(o.code == 1 && has(o.text, "no running box reads"));
    // diff, commit
    o = params("diff");
    CHECK(o.code == 0 && has(o.text, "config/g.yaml group '(default)'\n  /k: 1 -> 2.5\n"));
    const auto sent_before = c.stats().outputs;
    o = params("commit");
    CHECK(o.code == 0 && has(o.text, "written: config/g.yaml /k = 2.5"));
    CHECK(read(project / "config" / "g.yaml") == "# tuning\nk: 2.5   # gain\n");
    CHECK(fw::pending_files(project.string()).empty());
    CHECK(sees(c, 2.5));
    std::this_thread::sleep_for(1500ms);  // the file's change and the overlay's removal: the value is the same
    std::uint64_t before = 0, after = 0;
    for (const auto& x : sent_before) before += x.block == "config://g.yaml" ? x.sent : 0;
    for (const auto& x : c.stats().outputs) after += x.block == "config://g.yaml" ? x.sent : 0;
    CHECK(after == before);
    // discard: back to the file's value
    CHECK(params("set config://g.yaml#/k 3").code == 0 && sees(c, 3));
    o = params("discard");
    CHECK(o.code == 0 && has(o.text, "discarded: config/g.yaml /k (3)"));
    CHECK(sees(c, 2.5));
    // A conflict: the file was edited after the change was set
    CHECK(params("set config://g.yaml#/k 4").code == 0 && sees(c, 4));
    std::ofstream(project / "config" / "g.yaml") << "# tuning\nk: 9   # gain\n";
    std::this_thread::sleep_for(1500ms);
    CHECK(k_now() == 4);  // the pending value is on top of the file
    o = params("diff");
    CHECK(has(o.text, "/k: 9 -> 4   CONFLICT: the file changed since this was set"));
    o = params("commit");
    CHECK(o.code == 1 && has(o.text, "not committed: g.yaml group '(default)': the file was edited meanwhile"));
    CHECK(params("discard").code == 0 && sees(c, 9));
    c.shutdown();
}

TEST_CASE(algorithm_proposals) {
    std::ofstream(project / "config" / "cal.yaml") << "ext: 1\nbias: 0\n";
    auto graph = [] {
        fw::GraphSpec g;
        g.root = project.string();
        g.add("p", "calibrate").add("r", "calibrated").connect("p.cal", "config://cal.yaml").connect("config://cal.yaml", "r.cal");
        return g;
    };
    auto calib_now = [] {
        std::lock_guard<std::mutex> lk(mu);
        return std::make_pair(seen_ext, seen_bias);
    };
    {
        fw::Container c(graph());
        CHECK(c.validate().ok());
        CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
        fw::AgentLink link("box", [&](const std::string& path) { c.reload_file(path); });
        c.push("p.x", fw::make_msg(7, fw::Time{1}));
        CHECK(wait_until([&] {  // bias applies now; ext waits for commit
            c.push("r.x", fw::make_msg(1, fw::Time{1}));
            std::this_thread::sleep_for(10ms);
            return calib_now() == std::make_pair(1.0, 3.5);
        }));
        Out o = params("diff");
        CHECK(has(o.text, "/ext: 1 -> 7   (proposed by an algorithm: takes effect when committed)"));
        CHECK(has(o.text, "/bias: 0 -> 3.5\n"));
        o = params("commit");
        CHECK(o.code == 0 && has(o.text, "written: config/cal.yaml /ext = 7"));
        CHECK(wait_until([&] {
            c.push("r.x", fw::make_msg(1, fw::Time{1}));
            std::this_thread::sleep_for(10ms);
            return calib_now() == std::make_pair(7.0, 3.5);
        }));
        c.push("p.x", fw::make_msg(7, fw::Time{2}));  // the same values again: nothing differs, nothing pending
        CHECK(c.wait_quiescent(3s));
        CHECK(fw::pending_files(project.string()).empty());
        c.shutdown();
    }
    {  // without fw_agent: degraded, and the proposal is in the log
        std::vector<std::string> logs;
        std::mutex lmu;
        fw::Container::Options opt;
        opt.log = [&](fw::Severity, const std::string& m) {
            std::lock_guard<std::mutex> lk(lmu);
            logs.push_back(m);
        };
        fw::Container c(graph(), opt);
        CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
        c.push("p.x", fw::make_msg(9, fw::Time{1}));
        CHECK(wait_until([&] {
            std::lock_guard<std::mutex> lk(lmu);
            for (const auto& l : logs)
                if (l.find("proposal not delivered, recorded here so it is not lost: /ext: 9, /bias: 4.5") != std::string::npos)
                    return true;
            return false;
        }));
        bool degraded = false;
        for (const auto& h : c.stats().health)
            degraded = degraded || (h.block == "config://cal.yaml" && h.health == fw::Health::degraded &&
                                    h.message.find("there is no fw_agent") != std::string::npos);
        CHECK(degraded);
        c.shutdown();
    }
    {  // a proposal of another structure than the one read
        fw::GraphSpec g;
        g.root = project.string();
        g.add("q", "regain").add("r", "calibrated").connect("q.g", "config://cal.yaml").connect("config://cal.yaml", "r.cal");
        const auto e = fw::Container(g).validate().errors;
        bool found = false;
        for (const auto& x : e) found = found || x.find("propose the structure that is read") != std::string::npos;
        CHECK(found);
    }
}

TEST_CASE(the_agent_is_started_again_and_leaves_when_idle) {
    std::ofstream(project / "config" / "h.yaml") << "k: 1\n";
    fw::GraphSpec g;
    g.root = project.string();
    g.add("s", "scaled").connect("config://h.yaml", "s.gain");
    fw::Container c(g);
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    {
        fw::AgentLink link("box", [&](const std::string& path) { c.reload_file(path); });
        CHECK(wait_until([&] { return params("set config://h.yaml#/k 2").code == 0; }));
        CHECK(sees(c, 2));
        // The agent goes away: the box starts a new one and says hello again, with what it applied
        const long old = agent_pid();
        CHECK(old > 0 && ::kill(static_cast<pid_t>(old), SIGKILL) == 0);
        CHECK(wait_until([&] { return agent_pid() != old && params("set config://h.yaml#/k 3").code == 0; }));
        CHECK(sees(c, 3));
        CHECK(params("discard").code == 0 && sees(c, 1));
    }  // goodbye: a normal stop
    c.shutdown();
    // A box that ends without goodbye: the agent tells (M4 S8 acts on it)
    const pid_t child = ::fork();
    if (child == 0) {
        auto* link = new fw::AgentLink("lost", [](const std::string&) {});
        (void)link;
        std::this_thread::sleep_for(1500ms);
        ::_exit(0);  // no goodbye
    }
    int st = 0;
    ::waitpid(child, &st, 0);
    CHECK(wait_until([&] { return read(fs::path(fw::agent_dir()) / "agent.log").find("box 'lost' (pid " + std::to_string(child) +
                                                                                       ") ended without saying so") != std::string::npos; }));
    CHECK(read(fs::path(fw::agent_dir()) / "agent.log").find("box 'box'") != std::string::npos);
    CHECK(read(fs::path(fw::agent_dir()) / "agent.log").find("stopped") != std::string::npos);
    // No connection and nothing to do for FW_AGENT_IDLE (2 s here): it leaves, socket and all
    CHECK(wait_until([&] { return !fs::exists(fw::agent_socket_path()); }, 10000ms));
}

// fw data (§4.4, M4 S7): backups listed through the agent; restore refused while a box holds the file
TEST_CASE(fw_data_through_the_agent) {
    fs::create_directories(project / "data");
    std::ofstream(project / "data" / "site.db") << "one";
    fw::GraphSpec g;
    g.root = project.string();
    auto& r = g.box("box").resources["db"];
    r.plugin = "data://site.db";
    r.backup_on_open = true;
    r.keep = 3;
    g.add("k", "keepdb").connect("db", "k.db");
    auto c = std::make_unique<fw::Container>(g);
    CHECK(c->configure() == fw::Result::ok);
    fw::AgentLink link("box", [](const std::string&) {});
    Out o;
    CHECK(wait_until([&] { return (o = run_fw("data backups data://site.db")).code == 0; }));
    CHECK(has(o.text, "0  ") && has(o.text, "-clean.db  clean"));
    std::ofstream(project / "data" / "site.db", std::ios::trunc) << "two";
    CHECK(wait_until([&] { return has_quiet((o = run_fw("data restore data://site.db --backup 0")).text, "stop it first"); }));
    CHECK(o.code == 1 && has(o.text, "box 'box' (pid "));
    c->shutdown();
    c.reset();
    CHECK(wait_until([&] { return (o = run_fw("data restore data://site.db --backup 0")).code == 0; }));
    CHECK(has(o.text, "the current file is backup ") && has(o.text, "; restored "));
    CHECK(read(project / "data" / "site.db") == "one");
    o = run_fw("data restore data://site.db --backup 7");
    CHECK(o.code == 1 && has(o.text, "there is no backup 7"));
}

int main() {
    fs::remove_all(tmp);
    fs::create_directories(project / "config");
    std::ofstream(project / "package.xml") << "<package/>\n";
    fs::create_directories(tmp / "run");
    ::setenv("XDG_RUNTIME_DIR", (tmp / "run").c_str(), 1);  // this test's own agent
    ::setenv("FW_AGENT_BIN", FW_BIN_DIR "/fw_agent", 1);
    ::setenv("FW_AGENT_IDLE", "2", 1);
    fw::register_config_source();
    const int r = fwtest::run_all();
    if (const long pid = agent_pid()) ::kill(static_cast<pid_t>(pid), SIGTERM);
    fs::remove_all(tmp);
    return r;
}
