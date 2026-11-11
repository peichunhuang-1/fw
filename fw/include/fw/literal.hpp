#pragma once

// Literals of tree files (§4.13): port literals, blackboard init:, SetBlackboard value and Switch cases are YAML,
// turned into a value of the key's type by its type ID.
//
//   fw/bool, fw/int32, fw/int64, fw/float32, fw/float64, fw/string, FW_ENUM types (by name): literals and Switch variables
//   FW_PARAMS types: literals (a YAML map, decoded like config://), not Switch variables
//   anything else: no literal form; the port is connected to a key

#include <memory>
#include <string>

#include "fw/params.hpp"
#include "fw/registry.hpp"
#include "fw/type_id.hpp"

namespace fw {

struct LiteralForm {
    bool literal = false;   // a tree file can write a value of the type
    bool variable = false;  // a Switch can compare it with its cases
};

// params: the port's FW_PARAMS structure (InputPortDesc::params), null for other types
LiteralForm literal_form(TypeId type, const ParamsSchema* params, const Registry& registry = Registry::instance());

// A new value of the type from YAML; null when it cannot be one, with every reason reported to dec
std::shared_ptr<const void> decode_literal(TypeId type, const ParamsSchema* params, const ParamNode& node,
                                           ParamDecoder& dec, const Registry& registry = Registry::instance());

// Whether two values of a Switch variable type are equal; false for a type that is no variable
bool literal_equal(TypeId type, const void* a, const void* b, const Registry& registry = Registry::instance());

// A value as YAML text (an enum by its name; a FW_PARAMS value as a flow map); empty for a type without a literal form
std::string literal_text(TypeId type, const ParamsSchema* params, const void* value,
                         const Registry& registry = Registry::instance());

}  // namespace fw
