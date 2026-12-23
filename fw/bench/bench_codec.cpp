// What a message costs on its way to and from the bytes ROS 2 sends (CDR), per type: fw's codec, and next to it the
// RMW's own serialization of the same message.
//
//   bytes                                 of the serialized message
//   to_1000_ns, from_1000_ns              fw's codec, for a thousand messages (of one, a few ns, nothing could be said)
//   to_allocs, from_allocs                heap allocations (operator new) per message
//   rmw_to_1000_ns, rmw_from_1000_ns      rclcpp::Serialization, into a buffer and a message that are used again
//   rmw_to_allocs, rmw_from_allocs
//   copy_1000_ns                          only to copy as many bytes, 8 KB at a time (one large memcpy can take longer)
//
//   bench_codec [--profile quick|standard] [--seconds S] [--cases name,...]
//
// quick: 0.1 s per number (about 10 s); standard: 1 s. Each number is the best of 5 rounds.

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <geometry_msgs/msg/twist.hpp>
#include <nav_msgs/msg/odometry.hpp>
#include <nav_msgs/msg/path.hpp>
#include <rclcpp/serialization.hpp>
#include <rclcpp/serialized_message.hpp>
#include <sensor_msgs/msg/image.hpp>
#include <sensor_msgs/msg/imu.hpp>
#include <sensor_msgs/msg/joint_state.hpp>
#include <std_msgs/msg/int64.hpp>

#include "bench_common.hpp"
#include "count_allocations.hpp"
#include "fw/fw.hpp"

namespace fb = fw::bench;

namespace {

struct Cost {
    double ns_1000 = 0;
    double allocs = 0;
};

template <class F>
Cost cost(double seconds, F&& once) {
    const auto time_of = [&](std::int64_t n) {
        const std::int64_t t0 = fb::mono_ns();
        for (std::int64_t i = 0; i < n; ++i) once();
        return double(fb::mono_ns() - t0);
    };
    constexpr int kRounds = 5;
    std::int64_t n = 1;
    double best = time_of(n);
    while (best < seconds * 1e9 / kRounds / 2) best = time_of(n *= 2);
    const std::uint64_t before = fb::allocations();
    for (int r = 0; r < kRounds; ++r) best = std::min(best, time_of(n));
    return {best / double(n) * 1000, double(fb::allocations() - before) / double(n * kRounds)};
}

std::string line(const char* what, const Cost& c) {
    char s[96];
    std::snprintf(s, sizeof s, "  %s %10.1f ns %5.1f allocations", what, c.ns_1000 / 1000, c.allocs);
    return s;
}

template <class M>
std::string run_case(const M& m, double seconds) {
    const fw::WireCodec& codec = fw::detail::Codec<M>::value;
    const std::vector<std::uint8_t> cdr = fw::to_cdr(codec, &m);
    std::vector<std::uint8_t> room(cdr.size());
    const auto place = [](void* to, std::size_t) { return static_cast<std::uint8_t*>(to); };
    const Cost to = cost(seconds, [&] { codec.to_cdr(&m, nullptr, place, room.data()); });
    if (room != cdr) return {};
    const Cost from = cost(seconds, [&] { codec.from_cdr(cdr.data(), cdr.size(), nullptr); });

    const rclcpp::Serialization<M> rmw;
    rclcpp::SerializedMessage bytes(cdr.size());
    M read;
    const Cost rmw_to = cost(seconds, [&] { rmw.serialize_message(&m, &bytes); });
    const Cost rmw_from = cost(seconds, [&] { rmw.deserialize_message(&bytes, &read); });
    if (read != m) return {};
    const Cost copy = cost(seconds, [&] {
        constexpr std::size_t kPiece = 8128;
        for (std::size_t at = 0; at < cdr.size(); at += kPiece)
            std::memcpy(room.data() + at, cdr.data() + at, std::min(kPiece, cdr.size() - at));
        __asm__ volatile("" : : "r"(room.data()) : "memory");  // the copy is used: it stays
    });
    std::printf("%9zu bytes\n%s\n%s\n%s\n%s\n", cdr.size(), line("fw  to  ", to).c_str(),
                line("fw  from", from).c_str(), line("rmw to  ", rmw_to).c_str(), line("rmw from", rmw_from).c_str());
    return fb::Json::Object()
        .add("bytes", cdr.size())
        .add("to_1000_ns", to.ns_1000)
        .add("to_allocs", to.allocs)
        .add("from_1000_ns", from.ns_1000)
        .add("from_allocs", from.allocs)
        .add("rmw_to_1000_ns", rmw_to.ns_1000)
        .add("rmw_to_allocs", rmw_to.allocs)
        .add("rmw_from_1000_ns", rmw_from.ns_1000)
        .add("rmw_from_allocs", rmw_from.allocs)
        .add("copy_1000_ns", copy.ns_1000)
        .str();
}

sensor_msgs::msg::Imu imu() {
    sensor_msgs::msg::Imu m;
    m.header.frame_id = "imu_link";
    return m;
}
sensor_msgs::msg::JointState joints(int n) {
    sensor_msgs::msg::JointState m;
    for (int i = 0; i < n; ++i) {
        m.name.push_back("joint_" + std::to_string(i));
        m.position.push_back(i);
        m.velocity.push_back(i);
        m.effort.push_back(i);
    }
    return m;
}
nav_msgs::msg::Odometry odometry() {
    nav_msgs::msg::Odometry m;
    m.header.frame_id = "odom";
    m.child_frame_id = "base_link";
    return m;
}
nav_msgs::msg::Path path(int poses) {  // a list of messages, each with a string
    nav_msgs::msg::Path m;
    m.poses.resize(std::size_t(poses));
    for (auto& p : m.poses) p.header.frame_id = "map";
    return m;
}
sensor_msgs::msg::Image image(std::size_t bytes) {
    sensor_msgs::msg::Image m;
    m.encoding = "rgb8";
    m.data.assign(bytes, 7);
    return m;
}

}  // namespace

int main(int argc, char** argv) {
    double seconds = 0.1;
    std::string only;
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::string a = argv[i];
        const char* v = argv[i + 1];
        if (a == "--profile") seconds = !std::strcmp(v, "standard") ? 1 : 0.1;
        else if (a == "--seconds") seconds = std::atof(v);
        else if (a == "--cases") only = "," + std::string(v) + ",";
        else {
            std::fprintf(stderr, "bench_codec: unknown option %s\n", a.c_str());
            return 2;
        }
    }
    fb::name_thread("bench:main");
    fb::Report rep("bench_codec");
    if (!fb::release_build()) rep.note("not a Release build: numbers are not comparable");
    int failed = 0;
    const auto run = [&](const std::string& name, const auto& message) {
        if (!only.empty() && only.find("," + name + ",") == std::string::npos) return;
        std::printf("%-12s", name.c_str());
        std::fflush(stdout);
        const std::string m = run_case(message, seconds);
        if (m.empty()) {
            ++failed;
            std::printf(" FAILED: the message did not come back as it was\n");
            rep.skip_case(name, "failed: the message did not come back as it was", "codec");
        } else {
            rep.add_case(name, m, "codec");
        }
    };
    run("Int64", std_msgs::msg::Int64());
    run("Twist", geometry_msgs::msg::Twist());
    run("Imu", imu());
    run("JointState", joints(12));
    run("Odometry", odometry());
    run("Path_100", path(100));
    run("Image_64kb", image(64 << 10));
    run("Image_1mb", image(1 << 20));
    run("Image_6mb", image(1920 * 1080 * 3));
    rep.emit();
    return failed ? 1 : 0;
}
