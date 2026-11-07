#pragma once

// Field-table conversions between fw message types and their ROS 2 forms (§4.5). A table entry copies one field
// in each direction, so a field cannot be converted one way only; test_ros_types compares every table with the
// rosidl introspection data, so a field cannot be left out.
//
// Stamp rule (§4.3): a port's time lives in the envelope (fw::Msg<T>::stamp()). A message whose ROS form has a
// top-level header therefore keeps only frame_id; the wire header.stamp is written and read by WireCodec. Only an
// fw::Header carries a stamp of its own: its time is payload (a standalone Header port, Path::StampedPose).

#include <array>
#include <cstddef>
#include <string>
#include <type_traits>
#include <vector>

#include <builtin_interfaces/msg/time.hpp>
#include <rclcpp/type_adapter.hpp>

#include "fw/detail/wire_codec.hpp"
#include "fw/time.hpp"
#include "fw/type_id.hpp"

namespace fw::detail {

template <class Custom, class Ros>
struct RosConversion;

template <class Custom, class Ros>
struct TypeAdapter : RosConversion<Custom, Ros> {
    using is_specialized = std::true_type;
    using custom_type = Custom;
    using ros_message_type = Ros;
};

template <class T> struct is_ros_vector : std::false_type {};
template <class E, class A> struct is_ros_vector<std::vector<E, A>> : std::true_type {};
template <class T> struct is_ros_array : std::false_type {};
template <class E, std::size_t N> struct is_ros_array<std::array<E, N>> : std::true_type {};

// One field; S is the source and D the destination, in the direction ToRos says
template <bool ToRos, class S, class D>
void convert_field(const S& s, D& d) {
    if constexpr (std::is_same_v<S, D>) {
        d = s;
    } else if constexpr (std::is_enum_v<S> || std::is_enum_v<D>) {
        d = static_cast<D>(s);
    } else if constexpr (std::is_same_v<S, Time>) {
        split_stamp(s, d.sec, d.nanosec);
    } else if constexpr (std::is_same_v<D, Time>) {
        d = join_stamp(s.sec, s.nanosec);
    } else if constexpr (is_ros_vector<S>::value) {
        d.resize(s.size());
        for (std::size_t i = 0; i < s.size(); ++i) convert_field<ToRos>(s[i], d[i]);
    } else if constexpr (is_ros_array<S>::value) {
        for (std::size_t i = 0; i < s.size(); ++i) convert_field<ToRos>(s[i], d[i]);
    } else if constexpr (ToRos) {
        RosConversion<S, D>::convert_to_ros_message(s, d);
    } else {
        RosConversion<D, S>::convert_to_custom(s, d);
    }
}

}  // namespace fw::detail

#define FW_ROS_PARENS ()
#define FW_ROS_EXPAND(...) FW_ROS_EXPAND4(FW_ROS_EXPAND4(FW_ROS_EXPAND4(__VA_ARGS__)))
#define FW_ROS_EXPAND4(...) FW_ROS_EXPAND3(FW_ROS_EXPAND3(__VA_ARGS__))
#define FW_ROS_EXPAND3(...) FW_ROS_EXPAND2(FW_ROS_EXPAND2(__VA_ARGS__))
#define FW_ROS_EXPAND2(...) __VA_ARGS__
#define FW_ROS_EACH(m, ...) __VA_OPT__(FW_ROS_EXPAND(FW_ROS_EACH_STEP(m, __VA_ARGS__)))
#define FW_ROS_EACH_STEP(m, a, ...) m(a) __VA_OPT__(FW_ROS_EACH_AGAIN FW_ROS_PARENS(m, __VA_ARGS__))
#define FW_ROS_EACH_AGAIN() FW_ROS_EACH_STEP
#define FW_ROS_FIELD_TO(f) ::fw::detail::convert_field<true>(s.f, d.f);
#define FW_ROS_FIELD_FROM(f) ::fw::detail::convert_field<false>(s.f, d.f);
#define FW_ROS_FIELD_NAME(f) #f,

// to_first, from_first, name_first: extra statements and a name, for the stamped form
#define FW_ROS_CONVERSION_IMPL(T, Ros, to_first, from_first, name_first, ...)                                   \
    template <>                                                                                                  \
    struct fw::detail::RosConversion<T, Ros> {                                                                   \
        static void convert_to_ros_message([[maybe_unused]] const T& s, [[maybe_unused]] Ros& d) {              \
            to_first FW_ROS_EACH(FW_ROS_FIELD_TO, __VA_ARGS__)                                                   \
        }                                                                                                        \
        static void convert_to_custom([[maybe_unused]] const Ros& s, [[maybe_unused]] T& d) {                   \
            from_first FW_ROS_EACH(FW_ROS_FIELD_FROM, __VA_ARGS__)                                               \
        }                                                                                                        \
        static std::vector<std::string> fields() { return {name_first FW_ROS_EACH(FW_ROS_FIELD_NAME, __VA_ARGS__)}; } \
    };

// A nested type: converted, but not a port type
#define FW_ROS_CONVERSION(T, Ros, ...) FW_ROS_CONVERSION_IMPL(T, Ros, , , , __VA_ARGS__)

#define FW_ROS_ADAPT(Name, Ros)                                                                          \
    template <>                                                                                          \
    struct rclcpp::TypeAdapter<fw::Name, Ros> : fw::detail::TypeAdapter<fw::Name, Ros> {};               \
    FW_REGISTER_TYPE(fw::Name, "fw/" #Name, Ros)

// fw::Name <-> Ros, field for field, usable as a port type
#define FW_ROS_MESSAGE(Name, Ros, ...)                 \
    FW_ROS_CONVERSION(fw::Name, Ros, __VA_ARGS__)      \
    FW_ROS_ADAPT(Name, Ros)

// As FW_ROS_MESSAGE, for a Ros with a top-level header: frame_id <-> header.frame_id, the stamp stays in the envelope
#define FW_ROS_STAMPED_MESSAGE(Name, Ros, ...)                                                                 \
    FW_ROS_CONVERSION_IMPL(fw::Name, Ros, d.header.frame_id = s.frame_id;, d.frame_id = s.header.frame_id;,    \
                           FW_ROS_FIELD_NAME(header), __VA_ARGS__)                                                            \
    FW_ROS_ADAPT(Name, Ros)
