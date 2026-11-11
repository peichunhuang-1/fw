#include "fw/package_index.hpp"
#include "fw/tree_file.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <set>
#include <sstream>

#include <yaml-cpp/yaml.h>

#include "fw/loader.hpp"
#include "fw/manifest.hpp"
#include "fw/registry.hpp"
#include "tree_nodes.hpp"

namespace fw {
namespace {

namespace fs = std::filesystem;

std::string read_file(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

}  // namespace

PackageIndex read_package_index(const std::string* prefixes) {
    PackageIndex idx;
    std::string list;
    if (prefixes) list = *prefixes;
    else if (const char* env = std::getenv("AMENT_PREFIX_PATH")) list = env;
    std::stringstream ss(list);
    for (std::string p; std::getline(ss, p, ':');)
        if (!p.empty()) idx.prefixes.push_back(p);

    std::set<std::string> seen_packages;
    std::map<std::string, std::string> block_owner;  // block -> package
    std::map<std::string, std::string> prefix_owner; // filesystem plugin prefix -> package
    for (const auto& prefix : idx.prefixes) {
        const fs::path dir = fs::path(prefix) / "share" / "ament_index" / "resource_index" / "fw_blocks";
        std::error_code ec;
        if (!fs::is_directory(dir, ec)) continue;
        std::vector<std::string> names;
        for (const auto& e : fs::directory_iterator(dir, ec)) names.push_back(e.path().filename().string());
        std::sort(names.begin(), names.end());
        for (const auto& pkg : names) {
            if (!seen_packages.insert(pkg).second) continue;  // an earlier prefix (an overlay) has it
            PackageManifest pm;
            pm.package = pkg;
            pm.prefix = prefix;
            pm.manifest_path = (fs::path(prefix) / "share" / pkg / "fw_manifest.json").string();
            pm.json = read_file(pm.manifest_path);
            try {
                const YAML::Node m = YAML::Load(pm.json);
                if (!m.IsMap() || !m["libraries"] || !m["libraries"].IsSequence())
                    throw std::runtime_error("not an fw manifest");
                for (const auto& lib : m["libraries"]) {
                    const std::string path = (fs::path(prefix) / lib["path"].as<std::string>()).string();
                    for (const auto& b : lib["blocks"]) {
                        const std::string name = b.as<std::string>();
                        pm.blocks[name] = path;
                        auto [it, fresh] = block_owner.emplace(name, pkg);
                        if (!fresh)
                            idx.errors.push_back("block '" + name + "' is registered by two packages, '" + it->second +
                                                 "' and '" + pkg + "'; block names must be unique");
                    }
                }
                if (m["blocks"] && m["blocks"].IsSequence())
                    for (const auto& b : m["blocks"]) {
                        if (!b["kind"] || b["kind"].as<std::string>() != "fs_plugin" || !b["prefix"] || !b["prefix"].IsScalar())
                            continue;
                        const std::string prefix = b["prefix"].as<std::string>(), name = b["name"].as<std::string>();
                        if (auto lib = pm.blocks.find(name); lib != pm.blocks.end()) pm.plugins[prefix] = lib->second;
                        auto [it, fresh] = prefix_owner.emplace(prefix, pkg);
                        if (!fresh && it->second != pkg)
                            idx.errors.push_back("filesystem plugin prefix " + prefix + ":// is declared by two packages, '" +
                                                 it->second + "' and '" + pkg + "'");
                    }
            } catch (const std::exception& e) {
                idx.errors.push_back("package '" + pkg + "': cannot read its manifest " + pm.manifest_path + " (" +
                                     e.what() + "); rebuild the package");
                continue;
            }
            idx.packages.push_back(std::move(pm));
        }
    }
    return idx;
}

namespace {

// The built-in tree nodes (§4.13), for the tree editor's palette and property panel. Names are identifiers: no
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
    std::function<bool(const TreeNode&, const std::string&)> has_leaf = [&](const TreeNode& n, const std::string& type) {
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
    // Behavior blocks (§4.13): the BT algorithms of their trees and SubTrees, not the tree file itself
    std::function<void(const TreeNode&)> leaves = [&](const TreeNode& n) {
        if (!n.builtin && !n.kind.empty()) types.insert(n.kind);
        if (n.subtree) leaves(n.subtree->root);
        for (const auto& c : n.children) leaves(c);
    };
    for (const auto& b : graph.blocks) {
        if (b.tree) leaves(b.tree->root);
        else if (b.kind != "tree") types.insert(b.type);
    }
    // URI connections (§4.8): the library of each prefix's plugin; an unknown prefix is reported with the graph
    const auto known = Registry::instance().prefixes();
    for (const auto& e : graph.edges)
        for (const std::string* end : {&e.from, &e.to}) {  // from: a source; to: a write (§4.8)
            const auto sep = end->find("://");
            if (sep == std::string::npos) continue;
            const std::string prefix = end->substr(0, sep);
            if (std::find(known.begin(), known.end(), prefix) != known.end()) continue;  // built in, or loaded
            for (const auto& p : index.packages)
                if (auto it = p.plugins.find(prefix); it != p.plugins.end()) by_library[it->second];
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
                      (searched.empty() ? "no fw packages; source install/setup.bash" : searched) + ")", type);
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
                error("'" + lib + "' does not register block '" + type +
                          "' although its package's manifest lists it; the manifest is out of date, rebuild the package", type);
    }
    return errors;
}

std::vector<std::string> load_graph_libraries(const PackageIndex& index, const GraphSpec& graph) {
    std::vector<std::string> errors;
    for (const auto& d : load_graph_libraries_located(index, graph)) errors.push_back(d.message);
    return errors;
}

}  // namespace fw
