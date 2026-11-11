#pragma once

// BT.CPP XML (BTCPP_format="4") and tree files (§4.13, M8 S5): fw bt import / fw bt export. Only the fw tool and its
// tests use it, so tinyxml2 stays out of fw_graph and fw_container.

#include <string>
#include <utility>
#include <vector>
#include <map>

namespace fw::btxml {

enum class PortDir { in, out, inout };

struct LeafPort {
    std::string name, type;  // type: a type ID; empty when unknown
    PortDir dir = PortDir::in;
};

// A BT algorithm as the manifests list it
struct Leaf {
    std::string bt_kind;  // action, stateful or condition
    std::vector<LeafPort> ports;
};
using Catalog = std::map<std::string, Leaf>;

// The BT algorithms of the given manifests (each a package's fw_manifest.json text); unreadable ones are skipped
Catalog catalog_from_manifests(const std::vector<std::string>& manifest_json);

struct Note {
    std::string file;  // the XML file, or the tree file relative to graphs/
    int line = 0;
    std::string message;
};

struct Report {
    std::vector<Note> errors, warnings;
    std::vector<Note> dropped;  // what was not carried over
    std::vector<std::string> scaffold;  // fw scaffold commands for leaves that no manifest lists
    // Root trees: keys a node reads and no node writes, candidates for inputs: (BT.CPP trees have no interface)
    std::vector<std::pair<std::string, std::vector<std::string>>> candidates;
    std::vector<std::string> exist;  // import: tree files (relative to graphs/) already there, not overwritten
};

struct ImportResult {
    Report report;
    std::vector<std::pair<std::string, std::string>> files;  // tree file (relative to graphs/), its text
};

// xml_file: read, with its <include>s; dir: where the tree files go, relative to graphs/ ("" for graphs/ itself)
ImportResult import_xml(const std::string& xml_file, const std::string& dir, const Catalog& catalog);

// Writes the files under graphs_dir: none when there are errors, or when one exists and !force (an error then).
// Returns the paths written.
std::vector<std::string> write_import(ImportResult& r, const std::string& graphs_dir, bool force);

struct ExportResult {
    Report report;
    std::string xml;  // empty when there are errors
};

// tree: relative to graphs_dir; its SubTrees go into the same document
ExportResult export_tree(const std::string& graphs_dir, const std::string& tree, const Catalog& catalog);

// The report as one JSON document (fw bt ... --json); xml: an export's document
std::string report_json(const Report& r, const std::vector<std::string>& written, const std::string* xml);

// A BT.CPP TreeNodesModel port type (a C++ name) as a type ID; empty when it says nothing certain
std::string type_id_of_cpp(const std::string& cpp);

}  // namespace fw::btxml
