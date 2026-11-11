#pragma once

// WireCodec for a port type (§4.3 cross-box, §4.7 / §4.12 ROS boundary): CDR of the type's .msg form through
// rmw, with the TypeAdapter conversion for types registered with a .msg form. Generated only in translation units that see ROS 2;
// elsewhere codec_for<T>() is null and the port cannot cross boxes (a load-time error says so).

#include <algorithm>
#include <climits>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <type_traits>

#include "fw/descriptor.hpp"
#include "fw/type_id.hpp"

#if defined(FW_HAS_ROSIDL) && __has_include(<rmw/rmw.h>) && __has_include(<rosidl_typesupport_cpp/message_type_support.hpp>)
#include <rcutils/allocator.h>
#include <rmw/error_handling.h>
#include <rmw/rmw.h>
#include <rmw/serialized_message.h>
#include <rosidl_runtime_c/message_type_support_struct.h>
#include <rosidl_typesupport_cpp/message_type_support.hpp>
#include <rosidl_typesupport_introspection_cpp/field_types.hpp>
#include <rosidl_typesupport_introspection_cpp/identifier.hpp>
#include <rosidl_typesupport_introspection_cpp/message_introspection.hpp>
#include <rcutils/error_handling.h>
#define FW_HAS_WIRE_CODEC 1
#endif

namespace fw::detail {

#ifdef FW_HAS_WIRE_CODEC
inline std::string rmw_error(const char* what, TypeId type) {
    std::string e = std::string("fw: cannot ") + what + " " + std::string(type) + ": " + rmw_get_error_string().str;
    rmw_reset_error();
    return e;
}

// A rmw serialized message released on scope exit
struct SerializedBuffer {
    rmw_serialized_message_t m = rmw_get_zero_initialized_serialized_message();
    SerializedBuffer() {
        rcutils_allocator_t alloc = rcutils_get_default_allocator();
        if (rmw_serialized_message_init(&m, 0, &alloc) != RMW_RET_OK) {
            rmw_reset_error();
            throw std::runtime_error("fw: cannot allocate a serialized message");
        }
    }
    ~SerializedBuffer() { (void)rmw_serialized_message_fini(&m); }
    SerializedBuffer(const SerializedBuffer&) = delete;
    SerializedBuffer& operator=(const SerializedBuffer&) = delete;
};

template <class M, class = void>
struct has_header_stamp : std::false_type {};
template <class M>
struct has_header_stamp<M, std::void_t<decltype(std::declval<M&>().header.stamp.sec),
                                       decltype(std::declval<M&>().header.stamp.nanosec)>> : std::true_type {};

// Envelope time <-> builtin_interfaces/Time (int32 sec, uint32 nanosec)
inline void split_stamp(Time t, std::int32_t& sec, std::uint32_t& nanosec) {
    if (t.ns < 0) throw std::runtime_error("fw: cannot write a negative stamp to header.stamp");
    const std::int64_t s = t.ns / 1000000000;
    if (s > INT32_MAX) throw std::runtime_error("fw: stamp beyond the range of header.stamp (int32 seconds)");
    sec = static_cast<std::int32_t>(s);
    nanosec = static_cast<std::uint32_t>(t.ns % 1000000000);
}

inline Time join_stamp(std::int32_t sec, std::uint32_t nanosec) {
    return Time{static_cast<std::int64_t>(sec) * 1000000000 + static_cast<std::int64_t>(nanosec)};
}

// Where header.stamp lies in the serialized form, found once per type (§4.12). The position comes from the
// RMW's actual encoding (two serializations with distinct stamps, compared), so no CDR layout is assumed; it is
// used only when every top-level field before header has a fixed size, which makes the position the same for
// every message. Otherwise each message is copied and its stamp set before serializing.
struct StampLayout {
    bool patch = false;
    std::size_t offset = 0;
    bool little = true;
};

// Fixed-size members only (no strings, no unbounded or bounded sequences), recursively
inline bool fixed_size(const rosidl_typesupport_introspection_cpp::MessageMembers* mm, std::uint32_t upto) {
    using namespace rosidl_typesupport_introspection_cpp;
    for (std::uint32_t i = 0; i < upto; ++i) {
        const auto& f = mm->members_[i];
        if (f.is_array_ && (f.is_upper_bound_ || f.array_size_ == 0)) return false;
        if (f.type_id_ == ROS_TYPE_STRING || f.type_id_ == ROS_TYPE_WSTRING) return false;
        if (f.type_id_ == ROS_TYPE_MESSAGE) {
            const auto* sub = static_cast<const MessageMembers*>(f.members_->data);
            if (!fixed_size(sub, sub->member_count_)) return false;
        }
    }
    return true;
}

// The header is at a fixed position: every top-level field before it has a fixed size
template <class W>
bool header_position_fixed() {
    const auto* ts = rosidl_typesupport_cpp::get_message_type_support_handle<W>();
    const auto* intro = get_message_typesupport_handle(ts, rosidl_typesupport_introspection_cpp::typesupport_identifier);
    if (!intro) {
        rcutils_reset_error();
        return false;
    }
    const auto* mm = static_cast<const rosidl_typesupport_introspection_cpp::MessageMembers*>(intro->data);
    for (std::uint32_t i = 0; i < mm->member_count_; ++i)
        if (std::string(mm->members_[i].name_) == "header") return fixed_size(mm, i);
    return false;
}

template <class T>
struct Codec {
    using W = typename TypeName<T>::wire_type;

    static void serialize_into(const W& w, SerializedBuffer& b) {
        const auto* ts = rosidl_typesupport_cpp::get_message_type_support_handle<W>();
        if (rmw_serialize(&w, ts, &b.m) != RMW_RET_OK) throw std::runtime_error(rmw_error("serialize", type_id<W>()));
        rmw_reset_error();  // the RMW may leave the error of a type support it tried first; it succeeded
    }

    static void serialize(const W& w, WireCodec::Sink sink, void* ctx) {
        SerializedBuffer b;
        serialize_into(w, b);
        sink(ctx, b.m.buffer, b.m.buffer_length);
    }

    // Probes the stamp position with a copy of the first message sent (§4.12)
    static StampLayout probe(const W& sample) {
        StampLayout l;
        if (!header_position_fixed<W>()) return l;
        W a = sample, b = sample;
        a.header.stamp.sec = 0x01020304;
        a.header.stamp.nanosec = 0x05060708u;
        b.header.stamp.sec = 0x11121314;
        b.header.stamp.nanosec = 0x15161718u;
        SerializedBuffer sa, sb;
        serialize_into(a, sa);
        serialize_into(b, sb);
        if (sa.m.buffer_length != sb.m.buffer_length) return l;
        std::size_t lo = SIZE_MAX, hi = 0, n = 0;
        for (std::size_t i = 0; i < sa.m.buffer_length; ++i) {
            if (sa.m.buffer[i] == sb.m.buffer[i]) continue;
            lo = std::min(lo, i);
            hi = i;
            ++n;
        }
        if (n != 8 || hi - lo != 7) return l;
        static const std::uint8_t le[8] = {0x04, 0x03, 0x02, 0x01, 0x08, 0x07, 0x06, 0x05};
        static const std::uint8_t be[8] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08};
        if (std::memcmp(sa.m.buffer + lo, le, 8) == 0) l.little = true;
        else if (std::memcmp(sa.m.buffer + lo, be, 8) == 0) l.little = false;
        else return l;
        l.patch = true;
        l.offset = lo;
        return l;
    }

    static void put32(std::uint8_t* p, std::uint32_t v, bool little) {
        for (int k = 0; k < 4; ++k) p[little ? k : 3 - k] = static_cast<std::uint8_t>(v >> (8 * k));
    }

    // Serializes w with header.stamp = stamp, leaving w unchanged
    static void serialize_stamped(const W& w, Time stamp, WireCodec::Sink sink, void* ctx) {
        std::int32_t sec;
        std::uint32_t nanosec;
        split_stamp(stamp, sec, nanosec);
        static std::once_flag once;
        static StampLayout layout;
        std::call_once(once, [&] { layout = probe(w); });
        if (!layout.patch) {
            W c = w;
            c.header.stamp.sec = sec;
            c.header.stamp.nanosec = nanosec;
            serialize(c, sink, ctx);
            return;
        }
        SerializedBuffer b;
        serialize_into(w, b);
        if (layout.offset + 8 > b.m.buffer_length)
            throw std::runtime_error("fw: header.stamp lies outside the serialized form of " + std::string(type_id<W>()));
        put32(b.m.buffer + layout.offset, static_cast<std::uint32_t>(sec), layout.little);
        put32(b.m.buffer + layout.offset + 4, nanosec, layout.little);
        sink(ctx, b.m.buffer, b.m.buffer_length);
    }

    static void to_cdr(const void* payload, const Time* header_stamp, WireCodec::Sink sink, void* ctx) {
        const T& v = *static_cast<const T*>(payload);
        if constexpr (std::is_same_v<T, W>) {
            if constexpr (has_header_stamp<W>::value) {
                if (header_stamp) return serialize_stamped(v, *header_stamp, sink, ctx);
            }
            serialize(v, sink, ctx);
        } else {
            W w;
            rclcpp::TypeAdapter<T, W>::convert_to_ros_message(v, w);
            if constexpr (has_header_stamp<W>::value) {
                if (header_stamp) split_stamp(*header_stamp, w.header.stamp.sec, w.header.stamp.nanosec);  // a copy already
            }
            serialize(w, sink, ctx);
        }
    }

    static std::shared_ptr<void> from_cdr(const std::uint8_t* data, std::size_t size, Time* header_stamp) {
        rmw_serialized_message_t m = rmw_get_zero_initialized_serialized_message();
        m.buffer = const_cast<std::uint8_t*>(data);  // read only: rmw_deserialize does not write it
        m.buffer_length = size;
        m.buffer_capacity = size;
        m.allocator = rcutils_get_default_allocator();
        auto w = std::make_shared<W>();
        const auto* ts = rosidl_typesupport_cpp::get_message_type_support_handle<W>();
        if (rmw_deserialize(&m, ts, w.get()) != RMW_RET_OK) throw std::runtime_error(rmw_error("deserialize", type_id<W>()));
        rmw_reset_error();
        if constexpr (has_header_stamp<W>::value) {
            if (header_stamp) *header_stamp = join_stamp(w->header.stamp.sec, w->header.stamp.nanosec);
        }
        if constexpr (std::is_same_v<T, W>) {
            return w;
        } else {
            auto t = std::make_shared<T>();
            rclcpp::TypeAdapter<T, W>::convert_to_custom(*w, *t);
            return t;
        }
    }

    // Not named to_yaml: a member of that name would hide the generated function from argument-dependent lookup
    static std::string yaml(const void* payload) {
        if constexpr (std::is_same_v<T, W>) {
            return to_yaml(*static_cast<const W*>(payload), false);  // the generated pkg::msg::to_yaml (ADL)
        } else {
            W w;
            rclcpp::TypeAdapter<T, W>::convert_to_ros_message(*static_cast<const T*>(payload), w);
            return to_yaml(w, false);
        }
    }

    static inline const WireCodec value{&to_cdr, &from_cdr, &Codec::yaml};
};
#endif

#ifdef FW_HAS_WIRE_CODEC
// A view (VIEW, §4.10): converted with the registered function, then serialized; one way only
template <class T>
struct ViewCodec {
    using V = typename TypeName<T>::view_type;

    static void to_cdr(const void* payload, const Time*, WireCodec::Sink sink, void* ctx) {
        V v;
        TypeName<T>::view_fn(*static_cast<const T*>(payload), v);
        Codec<V>::serialize(v, sink, ctx);
    }
    static std::shared_ptr<void> from_cdr(const std::uint8_t*, std::size_t, Time*) {
        throw std::logic_error("fw: a view of " + std::string(type_id<T>()) + " cannot be turned back into it");
    }
    static inline const WireCodec value{&to_cdr, &from_cdr, nullptr};
};
#endif

template <class T>
const WireCodec* view_codec_for() {
#ifdef FW_HAS_WIRE_CODEC
    if constexpr (has_view_type<T>::value) return &ViewCodec<T>::value;
#endif
    return nullptr;
}

template <class T>
const WireCodec* codec_for() {
    if constexpr (has_builtin_wire<T>::value) return TypeName<T>::codec();
#ifdef FW_HAS_WIRE_CODEC
    if constexpr (has_wire_type<T>::value) return &Codec<T>::value;
#endif
    return nullptr;
}

}  // namespace fw::detail
