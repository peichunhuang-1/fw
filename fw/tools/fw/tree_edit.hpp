// The changes to a behavior tree's file (*.tree.yaml) that fw tree edit makes, one operation each: what the tree
// editor does too, through the same command. As with a graph file (graph_edit.hpp), an operation changes the lines it
// is about and no others, and what they own of comments goes with them (yaml_text.hpp). A node written in { } that gets
// a child, or loses one, is written over lines first; its children keep their text.
//
// A node is named by its name in the tree, or by where it is: "." is the root, "0.2" the third child of its first.
#pragma once

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "edit_operations.hpp"

namespace fw_cli::tree_edit {

// The ports of a node that take a resource: those of a block (kind), or of the tree a SubTree runs (tree, the file it
// names). A resource is written "{name}", as a key is, so what renames or removes a key has to leave them. none: the
// block or the file is not known (a package not built yet); what resources: declares and no key does is a resource then
using ResourcePorts =
    std::function<std::optional<std::vector<std::string>>(const std::string& kind, const std::string& tree)>;

std::vector<Operation> operations(const ResourcePorts& ports);

// {"op": "add_node", "kind": ...}, each in turn on what the one before left. The text as it is then, or an EditError
std::string edit(const std::string& text, const Json& ops, const ResourcePorts& ports);

std::string empty_tree();  // no root yet

}  // namespace fw_cli::tree_edit
