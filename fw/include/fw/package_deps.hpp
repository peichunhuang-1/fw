#pragma once
// The installed fw packages a project's files use, so that its package.xml names them and the .deb fw pack makes
// depends on them (plan 2026-12-07 sub-graph follow-up). A file counts only what it writes itself: a block type of
// another package, a pkg://<package>/ file (a sub-graph, a tree, a robot) and a filesystem plugin's URI prefix. What
// another package's sub-graph uses inside it is that package's dependency: apt installs it with that package, so
// sub-graphs nested in any depth need nothing more here.

#include <optional>
#include <set>
#include <string>
#include <vector>

#include "fw/container.hpp"

namespace fw {

struct PackageIndex;

struct PackageUse {
    std::string package;
    std::string block;  // the entry under blocks: it is in; empty elsewhere (an edge's URI, a tree file)
    std::string what;   // "block type 'OrbMatcher'", "pkg://orb_slam3_fw/stereo_inertial_slam.subgraph.yaml", "map://"
};

// The uses in one file's YAML text: a graph or sub-graph file, or (tree) a tree file, whose node names are block types.
// A block type is a package's when its manifest lists it; one no installed package lists is not counted.
std::vector<PackageUse> package_uses(const std::string& yaml_text, bool tree, const PackageIndex& index);

struct PackageXml {
    std::string name;
    std::set<std::string> depends;  // <depend>, <exec_depend>, <run_depend>, <build_export_depend>
};
// nullopt when the file cannot be read or has no <name>
std::optional<PackageXml> read_package_xml(const std::string& path);

// The uses whose package is neither the project's nor fw, and that package.xml does not name
std::vector<PackageUse> undeclared_uses(const std::vector<PackageUse>& uses, const PackageXml& xml);

// One warning per package (code package_depend), at the blocks that use it
std::vector<Diagnostic> package_depend_warnings(const std::vector<PackageUse>& undeclared);

}  // namespace fw
