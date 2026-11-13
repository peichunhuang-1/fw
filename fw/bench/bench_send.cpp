// Review 2026-11-13 E8: what the second copy of a cross-box message costs. BoxNode::send serializes the content
// (the codec's to_cdr) and then encode_envelope copies that CDR into the envelope. Measured here per payload size:
// the envelope step alone (its allocation and its copy: what writing the CDR straight into the envelope would
// save) and the publish that follows (one subscription in this process). Not a ctest: run in a Release build.
#include <chrono>
#include <cstdio>
#include <cstring>
#include <vector>

#include <rclcpp/rclcpp.hpp>

#include "fw/ros/envelope.hpp"

int main(int argc, char** argv) {
    rclcpp::init(argc, argv);
    auto node = std::make_shared<rclcpp::Node>("bench_send");
    const rclcpp::QoS qos = rclcpp::QoS(10).reliable();
    auto pub = node->create_generic_publisher("/bench_send/x", fw::ros::kEnvelopeType, qos);
    std::size_t got = 0;
    auto sub = node->create_generic_subscription("/bench_send/x", fw::ros::kEnvelopeType, qos,
                                                 [&](std::shared_ptr<rclcpp::SerializedMessage>) { ++got; });
    rclcpp::executors::SingleThreadedExecutor ex;
    ex.add_node(node);
    ex.spin_some(std::chrono::milliseconds(500));

    using Clock = std::chrono::steady_clock;
    const auto ns = [](Clock::duration d) { return std::chrono::duration<double, std::micro>(d).count(); };
    std::printf("send (per message, microseconds; best of 5 rounds)\n");
    for (const std::size_t size : {std::size_t{1} << 10, std::size_t{64} << 10, std::size_t{1} << 20, std::size_t{8} << 20}) {
        std::vector<std::uint8_t> cdr(size);
        for (std::size_t i = 0; i < size; ++i) cdr[i] = static_cast<std::uint8_t>(i * 31);
        const int n = size >= (std::size_t{1} << 20) ? 40 : 400;
        double best_env = 1e18, best_pub = 1e18;
        for (int round = 0; round < 5; ++round) {
            Clock::duration env{}, publish{};
            for (int k = 0; k < n; ++k) {
                const auto t0 = Clock::now();
                rclcpp::SerializedMessage out;
                fw::ros::encode_envelope(out, 1, 2, "sensor_msgs/msg/PointCloud2", cdr.data(), cdr.size());
                const auto t1 = Clock::now();
                pub->publish(out);
                const auto t2 = Clock::now();
                env += t1 - t0;
                publish += t2 - t1;
                ex.spin_some(std::chrono::milliseconds(0));  // the subscription keeps up: the queue never fills
            }
            best_env = std::min(best_env, ns(env) / n);
            best_pub = std::min(best_pub, ns(publish) / n);
        }
        std::printf("  %8zu bytes: envelope %9.1f   publish %9.1f   envelope is %4.1f %% of the two\n", size, best_env, best_pub,
                    100 * best_env / (best_env + best_pub));
    }
    std::printf("  (%zu received)\n", got);
    rclcpp::shutdown();
    return 0;
}
