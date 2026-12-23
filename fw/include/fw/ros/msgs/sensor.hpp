#pragma once

// fw types for sensor_msgs, except fw::Image (msgs/image.hpp, which needs OpenCV). Covariances are row-major 3x3.

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include <sensor_msgs/msg/battery_state.hpp>
#include <sensor_msgs/msg/camera_info.hpp>
#include <sensor_msgs/msg/channel_float32.hpp>
#include <sensor_msgs/msg/compressed_image.hpp>
#include <sensor_msgs/msg/fluid_pressure.hpp>
#include <sensor_msgs/msg/illuminance.hpp>
#include <sensor_msgs/msg/imu.hpp>
#include <sensor_msgs/msg/joint_state.hpp>
#include <sensor_msgs/msg/joy.hpp>
#include <sensor_msgs/msg/joy_feedback.hpp>
#include <sensor_msgs/msg/joy_feedback_array.hpp>
#include <sensor_msgs/msg/laser_echo.hpp>
#include <sensor_msgs/msg/laser_scan.hpp>
#include <sensor_msgs/msg/magnetic_field.hpp>
#include <sensor_msgs/msg/multi_dof_joint_state.hpp>
#include <sensor_msgs/msg/multi_echo_laser_scan.hpp>
#include <sensor_msgs/msg/nav_sat_fix.hpp>
#include <sensor_msgs/msg/nav_sat_status.hpp>
#include <sensor_msgs/msg/point_cloud.hpp>
#include <sensor_msgs/msg/point_cloud2.hpp>
#include <sensor_msgs/msg/point_field.hpp>
#include <sensor_msgs/msg/range.hpp>
#include <sensor_msgs/msg/region_of_interest.hpp>
#include <sensor_msgs/msg/relative_humidity.hpp>
#include <sensor_msgs/msg/temperature.hpp>
#include <sensor_msgs/msg/time_reference.hpp>

#include "fw/ros/msgs/detail.hpp"
#include "fw/ros/msgs/geometry.hpp"

namespace fw {

using Covariance3 = std::array<double, 9>;

struct BatteryState {
    enum class Status : std::uint8_t { unknown = 0, charging = 1, discharging = 2, not_charging = 3, full = 4 };
    enum class Health : std::uint8_t {
        unknown = 0,
        good = 1,
        overheat = 2,
        dead = 3,
        overvoltage = 4,
        unspecified_failure = 5,
        cold = 6,
        watchdog_timer_expired = 7,
        safety_timer_expired = 8
    };
    enum class Technology : std::uint8_t { unknown = 0, nimh = 1, lion = 2, lipo = 3, life = 4, nicd = 5, limn = 6 };
    std::string frame_id;
    float voltage = 0, temperature = 0, current = 0, charge = 0, capacity = 0, design_capacity = 0, percentage = 0;
    Status power_supply_status = Status::unknown;
    Health power_supply_health = Health::unknown;
    Technology power_supply_technology = Technology::unknown;
    bool present = false;
    std::vector<float> cell_voltage, cell_temperature;
    std::string location, serial_number;
};
struct RegionOfInterest {
    std::uint32_t x_offset = 0, y_offset = 0, height = 0, width = 0;
    bool do_rectify = false;
};
struct CameraInfo {
    std::string frame_id;
    std::uint32_t height = 0, width = 0;
    std::string distortion_model;
    std::vector<double> d;
    std::array<double, 9> k{}, r{};
    std::array<double, 12> p{};
    std::uint32_t binning_x = 0, binning_y = 0;
    RegionOfInterest roi;
};
struct ChannelFloat32 {
    std::string name;
    std::vector<float> values;
};
struct CompressedImage {
    std::string frame_id;
    std::string format;
    std::vector<std::uint8_t> data;
};
struct FluidPressure {
    std::string frame_id;
    double fluid_pressure = 0, variance = 0;
};
struct Illuminance {
    std::string frame_id;
    double illuminance = 0, variance = 0;
};
struct RelativeHumidity {
    std::string frame_id;
    double relative_humidity = 0, variance = 0;
};
struct Temperature {
    std::string frame_id;
    double temperature = 0, variance = 0;
};
struct Imu {
    std::string frame_id;
    Quaternion orientation;
    Covariance3 orientation_covariance{};
    Vector3 angular_velocity;
    Covariance3 angular_velocity_covariance{};
    Vector3 linear_acceleration;
    Covariance3 linear_acceleration_covariance{};
};
struct JointState {
    std::string frame_id;
    std::vector<std::string> name;
    std::vector<double> position, velocity, effort;
};
struct Joy {
    std::string frame_id;
    std::vector<float> axes;
    std::vector<std::int32_t> buttons;
};
struct JoyFeedback {
    enum class Type : std::uint8_t { led = 0, rumble = 1, buzzer = 2 };
    Type type = Type::led;
    std::uint8_t id = 0;
    float intensity = 0;
};
struct JoyFeedbackArray {
    std::vector<JoyFeedback> array;
};
struct LaserEcho {
    std::vector<float> echoes;
};
struct LaserScan {
    std::string frame_id;
    float angle_min = 0, angle_max = 0, angle_increment = 0, time_increment = 0, scan_time = 0, range_min = 0,
          range_max = 0;
    std::vector<float> ranges, intensities;
};
struct MagneticField {
    std::string frame_id;
    Vector3 magnetic_field;
    Covariance3 magnetic_field_covariance{};
};
struct MultiDOFJointState {
    std::string frame_id;
    std::vector<std::string> joint_names;
    std::vector<Transform> transforms;
    std::vector<Twist> twist;
    std::vector<Wrench> wrench;
};
struct MultiEchoLaserScan {
    std::string frame_id;
    float angle_min = 0, angle_max = 0, angle_increment = 0, time_increment = 0, scan_time = 0, range_min = 0,
          range_max = 0;
    std::vector<LaserEcho> ranges, intensities;
};
struct NavSatStatus {
    enum class Fix : std::int8_t { no_fix = -1, fix = 0, sbas_fix = 1, gbas_fix = 2 };
    enum Service : std::uint16_t { gps = 1, glonass = 2, compass = 4, galileo = 8 };
    Fix status = Fix::no_fix;
    std::uint16_t service = 0;
};
struct NavSatFix {
    enum class CovarianceType : std::uint8_t { unknown = 0, approximated = 1, diagonal_known = 2, known = 3 };
    std::string frame_id;
    NavSatStatus status;
    double latitude = 0, longitude = 0, altitude = 0;
    Covariance3 position_covariance{};
    CovarianceType position_covariance_type = CovarianceType::unknown;
};
struct PointCloud {
    std::string frame_id;
    std::vector<Point32> points;
    std::vector<ChannelFloat32> channels;
};
struct PointField {
    enum class DataType : std::uint8_t {
        int8 = 1,
        uint8 = 2,
        int16 = 3,
        uint16 = 4,
        int32 = 5,
        uint32 = 6,
        float32 = 7,
        float64 = 8
    };
    std::string name;
    std::uint32_t offset = 0;
    DataType datatype = DataType::int8;
    std::uint32_t count = 0;
};
struct PointCloud2 {
    std::string frame_id;
    std::uint32_t height = 0, width = 0;
    std::vector<PointField> fields;
    bool is_bigendian = false;
    std::uint32_t point_step = 0, row_step = 0;
    std::vector<std::uint8_t> data;
    bool is_dense = false;
};
struct Range {
    enum class RadiationType : std::uint8_t { ultrasound = 0, infrared = 1 };
    std::string frame_id;
    RadiationType radiation_type = RadiationType::ultrasound;
    float field_of_view = 0, min_range = 0, max_range = 0, range = 0;
};
struct TimeReference {
    std::string frame_id;
    Time time_ref;
    std::string source;
};

}  // namespace fw

FW_ROS_STAMPED_MESSAGE(BatteryState, sensor_msgs::msg::BatteryState, voltage, temperature, current, charge, capacity,
                       design_capacity, percentage, power_supply_status, power_supply_health, power_supply_technology,
                       present, cell_voltage, cell_temperature, location, serial_number)
FW_ROS_MESSAGE(RegionOfInterest, sensor_msgs::msg::RegionOfInterest, x_offset, y_offset, height, width, do_rectify)
FW_ROS_STAMPED_MESSAGE(CameraInfo, sensor_msgs::msg::CameraInfo, height, width, distortion_model, d, k, r, p, binning_x,
                       binning_y, roi)
FW_ROS_MESSAGE(ChannelFloat32, sensor_msgs::msg::ChannelFloat32, name, values)
FW_ROS_STAMPED_MESSAGE(CompressedImage, sensor_msgs::msg::CompressedImage, format, data)
FW_ROS_STAMPED_MESSAGE(FluidPressure, sensor_msgs::msg::FluidPressure, fluid_pressure, variance)
FW_ROS_STAMPED_MESSAGE(Illuminance, sensor_msgs::msg::Illuminance, illuminance, variance)
FW_ROS_STAMPED_MESSAGE(RelativeHumidity, sensor_msgs::msg::RelativeHumidity, relative_humidity, variance)
FW_ROS_STAMPED_MESSAGE(Temperature, sensor_msgs::msg::Temperature, temperature, variance)
FW_ROS_STAMPED_MESSAGE(Imu, sensor_msgs::msg::Imu, orientation, orientation_covariance, angular_velocity,
                       angular_velocity_covariance, linear_acceleration, linear_acceleration_covariance)
FW_ROS_STAMPED_MESSAGE(JointState, sensor_msgs::msg::JointState, name, position, velocity, effort)
FW_ROS_STAMPED_MESSAGE(Joy, sensor_msgs::msg::Joy, axes, buttons)
FW_ROS_MESSAGE(JoyFeedback, sensor_msgs::msg::JoyFeedback, type, id, intensity)
FW_ROS_MESSAGE(JoyFeedbackArray, sensor_msgs::msg::JoyFeedbackArray, array)
FW_ROS_MESSAGE(LaserEcho, sensor_msgs::msg::LaserEcho, echoes)
FW_ROS_STAMPED_MESSAGE(LaserScan, sensor_msgs::msg::LaserScan, angle_min, angle_max, angle_increment, time_increment,
                       scan_time, range_min, range_max, ranges, intensities)
FW_ROS_STAMPED_MESSAGE(MagneticField, sensor_msgs::msg::MagneticField, magnetic_field, magnetic_field_covariance)
FW_ROS_STAMPED_MESSAGE(MultiDOFJointState, sensor_msgs::msg::MultiDOFJointState, joint_names, transforms, twist, wrench)
FW_ROS_STAMPED_MESSAGE(MultiEchoLaserScan, sensor_msgs::msg::MultiEchoLaserScan, angle_min, angle_max, angle_increment,
                       time_increment, scan_time, range_min, range_max, ranges, intensities)
FW_ROS_MESSAGE(NavSatStatus, sensor_msgs::msg::NavSatStatus, status, service)
FW_ROS_STAMPED_MESSAGE(NavSatFix, sensor_msgs::msg::NavSatFix, status, latitude, longitude, altitude,
                       position_covariance, position_covariance_type)
FW_ROS_STAMPED_MESSAGE(PointCloud, sensor_msgs::msg::PointCloud, points, channels)
FW_ROS_MESSAGE(PointField, sensor_msgs::msg::PointField, name, offset, datatype, count)
FW_ROS_STAMPED_MESSAGE(PointCloud2, sensor_msgs::msg::PointCloud2, height, width, fields, is_bigendian, point_step,
                       row_step, data, is_dense)
FW_ROS_STAMPED_MESSAGE(Range, sensor_msgs::msg::Range, radiation_type, field_of_view, min_range, max_range, range)
FW_ROS_STAMPED_MESSAGE(TimeReference, sensor_msgs::msg::TimeReference, time_ref, source)
