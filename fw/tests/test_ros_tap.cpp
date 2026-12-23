// Taps over ROS 2: recording to mcap (schemas, metadata, publish_time = envelope stamp, content as is),
// publishing on /fw/tap/..., views. Built only with ROS 2 and mcap_vendor.

#include <malloc.h>
#include <sys/resource.h>
#include <unistd.h>

#include <chrono>
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include <geometry_msgs/msg/point.hpp>
#include <geometry_msgs/msg/pose_stamped.hpp>
#include <lifecycle_msgs/msg/state.hpp>
#include <mcap/reader.hpp>
#include <rclcpp/rclcpp.hpp>
#include <rclcpp/serialization.hpp>

#include "box_test.hpp"
#include "check.hpp"
#include "fw/fw.hpp"
#include "fw/ros/box_node.hpp"
#include "fw/ros/tap_recorder.hpp"

using namespace std::chrono_literals;
using PoseStamped = geometry_msgs::msg::PoseStamped;
using Point = geometry_msgs::msg::Point;

namespace test_tap {
// An in-process type with a view for taps
struct Pose2 {
    double x = 0, y = 0;
};
inline void pose2_view(const Pose2& p, Point& out) {
    out.x = p.x;
    out.y = p.y;
}
}  // namespace test_tap

FW_REGISTER_TYPE(test_tap::Pose2, "test/Pose2", VIEW(geometry_msgs::msg::Point, &test_tap::pose2_view))

namespace {

using fwtest::wait_until;

// header.stamp 0 on purpose (content): the recording keeps it, publish_time carries the envelope stamp
void stamp_zero(const PoseStamped& in, PoseStamped& out) {
    out = in;
    out.header.stamp.sec = 0;
    out.header.stamp.nanosec = 0;
}
void to_pose2(const PoseStamped& in, test_tap::Pose2& out) { out = {in.pose.position.x, in.pose.position.y}; }
void move_to(const PoseStamped& in, fw::Write<test_tap::Pose2> p) { *p = {in.pose.position.x, in.pose.position.y}; }

}  // namespace

FW_REGISTER_ALGORITHM(stamp_zero, INPUTS(("in", PoseStamped, trigger, QUEUE(8, drop_oldest))),
                      OUTPUTS(("out", PoseStamped)));
FW_REGISTER_ALGORITHM(to_pose2, INPUTS(("in", PoseStamped, trigger, QUEUE(8, drop_oldest))),
                      OUTPUTS(("out", test_tap::Pose2)));
FW_REGISTER_ALGORITHM(move_to, INPUTS(("in", PoseStamped, trigger, QUEUE(8, drop_oldest))),
                      RESOURCES(("p", test_tap::Pose2, write)));

namespace {

template <class W>
W decode(const std::byte* data, std::size_t size) {
    rclcpp::SerializedMessage m(size);
    std::memcpy(m.get_rcl_serialized_message().buffer, data, size);
    m.get_rcl_serialized_message().buffer_length = size;
    W w;
    rclcpp::Serialization<W>().deserialize_message(&m, &w);
    return w;
}

bool contains(const std::string& s, const std::string& part) {
    if (s.find(part) != std::string::npos) return true;
    std::printf("  missing '%s'\n", part.c_str());
    return false;
}

}  // namespace

TEST_CASE(message_definitions_expand_dependencies) {
    const auto d = fw::ros::message_definition("geometry_msgs/msg/PoseStamped");
    CHECK(contains(d, "std_msgs/Header header"));
    const std::string sep = std::string(80, '=') + "\nMSG: ";
    for (const char* t : {"std_msgs/Header", "builtin_interfaces/Time", "geometry_msgs/Pose", "geometry_msgs/Point",
                          "geometry_msgs/Quaternion"}) {
        CHECK(contains(d, sep + t + "\n"));
        CHECK(d.find(sep + t + "\n") == d.rfind(sep + t + "\n"));  // each type once
    }
    CHECK(fw::ros::message_definition("no_such_pkg/msg/Nothing").empty());
}

TEST_CASE(record_and_publish) {
    const std::string dir = "/tmp/fw_tap_test_" + std::to_string(getpid());
    std::filesystem::remove_all(dir);
    fw::GraphSpec g;
    g.root = dir;
    g.box("tb").tap_record = true;
    g.add("z", "stamp_zero", "tb").add("p", "to_pose2", "tb");
    g.tap("z.out", true, true).tap("p.out", true, false);
    auto box = std::make_shared<fw::ros::BoxNode>(g, "tb", rclcpp::NodeOptions());
    auto ext = std::make_shared<rclcpp::Node>("tap_ext");
    std::mutex mu;
    std::vector<PoseStamped> seen;
    auto sub = ext->create_subscription<PoseStamped>("/fw/tap/tb/z/out", 10, [&](PoseStamped::ConstSharedPtr m) {
        std::lock_guard<std::mutex> lk(mu);
        seen.push_back(*m);
    });
    rclcpp::executors::MultiThreadedExecutor exec(rclcpp::ExecutorOptions(), 2);
    exec.add_node(box->get_node_base_interface());
    exec.add_node(ext);
    std::thread spin([&] { exec.spin(); });
    CHECK(box->configure().id() == lifecycle_msgs::msg::State::PRIMARY_STATE_INACTIVE);
    CHECK(box->activate().id() == lifecycle_msgs::msg::State::PRIMARY_STATE_ACTIVE);
    // The publisher appears with the first tapped message; send until the subscriber has matched and got one
    PoseStamped in;
    in.header.frame_id = "map";
    in.header.stamp.sec = 99;
    int sent = 0;
    CHECK(wait_until([&] {
        in.pose.position.x = sent;
        box->box().push("z.in", fw::make_msg(in, fw::Time{5'000'000'000 + sent}));
        box->box().push("p.in", fw::make_msg(in, fw::Time{5'000'000'000 + sent}));
        ++sent;
        std::this_thread::sleep_for(20ms);
        std::lock_guard<std::mutex> lk(mu);
        return !seen.empty();
    }));
    CHECK(box->box().wait_idle(2s));
    {
        std::lock_guard<std::mutex> lk(mu);
        CHECK(!seen.empty() && seen.back().header.stamp.sec == 0 && seen.back().header.frame_id == "map");
    }
    const auto st = box->box().stats();
    for (const auto& t : st.taps)
        CHECK(t.written == static_cast<std::uint64_t>(sent) && t.failed == 0 && t.dropped == 0);
    const std::string file = box->tap_file();
    // out/runs/<session>/<box>-<run>.mcap: this process reserved the session
    char run_hex[17];
    std::snprintf(run_hex, sizeof run_hex, "%016llx", static_cast<unsigned long long>(fw::process_run_id()));
    const auto fp = std::filesystem::path(file);
    CHECK(fp.parent_path().parent_path() == std::filesystem::path(dir) / "out" / "runs" &&
          fp.filename().string().rfind("tb-" + std::string(run_hex, 8), 0) == 0 && fp.extension() == ".mcap");
    box->shutdown();  // cleanup closes the file
    exec.cancel();
    spin.join();

    mcap::McapReader reader;
    CHECK(reader.open(file).ok());
    CHECK(reader.readSummary(mcap::ReadSummaryMethod::NoFallbackScan).ok());
    std::map<mcap::ChannelId, std::string> topic_of;
    for (const auto& [id, ch] : reader.channels()) {
        topic_of[id] = ch->topic;
        const auto schema = reader.schema(ch->schemaId);
        CHECK(ch->messageEncoding == "cdr" && schema && schema->encoding == "ros2msg");
        CHECK(ch->metadata.at("fw_tap") == "1" && ch->metadata.at("fw_box") == "tb");
        const std::string def(reinterpret_cast<const char*>(schema->data.data()), schema->data.size());
        if (ch->topic == "/fw/tap/tb/z/out") {
            CHECK(schema->name == "geometry_msgs/msg/PoseStamped" && contains(def, "MSG: std_msgs/Header"));
            CHECK(ch->metadata.at("fw_type") == "geometry_msgs/msg/PoseStamped" && !ch->metadata.count("fw_view"));
        } else {
            CHECK(ch->topic == "/fw/tap/tb/p/out" && schema->name == "geometry_msgs/msg/Point");
            CHECK(ch->metadata.at("fw_view") == "1" && ch->metadata.at("fw_type") == "test/Pose2");
        }
    }
    CHECK(topic_of.size() == 2);
    // Self-describing: fw_run and the manifest fragment (a graph built in code has no file or trees)
    {  // every record, the summary's indexes included (fw rec reads them)
        std::map<std::string, std::string> run;
        std::vector<std::string> attachments;
        int metadata_index = 0, attachment_index = 0;
        mcap::TypedRecordReader rr(*reader.dataSource(), sizeof(mcap::Magic));
        rr.onMetadata = [&](const mcap::Metadata& m, mcap::ByteOffset) {
            if (m.name == "fw_run") run.insert(m.metadata.begin(), m.metadata.end());
        };
        rr.onAttachment = [&](const mcap::Attachment& a, mcap::ByteOffset) { attachments.push_back(a.name); };
        rr.onMetadataIndex = [&](const mcap::MetadataIndex& i, mcap::ByteOffset) {
            metadata_index += i.name == "fw_run";
        };
        rr.onAttachmentIndex = [&](const mcap::AttachmentIndex&, mcap::ByteOffset) { ++attachment_index; };
        while (rr.next()) {}
        CHECK(metadata_index == 1 && attachment_index == 1);
        CHECK((attachments == std::vector<std::string>{"manifest/tb.yaml"}));
        CHECK(run.count("box") && run.at("box") == "tb" && run.at("run_id") == std::string(run_hex) &&
              run.at("session") == fp.parent_path().filename().string() && run.at("sim_time") == "false" &&
              run.at("abi").rfind(std::to_string(fw::kAbiVersion) + "/", 0) == 0 && run.count("git_commit") &&
              run.at("manifest_sha256").size() == 64);
    }
    int z = 0, p = 0;
    for (const auto& view : reader.readMessages()) {
        const auto& m = view.message;
        const auto k = static_cast<std::int64_t>(m.publishTime) - 5'000'000'000;
        CHECK(k >= 0 && k < sent && m.logTime > 0);
        if (topic_of[m.channelId] == "/fw/tap/tb/z/out") {
            const auto w = decode<PoseStamped>(m.data, m.dataSize);
            CHECK(w.header.stamp.sec == 0 && w.pose.position.x == static_cast<double>(k) &&
                  m.sequence == static_cast<std::uint32_t>(z + 1));
            ++z;
        } else {
            CHECK(decode<Point>(m.data, m.dataSize).x == static_cast<double>(k));
            ++p;
        }
    }
    CHECK(z == sent && p == sent);
    reader.close();

    // ros2 bag reads it (when the CLI is installed)
    const std::string cmd = "ros2 bag info -s mcap " + file + " 2>&1";
    if (FILE* f = popen(cmd.c_str(), "r")) {
        std::string out;
        char buf[512];
        while (fgets(buf, sizeof buf, f)) out += buf;
        const int rc = pclose(f);
        if (rc == 0) {
            CHECK(contains(out, "/fw/tap/tb/z/out"));
            CHECK(contains(out, "Messages:"));
        } else {
            std::printf("  (ros2 bag info unavailable, skipped: %s)\n", out.substr(0, 200).c_str());
        }
    }
    std::filesystem::remove_all(dir);
}

// A disk without room (here a limit to the size of files): what does not fit is lost and said so, the recorder keeps
// nothing of it, and it goes on once there is room, in a file that is whole
TEST_CASE(a_full_disk_costs_messages_not_memory) {
    const std::string dir = "/tmp/fw_tap_full_" + std::to_string(getpid()), path = dir + "/r.mcap";
    std::filesystem::remove_all(dir);
    std::vector<std::uint8_t> data(1 << 20);  // a chunk of its own, and noise: compressed it is as large
    std::mt19937 bits(7);
    for (auto& b : data) b = static_cast<std::uint8_t>(bits());
    fw::TapEndpoint ep;
    ep.block = "cam";
    ep.port = "out";
    ep.topic = "/fw/tap/b/cam/out";
    ep.type = ep.schema = "std_msgs/msg/String";
    std::vector<std::uint32_t> kept;
    std::string why;
    {
        fw::ros::TapRecorder rec(path, "b", [](const std::string& w) { std::printf("  %s\n", w.c_str()); });
        const auto write = [&](int from, int to) {
            for (int i = from; i < to; ++i) {
                try {
                    rec.write(0, ep, i, i, data.data(), data.size());
                    kept.push_back(static_cast<std::uint32_t>(i));
                } catch (const std::exception& e) { why = e.what(); }
            }
        };
        std::signal(SIGXFSZ, SIG_IGN);
        rlimit was{};
        CHECK(getrlimit(RLIMIT_FSIZE, &was) == 0);
        rlimit low = was;
        low.rlim_cur = 5 << 20;
        CHECK(setrlimit(RLIMIT_FSIZE, &low) == 0);
        write(0, 4);
        const auto heap = [] {
            const auto m = mallinfo2();
            return m.uordblks + m.hblkhd;
        };
        const std::size_t before = heap();
        write(4, 100);
        CHECK(kept.size() == 4);
        CHECK(contains(why, "cannot write " + path + ".partial: File too large"));
        const std::size_t after = heap();
        if (after > before + (8 << 20)) std::printf("  %zu MB more\n", (after - before) >> 20);
        CHECK(after <= before + (8 << 20));
        CHECK(setrlimit(RLIMIT_FSIZE, &was) == 0);
        write(100, 104);
        CHECK(kept.size() == 8);
        rec.close();
    }
    mcap::McapReader reader;
    CHECK(reader.open(path).ok());
    CHECK(reader.readSummary(mcap::ReadSummaryMethod::NoFallbackScan).ok());
    std::vector<std::uint32_t> read;
    for (const auto& view : reader.readMessages()) {
        CHECK(view.message.dataSize == data.size() && std::memcmp(view.message.data, data.data(), data.size()) == 0);
        read.push_back(static_cast<std::uint32_t>(view.message.logTime));
    }
    CHECK(read == kept);
    reader.close();
    std::filesystem::remove_all(dir);
}

// A resource tap: sampled states recorded through the view, marked fw_resource, stamped with the write
TEST_CASE(resource_tap_records_sampled_states) {
    const std::string dir = "/tmp/fw_rtap_test_" + std::to_string(getpid());
    std::filesystem::remove_all(dir);
    fw::GraphSpec g;
    g.root = dir;
    g.box("tb").tap_record = true;
    g.box("tb").resources["pt"].type = "test/Pose2";
    g.add("m", "move_to", "tb").connect("pt", "m.p");
    g.tap_resource("pt", 20ms, true, false);
    auto box = std::make_shared<fw::ros::BoxNode>(g, "tb", rclcpp::NodeOptions());
    rclcpp::executors::MultiThreadedExecutor exec(rclcpp::ExecutorOptions(), 2);
    exec.add_node(box->get_node_base_interface());
    std::thread spin([&] { exec.spin(); });
    CHECK(box->configure().id() == lifecycle_msgs::msg::State::PRIMARY_STATE_INACTIVE);
    CHECK(box->activate().id() == lifecycle_msgs::msg::State::PRIMARY_STATE_ACTIVE);
    PoseStamped in;
    for (int k = 1; k <= 3; ++k) {
        in.pose.position.x = k;
        box->box().push("m.in", fw::make_msg(in, fw::Time{7'000'000'000 + k}));
        CHECK(wait_until([&] {
            for (const auto& t : box->box().stats().taps)
                if (t.block == "pt" && t.sampled == static_cast<std::uint64_t>(k)) return true;
            return false;
        }));
    }
    const std::string file = box->tap_file();
    box->shutdown();
    exec.cancel();
    spin.join();

    mcap::McapReader reader;
    CHECK(reader.open(file).ok());
    CHECK(reader.readSummary(mcap::ReadSummaryMethod::NoFallbackScan).ok());
    CHECK(reader.channels().size() == 1);
    for (const auto& [id, ch] : reader.channels()) {
        CHECK(ch->topic == "/fw/tap/tb/pt" && ch->metadata.at("fw_resource") == "1" &&
              ch->metadata.at("fw_view") == "1" && ch->metadata.at("fw_type") == "test/Pose2" &&
              ch->metadata.at("fw_block") == "pt");
        CHECK(reader.schema(ch->schemaId)->name == "geometry_msgs/msg/Point");
    }
    int n = 0;
    for (const auto& view : reader.readMessages()) {
        ++n;
        const auto& m = view.message;
        CHECK(decode<Point>(m.data, m.dataSize).x == static_cast<double>(n));   // each sample once: unchanged skipped
        CHECK(m.publishTime == static_cast<std::uint64_t>(7'000'000'000 + n));  // the stamp of the write
    }
    CHECK(n == 3);
    reader.close();
    std::filesystem::remove_all(dir);
}

int main(int argc, char** argv) {
    rclcpp::init(argc, argv);
    const int r = fwtest::run_all();
    rclcpp::shutdown();
    return r;
}
