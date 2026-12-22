// Doxygen XML + fw registration documentation engine.
//
// Standalone library: depends only on the C++17 standard library and tinyxml2 so fw_docgen can build and generate
// builtin_types.inc before the fw CLI is compiled (zero circular build dependency).
#pragma once

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace fw::doc {

struct DocField {
    std::string name;
    std::string cpp_type;
    std::string default_value;
    std::string ref_cpp;  // resolved C++ type name if referencing a known struct/enum/alias
    std::string description;
    // FW_PARAMS / FW_HARDWARE metadata
    std::string unit;
    std::string range_min;
    std::string range_max;
    std::string key;
    std::string group;
    std::string persist;
    bool apply_immediate = false;
    bool has_default = false;
    bool has_range = false;
};

struct DocEnumValue {
    std::string name;
    std::string value;
    std::string description;
};

struct DocEnum {
    std::string name;
    std::string cpp;
    std::string underlying_type;
    bool strong = true;
    std::string description;
    std::vector<DocEnumValue> values;
};

struct DocMethod {
    std::string name;
    std::string signature;
    std::string return_type;
    std::string description;
};

struct DocAlias {
    std::string name;
    std::string cpp;
    std::string target;
    std::string header;
    std::string description;
};

struct DocParamGroup {
    std::string name;
    std::string persist = "ask";
    bool apply_immediate = false;
};

struct DocType {
    std::string id;            // e.g. "fw/PoseStamped", "ekf_nav::DriveGeometry"
    std::string name;          // short display name, e.g. "PoseStamped"
    std::string package;       // e.g. "fw", "ekf_nav"
    std::string group;         // category / header stem, e.g. "geometry", "sensor", "bt", "params"
    std::string kind;          // primitive | message | type | params | hardware | enum | resource | service
    std::string cpp;           // e.g. "fw::PoseStamped"
    std::string header;        // public include path, e.g. "fw/ros/msgs/geometry.hpp"
    std::string cmake_target;  // e.g. "fw::ros", "fw::ros fw::image", "fw::core"
    std::string ros_package;   // e.g. "geometry_msgs", "sensor_msgs"
    std::string wire;          // e.g. "geometry_msgs/msg/PoseStamped", or empty
    std::string view;          // VIEW ros msg type, or empty
    bool stamped = false;
    bool cross_box = false;
    bool cow = false;
    bool tile = false;
    std::string description;
    std::vector<DocField> fields;
    std::vector<DocEnum> nested_enums;
    std::vector<DocType> nested_types;
    std::vector<DocMethod> methods;
    std::vector<DocParamGroup> param_groups;
    std::vector<DocEnumValue> enum_values;
    std::vector<std::string> used_by;
};

struct DocBlockPort {
    std::string name;
    std::string type;
    std::string role;
};

struct DocBlock {
    std::string name;
    std::string package;
    std::string kind;
    std::string description;
    std::vector<DocBlockPort> inputs;
    std::vector<DocBlockPort> outputs;
    std::vector<DocBlockPort> resources;
    std::vector<DocBlockPort> calls;
    std::vector<DocBlockPort> serves;
};

struct DocIndex {
    int schema_version = 1;
    std::string package;
    std::string version;
    std::string fw_version;
    std::vector<DocType> types;
    std::vector<DocAlias> aliases;
    std::vector<DocBlock> blocks;
    // The sub-graphs and trees the package installs, as a graph names them: pkg://<package>/<path>
    std::vector<std::string> subgraphs;
    std::vector<std::string> trees;
};

struct HeaderInput {
    std::filesystem::path abs_path;
    std::string rel_header;  // include path shown in docs (e.g. "fw/ros/msgs/geometry.hpp", "types/motors.hpp")
    std::string group;       // logical group (e.g. "geometry", "types", "params")
    bool include_unregistered = false;  // when true, also document top-level structs/services without FW_* macro
};

struct BuildOptions {
    std::string package;
    std::string version;
    std::string fw_version;
    std::vector<HeaderInput> headers;
    std::vector<std::filesystem::path> support_headers;  // parsed by Doxygen for type refs, not emitted as top-level
    std::vector<std::string> predefined_macros;
    std::optional<std::filesystem::path> manifest_json;  // optional fw_manifest.json for semantic fusion
    bool add_fw_primitives = false;
    std::string doxygen_bin;  // defaults to FW_DOXYGEN_EXECUTABLE or "doxygen"
};

// Check whether doxygen is executable; returns version string if available.
std::optional<std::string> probe_doxygen(const std::string& doxygen_bin = {});

// Run Doxygen XML + registration macro extraction (+ optional manifest fusion) to build a DocIndex.
bool build_doc_index(const BuildOptions& opts, DocIndex& out, std::string& error);

// Convenience: build the official built-in fw DocIndex from <include_dir>/fw/**.
bool build_builtin_doc_index(const std::filesystem::path& include_dir, const std::string& fw_version,
                             DocIndex& out, std::string& error, const std::string& doxygen_bin = {});

// Convenience: build a user project's DocIndex from <project_root>/{types,params}/**/*.hpp + optional manifest.
bool build_project_doc_index(const std::filesystem::path& project_root, const std::string& package_name,
                             const std::string& version, const std::string& fw_version,
                             const std::optional<std::filesystem::path>& manifest_json, DocIndex& out,
                             std::string& error, const std::string& doxygen_bin = {});

// JSON serialization / deserialization (docs_index.json, Schema v1).
std::string to_json(const DocIndex& idx);
bool parse_index_json(const std::string& json_text, DocIndex& out, std::string& error);
bool load_index_file(const std::filesystem::path& path, DocIndex& out, std::string& error);

// Write file only if content differs (preserves mtime for incremental builds).
bool write_if_changed(const std::filesystem::path& path, const std::string& content, std::string& error);

// Generate fw_generated/builtin_types.inc (SSOT for fw_messages() in scaffold.cpp & types.cpp).
bool write_builtin_types_inc(const DocIndex& idx, const std::filesystem::path& out_path, std::string& error);

// Output generators: ROS Message Wiki style Markdown, offline searchable HTML, and JSON.
bool write_markdown_wiki(const DocIndex& idx, const std::filesystem::path& out_dir, std::string& error);
bool write_html_wiki(const DocIndex& idx, const std::filesystem::path& out_dir, std::string& error);
bool write_all_docs(const DocIndex& idx, const std::filesystem::path& out_dir, const std::string& format,
                    std::string& error);

// Lookup & CLI formatters for `fw docs show`.
std::string type_slug(const std::string& id);
const DocType* find_type(const DocIndex& idx, const std::string& query);
std::string format_compact_definition(const DocIndex& idx, const DocType& t, bool markdown_links = false);
std::string format_expanded_definition(const DocIndex& idx, const DocType& t);
std::string format_type_text(const DocIndex& idx, const DocType& t, bool expand);
std::string format_type_json(const DocIndex& idx, const DocType& t, bool expand);

}  // namespace fw::doc
