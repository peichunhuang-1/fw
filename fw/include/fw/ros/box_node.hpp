#pragma once

// A process box as a ROS 2 LifecycleNode (§4.10 A, §5): the standard lifecycle services drive the box,
// and the box's clock is the node's ROS clock (use_sim_time supported).
//
// Cross-box connections (§4.3) become ROS 2 topics /fw/<source box>/<block>/<port> of type
// fw_msgs/msg/Envelope: one publisher per output that feeds other boxes, one subscription per (source
// output, this box; latest inputs get their own transient_local one while active). ROS boundary blocks (§4.7 §4.12) get a subscription per ROS input port and a publisher per
// ROS output port, of the port's .msg type; tf_out ports share /tf and /tf_static. ROS service blocks get a
// service server (ros_service_in) or client (ros_service_out). All are created at configure and released at
// cleanup.
//
// M1 builds the graph in code; from M3 fw_container builds it from the graph file.

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <rclcpp/generic_publisher.hpp>
#include <rclcpp/generic_subscription.hpp>
#include <rclcpp_lifecycle/lifecycle_node.hpp>
#include <tf2_msgs/msg/tf_message.hpp>

#include "fw/container.hpp"
#include "fw/ros/tap_recorder.hpp"

namespace fw::ros {

class BoxNode : public rclcpp_lifecycle::LifecycleNode {
public:
    using CallbackReturn = rclcpp_lifecycle::node_interfaces::LifecycleNodeInterface::CallbackReturn;

    // box: the box of the graph this node runs (the node is named after it); empty: the graph's only box
    explicit BoxNode(GraphSpec graph, std::string box = {}, const rclcpp::NodeOptions& options = rclcpp::NodeOptions());

    CallbackReturn on_configure(const rclcpp_lifecycle::State&) override;
    CallbackReturn on_activate(const rclcpp_lifecycle::State&) override;
    CallbackReturn on_deactivate(const rclcpp_lifecycle::State&) override;
    CallbackReturn on_cleanup(const rclcpp_lifecycle::State&) override;
    CallbackReturn on_shutdown(const rclcpp_lifecycle::State&) override;
    CallbackReturn on_error(const rclcpp_lifecycle::State&) override;

    Container& box() { return box_; }
    // The current tap recording (§4.10); empty before the first recorded message
    std::string tap_file() const;

private:
    struct Out {
        RemoteEndpoint ep;
        std::shared_ptr<rclcpp::GenericPublisher> pub;
        std::mutex mu;  // seq and publish together, so the sequence follows the publish order
        std::uint64_t seq = 0;
    };
    struct In {
        RemoteEndpoint ep;
        std::size_t index = 0;
        std::shared_ptr<rclcpp::GenericSubscription> sub;
        std::uint64_t last_seq = 0;  // callbacks of one subscription do not overlap (default callback group)
        bool type_logged = false;
    };

    struct RosOut {
        RosEndpoint ep;
        std::shared_ptr<rclcpp::GenericPublisher> pub;
    };
    struct RosIn {
        RosEndpoint ep;
        std::size_t index = 0;
        std::shared_ptr<rclcpp::GenericSubscription> sub;
    };

    struct SrvIn {
        RosServiceEndpoint ep;
        std::shared_ptr<void> server;
    };
    struct SrvOut {
        RosServiceEndpoint ep;
        std::shared_ptr<void> client;
    };

    CallbackReturn result(Result r, const char* transition);
    std::function<void()> forward(std::size_t i, const AnyMsg& request, RosCallDone done);
    void open_remote();
    void close_remote();
    std::size_t send(std::size_t i, const AnyMsg& msg);
    void subscribe(const std::shared_ptr<In>& in);
    void receive(In& in, const rclcpp::SerializedMessage& m);
    void send_ros(std::size_t i, const AnyMsg& msg);
    void receive_ros(RosIn& in, const rclcpp::SerializedMessage& m);

    std::vector<std::unique_ptr<Out>> outs_;
    std::vector<std::shared_ptr<In>> ins_;
    std::vector<std::unique_ptr<RosOut>> ros_outs_;
    std::vector<std::shared_ptr<RosIn>> ros_ins_;
    // tf_out ports (§4.12): one /tf and one /tf_static publisher per box; /tf_static resends the full set
    void send_tf(const RosOut& o, const AnyMsg& msg);
    rclcpp::Publisher<tf2_msgs::msg::TFMessage>::SharedPtr tf_pub_, tf_static_pub_;
    std::mutex tf_static_mu_;
    std::map<std::string, geometry_msgs::msg::TransformStamped> tf_static_;  // by child frame
    std::vector<SrvIn> srv_ins_;
    std::vector<SrvOut> srv_outs_;
    // Taps (§4.10), used on the box's tap thread only (and closed after it stopped)
    void tap(std::size_t i, const TapEndpoint& ep, const AnyMsg& msg, const std::uint8_t* data, std::size_t size);
    std::unique_ptr<TapRecorder> recorder_;
    std::map<std::size_t, std::shared_ptr<rclcpp::GenericPublisher>> tap_pubs_;
    mutable std::mutex tap_file_mu_;
    std::string tap_file_;
    Container box_;  // last: destroyed first, so no worker sends to a released publisher
};

}  // namespace fw::ros
