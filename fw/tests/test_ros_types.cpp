// .msg type IDs and port type information (§4.5); built only with ROS 2.

#include <sensor_msgs/msg/image.hpp>
#include <std_msgs/msg/empty.hpp>
#include <std_msgs/msg/int32.hpp>
#include <std_srvs/srv/set_bool.hpp>
#include <tf2_msgs/msg/tf_message.hpp>

#ifdef FW_TEST_IMAGE
#include <opencv2/core.hpp>

#include "fw/ros/image.hpp"
#endif

#include "fw/ros/empty.hpp"

#include "check.hpp"
#include "fw/fw.hpp"

struct Atlas {
    int tiles = 0;
};
FW_REGISTER_TYPE(Atlas, "test/Atlas")

namespace {

void to_count(const sensor_msgs::msg::Image& img, std_msgs::msg::Int32& n, Atlas& a) {
    n.data = static_cast<int>(img.width);
    a.tiles = 1;
}

void on_event(const fw::Empty&) {}

struct Toggler {
    void on_go(fw::Context& ctx, const std_msgs::msg::Int32& x) {
        std_srvs::srv::SetBool::Request r;
        r.data = x.data != 0;
        ctx.call("set", r);
    }
    void on_reply(const fw::Reply<std_srvs::srv::SetBool>&) {}
};

const fw::OutputPortDesc* output(const fw::BlockDescriptor& d, const std::string& name) {
    for (const auto& o : d.outputs)
        if (o.name == name) return &o;
    return nullptr;
}

}  // namespace

FW_REGISTER_ALGORITHM(to_count, INPUTS(("img", sensor_msgs::msg::Image, trigger)),
                      OUTPUTS(("n", std_msgs::msg::Int32), ("atlas", Atlas)));
FW_REGISTER_ALGORITHM(on_event, INPUTS(("event", fw::Empty, trigger)));
FW_REGISTER_ALGORITHM_CLASS(Toggler,
    ON(("go", std_msgs::msg::Int32, trigger), &Toggler::on_go, USES("set")),
    CALLS(("set", std_srvs::srv::SetBool), &Toggler::on_reply));

TEST_CASE(msg_ids_are_full_ros_names) {
    CHECK(fw::type_id<sensor_msgs::msg::Image>() == "sensor_msgs/msg/Image");
    CHECK(fw::type_id<std_srvs::srv::SetBool::Request>() == "std_srvs/srv/SetBool_Request");
    CHECK(fw::type_id<std_srvs::srv::SetBool::Response>() == "std_srvs/srv/SetBool_Response");
}

TEST_CASE(type_info_wire_and_stamped) {
    const auto img = fw::type_info<sensor_msgs::msg::Image>();
    CHECK(img.wire == "sensor_msgs/msg/Image" && img.stamped);
    const auto n = fw::type_info<std_msgs::msg::Int32>();
    CHECK(n.wire == "std_msgs/msg/Int32" && !n.stamped);
    const auto event = fw::type_info<fw::Empty>();
    CHECK(event.id == "fw/Empty" && event.wire == "std_msgs/msg/Empty" && !event.stamped);
    const auto tf = fw::type_info<tf2_msgs::msg::TFMessage>();  // Headers only inside transforms[]: not stamped
    CHECK(tf.wire == "tf2_msgs/msg/TFMessage" && !tf.stamped);
    const auto atlas = fw::type_info<Atlas>();  // no .msg form: in-process
    CHECK(atlas.id == "test/Atlas" && atlas.wire.empty() && !atlas.stamped);
    const auto i = fw::type_info<int>();
    CHECK(i.id == "fw/int32" && i.wire.empty());
}

TEST_CASE(empty_adapter_and_ros_block) {
    using A = rclcpp::TypeAdapter<fw::Empty, std_msgs::msg::Empty>;
    fw::Empty event;
    std_msgs::msg::Empty msg;
    A::convert_to_ros_message(event, msg);
    fw::Empty decoded;
    A::convert_to_custom(msg, decoded);

    const auto* d = fw::Registry::instance().find("on_event");
    CHECK(d && d->inputs[0].type == "fw/Empty" && d->inputs[0].wire == "std_msgs/msg/Empty");
}

TEST_CASE(descriptors_carry_type_info) {
    const auto* d = fw::Registry::instance().find("to_count");
    CHECK(d != nullptr);
    if (!d) return;
    CHECK(d->inputs[0].type == "sensor_msgs/msg/Image" && d->inputs[0].wire == "sensor_msgs/msg/Image" &&
          d->inputs[0].stamped);
    const auto* n = output(*d, "n");
    CHECK(n && n->wire == "std_msgs/msg/Int32" && !n->stamped);
    const auto* a = output(*d, "atlas");
    CHECK(a && a->type == "test/Atlas" && a->wire.empty());
    const auto* t = fw::Registry::instance().find("Toggler");
    CHECK(t && t->calls.size() == 1 && t->calls[0].request == "std_srvs/srv/SetBool_Request");
}

#ifdef FW_TEST_IMAGE
TEST_CASE(image_type_info) {
    const auto t = fw::type_info<fw::Image>();
    CHECK(t.id == "fw/Image" && t.wire == "sensor_msgs/msg/Image" && t.stamped);
}

TEST_CASE(image_round_trip) {
    using A = rclcpp::TypeAdapter<fw::Image, sensor_msgs::msg::Image>;
    fw::Image a{cv::Mat(2, 3, CV_8UC3), "bgr8", "cam0"};
    for (int r = 0; r < 2; ++r)
        for (int c = 0; c < 3; ++c) a.mat.at<cv::Vec3b>(r, c) = cv::Vec3b(r, c, r + c);
    sensor_msgs::msg::Image m;
    A::convert_to_ros_message(a, m);
    CHECK(m.width == 3 && m.height == 2 && m.encoding == "bgr8" && m.header.frame_id == "cam0");
    fw::Image b;
    A::convert_to_custom(m, b);
    CHECK(b.encoding == "bgr8" && b.frame_id == "cam0" && b.mat.type() == CV_8UC3);
    CHECK(cv::norm(a.mat, b.mat, cv::NORM_INF) == 0);

    fw::Image d{cv::Mat(4, 4, CV_16UC1, cv::Scalar(1234)), "mono16", "depth"};
    A::convert_to_ros_message(d, m);
    fw::Image e;
    A::convert_to_custom(m, e);
    CHECK(e.mat.type() == CV_16UC1 && e.mat.at<std::uint16_t>(3, 3) == 1234);
}

TEST_CASE(image_encoding_must_match) {
    using A = rclcpp::TypeAdapter<fw::Image, sensor_msgs::msg::Image>;
    sensor_msgs::msg::Image m;
    bool threw = false;
    try {
        A::convert_to_ros_message(fw::Image{cv::Mat(2, 2, CV_8UC1), "bgr8", ""}, m);  // mono pixels, colour encoding
    } catch (const std::invalid_argument& e) {
        threw = std::string(e.what()).find("encoding 'bgr8' needs pixel type") != std::string::npos;
    }
    CHECK(threw);
    threw = false;
    try {
        A::convert_to_ros_message(fw::Image{cv::Mat(2, 2, CV_8UC1), "", ""}, m);
    } catch (const std::invalid_argument& e) {
        threw = std::string(e.what()).find("the encoding is empty") != std::string::npos;
    }
    CHECK(threw);
}
#endif

int main() { return fwtest::run_all(); }
