#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace fw {

// Stable type ID (§4.5). Port type checks and type-erased casts compare these, never typeid.
// Compared by string content, so they stay consistent across separately dlopen'ed .so files.
using TypeId = std::string_view;

// Unregistered types have registered = false. FW_REGISTER_TYPE provides specializations;
// .msg types get one from rosidl traits in M2 (the second parameter is reserved for enable_if).
template <class T, class = void>
struct TypeName {
    static constexpr bool registered = false;
};

template <class T>
constexpr TypeId type_id() {
    static_assert(TypeName<T>::registered,
                  "fw: type has no stable type ID; add FW_REGISTER_TYPE(T, \"pkg/Name\") at global scope (§4.5)");
    return TypeName<T>::value;
}

}  // namespace fw

// Must be used at global namespace scope.
#define FW_REGISTER_TYPE(T, name)                          \
    namespace fw {                                         \
    template <>                                            \
    struct TypeName<T, void> {                             \
        static constexpr bool registered = true;           \
        static constexpr ::fw::TypeId value = name;        \
    };                                                     \
    }

// Built-in numeric types (§4.6 basic operations)
FW_REGISTER_TYPE(bool, "fw/bool")
FW_REGISTER_TYPE(std::int32_t, "fw/int32")
FW_REGISTER_TYPE(std::int64_t, "fw/int64")
FW_REGISTER_TYPE(float, "fw/float32")
FW_REGISTER_TYPE(double, "fw/float64")
FW_REGISTER_TYPE(std::string, "fw/string")
