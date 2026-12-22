#pragma once

// Stable type IDs and port type information.
//
//   .msg types (including .srv Request / Response): automatic, ID = full ROS name ("sensor_msgs/msg/Image")
//   other types:                 FW_REGISTER_TYPE(slam::Atlas, "slam/Atlas")             -> in-process type
//   other types with a .msg form: FW_REGISTER_TYPE(fw::Image, "fw/Image", sensor_msgs::msg::Image)
//                                 (conversion: a rclcpp::TypeAdapter<fw::Image, sensor_msgs::msg::Image>
//                                 specialization, declared before the registration)
//   in-process types with a view: FW_REGISTER_TYPE(slam::Atlas, "slam/Atlas", VIEW(slam_msgs::msg::AtlasSummary, &fn))
//                                 (void fn(const slam::Atlas&, slam_msgs::msg::AtlasSummary&): one-way, for taps)
//
// A type without a .msg form is an in-process type: it cannot cross process boxes; it can be tapped only through
// a view. The third argument must start with a name (not ::).

#include <cstdint>
#include <string>
#include <string_view>
#include <type_traits>

#include "fw/detail/pp.hpp"

// .msg support is enabled in translation units that see rosidl; the core itself does not depend on ROS.
#if __has_include(<rosidl_runtime_cpp/traits.hpp>)
#include <rosidl_runtime_cpp/traits.hpp>
#define FW_HAS_ROSIDL 1
#endif
#if __has_include(<rclcpp/type_adapter.hpp>)
#include <rclcpp/type_adapter.hpp>
#define FW_HAS_RCLCPP_TYPE_ADAPTER 1
#endif

namespace fw {

// Port type checks and type-erased casts compare these, never typeid. Compared by string content, so they
// stay consistent across separately dlopen'ed .so files.
using TypeId = std::string_view;

// What the load-time checks need to know about a port type
struct TypeInfo {
    TypeId id;
    TypeId wire;           // ID of its .msg form; empty for an in-process type
    bool stamped = false;  // the .msg form has a top-level `std_msgs/Header header` (carries the envelope stamp)
    TypeId view;           // ID of its view (VIEW), for taps; empty without one
    // Where FW_REGISTER_TYPE named it, for fw scaffold; empty for .msg types, whose
    // C++ name and header follow from the ID
    TypeId cpp;   // its C++ spelling at global scope, as written in the registration
    TypeId file;  // the file the registration is in (__FILE__)
};

namespace detail {

template <class T, class = void>
struct is_ros_message : std::false_type {};
#ifdef FW_HAS_ROSIDL
template <class T>
struct is_ros_message<T, std::enable_if_t<rosidl_generator_traits::is_message<T>::value>> : std::true_type {};
#endif

constexpr bool reserved_type_name(std::string_view n) {
    return n.find("/msg/") != std::string_view::npos || n.find("/srv/") != std::string_view::npos;
}

template <class T>
inline constexpr bool type_always_false = false;

}  // namespace detail

// Unregistered types have registered = false. Registered types provide id() and, when they have a .msg
// form, wire_type.
template <class T, class = void>
struct TypeName {
    static constexpr bool registered = false;
};

#ifdef FW_HAS_ROSIDL
template <class T>
struct TypeName<T, std::enable_if_t<rosidl_generator_traits::is_message<T>::value>> {
    static constexpr bool registered = true;
    using wire_type = T;
    static TypeId id() { return rosidl_generator_traits::name<T>(); }
};
#endif

// Not constexpr: rosidl type names are not
template <class T>
TypeId type_id() {
    static_assert(TypeName<T>::registered,
                  "fw: type has no stable type ID; add FW_REGISTER_TYPE(T, \"pkg/Name\") at global scope");
    return TypeName<T>::id();
}

namespace detail {

template <class M, class = void>
struct has_header_member : std::false_type {};
template <class M>
struct has_header_member<M, std::void_t<decltype(std::declval<M&>().header)>> : std::true_type {};

template <class T, class = void>
struct has_view_type : std::false_type {};
template <class T>
struct has_view_type<T, std::void_t<typename TypeName<T>::view_type>> : std::true_type {};

template <class T, class = void>
struct has_wire_type : std::false_type {};
template <class T>
struct has_wire_type<T, std::void_t<typename TypeName<T>::wire_type>> : std::true_type {};

// fw's own messages (fw/bt_msgs.hpp): a .msg form fw encodes itself, without ROS
template <class T, class = void>
struct has_builtin_wire : std::false_type {};
template <class T>
struct has_builtin_wire<T, std::void_t<decltype(TypeName<T>::builtin_wire)>> : std::true_type {};

// Registered with FW_REGISTER_TYPE (not a .msg type): it knows its C++ spelling and file
template <class T, class = void>
struct has_registration_site : std::false_type {};
template <class T>
struct has_registration_site<T, std::void_t<decltype(TypeName<T>::cpp())>> : std::true_type {};

// A top-level member named header of type std_msgs/Header; a Header nested deeper does not count
template <class M>
bool stamped() {
    if constexpr (has_header_member<M>::value) {
        using H = std::remove_cv_t<decltype(std::declval<M&>().header)>;
        if constexpr (is_ros_message<H>::value) return type_id<H>() == TypeId("std_msgs/msg/Header");
    }
    return false;
}

}  // namespace detail

template <class T>
TypeInfo type_info() {
    TypeInfo t;
    t.id = type_id<T>();
    if constexpr (detail::has_wire_type<T>::value) {
        using W = typename TypeName<T>::wire_type;
        t.wire = type_id<W>();
        t.stamped = detail::stamped<W>();
    } else if constexpr (detail::has_builtin_wire<T>::value) {
        t.wire = TypeName<T>::builtin_wire;
    }
    if constexpr (detail::has_view_type<T>::value) t.view = type_id<typename TypeName<T>::view_type>();
    if constexpr (detail::has_registration_site<T>::value) {
        t.cpp = TypeName<T>::cpp();
        t.file = TypeName<T>::file();
    }
    return t;
}

}  // namespace fw

#ifdef FW_HAS_RCLCPP_TYPE_ADAPTER
#define FW_DETAIL_CHECK_ADAPTER(T, W)                                                                            \
    static_assert(::rclcpp::TypeAdapter<T, W>::is_specialized::value,                                            \
                  "fw: FW_REGISTER_TYPE(T, name, RosMsg) needs a rclcpp::TypeAdapter<T, RosMsg> specialization " \
                  "declared before it (REP 2007, see section 4.5)");
#else
#define FW_DETAIL_CHECK_ADAPTER(T, W)                                                                       \
    static_assert(::fw::detail::type_always_false<T>,                                                       \
                  "fw: FW_REGISTER_TYPE(T, name, RosMsg) needs rclcpp: include the rclcpp::TypeAdapter<T, " \
                  "RosMsg> specialization before it (see section 4.5)");
#endif

// Must be used at global namespace scope. The optional third argument names the type's .msg form.
#define FW_REGISTER_TYPE(T, name, ...)                                                                                 \
    namespace fw {                                                                                                     \
    template <>                                                                                                        \
    struct TypeName<T, void> {                                                                                         \
        static_assert(!::fw::detail::is_ros_message<T>::value,                                                         \
                      "fw: .msg types get their type ID automatically; remove FW_REGISTER_TYPE (see section 4.5)");    \
        static_assert(!::fw::detail::reserved_type_name(name),                                                         \
                      "fw: FW_REGISTER_TYPE names may not contain /msg/ or /srv/, which are reserved for .msg types"); \
        static constexpr bool registered = true;                                                                       \
        static constexpr ::fw::TypeId id() { return name; }                                                            \
        static constexpr ::fw::TypeId cpp() { return #T; }                                                             \
        static constexpr ::fw::TypeId file() { return __FILE__; }                                                      \
        __VA_OPT__(FW_DETAIL_REGISTER_WIRE(T, __VA_ARGS__))                                                            \
    };                                                                                                                 \
    }

// The third argument: a .msg form, or VIEW(RosMsg, &fn)
#define FW_DETAIL_REGISTER_WIRE(T, X) \
    FW_PP_IIF(FW_PP_CHECK(FW_IS_TYPE_VIEW_##X))(FW_DETAIL_REGISTER_VIEW, FW_DETAIL_REGISTER_MSG)(T, X)
#define FW_IS_TYPE_VIEW_VIEW(...) FW_PP_PROBE

#define FW_DETAIL_REGISTER_MSG(T, W)                                                                              \
    static_assert(                                                                                                \
        ::fw::detail::is_ros_message<W>::value,                                                                   \
        "fw: the third argument of FW_REGISTER_TYPE must be a .msg type or VIEW(RosMsg, &fn) (see section 4.5)"); \
    FW_DETAIL_CHECK_ADAPTER(T, W)                                                                                 \
    using wire_type = W;

#define FW_DETAIL_REGISTER_VIEW(T, X)                                                                        \
    FW_DETAIL_VIEW_##X static_assert(::fw::detail::is_ros_message<view_type>::value,                         \
                                     "fw: VIEW(RosMsg, &fn) needs a .msg type as RosMsg (see section 4.5)"); \
    static_assert(std::is_invocable_r_v<void, decltype(view_fn), const T&, view_type&>,                      \
                  "fw: a VIEW function is void fn(const T&, RosMsg&) (see section 4.5)");
#define FW_DETAIL_VIEW_VIEW(W, fn) \
    using view_type = W;           \
    static constexpr auto view_fn = fn;

// Built-in numeric types: in-process types
FW_REGISTER_TYPE(bool, "fw/bool")
FW_REGISTER_TYPE(std::int32_t, "fw/int32")
FW_REGISTER_TYPE(std::int64_t, "fw/int64")
FW_REGISTER_TYPE(float, "fw/float32")
FW_REGISTER_TYPE(double, "fw/float64")
FW_REGISTER_TYPE(std::string, "fw/string")
