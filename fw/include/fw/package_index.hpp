#pragma once

// Finding block libraries: packages built with fw_add_blocks() register the ament index
// resource fw_blocks and install share/<pkg>/fw_manifest.json. The prefixes come from AMENT_PREFIX_PATH (set by
// sourcing install/setup.bash); the first prefix that has a package wins, as in ament.

#include <map>
#include <optional>
#include <string>
#include <vector>

#include "fw/container.hpp"

namespace fw {

struct ShadowedPackage {
    std::string package;
    std::string prefix;
    std::string version;
    std::string manifest_path;
    std::string abi_status;  // "ok", "mismatch", "unknown"
};

struct PackageManifest {
    std::string package;
    std::string prefix;
    std::string manifest_path;
    std::string json;  // the manifest as installed
    int manifest_version = 1;
    std::string version;                 // package version (manifest v2)
    std::string abi_status = "unknown";  // "ok", "mismatch", "unknown"
    std::string abi_detail;              // non-empty when mismatch
    std::string cmake_package;
    std::string cmake_types_target;
    std::map<std::string, std::string> blocks;      // block -> absolute library path
    std::map<std::string, std::string> plugins;     // filesystem plugin prefix -> absolute library path
    std::map<std::string, std::string> validators;  // file validator -> absolute library path
    std::vector<std::string> subgraphs;             // relative paths under share/<pkg>/subgraphs/
    std::vector<std::string> trees;                 // relative paths under share/<pkg>/trees/
    std::vector<std::string> graphs;                // relative paths under share/<pkg>/graphs/
    std::string docs_index;                         // absolute path to docs_index.json if present
    std::size_t type_count = 0;
    std::vector<ShadowedPackage> shadowed;  // lower-priority prefixes that also contain this package
};

struct PackageIndex {
    std::vector<std::string> prefixes;  // searched, in order
    std::vector<PackageManifest> packages;
    std::vector<std::string> errors;  // unreadable manifests, a block name in two packages
};

// prefixes: colon-separated; unset reads AMENT_PREFIX_PATH
PackageIndex read_package_index(const std::string* prefixes = nullptr);

// Resolve a cross-package asset URI `pkg://<pkg>/<rel>` to an absolute path under
// `<prefix>/share/<pkg>/<asset_dir>/<rel>`. asset_dir is e.g. "trees" or "subgraphs". Returns nullopt and populates
// `error` if invalid or not found.
std::optional<std::string> resolve_pkg_uri(const PackageIndex& index, const std::string& uri,
                                           const std::string& asset_dir, std::string& error);

// All packages' manifests as one JSON document: {"fw_manifest": 1, "packages": [...]}
std::string merged_manifest(const PackageIndex& index);

// Loads the libraries of every block type the graph uses, of the filesystem plugins its URI connections name and of the
// validators its file resources name (the whole graph: the load-time checks need them all), and checks that each
// registered the blocks its manifest lists. Returns the errors.
std::vector<std::string> load_graph_libraries(const PackageIndex& index, const GraphSpec& graph);
// The same errors, naming the blocks of a missing type (for fw check --json)
std::vector<Diagnostic> load_graph_libraries_located(const PackageIndex& index, const GraphSpec& graph);

}  // namespace fw
