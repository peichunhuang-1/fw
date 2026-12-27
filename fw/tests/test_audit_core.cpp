// Ingress against the lifecycle, AgentConnection across threads, fw docs' and fw's scanners of C++ and package.xml,
// and fw_agent's socket path. The race cases are checked by assertions here and, with no assertion that can see the
// race, by fw/docker/sanitize.sh thread.
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "box_test.hpp"
#include "check.hpp"
#include "doc_engine.hpp"
#include "fw/agent.hpp"
#include "fw/fw.hpp"
#include "fw/param_file.hpp"
#include "package_xml.hpp"

using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace {

struct AuditCalib {
    double bias = 0;
};

void audit_noop(const int&) {}
void audit_propose(const int& x, AuditCalib& out) { out.bias = static_cast<double>(x); }

}  // namespace

FW_PARAMS(AuditCalib, GROUP("live", APPLY(immediate), FIELD(bias, DEFAULT(0))))
FW_REGISTER_ALGORITHM(audit_noop, INPUTS(("x", int, trigger, QUEUE(16, drop_oldest))));
FW_REGISTER_ALGORITHM(audit_propose, INPUTS(("x", int, trigger, QUEUE(16, drop_oldest))), OUTPUTS(("cal", AuditCalib)));

// Work posted or entered on an ingress lane while deactivate runs is either drained by it or refused: none runs
// during cleanup, and deactivate never misses one (docs/plans/issues/2026-12-27-ingress-lane-counted-after-check.md)
TEST_CASE(ingress_lane_never_runs_after_deactivate) {
    fw::GraphSpec g;
    g.boxes["box"].stop_timeout = 150ms;
    g.add("n", "audit_noop", "box");
    fw::Container c(g);
    CHECK(c.validate().ok());

    std::atomic<int> entered_during_cleanup{0};
    std::atomic<int> ran_during_cleanup{0};
    std::atomic<int> restart_required_count{0};
    std::atomic<int> posted{0};

    for (int round = 0; round < 150; ++round) {
        if (c.configure() != fw::Result::ok) {
            ++restart_required_count;
            break;
        }
        auto lane = c.ingress_lane(8);
        CHECK(c.activate() == fw::Result::ok);

        std::atomic<bool> stop_producers{false};
        std::atomic<bool> in_cleanup{false};
        std::vector<std::thread> producers;
        for (int t = 0; t < 2; ++t) {
            producers.emplace_back([&] {
                while (!stop_producers.load(std::memory_order_relaxed)) {
                    if (c.post_ingress(
                            *lane,
                            [&] {
                                if (in_cleanup.load(std::memory_order_acquire)) ++ran_during_cleanup;
                            },
                            [] {}))
                        ++posted;
                    std::this_thread::yield();
                }
            });
            producers.emplace_back([&] {
                while (!stop_producers.load(std::memory_order_relaxed)) {
                    if (c.enter_ingress(*lane)) {
                        if (in_cleanup.load(std::memory_order_acquire)) ++entered_during_cleanup;
                        std::this_thread::yield();
                        c.leave_ingress(*lane);
                    }
                    std::this_thread::yield();
                }
            });
        }

        // Deactivate while the producers are posting: wait until they are, not for a time
        const int before = posted.load();
        CHECK(fwtest::wait_until([&] { return posted.load() >= before + 8; }, 5000ms));
        const auto deact = c.deactivate();
        if (deact == fw::Result::restart_required) {
            ++restart_required_count;
            stop_producers.store(true, std::memory_order_relaxed);
            for (auto& th : producers) th.join();
            break;
        }
        in_cleanup.store(true, std::memory_order_release);
        const auto cln = c.cleanup();
        in_cleanup.store(false, std::memory_order_release);
        stop_producers.store(true, std::memory_order_relaxed);
        for (auto& th : producers) th.join();
        if (cln != fw::Result::ok) {
            ++restart_required_count;
            break;
        }
    }

    std::printf("  entered_during_cleanup=%d ran_during_cleanup=%d restart_required=%d\n",
                entered_during_cleanup.load(), ran_during_cleanup.load(), restart_required_count.load());
    CHECK(entered_during_cleanup.load() == 0);
    CHECK(ran_during_cleanup.load() == 0);
    CHECK(restart_required_count.load() == 0);
}

// A worker's send_raw and the fw:agent thread's receive and closed on one AgentConnection while the peer drops it.
// No assertion sees the race: fw/docker/sanitize.sh thread does
// (docs/plans/issues/2026-12-27-agent-connection-closed-race.md)
TEST_CASE(agent_connection_closed_across_threads) {
    fwtest::TempFolder tmp("audit_agent_race");
    const fs::path runtime_dir = tmp.root / "rt";
    const fs::path sock_dir = runtime_dir / "fw";
    fs::create_directories(sock_dir);
    ::chmod(sock_dir.c_str(), 0700);
    const fs::path sock_path = sock_dir / "agent.sock";

    const char* old_xdg = std::getenv("XDG_RUNTIME_DIR");
    const std::string saved_xdg = old_xdg ? old_xdg : "";
    const bool had_xdg = old_xdg != nullptr;
    ::setenv("XDG_RUNTIME_DIR", runtime_dir.c_str(), 1);

    const int srv = ::socket(AF_UNIX, SOCK_STREAM, 0);
    CHECK(srv >= 0);
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::strncpy(addr.sun_path, sock_path.c_str(), sizeof(addr.sun_path) - 1);
    ::unlink(sock_path.c_str());
    CHECK(::bind(srv, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    CHECK(::listen(srv, 16) == 0);

    // Trigger AgentLink's exact two-thread pattern: fw:agent thread loops in conn->receive()/conn->closed(),
    // while worker thread calls conn->send_raw() inside propose() right as the peer resets the connection.
    std::atomic<bool> stop_srv{false};
    std::atomic<int> accepted{0};
    std::thread server_thread([&] {
        while (!stop_srv.load(std::memory_order_relaxed)) {
            pollfd pfd{srv, POLLIN, 0};
            if (::poll(&pfd, 1, 20) <= 0) continue;
            const int cli = ::accept(srv, nullptr, nullptr);
            if (cli < 0) continue;
            ++accepted;
            // Read hello, then hold briefly and drop connection right as a proposal arrives so send_raw() sees EPIPE
            // concurrently with fw:agent's receive() seeing EOF and calling closed().
            char buf[4096];
            pollfd cfd{cli, POLLIN, 0};
            if (::poll(&cfd, 1, 200) > 0) {
                const ssize_t n = ::read(cli, buf, sizeof(buf));
                (void)n;
            }
            // Wait up to 40ms for a propose line, then immediately reset with SO_LINGER=0 (RST) so send_raw hits EPIPE
            if (::poll(&cfd, 1, 40) > 0) {
                const ssize_t n = ::read(cli, buf, sizeof(buf));
                (void)n;
            }
            linger lg{1, 0};
            ::setsockopt(cli, SOL_SOCKET, SO_LINGER, &lg, sizeof(lg));
            ::close(cli);
        }
    });

    tmp.write("config/cal.yaml", "bias: 0\n");
    fw::GraphSpec g;
    g.root = tmp.root.string();
    g.boxes["box"].stop_timeout = 8s;
    g.add("p", "audit_propose", "box").connect("p.cal", "config://cal.yaml");
    {
        fw::Container c(g);
        CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
        fw::AgentLink link("box", [&](const std::string& path) { c.reload_file(path); });
        CHECK(fwtest::wait_until([&] { return accepted.load() >= 1; }, 3000ms));
        // Also test AgentConnection directly with 2 threads matching AgentLink's exact send_raw() vs receive()/closed()
        // pattern across 20 rapid peer drops (without 5s propose wait).
        for (int round = 0; round < 20; ++round) {
            std::string err;
            auto conn = fw::AgentConnection::open(err, /*start=*/false);
            if (!conn) continue;
            std::atomic<bool> done{false};
            std::thread sender([&] {
                const std::string payload(8192, 'a');
                while (!done.load(std::memory_order_relaxed)) {
                    if (!conn->send_raw(payload)) break;
                }
            });
            std::string line;
            for (int k = 0; k < 50 && !conn->closed(); ++k) { conn->receive(line, 2); }
            done.store(true, std::memory_order_relaxed);
            sender.join();
        }
        c.shutdown();
    }

    stop_srv.store(true, std::memory_order_relaxed);
    server_thread.join();
    ::close(srv);

    if (had_xdg) ::setenv("XDG_RUNTIME_DIR", saved_xdg.c_str(), 1);
    else ::unsetenv("XDG_RUNTIME_DIR");
    std::printf("  mock agent accepted=%d connections (inspect TSan for AgentConnection::closed_ race)\n",
                accepted.load());
    CHECK(accepted.load() >= 1);
}

// fw docs reads past C++14 digit separators (1'000) and does not take a macro written inside a raw string for one
TEST_CASE(fw_docs_reads_digit_separators_and_raw_strings) {
    fwtest::TempFolder tmp("audit_doc_engine");
    const fs::path hdr = tmp.root / "params" / "sample.hpp";
    tmp.write("params/sample.hpp", R"cpp(#pragma once
                                         namespace demo {
                                         struct AfterDigitSep {
                                             int x = 0;
                                         };
                                         struct CommentedAfterDigitSep {
                                             int z = 0;
                                         };
                                         struct InsideRaw {
                                             int y = 0;
                                         };
                                         static constexpr int kLimit = 1'000;
                                         }  // namespace demo
                                         FW_PARAMS(demo::AfterDigitSep, FIELD(x))
                                         /*
                                         FW_PARAMS(demo::CommentedAfterDigitSep, FIELD(z))
                                         */
                                         static constexpr const char* kRaw = R"(
FW_PARAMS(demo::InsideRaw, FIELD(y))
)";
    )cpp");

    fw::doc::BuildOptions opts;
    opts.package = "demo";
    opts.version = "0.1.0";
    opts.fw_version = "0.3.0";
    opts.headers.push_back({hdr, "params/sample.hpp", "params", false});

    fw::doc::DocIndex idx;
    std::string err;
    CHECK(fw::doc::build_doc_index(opts, idx, err));
    if (!err.empty()) std::printf("  doc_engine err: %s\n", err.c_str());

    bool found_after_digit_sep = false;
    bool found_commented_after_digit_sep = false;
    bool found_inside_raw = false;
    for (const auto& t : idx.types) {
        std::printf("  doc_engine indexed type: id=%s cpp=%s\n", t.id.c_str(), t.cpp.c_str());
        if (t.cpp == "demo::AfterDigitSep" || t.name == "AfterDigitSep") found_after_digit_sep = true;
        if (t.cpp == "demo::CommentedAfterDigitSep" || t.name == "CommentedAfterDigitSep")
            found_commented_after_digit_sep = true;
        if (t.cpp == "demo::InsideRaw" || t.name == "InsideRaw") found_inside_raw = true;
    }
    CHECK(found_after_digit_sep);
    CHECK(!found_commented_after_digit_sep);
    CHECK(!found_inside_raw);
}

// package.xml: a '>' inside an attribute, a self-closing tag and CDATA
TEST_CASE(package_xml_attributes_self_closing_and_cdata) {
    const std::string xml_attr_gt =
        "<package format=\"3\"><name>demo</name>"
        "<depend condition=\"$ROS_VERSION > 1\">rclcpp</depend></package>";
    const auto deps = fw::internal::xml_elements(fw::internal::without_xml_comments(xml_attr_gt), "depend");
    std::printf("  package_xml attr '>': got '%s' (expected 'rclcpp')\n",
                deps.empty() ? "<empty>" : deps[0].text.c_str());
    CHECK(deps.size() == 1 && deps[0].text == "rclcpp");

    const std::string xml_cdata = "<package format=\"3\"><name><![CDATA[my_pkg]]></name></package>";
    const auto names = fw::internal::xml_elements(fw::internal::without_xml_comments(xml_cdata), "name");
    std::printf("  package_xml CDATA: got '%s' (expected 'my_pkg')\n",
                names.empty() ? "<empty>" : names[0].text.c_str());
    CHECK(names.size() == 1 && names[0].text == "my_pkg");
}

// A socket path longer than sockaddr_un holds: fw_agent says so and leaves no socket of a cut name behind
TEST_CASE(fw_agent_refuses_a_socket_path_too_long) {
    fwtest::TempFolder tmp("audit_sun_path");
    // Build a directory path of 96 chars so "<dir>/fw/agent.sock" is 110 bytes (sun_path cap=108 -> truncates to
    // ".../fw/agent.so", leaving a stray truncated socket file before chmod() fails with ENOENT!)
    fs::path long_dir = tmp.root;
    while (long_dir.string().size() + 11 <= 96) long_dir /= "abcdefghij";
    if (long_dir.string().size() < 96) long_dir /= std::string(96 - long_dir.string().size() - 1, 'x');
    fs::create_directories(long_dir);
    const fs::path expected_sock = long_dir / "fw" / "agent.sock";
    std::printf("  expected socket path len=%zu (sun_path cap=%zu)\n", expected_sock.string().size(),
                sizeof(sockaddr_un::sun_path));
    CHECK(expected_sock.string().size() >= sizeof(sockaddr_un::sun_path));

    const std::string cmd = "XDG_RUNTIME_DIR='" + long_dir.string() + "' '" FW_BIN_DIR "/fw_agent' --idle 1 2>&1";
    std::string out;
    FILE* p = ::popen(cmd.c_str(), "r");
    CHECK(p != nullptr);
    char buf[512];
    while (p && std::fgets(buf, sizeof(buf), p)) out += buf;
    const int st = p ? ::pclose(p) : -1;
    const int code = WIFEXITED(st) ? WEXITSTATUS(st) : -1;

    // Inspect what files were created inside <long_dir>/fw/
    std::vector<std::string> entries;
    std::error_code ec;
    if (fs::exists(long_dir / "fw", ec)) {
        for (const auto& e : fs::directory_iterator(long_dir / "fw", ec))
            entries.push_back(e.path().filename().string());
    }
    std::printf("  fw_agent exit=%d out='%s' entries_in_fw_dir=[", code, out.c_str());
    for (std::size_t i = 0; i < entries.size(); ++i) std::printf("%s%s", i ? "," : "", entries[i].c_str());
    std::printf("]\n");

    // Desired contract: fw_agent must reject too-long socket paths cleanly BEFORE bind() (no stray truncated socket).
    bool stray_truncated_socket = false;
    for (const auto& name : entries) {
        if (name != "agent.lock" && name != "agent.log" && name != "agent.sock") stray_truncated_socket = true;
    }
    CHECK(!stray_truncated_socket);
    CHECK(out.find("too long") != std::string::npos);
}

int main() {
    fw::register_config_source();
    return fwtest::run_all();
}
