// The messages as fw writes them (fw/detail/cdr.hpp) against those of the RMW: every message type installed here and
// every kind of field there is (fw_test_msgs), filled at random. Built only with ROS 2 and fw_test_msgs.

#include <cstring>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#include <ament_index_cpp/get_resource.hpp>
#include <ament_index_cpp/get_resources.hpp>
#include <rclcpp/typesupport_helpers.hpp>
#include <rmw/rmw.h>

#include "check.hpp"
#include "fw/detail/cdr.hpp"
#include "fw/detail/wire_codec.hpp"

namespace introspection = rosidl_typesupport_introspection_cpp;
using fw::detail::CdrWriter;
using Members = introspection::MessageMembers;
using Member = introspection::MessageMember;
using Bytes = std::vector<std::uint8_t>;

namespace {

std::mt19937 rng(20261223);
std::size_t up_to(std::size_t n) { return rng() % (n + 1); }

std::size_t width(std::uint8_t type) {  // a number's; 0: it is none
    switch (type) {
        case introspection::ROS_TYPE_BOOLEAN:
        case introspection::ROS_TYPE_OCTET:
        case introspection::ROS_TYPE_CHAR:
        case introspection::ROS_TYPE_UINT8:
        case introspection::ROS_TYPE_INT8: return 1;
        case introspection::ROS_TYPE_WCHAR:
        case introspection::ROS_TYPE_UINT16:
        case introspection::ROS_TYPE_INT16: return 2;
        case introspection::ROS_TYPE_UINT32:
        case introspection::ROS_TYPE_INT32:
        case introspection::ROS_TYPE_FLOAT: return 4;
        case introspection::ROS_TYPE_UINT64:
        case introspection::ROS_TYPE_INT64:
        case introspection::ROS_TYPE_DOUBLE: return 8;
        case introspection::ROS_TYPE_LONG_DOUBLE: return sizeof(long double);
        default: return 0;
    }
}

const Members& members_of(const rosidl_message_type_support_t* introspected) {
    return *static_cast<const Members*>(introspected->data);
}

// A type fw leaves to the RMW
bool has_wide_text(const Members& type) {
    for (std::uint32_t i = 0; i < type.member_count_; ++i) {
        const Member& m = type.members_[i];
        if (m.type_id_ == introspection::ROS_TYPE_WSTRING) return true;
        if (m.type_id_ == introspection::ROS_TYPE_MESSAGE && has_wide_text(members_of(m.members_))) return true;
    }
    return false;
}

void fill(void* msg, const Members& type);

void fill_one(void* value, const Member& m) {
    const std::size_t longest = m.string_upper_bound_ ? m.string_upper_bound_ : 20;
    if (m.type_id_ == introspection::ROS_TYPE_STRING) {
        auto& s = *static_cast<std::string*>(value);
        s.resize(up_to(longest));
        for (char& c : s) c = static_cast<char>('a' + rng() % 26);
    } else if (m.type_id_ == introspection::ROS_TYPE_WSTRING) {
        static_cast<std::u16string*>(value)->assign(up_to(longest), u'\u5bec');
    } else if (m.type_id_ == introspection::ROS_TYPE_MESSAGE) {
        fill(value, members_of(m.members_));
    } else if (m.type_id_ == introspection::ROS_TYPE_BOOLEAN) {
        *static_cast<bool*>(value) = rng() % 2;
    } else {
        for (std::size_t i = 0; i < width(m.type_id_); ++i) static_cast<std::uint8_t*>(value)[i] = rng() % 256;
    }
}

void fill(void* msg, const Members& type) {
    for (std::uint32_t i = 0; i < type.member_count_; ++i) {
        const Member& m = type.members_[i];
        void* const field = static_cast<std::uint8_t*>(msg) + m.offset_;
        if (!m.is_array_) {
            fill_one(field, m);
            continue;
        }
        const bool sequence = m.array_size_ == 0 || m.is_upper_bound_;
        if (sequence) m.resize_function(field, up_to(m.array_size_ && m.array_size_ < 4 ? m.array_size_ : 4));
        const std::size_t n = m.size_function(field);
        for (std::size_t k = 0; k < n; ++k) {
            if (sequence && m.type_id_ == introspection::ROS_TYPE_BOOLEAN) {
                const bool v = rng() % 2;
                m.assign_function(field, k, &v);
            } else {
                fill_one(m.get_function(field, k), m);
            }
        }
    }
}

// A message of a type known only by name
struct Message {
    const Members& type;
    void* const at;
    explicit Message(const Members& t) : type(t), at(::operator new(t.size_of_)) {
        std::memset(at, 0xAA, t.size_of_);  // what lies in a gap must not be sent
        type.init_function(at, rosidl_runtime_cpp::MessageInitialization::ALL);
    }
    ~Message() {
        type.fini_function(at);
        ::operator delete(at);
    }
    Message(const Message&) = delete;
    Message& operator=(const Message&) = delete;
};

Bytes written(const CdrWriter& writer, const void* msg) {
    Bytes b(writer.size(msg) + 8, 0x55);
    writer.write(msg, b.data());
    for (std::size_t i = b.size() - 8; i < b.size(); ++i) CHECK(b[i] == 0x55);  // nothing behind its size
    b.resize(b.size() - 8);
    return b;
}

Bytes from_rmw(const void* msg, const rosidl_message_type_support_t* ts) {
    fw::detail::SerializedBuffer b;
    CHECK(rmw_serialize(msg, ts, &b.m) == RMW_RET_OK);
    return Bytes(b.m.buffer, b.m.buffer + b.m.buffer_length);
}

bool read_by_rmw(Bytes& bytes, const rosidl_message_type_support_t* ts, void* to) {
    rmw_serialized_message_t m = rmw_get_zero_initialized_serialized_message();
    m.buffer = bytes.data();
    m.buffer_length = m.buffer_capacity = bytes.size();
    m.allocator = rcutils_get_default_allocator();
    return rmw_deserialize(&m, ts, to) == RMW_RET_OK;
}

// Cyclone DDS writes zeros into the padding, as fw does. Fast DDS leaves what was there, and the size it gives is the
// most the message can take
bool comparable() { return std::string(rmw_get_implementation_identifier()) == "rmw_cyclonedds_cpp"; }

// What is wrong with the way fw writes this message; empty: nothing
std::string difference(const CdrWriter& writer, const void* msg, const Members& type,
                       const rosidl_message_type_support_t* ts) {
    Bytes ours = written(writer, msg);
    const Bytes theirs = from_rmw(msg, ts);
    if (comparable() ? ours.size() != theirs.size() : ours.size() > theirs.size())
        return std::to_string(ours.size()) + " bytes, not " + std::to_string(theirs.size());
    if (comparable() && ours != theirs) return "other bytes than the RMW's";
    Message back(type);
    if (!read_by_rmw(ours, ts, back.at)) return "the RMW cannot read it";
    if (written(writer, back.at) != ours) return "the RMW reads something else";
    for (std::uint32_t i = 0; i < type.member_count_; ++i) {
        const Member& m = type.members_[i];
        if (m.is_array_ || !width(m.type_id_)) continue;
        const auto* in_message = static_cast<const std::uint8_t*>(msg) + m.offset_;
        if (std::memcmp(ours.data() + writer.position(msg, m.offset_), in_message, width(m.type_id_)) != 0)
            return std::string("position() is wrong for ") + m.name_;
    }
    return {};
}

std::vector<std::string> installed_types() {
    std::vector<std::string> types;
    for (const auto& package : ament_index_cpp::get_resources("rosidl_interfaces")) {
        std::string content;
        ament_index_cpp::get_resource("rosidl_interfaces", package.first, content);
        std::istringstream lines(content);
        for (std::string line; std::getline(lines, line);) {
            const std::string end = ".idl";
            if (line.rfind("msg/", 0) != 0 || line.size() < end.size()) continue;
            if (line.compare(line.size() - end.size(), end.size(), end) != 0) continue;
            types.push_back(package.first + "/" + line.substr(0, line.size() - end.size()));
        }
    }
    return types;
}

}  // namespace

TEST_CASE(every_installed_message_is_written_as_the_rmw_writes_it) {
    std::size_t compared = 0, left_to_the_rmw = 0;
    bool kinds = false;
    for (const std::string& type : installed_types()) {
        const auto lib = rclcpp::get_typesupport_library(type, "rosidl_typesupport_cpp");
        const auto* ts = rclcpp::get_typesupport_handle(type, "rosidl_typesupport_cpp", *lib);
        const char* const id = introspection::typesupport_identifier;
        const auto described = rclcpp::get_typesupport_library(type, id);
        const Members& members = members_of(rclcpp::get_typesupport_handle(type, id, *described));
        const auto writer = CdrWriter::of(members);
        if (!writer) {
            CHECK(has_wide_text(members));
            ++left_to_the_rmw;
            continue;
        }
        std::string wrong;
        for (int round = 0; round < 50 && wrong.empty(); ++round) {
            Message msg(members);
            if (round) fill(msg.at, members);  // the first one: as a new message is
            wrong = difference(*writer, msg.at, members, ts);
        }
        if (!wrong.empty()) std::printf("  %s: %s\n", type.c_str(), wrong.c_str());
        CHECK(wrong.empty());
        ++compared;
        kinds = kinds || type == "fw_test_msgs/msg/Kinds";
    }
    std::printf("  %zu types compared, %zu left to %s\n", compared, left_to_the_rmw,
                rmw_get_implementation_identifier());
    CHECK(kinds && compared > 100 && left_to_the_rmw == 1);  // fw_test_msgs/msg/WideText
}

int main() { return fwtest::run_all(); }
