// fw_agent and fw params end to end: a box keeps a link; set is checked by the box's own
// structure, applied at once and kept pending; diff, commit (comments kept), discard, a conflict; the agent started
// again by the box when it went away; a box ending without goodbye; the agent leaving when idle
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <poll.h>
#include <signal.h>
#include <sstream>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "check.hpp"
#include "fw/agent.hpp"
#include "fw/detail/stream_queue.hpp"
#include "fw/fw.hpp"
#include "fw/param_file.hpp"
#include "fw/pending.hpp"

#include <yaml-cpp/yaml.h>

using namespace std::chrono_literals;

namespace {
struct Gain {
    double k = 0;
};
}  // namespace

FW_PARAMS(Gain, FIELD(k))

namespace {
struct Calib {  // an algorithm proposes it: ext waits for commit, bias applies at once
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
    CHECK(
        has(o.text,
            "config://g.yaml#/k = 2.5: applied, pending (group '(default)'); fw params commit writes it to the file"));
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

// fw params set <instance>:'config://<file>#/key': the change goes to the instance's
// overrides file, under the key of that file; the file itself is not touched
TEST_CASE(an_instance_s_parameters_through_its_overrides) {
    std::ofstream(project / "config" / "ig.yaml") << "k: 1\n";
    std::ofstream(project / "config" / "slam.yaml") << "# overrides of left\n";
    fw::GraphSpec g;
    g.root = project.string();
    g.add("left__s", "scaled");
    fw::GraphSpec::Edge e;
    e.from = "config://ig.yaml";
    e.to = "left__s.gain";
    e.scope.instance = "left";
    e.scope.overrides = "config://slam.yaml";
    g.edges.push_back(e);
    fw::Container c(g);
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    fw::AgentLink link("box", [&](const std::string& path) { c.reload_file(path); });
    auto left_sees = [&](double k) {
        return wait_until([&] {
            c.push("left__s.x", fw::make_msg(1, fw::Time{1}));
            std::this_thread::sleep_for(10ms);
            return k_now() == k;
        });
    };
    CHECK(left_sees(1));
    Out o;
    CHECK(wait_until([&] { return (o = params("set left:'config://ig.yaml#/k' 6")).code == 0; }));
    CHECK(has(o.text,
              "left:config://ig.yaml#/k = 6: applied, pending (group '(default)'); fw params commit writes it to the "
              "instance's overrides file"));
    CHECK(left_sees(6));
    o = params("set left:'config://ig.yaml#/k' fast");
    CHECK(o.code == 1 && has(o.text, "slam.yaml"));
    o = params("set right:'config://ig.yaml#/k' 2");
    CHECK(o.code == 1 && has(o.text, "no running box has sub-graph instance 'right' reading config://ig.yaml"));
    o = params("diff");
    CHECK(o.code == 0 && has(o.text, "/ig.yaml/k: (not in the file) -> 6"));
    o = params("commit");
    CHECK(o.code == 0 && has(o.text, "written: config/slam.yaml /ig.yaml/k = 6"));
    CHECK(read(project / "config" / "slam.yaml") == "# overrides of left\nig.yaml:\n  k: 6\n");
    CHECK(read(project / "config" / "ig.yaml") == "k: 1\n");
    CHECK(left_sees(6));
    c.shutdown();
}

TEST_CASE(algorithm_proposals) {
    std::ofstream(project / "config" / "cal.yaml") << "ext: 1\nbias: 0\n";
    auto graph = [] {
        fw::GraphSpec g;
        g.root = project.string();
        g.add("p", "calibrate")
            .add("r", "calibrated")
            .connect("p.cal", "config://cal.yaml")
            .connect("config://cal.yaml", "r.cal");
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
                if (l.find("proposal not delivered, recorded here so it is not lost: /ext: 9, /bias: 4.5") !=
                    std::string::npos)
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
        g.add("q", "regain")
            .add("r", "calibrated")
            .connect("q.g", "config://cal.yaml")
            .connect("config://cal.yaml", "r.cal");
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
    // A box that ends without goodbye: the agent tells
    const pid_t child = ::fork();
    if (child == 0) {
        auto* link = new fw::AgentLink("lost", [](const std::string&) {});
        (void)link;
        std::this_thread::sleep_for(1500ms);
        ::_exit(0);  // no goodbye
    }
    int st = 0;
    ::waitpid(child, &st, 0);
    CHECK(wait_until([&] {
        return read(fs::path(fw::agent_dir()) / "agent.log")
                   .find("box 'lost' (pid " + std::to_string(child) + ") ended without saying so") != std::string::npos;
    }));
    CHECK(read(fs::path(fw::agent_dir()) / "agent.log").find("box 'box'") != std::string::npos);
    CHECK(read(fs::path(fw::agent_dir()) / "agent.log").find("stopped") != std::string::npos);
    // No connection and nothing to do for FW_AGENT_IDLE (2 s here): it leaves, socket and all
    CHECK(wait_until([&] { return !fs::exists(fw::agent_socket_path()); }, 10000ms));
}

// An agent that has ended (an orphan may stay a zombie where nothing reaps it, as under a container's sleep as pid 1)
bool gone(long pid) {
#ifdef __linux__
    const std::string stat = read("/proc/" + std::to_string(pid) + "/stat");
    return stat.empty() || stat.substr(stat.rfind(')') + 2, 1) == "Z";
#else
    return ::kill(static_cast<pid_t>(pid), 0) != 0;
#endif
}

// The folder removed and made again under a running agent (a logout clears XDG_RUNTIME_DIR): a second agent starts
// there, and the first one, leaving, does not take the second one's socket along
TEST_CASE(an_agent_leaving_takes_only_its_own_socket) {
    std::string error;
    long old = 0;
    {
        auto first = fw::AgentConnection::open(error);
        CHECK(first != nullptr);
        old = agent_pid();
    }  // the first agent leaves after FW_AGENT_IDLE (2 s here)
    fs::remove_all(fw::agent_dir());
    auto second = fw::AgentConnection::open(error);  // held: the second one stays
    CHECK(second != nullptr && agent_pid() != old);
    CHECK(old > 0 && wait_until([&] { return gone(old); }, 10000ms));
    CHECK(fs::exists(fw::agent_socket_path()));
    CHECK(fw::AgentConnection::open(error, false) != nullptr);
}

// The agent's folder is a name anyone could make first (/tmp/fw-<uid>): one that is not a real folder of ours is not
// used, and one of ours that others may read is made private
TEST_CASE(the_agent_s_folder_must_be_a_private_one_of_this_user) {
    const std::string run = ::getenv("XDG_RUNTIME_DIR");
    const fs::path base = tmp / "run_private";
    fs::create_directories(base / "elsewhere");
    ::setenv("XDG_RUNTIME_DIR", base.c_str(), 1);
    fs::create_directory_symlink(base / "elsewhere", base / "fw");  // a link in its place
    std::string error;
    CHECK(fw::AgentConnection::open(error, false) == nullptr);
    CHECK(has(error, "is not a folder of this user"));
    CHECK(!fw::agent_dir_private(error));
    CHECK(!fs::exists(base / "elsewhere" / "agent.sock") && !fs::exists(base / "elsewhere" / "agent.log"));
    fs::remove(base / "fw");
    fs::create_directory(base / "fw");
    fs::permissions(base / "fw", fs::perms::owner_all | fs::perms::group_read | fs::perms::others_read);
    error.clear();
    CHECK(fw::agent_dir_private(error) && error.empty());
    CHECK(fs::status(base / "fw").permissions() == fs::perms::owner_all);
    ::setenv("XDG_RUNTIME_DIR", run.c_str(), 1);
}

// An agent leaving idle closes its socket with a connection still in the backlog, unread. Played here by
// a socket that listens and never accepts: fw connects, sends, reads the close, and asks again (a real agent starts)
TEST_CASE(fw_asks_again_when_the_agent_leaves_with_its_connection_unread) {
    const std::string run = ::getenv("XDG_RUNTIME_DIR");
    ::setenv("XDG_RUNTIME_DIR", (tmp / "run_p10").c_str(), 1);  // no agent here yet
    fs::create_directories(fw::agent_dir());
    const std::string path = fw::agent_socket_path();
    const int l = ::socket(AF_UNIX, SOCK_STREAM, 0);
    ::fcntl(l, F_SETFD, FD_CLOEXEC);  // fw, run by popen, must not hold it open
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    std::strncpy(a.sun_path, path.c_str(), sizeof a.sun_path - 1);
    CHECK(::bind(l, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0 && ::listen(l, 4) == 0);
    Out o{-1, {}};
    std::thread t([&] { o = params("diff"); });
    pollfd p{l, POLLIN, 0};
    CHECK(::poll(&p, 1, 10000) == 1);    // fw is in the backlog
    std::this_thread::sleep_for(200ms);  // and has sent its request
    ::close(l);                          // what the leaving agent does
    ::unlink(path.c_str());
    t.join();
    CHECK(o.code == 0 && !has_quiet(o.text, "did not answer"));
    if (o.code != 0) std::printf("  fw params diff: %s\n", o.text.c_str());
    CHECK(agent_pid() > 0);  // the one fw started on its second try
    if (const long pid = agent_pid()) ::kill(static_cast<pid_t>(pid), SIGTERM);
    ::setenv("XDG_RUNTIME_DIR", run.c_str(), 1);
}

// fw data: backups listed through the agent; restore refused while a box holds the file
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
    CHECK(wait_until(
        [&] { return has_quiet((o = run_fw("data restore data://site.db --backup 0")).text, "stop it first"); }));
    CHECK(o.code == 1 && has(o.text, "box 'box' (pid "));
    c->shutdown();
    c.reset();
    CHECK(wait_until([&] { return (o = run_fw("data restore data://site.db --backup 0")).code == 0; }));
    CHECK(has(o.text, "the current file is backup ") && has(o.text, "; restored "));
    CHECK(read(project / "data" / "site.db") == "one");
    o = run_fw("data restore data://site.db --backup 7");
    CHECK(o.code == 1 && has(o.text, "there is no backup 7"));
}

namespace {
// A client that speaks the protocol by hand: what a stuck box or a stuck editor looks like to the agent
std::unique_ptr<fw::AgentConnection> connected() {
    std::string error;
    auto c = fw::AgentConnection::open(error);
    CHECK(c != nullptr);
    return c;
}
std::string diff_request() { return "{\"op\":\"diff\",\"root\":" + fw::json_string(project.string()) + "}"; }
std::string set_request(const std::string& path, const std::string& value) {
    return "{\"op\":\"set\",\"root\":" + fw::json_string(project.string()) + ",\"path\":" + fw::json_string(path) +
           ",\"key\":\"/k\",\"value\":" + fw::json_string(value) + "}";
}
// A box holding `path` that answers nothing by itself; the diff makes sure the agent has read its hello
std::unique_ptr<fw::AgentConnection> mute_box(const std::string& name, const std::string& path) {
    auto box = connected();
    CHECK(box->send("{\"op\":\"hello\",\"role\":\"box\",\"box\":" + fw::json_string(name) +
                    ",\"pid\":1,\"files\":[{\"path\":" + fw::json_string(path) +
                    ",\"root\":" + fw::json_string(project.string()) + "}]}"));
    CHECK(box->send(diff_request()));
    std::string line;
    CHECK(box->receive(line, 2000));
    return box;
}
}  // namespace

// One thread serves everyone, so a box that does not answer holds up only the set that asked it
TEST_CASE(a_box_that_does_not_answer_holds_up_nobody_else) {
    const std::string path = (project / "config" / "mute.yaml").string();
    std::ofstream(path) << "k: 1\n";
    auto box = mute_box("mute", path);
    auto asker = connected();
    CHECK(asker->send(set_request(path, "2")));
    CHECK(asker->send(diff_request()));  // behind the set: its answer comes second
    std::string line;
    CHECK(box->receive(line, 2000) && line.find("\"check\"") != std::string::npos);

    const auto t0 = std::chrono::steady_clock::now();
    auto other = connected();
    CHECK(other->send(diff_request()));
    CHECK(other->receive(line, 1000) && line.find("\"lines\"") != std::string::npos);
    CHECK(std::chrono::steady_clock::now() - t0 < 1s);

    CHECK(asker->receive(line, 5000) && line.find("did not answer") != std::string::npos);
    CHECK(asker->receive(line, 2000) && line.find("\"lines\"") != std::string::npos);
}

TEST_CASE(a_set_ends_when_its_box_leaves_or_its_asker_leaves) {
    const std::string path = (project / "config" / "gone.yaml").string();
    std::ofstream(path) << "k: 1\n";
    auto box = mute_box("gone", path);
    auto asker = connected();
    CHECK(asker->send(set_request(path, "2")));
    std::string line;
    CHECK(box->receive(line, 2000));
    box.reset();  // not 3 s: nobody is left to answer
    CHECK(asker->receive(line, 1000) && line.find("did not answer") != std::string::npos);

    // Two boxes, one gone before the other's timeout, and the asker gone too: the agent stays well
    auto a = mute_box("a", path), b = mute_box("b", path);
    auto leaver = connected();
    CHECK(leaver->send(set_request(path, "3")));
    CHECK(a->receive(line, 2000) && b->receive(line, 2000));
    leaver.reset();
    a.reset();
    std::this_thread::sleep_for(3500ms);
    auto other = connected();
    CHECK(other->send(diff_request()));
    CHECK(other->receive(line, 1000) && line.find("\"lines\"") != std::string::npos);
}

TEST_CASE(a_client_that_stops_reading_is_disconnected_and_holds_up_nobody) {
    auto slow = connected();
    const std::string big(1024 * 1024, 'x');
    auto other = connected();
    std::string line;
    for (int i = 0; i < 40; ++i) {  // up to 40 MiB of answers it does not read, over the 16 MiB limit
        if (!slow->send("{\"op\":\"" + big + "\"}")) break;  // disconnected already
        CHECK(other->send(diff_request()));
        CHECK(other->receive(line, 2000) && line.find("\"lines\"") != std::string::npos);
    }
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    while (!slow->closed() && std::chrono::steady_clock::now() < deadline) slow->receive(line, 200);
    CHECK(slow->closed());
}

namespace {
// A subscriber's next pushed message with this op, skipping the others; undefined when none comes in time
YAML::Node next_push(fw::AgentConnection& c, const std::string& op, std::chrono::milliseconds limit = 5000ms) {
    const auto end = std::chrono::steady_clock::now() + limit;
    std::string line;
    while (std::chrono::steady_clock::now() < end) {
        if (!c.receive(line, 100)) continue;
        YAML::Node m = YAML::Load(line);
        if (m["op"] && m["op"].as<std::string>() == op) return m;
    }
    return YAML::Node(YAML::NodeType::Undefined);
}
YAML::Node reply_of(fw::AgentConnection& c, std::chrono::milliseconds limit = 5000ms) {
    const auto end = std::chrono::steady_clock::now() + limit;
    std::string line;
    while (std::chrono::steady_clock::now() < end) {
        if (!c.receive(line, 100)) continue;
        YAML::Node m = YAML::Load(line);
        if (!m["op"]) return m;  // pushes have an op, replies do not
    }
    return YAML::Node(YAML::NodeType::Undefined);
}
std::string tap_request(long pid, const std::string& what, bool publish) {
    return "{\"op\":\"tap\",\"pid\":" + std::to_string(pid) + "," + what +
           ",\"record\":false,\"publish\":" + (publish ? "true" : "false") + "}";
}
// A box by hand, with a pid of the test's choosing
std::unique_ptr<fw::AgentConnection> raw_box(const std::string& name, long pid, std::string* before_reply = nullptr,
                                             const std::string& graph = "") {
    auto box = connected();
    CHECK(box->send("{\"op\":\"hello\",\"role\":\"box\",\"box\":" + fw::json_string(name) +
                    ",\"pid\":" + std::to_string(pid) + ",\"graph\":" + fw::json_string(graph) + "}"));
    CHECK(box->send(diff_request()));
    std::string line;
    while (box->receive(line, 2000) && !has_quiet(line, "\"lines\""))
        if (before_reply) *before_reply += line;
    CHECK(has_quiet(line, "\"lines\""));
    return box;
}
fw::GraphSpec gained() {
    fw::GraphSpec g;
    g.root = project.string();
    g.add("r", "regain_wired");
    return g;
}
void int_to_cdr(const void*, const fw::Time*, fw::WireCodec::Sink, void*) {}
std::shared_ptr<void> no_from_cdr(const std::uint8_t*, std::size_t, fw::Time*) { return nullptr; }
const fw::WireCodec fake_codec{&int_to_cdr, &no_from_cdr};
}  // namespace

// Who runs, their statistics while someone subscribes, and how they ended
TEST_CASE(a_subscriber_sees_the_boxes_their_statistics_and_their_end) {
    {
        auto d = *fw::Registry::instance().find("regain");
        d.name = "regain_wired";
        d.outputs[0].wire = "test_msgs/msg/Gain";
        d.outputs[0].codec = &fake_codec;
        fw::Registry::instance().add(d);
    }
    fw::Container c(gained());
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    ::setenv("FW_LAUNCH_PID", "4242", 1);
    auto link = std::make_unique<fw::AgentLink>(
        "seen", [](const std::string&) {},
        fw::BoxControl{"/g.graph.yaml", "abc123", &c, {}, "/p/out/runs/20260101-000000_g"});
    ::unsetenv("FW_LAUNCH_PID");

    auto sub = connected();
    YAML::Node boxes;
    CHECK(wait_until([&] {  // until the link said hello
        CHECK(sub->send("{\"op\":\"subscribe\"}"));
        boxes = reply_of(*sub);
        return boxes["boxes"].size() == 1;
    }));
    CHECK(boxes["boxes"][0]["box"].as<std::string>() == "seen" && boxes["boxes"][0]["pid"].as<long>() == ::getpid());
    CHECK(boxes["boxes"][0]["graph"].as<std::string>() == "/g.graph.yaml" &&
          boxes["boxes"][0]["sha256"].as<std::string>() == "abc123");
    CHECK(boxes["boxes"][0]["launch_pid"].as<long>() == 4242);
    CHECK(boxes["boxes"][0]["session"].as<std::string>() == "/p/out/runs/20260101-000000_g");

    auto s = next_push(*sub, "stats");
    CHECK(s.IsDefined() && s["box"].as<std::string>() == "seen" && s["pid"].as<long>() == ::getpid());
    CHECK(s["state"].as<std::string>() == "active" && s["stats"]["box_health"].as<std::string>() == "ok");
    CHECK(s["stats"]["outputs"][0]["block"].as<std::string>() == "r" &&
          s["stats"]["outputs"][0]["age"]["mean_ns"].as<long>() == 0);
    CHECK(s["stats"]["taps"].size() == 0);

    // About once a second, and it says so through a lifecycle change
    const auto t0 = std::chrono::steady_clock::now();
    CHECK(next_push(*sub, "stats").IsDefined() && next_push(*sub, "stats").IsDefined());
    const auto two = std::chrono::steady_clock::now() - t0;
    CHECK(two > 800ms && two < 3500ms);
    CHECK(c.deactivate() == fw::Result::ok && c.cleanup() == fw::Result::ok);
    CHECK(wait_until([&] { return next_push(*sub, "stats")["state"].as<std::string>() == "unconfigured"; }));
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);

    // Nobody listening: nothing is pushed
    CHECK(sub->send("{\"op\":\"unsubscribe\"}"));
    CHECK(reply_of(*sub)["ok"].as<bool>());
    std::string line;
    CHECK(!sub->receive(line, 1500));

    // A box arriving while someone subscribes starts at once; its end says how it ended
    CHECK(sub->send("{\"op\":\"subscribe\"}"));
    CHECK(reply_of(*sub)["boxes"].size() == 1);
    std::string told;
    auto lost = raw_box("lost", 777, &told);
    CHECK(has(told, "stats_on"));
    auto up = next_push(*sub, "box_up");
    CHECK(up.IsDefined() && up["info"]["box"].as<std::string>() == "lost" && up["info"]["launch_pid"].IsNull());
    lost.reset();
    auto down = next_push(*sub, "box_down");
    CHECK(down.IsDefined() && down["pid"].as<long>() == 777 && down["crashed"].as<bool>());
    link.reset();  // says goodbye
    down = next_push(*sub, "box_down");
    CHECK(down.IsDefined() && down["box"].as<std::string>() == "seen" && !down["crashed"].as<bool>());
    c.deactivate();
    c.cleanup();
}

// The switch reaches set_tap / set_resource_tap, and a refusal comes back word for word
TEST_CASE(a_tap_switch_goes_through_and_a_refusal_comes_back_as_it_is) {
    fw::Container c(gained());
    CHECK(c.configure() == fw::Result::ok);
    fw::AgentLink link("tapped", [](const std::string&) {}, fw::BoxControl{"/g.graph.yaml", "abc", &c, {}, ""});
    auto ed = connected();
    const long me = ::getpid();
    YAML::Node r;
    CHECK(wait_until([&] {
        CHECK(ed->send("{\"op\":\"subscribe\"}"));
        r = reply_of(*ed);
        return r["boxes"].size() == 1;
    }));

    CHECK(ed->send(tap_request(me, "\"output\":\"r.g\"", true)));
    r = reply_of(*ed);
    CHECK(r["ok"].as<bool>());
    const auto taps = c.stats().taps;
    CHECK(taps.size() == 1 && taps[0].publish && !taps[0].record);
    CHECK(wait_until([&] {
        auto s = next_push(*ed, "stats");
        return s["stats"]["taps"].size() == 1 && s["stats"]["taps"][0]["publish"].as<bool>();
    }));
    CHECK(ed->send(tap_request(me, "\"output\":\"r.g\"", false)));
    CHECK(reply_of(*ed)["ok"].as<bool>());

    const auto refused = c.set_tap("r.nope", false, true);
    CHECK(!refused.empty());
    CHECK(ed->send(tap_request(me, "\"output\":\"r.nope\"", true)));
    r = reply_of(*ed);
    CHECK(!r["ok"].as<bool>() && r["error"].as<std::string>() == refused);

    const auto no_resource = c.set_resource_tap("nope", false, true, 1s);
    CHECK(!no_resource.empty());
    CHECK(ed->send(tap_request(me, "\"resource\":\"nope\",\"period_s\":1", true)));
    r = reply_of(*ed);
    CHECK(!r["ok"].as<bool>() && r["error"].as<std::string>() == no_resource);

    CHECK(ed->send(tap_request(99999999, "\"output\":\"r.g\"", true)));
    r = reply_of(*ed);
    CHECK(!r["ok"].as<bool>() && has(r["error"].as<std::string>(), "no running box has pid 99999999"));
    CHECK(ed->send(tap_request(me, "\"output\":\"r.g\",\"resource\":\"x\"", true)));
    r = reply_of(*ed);
    CHECK(!r["ok"].as<bool>() && has(r["error"].as<std::string>(), "an output, a resource, a trace or a key"));
    c.cleanup();
}

namespace {
void gain_to_cdr(const void* g, const fw::Time*, fw::WireCodec::Sink sink, void* ctx) {
    const double k = static_cast<const Gain*>(g)->k;
    sink(ctx, reinterpret_cast<const std::uint8_t*>(&k), sizeof k);
}
const fw::WireCodec gain_codec{&gain_to_cdr, &no_from_cdr};

// A viewer: JSON lines and binary frames on one socket, read by hand
struct Viewer {
    std::unique_ptr<fw::AgentConnection> c = connected();
    std::string buf;
    std::vector<YAML::Node> lines;
    std::vector<fw::detail::StreamMessage> frames;
    bool closed = false;  // the agent's end of the connection
    bool send(const std::string& l) { return c->send(l); }
    static std::string log_end() {
        const std::string log = read(fs::path(fw::agent_dir()) / "agent.log");
        return log.size() > 600 ? log.substr(log.size() - 600) : log;
    }
    // Reads until f holds, or the time is up
    bool until(const std::function<bool()>& f, std::chrono::milliseconds limit = 5000ms) {
        const auto end = std::chrono::steady_clock::now() + limit;
        for (;;) {
            fw::detail::StreamMessage m;
            while (fw::detail::take_message(buf, m)) {
                if (m.frame) frames.push_back(m);
                else lines.push_back(YAML::Load(m.line));
            }
            if (f()) return true;
            if (std::chrono::steady_clock::now() >= end) return false;
            pollfd p{c->fd(), POLLIN, 0};
            if (::poll(&p, 1, 50) > 0) {
                char b[65536];
                const ssize_t n = ::read(c->fd(), b, sizeof b);
                if (n <= 0) {
                    closed = true;
                    return f();
                }
                buf.append(b, static_cast<std::size_t>(n));
            }
        }
    }
    // The next answer; without one, what happened is printed
    YAML::Node reply() {
        YAML::Node r;
        const auto t0 = std::chrono::steady_clock::now();
        const bool got = until([&] {
            for (auto it = lines.begin(); it != lines.end(); ++it)
                if (!(*it)["op"]) {
                    // A copy: a YAML::Node is a reference, and erase assigns the next line over this one, which
                    // would make r that next line (a push arriving right behind the answer)
                    r = YAML::Clone(*it);
                    lines.erase(it);
                    return true;
                }
            return false;
        });
        if (!got)
            std::printf("  no answer after %.2f s: %s\n  agent.log ends with: %s\n",
                        std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(),
                        closed ? "the agent closed the connection" : "the connection is open", log_end().c_str());
        if (!got) std::fflush(stdout);
        return r;
    }
    YAML::Node line_with(const std::string& op) {
        for (const auto& l : lines)
            if (l["op"] && l["op"].as<std::string>() == op) return l;
        return YAML::Node(YAML::NodeType::Undefined);
    }
};
std::string stream_request(long pid, const std::string& kind, const std::string& name, bool on) {
    return "{\"op\":\"stream\",\"pid\":" + std::to_string(pid) + ",\"kind\":" + fw::json_string(kind) +
           ",\"name\":" + fw::json_string(name) + ",\"on\":" + (on ? "true" : "false") + "}";
}
double payload(const fw::detail::StreamMessage& m) {
    double k = 0;
    if (m.raw.size() == m.payload + sizeof k) std::memcpy(&k, m.raw.data() + m.payload, sizeof k);
    return k;
}
bool streams(fw::Container& c, const std::string& port) {
    for (const auto& t : c.stats().taps)
        if (t.port == port && t.stream) return true;
    return false;
}
}  // namespace

// A viewer watches an output through the agent: the box tells what it can stream, streams while anybody
// watches, each watcher gets the channel once and the frames renumbered for it
TEST_CASE(a_viewer_watches_a_stream_while_anybody_watches) {
    {
        auto d = *fw::Registry::instance().find("regain");
        d.name = "regain_streamed";
        d.outputs[0].wire = "test_msgs/msg/Gain";
        d.outputs[0].codec = &gain_codec;
        fw::Registry::instance().add(d);
    }
    fw::GraphSpec g;
    g.root = project.string();
    g.add("r", "regain_streamed");
    fw::Container c(g);
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    const long me = ::getpid();
    fw::BoxControl control{"/s.graph.yaml", "abc", &c,
                           [](const std::string& type) { return type == "test_msgs/msg/Gain" ? "float64 k\n" : ""; },
                           ""};
    auto link = std::make_unique<fw::AgentLink>("streamy", [](const std::string&) {}, control);

    Viewer v;
    CHECK(wait_until([&] {  // its hello, then what it can stream
        CHECK(v.send("{\"op\":\"subscribe\"}"));
        const auto r = v.reply();
        return r["boxes"].size() == 1 && r["boxes"][0]["tappable"].size() == 1;
    }));
    v.lines.clear();
    CHECK(v.send(stream_request(me, "output", "r.g", true)));
    CHECK(v.reply()["ok"].as<bool>());
    CHECK(streams(c, "g"));
    c.push("r.x", fw::make_msg(7, fw::Time{1}));
    CHECK(v.until([&] { return v.frames.size() == 1; }));
    const auto ch = v.line_with("channel");
    CHECK(ch.IsDefined() && ch["id"].as<int>() == 1 && ch["box"].as<std::string>() == "streamy" &&
          ch["pid"].as<long>() == me);
    CHECK(ch["topic"].as<std::string>() == "/fw/tap/box/r/g" && ch["type"].as<std::string>() == "test_msgs/msg/Gain");
    CHECK(ch["schema"].as<std::string>() == "float64 k\n" && ch["kind"].as<std::string>() == "output" &&
          ch["name"].as<std::string>() == "r.g");
    CHECK(!ch["trace"].as<bool>() && ch["encoding"].as<std::string>() == "cdr");
    if (v.frames.size() == 1) CHECK(v.frames[0].channel == 1 && payload(v.frames[0]) == 7 && v.frames[0].log_time > 0);

    // A second watcher: its own channel line; one stops, the other still gets them; both gone: the box stops
    auto w = std::make_unique<Viewer>();
    CHECK(w->send(stream_request(me, "output", "r.g", true)));
    CHECK(w->reply()["ok"].as<bool>());
    c.push("r.x", fw::make_msg(8, fw::Time{2}));
    CHECK(v.until([&] { return v.frames.size() == 2; }) && w->until([&] { return w->frames.size() == 1; }));
    CHECK(w->line_with("channel").IsDefined() && payload(w->frames[0]) == 8 && payload(v.frames[1]) == 8);
    CHECK(v.send(stream_request(me, "output", "r.g", false)));
    CHECK(v.reply()["ok"].as<bool>());
    c.push("r.x", fw::make_msg(9, fw::Time{3}));
    CHECK(w->until([&] { return w->frames.size() == 2; }));
    CHECK(!v.until([&] { return v.frames.size() > 2; }, 300ms));
    CHECK(streams(c, "g"));
    w.reset();  // gone without a word
    CHECK(wait_until([&] { return !streams(c, "g"); }));

    // Refusals come back as the box says them; a box that is not there
    CHECK(v.send(stream_request(me, "output", "r.nope", true)));
    auto r = v.reply();
    CHECK(!r["ok"].as<bool>() &&
          r["error"].as<std::string>() == c.set_stream(fw::Container::StreamKind::output, "r.nope", true));
    CHECK(v.send(stream_request(me, "nonsense", "r.g", true)));
    CHECK(has(v.reply()["error"].as<std::string>(), "unknown stream kind"));
    CHECK(v.send(stream_request(99999999, "output", "r.g", true)));
    CHECK(has(v.reply()["error"].as<std::string>(), "no running box has pid"));

    // The link going away and coming back: nobody watches the new connection
    CHECK(v.send(stream_request(me, "output", "r.g", true)));
    CHECK(v.reply()["ok"].as<bool>());
    link.reset();
    CHECK(v.until([&] { return v.line_with("box_down").IsDefined(); }));
    link = std::make_unique<fw::AgentLink>("streamy", [](const std::string&) {}, control);
    CHECK(wait_until([&] { return !streams(c, "g"); }));
    link.reset();
    c.deactivate();
    c.cleanup();
}

// The order frames came in, each group within its budget: an ordinary one loses its oldest, a trace
// all it has queued (said, so that a checkpoint is asked for)
TEST_CASE(a_stream_queue_keeps_order_and_budgets) {
    fw::detail::StreamQueue q(10);
    CHECK(!q.push("a", false, "a1234"));
    CHECK(!q.push("t", true, "t12"));
    CHECK(!q.push("a", false, "a5678"));  // a is at 10
    CHECK(!q.push("a", false, "a9"));     // a1234 goes
    CHECK(q.dropped("a") == 1 && q.bytes() == 5 + 3 + 2);
    CHECK(!q.push("t", true, "t4567"));  // t at 8
    CHECK(q.push("t", true, "t89"));     // over: t12 and t4567 go, t89 stays
    CHECK(q.dropped("t") == 2);
    CHECK(q.push("u", true, std::string(11, 'x')) && q.dropped("u") == 1);  // alone over the budget
    // An ordinary one alone over the budget goes by itself: what its group queued before it stays
    CHECK(!q.push("o", false, "o12"));
    CHECK(!q.push("o", false, std::string(11, 'x')) && q.dropped("o") == 1);
    std::vector<std::string> got;
    for (std::string b; q.pop(b);) got.push_back(b);
    CHECK((got == std::vector<std::string>{"a5678", "a9", "t89", "o12"}));
    CHECK(q.empty() && q.bytes() == 0);
    CHECK(!q.push("a", false, "x"));
    q.forget("a");
    std::string b;
    CHECK(!q.pop(b) && q.empty());
    // Frames through the parser, between lines
    std::string wire = "{\"op\":\"x\"}\n" +
                       fw::detail::stream_frame(5, -3, reinterpret_cast<const std::uint8_t*>("ab"), 2) +
                       "{\"op\":\"y\"}\n";
    fw::detail::StreamMessage m;
    std::string part = wire.substr(0, 15);
    CHECK(fw::detail::take_message(part, m) && !m.frame && m.line == "{\"op\":\"x\"}");
    CHECK(!fw::detail::take_message(part, m));  // half a frame
    part += wire.substr(15);
    CHECK(fw::detail::take_message(part, m) && m.frame && m.channel == 5 && m.log_time == -3 &&
          m.raw.substr(m.payload) == "ab");
    CHECK(fw::detail::with_channel(m.raw, 9).substr(5, 4) == std::string("\x09\0\0\0", 4));
    CHECK(fw::detail::take_message(part, m) && m.line == "{\"op\":\"y\"}" && part.empty() && !m.broken);
    // A length that cannot be: said, not waited for
    for (const std::string& bad : {std::string("\0\x03\0\0\0abc", 8), std::string("\0\xff\xff\xff\xff", 5)}) {
        part = bad;
        CHECK(!fw::detail::take_message(part, m) && m.broken);
    }
    part = wire.substr(0, 15);  // half a frame is only not there yet
    CHECK(fw::detail::take_message(part, m) && !fw::detail::take_message(part, m) && !m.broken);

    // The agent ends such a connection (the box may well run on: no crash), and serves the others
    auto sub = connected();
    CHECK(sub->send("{\"op\":\"subscribe\"}"));
    CHECK(reply_of(*sub)["ok"].as<bool>());
    auto odd = raw_box("odd", 5150);
    CHECK(odd->send(std::string("\0\x03\0\0\0abc", 8)));  // send adds a line end, which is never reached
    const auto down = next_push(*sub, "box_down");
    CHECK(down.IsDefined() && down["pid"].as<long>() == 5150 && !down["crashed"].as<bool>());
    CHECK(has(read(fs::path(fw::agent_dir()) / "agent.log"),
              "box 'odd' (pid 5150) sent a frame of a length that cannot be"));
}

TEST_CASE(a_tap_on_a_box_that_does_not_answer_ends_and_keeps_replies_in_order) {
    auto box = raw_box("mute", 888);
    auto ed = connected();
    CHECK(ed->send(tap_request(888, "\"output\":\"a.b\"", true)));
    CHECK(ed->send(diff_request()));  // behind the tap
    std::string line;
    auto other = connected();
    CHECK(other->send(diff_request()));
    CHECK(other->receive(line, 1000) && has(line, "\"lines\""));  // nobody else waits
    auto r = reply_of(*ed);
    CHECK(!r["ok"].as<bool>() && has(r["error"].as<std::string>(), "'mute' did not answer"));
    CHECK(ed->receive(line, 2000) && has(line, "\"lines\""));
    CHECK(box->receive(line, 2000) && has(line, "\"tap\""));  // the first one, or the wait below would stop at it

    CHECK(ed->send(tap_request(888, "\"output\":\"a.b\"", true)));
    CHECK(wait_until([&] {
        std::string got;
        return box->receive(got, 100) && has_quiet(got, "\"tap\"");
    }));
    box.reset();  // not 3 s: nobody is left to answer
    r = reply_of(*ed, 1000ms);
    CHECK(!r["ok"].as<bool>() && has(r["error"].as<std::string>(), "'mute' ended before it answered"));
}

// Statistics are the first to go, so they alone never cost a slow subscriber its connection
TEST_CASE(a_subscriber_that_stops_reading_loses_statistics_not_its_connection) {
    auto slow = connected();
    CHECK(slow->send("{\"op\":\"subscribe\"}"));
    std::string line;
    CHECK(slow->receive(line, 2000) && has(line, "\"boxes\""));
    auto box = raw_box("flood", 999);
    const std::string stats =
        "{\"op\":\"stats\",\"box\":\"flood\",\"pid\":999,\"state\":\"active\",\"stats\":{\"pad\":\"" +
        std::string(100 * 1024, 'x') + "\"}}";
    const int sent = 300;  // 30 MiB: over the disconnect limit, had they all been queued
    for (int i = 0; i < sent; ++i) CHECK(box->send(stats));
    CHECK(box->send(diff_request()));
    CHECK(wait_until([&] {
        std::string got;
        return box->receive(got, 100) && has_quiet(got, "\"lines\"");
    }));  // all read
    CHECK(slow->send(diff_request()));
    int got = 0;
    bool answered = false;
    const auto end = std::chrono::steady_clock::now() + 10s;
    while (!answered && std::chrono::steady_clock::now() < end)
        if (slow->receive(line, 200)) {
            if (line.rfind("{\"op\":\"stats\",", 0) == 0) ++got;
            else if (has_quiet(line, "\"lines\"")) answered = true;
        }
    CHECK(answered && !slow->closed());
    CHECK(got > 0 && got < sent);
}

namespace {
fs::path crash_file() { return fs::path(fw::agent_dir()) / "crashes.jsonl"; }
// The agent is killed and a new one found: what it knows now, it read from its files
void a_new_agent() {
    const long old = agent_pid();
    CHECK(old > 0 && ::kill(static_cast<pid_t>(old), SIGKILL) == 0);
    CHECK(wait_until([&] {
        std::string error;
        auto c = fw::AgentConnection::open(error);
        return c != nullptr && agent_pid() != old;
    }));
}
YAML::Node crashes_now() {
    auto c = connected();
    CHECK(c->send("{\"op\":\"subscribe\"}"));
    return reply_of(*c)["crashes"];
}
bool lists_pid(const YAML::Node& crashes, long pid) {
    for (const auto& c : crashes)
        if (c["pid"].as<long>() == pid) return true;
    return false;
}
}  // namespace

// An end without goodbye is told, kept, and still there for an agent started later; a goodbye is no crash, and
// neither is a connection the agent itself ended, whose box may still run
TEST_CASE(a_crash_is_told_and_kept_but_a_goodbye_or_a_hang_up_is_not_one) {
    auto sub = connected();
    CHECK(sub->send("{\"op\":\"subscribe\"}"));
    CHECK(reply_of(*sub)["ok"].as<bool>());

    const long before = static_cast<long>(std::time(nullptr));
    auto gone = raw_box("gone", 31337, nullptr, "/g/a.graph.yaml");
    gone.reset();
    auto down = next_push(*sub, "box_down");
    CHECK(down.IsDefined() && down["crashed"].as<bool>());
    CHECK(down["crash"]["box"].as<std::string>() == "gone" && down["crash"]["pid"].as<long>() == 31337);
    CHECK(down["crash"]["graph"].as<std::string>() == "/g/a.graph.yaml");
    CHECK(down["crash"]["time"].as<long>() >= before && down["crash"]["time"].as<long>() <= before + 60);

    {
        fw::AgentLink polite("polite", [](const std::string&) {});
        CHECK(next_push(*sub, "box_up").IsDefined());
    }
    down = next_push(*sub, "box_down");
    CHECK(down.IsDefined() && !down["crashed"].as<bool>() && !down["crash"]);

    auto flood = raw_box("flood", 31338);
    flood->send(
        std::string(17 * 1024 * 1024, 'x'));  // longer than the agent takes: it may fail halfway, as it hangs up
    down = next_push(*sub, "box_down");
    CHECK(down.IsDefined() && down["pid"].as<long>() == 31338 && !down["crashed"].as<bool>() && !down["crash"]);
    CHECK(has(read(fs::path(fw::agent_dir()) / "agent.log"), "box 'flood' (pid 31338) was disconnected by the agent"));

    auto listed = crashes_now();
    CHECK(lists_pid(listed, 31337) && !lists_pid(listed, 31338) && !has_quiet(read(crash_file()), "polite"));
    sub.reset();
    a_new_agent();
    CHECK(lists_pid(crashes_now(), 31337));
}

// Clearing takes one graph's records, for good, and every window hears of it
TEST_CASE(clearing_takes_only_that_graphs_crashes_and_tells_the_subscribers) {
    raw_box("mine", 41001, nullptr, "/g/mine.graph.yaml").reset();
    raw_box("theirs", 41002, nullptr, "/g/theirs.graph.yaml").reset();
    CHECK(wait_until([&] { return has_quiet(read(crash_file()), "41002"); }));

    auto window = connected();
    CHECK(window->send("{\"op\":\"subscribe\"}"));
    CHECK(reply_of(*window)["ok"].as<bool>());
    auto asks = connected();
    CHECK(asks->send("{\"op\":\"clear_crashes\",\"graph\":\"/g/mine.graph.yaml\"}"));
    CHECK(reply_of(*asks)["ok"].as<bool>());
    const auto told = next_push(*window, "crashes_cleared");
    CHECK(told.IsDefined() && told["graph"].as<std::string>() == "/g/mine.graph.yaml");
    auto listed = crashes_now();
    CHECK(!lists_pid(listed, 41001) && lists_pid(listed, 41002));

    CHECK(asks->send("{\"op\":\"clear_crashes\",\"graph\":\"/g/none.graph.yaml\"}"));
    CHECK(reply_of(*asks)["ok"].as<bool>());
    CHECK(asks->send("{\"op\":\"clear_crashes\"}"));  // which graph is never guessed
    CHECK(!reply_of(*asks)["ok"].as<bool>());
    CHECK(lists_pid(crashes_now(), 41002));

    window.reset();
    asks.reset();
    a_new_agent();
    listed = crashes_now();
    CHECK(!lists_pid(listed, 41001) && lists_pid(listed, 41002));
}

// The latest 50 of all graphs; what cannot be read is left out, and the file is whole again afterwards
TEST_CASE(a_panel_takes_exactly_the_groups_it_names_and_every_change_is_told) {
    std::ofstream(project / "config" / "u.yaml") << "a: 1\nb: 2\nc: 3\n";
    fs::create_directories(project / ".fw" / "pending");
    std::ofstream(project / ".fw" / "pending" / "u.yaml.yaml")
        << "- {key: /a, value: '10', base: '1', scope: '', group: ''}\n"
           "- {key: /b, value: '20', base: '2', scope: '', group: gains}\n"
           "- {key: /c, value: '30', base: '3', scope: '', group: other}\n";
    const std::string root = project.string();
    const std::string head = "\"root\":\"" + root + "\",";
    const auto unit = [](const std::string& group) {
        return "{\"file\":\"u.yaml\",\"scope\":\"\",\"group\":\"" + group + "\"}";
    };
    const auto left = [&](fw::AgentConnection& c) {
        CHECK(c.send("{\"op\":\"diff\"," + head.substr(0, head.size() - 1) + "}"));
        std::string keys;
        for (const auto& l : reply_of(c)["lines"]) keys += l["key"].as<std::string>();
        return keys;
    };
    std::ofstream(project / "config" / "keep.yaml") << "k: 1\n";  // a box holds the agent up for the whole case
    fw::GraphSpec g;
    g.root = root;
    g.add("s", "scaled").connect("config://keep.yaml", "s.gain");
    fw::Container c(g);
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    fw::AgentLink link("box", [&](const std::string& path) { c.reload_file(path); });

    auto window = connected();
    CHECK(window->send("{\"op\":\"subscribe\"}"));
    CHECK(reply_of(*window)["ok"].as<bool>());
    auto asks = connected();

    // The default group alone: an empty field in the older form would have taken all three
    CHECK(asks->send("{\"op\":\"commit\"," + head + "\"units\":[" + unit("") + "]}"));
    auto r = reply_of(*asks);
    CHECK(r["ok"].as<bool>() && r["written"].size() == 1);
    auto told = next_push(*window, "pending_changed");
    CHECK(told.IsDefined() && told["root"].as<std::string>() == fs::weakly_canonical(project).string());
    CHECK(has(read(project / "config" / "u.yaml"), "a: 10\nb: 2\nc: 3\n"));
    CHECK(left(*asks) == "/b/c");

    // No group named: none taken, and nothing to tell
    CHECK(asks->send("{\"op\":\"commit\"," + head + "\"units\":[]}"));
    CHECK(reply_of(*asks)["written"].size() == 0);
    CHECK(asks->send("{\"op\":\"discard\"," + head + "\"units\":[]}"));
    CHECK(reply_of(*asks)["lines"].size() == 0);
    CHECK(left(*asks) == "/b/c");

    CHECK(asks->send("{\"op\":\"discard\"," + head + "\"units\":[" + unit("gains") + "]}"));
    CHECK(reply_of(*asks)["lines"].size() == 1);
    CHECK(next_push(*window, "pending_changed").IsDefined());
    CHECK(left(*asks) == "/c");

    // Two groups of a file in one request: one change of the file, one copy of what it was
    std::ofstream(project / ".fw" / "pending" / "u.yaml.yaml")
        << "- {key: /b, value: '20', base: '2', scope: '', group: gains}\n"
           "- {key: /c, value: '30', base: '3', scope: '', group: other}\n";
    const auto copies = [&] {
        int n = 0;
        for (const auto& e : fs::directory_iterator(project / ".fw" / "history"))
            if (e.path().filename().string().rfind("u.yaml.", 0) == 0) ++n;
        return n;
    };
    const int before = copies();
    CHECK(asks->send("{\"op\":\"commit\"," + head + "\"units\":[" + unit("gains") + "," + unit("other") + "]}"));
    CHECK(reply_of(*asks)["written"].size() == 2);
    CHECK(next_push(*window, "pending_changed").IsDefined());
    CHECK(copies() == before + 1);
    CHECK(has(read(project / "config" / "u.yaml"), "a: 10\nb: 20\nc: 30\n"));

    // What a box changes is told too
    CHECK(wait_until([&] {
        return params("set config://keep.yaml#/k 2.5").code == 0;
    }));  // also: a link without a container hears it while stats are on
    CHECK(next_push(*window, "pending_changed").IsDefined());
    CHECK(params("discard").code == 0);
    CHECK(next_push(*window, "pending_changed").IsDefined());
    CHECK(asks->send(
        "{\"op\":\"propose\",\"id\":1," + head + "\"path\":\"" + (project / "config" / "keep.yaml").string() +
        "\",\"entries\":[{\"key\":\"/k\",\"value\":\"7\",\"base\":\"1\",\"scope\":\"\",\"group\":\"\",\"persist\":true,\"apply\":false}]}"));
    CHECK(next_push(*asks, "proposed").IsDefined());
    CHECK(next_push(*window, "pending_changed").IsDefined());
    CHECK(params("discard").code == 0);
    CHECK(c.deactivate() == fw::Result::ok && c.cleanup() == fw::Result::ok);
}

TEST_CASE(the_crash_file_keeps_the_latest_and_survives_lines_that_cannot_be_read) {
    auto alive = connected();  // no new agent reads the file before the one below
    {
        std::ofstream f(crash_file(), std::ios::trunc);
        for (int i = 1; i <= 60; ++i) {
            f << "{\"box\":\"b\",\"pid\":" << i << ",\"graph\":\"/g\",\"time\":" << i << "}\n";
            if (i == 55) f << "not json at all\n{\"box\":\"no pid\",\"graph\":\"/g\",\"time\":1}\n";
        }
        f << "{\"box\":\"killed while wri";
    }
    alive.reset();
    a_new_agent();
    auto listed = crashes_now();
    CHECK(listed.size() == 50 && listed[0]["pid"].as<long>() == 11 && listed[49]["pid"].as<long>() == 60);
    const auto lines_in_file = [] {
        std::istringstream all(read(crash_file()));
        std::size_t n = 0;
        for (std::string line; std::getline(all, line); ++n)
            CHECK(!YAML::Load(line)["box"].as<std::string>().empty() && line.back() == '}');
        return n;
    };
    CHECK(lines_in_file() == 50);

    auto next = raw_box("next", 777001);
    next.reset();
    CHECK(wait_until([&] { return has_quiet(read(crash_file()), "777001"); }));
    listed = crashes_now();
    CHECK(listed.size() == 50 && listed[0]["pid"].as<long>() == 12 && listed[49]["pid"].as<long>() == 777001);
    CHECK(lines_in_file() == 50);
    fs::remove(crash_file());
}

namespace {
// A message's fields and their JSON kinds, names sorted; an array is the shape of its first item
std::string shape_of(const YAML::Node& n, const std::string& indent) {
    if (n.IsMap()) {
        std::vector<std::string> keys;
        for (const auto& kv : n) keys.push_back(kv.first.as<std::string>());
        std::sort(keys.begin(), keys.end());
        std::string out = "{";
        for (std::size_t i = 0; i < keys.size(); ++i)
            out += std::string(i ? "," : "") + "\n" + indent + "  " + fw::json_string(keys[i]) + ": " +
                   shape_of(n[keys[i]], indent + "  ");
        return out + (keys.empty() ? "}" : "\n" + indent + "}");
    }
    if (n.IsSequence()) return n.size() == 0 ? "[]" : "[" + shape_of(n[0], indent) + "]";
    if (n.IsNull()) return "\"null\"";
    const std::string text = n.Scalar();
    if (n.Tag() == "!") return "\"string\"";  // quoted
    if (text == "true" || text == "false") return "\"boolean\"";
    char* end = nullptr;
    std::strtod(text.c_str(), &end);
    return !text.empty() && *end == 0 ? "\"number\"" : "\"string\"";
}
}  // namespace

// The extensions' types of these messages are written by hand (editor/src/agent_client.ts, pending_view.ts,
// live_stats.ts; viewer/src/core/agent_stream.ts). What fw_agent and a box really send is kept as a fixture, which
// the extensions' unit tests hold their types against: a field renamed here fails this case, and the fixture written
// again fails theirs until the types follow.
TEST_CASE(the_messages_the_extensions_read_are_as_their_fixture_says) {
    {
        auto d = *fw::Registry::instance().find("regain");
        d.name = "regain_shaped";
        d.outputs[0].wire = "test_msgs/msg/Gain";
        d.outputs[0].codec = &gain_codec;
        fw::Registry::instance().add(d);
    }
    std::ofstream(project / "config" / "shape.yaml") << "a: 1\n";
    fs::create_directories(project / ".fw" / "pending");
    std::ofstream(project / ".fw" / "pending" / "shape.yaml.yaml")
        << "- {key: /a, value: '10', base: '1', scope: '', group: ''}\n";
    fw::GraphSpec g;
    g.root = project.string();
    g.add("r", "regain_shaped");
    fw::Container c(g);
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    const long me = ::getpid();

    std::vector<std::pair<std::string, YAML::Node>> seen;
    Viewer v;
    CHECK(v.send("{\"op\":\"subscribe\"}"));
    CHECK(v.reply()["ok"].as<bool>());
    const auto pushed = [&](const std::string& op) {
        CHECK(v.until([&] { return v.line_with(op).IsDefined(); }));
        seen.emplace_back(op, YAML::Clone(v.line_with(op)));
    };

    ::setenv("FW_LAUNCH_PID", "4242", 1);
    fw::BoxControl control{"/shape.graph.yaml", "abc", &c, [](const std::string&) { return "float64 k\n"; }, ""};
    auto link = std::make_unique<fw::AgentLink>("shaped", [](const std::string&) {}, control);
    ::unsetenv("FW_LAUNCH_PID");
    c.push("r.x", fw::make_msg(1, fw::Time{1}));  // a port, a handler and an output with counts
    pushed("box_up");
    pushed("tappable");
    pushed("stats");
    CHECK(v.send(stream_request(me, "output", "r.g", true)));
    CHECK(v.reply()["ok"].as<bool>());
    c.push("r.x", fw::make_msg(2, fw::Time{2}));  // the channel is told with its first frame
    pushed("channel");
    raw_box("shape_lost", 424242, nullptr, "/shape.graph.yaml").reset();  // without goodbye: a crash
    CHECK(v.until([&] {
        for (const auto& l : v.lines)
            if (l["op"] && l["op"].as<std::string>() == "box_down" && l["crash"])
                return seen.emplace_back("box_down", YAML::Clone(l)), true;
        return false;
    }));
    CHECK(v.send("{\"op\":\"subscribe\"}"));
    seen.emplace_back("subscribe (reply)", v.reply());
    CHECK(v.send("{\"op\":\"diff\",\"root\":" + fw::json_string(project.string()) + "}"));
    seen.emplace_back("diff (reply)", v.reply());
    CHECK(v.send("{\"op\":\"discard\",\"root\":" + fw::json_string(project.string()) + "}"));
    seen.emplace_back("discard (reply)", v.reply());
    pushed("pending_changed");
    CHECK(v.send("{\"op\":\"clear_crashes\",\"graph\":\"/shape.graph.yaml\"}"));
    CHECK(v.reply()["ok"].as<bool>());
    pushed("crashes_cleared");
    link.reset();
    CHECK(c.deactivate() == fw::Result::ok && c.cleanup() == fw::Result::ok);
    fs::remove(project / "config" / "shape.yaml");

    std::string now = "{";
    for (std::size_t i = 0; i < seen.size(); ++i)
        now += std::string(i ? "," : "") + "\n  " + fw::json_string(seen[i].first) + ": " +
               shape_of(seen[i].second, "  ");
    now += "\n}\n";
    const fs::path fixture = FW_AGENT_FIXTURE;
    if (std::getenv("FW_WRITE_AGENT_FIXTURE")) std::ofstream(fixture) << now;
    const bool same = read(fixture) == now;
    if (!same)
        std::printf(
            "  The messages fw_agent and a box send are not what %s says. If that is meant:\n"
            "    1. write it again: FW_WRITE_AGENT_FIXTURE=1 ./test_agent (in the build folder)\n"
            "    2. make the extensions' types follow, which their unit tests then ask for (npm run test:unit in\n"
            "       editor and in viewer): editor/src/agent_client.ts (BoxInfo, CrashRecord), pending_view.ts\n"
            "       (PendingLine), live_stats.ts (BoxStatsJson); viewer/src/core/agent_stream.ts (LiveBox, Tappable,\n"
            "       StreamChannel)\n"
            "  They are now:\n%s",
            fixture.c_str(), now.c_str());
    CHECK(same);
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
