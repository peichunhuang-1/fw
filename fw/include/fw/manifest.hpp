#pragma once

// Manifest (§4.9): the registry's content as JSON, one per package, read by the editor and fw_container.
//
//   fw manifest --package <pkg> --source-dir <dir> -o fw_manifest.json <lib.so>...
//
// Ports and handlers refer to each other by name; ports keep their declaration order (handler parameters are
// positional), blocks and types are sorted by name so that the same code always gives the same file. Durations
// are integer nanoseconds (keys end in _ns). Values resolved at load time (an unset queue) are null.

#include <string>
#include <vector>

#include "fw/registry.hpp"

namespace fw {

inline constexpr int kManifestVersion = 1;

struct ManifestLibrary {
    std::string path;                 // relative to the install prefix: lib/<pkg>/<file>
    std::vector<std::string> blocks;  // the blocks it registers
};

struct ManifestInput {
    std::string package;
    std::string source_dir;  // source files under it are recorded relative to it
    std::vector<ManifestLibrary> libraries;
};

// The manifest of the given libraries' blocks, which must be in the registry
std::string manifest_json(const ManifestInput& in, const Registry& registry = Registry::instance());
// The built-in blocks (§4.6) as a JSON array; a generic port's type is the variable T
std::string builtin_manifest_json(const Registry& registry = Registry::instance());

}  // namespace fw
