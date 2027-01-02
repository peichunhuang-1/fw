#pragma once

// Manifest: the registry's content as JSON, one per package, read by the editor and fw_container.
//
//   fw manifest --package <pkg> --source-dir <dir> -o fw_manifest.json <lib.so>...
//
// Ports and handlers refer to each other by name; ports keep their declaration order (handler parameters are
// positional), blocks and types are sorted by name so that the same code always gives the same file. Durations
// are integer nanoseconds (keys end in _ns). Values resolved at load time (an unset queue) are null.

#include <map>
#include <string>
#include <utility>
#include <vector>

#include "fw/registry.hpp"

namespace fw {

inline constexpr int kManifestVersion = 2;

struct ManifestLibrary {
    std::string path;                     // relative to the install prefix: lib/<pkg>/<file>
    std::vector<std::string> blocks;      // the blocks it registers
    std::vector<std::string> validators;  // the file validators it registers (a file resource's validate:)
};

struct ManifestDeclaredType {
    std::string name;
    std::string wire;
    bool stamped = false;
    std::string view;
    std::string cpp;
    std::string file;           // relative to source_dir (e.g. types/motors.hpp)
    std::string public_header;  // installed include path (e.g. <pkg>/types/motors.hpp)
    std::vector<std::string> enum_names;
    bool is_enum = false;
};

// A sub-graph file's interface: what a parent graph connects to, read from the file
struct ManifestSubgraph {
    std::string path;  // relative, as in subgraphs (pkg://<pkg>/<path>)
    std::string description;
    std::vector<std::pair<std::string, std::string>>
        blocks;  // name -> "<kind>: <type>" ("subgraph: <file>" when nested)
    // kind (inputs, outputs, resources, calls, serves, sim) -> port -> the inner block.port(s) it names
    std::map<std::string, std::map<std::string, std::vector<std::string>>> ports;
};

struct ManifestInput {
    std::string package;
    std::string version;       // package version (from package.xml or --version)
    std::string source_dir;    // source files under it are recorded relative to it
    std::string types_target;  // exported CMake target for types (e.g. "<pkg>::types"), empty if none
    std::vector<ManifestLibrary> libraries;
    std::vector<ManifestDeclaredType> declared_types;   // types from headers (including unused ones)
    std::vector<std::string> subgraphs;                 // relative paths installed under share/<pkg>/subgraphs/
    std::vector<ManifestSubgraph> subgraph_interfaces;  // the same files' interfaces (those that read)
    std::vector<std::string> trees;                     // relative paths installed under share/<pkg>/trees/
    std::vector<std::string> graphs;                    // relative paths installed under share/<pkg>/graphs/
    std::string docs_index;  // relative path to docs_index.json (e.g. share/<pkg>/docs/docs_index.json)
};

// The manifest of the given libraries' blocks, which must be in the registry
std::string manifest_json(const ManifestInput& in, const Registry& registry = Registry::instance());
// The built-in blocks as a JSON array; a generic port's type is the variable T
std::string builtin_manifest_json(const Registry& registry = Registry::instance());

}  // namespace fw
