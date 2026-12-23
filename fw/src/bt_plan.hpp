#pragma once

// A behavior block's compiled tree: what the load-time checks resolved (tree_check.cpp), in the form
// the executor runs (bt_exec.cpp). Nodes in preorder, SubTrees expanded; keys as slots, a SubTree's interface keys
// already the same slot as the parent's key they alias.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "fw/descriptor.hpp"
#include "fw/msg.hpp"
#include "fw/time.hpp"

namespace fw::internal {

enum class BtNode : std::uint8_t {
    // Control
    sequence,
    async_sequence,
    sequence_with_memory,
    reactive_sequence,
    fallback,
    async_fallback,
    reactive_fallback,
    parallel,
    parallel_all,
    if_then_else,
    while_do_else,
    switch_n,
    // Decorator
    inverter,
    force_success,
    force_failure,
    repeat,
    retry,
    keep_running,
    timeout,
    delay,
    run_once,
    skip_unless_updated,
    wait_value_update,
    subtree,
    // Leaf
    always_success,
    always_failure,
    sleep,
    set_blackboard,
    leaf,
};

inline constexpr std::size_t kNoSlot = static_cast<std::size_t>(-1);

struct BtPlanNode {
    BtNode kind = BtNode::leaf;
    std::string type;  // as the tree file writes it (Sequence, MoveTo, ...)
    std::string path;  // instance path: name, with the SubTrees' instance names before it (approach/MoveTo)
    std::vector<std::size_t> children;
    // Built-in nodes' parameters
    std::int64_t count = 0;  // Repeat num_cycles, RetryUntilSuccessful num_attempts
    Duration duration{0};    // Timeout / Sleep duration, Delay delay
    std::int64_t success_count = -1, failure_count = 1, max_failures = 1;
    bool then_skip = true;
    std::size_t key = kNoSlot;  // Switch variable, SkipUnlessUpdated / WaitValueUpdate entry, SetBlackboard output_key
    TypeId key_type;            // Switch: the variable's type
    std::size_t value_slot = kNoSlot;  // SetBlackboard: the key it copies, or
    AnyMsg value;                      // the value it writes
    std::vector<AnyMsg> cases;         // Switch: case_1 .. case_N, of the variable's type
    // BT algorithms: the descriptor, and per port what it is connected to
    const BlockDescriptor* desc = nullptr;
    std::vector<std::size_t> in_slots;             // per input: its key, or kNoSlot
    std::vector<std::optional<AnyMsg>> in_values;  // per input without a key: a literal, or a PARAMS port's DEFAULTs
    std::vector<std::size_t> out_slots;            // per output: its key, or kNoSlot (dropped)
    std::vector<std::size_t> resources;            // per resource port: the tree's resource
};

struct BtPlanSlot {
    std::string name;  // SubTrees' own keys: instance/key
    TypeId type;
    std::shared_ptr<const void> init;  // its value at activate; null: none
    std::size_t input = kNoSlot;       // the root tree's input it is
    std::size_t output = kNoSlot;      // the root tree's output it is (a write is sent)
    // Its other instance names: a SubTree's input or output remapped to the parent's key ("approach/target"
    // for approach.target: "{goal}"); the statistics and key taps know it by these too
    std::vector<std::string> aliases;
};

struct BtPlanFile {
    std::string path;  // relative to graphs/
    std::string sha256;
};

struct TreePlan {
    std::string path;  // the root tree file, relative to graphs/
    std::vector<BtPlanSlot> slots;
    std::vector<BtPlanNode> nodes;          // nodes[0] is the root
    std::vector<std::size_t> input_slots;   // per input of the root tree
    std::vector<std::size_t> output_slots;  // per output of the root tree
    std::vector<std::string> resources;     // the root tree's resources (the behavior block's resource ports)
    std::vector<BtPlanFile> files;          // the root tree file, then each SubTree file once, in preorder
};

}  // namespace fw::internal
