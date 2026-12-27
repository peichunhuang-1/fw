// BoxNode's configure failure, stop_box and destruction, out:// files' descriptors, SimWorld's world message and
// /clock across threads, and shared memory names. Where no assertion can see a race, fw/docker/sanitize.sh does.
#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/resource.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <geometry_msgs/msg/point.hpp>
#include <lifecycle_msgs/msg/state.hpp>
#include <rclcpp/rclcpp.hpp>
#include <rclcpp/serialization.hpp>
#include <rclcpp/serialized_message.hpp>
#include <std_msgs/msg/int32.hpp>
#include <std_msgs/msg/string.hpp>

#include "box_test.hpp"
#include "check.hpp"
#include "fw/fw.hpp"
#include "fw/ros/box_node.hpp"
#include "fw/ros/fs_writers.hpp"
#include "fw/ros/mcap_driver.hpp"
#include "fw/ros/sim_world.hpp"
#include "fw/sim_protocol.hpp"
#include "ros/mcap_file.hpp"
#include "ros/shm_ring.hpp"
#include "ros_test.hpp"

using namespace std::chrono_literals;
namespace fs = std::filesystem;
using geometry_msgs::msg::Point;
using std_msgs::msg::Int32;

namespace {

int count_open_fds() {
    DIR* d = ::opendir("/proc/self/fd");
    if (!d) return -1;
    int n = 0;
    while (const dirent* e = ::readdir(d)) {
        if (e->d_name[0] != '.') ++n;
    }
    ::closedir(d);
    return n - 1;  // exclude opendir's own fd
}

struct AuditCfgSrc {
    void on_configure(fw::PluginContext& ctx) {
        for (int i = 0; i < 32; ++i) {
            Point p;
            p.x = static_cast<double>(i);
            ctx.emit("v", p);
        }
    }
};

void audit_sink_point(const Point&) {}
void audit_to_point(const int& x, Point& p) { p.x = static_cast<double>(x); }
void audit_error_int(fw::Context& ctx, const Int32&) { ctx.report(fw::Health::error, "audit stop_box boom"); }
void audit_sink_int(const Int32&) {}
std::atomic<int> audit_counted{0};
void audit_count_int(const Int32&) { ++audit_counted; }

}  // namespace

FW_REGISTER_FS_PLUGIN(AuditCfgSrc, PREFIX("auditcfg"), OUTPUTS(("v", Point)), ON_CONFIGURE(&AuditCfgSrc::on_configure));
FW_REGISTER_ALGORITHM(audit_sink_point, INPUTS(("p", Point, trigger, QUEUE(64, drop_oldest))));
FW_REGISTER_ALGORITHM(audit_to_point, INPUTS(("x", int, trigger, QUEUE(16, drop_oldest))), OUTPUTS(("y", Point)));
FW_REGISTER_ROS_OUTPUT(audit_ros_out_int, INPUTS(("x", Int32, trigger)));
FW_REGISTER_ALGORITHM(audit_error_int, INPUTS(("x", Int32, trigger, QUEUE(8, drop_oldest))));
FW_REGISTER_ALGORITHM(audit_sink_int, INPUTS(("x", Int32, trigger, QUEUE(16, drop_oldest))));
FW_REGISTER_ALGORITHM(audit_count_int, INPUTS(("x", Int32, trigger, QUEUE(128, drop_oldest))));  // holds a clip
FW_REGISTER_MCAP_DRIVER(audit_mcap_play, OUTPUTS(("out", Int32)));

// A configure that fails after the box's taps started: the tap thread stops before the recorder and the tap
// publishers go (docs/plans/issues/2026-12-27-box-configure-failure-order.md). Before the fix a Release build crashed
// here; the sanitizers name the use after free
TEST_CASE(box_configure_failure_stops_taps_first) {
    fwtest::TempFolder tmp("audit_boxnode_cfg");
    tmp.write("auditcfg/init.yaml", "x: 1.0\n");

    fw::GraphSpec g;
    g.root = tmp.root.string();
    g.boxes["cfgbox"].tap_record = true;
    g.add("sink", "audit_sink_point", "cfgbox");
    g.add("bad_out", "audit_ros_out_int", "cfgbox");
    // Topic "/123invalid" passes fw::validate() (only rejects whitespace) but throws InvalidTopicNameError in
    // BoxNode::open_remote() -> create_generic_publisher(), AFTER box_.configure() started tap_thread and
    // AuditCfgSrc::on_configure emitted 32 tapped Points
    g.blocks.back().ros["x"].topic = "/123invalid";
    g.connect("auditcfg://init.yaml", "sink.p");
    g.tap("auditcfg://init.yaml.v", /*record=*/true, /*publish=*/true);

    for (int i = 0; i < 8; ++i) {
        auto node = std::make_shared<fw::ros::BoxNode>(g, "cfgbox");
        const auto st = node->configure();
        CHECK(st.id() == lifecycle_msgs::msg::State::PRIMARY_STATE_UNCONFIGURED);
    }
}

// A stop_box stop under way while the BoxNode is destroyed: no thread is left using it, and none ends the process
// (docs/plans/issues/2026-12-27-box-stopper-on-destroy.md). Before the fix it ended in std::terminate
TEST_CASE(box_stop_box_while_destroyed) {
    for (int i = 0; i < 15; ++i) {
        fw::GraphSpec g;
        g.boxes["stopbox"];
        g.add("boom", "audit_error_int", "stopbox");
        g.blocks.back().on_error = fw::OnError::stop_box;

        auto node = std::make_shared<fw::ros::BoxNode>(g, "stopbox");
        CHECK(node->configure().id() == lifecycle_msgs::msg::State::PRIMARY_STATE_INACTIVE);
        CHECK(node->activate().id() == lifecycle_msgs::msg::State::PRIMARY_STATE_ACTIVE);
        // The error starts the stop on a thread of its own; the node is destroyed at another point of it each round.
        // The delay is no wait for anything: it moves the destruction through the stop
        Int32 m;
        m.data = i;
        node->box().push("boom.x", fw::make_msg(m, fw::Time{1}));
        std::this_thread::sleep_for(std::chrono::microseconds(50 * (i % 8)));
        node.reset();
    }
}

// An out:// .mcap whose writes fail (the file size limit): its descriptor is closed all the same
// (docs/plans/issues/2026-12-27-out-plugin-fd-leak.md)
TEST_CASE(out_file_closed_after_write_errors) {
    fwtest::TempFolder tmp("audit_fd_leak");
    rlimit orig_lim{};
    CHECK(::getrlimit(RLIMIT_FSIZE, &orig_lim) == 0);
    auto old_sig = ::signal(SIGXFSZ, SIG_IGN);

    const int fds_before = count_open_fds();
    {
        fw::GraphSpec g;
        g.root = tmp.root.string();
        g.add("to_pt", "audit_to_point").connect("to_pt.y", "out://runs/fsize.mcap");
        fw::Container c(g);
        CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);

        // Lower soft RLIMIT_FSIZE to 16 bytes so ::open() succeeds, then McapFile header write throws EFBIG.
        rlimit small_lim = orig_lim;
        small_lim.rlim_cur = 16;
        CHECK(::setrlimit(RLIMIT_FSIZE, &small_lim) == 0);

        for (int k = 1; k <= 6; ++k) {
            c.push("to_pt.x", fw::make_msg(k, fw::Time{k}));
            CHECK(c.wait_quiescent(2s));
        }

        // Restore RLIMIT_FSIZE before shutdown/cleanup
        CHECK(::setrlimit(RLIMIT_FSIZE, &orig_lim) == 0);
        c.shutdown();
    }
    ::signal(SIGXFSZ, old_sig);

    const int fds_after = count_open_fds();
    const int leaked = fds_after - fds_before;
    std::printf("  open fds before=%d after=%d leaked=%d\n", fds_before, fds_after, leaked);
    CHECK(leaked == 0);
}

// SimWorld's world message read while a ROS thread replaces it. No assertion sees the race: fw/docker/sanitize.sh
// thread does (docs/plans/issues/2026-12-27-sim-world-getter-race.md)
TEST_CASE(sim_world_read_while_replaced) {
    fw::GraphSpec g;
    g.boxes["simbox"];
    g.add("s", "audit_sink_int", "simbox");
    fw::ros::SimWorld sim(g, "simbox");

    auto pub_node = std::make_shared<rclcpp::Node>("audit_world_pub");
    rclcpp::QoS q{rclcpp::KeepLast(1)};
    q.reliable().transient_local();
    auto pub = pub_node->create_publisher<std_msgs::msg::String>(fw::sim_protocol::world.name, q);

    // Wait until DDS matches SimWorld's /fw_sim/world subscription before racing reads & writes
    CHECK(fwtest::wait_until([&] { return pub->get_subscription_count() >= 1; }, 5000ms));

    std::atomic<bool> stop_pub{false};
    std::atomic<int> sent{0};
    std::thread pub_thread([&] {
        for (int i = 0; !stop_pub.load(std::memory_order_relaxed) && i < 1500; ++i) {
            std_msgs::msg::String m;
            // Alternate short (SSO) and long (heap) strings to force buffer reallocation
            m.data = (i % 2 == 0) ? ("{\"v\":" + std::to_string(i) + "}")
                                  : ("{\"v\":" + std::to_string(i) + ",\"pad\":\"" + std::string(180, 'x') + "\"}");
            pub->publish(m);
            ++sent;
            std::this_thread::sleep_for(200us);
        }
    });

    // Wait for first message to arrive so sim.world() is non-empty, then hammer concurrent reads during updates
    CHECK(fwtest::wait_until([&] { return sent.load() >= 5; }, 2000ms));
    std::size_t total_len = 0;
    const auto end = std::chrono::steady_clock::now() + 300ms;
    while (std::chrono::steady_clock::now() < end) {
        const std::string& w = sim.world();
        total_len += w.size();
        for (char ch : w) total_len += static_cast<unsigned char>(ch) & 1u;
        total_len += sim.world_json().size();
        std::this_thread::yield();
    }

    stop_pub.store(true, std::memory_order_relaxed);
    pub_thread.join();
    std::printf("  read SimWorld::world() and world_json() for 300 ms (checksum=%zu)\n", total_len);
    CHECK(total_len > 0);
}

// Two BoxNodes of one process replay at once: both publish /clock and look for another publisher of it. No assertion
// sees the race: fw/docker/sanitize.sh thread does (docs/plans/issues/2026-12-27-publish-clock-static-race.md)
TEST_CASE(two_replaying_boxes_publish_clock) {
    audit_counted = 0;
    fwtest::TempFolder tmp("audit_clock_race");
    const fs::path bag = tmp.root / "clip.mcap";
    {
        const int fd = ::open(bag.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        CHECK(fd >= 0);
        fw::ros::McapFile mf(fd, bag.string());
        const auto ch = mf.add_channel("/audit_in", "std_msgs/msg/Int32", {}, [](const std::string&) {});
        rclcpp::Serialization<Int32> ser;
        // Span 2.3s of replay time so both boxes cross BoxNode::publish_clock()'s 2s `next_look` wall-clock window
        // AFTER their clock_pub_ publishers are already constructed (no global create_publisher mutex serializing
        // them).
        for (int i = 0; i <= 46; ++i) {
            Int32 m;
            m.data = i;
            rclcpp::SerializedMessage sm;
            ser.serialize_message(&m, &sm);
            const std::int64_t t = static_cast<std::int64_t>(i) * 50'000'000LL;  // 50 ms step -> 2.3 s total
            mf.write(ch, t, t, sm.get_rcl_serialized_message().buffer, sm.get_rcl_serialized_message().buffer_length);
        }
        mf.close();
        ::close(fd);
    }

    auto make_replay_graph = [&](const std::string& box_name) {
        fw::GraphSpec g;
        g.root = tmp.root.string();
        g.use_sim_time = true;
        g.boxes[box_name];
        g.add("play", "audit_mcap_play", box_name);
        g.block("play").files = {bag.string()};
        g.block("play").ros["out"].topic = "/audit_in";
        g.add("sink", "audit_count_int", box_name);
        g.connect("play.out", "sink.x");
        return g;
    };

    auto a = std::make_shared<fw::ros::BoxNode>(make_replay_graph("clk_a"), "clk_a");
    auto b = std::make_shared<fw::ros::BoxNode>(make_replay_graph("clk_b"), "clk_b");
    const std::vector<fwtest::Node> nodes{a, b};
    fwtest::Spinner spin(nodes);
    CHECK(a->configure().id() == lifecycle_msgs::msg::State::PRIMARY_STATE_INACTIVE);
    CHECK(b->configure().id() == lifecycle_msgs::msg::State::PRIMARY_STATE_INACTIVE);
    // Activate both boxes simultaneously from two threads so there is no happens-before edge between their first
    // calls to BoxNode::publish_clock() (which share function-local `static next_look` and `static said`).
    std::atomic<bool> go{false};
    std::thread ta([&] {
        while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
        a->activate();
    });
    std::thread tb([&] {
        while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
        b->activate();
    });
    go.store(true, std::memory_order_release);
    ta.join();
    tb.join();
    // Until both clips (2.3 s, past the 2 s between the looks for another /clock) are delivered
    CHECK(fwtest::wait_until([] { return audit_counted.load() >= 2 * 47; }, 60s));
    for (const auto& n : nodes) {
        n->deactivate();
        n->cleanup();
    }
}

// Shared memory names longer than the ring's fields hold: refused when made, never cut short so that a reader cannot
// find the segment
TEST_CASE(shm_ring_names_too_long_refused) {
    // A reader's key
    bool key_rejected = false;
    try {
        fw::ros::shm::Writer w("shortbox", 4, {std::string(64, 'k')});
    } catch (const std::runtime_error&) { key_rejected = true; }
    std::printf("  shm_ring key>=64 rejected=%d (expected 1)\n", key_rejected ? 1 : 0);
    CHECK(key_rejected);

    // A box name of 110 characters makes a data segment name longer than the field it is written to
    const std::string long_box(110, 'b');
    bool writer_threw = false;
    bool reader_opened = false;
    std::string reader_err;
    try {
        fw::ros::shm::Writer w(long_box, 4, {"r1#stream"});
        fw::ros::shm::Doorbell bell("rxbox");
        try {
            fw::ros::shm::Reader r(w.name(), "r1#stream", bell, false);
            reader_opened = true;
        } catch (const std::exception& e) { reader_err = e.what(); }
    } catch (const std::exception&) { writer_threw = true; }
    std::printf("  long_box(110): writer_threw=%d reader_opened=%d reader_err='%s'\n", writer_threw ? 1 : 0,
                reader_opened ? 1 : 0, reader_err.c_str());
    // Desired contract: either Writer rejects a too-long box name upfront OR Reader succeeds cleanly.
    CHECK(writer_threw || reader_opened);
}

int main(int argc, char** argv) {
    rclcpp::init(argc, argv);
    const int rc = fwtest::run_all();
    rclcpp::shutdown();
    return rc;
}
