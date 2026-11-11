#include "fw/literal.hpp"

#include <cstdint>
#include <vector>

namespace fw {
namespace {

enum class Builtin { none, boolean, int32, int64, float32, float64, string };

Builtin builtin_of(TypeId t) {
    if (t == type_id<bool>()) return Builtin::boolean;
    if (t == type_id<std::int32_t>()) return Builtin::int32;
    if (t == type_id<std::int64_t>()) return Builtin::int64;
    if (t == type_id<float>()) return Builtin::float32;
    if (t == type_id<double>()) return Builtin::float64;
    if (t == type_id<std::string>()) return Builtin::string;
    return Builtin::none;
}

template <class F>
std::shared_ptr<const void> decode_as(const ParamNode& n, ParamDecoder& dec) {
    F v{};
    if (!detail::decode_scalar(n, v, dec, std::nullopt)) return nullptr;
    return std::make_shared<F>(std::move(v));
}

template <class F>
bool equal_as(const void* a, const void* b) {
    return *static_cast<const F*>(a) == *static_cast<const F*>(b);
}

std::string enum_names(const EnumDesc& e) {
    std::string s;
    for (const auto& [name, v] : e.values) s += (s.empty() ? "" : ", ") + name;
    return s;
}

}  // namespace

LiteralForm literal_form(TypeId type, const ParamsSchema* params, const Registry& registry) {
    if (builtin_of(type) != Builtin::none || registry.find_enum(type)) return {true, true};
    if (params && params->type == type && params->decode) return {true, false};
    return {};
}

std::shared_ptr<const void> decode_literal(TypeId type, const ParamsSchema* params, const ParamNode& n,
                                           ParamDecoder& dec, const Registry& registry) {
    switch (builtin_of(type)) {
        case Builtin::boolean: return decode_as<bool>(n, dec);
        case Builtin::int32: return decode_as<std::int32_t>(n, dec);
        case Builtin::int64: return decode_as<std::int64_t>(n, dec);
        case Builtin::float32: return decode_as<float>(n, dec);
        case Builtin::float64: return decode_as<double>(n, dec);
        case Builtin::string: return decode_as<std::string>(n, dec);
        case Builtin::none: break;
    }
    if (const auto* e = registry.find_enum(type)) {
        if (n.kind != ParamNode::Kind::scalar) {
            dec.error(n, "expected a name of " + std::string(type) + " (" + enum_names(*e) + ")");
            return nullptr;
        }
        std::vector<std::string> names;
        for (const auto& [name, v] : e->values) {
            if (name == n.scalar) return e->make(v);
            names.push_back(name);
        }
        std::string msg = "'" + n.scalar + "' is not a name of " + std::string(type) + " (" + enum_names(*e) + ")";
        if (auto c = detail::closest_name(n.scalar, names); !c.empty()) msg += "; did you mean '" + c + "'?";
        dec.error(n, msg);
        return nullptr;
    }
    if (params && params->type == type && params->decode) return params->decode(n, dec);
    dec.error(n, "type " + std::string(type) + " has no literal form; connect the port to a key (§4.13)");
    return nullptr;
}

bool literal_equal(TypeId type, const void* a, const void* b, const Registry& registry) {
    if (!a || !b) return false;
    switch (builtin_of(type)) {
        case Builtin::boolean: return equal_as<bool>(a, b);
        case Builtin::int32: return equal_as<std::int32_t>(a, b);
        case Builtin::int64: return equal_as<std::int64_t>(a, b);
        case Builtin::float32: return equal_as<float>(a, b);
        case Builtin::float64: return equal_as<double>(a, b);
        case Builtin::string: return equal_as<std::string>(a, b);
        case Builtin::none: break;
    }
    if (const auto* e = registry.find_enum(type)) return e->value(a) == e->value(b);
    return false;
}

std::string literal_text(TypeId type, const ParamsSchema* params, const void* v, const Registry& registry) {
    if (!v) return {};
    switch (builtin_of(type)) {
        case Builtin::boolean: return *static_cast<const bool*>(v) ? "true" : "false";
        case Builtin::int32: return std::to_string(*static_cast<const std::int32_t*>(v));
        case Builtin::int64: return std::to_string(*static_cast<const std::int64_t*>(v));
        case Builtin::float32: return detail::param_text(*static_cast<const float*>(v));
        case Builtin::float64: return detail::param_text(*static_cast<const double*>(v));
        case Builtin::string: return *static_cast<const std::string*>(v);
        case Builtin::none: break;
    }
    if (const auto* e = registry.find_enum(type)) {
        const auto x = e->value(v);
        for (const auto& [name, val] : e->values)
            if (val == x) return name;
        return std::to_string(x);  // a value the enum's FW_ENUM does not name
    }
    if (params && params->type == type && params->text) return params->text(v);
    return {};
}

}  // namespace fw
