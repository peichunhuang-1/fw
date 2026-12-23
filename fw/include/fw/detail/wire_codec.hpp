#pragma once

// WireCodec for a port type: CDR of the type's .msg form, written and read by fw (cdr.hpp) or, what fw does not take
// on, by the RMW, with the TypeAdapter conversion for types registered with a .msg form. Generated only in translation
// units that see ROS 2; elsewhere codec_for<T>() is null and the port cannot cross boxes (a load-time error says so).

#include <atomic>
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
#include <rosidl_typesupport_introspection_cpp/identifier.hpp>
#include <rcutils/error_handling.h>

#include "fw/detail/cdr.hpp"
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

// The RMW's own type support of W, looked up once. rmw_serialize / rmw_deserialize take the
// rosidl_typesupport_cpp handle and ask it for the RMW's type support on every call; that handle answers by
// looking the symbol up in the type support library (dlsym, string formatting) each time, which costs about as
// much as serializing a small message. The handle returned here answers the same questions from a cache: the
// first answer for an identifier is kept (it does not change while the process runs), so it works with any RMW.
// "None" is kept too: an RMW asks for the C type support first and falls back to the C++ one, and a miss costs
// an error string each time; it sets its own error when it finds neither.
struct CachedTypeSupport {
    rosidl_message_type_support_t ts;  // first member: the RMW hands &ts back to func
    const rosidl_message_type_support_t* orig = nullptr;
    std::mutex mu;  // inserts only
    std::atomic<int> n{0};
    static constexpr int kMax = 4;
    char ids[kMax][128] = {};
    const rosidl_message_type_support_t* found[kMax] = {};

    static const rosidl_message_type_support_t* lookup(const rosidl_message_type_support_t* h, const char* id) {
        auto* c = reinterpret_cast<CachedTypeSupport*>(const_cast<rosidl_message_type_support_t*>(h));
        const int n = c->n.load(std::memory_order_acquire);
        for (int i = 0; i < n; ++i)
            if (std::strcmp(c->ids[i], id) == 0) return c->found[i];
        const auto* r = c->orig->func(c->orig, id);
        if (!r) rcutils_reset_error();  // the miss's error: the RMW reports its own if it finds none
        std::lock_guard<std::mutex> lk(c->mu);
        const int m = c->n.load(std::memory_order_relaxed);
        for (int i = n; i < m; ++i)  // another thread kept it meanwhile
            if (std::strcmp(c->ids[i], id) == 0) return r;
        if (m < kMax && std::strlen(id) < sizeof c->ids[0]) {
            std::strcpy(c->ids[m], id);
            c->found[m] = r;
            c->n.store(m + 1, std::memory_order_release);
        }
        return r;
    }
};

template <class W>
const rosidl_message_type_support_t* wire_type_support() {
    static CachedTypeSupport* const c = [] {
        auto* c = new CachedTypeSupport;  // never freed: RMW entities may use it until the process ends
        c->orig = rosidl_typesupport_cpp::get_message_type_support_handle<W>();
        c->ts = *c->orig;
        c->ts.func = &CachedTypeSupport::lookup;
        return c;
    }();
    return &c->ts;
}

template <class M, class = void>
struct has_header_stamp : std::false_type {};
template <class M>
struct has_header_stamp<
    M, std::void_t<decltype(std::declval<M&>().header.stamp.sec), decltype(std::declval<M&>().header.stamp.nanosec)>>
    : std::true_type {};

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

// What writes and reads a W; null when that is left to the RMW
template <class W>
const CdrFormat* cdr_format() {
    static const CdrFormat* const format = []() -> const CdrFormat* {  // never freed: threads may use it until the end
        const char* const wire = rmw_get_serialization_format();
        if (!wire || std::strcmp(wire, "cdr") != 0) return nullptr;  // an RMW that sends something else
        const auto* ts = get_message_typesupport_handle(rosidl_typesupport_cpp::get_message_type_support_handle<W>(),
                                                        rosidl_typesupport_introspection_cpp::typesupport_identifier);
        if (ts) return CdrFormat::of(*static_cast<const CdrFormat::Members*>(ts->data)).release();
        rcutils_reset_error();
        return nullptr;
    }();
    return format;
}

template <class T>
struct Codec {
    using W = typename TypeName<T>::wire_type;

    static std::size_t serialize(const W& w, WireCodec::Place place, void* ctx) {
        if (const CdrFormat* format = cdr_format<W>()) {
            const std::size_t n = format->size(&w);
            format->write(&w, place(ctx, n));
            return n;
        }
        SerializedBuffer b;
        if (rmw_serialize(&w, wire_type_support<W>(), &b.m) != RMW_RET_OK)
            throw std::runtime_error(rmw_error("serialize", type_id<W>()));
        rmw_reset_error();  // the RMW may leave the error of a type support it tried first; it succeeded
        return place_bytes(place, ctx, b.m.buffer, b.m.buffer_length);
    }

    // With header.stamp = stamp, leaving w unchanged
    static std::size_t serialize_stamped(const W& w, Time stamp, WireCodec::Place place, void* ctx) {
        std::int32_t sec;
        std::uint32_t nanosec;
        split_stamp(stamp, sec, nanosec);
        const CdrFormat* format = cdr_format<W>();
        if (!format) {
            W c = w;
            c.header.stamp.sec = sec;
            c.header.stamp.nanosec = nanosec;
            return serialize(c, place, ctx);
        }
        const std::size_t n = format->size(&w);
        std::uint8_t* const to = place(ctx, n);
        format->write(&w, to);
        const auto in_message = reinterpret_cast<const char*>(&w.header.stamp.sec) - reinterpret_cast<const char*>(&w);
        std::uint8_t* const at = to + format->position(&w, static_cast<std::size_t>(in_message));
        std::memcpy(at, &sec, sizeof sec);
        std::memcpy(at + sizeof sec, &nanosec, sizeof nanosec);  // the field behind it
        return n;
    }

    static std::size_t to_cdr(const void* payload, const Time* header_stamp, WireCodec::Place place, void* ctx) {
        const T& v = *static_cast<const T*>(payload);
        if constexpr (std::is_same_v<T, W>) {
            if constexpr (has_header_stamp<W>::value) {
                if (header_stamp) return serialize_stamped(v, *header_stamp, place, ctx);
            }
            return serialize(v, place, ctx);
        } else {
            W w;
            rclcpp::TypeAdapter<T, W>::convert_to_ros_message(v, w);
            if constexpr (has_header_stamp<W>::value) {
                if (header_stamp)
                    split_stamp(*header_stamp, w.header.stamp.sec, w.header.stamp.nanosec);  // a copy already
            }
            return serialize(w, place, ctx);
        }
    }

    static std::shared_ptr<W> deserialize(const std::uint8_t* data, std::size_t size) {
        auto w = std::make_shared<W>();
        if (const CdrFormat* format = cdr_format<W>()) {
            if (format->read(data, size, w.get())) return w;
            w = std::make_shared<W>();  // the RMW reads them, or says what is wrong with them
        }
        rmw_serialized_message_t m = rmw_get_zero_initialized_serialized_message();
        m.buffer = const_cast<std::uint8_t*>(data);  // read only: rmw_deserialize does not write it
        m.buffer_length = size;
        m.buffer_capacity = size;
        m.allocator = rcutils_get_default_allocator();
        if (rmw_deserialize(&m, wire_type_support<W>(), w.get()) != RMW_RET_OK)
            throw std::runtime_error(rmw_error("deserialize", type_id<W>()));
        rmw_reset_error();
        return w;
    }

    static std::shared_ptr<void> from_cdr(const std::uint8_t* data, std::size_t size, Time* header_stamp) {
        auto w = deserialize(data, size);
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

    static inline const WireCodec value{&to_cdr, &from_cdr, &Codec::yaml, !std::is_same_v<T, W>};
};
#endif

#ifdef FW_HAS_WIRE_CODEC
// A view (VIEW): converted with the registered function, then serialized; one way only
template <class T>
struct ViewCodec {
    using V = typename TypeName<T>::view_type;

    static std::size_t to_cdr(const void* payload, const Time*, WireCodec::Place place, void* ctx) {
        V v;
        TypeName<T>::view_fn(*static_cast<const T*>(payload), v);
        return Codec<V>::serialize(v, place, ctx);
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
