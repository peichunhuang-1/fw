#pragma once

// Parameter structures (§4.8): FW_PARAMS declares a struct's YAML form. It validates the YAML (unknown keys, missing
// fields, types, RANGE), builds the editor's form (manifest) and carries the persistence rules (GROUP, PERSIST).
//
//   struct CameraParams { double fx, fy; std::array<double, 3> t; bool draw = false; };
//   FW_PARAMS(CameraParams,
//       GROUP("intrinsic", PERSIST(ask), FIELD(fx, RANGE(0, 5000)), FIELD(fy, RANGE(0, 5000))),
//       GROUP("debug", PERSIST(never), FIELD(draw, DEFAULT(false), DESC("draw the features"))),
//       FIELD(t));                                     // outside a GROUP: the default group, PERSIST(ask)
//
// Used at global namespace scope, like FW_REGISTER_TYPE (it also gives the type its ID). FIELD(member, ...) takes
// DEFAULT(v), RANGE(lo, hi) (numbers, element-wise for arrays), DESC("text") and KEY("yaml_key"). Field types:
// numbers, bool, std::string, std::array, std::vector and other FW_PARAMS structs. A field without DEFAULT must be
// in the YAML; a YAML key that is no field is an error. A nested structure's own GROUPs do not apply: its fields
// belong to the group of the field that holds it.
//
// FW_HARDWARE (plan isaac-sim D10) declares a robot's hardware the algorithm needs, in its own names and units:
//
//   struct DriveGeometry { double wheel_radius = 0; double track = 0; };
//   FW_HARDWARE(DriveGeometry, FIELD(wheel_radius, UNIT("m"), DESC("wheel radius")), FIELD(track, UNIT("m")))
//
// Its values come only from the robot (robot://<robot>/hardware, from robot.yaml's hardware:), filled in field by
// field and converted to each field's UNIT: so a field has no DEFAULT, a number names its UNIT (fw/units.hpp), and
// there are no GROUP, RANGE or nested structures.

#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <vector>

#include "fw/detail/pp.hpp"
#include "fw/type_id.hpp"

namespace fw {

// A parsed YAML document (or a part of it), as the framework hands it to a structure's decoder. Positions are
// 1-based; 0 when unknown.
struct ParamNode {
    enum class Kind { null, scalar, sequence, map };
    Kind kind = Kind::null;
    std::string scalar;
    bool quoted = false;           // a quoted scalar is a string: numbers and bools must be plain
    std::vector<ParamNode> items;  // sequence; map values, in the order of keys
    struct Key {
        std::string name;
        int line = 0, column = 0;
    };
    std::vector<Key> keys;  // map
    int line = 0, column = 0;
};

// Lines at or past this one come from a second file merged in (a sub-graph instance's config overrides, plan
// 2026-12-07 §1.3 B): line - kParamSecondFileLine in ParamDecoder's second file
inline constexpr int kParamSecondFileLine = 1 << 29;

// Collects every error of one decode: "<file>:<line>:<col>: <path>: <message>"
class ParamDecoder {
public:
    explicit ParamDecoder(std::string file, std::string second_file = {})
        : file_(std::move(file)), second_file_(std::move(second_file)) {}
    void error(const ParamNode& at, const std::string& message);
    void error_at(int line, int column, const std::string& message);
    // The YAML path of what is being decoded, for the messages ("/intrinsic/fx")
    void push(const std::string& key) { path_.push_back(key); }
    void pop() { path_.pop_back(); }
    const std::vector<std::string>& errors() const { return errors_; }

private:
    std::string file_, second_file_;
    std::vector<std::string> path_;
    std::vector<std::string> errors_;
};

enum class Persist { ask, never };

struct ParamGroupInfo {
    std::string name;  // empty: the default group
    Persist persist = Persist::ask;
    bool apply_immediate = false;  // APPLY(immediate)
};

struct ParamsSchema;

// One field, as the manifest and the editor see it
struct ParamFieldInfo {
    std::string key;
    std::string group;
    std::string type;                         // int64, float64, bool, string, float64[3], float64[], or a structure
    std::optional<std::string> default_text;  // DEFAULT, as YAML flow text
    std::optional<double> min, max;           // RANGE
    std::string desc;
    std::string unit;                         // FW_HARDWARE: UNIT("m"); empty for other fields
    const ParamsSchema* nested = nullptr;     // a FW_PARAMS structure
};

struct ParamsSchema {
    TypeId type;
    bool hardware = false;  // FW_HARDWARE: its values come from the robot only (plan isaac-sim D10)
    std::vector<ParamGroupInfo> groups;
    std::vector<ParamFieldInfo> fields;
    // A new value from a YAML map; null when the decoder collected errors
    std::shared_ptr<void> (*decode)(const ParamNode&, ParamDecoder&) = nullptr;
    // A value as YAML flow text ({kp: 1.5, ki: 0.5}): what an algorithm proposes, compared and kept as pending (§4.8)
    std::string (*text)(const void*) = nullptr;
};

template <class T>
struct ParamsTraits {
    static constexpr bool declared = false;
};

namespace detail {

// "did you mean": the closest candidate within an edit distance of 2, or empty
std::string closest_name(const std::string& key, const std::vector<std::string>& candidates);

template <class T>
struct is_std_array : std::false_type {};
template <class T, std::size_t N>
struct is_std_array<std::array<T, N>> : std::true_type {};
template <class T>
struct is_std_vector : std::false_type {};
template <class T, class A>
struct is_std_vector<std::vector<T, A>> : std::true_type {};

// The element type of a list field, else the type itself (RANGE checks)
template <class F, class = void>
struct param_elem {
    using type = F;
};
template <class F>
struct param_elem<F, std::enable_if_t<is_std_array<F>::value || is_std_vector<F>::value>> {
    using type = typename F::value_type;
};

template <class F>
constexpr bool param_number = std::is_arithmetic_v<F> && !std::is_same_v<F, bool> && !std::is_same_v<F, char>;

template <class F>
constexpr bool param_scalar = param_number<F> || std::is_same_v<F, bool> || std::is_same_v<F, std::string>;

template <class F, class = void>
struct param_type : std::false_type {};
template <class F>
struct param_type<F, std::enable_if_t<param_scalar<F>>> : std::true_type {};
template <class F>
struct param_type<F, std::enable_if_t<ParamsTraits<F>::declared>> : std::true_type {};
template <class E, std::size_t N>
struct param_type<std::array<E, N>> : param_type<E> {};
template <class E, class A>
struct param_type<std::vector<E, A>> : param_type<E> {};

// Scalars: parsed from the YAML text in the core (strict: the whole text, within the type's range)
bool parse_param(const std::string& s, bool& v);
bool parse_param(const std::string& s, std::int64_t& v);
bool parse_param(const std::string& s, std::uint64_t& v);
bool parse_param(const std::string& s, double& v);
std::string param_text(double v);

template <class F>
std::string type_name_of() {
    if constexpr (std::is_same_v<F, bool>) return "bool";
    else if constexpr (std::is_same_v<F, std::string>) return "string";
    else if constexpr (std::is_floating_point_v<F>) return "float" + std::to_string(sizeof(F) * 8);
    else if constexpr (std::is_integral_v<F>) return (std::is_signed_v<F> ? "int" : "uint") + std::to_string(sizeof(F) * 8);
    else if constexpr (is_std_array<F>::value)
        return type_name_of<typename F::value_type>() + "[" + std::to_string(std::tuple_size<F>::value) + "]";
    else if constexpr (is_std_vector<F>::value) return type_name_of<typename F::value_type>() + "[]";
    else return std::string(type_id<F>());
}

struct Range {
    double min, max;
};

template <class F>
bool decode_param(const ParamNode& n, F& v, ParamDecoder& dec, const std::optional<Range>& range);

template <class F>
bool decode_scalar(const ParamNode& n, F& v, ParamDecoder& dec, const std::optional<Range>& range) {
    if (n.kind != ParamNode::Kind::scalar) {
        dec.error(n, "expected " + type_name_of<F>() + ", got a " +
                         (n.kind == ParamNode::Kind::map ? "map" : n.kind == ParamNode::Kind::sequence ? "list" : "null"));
        return false;
    }
    if constexpr (std::is_same_v<F, std::string>) {
        v = n.scalar;
        return true;
    } else if (n.quoted) {
        dec.error(n, "expected " + type_name_of<F>() + ", got the string \"" + n.scalar + "\" (remove the quotes)");
        return false;
    } else if constexpr (std::is_same_v<F, bool>) {
        if (parse_param(n.scalar, v)) return true;
        dec.error(n, "expected bool (true / false), got '" + n.scalar + "'");
        return false;
    } else {
        using W = std::conditional_t<std::is_floating_point_v<F>, double,
                                     std::conditional_t<std::is_signed_v<F>, std::int64_t, std::uint64_t>>;
        W w{};
        bool ok = parse_param(n.scalar, w);
        if constexpr (std::is_integral_v<F>)
            ok = ok && w >= static_cast<W>(std::numeric_limits<F>::min()) && w <= static_cast<W>(std::numeric_limits<F>::max());
        else if constexpr (std::is_same_v<F, float>)
            ok = ok && (!std::isfinite(w) || std::fabs(w) <= static_cast<double>(std::numeric_limits<float>::max()));
        if (!ok) {
            dec.error(n, "expected " + type_name_of<F>() + ", got '" + n.scalar + "'");
            return false;
        }
        if (range && !(static_cast<double>(w) >= range->min && static_cast<double>(w) <= range->max)) {
            dec.error(n, n.scalar + " is outside RANGE(" + param_text(range->min) + ", " + param_text(range->max) + ")");
            return false;
        }
        v = static_cast<F>(w);
        return true;
    }
}

template <class S>
bool decode_struct(const ParamNode& n, S& v, ParamDecoder& dec);

template <class F>
bool decode_param(const ParamNode& n, F& v, ParamDecoder& dec, const std::optional<Range>& range) {
    if constexpr (param_scalar<F>) {
        return decode_scalar(n, v, dec, range);
    } else if constexpr (is_std_array<F>::value || is_std_vector<F>::value) {
        if (n.kind != ParamNode::Kind::sequence) {
            dec.error(n, "expected a list (" + type_name_of<F>() + ")");
            return false;
        }
        if constexpr (is_std_array<F>::value) {
            if (n.items.size() != std::tuple_size<F>::value) {
                dec.error(n, "expected " + std::to_string(std::tuple_size<F>::value) + " elements (" + type_name_of<F>() +
                                 "), got " + std::to_string(n.items.size()));
                return false;
            }
        } else {
            v.assign(n.items.size(), typename F::value_type{});
        }
        bool ok = true;
        for (std::size_t i = 0; i < n.items.size(); ++i) {
            dec.push(std::to_string(i));
            ok = decode_param(n.items[i], v[i], dec, range) && ok;
            dec.pop();
        }
        return ok;
    } else {
        return decode_struct(n, v, dec);
    }
}

// The YAML flow text of a value (DEFAULT in the manifest; YAML write-back, M4 S3)
template <class F>
std::string to_param_text(const F& v);

template <class S>
std::string struct_text(const S& v);

template <class F>
std::string to_param_text(const F& v) {
    if constexpr (std::is_same_v<F, std::string>) {
        std::string q = "\"";
        for (char c : v) q += (c == '"' || c == '\\') ? std::string("\\") + c : std::string(1, c);
        return q + "\"";
    } else if constexpr (std::is_same_v<F, bool>) {
        return v ? "true" : "false";
    } else if constexpr (std::is_floating_point_v<F>) {
        return param_text(static_cast<double>(v));
    } else if constexpr (std::is_integral_v<F>) {
        return std::to_string(v);
    } else if constexpr (is_std_array<F>::value || is_std_vector<F>::value) {
        std::string s = "[";
        for (std::size_t i = 0; i < v.size(); ++i) s += (i ? ", " : "") + to_param_text(v[i]);
        return s + "]";
    } else {
        return struct_text(v);
    }
}

// ---- FW_PARAMS building blocks ----
struct PersistOpt {
    Persist value;
};
struct ApplyOpt {
    bool immediate;
};
struct DescOpt {
    const char* text;
};
struct KeyOpt {
    const char* name;
};
struct UnitOpt {
    const char* name;
};
template <class Set>
struct DefaultOpt {
    Set set;  // assigns the default to a field: [](auto& f) { f = value; }
};
template <class Set>
DefaultOpt<Set> default_opt(Set s) {
    return {s};
}

template <class Acc, class... Opts>
struct FieldSpec {
    const char* member;
    Acc acc;
    std::tuple<Opts...> opts;
};
template <class Acc, class... Opts>
FieldSpec<Acc, Opts...> param_field(const char* member, Acc acc, Opts... opts) {
    return {member, acc, std::tuple<Opts...>(opts...)};
}

template <class... Items>
struct GroupSpec {
    const char* name;
    std::tuple<Items...> items;  // PersistOpt / ApplyOpt / FieldSpec
};
template <class... Items>
GroupSpec<Items...> param_group(const char* name, Items... items) {
    return {name, std::tuple<Items...>(items...)};
}

template <class T>
struct FieldOps {
    ParamFieldInfo info;
    std::optional<Range> range;
    std::function<void(T&)> set_default;  // empty: required
    std::function<bool(const ParamNode&, T&, ParamDecoder&)> decode;
    std::function<std::string(const T&)> text;
};

template <class T>
struct ParamsDef {
    ParamsSchema schema;
    std::vector<FieldOps<T>> fields;
};

template <class X>
struct is_default_opt : std::false_type {};
template <class S>
struct is_default_opt<DefaultOpt<S>> : std::true_type {};

template <class T, class F, class Acc>
void apply_field_opt(FieldOps<T>& op, const Acc&, const DescOpt& x) {
    op.info.desc = x.text;
}
template <class T, class F, class Acc>
void apply_field_opt(FieldOps<T>& op, const Acc&, const KeyOpt& x) {
    op.info.key = x.name;
}
template <class T, class F, class Acc>
void apply_field_opt(FieldOps<T>& op, const Acc&, const UnitOpt& x) {
    op.info.unit = x.name;
}
template <class T, class F, class Acc>
void apply_field_opt(FieldOps<T>& op, const Acc&, const Range& x) {
    static_assert(param_number<typename param_elem<F>::type>, "fw: RANGE applies to numbers (and lists of numbers)");
    op.range = x;
    op.info.min = x.min;
    op.info.max = x.max;
}
template <class T, class F, class Acc, class Set>
void apply_field_opt(FieldOps<T>& op, const Acc& acc, const DefaultOpt<Set>& x) {
    static_assert(std::is_invocable_v<const Set&, F&>, "fw: DEFAULT(v) must be assignable to the field");
    const Set set = x.set;
    op.set_default = [acc, set](T& t) { set(acc(t)); };
    F probe{};
    set(probe);
    op.info.default_text = to_param_text(probe);
}

template <class T, class Acc, class... Opts>
void add_field(ParamsDef<T>& d, const std::string& group, const FieldSpec<Acc, Opts...>& f) {
    using F = std::remove_reference_t<decltype(f.acc(std::declval<T&>()))>;
    static_assert(param_type<F>::value,
                  "fw: a FW_PARAMS field is a number, bool, std::string, std::array, std::vector or another FW_PARAMS "
                  "structure (§4.8)");
    FieldOps<T> op;
    op.info.key = f.member;
    op.info.group = group;
    op.info.type = type_name_of<F>();
    if constexpr (ParamsTraits<F>::declared) op.info.nested = &ParamsTraits<F>::def().schema;
    auto acc = f.acc;
    // Plain function templates, not nested generic lambdas: GCC 11 has an internal error on those
    std::apply([&](const auto&... o) { (apply_field_opt<T, F>(op, acc, o), ...); }, f.opts);
    auto range = op.range;
    op.decode = [acc, range](const ParamNode& n, T& t, ParamDecoder& dec) { return decode_param(n, acc(t), dec, range); };
    op.text = [acc](const T& t) { return to_param_text(acc(t)); };
    d.fields.push_back(std::move(op));
}

template <class T, class Acc, class... Opts>
void add_item(ParamsDef<T>& d, const FieldSpec<Acc, Opts...>& f) {
    if (d.schema.groups.empty() || !d.schema.groups.front().name.empty())
        d.schema.groups.insert(d.schema.groups.begin(), ParamGroupInfo{});
    add_field(d, std::string(), f);
}

inline void group_opt(ParamGroupInfo& g, const PersistOpt& x) { g.persist = x.value; }
inline void group_opt(ParamGroupInfo& g, const ApplyOpt& x) { g.apply_immediate = x.immediate; }
template <class X>
void group_opt(ParamGroupInfo&, const X&) {}  // a FIELD: below

template <class T>
void group_field(ParamsDef<T>&, const std::string&, const PersistOpt&) {}
template <class T>
void group_field(ParamsDef<T>&, const std::string&, const ApplyOpt&) {}
template <class T, class Acc, class... Opts>
void group_field(ParamsDef<T>& d, const std::string& group, const FieldSpec<Acc, Opts...>& f) {
    add_field(d, group, f);
}

template <class T, class... Items>
void add_item(ParamsDef<T>& d, const GroupSpec<Items...>& g) {
    ParamGroupInfo info;
    info.name = g.name;
    std::apply([&](const auto&... it) { (group_opt(info, it), ...); }, g.items);
    d.schema.groups.push_back(info);
    std::apply([&](const auto&... it) { (group_field(d, info.name, it), ...); }, g.items);
}

void check_params_def(const ParamsSchema& s);  // duplicate keys or groups: a registry error (registration never throws)

template <class T, class... Items>
ParamsDef<T> params_def(TypeId type, const Items&... items) {
    static_assert(std::is_default_constructible_v<T>, "fw: a FW_PARAMS structure must be default constructible");
    ParamsDef<T> d;
    d.schema.type = type;
    (add_item(d, items), ...);
    for (const auto& f : d.fields) d.schema.fields.push_back(f.info);
    d.schema.decode = [](const ParamNode& n, ParamDecoder& dec) -> std::shared_ptr<void> {
        auto v = std::make_shared<T>();
        if (!decode_struct(n, *v, dec)) return nullptr;
        return v;
    };
    d.schema.text = [](const void* v) { return struct_text(*static_cast<const T*>(v)); };
    check_params_def(d.schema);
    return d;
}

// FW_HARDWARE: FIELDs only, none with DEFAULT or RANGE, a number with its UNIT, no nested structure
template <class X>
struct is_unit_opt : std::false_type {};
template <>
struct is_unit_opt<UnitOpt> : std::true_type {};
template <class X>
struct is_range_opt : std::false_type {};
template <>
struct is_range_opt<Range> : std::true_type {};

template <class T, class Acc, class... Opts>
void add_hardware_item(ParamsDef<T>& d, const FieldSpec<Acc, Opts...>& f) {
    using F = std::remove_reference_t<decltype(f.acc(std::declval<T&>()))>;
    using E = typename param_elem<F>::type;
    static_assert(!(is_default_opt<Opts>::value || ...),
                  "fw: a FW_HARDWARE field has no DEFAULT: its value comes from the robot (robot.yaml hardware:)");
    static_assert(!(is_range_opt<Opts>::value || ...), "fw: a FW_HARDWARE field has no RANGE: the robot's value is what it is");
    static_assert(param_scalar<E>, "fw: a FW_HARDWARE field is a number, bool, std::string or a list of numbers");
    static_assert(!param_number<E> || (is_unit_opt<Opts>::value || ...),
                  "fw: a number field of FW_HARDWARE names its unit: FIELD(x, UNIT(\"m\")) (fw/units.hpp)");
    static_assert(param_number<E> || !(is_unit_opt<Opts>::value || ...), "fw: UNIT applies to numbers, not to a bool or a string");
    add_item(d, f);
}
template <class T, class... Items>
void add_hardware_item(ParamsDef<T>&, const GroupSpec<Items...>&) {
    static_assert(sizeof...(Items) < 0, "fw: FW_HARDWARE takes FIELDs only: no GROUP (it is never persisted or set)");
}

void check_hardware_def(const ParamsSchema& s);  // an unknown UNIT: a registry error

template <class T, class... Items>
ParamsDef<T> hardware_def(TypeId type, const Items&... items) {
    static_assert(std::is_default_constructible_v<T>, "fw: a FW_HARDWARE structure must be default constructible");
    ParamsDef<T> d;
    d.schema.type = type;
    d.schema.hardware = true;
    (add_hardware_item(d, items), ...);
    for (const auto& f : d.fields) d.schema.fields.push_back(f.info);
    d.schema.decode = [](const ParamNode& n, ParamDecoder& dec) -> std::shared_ptr<void> {
        auto v = std::make_shared<T>();
        if (!decode_struct(n, *v, dec)) return nullptr;
        return v;
    };
    d.schema.text = [](const void* v) { return struct_text(*static_cast<const T*>(v)); };
    check_params_def(d.schema);
    check_hardware_def(d.schema);
    return d;
}

template <class S>
bool decode_struct(const ParamNode& n, S& v, ParamDecoder& dec) {
    const auto& def = ParamsTraits<S>::def();
    if (n.kind == ParamNode::Kind::scalar || n.kind == ParamNode::Kind::sequence) {
        dec.error(n, std::string("expected a map (") + std::string(def.schema.type) + ")");
        return false;
    }
    bool ok = true;
    std::vector<char> seen(def.fields.size(), 0);
    std::vector<std::string> names;
    for (const auto& f : def.fields) names.push_back(f.info.key);
    for (std::size_t i = 0; i < n.keys.size(); ++i) {
        const auto& k = n.keys[i];
        std::size_t j = 0;
        while (j < def.fields.size() && def.fields[j].info.key != k.name) ++j;
        if (j == def.fields.size()) {
            const auto hint = closest_name(k.name, names);
            dec.error_at(k.line, k.column, "unknown key '" + k.name + "' in " + std::string(def.schema.type) +
                                               (hint.empty() ? "" : " (did you mean '" + hint + "'?)"));
            ok = false;
            continue;
        }
        if (seen[j]) {
            dec.error_at(k.line, k.column, "duplicate key '" + k.name + "'");
            ok = false;
            continue;
        }
        seen[j] = 1;
        dec.push(k.name);
        ok = def.fields[j].decode(n.items[i], v, dec) && ok;
        dec.pop();
    }
    for (std::size_t j = 0; j < def.fields.size(); ++j) {
        if (seen[j]) continue;
        if (def.fields[j].set_default) {
            def.fields[j].set_default(v);
        } else {
            dec.error(n, "missing '" + def.fields[j].info.key + "' (" + def.fields[j].info.type + ", no DEFAULT)");
            ok = false;
        }
    }
    return ok;
}

template <class S>
std::string struct_text(const S& v) {
    std::string s = "{";
    bool first = true;
    for (const auto& f : ParamsTraits<S>::def().fields) {
        s += (first ? "" : ", ") + f.info.key + ": " + f.text(v);
        first = false;
    }
    return s + "}";
}

}  // namespace detail

// The schema of a FW_PARAMS structure (manifest, load-time decoding)
template <class T>
const ParamsSchema& params_schema() {
    static_assert(ParamsTraits<T>::declared, "fw: declare the structure with FW_PARAMS(T, ...) (§4.8)");
    return ParamsTraits<T>::def().schema;
}

}  // namespace fw

// ---- FW_PARAMS ----
#define FW_PARAMS(T, ...)                                                                              \
    namespace fw {                                                                                     \
    template <>                                                                                        \
    struct TypeName<T, void> {                                                                         \
        static constexpr bool registered = true;                                                       \
        static constexpr ::fw::TypeId id() { return #T; }                                              \
        static constexpr ::fw::TypeId cpp() { return #T; }                                             \
        static constexpr ::fw::TypeId file() { return __FILE__; }                                      \
    };                                                                                                 \
    template <>                                                                                        \
    struct ParamsTraits<T> {                                                                           \
        static constexpr bool declared = true;                                                         \
        static const ::fw::detail::ParamsDef<T>& def() {                                               \
            static const ::fw::detail::ParamsDef<T> d =                                                \
                ::fw::detail::params_def<T>(#T __VA_OPT__(, FW_PP1_MAP(FW_DETAIL_PARAM_ITEM, __VA_ARGS__))); \
            return d;                                                                                  \
        }                                                                                              \
    };                                                                                                 \
    }

// ---- FW_HARDWARE (plan isaac-sim D10): as FW_PARAMS, its values from the robot only ----
#define FW_HARDWARE(T, ...)                                                                            \
    namespace fw {                                                                                     \
    template <>                                                                                        \
    struct TypeName<T, void> {                                                                         \
        static constexpr bool registered = true;                                                       \
        static constexpr ::fw::TypeId id() { return #T; }                                              \
        static constexpr ::fw::TypeId cpp() { return #T; }                                             \
        static constexpr ::fw::TypeId file() { return __FILE__; }                                      \
    };                                                                                                 \
    template <>                                                                                        \
    struct ParamsTraits<T> {                                                                           \
        static constexpr bool declared = true;                                                         \
        static const ::fw::detail::ParamsDef<T>& def() {                                               \
            static const ::fw::detail::ParamsDef<T> d =                                                \
                ::fw::detail::hardware_def<T>(#T __VA_OPT__(, FW_PP1_MAP(FW_DETAIL_PARAM_ITEM, __VA_ARGS__))); \
            return d;                                                                                  \
        }                                                                                              \
    };                                                                                                 \
    }

#define FW_DETAIL_PARAM_ITEM(x) FW_PARAM_ITEM_##x
#define FW_PARAM_ITEM_GROUP(name, ...) \
    ::fw::detail::param_group(name __VA_OPT__(, FW_PP2_MAP(FW_DETAIL_PARAM_GROUP_ITEM, __VA_ARGS__)))
#define FW_PARAM_ITEM_FIELD(m, ...) FW_DETAIL_PARAM_FIELD(m __VA_OPT__(, __VA_ARGS__))

#define FW_DETAIL_PARAM_GROUP_ITEM(x) FW_PARAM_GROUP_##x
#define FW_PARAM_GROUP_PERSIST(k) ::fw::detail::PersistOpt{::fw::Persist::k}
#define FW_PARAM_GROUP_APPLY(k) ::fw::detail::ApplyOpt{FW_PARAM_APPLY_##k}
#define FW_PARAM_APPLY_immediate true
#define FW_PARAM_GROUP_FIELD(m, ...) FW_DETAIL_PARAM_FIELD(m __VA_OPT__(, __VA_ARGS__))

#define FW_DETAIL_PARAM_FIELD(m, ...)                                                  \
    ::fw::detail::param_field(#m, [](auto& o) -> auto& { return o.m; }                 \
                              __VA_OPT__(, FW_PP3_MAP(FW_DETAIL_PARAM_FIELD_OPT, __VA_ARGS__)))
#define FW_DETAIL_PARAM_FIELD_OPT(x) FW_PARAM_FIELD_##x
#define FW_PARAM_FIELD_DEFAULT(...) ::fw::detail::default_opt([](auto& f) { f = __VA_ARGS__; })
#define FW_PARAM_FIELD_RANGE(lo, hi) ::fw::detail::Range{static_cast<double>(lo), static_cast<double>(hi)}
#define FW_PARAM_FIELD_DESC(s) ::fw::detail::DescOpt{s}
#define FW_PARAM_FIELD_KEY(s) ::fw::detail::KeyOpt{s}
#define FW_PARAM_FIELD_UNIT(s) ::fw::detail::UnitOpt{s}
