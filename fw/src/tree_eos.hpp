#pragma once

// A behavior block's EOS summary (§4.13 "After EOS"): which of its outputs a halt can send. Only a stateful leaf
// that is RUNNING calls ON_HALTED, and what that sends is its EMITS and its InOut ports, through their keys, when
// the key is an output of the root tree. `status` is sent only when a tick completes, never by a halt. Both the
// load-time check (validate.cpp, R6) and the container (container.cpp) read it, so `fw check` and the run agree.

#include <cstddef>
#include <vector>

#include "bt_plan.hpp"
#include "fw/descriptor.hpp"

namespace fw::internal {

// Per output of the behavior block (n_outputs: the tree's outputs, then status): 1 when a halt can send it
inline std::vector<char> tree_halt_outputs(const TreePlan& plan, std::size_t n_outputs) {
    std::vector<char> h(n_outputs, 0);
    auto mark = [&](std::size_t slot) {
        if (slot == kNoSlot || slot >= plan.slots.size()) return;
        const auto o = plan.slots[slot].output;
        if (o != kNoSlot && o + 1 < n_outputs) h[o] = 1;  // the last output is status: never by a halt
    };
    for (const auto& n : plan.nodes) {
        if (n.kind != BtNode::leaf || !n.desc || n.desc->bt_kind != BtKind::stateful) continue;
        for (const auto& hd : n.desc->handlers) {
            if (hd.kind != HandlerKind::bt_halted) continue;
            for (const auto o : hd.emits)
                if (o < n.out_slots.size()) mark(n.out_slots[o]);
            for (const auto& u : hd.uses)
                if (u.input < n.desc->inputs.size() && n.desc->inputs[u.input].inout && u.input < n.in_slots.size())
                    mark(n.in_slots[u.input]);
        }
    }
    return h;
}

}  // namespace fw::internal
