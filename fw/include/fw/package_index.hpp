#pragma once

// Finding block libraries (§5 project structure): packages built with fw_add_blocks() register the ament index
// resource fw_blocks and install share/<pkg>/fw_manifest.json. The prefixes come from AMENT_PREFIX_PATH (set by
// sourcing install/setup.bash); the first prefix that has a package wins, as in ament.

#include <map>
#include <string>
#include <vector>

#include "fw/container.hpp"

namespace fw {

struct PackageManifest {
    std::string package;
    std::string prefix;
    std::string manifest_path;
    std::string json;                           // the manifest as installed
    std::map<std::string, std::string> blocks;  // block -> absolute library path
    std::map<std::string, std::string> plugins; // filesystem plugin prefix -> absolute library path (§4.8)
};

struct PackageIndex {
    std::vector<std::string> prefixes;  // searched, in order
    std::vector<PackageManifest> packages;
    std::vector<std::string> errors;    // unreadable manifests, a block name in two packages
};

// prefixes: colon-separated; unset reads AMENT_PREFIX_PATH
PackageIndex read_package_index(const std::string* prefixes = nullptr);

// All packages' manifests as one JSON document: {"fw_manifest": 1, "packages": [...]}
std::string merged_manifest(const PackageIndex& index);

// Loads the libraries of every block type the graph uses, and of the filesystem plugins its URI connections name
// (the whole graph: the load-time checks need them all), and checks that each registered the blocks its manifest
// lists. Returns the errors.
std::vector<std::string> load_graph_libraries(const PackageIndex& index, const GraphSpec& graph);
// The same errors, naming the blocks of a missing type (for fw check --json)
std::vector<Diagnostic> load_graph_libraries_located(const PackageIndex& index, const GraphSpec& graph);

}  // namespace fw
