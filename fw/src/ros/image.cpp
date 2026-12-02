#include "fw/ros/msgs/image.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>

#include <sensor_msgs/image_encodings.hpp>

namespace fw::detail {
namespace {

namespace enc = sensor_msgs::image_encodings;

bool is_big_endian() noexcept {
    const std::uint16_t one = 1;
    return *reinterpret_cast<const std::uint8_t*>(&one) == 0;
}

int parse_abstract_cv_type(const std::string& encoding) {
    struct Prefix {
        const char* text;
        std::size_t len;
        int depth;
    };
    static constexpr Prefix kPrefixes[] = {
        {"8UC", 3, CV_8U},   {"8SC", 3, CV_8S},   {"16UC", 4, CV_16U}, {"16SC", 4, CV_16S},
        {"32SC", 4, CV_32S}, {"32FC", 4, CV_32F}, {"64FC", 4, CV_64F},
    };
    for (const auto& p : kPrefixes) {
        if (encoding.size() < p.len || encoding.compare(0, p.len, p.text) != 0) continue;
        if (encoding.size() == p.len) return CV_MAKETYPE(p.depth, 1);
        int channels = 0;
        for (std::size_t i = p.len; i < encoding.size(); ++i) {
            const char ch = encoding[i];
            if (ch < '0' || ch > '9') return -1;
            if (i == p.len && ch == '0') return -1;
            channels = channels * 10 + (ch - '0');
            if (channels > CV_CN_MAX) return -1;
        }
        return channels >= 1 ? CV_MAKETYPE(p.depth, channels) : -1;
    }
    return -1;
}

int cv_type_of(const std::string& encoding) {
    if (encoding.empty()) throw std::invalid_argument("fw::Image: the encoding is empty");
    if (encoding == enc::MONO8 || encoding == enc::BAYER_RGGB8 || encoding == enc::BAYER_BGGR8 ||
        encoding == enc::BAYER_GBRG8 || encoding == enc::BAYER_GRBG8)
        return CV_8UC1;
    if (encoding == enc::BGR8 || encoding == enc::RGB8) return CV_8UC3;
    if (encoding == enc::BGRA8 || encoding == enc::RGBA8) return CV_8UC4;
    if (encoding == enc::MONO16 || encoding == enc::BAYER_RGGB16 || encoding == enc::BAYER_BGGR16 ||
        encoding == enc::BAYER_GBRG16 || encoding == enc::BAYER_GRBG16)
        return CV_16UC1;
    if (encoding == enc::BGR16 || encoding == enc::RGB16) return CV_16UC3;
    if (encoding == enc::BGRA16 || encoding == enc::RGBA16) return CV_16UC4;
    if (encoding == enc::YUV422 || encoding == enc::YUV422_YUY2) return CV_8UC2;
    const int abstract = parse_abstract_cv_type(encoding);
    if (abstract >= 0) return abstract;
    throw std::invalid_argument("fw::Image: unsupported encoding '" + encoding + "'");
}

}  // namespace

void image_to_ros(const Image& src, sensor_msgs::msg::Image& dst) {
    const int expected = cv_type_of(src.encoding);
    if (src.mat.type() != expected)
        throw std::invalid_argument("fw::Image: encoding '" + src.encoding + "' needs pixel type " +
                                    std::to_string(expected) + ", the mat has " + std::to_string(src.mat.type()));
    if (src.mat.dims > 2 || src.mat.rows < 0 || src.mat.cols < 0)
        throw std::invalid_argument("fw::Image: image must be 2D");

    const std::size_t rows = static_cast<std::size_t>(src.mat.rows);
    const std::size_t cols = static_cast<std::size_t>(src.mat.cols);
    const std::size_t elem_size = src.mat.elemSize();
    if (elem_size > 0 && cols > static_cast<std::size_t>(std::numeric_limits<std::uint32_t>::max()) / elem_size)
        throw std::invalid_argument("fw::Image: row stride exceeds uint32_t");
    const std::size_t row_bytes = cols * elem_size;
    if (row_bytes > 0 && rows > std::numeric_limits<std::size_t>::max() / row_bytes)
        throw std::invalid_argument("fw::Image: image byte size overflow");
    const std::size_t total_bytes = rows * row_bytes;

    dst.header = std_msgs::msg::Header{};
    dst.header.frame_id = src.frame_id;
    dst.height = static_cast<std::uint32_t>(rows);
    dst.width = static_cast<std::uint32_t>(cols);
    dst.encoding = src.encoding;
    dst.is_bigendian = is_big_endian() ? 1 : 0;
    dst.step = static_cast<std::uint32_t>(row_bytes);
    dst.data.resize(total_bytes);
    if (total_bytes > 0) {
        if (src.mat.isContinuous()) {
            std::memcpy(dst.data.data(), src.mat.data, total_bytes);
        } else {
            for (std::size_t r = 0; r < rows; ++r) {
                std::memcpy(dst.data.data() + r * row_bytes, src.mat.ptr(static_cast<int>(r)), row_bytes);
            }
        }
    }
}

void image_from_ros(const sensor_msgs::msg::Image& src, Image& dst) {
    const int cv_type = cv_type_of(src.encoding);
    if (src.height > static_cast<std::uint32_t>(std::numeric_limits<int>::max()) ||
        src.width > static_cast<std::uint32_t>(std::numeric_limits<int>::max()))
        throw std::invalid_argument("fw::Image: cannot convert a sensor_msgs/Image (" + src.encoding +
                                    "): dimensions exceed OpenCV limits");

    const std::size_t rows = src.height;
    const std::size_t cols = src.width;
    const std::size_t elem_size = CV_ELEM_SIZE(cv_type);
    if (elem_size > 0 && cols > std::numeric_limits<std::size_t>::max() / elem_size)
        throw std::invalid_argument("fw::Image: cannot convert a sensor_msgs/Image (" + src.encoding +
                                    "): row size overflow");
    const std::size_t min_step = cols * elem_size;
    cv::Mat out(static_cast<int>(rows), static_cast<int>(cols), cv_type);

    if (rows > 0 && cols > 0) {
        const std::size_t src_step = src.step;
        if (src_step < min_step)
            throw std::invalid_argument("fw::Image: cannot convert a sensor_msgs/Image (" + src.encoding +
                                        "): step " + std::to_string(src_step) + " is smaller than row bytes " +
                                        std::to_string(min_step));
        if (src_step > std::numeric_limits<std::size_t>::max() / rows || src.data.size() < rows * src_step)
            throw std::invalid_argument("fw::Image: cannot convert a sensor_msgs/Image (" + src.encoding +
                                        "): data buffer is too small");
        if (src_step == min_step && out.isContinuous()) {
            std::memcpy(out.data, src.data.data(), rows * min_step);
        } else {
            for (std::size_t r = 0; r < rows; ++r) {
                std::memcpy(out.ptr(static_cast<int>(r)), src.data.data() + r * src_step, min_step);
            }
        }
        const std::size_t ch_bytes = CV_ELEM_SIZE1(cv_type);
        if (ch_bytes > 1 && (src.is_bigendian != 0) != is_big_endian()) {
            const std::size_t total_bytes = rows * min_step;
            std::uint8_t* p = out.data;
            for (std::size_t i = 0; i < total_bytes; i += ch_bytes) {
                std::reverse(p + i, p + i + ch_bytes);
            }
        }
    }

    dst.mat = std::move(out);
    dst.encoding = src.encoding;
    dst.frame_id = src.header.frame_id;
}

}  // namespace fw::detail
