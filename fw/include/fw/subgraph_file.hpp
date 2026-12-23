#pragma once

// Sub-graphs: a *.subgraph.yaml is a reusable piece of one box: blocks, private
// resources, control-loop groups and edges, with ports: naming the inner ports its parent graph connects to. A
// graph places it as a block entry of a box:
//
//   boxes:
//     drive:
//       blocks:
//         left_ctrl:  { subgraph: pkg://ekf_nav/drive_loop.subgraph.yaml }
//         right_ctrl: { subgraph: subgraphs/drive_loop.subgraph.yaml }
//   edges:
//     - mission.left_cmd -> left_ctrl.target
//
// The key is the instance's name (unique in the graph); the file is the sub-graph's identity, so one file may be
// placed any number of times, in one box or several. parse_graph_file expands every instance before anything else
// sees the graph: an inner block b of instance i becomes the block i__b in the instance's box (i__j__b when nested),
// its groups and private resources the same, and a connection to i.port becomes connections to the inner ports
// that port names. Validation, scheduling and the containers see an ordinary GraphSpec, and every rule they apply
// holds inside sub-graphs without being written twice.
//
// A sub-graph file has version: 1 and blocks:, and may have description, resources, groups, edges and ports:
//
//   ports:
//     inputs:    { target: { to: speed.target }, drive_cfg: { to: [wheels.params, speed.params] } }
//     outputs:   { speeds: { from: wheels.speeds } }
//     resources: { grid: { to: [match.grid, paint.grid] } }      # a resource of the parent's box comes in
//
//     calls:     { plan: { from: planner.plan } }     # a call the sub-graph makes: <instance>.plan -> provider.svc
//     serves:    { pose: { to: loc.pose } }           # a service it provides: caller.ask -> <instance>.pose
//     sim:       { wheel_speeds: { bind: wheels.speeds } }   # a device / driver port the parent binds to the world
//
// It runs in one process and drives no robot of its own: boxes, robots, sim, mode, cores, use_sim_time, ros_distro
// and taps belong to the parent graph and are errors here, and so are an inner block's hardware, sim and robot. The
// parent writes them on the instance:
//
//     left_ctrl:
//       subgraph: subgraphs/drive_loop.subgraph.yaml
//       hardware: { max_speed: left_max_wheel }           # FW_HARDWARE field -> the robot's hardware entry
//       sim: { wheel_speeds: left_joints }                # ports: sim: name -> the world's resource
//
// hardware applies to every inner block a robot://<robot>/hardware connection reaches through the instance; taps
// name an instance's output port (<instance>.<port>) or an inner output (<instance>/<block>.<port>).

#include <map>
#include <optional>
#include <string>
#include <vector>

namespace fw {

struct PackageIndex;

// Between an instance's name and an inner name in the flattened graph: left_ctrl__speed
inline constexpr const char* kSubgraphSeparator = "__";

// The flattened name of an instance, or of a block inside one, given as a path: nav/left_ctrl -> nav__left_ctrl
inline std::string flattened_name(std::string path) {
    for (std::size_t i; (i = path.find('/')) != std::string::npos;) path.replace(i, 1, kSubgraphSeparator);
    return path;
}

// Where a flattened block, group or resource was written
struct SubgraphOrigin {
    std::vector<std::string> instance_path;  // outermost first: {"left_ctrl"}, or {"nav", "left_ctrl"} when nested
    std::string subgraph;                    // the file as its instance names it: pkg://... or relative
    std::string subgraph_file;               // the file read (absolute)
    std::string inner_name;                  // the name in that file
};

// One placed sub-graph, after expansion: its ports in flattened names
struct SubgraphInstance {
    std::string name;  // flattened (nav__left_ctrl when nested)
    std::vector<std::string> instance_path;
    std::string box;
    std::string subgraph;       // as written
    std::string subgraph_file;  // absolute
    std::string sha256;         // of the file's bytes
    std::string description;
    std::map<std::string, std::vector<std::string>> inputs;     // port -> inner block.port (flattened)
    std::map<std::string, std::string> outputs;                 // port -> inner block.port (flattened)
    std::map<std::string, std::vector<std::string>> resources;  // port -> inner block.port (flattened)
    std::map<std::string, std::string> calls;                   // port -> inner block.call port (flattened): a caller
    std::map<std::string, std::string> serves;  // port -> inner block.serve port (flattened): a provider
    std::map<std::string, std::string> sim;     // port -> inner device / driver block.port (flattened)
    // Its probes: sets of taps its author offers (probes: in the sub-graph file), each an inner output block.port or a
    // behavior block's trace (block), flattened; a parent's taps: names one as { probe: <instance>/<name> }
    std::map<std::string, std::vector<std::string>> probes;
    // As the parent writes them on the instance (a top-level one only): the world's resource per sim port, and the
    // robot's hardware entry per FW_HARDWARE field of the inner blocks robot://<robot>/hardware reaches through it
    std::map<std::string, std::string> sim_bindings;
    std::map<std::string, std::string> hardware;
    // Its built-in config pin (a top-level instance only): the overrides URI connected to it
    // ("config://slam.yaml#/left"), empty when not connected; and the config files it reads, as the keys of that
    // file ("orb_tracking.yaml", "d/drive.yaml" for a nested instance's)
    std::string config;
    struct ConfigFile {
        std::string key;   // in the overrides file: orb_tracking.yaml, d/drive.yaml
        std::string file;  // under config/: orb_tracking.yaml, drive.yaml
        std::string
            package_root;  // an installed sub-graph's share/<package>, where its default is; empty: the project's
    };
    std::vector<ConfigFile> config_files;
};

// An instance's built-in input: its config overrides file
inline constexpr const char* kSubgraphConfigPin = "config";

// Empty when ref names a sub-graph file the right way: pkg://<package>/<rel>.subgraph.yaml, or a path relative to
// the project's graphs/ folder (or to the sub-graph that places it), ending in .subgraph.yaml, without .. or a
// leading /; otherwise what is wrong
std::string subgraph_path_problem(const std::string& ref);

// The file a sub-graph reference names. Relative: next to the sub-graph that places it (including_dir), then under
// graphs/, then graphs/subgraphs/, then an installed package's share/<pkg>/subgraphs/ (a graph installed in
// share/<pkg>/graphs/). pkg://: share/<pkg>/subgraphs/<rel> of the package on AMENT_PREFIX_PATH (index read when
// first needed). nullopt with error set when there is none.
std::optional<std::string> resolve_subgraph_path(const std::string& ref, const std::string& graphs_dir,
                                                 const std::string& including_dir, std::optional<PackageIndex>& index,
                                                 std::string& error);

}  // namespace fw
