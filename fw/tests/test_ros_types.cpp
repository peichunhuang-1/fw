// .msg type IDs and port type information (§4.5); built only with ROS 2.

#include <algorithm>
#include <cstdio>
#include <set>
#include <string>

#include <sensor_msgs/msg/image.hpp>
#include <sensor_msgs/msg/imu.hpp>
#include <std_msgs/msg/empty.hpp>
#include <std_msgs/msg/int32.hpp>
#include <std_srvs/srv/set_bool.hpp>
#include <tf2_msgs/msg/tf_message.hpp>

#ifdef FW_TEST_IMAGE
#include <opencv2/core.hpp>

#include "fw/ros/msgs/image.hpp"
#endif

#include "fw/ros/msgs/all.hpp"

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
void on_imu(const fw::Imu&) {}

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

// Every field of the ROS message is in the conversion table
template <class Custom, class Ros>
void fields_match() {
    const auto* intro = get_message_typesupport_handle(rosidl_typesupport_cpp::get_message_type_support_handle<Ros>(),
                                                       rosidl_typesupport_introspection_cpp::typesupport_identifier);
    const auto* members = static_cast<const rosidl_typesupport_introspection_cpp::MessageMembers*>(intro->data);
    std::set<std::string> ros;
    for (std::uint32_t i = 0; i < members->member_count_; ++i) ros.insert(members->members_[i].name_);
    const auto names = fw::detail::RosConversion<Custom, Ros>::fields();
    const std::set<std::string> table(names.begin(), names.end());
    if (table != ros) std::fprintf(stderr, "conversion table of %s differs from its ROS message\n", members->message_name_);
    CHECK(table == ros);
}

template <class Custom, class Ros>
Custom through_ros(const Custom& source, Ros& wire) {
    rclcpp::TypeAdapter<Custom, Ros>::convert_to_ros_message(source, wire);
    Custom decoded;
    rclcpp::TypeAdapter<Custom, Ros>::convert_to_custom(wire, decoded);
    return decoded;
}

}  // namespace

FW_REGISTER_ALGORITHM(to_count, INPUTS(("img", sensor_msgs::msg::Image, trigger)),
                      OUTPUTS(("n", std_msgs::msg::Int32), ("atlas", Atlas)));
FW_REGISTER_ALGORITHM(on_event, INPUTS(("event", fw::Empty, trigger)));
FW_REGISTER_ALGORITHM(on_imu, INPUTS(("imu", fw::Imu, trigger)));
FW_REGISTER_ALGORITHM_CLASS(Toggler,
    ON(("go", std_msgs::msg::Int32, trigger), &Toggler::on_go, USES("set")),
    CALLS(("set", std_srvs::srv::SetBool), &Toggler::on_reply));

TEST_CASE(msg_ids_are_full_ros_names) {
    CHECK(fw::type_id<sensor_msgs::msg::Image>() == "sensor_msgs/msg/Image");
    CHECK(fw::type_id<fw::LaserScan>() == "fw/LaserScan");
    CHECK(fw::type_info<fw::LaserScan>().wire == "sensor_msgs/msg/LaserScan");
    CHECK(fw::type_id<fw::Twist>() == "fw/Twist");
    CHECK(fw::type_info<fw::String>().wire == "std_msgs/msg/String");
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
    const auto imu = fw::type_info<fw::Imu>();
    CHECK(imu.id == "fw/Imu" && imu.wire == "sensor_msgs/msg/Imu" && imu.stamped);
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

TEST_CASE(conversion_tables_cover_every_ros_field) {
#define F(pkg, Name) fields_match<fw::Name, pkg::msg::Name>()
    F(std_msgs, Header);
    F(std_msgs, Bool);
    F(std_msgs, Byte);
    F(std_msgs, Char);
    F(std_msgs, Int8);
    F(std_msgs, Int16);
    F(std_msgs, Int32);
    F(std_msgs, Int64);
    F(std_msgs, UInt8);
    F(std_msgs, UInt16);
    F(std_msgs, UInt32);
    F(std_msgs, UInt64);
    F(std_msgs, Float32);
    F(std_msgs, Float64);
    F(std_msgs, String);
    F(std_msgs, ColorRGBA);
    F(std_msgs, MultiArrayDimension);
    F(std_msgs, MultiArrayLayout);
    F(std_msgs, ByteMultiArray);
    F(std_msgs, Int8MultiArray);
    F(std_msgs, Int16MultiArray);
    F(std_msgs, Int32MultiArray);
    F(std_msgs, Int64MultiArray);
    F(std_msgs, UInt8MultiArray);
    F(std_msgs, UInt16MultiArray);
    F(std_msgs, UInt32MultiArray);
    F(std_msgs, UInt64MultiArray);
    F(std_msgs, Float32MultiArray);
    F(std_msgs, Float64MultiArray);
    F(geometry_msgs, Vector3);
    F(geometry_msgs, Vector3Stamped);
    F(geometry_msgs, Point);
    F(geometry_msgs, Point32);
    F(geometry_msgs, PointStamped);
    F(geometry_msgs, Quaternion);
    F(geometry_msgs, QuaternionStamped);
    F(geometry_msgs, Polygon);
    F(geometry_msgs, PolygonStamped);
    F(geometry_msgs, Pose);
    F(geometry_msgs, Pose2D);
    F(geometry_msgs, PoseArray);
    F(geometry_msgs, PoseStamped);
    F(geometry_msgs, PoseWithCovariance);
    F(geometry_msgs, PoseWithCovarianceStamped);
    F(geometry_msgs, Transform);
    F(geometry_msgs, TransformStamped);
    F(geometry_msgs, Twist);
    F(geometry_msgs, TwistStamped);
    F(geometry_msgs, TwistWithCovariance);
    F(geometry_msgs, TwistWithCovarianceStamped);
    F(geometry_msgs, Accel);
    F(geometry_msgs, AccelStamped);
    F(geometry_msgs, AccelWithCovariance);
    F(geometry_msgs, AccelWithCovarianceStamped);
    F(geometry_msgs, Wrench);
    F(geometry_msgs, WrenchStamped);
    F(geometry_msgs, Inertia);
    F(geometry_msgs, InertiaStamped);
    F(sensor_msgs, BatteryState);
    F(sensor_msgs, RegionOfInterest);
    F(sensor_msgs, CameraInfo);
    F(sensor_msgs, ChannelFloat32);
    F(sensor_msgs, CompressedImage);
    F(sensor_msgs, FluidPressure);
    F(sensor_msgs, Illuminance);
    F(sensor_msgs, RelativeHumidity);
    F(sensor_msgs, Temperature);
    F(sensor_msgs, Imu);
    F(sensor_msgs, JointState);
    F(sensor_msgs, Joy);
    F(sensor_msgs, JoyFeedback);
    F(sensor_msgs, JoyFeedbackArray);
    F(sensor_msgs, LaserEcho);
    F(sensor_msgs, LaserScan);
    F(sensor_msgs, MagneticField);
    F(sensor_msgs, MultiDOFJointState);
    F(sensor_msgs, MultiEchoLaserScan);
    F(sensor_msgs, NavSatStatus);
    F(sensor_msgs, NavSatFix);
    F(sensor_msgs, PointCloud);
    F(sensor_msgs, PointField);
    F(sensor_msgs, PointCloud2);
    F(sensor_msgs, Range);
    F(sensor_msgs, TimeReference);
    F(nav_msgs, GridCells);
    F(nav_msgs, MapMetaData);
    F(nav_msgs, OccupancyGrid);
    F(nav_msgs, Odometry);
    F(nav_msgs, Path);
#undef F
}

TEST_CASE(stamped_messages_keep_the_time_in_the_envelope) {
    fw::Imu imu;
    imu.frame_id = "imu_link";
    imu.orientation_covariance[0] = 0.01;
    imu.angular_velocity.z = 0.5;
    imu.linear_acceleration_covariance[8] = 0.03;
    sensor_msgs::msg::Imu ros_imu;
    const auto decoded = through_ros(imu, ros_imu);
    CHECK(ros_imu.header.frame_id == "imu_link" && ros_imu.orientation.w == 1.0 && ros_imu.angular_velocity.z == 0.5);
    CHECK(decoded.frame_id == "imu_link" && decoded.orientation_covariance == imu.orientation_covariance);
    CHECK(decoded.linear_acceleration_covariance == imu.linear_acceleration_covariance);

    const auto info = fw::type_info<fw::Imu>();
    CHECK(info.id == "fw/Imu" && info.wire == "sensor_msgs/msg/Imu" && info.stamped);
    const auto* d = fw::Registry::instance().find("on_imu");
    CHECK(d && d->inputs[0].type == "fw/Imu" && d->inputs[0].wire == "sensor_msgs/msg/Imu" && d->inputs[0].stamped);
    const auto header = fw::type_info<fw::Header>();
    CHECK(header.wire == "std_msgs/msg/Header" && !header.stamped);
}

TEST_CASE(covariance_messages_round_trip) {
    fw::PoseWithCovarianceStamped pose;
    pose.frame_id = "map";
    pose.pose.pose.position.x = 1.5;
    pose.pose.covariance[35] = 0.25;
    geometry_msgs::msg::PoseWithCovarianceStamped ros_pose;
    const auto decoded_pose = through_ros(pose, ros_pose);
    CHECK(ros_pose.header.frame_id == "map" && ros_pose.pose.covariance[35] == 0.25);
    CHECK(decoded_pose.pose.pose.position.x == 1.5 && decoded_pose.pose.covariance == pose.pose.covariance);

    fw::Odometry odom;
    odom.frame_id = "odom";
    odom.child_frame_id = "base";
    odom.twist.twist.linear.x = 2.0;
    odom.twist.covariance[0] = 0.5;
    nav_msgs::msg::Odometry ros_odom;
    const auto decoded_odom = through_ros(odom, ros_odom);
    CHECK(ros_odom.child_frame_id == "base" && ros_odom.twist.covariance[0] == 0.5);
    CHECK(decoded_odom.twist.twist.linear.x == 2.0 && decoded_odom.twist.covariance == odom.twist.covariance);
}

TEST_CASE(payload_times_enums_and_arrays_convert) {
    const fw::Header header{fw::Time{1234567890123LL}, "map"};
    std_msgs::msg::Header ros_header;
    const auto decoded_header = through_ros(header, ros_header);
    CHECK(ros_header.stamp.sec == 1234 && ros_header.stamp.nanosec == 567890123);
    CHECK(decoded_header.stamp == header.stamp && decoded_header.frame_id == "map");

    fw::Path path;
    path.frame_id = "map";
    path.poses.push_back({header, {}});
    nav_msgs::msg::Path ros_path;
    const auto decoded_path = through_ros(path, ros_path);
    CHECK(ros_path.poses.at(0).header.stamp.sec == 1234 && decoded_path.poses.at(0).header.stamp == header.stamp);

    fw::NavSatFix fix;
    fix.status.status = fw::NavSatStatus::Fix::no_fix;
    fix.status.service = fw::NavSatStatus::gps | fw::NavSatStatus::galileo;
    fix.position_covariance[4] = 0.25;
    fix.position_covariance_type = fw::NavSatFix::CovarianceType::diagonal_known;
    sensor_msgs::msg::NavSatFix ros_fix;
    const auto decoded_fix = through_ros(fix, ros_fix);
    CHECK(ros_fix.status.status == sensor_msgs::msg::NavSatStatus::STATUS_NO_FIX);
    CHECK(ros_fix.position_covariance_type == sensor_msgs::msg::NavSatFix::COVARIANCE_TYPE_DIAGONAL_KNOWN);
    CHECK(decoded_fix.status.status == fix.status.status && decoded_fix.status.service == fix.status.service);
    CHECK(decoded_fix.position_covariance == fix.position_covariance);

    fw::PointCloud2 cloud;
    cloud.fields.push_back({"x", 0, fw::PointField::DataType::float32, 1});
    cloud.data = {0, 0, 128, 63};
    sensor_msgs::msg::PointCloud2 ros_cloud;
    const auto decoded_cloud = through_ros(cloud, ros_cloud);
    CHECK(ros_cloud.fields.at(0).datatype == sensor_msgs::msg::PointField::FLOAT32);
    CHECK(decoded_cloud.fields.at(0).name == "x" && decoded_cloud.data == cloud.data);

    fw::Int32MultiArray ints;
    ints.layout.dim.push_back({"rows", 2, 2});
    ints.data = {1, 2};
    std_msgs::msg::Int32MultiArray ros_ints;
    const auto decoded_ints = through_ros(ints, ros_ints);
    CHECK(ros_ints.layout.dim.at(0).label == "rows" && decoded_ints.data == ints.data);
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

    // Non-contiguous ROI mat and padded ROS row stride
    cv::Mat big(6, 6, CV_8UC3, cv::Scalar(1, 2, 3));
    cv::Mat roi = big(cv::Rect(1, 2, 3, 2));
    CHECK(!roi.isContinuous());
    roi.at<cv::Vec3b>(1, 2) = cv::Vec3b(9, 8, 7);
    A::convert_to_ros_message(fw::Image{roi, "rgb8", "roi"}, m);
    CHECK(m.width == 3 && m.height == 2 && m.step == 9);
    sensor_msgs::msg::Image padded = m;
    padded.step = 12;
    padded.data.assign(padded.height * padded.step, 0xFF);
    for (std::uint32_t r = 0; r < m.height; ++r)
        std::copy_n(m.data.data() + r * m.step, m.step, padded.data.data() + r * padded.step);
    fw::Image from_padded;
    A::convert_to_custom(padded, from_padded);
    CHECK(from_padded.mat.type() == CV_8UC3 && cv::norm(roi, from_padded.mat, cv::NORM_INF) == 0);

    // Big-endian 16-bit and abstract encodings (8UC, 32FC2) + empty image
    sensor_msgs::msg::Image be;
    be.height = 1;
    be.width = 2;
    be.encoding = "mono16";
    be.is_bigendian = 1;
    be.step = 4;
    be.data = {0x12, 0x34, 0xAB, 0xCD};
    fw::Image from_be;
    A::convert_to_custom(be, from_be);
    CHECK(from_be.mat.type() == CV_16UC1 && from_be.mat.at<std::uint16_t>(0, 0) == 0x1234 &&
          from_be.mat.at<std::uint16_t>(0, 1) == 0xABCD);

    fw::Image f32{cv::Mat(1, 2, CV_32FC2, cv::Scalar(1.5f, -2.5f)), "32FC2", "f"};
    A::convert_to_ros_message(f32, m);
    fw::Image f32_back;
    A::convert_to_custom(m, f32_back);
    CHECK(f32_back.mat.type() == CV_32FC2 && cv::norm(f32.mat, f32_back.mat, cv::NORM_INF) == 0);

    fw::Image empty_img{cv::Mat(0, 0, CV_8UC1), "8UC", "empty"};
    A::convert_to_ros_message(empty_img, m);
    CHECK(m.width == 0 && m.height == 0 && m.data.empty());
    fw::Image empty_back;
    A::convert_to_custom(m, empty_back);
    CHECK(empty_back.mat.empty() && empty_back.mat.type() == CV_8UC1);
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
    for (const char* bad : {"not_an_encoding", "8UC0", "8UC3x"}) {
        threw = false;
        try {
            A::convert_to_ros_message(fw::Image{cv::Mat(1, 1, CV_8UC1), bad, ""}, m);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        CHECK(threw);
    }
    // Truncated data and undersized step are rejected
    sensor_msgs::msg::Image bad_msg;
    bad_msg.height = 2;
    bad_msg.width = 2;
    bad_msg.encoding = "bgr8";
    bad_msg.step = 3;
    bad_msg.data.resize(6);
    fw::Image out;
    threw = false;
    try {
        A::convert_to_custom(bad_msg, out);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
    bad_msg.step = 6;
    bad_msg.data.resize(11);
    threw = false;
    try {
        A::convert_to_custom(bad_msg, out);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
}
#endif

int main() { return fwtest::run_all(); }
