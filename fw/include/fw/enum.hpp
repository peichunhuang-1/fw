#pragma once

// FW_ENUM: an enum class with names a tree file can write (blackboard init:, port literals, SetBlackboard,
// Switch cases). It also gives the type its ID, like FW_REGISTER_TYPE.
//
//   namespace slam { enum class TrackState { NOT_INITIALIZED, OK, RECENTLY_LOST, LOST }; }
//   FW_ENUM(slam::TrackState, "slam/TrackState", NOT_INITIALIZED, OK, RECENTLY_LOST, LOST)
//
// Used at global namespace scope. An enum type is an in-process type (no .msg form): it cannot cross process boxes.
// Up to 24 names; each name is one value and each value has one name.

#include <cstdint>
#include <memory>
#include <type_traits>
#include <utility>
#include <vector>

#include "fw/detail/pp.hpp"
#include "fw/registry.hpp"
#include "fw/type_id.hpp"

namespace fw::detail {

template <class E>
inline constexpr bool is_scoped_enum = std::is_enum_v<E> && !std::is_convertible_v<E, std::underlying_type_t<E>>;

template <class E>
std::shared_ptr<void> enum_make(std::int64_t v) {
    return std::make_shared<E>(static_cast<E>(v));
}
template <class E>
std::int64_t enum_value(const void* p) {
    return static_cast<std::int64_t>(*static_cast<const E*>(p));
}

template <class E>
bool register_enum(std::vector<std::pair<std::string, std::int64_t>> values) {
    static_assert(is_scoped_enum<E>, "fw: FW_ENUM takes an enum class");
    EnumDesc d;
    d.type = type_id<E>();
    d.values = std::move(values);
    d.make = &enum_make<E>;
    d.value = &enum_value<E>;
    Registry::instance().add_enum(std::move(d));
    return true;
}

}  // namespace fw::detail

#define FW_DETAIL_ENUM_ENTRY(n) \
    std::pair<std::string, std::int64_t> { #n, static_cast<std::int64_t>(fw_enum_type::n) }

#define FW_ENUM(T, name, ...)                                                                              \
    static_assert(::fw::detail::is_scoped_enum<T>, "fw: FW_ENUM takes an enum class");                     \
    FW_REGISTER_TYPE(T, name)                                                                              \
    namespace {                                                                                            \
    const bool FW_PP_CAT(fw_registered_enum_, __LINE__) = [] {                                             \
        using fw_enum_type = T;                                                                            \
        return ::fw::detail::register_enum<fw_enum_type>({FW_PP1_MAP(FW_DETAIL_ENUM_ENTRY, __VA_ARGS__)}); \
    }();                                                                                                   \
    }
