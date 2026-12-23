#pragma once

// What follows what in a resolved graph: which handler triggers which (the cycles of R1 to R5), and which waits for
// which at the end of the data (R6).

#include <string>
#include <utility>
#include <vector>

#include "model.hpp"

namespace fw::internal {

// A node of the handler graph: one data handler of a block; drivers are a single node emitting every output.
struct Node {
    std::size_t block;
    std::size_t handler;  // index into desc.handlers; 0 for drivers
};

struct HandlerGraph {
    std::vector<Node> nodes;
    std::vector<std::vector<std::size_t>> trigger_out;  // trigger edges
    std::vector<std::vector<std::size_t>> any_out;      // trigger and latest edges
    struct LatestEdge {
        std::size_t from;  // node emitting
        std::size_t to;    // node using the latest port
        PortRef port;
        bool optional;
    };
    std::vector<LatestEdge> latest;
    struct TriggerEdge {
        std::size_t from, to;
        PortRef port;
    };
    std::vector<TriggerEdge> triggers;
};

HandlerGraph build_handler_graph(const Model& m);
std::string node_name(const GraphSpec& g, const Model& m, const HandlerGraph& hg, std::size_t n);
// A cycle in the trigger edges as a node path; empty when there is none
std::vector<std::size_t> find_trigger_cycle(const HandlerGraph& hg);
// Whether data (trigger or latest) that starts at one node comes to the other
bool reaches(const HandlerGraph& hg, std::size_t from, std::size_t to);

// What the canvas marks for a rule: the connections into an input, of a call, and from one handler to the next
void add_edge_into(Where& w, const Model& m, const PortRef& port);
void add_call_edge(Where& w, const Model& m, std::size_t block, std::size_t call);
void add_link(Where& w, const Model& m, const HandlerGraph& hg, std::size_t from, std::size_t to);

// EOS wait graph: nodes are handlers, call ports, outputs and block ends; waits[x] lists what x waits
// for before it is done. A cycle means EOS can never complete. A resource's readers wait for its writers.
struct WaitGraph {
    std::vector<std::string> names;
    std::vector<std::vector<std::size_t>> waits;
    std::vector<char> never;             // nodes that are never done: a ROS input's, a ros_service_in's
    std::vector<std::size_t> block_end;  // per block: its end node
    // Per block: it ends by the sources rule (no handler of it waits for an upstream or a caller), in a box that
    // has trigger sources: once they ended and the box is quiescent
    std::vector<char> by_sources;
    std::size_t add(std::string name) {
        names.push_back(std::move(name));
        waits.emplace_back();
        never.push_back(0);
        return names.size() - 1;
    }
};
WaitGraph build_wait_graph(const GraphSpec& g, const Model& m);
// A cycle as a node path (each waits for the next, the last for the first); empty when there is none
std::vector<std::size_t> find_wait_cycle(const WaitGraph& w);
// The shortest path from a node to one that is never done (each waits for the next); empty when there is none
std::vector<std::size_t> find_wait_never(const WaitGraph& w, std::size_t from);

}  // namespace fw::internal
