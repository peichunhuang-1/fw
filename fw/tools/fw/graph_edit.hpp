// The changes to a graph file (*.graph.yaml, *.subgraph.yaml) that fw graph edit makes, one operation each: what the
// editor's canvas does too, through the same command. An operation changes the lines it is about and no others, and
// what they own of comments goes with them (yaml_text.hpp). It knows the file's form, not its meaning: fw check says
// what does not fit together.
#pragma once

#include <map>
#include <string>
#include <vector>

#include "edit_operations.hpp"

namespace fw_cli::graph_edit {

const std::vector<Operation>& operations();

// {"op": "connect", "from": ..., "to": ...}, each in turn on what the one before left. The text as it is then, or an
// EditError; with several operations it says which one
std::string edit(const std::string& text, const Json& ops, bool subgraph);

std::string empty_graph(const std::string& ros_distro);  // one box, nothing in it

// Extract to Subgraph: blocks of one box as a sub-graph file, and the graph with one instance of it in their place.
// roles: "block.port" -> "resource", "call" or "serve" for the ports that are one (any other is data). subgraph: text
// is a sub-graph file's, whose own ports and probes name none of the blocks
struct Extracted {
    std::string graph, subgraph;
};
Extracted extract(const std::string& text, const std::vector<std::string>& blocks, const std::string& instance,
                  const std::string& ref, const std::map<std::string, std::string>& roles,
                  const std::string& description, bool subgraph);

}  // namespace fw_cli::graph_edit
