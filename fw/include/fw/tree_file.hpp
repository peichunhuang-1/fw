#pragma once

// Tree files of behavior blocks (§4.13, appendix B): graphs/trees/<name>.tree.yaml, parsed into a TreeSpec.
//
// Parsing reads the YAML only (syntax, unknown keys, built-in nodes' parameters, numbers of children) and loads the
// SubTrees' files; what needs the registry (leaf ports, key types, literals, resources) is checked when the container
// is created (appendix C). Every error has its file, line and column; all are reported at once.

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "fw/container.hpp"
#include "fw/params.hpp"

namespace fw {

struct TreeSpec;

// A value a tree file writes for a port or a parameter: "{key}" connects it to a blackboard key, anything else is a
// literal, converted to the port's type at load time
struct TreeValue {
    bool is_key = false;
    std::string key;     // is_key
    ParamNode literal;   // !is_key
    int line = 0, column = 0;
};

enum class TreeInputMode { latest, trigger, sync, wake };

// An entry of inputs:, outputs:, resources: or blackboard:
struct TreePort {
    std::string name;
    std::string type;                   // a type ID, as written
    TreeInputMode mode = TreeInputMode::latest;  // inputs
    std::optional<QueueSpec> queue;     // trigger / wake inputs
    std::optional<ParamNode> init;      // latest inputs, blackboard keys
    int line = 0, column = 0;
};

enum class TreeNodeClass { control, decorator, leaf, subtree };

struct TreeNode {
    std::string kind;   // Sequence, Repeat, SubTree, AlwaysSuccess, ... or a BT algorithm's name
    TreeNodeClass cls = TreeNodeClass::leaf;
    bool builtin = false;  // a built-in node; a leaf that is not is a BT algorithm
    std::string name;      // instance name, unique in its file; numbered from kind when not written (MoveTo_2)
    // BT algorithms and SubTree: every key but name / child / children / tree, in file order (ports, a SubTree's
    // interface)
    std::vector<std::pair<std::string, TreeValue>> ports;
    // Built-in nodes' parameters (§4.13 names, BT.CPP defaults)
    std::int64_t count = 0;               // Repeat num_cycles, RetryUntilSuccessful num_attempts (-1: forever)
    std::optional<Duration> duration;     // Timeout / Sleep duration, Delay delay
    std::int64_t success_count = -1, failure_count = 1;  // Parallel
    std::int64_t max_failures = 1;        // ParallelAll
    bool then_skip = true;                // RunOnce
    std::string key;    // Switch variable, SkipUnlessUpdated / WaitValueUpdate entry, SetBlackboard output_key
    int key_line = 0, key_column = 0;
    TreeValue value;                      // SetBlackboard value
    std::vector<TreeValue> cases;         // SwitchN: case_1 .. case_N
    // SubTree: its file (relative to graphs/) and the parsed tree
    std::string tree_path;
    std::shared_ptr<const TreeSpec> subtree;
    std::vector<TreeNode> children;
    int line = 0, column = 0;
};

struct TreeSpec {
    std::string path;    // relative to graphs/ (trees/nav.tree.yaml)
    std::string file;    // the file read
    std::string sha256;  // of its bytes
    std::string text;    // its bytes, for recordings (§6 M9 D1)
    std::vector<TreePort> inputs, outputs, resources, blackboard;
    std::optional<Duration> tick_period;
    bool has_sync = false;  // sync: written
    bool sync_exact = false;
    std::optional<Duration> sync_slop;
    // Keys that only a root tree uses (mode, queue, tick, sync), where written: a SubTree ignores them (info)
    std::vector<std::pair<std::string, std::pair<int, int>>> root_only;
    TreeNode root;
};

struct TreeFileResult {
    std::shared_ptr<const TreeSpec> tree;  // set when there are no errors (in it or its SubTrees)
    std::vector<std::string> errors;
    std::vector<std::string> warnings;
    std::vector<Diagnostic> diagnostics;  // file: the tree file of each, relative to graphs/
};

// Unsaved text of tree files, by path relative to graphs/: read instead of the file (the editor, fw check --stdin-files)
using TreeTexts = std::map<std::string, std::string>;

// Reads a tree file and its SubTrees. graphs_dir: the project's graphs/ folder; path: relative to it
TreeFileResult parse_tree_file(const std::string& graphs_dir, const std::string& path, const TreeTexts& unsaved = {});
// The same for tree text (SubTrees are still read from graphs_dir)
TreeFileResult parse_tree_text(const std::string& text, const std::string& graphs_dir, const std::string& path);

// The built-in nodes (§4.13), for the checks and the editor's palette
bool is_builtin_tree_node(const std::string& kind);
std::vector<std::string> builtin_tree_nodes();

}  // namespace fw
