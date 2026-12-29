// How fw reads JSON: nlohmann/json, and nothing else. Strict JSON only: no comments, no trailing commas, no single
// quotes (what yaml-cpp, which read some of it before, let through). Include this in .cpp files only: fw's installed
// headers stay free of it (CMakeLists.txt, FW_JSON_TARGET).
//
// The reads never throw unless they say so: a member that is missing, or of another type, is the default given. The
// need_ ones throw std::runtime_error naming the member, for a message that cannot be read without it.
#pragma once

#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

// No implicit conversions: `if (j)` or `std::string s = j` would compile and throw when it runs. Set here, the one
// include of nlohmann in fw, so that every file sees the same json; over what nlohmann's CMake target defines (it
// gives JSON_USE_IMPLICIT_CONVERSIONS=1 to whatever links it)
#undef JSON_USE_IMPLICIT_CONVERSIONS
#define JSON_USE_IMPLICIT_CONVERSIONS 0
#include <nlohmann/json.hpp>

namespace fw::internal {

// Its objects keep their names in the order the text gives them, as yaml-cpp, which read fw's JSON before, did: a
// message is shown, and the first of two problems reported, as it was written. So == is order-sensitive on objects:
// a comparison by meaning says so itself (spec_apply.cpp, same_meaning)
// (ordered_json of 3.10.5 finds a name by std::string only: the reads below make one)
using Json = nlohmann::ordered_json;

// The text as JSON; none, and why in `why`, when it is not
inline std::optional<Json> parse_json(std::string_view text, std::string* why = nullptr) {
    try {
        return Json::parse(text);
    } catch (const Json::parse_error& e) {
        if (why) *why = e.what();
        return std::nullopt;
    }
}

// The member `key` of an object; null when `j` is not an object or has no such member (never inserts one)
inline const Json& member(const Json& j, std::string_view key) {
    static const Json none;
    if (!j.is_object()) return none;
    const auto it = j.find(std::string(key));
    return it == j.end() ? none : *it;
}

// The member `key` when the object has it (null included); nullptr when it has not, or `j` is not an object. For a
// reader that tells a member left out from one given as null
inline const Json* find_member(const Json& j, std::string_view key) {
    if (!j.is_object()) return nullptr;
    const auto it = j.find(std::string(key));
    return it == j.end() ? nullptr : &*it;
}

// The array member `key` to iterate; an empty array when it is missing or not an array (iterating an object would
// give its values, which no caller means)
inline const Json& list_of(const Json& j, std::string_view key) {
    static const Json empty = Json::array();
    const Json& v = member(j, key);
    return v.is_array() ? v : empty;
}

inline std::string str_or(const Json& j, std::string_view key, std::string def = {}) {
    const Json& v = member(j, key);
    return v.is_string() ? v.get<std::string>() : def;
}
inline bool bool_or(const Json& j, std::string_view key, bool def = false) {
    const Json& v = member(j, key);
    return v.is_boolean() ? v.get<bool>() : def;
}
// Whether v is a number N holds: for an integer type a whole number within its range (not 1.5, not -1 for an
// unsigned one, which get<N>() would cut or wrap); for a floating one any number
template <class N>
bool fits(const Json& v) {
    if constexpr (std::is_integral_v<N> && !std::is_same_v<N, bool>) {
        if (v.is_number_unsigned())
            return v.get<std::uint64_t>() <= static_cast<std::uint64_t>(std::numeric_limits<N>::max());
        if (!v.is_number_integer()) return false;
        const auto x = v.get<std::int64_t>();
        if constexpr (std::is_signed_v<N>)
            return x >= static_cast<std::int64_t>(std::numeric_limits<N>::min()) &&
                   x <= static_cast<std::int64_t>(std::numeric_limits<N>::max());
        else
            return x >= 0;
    } else {
        static_assert(std::is_floating_point_v<N>, "a number is read as an integer or a floating type");
        return v.is_number();
    }
}
// A number as N; another type, or one N cannot hold (fits), is the default
template <class N>
N num_or(const Json& j, std::string_view key, N def = N{}) {
    const Json& v = member(j, key);
    return fits<N>(v) ? v.get<N>() : def;
}
// The strings of an array member, others in it left out
inline std::vector<std::string> strings_of(const Json& j, std::string_view key) {
    std::vector<std::string> out;
    for (const auto& s : list_of(j, key))
        if (s.is_string()) out.push_back(s.get<std::string>());
    return out;
}

// Whether the object has the member at all (null included)
inline bool has(const Json& j, std::string_view key) { return j.is_object() && j.find(std::string(key)) != j.end(); }

// The member, of any type: throws when there is none
inline const Json& need(const Json& j, std::string_view key) {
    if (!has(j, key)) throw std::runtime_error("'" + std::string(key) + "' is missing");
    return *j.find(std::string(key));
}
inline bool need_bool(const Json& j, std::string_view key) {
    const Json& v = member(j, key);
    if (!v.is_boolean()) throw std::runtime_error("'" + std::string(key) + "' is missing or not true or false");
    return v.get<bool>();
}
inline const std::string& need_str(const Json& j, std::string_view key) {
    const Json& v = member(j, key);
    if (!v.is_string()) throw std::runtime_error("'" + std::string(key) + "' is missing or not a string");
    return v.get_ref<const std::string&>();
}
template <class N>
N need_num(const Json& j, std::string_view key) {
    const Json& v = member(j, key);
    if (!fits<N>(v))
        throw std::runtime_error("'" + std::string(key) + "' is missing or not " +
                                 (std::is_integral_v<N> ? "a whole number of its range" : "a number"));
    return v.get<N>();
}
// A string as it is; a number, true or false as JSON writes it; anything else (null, an array, an object) empty. For
// a member compared with a text, as a protocol's version
inline std::string text_of(const Json& j, std::string_view key) {
    const Json& v = member(j, key);
    if (v.is_string()) return v.get<std::string>();
    return v.is_number() || v.is_boolean() ? v.dump() : std::string();
}

}  // namespace fw::internal
