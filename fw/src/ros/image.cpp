#include "fw/ros/msgs/image.hpp"

#include <stdexcept>

#include <cv_bridge/cv_bridge.h>

namespace fw::detail {
namespace {

int cv_type_of(const std::string& encoding) {
    if (encoding.empty()) throw std::invalid_argument("fw::Image: the encoding is empty");
    try {
        return cv_bridge::getCvType(encoding);
    } catch (const std::exception& e) {
        throw std::invalid_argument("fw::Image: unsupported encoding '" + encoding + "': " + e.what());
    }
}

}  // namespace

void image_to_ros(const Image& src, sensor_msgs::msg::Image& dst) {
    const int expected = cv_type_of(src.encoding);
    if (src.mat.type() != expected)
        throw std::invalid_argument("fw::Image: encoding '" + src.encoding + "' needs pixel type " +
                                    std::to_string(expected) + ", the mat has " + std::to_string(src.mat.type()));
    std_msgs::msg::Header header;
    header.frame_id = src.frame_id;
    cv_bridge::CvImage(header, src.encoding, src.mat).toImageMsg(dst);
}

void image_from_ros(const sensor_msgs::msg::Image& src, Image& dst) {
    cv_type_of(src.encoding);
    try {
        dst.mat = cv_bridge::toCvCopy(src, src.encoding)->image;
    } catch (const std::exception& e) {
        throw std::invalid_argument("fw::Image: cannot convert a sensor_msgs/Image (" + src.encoding + "): " + e.what());
    }
    dst.encoding = src.encoding;
    dst.frame_id = src.header.frame_id;
}

}  // namespace fw::detail
