#pragma once

// The graph file (appendix B): YAML parsed into the GraphSpec the load-time checks and the containers use.
//
// Unknown keys are errors (with a "did you mean" hint, never corrected), every error carries file:line:col, and
// all errors are reported at once. Keys whose feature arrives later in M3 or with M4 are errors that name it;
// on_crash: restart parses but warns that fw_agent (M4) carries it out.

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "fw/container.hpp"
#include "fw/subgraph_file.hpp"

namespace fw {

struct GraphFile {
    GraphSpec spec;
    std::string path;          // the file as given
    std::string project_root;  // nearest folder above the file with a package.xml (§5 project structure)
    std::string runtime_root;  // writable runtime directory (FW_RUNTIME_DIR); equals project_root in dev workspaces
    // of the file's bytes, and of every sub-graph file it places when it places any: a generated launch file names
    // the graph it was made from (spec.file_sha256 stays the graph file's own)
    std::string sha256;
    // Every sub-graph file read, with the sha256 of its text, in the order sha256 takes them: the editor makes the same
    // sha256 from its own text of the graph to tell whether what runs is that text
    std::vector<std::pair<std::string, std::string>> sub_files;
    int version = 0;
    std::string ros_distro;
    bool use_sim_time = false;
    std::string mode = "service";
    // Where the graph's items are written, for diagnostics: "block:<name>", "box:<name>", "resource:<name>",
    // "edge:<from> -> <to>"; line and column are 1-based
    std::map<std::string, std::pair<int, int>> positions;
    // Sub-graphs placed in the graph (plan 2026-12-03 UX §2), expanded into spec: each instance with its ports, and
    // where each flattened block, group and resource was written (by its flattened name)
    std::vector<SubgraphInstance> subgraphs;
    std::map<std::string, SubgraphOrigin> origins;
    // The origin of the first block, resource or group a diagnostic names that comes from a sub-graph; null when none
    const SubgraphOrigin* origin_of(const Diagnostic& d) const;
    // Fills the diagnostic's line and column from the first item it names that is written in the file
    void locate(Diagnostic& d) const;
};

struct GraphFileResult {
    std::optional<GraphFile> graph;  // set when there are no errors
    std::vector<std::string> errors;
    std::vector<std::string> warnings;
    std::vector<Diagnostic> diagnostics;  // the same, with their line and column
    // The tree files the graph's blocks name (relative to graphs/) that parsed without errors, set even when the graph
    // has errors (the editor shows a tree whatever the graph around it says, §4.13)
    std::map<std::string, std::shared_ptr<const TreeSpec>> trees;
};

// Reads and parses a graph file; the project root is found from its location
GraphFileResult parse_graph_file(const std::string& path);

// Parses graph text as if it were the file at path (messages name it; the project root is found from it).
// unsaved_trees: tree files' text by path relative to graphs/, read instead of those files
GraphFileResult parse_graph_text(const std::string& text, const std::string& path,
                                 const std::map<std::string, std::string>& unsaved_trees = {});

// "60s", "500ms", "1.5m": a number with one of the units ns, us, ms, s, m, h. Empty without a valid unit.
std::optional<Duration> parse_duration(const std::string& text);

}  // namespace fw
