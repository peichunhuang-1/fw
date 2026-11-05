#pragma once

// Parameter files (§4.8): YAML -> ParamNode, the URI fragment (#/a/b, JSON Pointer) and a canonical text to tell
// whether a value changed. yaml-cpp stays here, out of fw_core.

#include <string>
#include <string_view>

#include "fw/params.hpp"

namespace fw {

// Parses YAML text; throws std::runtime_error("<file>:<line>:<col>: <message>") on a syntax error. An empty
// document is a null node.
ParamNode parse_param_yaml(const std::string& text, const std::string& file);
// Reads and parses a file; throws std::runtime_error when it cannot be read or parsed
ParamNode load_param_file(const std::string& path);

// The node a JSON Pointer ("" or "/a/b/0", with ~0 / ~1 escapes) refers to; null with `error` set when it does not
// exist
const ParamNode* param_pointer(const ParamNode& root, std::string_view pointer, std::string& error);

// The node's content as canonical flow text (positions and styles left out): equal text, equal value
std::string param_canonical(const ParamNode& n);

// Sets the node at a JSON Pointer (maps are added on the way; a list element must exist); throws when it cannot
void param_set(ParamNode& root, const std::string& pointer, ParamNode value);

// The node as YAML flow text, as a user would write it ("612.5", "[1, 2]", "{k1: 1}", "\"text\"")
std::string param_flow(const ParamNode& n);

// Registers the built-in config:// source (§4.8; it lives here, with the YAML reader). Reading a graph file does it;
// a program that builds its GraphSpec in code calls it before creating containers. Calling it again does nothing.
void register_config_source();

}  // namespace fw
