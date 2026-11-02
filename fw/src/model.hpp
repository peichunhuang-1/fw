#pragma once

// Resolved graph shared by the load-time checks and the runtime.

#include <optional>
#include <string>
#include <vector>

#include "fw/container.hpp"
#include "fw/descriptor.hpp"

namespace fw::internal {

struct PortRef {
    std::size_t block;
    std::size_t port;
};

struct EdgeRef {
    PortRef from;  // output
    PortRef to;    // input
};

struct Model {
    std::vector<const BlockDescriptor*> desc;                    // per block instance
    std::vector<EdgeRef> edges;
    std::vector<std::vector<QueueSpec>> queue;                   // effective queue per block input
    std::vector<std::vector<std::optional<MaxWait>>> max_wait;   // explicit MAX_WAIT per block input (graph > port > block)
    std::vector<std::vector<std::vector<PortRef>>> targets;      // per block output: connected inputs
};

// Resolves names and edges; reports unknown blocks / ports, type mismatches and fan-in as errors.
Model resolve(const GraphSpec& g, LoadReport& report);

// Appendix C checks on a resolved model: R1, R2, R5, STREAM depth, unconnected ports, M1 scope limits.
void check(const GraphSpec& g, const Model& m, LoadReport& report);

}  // namespace fw::internal
