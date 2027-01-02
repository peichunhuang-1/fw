#include "fw/package_index.hpp"
#include "fw/tree_file.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <set>
#include <sstream>

#include "fw/data_file.hpp"
#include "fw/loader.hpp"
#include "fw/manifest.hpp"
#include "fw/registry.hpp"
#include "json.hpp"
#include "text.hpp"
#include "tree_nodes.hpp"

namespace fw {
namespace {

namespace fs = std::filesystem;
using internal::Json;
using internal::list_of;
using internal::member;
using internal::need_str;
using internal::num_or;
using internal::str_or;
using internal::strings_of;

void check_manifest_abi(const Json& m, std::string& status, std::string& detail) {
    const Json& abi = member(m, "abi");
    if (!abi.is_object()) {
        status = "unknown";
        return;
    }
    const long long ver = num_or<long long>(abi, "version", -1);
    const std::string arch = str_or(abi, "arch"), comp = str_or(abi, "compiler");
    if (ver == static_cast<long long>(kAbiTag.version) && arch == kAbiTag.arch && comp == kAbiTag.compiler) {
        status = "ok";
        return;
    }
    status = "mismatch";
    detail = "manifest ABI (" + std::to_string(ver) + "/" + arch + "/" + comp + ") != current fw ABI (" +
             std::to_string(kAbiTag.version) + "/" + kAbiTag.arch + "/" + kAbiTag.compiler + ")";
}

}  // namespace

PackageIndex read_package_index(const std::string* prefixes) {
    PackageIndex idx;
    if (!prefixes) {
        idx.prefixes = internal::ament_prefixes();
    } else {
        for (auto& p : internal::split(*prefixes, ':'))
            if (!p.empty()) idx.prefixes.push_back(std::move(p));
    }

    std::map<std::string, std::size_t> pkg_index;     // package -> index in idx.packages
    std::map<std::string, std::string> block_owner;   // block -> package
    std::map<std::string, std::string> prefix_owner;  // filesystem plugin prefix -> package
    for (const auto& prefix : idx.prefixes) {
        const fs::path dir = fs::path(prefix) / "share" / "ament_index" / "resource_index" / "fw_blocks";
        std::error_code ec;
        if (!fs::is_directory(dir, ec)) continue;
        std::vector<std::string> names;
        for (const auto& e : fs::directory_iterator(dir, ec)) names.push_back(e.path().filename().string());
        std::sort(names.begin(), names.end());
        for (const auto& pkg : names) {
            const std::string mf_path = (fs::path(prefix) / "share" / pkg / "fw_manifest.json").string();
            if (auto seen_it = pkg_index.find(pkg); seen_it != pkg_index.end()) {
                // Record shadowed package entry for observability (`fw packages`)
                ShadowedPackage sh;
                sh.package = pkg;
                sh.prefix = prefix;
                sh.manifest_path = mf_path;
                sh.abi_status = "unknown";
                std::string raw;
                if (internal::read_text(mf_path, raw)) {
                    if (const auto sm = internal::parse_json(raw); sm && sm->is_object()) {
                        sh.version = str_or(*sm, "version");
                        std::string detail;
                        check_manifest_abi(*sm, sh.abi_status, detail);
                    }
                }
                idx.packages[seen_it->second].shadowed.push_back(std::move(sh));
                continue;
            }
            PackageManifest pm;
            pm.package = pkg;
            pm.prefix = prefix;
            pm.manifest_path = mf_path;
            internal::read_text(pm.manifest_path, pm.json);  // not there: empty, an error below
            try {
                std::string why;
                const auto parsed = internal::parse_json(pm.json, &why);
                if (!parsed) throw std::runtime_error("not JSON: " + why);
                const Json& m = *parsed;
                if (!member(m, "libraries").is_array()) throw std::runtime_error("not an fw manifest");
                pm.manifest_version = num_or<int>(m, "fw_manifest", 1);
                pm.version = str_or(m, "version");
                check_manifest_abi(m, pm.abi_status, pm.abi_detail);
                const Json& cmake = member(m, "cmake");
                pm.cmake_package = str_or(cmake, "package");
                pm.cmake_types_target = str_or(cmake, "types_target");
                if (member(m, "types").is_array()) pm.type_count = member(m, "types").size();
                for (auto& s : strings_of(m, "subgraphs")) pm.subgraphs.push_back(std::move(s));
                for (auto& s : strings_of(m, "trees")) pm.trees.push_back(std::move(s));
                for (auto& s : strings_of(m, "graphs")) pm.graphs.push_back(std::move(s));
                if (const Json& index = member(member(m, "docs"), "index"); index.is_string()) {
                    const fs::path dp = fs::path(prefix) / index.get<std::string>();
                    if (fs::is_regular_file(dp, ec)) pm.docs_index = dp.string();
                } else {
                    const fs::path dp = fs::path(prefix) / "share" / pkg / "docs" / "docs_index.json";
                    if (fs::is_regular_file(dp, ec)) pm.docs_index = dp.string();
                }
                for (const auto& lib : list_of(m, "libraries")) {
                    const std::string path = (fs::path(prefix) / need_str(lib, "path")).string();
                    for (const auto& v : strings_of(lib, "validators")) pm.validators[v] = path;
                    for (const auto& b : list_of(lib, "blocks")) {
                        if (!b.is_string()) throw std::runtime_error("a library's blocks are not names");
                        const std::string name = b.get<std::string>();
                        pm.blocks[name] = path;
                        auto [it, fresh] = block_owner.emplace(name, pkg);
                        if (!fresh)
                            idx.errors.push_back("block '" + name + "' is registered by two packages, '" + it->second +
                                                 "' and '" + pkg + "'; block names must be unique");
                    }
                }
                for (const auto& b : list_of(m, "blocks")) {
                    if (str_or(b, "kind") != "fs_plugin" || !member(b, "prefix").is_string()) continue;
                    const std::string plug_prefix = need_str(b, "prefix"), name = need_str(b, "name");
                    if (auto lib = pm.blocks.find(name); lib != pm.blocks.end()) pm.plugins[plug_prefix] = lib->second;
                    auto [it, fresh] = prefix_owner.emplace(plug_prefix, pkg);
                    if (!fresh && it->second != pkg)
                        idx.errors.push_back("filesystem plugin prefix " + plug_prefix +
                                             ":// is declared by two packages, '" + it->second + "' and '" + pkg + "'");
                }
            } catch (const std::exception& e) {
                idx.errors.push_back("package '" + pkg + "': cannot read its manifest " + pm.manifest_path + " (" +
                                     e.what() + "); rebuild the package");
                continue;
            }
            pkg_index[pkg] = idx.packages.size();
            idx.packages.push_back(std::move(pm));
        }
    }
    return idx;
}

std::optional<std::string> resolve_pkg_uri(const PackageIndex& index, const std::string& uri,
                                           const std::string& asset_dir, std::string& error) {
    if (uri.rfind("pkg://", 0) != 0) {
        error = "not a pkg:// URI";
        return std::nullopt;
    }
    const std::string rest = uri.substr(6);
    const auto slash = rest.find('/');
    if (slash == std::string::npos || slash == 0 || slash + 1 >= rest.size()) {
        error = "invalid pkg:// URI '" + uri + "' (expected pkg://<package>/<relative-path>)";
        return std::nullopt;
    }
    const std::string pkg = rest.substr(0, slash);
    const std::string rel = rest.substr(slash + 1);
    if (rel.front() == '/' || rel.find("..") != std::string::npos || rel.find('\\') != std::string::npos) {
        error = "invalid path in '" + uri + "' (must be relative, without '..')";
        return std::nullopt;
    }
    std::error_code ec;
    // 1. Check discovered fw packages first (respects AMENT_PREFIX_PATH overlay priority)
    for (const auto& p : index.packages) {
        if (p.package != pkg) continue;
        const fs::path cand = fs::path(p.prefix) / "share" / pkg / asset_dir / rel;
        if (fs::is_regular_file(cand, ec)) return cand.lexically_normal().string();
        // Fallback: graphs/<rel> for packages that installed directly under graphs/
        const fs::path fb = fs::path(p.prefix) / "share" / pkg / "graphs" / rel;
        if (fs::is_regular_file(fb, ec)) return fb.lexically_normal().string();
        error = "asset '" + rel + "' not found in package '" + pkg + "' (looked in " + cand.string() + ")";
        return std::nullopt;
    }
    // 2. Fallback: scan AMENT_PREFIX_PATH directly in case it is a pure asset/tree/subgraph package without blocks
    for (const auto& prefix : index.prefixes) {
        const fs::path cand = fs::path(prefix) / "share" / pkg / asset_dir / rel;
        if (fs::is_regular_file(cand, ec)) return cand.lexically_normal().string();
        const fs::path fb = fs::path(prefix) / "share" / pkg / "graphs" / rel;
        if (fs::is_regular_file(fb, ec)) return fb.lexically_normal().string();
    }
    error = "package '" + pkg + "' not found on AMENT_PREFIX_PATH (for '" + uri + "')";
    return std::nullopt;
}

namespace {

// The built-in tree nodes, for the tree editor's palette and property panel. Names are identifiers: no
// escaping needed.
std::string bt_builtins_json() {
    std::string out = "[";
    bool first = true;
    for (const auto& b : internal::builtins()) {
        const auto lim = internal::child_limits(b);
        out += std::string(first ? "\n    " : ",\n    ") + "{\"kind\": \"" + b.kind + "\", \"class\": \"" +
               internal::node_class_name(b.cls) + "\", \"children\": {\"min\": " + std::to_string(lim.min) +
               ", \"max\": " + std::to_string(lim.max) + "}, \"params\": [";
        first = false;
        for (std::size_t i = 0; i < b.params.size(); ++i) {
            const auto info = internal::param_info(b.params[i]);
            out += std::string(i ? ", " : "") + "{\"name\": \"" + b.params[i] + "\", \"form\": \"" +
                   internal::param_form_name(info.form) + "\", \"required\": " + (info.required ? "true" : "false") +
                   ", \"default\": \"" + info.def + "\"}";
        }
        out += "]}";
    }
    return out + "\n  ]";
}

}  // namespace

std::string merged_manifest(const PackageIndex& index) {
    std::string out = "{\n  \"fw_manifest\": 1,\n  \"packages\": [";
    for (std::size_t i = 0; i < index.packages.size(); ++i) {
        std::string j = index.packages[i].json;
        while (!j.empty() && (j.back() == '\n' || j.back() == ' ')) j.pop_back();
        out += (i ? ",\n" : "\n") + j;
    }
    std::string builtin = builtin_manifest_json();
    while (!builtin.empty() && builtin.back() == '\n') builtin.pop_back();
    out += "\n  ],\n  \"builtin\": " + builtin + ",\n  \"bt_builtins\": " + bt_builtins_json() + "\n}\n";
    return out;
}

std::vector<Diagnostic> load_graph_libraries_located(const PackageIndex& index, const GraphSpec& graph) {
    std::vector<Diagnostic> errors;
    std::function<bool(const TreeNode&, const std::string&)> has_leaf = [&](const TreeNode& n,
                                                                            const std::string& type) {
        if (!n.builtin && n.kind == type) return true;
        if (n.subtree && has_leaf(n.subtree->root, type)) return true;
        for (const auto& c : n.children)
            if (has_leaf(c, type)) return true;
        return false;
    };
    auto error = [&](const std::string& message, const std::string& type = {}) {
        Where where;
        if (!type.empty())
            for (const auto& b : graph.blocks)
                if (b.tree ? has_leaf(b.tree->root, type) : b.type == type) where.blocks.push_back(b.name);
        errors.push_back({Severity::error, message, std::move(where)});
    };
    std::map<std::string, std::vector<std::string>> by_library;  // library -> blocks the graph needs from it
    std::set<std::string> types;
    // Behavior blocks: the BT algorithms of their trees and SubTrees, not the tree file itself
    std::function<void(const TreeNode&)> leaves = [&](const TreeNode& n) {
        if (!n.builtin && !n.kind.empty()) types.insert(n.kind);
        if (n.subtree) leaves(n.subtree->root);
        for (const auto& c : n.children) leaves(c);
    };
    for (const auto& b : graph.blocks) {
        if (b.tree) leaves(b.tree->root);
        else if (b.kind != "tree" && !b.type.empty()) types.insert(b.type);  // empty: only in the simulated world
    }
    // URI connections: the library of each prefix's plugin; an unknown prefix is reported with the graph
    const auto known = Registry::instance().prefixes();
    for (const auto& e : graph.edges)
        for (const std::string* end : {&e.from, &e.to}) {  // from: a source; to: a write
            const auto sep = end->find("://");
            if (sep == std::string::npos) continue;
            const std::string prefix = end->substr(0, sep);
            if (std::find(known.begin(), known.end(), prefix) != known.end()) continue;  // built in, or loaded
            for (const auto& p : index.packages)
                if (auto it = p.plugins.find(prefix); it != p.plugins.end()) by_library[it->second];
        }
    // The function a file resource names to check its backups; an unknown one is reported with the graph
    for (const auto& [box, spec] : graph.boxes)
        for (const auto& [name, r] : spec.resources) {
            if (r.validate.empty() || data::file_validator_known(r.validate)) continue;
            for (const auto& p : index.packages)
                if (auto it = p.validators.find(r.validate); it != p.validators.end()) by_library[it->second];
        }
    for (const auto& type : types) {
        if (Registry::instance().find(type)) continue;  // linked in (built-in or already loaded)
        std::string lib;
        for (const auto& p : index.packages)
            if (auto it = p.blocks.find(type); it != p.blocks.end()) lib = it->second;
        if (lib.empty()) {
            std::string searched;
            for (const auto& p : index.packages) searched += (searched.empty() ? "" : ", ") + p.package;
            error("block type '" + type + "' is in no package's manifest (searched: " +
                      (searched.empty() ? "no fw packages; source install/setup.bash" : searched) + ")",
                  type);
            continue;
        }
        by_library[lib].push_back(type);
    }
    for (const auto& [lib, needed] : by_library) {
        const auto r = load_library(lib);
        for (const auto& e : r.errors) error(e);
        if (!r.ok) continue;
        for (const auto& type : needed)
            if (!Registry::instance().find(type))
                error(
                    "'" + lib + "' does not register block '" + type +
                        "' although its package's manifest lists it; the manifest is out of date, rebuild the package",
                    type);
    }
    return errors;
}

std::vector<std::string> load_graph_libraries(const PackageIndex& index, const GraphSpec& graph) {
    std::vector<std::string> errors;
    for (const auto& d : load_graph_libraries_located(index, graph)) errors.push_back(d.message);
    return errors;
}

}  // namespace fw
