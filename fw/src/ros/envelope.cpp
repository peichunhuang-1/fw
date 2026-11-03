#include "fw/ros/envelope.hpp"

#include <cstring>

namespace fw::ros {
namespace {

constexpr std::size_t kEncap = 4;        // CDR encapsulation header
constexpr std::size_t kSeqOffset = 12;   // after the encapsulation and stamp
constexpr std::uint8_t kCdrLe[kEncap] = {0x00, 0x01, 0x00, 0x00};

std::size_t align4(std::size_t body) { return (body + 3) & ~std::size_t{3}; }

template <class T>
void put(std::uint8_t* p, T v) {
    std::memcpy(p, &v, sizeof v);  // little endian hosts only (amd64 / arm64)
}

template <class T>
T get(const std::uint8_t* p) {
    T v;
    std::memcpy(&v, p, sizeof v);
    return v;
}

}  // namespace

void encode_envelope(rclcpp::SerializedMessage& out, std::int64_t stamp, std::string_view type,
                     const std::uint8_t* payload, std::size_t size) {
    // Offsets are relative to the CDR body (after the encapsulation header), as alignment is
    const std::size_t type_len = type.size() + 1;  // CDR strings count the terminating NUL
    const std::size_t payload_len_at = align4(20 + type_len);
    const std::size_t total = kEncap + payload_len_at + 4 + size;
    out.reserve(total);
    auto& m = out.get_rcl_serialized_message();
    std::uint8_t* p = m.buffer;
    std::memcpy(p, kCdrLe, kEncap);
    std::uint8_t* body = p + kEncap;
    put<std::int64_t>(body + 0, stamp);
    put<std::uint64_t>(body + 8, 0);
    put<std::uint32_t>(body + 16, static_cast<std::uint32_t>(type_len));
    std::memcpy(body + 20, type.data(), type.size());
    body[20 + type.size()] = 0;
    for (std::size_t k = 20 + type_len; k < payload_len_at; ++k) body[k] = 0;
    put<std::uint32_t>(body + payload_len_at, static_cast<std::uint32_t>(size));
    if (size) std::memcpy(body + payload_len_at + 4, payload, size);
    m.buffer_length = total;
}

void set_envelope_seq(rclcpp::SerializedMessage& msg, std::uint64_t seq) {
    put<std::uint64_t>(msg.get_rcl_serialized_message().buffer + kSeqOffset, seq);
}

bool decode_envelope(const rclcpp::SerializedMessage& in, EnvelopeView& out) {
    const auto& m = in.get_rcl_serialized_message();
    const std::uint8_t* p = m.buffer;
    const std::size_t n = m.buffer_length;
    if (!p || n < kEncap + 24 || p[1] != 0x01) return false;  // little-endian CDR only
    const std::uint8_t* body = p + kEncap;
    const std::size_t body_n = n - kEncap;
    out.stamp = get<std::int64_t>(body + 0);
    out.seq = get<std::uint64_t>(body + 8);
    const std::uint32_t type_len = get<std::uint32_t>(body + 16);
    if (type_len == 0 || 20 + std::size_t{type_len} > body_n || body[20 + type_len - 1] != 0) return false;
    out.type = std::string_view(reinterpret_cast<const char*>(body + 20), type_len - 1);
    const std::size_t len_at = align4(20 + type_len);
    if (len_at + 4 > body_n) return false;
    const std::uint32_t size = get<std::uint32_t>(body + len_at);
    if (len_at + 4 + std::size_t{size} > body_n) return false;
    out.payload = body + len_at + 4;
    out.size = size;
    return true;
}

}  // namespace fw::ros
