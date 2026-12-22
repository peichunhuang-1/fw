#pragma once

// Resolved graph shared by the load-time checks and the runtime.

#include <memory>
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
    std::vector<const BlockDescriptor*> desc;  // per block instance
    // Descriptors adjusted by the graph (a ros_service_in's TIMEOUT / MAX_INFLIGHT, a built-in block's T, init: and
    // STREAM), owned here; desc points to them
    std::vector<std::shared_ptr<const BlockDescriptor>> owned;
    std::vector<std::string> names;    // per block instance
    std::vector<std::string> box;      // per block instance: its process box
    std::vector<std::size_t> threads;  // per block instance: THREADS after the graph's override
    std::vector<EdgeRef> edges;
    std::vector<std::optional<QosOverride>> edge_qos;  // per edge
    std::vector<std::optional<Link>> edge_link;        // per edge: the graph's link
    std::vector<std::vector<QueueSpec>> queue;         // effective queue per block input
    std::vector<std::vector<std::optional<MaxWait>>>
        max_wait;                                            // explicit MAX_WAIT per block input (graph > port > block)
    std::vector<std::vector<std::vector<PortRef>>> targets;  // per block output: connected inputs
    std::vector<std::vector<std::optional<PortRef>>> call_target;  // per block call port: provider (block, serve port)
    std::vector<std::vector<std::optional<std::size_t>>> resource_of;  // per block resource port: its resource node
    std::vector<std::vector<std::size_t>> serve_depth;  // per block serve port: sum of callers' MAX_INFLIGHT

    // Set by restrict(): the box's cross-box connections
    std::vector<RemoteEndpoint> remote_out;                          // one per output that feeds other boxes
    std::vector<std::vector<std::optional<std::size_t>>> remote_of;  // per block output: index into remote_out
    std::vector<RemoteEndpoint> remote_in;                           // one per (source output, this box)
    std::vector<std::vector<PortRef>> remote_in_targets;             // per remote_in: inputs it feeds

    // Set by restrict(): the box's ROS boundary ports
    std::vector<RosEndpoint> ros_in;                                  // per ROS input block output
    std::vector<PortRef> ros_in_ref;                                  // per ros_in: (block, output) in this box
    std::vector<std::vector<std::optional<std::size_t>>> ros_in_of;   // per block output: index into ros_in
    std::vector<RosEndpoint> ros_out;                                 // per ROS output block input
    std::vector<PortRef> ros_out_ref;                                 // per ros_out: (block, input) in this box
    std::vector<std::vector<std::optional<std::size_t>>> ros_out_of;  // per block input: index into ros_out

    // Set by restrict(): the box's ROS service blocks
    std::vector<RosServiceEndpoint> srv_in, srv_out;
    std::vector<std::size_t> srv_in_block, srv_out_block;  // their blocks in this box
    std::vector<std::optional<std::size_t>> srv_of;        // per block: index into srv_in or srv_out
};

inline bool is_boundary(const BlockDescriptor& d) {
    return d.kind == BlockKind::ros_input || d.kind == BlockKind::ros_output;
}

inline bool is_service(const BlockDescriptor& d) {
    return d.kind == BlockKind::ros_service_in || d.kind == BlockKind::ros_service_out;
}

// The box of a block as written in the graph (empty: the default box)
std::string box_of(const GraphSpec::Block& b);

// Where a check points (LoadReport::error / warning)
inline Where at_block(std::string a, std::string b = {}) {
    Where w;
    w.blocks.push_back(std::move(a));
    if (!b.empty()) w.blocks.push_back(std::move(b));
    return w;
}
inline Where at_port(const std::string& ref) {  // block.port
    Where w = at_block(ref.substr(0, ref.find('.')));
    w.ports.push_back(ref);
    return w;
}
inline Where at_edge(std::string from, std::string to) {
    Where w;
    w.edges.emplace_back(std::move(from), std::move(to));
    return w;
}
inline Where at_box(std::string box) {
    Where w;
    w.boxes.push_back(std::move(box));
    return w;
}
inline Where at_resource(std::string resource) {
    Where w;
    w.resources.push_back(std::move(resource));
    return w;
}

// The box a container runs: `requested`, or the graph's only box when empty. Reports an error otherwise.
std::string choose_box(const GraphSpec& g, const std::string& requested, LoadReport& report);

// Why a tap cannot be made; empty when it can. A resource's (d is its resource node), a behavior block's key's
// ("block/key"), a block's output's (d is the block's type)
std::string resource_tap_problem(const BlockDescriptor& d, const std::string& resource, bool record,
                                 std::optional<Duration> period, const std::string& box, bool tap_record);
std::string key_tap_problem(const GraphSpec::Block& b, const std::string& key, bool record, const std::string& box,
                            bool tap_record);
std::string tap_problem(const BlockDescriptor& d, const std::string& block, const std::string& port, bool record,
                        const std::string& box, bool tap_record);

// A port of a block type by its name
std::optional<std::size_t> find_input(const BlockDescriptor& d, const std::string& name);
std::optional<std::size_t> find_output(const BlockDescriptor& d, const std::string& name);
std::optional<std::size_t> find_call(const BlockDescriptor& d, const std::string& name);
std::optional<std::size_t> find_serve(const BlockDescriptor& d, const std::string& name);

// Splits "block.port"; false when malformed
bool split_port_ref(const std::string& ref, std::string& block, std::string& port);

// What the type variable of a generic block instance resolved to
struct ResolvedType {
    TypeId type, wire;
    bool stamped = false;
    const WireCodec* codec = nullptr;
    TypeId view;
    const WireCodec* view_codec = nullptr;
};
// A generic port made one of that type
inline void take_type(InputPortDesc& p, const ResolvedType& t) {
    p.type = t.type;
    p.wire = t.wire;
    p.stamped = t.stamped;
    p.codec = t.codec;
}
inline void take_type(OutputPortDesc& p, const ResolvedType& t) {
    p.type = t.type;
    p.wire = t.wire;
    p.stamped = t.stamped;
    p.codec = t.codec;
    p.view = t.view;
    p.view_codec = t.view_codec;
}

// The type of each block's variable (empty: none, or nothing fixes it), from the connections between block ports.
// desc: per g.blocks, null when unknown. report (optional) receives conflicts and variables left unresolved.
std::vector<std::optional<ResolvedType>> resolve_type_vars(const GraphSpec& g,
                                                           const std::vector<const BlockDescriptor*>& desc,
                                                           LoadReport* report);

// Resolves names and edges; reports unknown blocks / ports, type mismatches and fan-in as errors.
Model resolve(const GraphSpec& g, LoadReport& report);
// URI connections -> filesystem plugin instances, once when the container is created (sources.cpp)
void expand_sources(GraphSpec& g, LoadReport& report);
// A plugin path's placeholders: {box}, {start}, {session} (kept as written when not given)
std::string fill_path(std::string path, const std::string& box, const std::string& start,
                      const std::string& session = "{session}");
// An out:// URI's file under the project root
std::string out_path(const std::string& root, const std::string& uri);

// Behavior blocks: checks each tree against the registry and gives its block the descriptor made from the
// tree's interface (Block::behavior), once when the container is created, before the URI and resource connections
void expand_trees(GraphSpec& g, LoadReport& report);
// The descriptor of a block instance: its behavior descriptor, or the registered one (null when there is none)
const BlockDescriptor* descriptor_of(const GraphSpec::Block& b);

// The run's target (sim-protocol.md), first when the container is created: removes the blocks outside it with their
// connections; under the sim target, replaces each block bound to the world (its sim:) by a bridge with its ports
// (Block::bridge, sim_bridge.hpp)
void expand_target(GraphSpec& g, LoadReport& report);

// Box resources -> resource nodes, resource connections -> bindings, once when the container is created
void expand_resources(GraphSpec& g, LoadReport& report);
// One writer per file: records who writes `path` (resolved) in g.written_files, an error for a second
void one_file_writer(GraphSpec& g, LoadReport& report, const std::string& path, const std::string& who, Where where);

// QoS of one cross-box connection: upstream STREAM(n) -> reliable, depth n; into a latest input ->
// reliable, transient_local, depth 1 (a box that starts later still gets the last value); otherwise best_effort
// with the receiving queue's depth; then the graph's override
RemoteEndpoint connection_qos(const Model& m, std::size_t edge, Mode mode = Mode::service);
// A ROS boundary port with its graph binding and defaults applied
// subscribed: a ROS input's port, an output (unset: the block is a ROS input; a sim device bridge has both)
RosEndpoint ros_endpoint(const GraphSpec& g, const Model& m, std::size_t block, std::size_t port,
                         std::optional<bool> subscribed = std::nullopt);

// The load-time checks on a resolved model (the whole graph): R1 to R6, STREAM depth, unconnected ports, boxes and
// names, cross-box connections and QoS.
void check(const GraphSpec& g, const Model& m, LoadReport& report);

// The part of a checked whole-graph model that one box runs, with its cross-box connections and ROS boundary ports
Model restrict(const GraphSpec& g, const Model& whole, const std::string& box);

}  // namespace fw::internal
