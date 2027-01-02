#pragma once

// The keys a graph file, a sub-graph file and a tree file may have, by where they are. Their readers (graph_file.cpp,
// tree_file.cpp) know these and no others. tests/fixtures/graph_keys.yaml and tree_keys.yaml say of each which
// operation of fw graph edit or fw tree edit writes it, and the editor's tests what sends that: a new key here is a new
// line there.

#include <map>
#include <string>
#include <vector>

namespace fw::internal {

using FileKeys = std::map<std::string, std::vector<std::string>>;

inline const FileKeys& graph_file_keys() {
    static const FileKeys all = {
        {"graph",
         {"version", "ros_distro", "use_sim_time", "mode", "cores", "boxes", "edges", "taps", "resources", "groups",
          "sim", "robots"}},
        {"sub-graph", {"version", "description", "blocks", "resources", "groups", "edges", "ports", "probes"}},
        {"box",
         {"blocks", "workers", "priority", "stop_timeout", "eos_timeout", "connect_timeout", "stats_window",
          "detection_min_samples", "tap_record", "tap_queue", "on_crash", "restart_backoff", "max_restarts",
          "restart_window", "resources"}},
        {"priority", {"nice", "realtime", "cpus", "lock_memory"}},
        {"block", {"algorithm",
                   "driver",
                   "device",
                   "ros",
                   "tree",
                   "transport",
                   "threads",
                   "queue",
                   "max_wait",
                   "topics",
                   "service",
                   "file",
                   "on_error",
                   "restart_backoff",
                   "max_restarts",
                   "restart_window",
                   "input_timeout",
                   "init",
                   "op",
                   "watchdog",
                   "actuate",
                   "period",
                   "sim",
                   "targets",
                   "hardware",
                   "robot"}},
        {"instance", {"subgraph", "hardware", "sim"}},
        {"queue", {"depth", "policy"}},
        {"topic", {"topic", "stamp", "qos", "static"}},
        {"topic qos", {"reliability", "depth", "durability"}},
        {"service", {"name", "timeout", "max_inflight"}},
        {"resource",
         {"type", "policy", "max_retained_tiles", "store", "plugin", "create_if_missing", "backup_on_open", "keep",
          "after_crash", "copy_on_open", "validate"}},
        {"edge", {"from", "to", "qos", "queue", "link"}},
        {"edge qos", {"reliability", "depth"}},
        {"tap", {"output", "resource", "trace", "key", "probe", "period", "checkpoint", "record", "publish"}},
        {"group", {"period", "blocks", "jitter_warn", "rt_priority", "cpu"}},
        {"sim", {"mode", "step_timeout"}},
        {"robot", {"kind", "path", "instance"}},
        {"ports", {"inputs", "outputs", "resources", "calls", "serves", "sim"}},
    };
    return all;
}

// A node's own are its kind's (tree_nodes.hpp) or its block's ports
inline const FileKeys& tree_file_keys() {
    static const FileKeys all = {
        {"tree", {"version", "inputs", "outputs", "resources", "blackboard", "tick", "sync", "root"}},
        {"input", {"type", "mode", "queue", "init"}},
        {"output", {"type"}},
        {"resource", {"type"}},
        {"key", {"type", "init"}},
        {"queue", {"depth", "policy"}},
        {"tick", {"period"}},
        {"sync", {"slop", "exact"}},
    };
    return all;
}

}  // namespace fw::internal
