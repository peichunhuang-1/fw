#include "fw/ros/envelope.hpp"

#include "fw/container.hpp"

#include <cstring>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace fw::ros {
namespace {

constexpr std::size_t kEncap = 4;        // CDR encapsulation header
constexpr std::size_t kSeqOffset = 12;   // after the encapsulation and stamp
constexpr std::size_t kTypeAt = 24;      // body offset of the type string: after stamp, seq and run
constexpr std::size_t kLegacyTypeAt = 16;  // before M4: no run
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

std::uint64_t process_run_id() { return fw::process_run_id(); }  // the core's: recordings name it too (§6 M9)

void encode_envelope(rclcpp::SerializedMessage& out, std::int64_t stamp, std::uint64_t run, std::string_view type,
                     const std::uint8_t* payload, std::size_t size) {
    // Offsets are relative to the CDR body (after the encapsulation header), as alignment is
    const std::size_t type_len = type.size() + 1;  // CDR strings count the terminating NUL
    const std::size_t payload_len_at = align4(kTypeAt + 4 + type_len);
    const std::size_t total = kEncap + payload_len_at + 4 + size;
    out.reserve(total);
    auto& m = out.get_rcl_serialized_message();
    std::uint8_t* p = m.buffer;
    std::memcpy(p, kCdrLe, kEncap);
    std::uint8_t* body = p + kEncap;
    put<std::int64_t>(body + 0, stamp);
    put<std::uint64_t>(body + 8, 0);
    put<std::uint64_t>(body + 16, run);
    put<std::uint32_t>(body + kTypeAt, static_cast<std::uint32_t>(type_len));
    std::memcpy(body + kTypeAt + 4, type.data(), type.size());
    body[kTypeAt + 4 + type.size()] = 0;
    for (std::size_t k = kTypeAt + 4 + type_len; k < payload_len_at; ++k) body[k] = 0;
    put<std::uint32_t>(body + payload_len_at, static_cast<std::uint32_t>(size));
    if (size) std::memcpy(body + payload_len_at + 4, payload, size);
    m.buffer_length = total;
}

void set_envelope_seq(rclcpp::SerializedMessage& msg, std::uint64_t seq) {
    put<std::uint64_t>(msg.get_rcl_serialized_message().buffer + kSeqOffset, seq);
}

bool decode_envelope(const rclcpp::SerializedMessage& in, EnvelopeView& out, EnvelopeLayout layout) {
    const auto& m = in.get_rcl_serialized_message();
    const std::uint8_t* p = m.buffer;
    const std::size_t n = m.buffer_length;
    const std::size_t at = layout == EnvelopeLayout::current ? kTypeAt : kLegacyTypeAt;
    if (!p || n < kEncap + at + 8 || p[1] != 0x01) return false;  // little-endian CDR only
    const std::uint8_t* body = p + kEncap;
    const std::size_t body_n = n - kEncap;
    out.stamp = get<std::int64_t>(body + 0);
    out.seq = get<std::uint64_t>(body + 8);
    out.run = layout == EnvelopeLayout::current ? get<std::uint64_t>(body + 16) : 0;
    const std::uint32_t type_len = get<std::uint32_t>(body + at);
    if (type_len == 0 || at + 4 + std::size_t{type_len} > body_n || body[at + 4 + type_len - 1] != 0) return false;
    out.type = std::string_view(reinterpret_cast<const char*>(body + at + 4), type_len - 1);
    const std::size_t len_at = align4(at + 4 + type_len);
    if (len_at + 4 > body_n) return false;
    const std::uint32_t size = get<std::uint32_t>(body + len_at);
    if (len_at + 4 + std::size_t{size} > body_n) return false;
    out.payload = body + len_at + 4;
    out.size = size;
    return true;
}

std::optional<EnvelopeLayout> envelope_layout_of(std::string_view definition) {
    // The first message of a ros2msg definition is the envelope itself; nested definitions follow a '=' line
    std::istringstream in{std::string(definition)};
    bool any = false;
    for (std::string line; std::getline(in, line);) {
        if (line.rfind("===", 0) == 0) break;
        std::istringstream words(line);
        std::string type, name;
        if (!(words >> type) || type[0] == '#') continue;
        any = true;
        if (words >> name && type == "uint64" && name == "run") return EnvelopeLayout::current;
    }
    if (!any) return std::nullopt;
    return EnvelopeLayout::legacy;
}

namespace {

// CDR body writer / reader: alignment is relative to the body (after the encapsulation header)
struct CdrOut {
    std::vector<std::uint8_t> body;
    void align(std::size_t n) {
        while (body.size() % n) body.push_back(0);
    }
    template <class T>
    void num(T v) {
        align(sizeof v);
        const auto at = body.size();
        body.resize(at + sizeof v);
        put<T>(body.data() + at, v);
    }
    void str(const std::string& s) {
        num<std::uint32_t>(static_cast<std::uint32_t>(s.size() + 1));
        body.insert(body.end(), s.begin(), s.end());
        body.push_back(0);
    }
};

struct CdrIn {
    const std::uint8_t* body;
    std::size_t n, at = 0;
    bool ok = true;
    void align(std::size_t a) { at = (at + a - 1) / a * a; }
    template <class T>
    T num() {
        align(sizeof(T));
        if (at + sizeof(T) > n) {
            ok = false;
            return T{};
        }
        const T v = get<T>(body + at);
        at += sizeof(T);
        return v;
    }
    std::string str() {
        const auto len = num<std::uint32_t>();
        if (!ok || len == 0 || at + len > n || body[at + len - 1] != 0) {
            ok = false;
            return {};
        }
        std::string s(reinterpret_cast<const char*>(body + at), len - 1);
        at += len;
        return s;
    }
};

}  // namespace

void encode_flow(rclcpp::SerializedMessage& out, const std::string& box, const std::vector<FlowOutputState>& outputs) {
    CdrOut c;
    c.str(box);
    c.num<std::uint32_t>(static_cast<std::uint32_t>(outputs.size()));
    for (const auto& o : outputs) {
        c.str(o.topic);
        c.num<std::uint8_t>(o.ended ? 1 : 0);
        c.num<std::uint64_t>(o.sent);
        c.num<std::uint64_t>(o.run);
        c.num<std::uint8_t>(o.over_ros ? 1 : 0);
        c.str(o.ring);
    }
    const std::size_t total = kEncap + c.body.size();
    out.reserve(total);
    auto& m = out.get_rcl_serialized_message();
    std::memcpy(m.buffer, kCdrLe, kEncap);
    std::memcpy(m.buffer + kEncap, c.body.data(), c.body.size());
    m.buffer_length = total;
}

bool decode_flow(const rclcpp::SerializedMessage& in, std::string& box, std::vector<FlowOutputState>& outputs) {
    const auto& m = in.get_rcl_serialized_message();
    if (!m.buffer || m.buffer_length < kEncap + 8 || m.buffer[1] != 0x01) return false;
    CdrIn c{m.buffer + kEncap, m.buffer_length - kEncap};
    box = c.str();
    const auto count = c.num<std::uint32_t>();
    if (!c.ok || count > (c.n - c.at) / 9) return false;  // each output takes at least 9 bytes
    outputs.clear();
    for (std::uint32_t k = 0; k < count && c.ok; ++k) {
        FlowOutputState o;
        o.topic = c.str();
        o.ended = c.num<std::uint8_t>() != 0;
        o.sent = c.num<std::uint64_t>();
        o.run = c.num<std::uint64_t>();
        o.over_ros = c.num<std::uint8_t>() != 0;
        o.ring = c.str();
        outputs.push_back(std::move(o));
    }
    return c.ok;
}

}  // namespace fw::ros
