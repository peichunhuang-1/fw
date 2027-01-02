#pragma once

// A process box: links the blocks of one box in memory and runs them with the framework scheduler. It needs no ROS;
// the LifecycleNode wrapper (BoxNode, fw_container) drives it. The graph is a GraphSpec, made in code or read from a
// graph file (graph_file.hpp).

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "fw/bt.hpp"
#include "fw/call.hpp"
#include "fw/descriptor.hpp"
#include "fw/runtime_dir.hpp"
#include "fw/time.hpp"

namespace fw {

using namespace std::chrono_literals;

// ---- Graph (the whole graph, all process boxes) ----
// Scheduling of a box's threads: workers, drivers, the timer and (in fw_container) the executor. nice and
// realtime exclude each other; unset: the normal scheduler. Applied at configure; missing permission is an error.
struct BoxPriority {
    std::optional<int> nice;      // -20 .. 19 (negative values need permission)
    std::optional<int> realtime;  // SCHED_FIFO priority 1 .. 99 (Linux)
    std::vector<int> cpus;        // CPU affinity of those threads (Linux)
    bool lock_memory = false;     // mlockall (Linux)
    bool set() const { return nice || realtime || !cpus.empty() || lock_memory; }
};

// Per-box settings
// A shared resource of a box: its type (a registered type name); blocks connect to it by edges
struct ResourceSpec {
    std::string type;                                 // "fw/File" for a file resource (plugin:)
    bool versioned = false;                           // policy: versioned (a COW type); otherwise writer_pref
    std::optional<std::uint64_t> max_retained_tiles;  // versioned: warn when old versions keep more tiles alive
    // Files: plugin: a fw::File's data:// URI (a trailing '/' names a folder); store: a typed
    // resource's file, loaded at configure and saved at cleanup. The options below apply to either.
    std::string plugin;
    std::string store;
    bool create_if_missing = false;
    bool backup_on_open = false;
    std::optional<std::size_t> keep;  // backups kept (required with backup_on_open); the newest clean one is extra
    enum class AfterCrash { unset, use_as_is, restore_last_clean };
    AfterCrash after_crash = AfterCrash::unset;  // unset: use_as_is
    bool copy_on_open = false;                   // the users get a copy; the file itself is only read
    std::string validate;                        // a validator registered with FW_REGISTER_FILE_VALIDATOR
    UriScope scope;                              // a sub-graph's private resource: its data:// is the instance's own
};

struct BoxSpec {
    std::size_t workers = 2;
    Duration stop_timeout = 5s;  // driver join + drain on deactivate
    Duration stats_window = 1s;  // cross-handler blocking detection window
    // Samples a port needs before it is judged with the default allowed wait (mean arrival interval);
    // fewer samples carry over to the next window. Ports with an explicit MAX_WAIT are judged on any sample.
    std::size_t detection_min_samples = 20;
    // Taps: whether taps may record (to out://runs/<session>/<box>-<run>.mcap), and how many
    // tapped messages may wait for the tap thread before new ones are dropped
    bool tap_record = false;
    std::size_t tap_queue = 256;
    BoxPriority priority;
    // EOS over a cross-box connection: how long to wait for its last message once the sender reported it
    // ended (real time)
    Duration eos_timeout = 5s;
    // mode: job: how long activate waits for the boxes that receive this box's trigger / sync outputs (real time)
    Duration connect_timeout = 30s;
    std::map<std::string, ResourceSpec> resources;  // shared resources
    // A crashed process (carried out by fw_container's outer process): report, or restart after
    // restart_backoff (required), at most max_restarts times within restart_window (unset: no limit; window
    // unset: all restarts count)
    bool restart_on_crash = false;
    std::optional<Duration> restart_backoff;
    std::optional<std::size_t> max_restarts;
    std::optional<Duration> restart_window;
};

// What a box does once every block has ended
enum class Mode {
    service,  // stays active (default)
    job,      // fw_container stops the box and exits: 0, or 4 when a block is in error
};

struct QueueOverride {
    std::size_t depth = 1;
    std::optional<QueuePolicy> policy;
};

// Cross-box QoS override of one connection; unset fields keep the derived value
struct QosOverride {
    std::optional<Reliability> reliability;
    std::optional<std::size_t> depth;
};

// How a cross-box connection travels: over DDS, or a shared memory ring on this machine
enum class Link { ros, shm };
// The run's profile: the transport of cross-box connections without a link of their own
enum class Profile { dev, prod };
// The run's target (sim-protocol.md): real hardware, or a simulated world, where the blocks that touch hardware
// (devices, drivers) are replaced by bridges to the world
enum class Target { real, sim };
const char* to_string(Link l);
const char* to_string(Profile p);
const char* to_string(Target t);

// A robot's hardware parameters: robot.yaml's hardware:, by the names its author chose, as
// written (not converted). A number is kept as a double whatever YAML made of it (340 or 0.34).
struct HardwareEntry {
    enum class Kind { number, numbers, boolean, string };
    Kind kind = Kind::number;
    std::vector<double> numbers;  // number: one; numbers: the list
    bool boolean = false;
    std::string string;
    std::string unit;  // numbers only (one for a whole list); empty otherwise
    std::string doc;
    bool operator==(const HardwareEntry& o) const {
        return kind == o.kind && numbers == o.numbers && boolean == o.boolean && string == o.string && unit == o.unit;
    }
    bool operator!=(const HardwareEntry& o) const { return !(*this == o); }
};
using Hardware = std::map<std::string, HardwareEntry>;

// What a robot offers a graph (sim-protocol.md): its robot.yaml, or the world's description of one of
// its instances
struct RobotDescription {
    // A sensor, actuator or ground truth of the robot, by the name a block's sim: binds a port to
    struct Resource {
        std::string kind;       // the robot.yaml kind (imu, camera, ..., joint_velocity, custom); "truth"
        std::string type;       // its message type, e.g. sensor_msgs/msg/Imu
        std::string topic;      // relative to the instance's namespace: imu, wheels/cmd, truth/base_link
        bool actuator = false;  // written by fw (a command), else read
    };
    std::string name;  // robot.yaml's name: the robot's kind (is_robot_name)
    // Sensors (<name>; cameras and depth also <name>/camera_info), actuators (<name>) and truth/<link>
    std::map<std::string, Resource> resources;
    Hardware hardware;  // robot.yaml's hardware:
};

// The world a graph connects to under the sim target (the graph file's sim:, sim-protocol.md): its settings only.
// The robot it drives is GraphSpec::sim_robot(), from the graph's robots:.
struct SimSpec {
    enum class Mode { realtime, lockstep };
    Mode mode = Mode::realtime;
    // lockstep: how long a box waits for a step's data before it goes on without it (and reports it lost)
    Duration step_timeout = std::chrono::seconds(2);
};

inline constexpr const char* kDefaultBox = "box";

// The external ROS service of a ros_service_in / ros_service_out block
struct RosService {
    std::string name;                         // e.g. /localization/initialize
    std::optional<Duration> timeout;          // ros_service_in: required, the call's TIMEOUT
    std::optional<std::size_t> max_inflight;  // ros_service_in: the call's MAX_INFLIGHT (default 1)
};

// What a block does when it enters error; degraded never triggers it
enum class OnError {
    report,    // only report (default)
    restart,   // re-run a driver's run(), or rebuild an algorithm's instance, after restart_backoff
    stop_box,  // the whole box stops normally (deactivate, drained) and stays inactive with box health error
};

// A tap on an output: record to mcap and / or publish on /fw/tap/<box>/<block>/<port>; or on a resource,
// sampled every `period` on the ROS clock: /fw/tap/<box>/<resource>
struct TapSpec {
    std::string output;  // "block.port"
    bool record = false;
    bool publish = false;
    std::string resource;                // a resource tap: the resource (output stays empty)
    std::optional<Duration> period;      // a resource tap's sampling period (required there)
    std::string trace;                   // a behavior block's trace: BtTrace per tick, BtTreeInfo per activate
    std::string key;                     // a behavior block's key: "block/key", "block/subtree/key"; every write
    std::optional<Duration> checkpoint;  // a trace tap's checkpoint period, ROS clock (unset: 3s)
};

// What a check is about, for whoever marks it on the graph (the editor). code names the rules the editor treats
// on their own (R1..R6, type_mismatch, ...); empty for the rest, where the message says it all.
struct Where {
    std::vector<std::string> blocks;
    std::vector<std::string> ports;                          // block.port
    std::vector<std::pair<std::string, std::string>> edges;  // from, to, as the graph writes them
    std::vector<std::string> boxes;
    std::vector<std::string> resources;
    // Behavior blocks: the tree file (relative to graphs/), its node instance names and blackboard keys
    std::string tree;
    std::vector<std::string> nodes;
    std::vector<std::string> keys;
    std::string rule;
    Where& code(std::string c) {
        rule = std::move(c);
        return *this;
    }
};

struct TreeSpec;  // tree_file.hpp
namespace internal {
struct TreePlan;  // src/bt_plan.hpp
}  // namespace internal

struct GraphSpec {
    struct Block {
        std::string name;  // instance name
        std::string type;  // registered block name
        std::string box;   // its process box; empty: the default box "box"
        // Per-port queue override; an unset policy keeps the port's declared one (drop_oldest when undeclared)
        std::map<std::string, QueueOverride> queue;
        std::map<std::string, MaxWait> max_wait;  // per-port MAX_WAIT override
        std::map<std::string, RosPort> ros;       // ROS boundary blocks: per-port topic binding
        RosService service;                       // ROS service blocks
        std::optional<std::size_t> threads;       // THREADS override, at least 1
        // The kind key of the graph file (algorithm / driver / ros): checked against the registered kind; empty in
        // graphs built in code
        std::string kind;
        // Health: what to do on error; restart needs restart_backoff, and stops after max_restarts within
        // restart_window (unset: no limit; window unset: all restarts count)
        OnError on_error = OnError::report;
        std::optional<Duration> restart_backoff;
        std::optional<std::size_t> max_restarts;
        std::optional<Duration> restart_window;
        // Per trigger / sync input: degraded when no data arrived for this long (ROS clock) since activate
        std::map<std::string, Duration> input_timeout;
        // Built-in `when` ports: the port's INIT, set by the graph
        std::map<std::string, bool> init;
        std::string op;  // fw/Compare: lt, le, gt, ge, eq or ne
        // Actuators: per command port, the WATCHDOG time instead of the registered one (zero: none)
        std::map<std::string, Duration> watchdog;
        // Devices: whether it is opened during a replay or a job (unset: not when the graph has an mcap driver
        // or is a job); and, outside a group, how often it reads instead of its registered PERIOD
        std::optional<bool> actuate;
        std::optional<Duration> period;
        // mcap drivers: the files to play (absolute)
        std::vector<std::string> files;
        // Filesystem plugin instances, made from the graph's URI connections when the container is created:
        // the URI (without :port), the file it names (absolute) and its fragment (JSON Pointer, without #)
        std::string uri, path, fragment;
        std::optional<ConfigOverrides> overrides;  // config:// of a sub-graph instance with its config pin connected
        // Shared resources, from the graph's resource connections when the container is created: resource
        // port -> the box's resource it uses
        std::map<std::string, std::string> resources;
        // Behavior blocks: kind "tree", type its tree file (relative to graphs/), the parsed tree with its
        // SubTrees; and the block's descriptor, made from the tree's interface when the container is created, with
        // the compiled tree its executor runs
        std::shared_ptr<const TreeSpec> tree;
        std::shared_ptr<const BlockDescriptor> behavior;
        std::shared_ptr<const internal::TreePlan> plan;
        // The sim target (sim-protocol.md): port -> the world resource it is bound to (a key of its robot's resources).
        // Under the sim target a block with bindings is replaced by a bridge with its ports, made when the container
        // is created (bridge); under the real target they are not used.
        std::map<std::string, std::string> sim;
        std::vector<Target> targets;  // the targets it exists in; empty: all
        std::shared_ptr<const BlockDescriptor> bridge;
        // Its FW_HARDWARE fields under another name on the robot: field -> robot.yaml hardware
        // entry. A field it does not name takes the entry of its own name.
        std::map<std::string, std::string> hardware;
        std::string robot;  // the robot (GraphSpec::robots) its sim: and hardware belong to; empty: the only one
    };
    // A robot the graph runs on (the graph file's robots:), the same under both targets
    struct Robot {
        std::string name;  // the graph's name for it: robot://<name>/hardware
        std::string kind;  // robot.yaml's name:
        std::string file;  // its robot.yaml, absolute; empty when the graph names it only (robots: r: { kind: rover })
        std::string instance;  // the world's instance (and namespace) under the sim target; empty: the only one
        // What it offers. described: known before the world is, from its robot.yaml (read with the graph). Named
        // only (or a robot.yaml with errors), they come from the world's description of the instance when a box
        // connects (check_world), and fw check leaves its bindings to that.
        bool described = false;
        std::map<std::string, RobotDescription::Resource> resources;
        Hardware hardware;  // robot.yaml's hardware:; named only: what the world sent, when a box connects
    };
    std::vector<Robot> robots;  // phase 1: at most one (several: "multi-robot is not supported yet")
    struct Edge {
        // "block.output", a URI ("config://cam.yaml", "map://site.db:snapshot"), or a resource of the box
        // ("atlas", to a resource port: atlas -> tracking.atlas)
        std::string from;
        std::string to;                      // "block.input", or a URI: a filesystem plugin's write port
        std::optional<QosOverride> qos;      // cross-box connections only
        std::optional<QueueOverride> queue;  // into a URI only: the write port's queue (a block's is in its queue:)
        std::optional<Link> link;            // cross-box connections only; unset: the run's profile decides
        UriScope scope;                      // written in a sub-graph: where its URIs resolve
    };

    // Declared boxes. Undeclared, the default box "box" has default settings; once any box is declared,
    // every block names a declared box (blocks without one are in "box", which must then be declared).
    std::map<std::string, BoxSpec> boxes;
    std::vector<Block> blocks;
    std::vector<Edge> edges;
    std::vector<TapSpec> taps;  // initial taps; Container::set_tap changes them while running
    // Control-loop groups: blocks of one box run one after the other on the group's own thread, once
    // per period: its devices read, its members' PERIOD handlers are called, then each member runs what it got
    struct Group {
        std::string name;
        Duration period{};
        std::vector<std::string> blocks;
        double jitter_warn = 0.1;        // a start later than this part of the period is warned about
        std::optional<int> rt_priority;  // SCHED_FIFO 1..99 for its thread
        std::optional<int> cpu;          // the CPU its thread is pinned to
    };
    std::vector<Group> groups;
    Mode mode = Mode::service;
    bool use_sim_time = false;  // the graph's use_sim_time (an mcap driver requires it)
    // The run's profile (fw_container --profile); not part of the graph file
    Profile profile = Profile::dev;
    // The run's target (fw_container --target, sim-protocol.md); not part of the graph file. Blocks whose targets
    // leave it out are removed, with their connections, when the container is created.
    Target target = Target::real;
    // The world's settings (the graph file's sim:); set when the graph has a sim target: sim:, or a block bound to
    // the world
    std::optional<SimSpec> sim;
    // The robot the sim target drives (phase 1: the graph's only robot); null when the graph names none
    Robot* sim_robot() { return robots.empty() ? nullptr : &robots.front(); }
    const Robot* sim_robot() const { return robots.empty() ? nullptr : &robots.front(); }
    // Cores of the target machine, for the thread budget check (the graph file's cores). Unset: this machine's
    std::optional<std::size_t> cores;
    // The project root: URIs name files under it (x://a.yaml -> <root>/x/a.yaml). The graph file's
    // folder upwards to the first package.xml; graphs built in code set it when they use URIs.
    std::string root;
    // Writable runtime directory (FW_RUNTIME_DIR) when `root` is a read-only installed package directory; empty or
    // equal to `root` in development workspaces.
    std::string runtime_root;
    // The graph file it was read from (absolute) and its text and sha256, for recordings; empty for
    // graphs built in code
    std::string file, file_text, file_sha256;
    // Filled when the container is created (one writer per file): resolved path -> who writes it
    std::map<std::string, std::string> written_files;
    std::map<std::string, Where> written_at;  // ... and where the graph says so

    // Declares a box (if needed) and returns its settings: g.box("slam").workers = 4;
    BoxSpec& box(const std::string& name) { return boxes[name]; }
    GraphSpec& add(std::string name, std::string type, std::string box = {}) {
        GraphSpec::Block b;
        b.name = std::move(name);
        b.type = std::move(type);
        b.box = std::move(box);
        blocks.push_back(std::move(b));
        return *this;
    }
    // A behavior block running a parsed tree (parse_tree_file / parse_tree_text)
    GraphSpec& add_tree(std::string name, std::shared_ptr<const TreeSpec> tree, std::string box = {});
    // A block instance by name; throws std::out_of_range
    Block& block(const std::string& name) {
        for (auto& b : blocks)
            if (b.name == name) return b;
        throw std::out_of_range("fw: no block instance '" + name + "' in the graph");
    }
    GraphSpec& connect(std::string from, std::string to, std::optional<QosOverride> qos = {}) {
        // By field name: Edge's optional fields are added in the middle as it grows (queue came before link)
        Edge e;
        e.from = std::move(from);
        e.to = std::move(to);
        e.qos = qos;
        edges.push_back(std::move(e));
        return *this;
    }
    GraphSpec& tap(std::string output, bool record, bool publish) {
        TapSpec t;
        t.output = std::move(output);
        t.record = record;
        t.publish = publish;
        taps.push_back(std::move(t));
        return *this;
    }
    GraphSpec& tap_resource(std::string resource, Duration period, bool record, bool publish) {
        TapSpec t;
        t.resource = std::move(resource);
        t.period = period;
        t.record = record;
        t.publish = publish;
        taps.push_back(std::move(t));
        return *this;
    }
};

// ---- Logging, clock ----
enum class Severity { info, warning, error };
using LogSink = std::function<void(Severity, const std::string&)>;

// ROS clock time. The core uses system time; the ROS boundary supplies ROS / simulated time.
class Clock {
public:
    virtual ~Clock() = default;
    virtual Time now() const = 0;
    // Simulated time (use_sim_time): it moves only when the time source says so, so PERIOD waits for
    // Container::clock_changed() instead of a real-time deadline
    virtual bool simulated() const { return false; }
};

class SystemClock final : public Clock {
public:
    Time now() const override;
};

// ---- Load-time checks ----
struct Diagnostic {
    Severity severity = Severity::error;
    std::string message;  // the text of LoadReport::errors / warnings
    Where where;
    int line = 0;  // in the graph file (or `file`), 1-based; 0: unknown
    int column = 0;
    std::string file = {};  // empty: the graph file; a tree file: its path relative to graphs/
};

// Threads against cores, for whoever shows it (the editor); the warnings are worked out from the same numbers
struct ThreadBudget {
    struct Box {
        std::string name;
        std::size_t workers = 0;
        std::size_t threads = 0;  // workers + THREADS - 1 of its blocks
    };
    std::size_t cores = 0;        // 0: not known
    bool cores_declared = false;  // false: this machine's
    std::size_t total = 0;
    std::vector<Box> boxes;
};

// A cross-box connection as the checks resolved it (fw check --json gives them to the editor): its QoS, what the graph
// overrides of it, and how far an override may go
struct ConnectionQos {
    std::string from, to;  // block.port, as the whole graph names them (a sub-graph's blocks: instance/block)
    std::string from_box, to_box;
    std::optional<Link> link;  // written on the connection; otherwise the run's profile decides
    Reliability reliability = Reliability::best_effort;
    std::size_t depth = 0;
    bool latest = false;                    // into a latest input: transient_local, depth 1
    std::optional<QosOverride> overridden;  // the graph's qos: on it
    std::optional<std::size_t> stream;      // the output's STREAM(n): an override may not go below reliable, depth n
    bool job = false;                       // mode: job: always reliable
};

struct LoadReport {
    std::vector<std::string> errors;
    std::vector<std::string> warnings;
    std::vector<Diagnostic> diagnostics;  // the same, in the order found
    std::optional<ThreadBudget> budget;   // once the graph resolved
    // Behavior blocks' tree files (relative to graphs/): each key's type ID as the checks settled it, empty when not
    // known (fw check --json gives them to the editor)
    std::map<std::string, std::map<std::string, std::string>> tree_keys;
    std::vector<ConnectionQos> connections;  // once the graph resolved
    bool ok() const { return errors.empty(); }
    void error(Where where, std::string message) {
        errors.push_back(message);
        diagnostics.push_back({Severity::error, std::move(message), std::move(where)});
    }
    void warning(Where where, std::string message) {
        warnings.push_back(message);
        diagnostics.push_back({Severity::warning, std::move(message), std::move(where)});
    }
    // Reports a diagnostic placed in a file of its own (a tree file); info goes to notes
    void add(Diagnostic d) {
        (d.severity == Severity::error     ? errors
         : d.severity == Severity::warning ? warnings
                                           : notes)
            .push_back(d.message);
        diagnostics.push_back(std::move(d));
    }
    std::vector<std::string> notes;  // Severity::info: what fw check prints as note:
};

// ---- Statistics ----
// Cumulative since configure. Percentiles come from a fixed log histogram (about 12% resolution);
// show them with `count`, since a p95 of a few samples is just the maximum.
struct LatencyStats {
    std::uint64_t count = 0;
    Duration mean{};
    Duration p95{};
    Duration max{};
};

struct PortStats {
    std::string block;
    std::string port;
    std::uint64_t received = 0;
    std::uint64_t dropped = 0;        // queue overflow
    std::uint64_t coalesced = 0;      // COALESCE ports: items replaced by a newer one (not counted as dropped)
    std::uint64_t discarded = 0;      // blocked items discarded when draining
    std::uint64_t expired = 0;        // SERVES ports: requests whose call ended (timeout) before the provider took them
    bool blocking_detection = false;  // cross-handler blocking detection applies to this port
    std::size_t detection_records = 0;    // records held for that detection (bounded by one stats window)
    LatencyStats wait;                    // runnable -> start of the handler (real time): the delay the scheduler adds
    LatencyStats blocked;                 // arrival -> runnable, for items that waited for a latest input (real time)
    std::uint64_t sync_unmatched = 0;     // sync ports: items no group took
    std::uint64_t sync_out_of_order = 0;  // sync ports: items whose stamp did not increase
};

// A group of a block's sync ports (each ON_SYNC has one). span is in ns of stamps, not a time waited.
struct SyncStats {
    std::string block;
    std::string handler;              // its ON_SYNC's
    std::uint64_t groups = 0;         // aligned groups
    std::uint64_t timeouts = 0;       // incomplete groups given to SYNC_TIMEOUT
    std::uint64_t ready_dropped = 0;  // groups dropped from a full queue while waiting for a latest input
    LatencyStats span;                // newest minus oldest stamp of each aligned group
};

// Data age at each output: ROS clock when sent minus the envelope stamp. It includes everything before the
// framework (sensor, driver) and is only meaningful on a real-time clock synchronised with the stamps;
// stamps overridden by the algorithm, forwarded envelopes and PERIOD outputs change its meaning.
struct OutputStats {
    std::string block;
    std::string port;
    std::uint64_t sent = 0;
    LatencyStats age;
    std::uint64_t stamp_in_future = 0;  // negative age: the stamp's clock is ahead of the ROS clock
};

struct HandlerStats {
    std::string block;
    std::string handler;
    std::uint64_t calls = 0;
    std::uint64_t exceptions = 0;
    std::uint64_t coalesced_ticks = 0;    // PERIOD ticks merged because the previous one had not run yet
    std::uint64_t discarded_ticks = 0;    // blocked PERIOD ticks discarded when draining
    std::uint64_t blocking_warnings = 0;  // cross-handler blocking warnings on its trigger port
    Duration exec_total{};
    Duration exec_max{};
};

// Actuators: when SAFE_STOP was called, per StopReason (deactivate, error, watchdog, emergency, eos), and the
// commands not given to the handlers while the emergency latch holds
struct ActuatorStats {
    std::string block;
    bool latched = false;  // an emergency stop holds it until the next activate
    std::array<std::uint64_t, kStopReasons> safe_stops{};
    std::uint64_t latched_commands = 0;
    std::uint64_t watchdog_trips = 0;
};

// Devices: what was written and read, and what was sent to it while it was not opened (a replay or job)
struct DeviceStats {
    std::string block;
    bool drives = true;  // false: a replay or job without actuate: true; it is not opened
    std::uint64_t writes = 0, write_errors = 0;
    std::uint64_t reads = 0, read_errors = 0;
    std::uint64_t suppressed = 0;
};

// Control-loop groups, since configure. start_delay: how late each cycle started on the ROS clock;
// cycle_time: how long it ran (real time); longest_gap: the longest time from one cycle's start to the next, which
// also holds a pause that skipped periods (compare it with an actuator's WATCHDOG). None is measured in simulated time.
struct GroupStats {
    std::string name;
    Duration period{};
    std::uint64_t cycles = 0;
    std::uint64_t late_starts = 0;  // started later than jitter_warn of the period
    std::uint64_t overruns = 0;     // ran longer than the period
    std::uint64_t skipped = 0;      // periods missed, not caught up
    std::uint64_t aborted = 0;      // cycles cut short by a member that threw
    LatencyStats start_delay;
    LatencyStats cycle_time;
    Duration longest_gap{};
};

// Call connections: every call ends in exactly one of ok / failed / timeout / unavailable / busy /
// abandoned; late counts replies that arrived after the caller had its answer (usually a timeout).
struct CallStats {
    std::string block;
    std::string port;
    std::uint64_t sent = 0, ok = 0, failed = 0, timeouts = 0, unavailable = 0, busy = 0, abandoned = 0, late = 0;
    // Replies to calls of an instance that has since been restarted: counted by status above, not delivered
    std::uint64_t orphaned = 0;
};

// Where a block's health comes from. Each source is cleared only by itself; the block's health is the worst.
enum class HealthSource {
    report,      // ctx.report()
    exceptions,  // handlers threw in the last stats window
    driver,      // a driver's run() returned without ctx.eos() or threw
    lifecycle,   // ON_DEACTIVATE / ON_CLEANUP threw, or a restart failed
    input,       // input_timeout
    ros,         // ROS boundary: incompatible QoS, zero stamps, an unavailable external service
    ticks,       // a behavior block's trigger / wake queue overflowed; cleared at activate
    actuator,    // an actuator stopped: watchdog (degraded, until the next command), an emergency stop (error,
                 // until the next activate), SAFE_STOP threw or its stop values could not be written (error)
};
inline constexpr std::size_t kHealthSources = 8;
const char* to_string(HealthSource s);
const char* to_string(Health h);

struct HealthEntry {
    HealthSource source;
    Health health = Health::ok;
    std::string message;
};

struct BlockHealth {
    std::string block;
    Health health = Health::ok;        // the worst of its sources
    std::string message;               // the worst source's message
    std::vector<HealthEntry> sources;  // the sources that are not ok
    std::uint64_t restarts = 0;        // on_error: restart
    Duration restart_time{};           // total time spent restarting (instance rebuilt, or driver restarted)
};

// Cross-box connections
struct RemoteOutStats {
    std::string block;
    std::string port;
    std::string topic;
    std::uint64_t sent = 0;
    std::uint64_t failed = 0;     // serialization or publish failures
    LatencyStats serialize;       // time to serialize and publish, on the worker that ran the handler
    std::uint64_t bytes = 0;      // serialized size, total (mean: bytes / sent)
    std::uint64_t max_bytes = 0;  // the largest message: large state is better kept in one box
};

struct RemoteInStats {
    std::string topic;    // one subscription per (source output, this box, latest or not)
    bool latest = false;  // the subscription for latest inputs (transient_local, from activate to deactivate)
    std::uint64_t received = 0;
    std::uint64_t lost = 0;           // sequence gaps: dropped on the way (best_effort)
    std::uint64_t not_active = 0;     // arrived while the box was not active (deactivate)
    std::uint64_t type_mismatch = 0;  // the content type differs from the expected one (block versions differ)
    std::uint64_t malformed = 0;      // envelope or content could not be deserialized
    std::uint64_t dropped = 0;        // given up while waiting for a worker: the ingress lane was full
    std::uint64_t after_end = 0;      // came after the input ended (past eos_timeout): turned away
};

// ROS boundary topics
struct RosInStats {
    std::string block;
    std::string port;
    std::string topic;
    std::uint64_t received = 0;
    std::uint64_t zero_stamp = 0;        // stamp: header, header.stamp was zero: dropped
    std::uint64_t not_active = 0;        // arrived while the box was not active
    std::uint64_t malformed = 0;         // could not be deserialized
    std::uint64_t qos_incompatible = 0;  // a publisher's QoS is incompatible with the subscription
    std::uint64_t dropped = 0;           // given up while waiting for a worker: the ingress lane was full
    std::uint64_t old_epoch = 0;         // the sim target: the world's data from before a reset, arriving after it
};

struct RosOutStats {
    std::string block;
    std::string port;
    std::string topic;
    std::uint64_t sent = 0;
    std::uint64_t failed = 0;            // serialization or publish failures
    std::uint64_t qos_incompatible = 0;  // a subscriber's QoS is incompatible with the publisher
    LatencyStats serialize;              // time to serialize and publish, on the worker that sent it
};

// ROS services: ros_service_in requests from external clients; ros_service_out forwarded calls
struct RosServiceStats {
    std::string block;
    std::string service;
    std::uint64_t requests = 0;
    std::uint64_t unanswered = 0;   // ros_service_in: failed calls left without a response (no on_error)
    std::uint64_t unavailable = 0;  // ros_service_out: the external service was not available
};

// Shared resources
struct ResourceStats {
    std::string name;
    std::string type;
    std::uint64_t reads = 0, writes = 0;  // locks taken
    std::uint64_t version = 0;            // writes so far (its version port's last value)
    LatencyStats wait;                    // waiting for the lock (handlers that had to wait)
    LatencyStats hold;                    // holding it
    // policy: versioned: tiles of the current version, and tiles old versions or copies keep alive (bytes:
    // sizeof(Tile) each, approximate)
    bool versioned = false;
    std::int64_t tiles = 0, bytes = 0, retained_tiles = 0, retained_bytes = 0;
};

// Filesystem plugins with write ports. Writes and their time per handler are in HandlerStats, received and
// dropped per port in PortStats; these are the totals.
struct PluginWriteStats {
    std::string block;           // the plugin instance (its URI)
    std::uint64_t writes = 0;    // write handler calls (write ports and SERVES)
    std::uint64_t bytes = 0;     // as the plugin reported them (PluginContext::wrote)
    std::uint64_t dropped = 0;   // dropped at its write ports
    std::size_t max_queued = 0;  // the most items waiting at once
    LatencyStats write;          // time of each write handler call
    std::string last_error;      // its health message while degraded or in error
};

struct TapStats {
    std::string block;
    std::string port;
    std::string topic;
    bool record = false;
    bool publish = false;
    bool stream = false;
    std::uint64_t queued = 0;
    std::uint64_t written = 0;        // handed to the recorder / publisher
    std::uint64_t dropped = 0;        // the tap queue was full, or left over when deactivate ran out of time
    std::uint64_t failed = 0;         // the view conversion, serialization or the sink threw
    std::uint64_t stamp_invalid = 0;  // a negative envelope stamp (recorded with publish_time 0)
    std::uint64_t bytes = 0;
    // A resource tap (block is the resource, port empty): samples taken, and those skipped as unchanged
    std::uint64_t sampled = 0;
    std::uint64_t unchanged = 0;
};

struct BlockThreadStats {
    std::string block;
    std::size_t threads = 1;             // THREADS, after the graph's override
    std::size_t pool = 0;                // threads of its fw::parallel_for pool (0 until first used)
    std::int64_t configure_created = 0;  // process threads added by its constructor, ON_CONFIGURE and ON_ACTIVATE
};

struct ProcessThreadStats {
    bool checked = false;        // false: unsupported platform, or several boxes in this process
    std::int64_t current = 0;    // process threads at the last check
    std::int64_t baseline = 0;   // after activate
    std::int64_t framework = 0;  // added by the framework since (fw::parallel_for pools)
    std::int64_t allowed = 0;    // declared threads not yet created at the baseline
};

// A behavior block: its nodes and keys as of the end of one tick (the snapshot the last stats() asked for)
struct TreeNodeStats {
    std::string path;  // instance path (approach/MoveTo)
    std::string kind;  // as the tree file writes it (Sequence, MoveTo)
    bt::Status status = bt::Status::IDLE;
    bt::Status last_result = bt::Status::IDLE;  // the last status it returned
    std::uint64_t last_tick = 0;                // the tick that last ticked it (0: never)
    std::uint64_t ticks = 0, success = 0, failure = 0, running = 0, skipped = 0;
    std::uint64_t missing_input = 0, bad_status = 0, exceptions = 0;
    Duration exec_total{}, exec_max{};  // leaves: time in their handlers
};

struct TreeKeyStats {
    std::string name;                  // SubTree keys prefixed (approach/target)
    std::vector<std::string> aliases;  // a SubTree's interface keys remapped to this one (approach/target for "{goal}")
    std::string type;
    std::uint64_t writes = 0;  // since activate (an init counts as one)
    bool has_value = false;
    Time stamp;
    std::string value;  // literal types as YAML; .msg types as YAML, cut at 256 characters; in-process types: empty
};

struct TreeFileStats {
    std::string path;  // relative to graphs/
    std::string sha256;
};

struct TreeStats {
    std::string block;
    std::string tree;  // relative to graphs/
    std::string sha256;
    std::vector<TreeFileStats> files;  // the tree file, then each SubTree file once (what runs, for the editor)
    std::uint64_t tick_seq = 0;        // ticks since activate
    bt::Status root = bt::Status::IDLE;
    Duration root_running{};           // how long the root has been RUNNING (0 otherwise)
    std::uint64_t snapshot_tick = 0;   // the tick the nodes and keys below are from
    std::vector<TreeNodeStats> nodes;  // by node index (BtTrace)
    std::vector<TreeKeyStats> keys;
};

struct BoxStats {
    std::vector<PortStats> ports;
    std::vector<SyncStats> syncs;
    std::vector<RemoteOutStats> remote_out;
    std::vector<RemoteInStats> remote_in;
    std::vector<RosInStats> ros_in;
    std::vector<RosOutStats> ros_out;
    std::vector<RosServiceStats> ros_services;
    std::vector<TapStats> taps;
    std::vector<ResourceStats> resources;
    std::vector<PluginWriteStats> plugin_writes;
    std::int64_t tiles_total = 0, tile_bytes_total = 0;  // every fw::TiledMap tile in the process
    std::vector<BlockThreadStats> threads;
    ProcessThreadStats process_threads;
    std::vector<CallStats> calls;
    std::vector<BlockHealth> health;
    std::vector<OutputStats> outputs;
    std::vector<HandlerStats> handlers;
    std::vector<TreeStats> trees;  // behavior blocks
    std::vector<ActuatorStats> actuators;
    std::vector<DeviceStats> devices;
    std::vector<GroupStats> groups;
    std::uint64_t discarded_blocked = 0;  // blocked data discarded when draining
    // The box: error while stopped by a block's on_error: stop_box (until it is activated again) or after a
    // lifecycle callback threw at cleanup; otherwise the worst of its blocks
    Health box_health = Health::ok;
    std::string box_message;
};

enum class LifecycleState { unconfigured, inactive, active, needs_restart, finalized };

enum class Result {
    ok,
    error,             // the transition failed; see the log
    restart_required,  // stop_timeout exceeded: the process must be restarted
};

// Result of Container::push: the cross-box receiver counts rejections by reason
// ended: a cross-box input that already ended (its sender's last message arrived, or eos_timeout
// passed without it) turns away what comes after, until the next activate
enum class PushResult { accepted, not_active, no_such_port, type_mismatch, zero_stamp, ended, old_epoch };

const char* to_string(PushResult r);

// A cross-box connection seen from this box. The ROS boundary creates one publisher per RemoteOut
// and one subscription per RemoteIn; indices are stable from configure to cleanup.
struct RemoteEndpoint {
    std::string topic;  // /_fw/<source box>/<block>/<port>
    TypeId wire;        // content type (.msg form)
    TypeId type;        // port type (differs from wire for TypeAdapter types)
    const WireCodec* codec = nullptr;
    Reliability reliability = Reliability::best_effort;
    std::size_t depth = 1;
    Durability durability = Durability::volatile_;  // transient_local when a connection feeds a latest input
    // RemoteIn only: feeds latest inputs only. Its subscription is transient_local and lives from activate to
    // deactivate, so each activation gets the source's last message; otherwise it lives from configure.
    bool latest = false;
    // RemoteOut only: a connection feeds a trigger / sync input. Only then is a never-ending source behind it a
    // trigger source of its box, as for connections inside the box
    bool feeds_trigger = false;
    // RemoteOut only: the boxes those trigger / sync connections go to; and every box a connection goes to
    std::vector<std::string> receivers;
    std::vector<std::string> to_boxes;
    // RemoteIn: how this subscription's messages come. RemoteOut: ros when some connection goes over DDS (a
    // publisher), shm_readers the ring's readers ("<box>#latest" / "<box>#stream", one per subscription a box
    // would have); an output can have both
    Link link = Link::ros;
    bool over_ros = false;
    std::vector<std::string> shm_readers;
};

// Events the ROS boundary reports for a RemoteIn
// dropped: the ingress lane was full (post_ingress), the oldest waiting message was given up
enum class RemoteEvent { lost, type_mismatch, malformed, dropped };

// A ROS boundary port of this box: a ROS input block's output, subscribed, or a ROS output block's
// input, published. Indices are stable from configure to cleanup.
struct RosEndpoint {
    std::string block;
    std::string port;
    std::string topic;
    TypeId wire;  // .msg form
    TypeId type;  // port type
    const WireCodec* codec = nullptr;
    RosStamp stamp = RosStamp::receive;
    Reliability reliability = Reliability::reliable;
    std::size_t depth = 10;
    Durability durability = Durability::volatile_;
    bool tf = false;  // a tf_out port: published inside a TFMessage on /tf or /tf_static (topic), shared per box
};

enum class RosEvent { malformed, qos_incompatible, dropped };

// A ROS service block of this box; indices are stable from configure to cleanup
struct RosServiceEndpoint {
    std::string block;
    std::string service;
    TypeId request;
    TypeId response;
    const void* ops = nullptr;  // fw::ros::ServiceOps
};

// A tapped output of this box; indices are stable from configure to cleanup, new taps are appended
struct TapEndpoint {
    std::string block;
    std::string port;
    std::string topic;  // /fw/tap/<box>/<block>/<port>
    TypeId type;        // port type
    TypeId schema;      // what is recorded: the .msg form, or the view
    bool view = false;
    bool record = false;
    bool publish = false;
    bool stream = false;    // to fw_agent, for the viewer
    bool resource = false;  // a resource tap: block is the resource, port is empty
    Duration period{};      // its sampling period
};

// Completes a call that crosses the ROS boundary
using RosCallDone = std::function<void(CallStatus, AnyMsg response, std::string error)>;

// This process's run id: random, drawn once per process, never 0; recordings are named by it
std::uint64_t process_run_id();

// A box's tap recording for one configure: its file, and what makes it self-describing
struct TapRecording {
    std::string path;                        // <root>/out/runs/<session>/<box>-<run>.mcap
    std::string session;                     // the session id
    std::map<std::string, std::string> run;  // the fw_run metadata
    struct Attachment {
        std::string name, media_type, data;
    };
    std::vector<Attachment> attachments;  // the graph file, the trees, the manifest fragment
};

// The ROS boundary's ingress: one per subscription, made by Container::ingress_lane
class IngressLane;

class Container {
public:
    struct Options {
        std::shared_ptr<Clock> clock;  // default: SystemClock
        LogSink log;                   // default: stderr
        std::string box{};             // the box this container runs; empty: the only box of the graph
        // Sends a cross-box output (index into remote_outputs()), called on the worker after the handler
        // returned; returns the serialized size. It may throw; the failure is counted and logged.
        // Unset: cross-box outputs are dropped.
        std::function<std::size_t(std::size_t, const AnyMsg&)> egress{};
        // Publishes to a ROS output (index into ros_outputs()), called where the message is delivered: on the
        // worker after the handler returned, or on the thread of a cross-box / ROS receive. It may throw; the
        // failure is counted and logged. Unset: ROS outputs are dropped.
        std::function<void(std::size_t, const AnyMsg&)> ros_egress{};
        // Forwards a call to a ros_service_out's external service (index into ros_services_out()); done is called
        // once with the outcome, from any thread. Returns a function that forgets the pending ROS request, used
        // when the call ends without its reply. Unset: such calls are answered unavailable.
        std::function<std::function<void()>(std::size_t, const AnyMsg&, RosCallDone)> ros_call{};
        // Records / publishes one tapped message (index into taps(); the endpoint as it was when the message was
        // queued), serialized, on the box's tap thread. It may throw; the failure is counted and logged once.
        std::function<void(std::size_t, const TapEndpoint&, const AnyMsg&, const std::uint8_t*, std::size_t)>
            tap_sink{};
        // On the box's tap thread, between messages, about every 100 ms from a tapped message on for as long as it
        // returns true: the recorder brings what it holds to the file, so a process that ends abnormally
        // loses little, and says whether it still holds something. False: not called again until the next tapped
        // message, so a box that records nothing does not wake for it. It may throw (it is called again).
        std::function<bool()> tap_tick{};
        // A block's health changed, from any thread; read stats() for the details (the ROS boundary
        // publishes /diagnostics). It must only hand the event on.
        std::function<void()> health_changed{};
        // A block with on_error: stop_box entered error: the box should deactivate. Called from the
        // scheduler, so it must not deactivate in place: the ROS boundary runs its lifecycle transition on
        // another thread. Unset: the container deactivates itself on a thread of its own.
        std::function<void(const std::string& why)> stop_request{};
        // EOS, from any thread; they must only hand the event on. remote_output_ended: a cross-box output
        // (index into remote_outputs()) ended, nothing more is sent on it. eos_done: every block of the box has
        // ended (the box may still be recording taps: wait_idle).
        std::function<void(std::size_t)> remote_output_ended{};
        std::function<void()> eos_done{};
        // Called by activate before anything runs: input is taken and queued; no handler, timer or driver
        // has started. false: none of them start, activate returns error with the box active: deactivate it.
        std::function<bool()> before_start{};
        // The time an mcap driver plays: the ROS boundary publishes /clock and sets the node's clock
        std::function<void(Time)> clock_sink{};
    };

    explicit Container(GraphSpec graph);
    Container(GraphSpec graph, Options options);
    ~Container();
    Container(const Container&) = delete;
    Container& operator=(const Container&) = delete;

    // Static checks, also run by configure()
    LoadReport validate() const;

    // Lifecycle transitions
    Result configure();
    Result activate();
    // The sim target: the world started over after a reset. The next activate drops the world's data from before it
    // that is still on its way: on each ROS input, what is stamped at or after the time the box stopped, until the
    // first message stamped earlier (the new epoch's), and for at most 1 s
    void world_started_over();
    // ... but not on this input (an index of ros_inputs()): all the world sent on it before the reset has arrived
    // (lockstep counts it), so the next message is of the new epoch
    void ros_input_drained(std::size_t ros_in);
    Result deactivate();
    Result cleanup();
    Result shutdown();
    LifecycleState state() const;
    // The same without waiting for a transition in progress (it may be about to change): for callers that must not
    // block while the box activates, e.g. a callback a job's activate waits on
    LifecycleState state_now() const;

    // Delivers a message to an input port from outside the box ("block.input"), as the ROS boundary does.
    // Thread-safe against lifecycle transitions; only accepted while active (deactivate stops external input
    // before draining). Takes Msg<T> (built with fw::make_msg) so the payload is never a const object.
    template <class T>
    PushResult push(const std::string& port, Msg<T> msg) {
        return push_any(port, std::move(msg).any());
    }
    // Type-erased form, for the cross-box receiver
    PushResult push_any(const std::string& port, AnyMsg msg);

    // Cross-box connections of this box, valid from configure to cleanup
    std::vector<RemoteEndpoint> remote_outputs() const;

    // Filesystem plugins reading this file read it again (ON_FILE_CHANGED), as when it changed: e.g. the pending
    // parameter layer changed. From any thread.
    void reload_file(const std::string& path);
    std::vector<RemoteEndpoint> remote_inputs() const;
    // Delivers a received cross-box message to every input it feeds in this box
    PushResult push_remote(std::size_t remote_in, AnyMsg msg);
    // The sender of a cross-box input reported it ended and its last message arrived (or eos_timeout passed):
    // EOS reaches the inputs it feeds
    void remote_input_ended(std::size_t remote_in);
    // Every block has ended since the box was activated
    bool eos_done() const;
    // The tap recording of this configure: its file; empty when the box does not record (or its session
    // is unusable, which configure reported)
    std::string tap_record_path() const;
    // ... and what the file carries about the run; null when there is none
    std::shared_ptr<const TapRecording> tap_recording() const;
    // The ROS clock moved (simulated time: every /clock), so PERIOD is evaluated again
    void clock_changed();
    // Lockstep (sim-protocol.md): with the ROS clock at t, whether everything due at or before t has run (PERIOD
    // ticks, group cycles) and the box is idle (its work and its tap queue empty). False while not active.
    bool settled(Time t);
    // When something of the box is next due on the ROS clock: a PERIOD tick, a tree's deadline, a group cycle, a
    // watchdog or an input_timeout; empty when nothing is
    std::optional<Time> next_due();
    // What crossed the box's boundary since configure, per index of ros_inputs(), ros_outputs(), remote_inputs()
    // and remote_outputs(): every message that arrived (handled or not) and every one sent or tried
    struct FlowCounts {
        std::vector<std::uint64_t> ros_in, ros_out, remote_in, remote_out;
        friend bool operator==(const FlowCounts& a, const FlowCounts& b) {
            return a.ros_in == b.ros_in && a.ros_out == b.ros_out && a.remote_in == b.remote_in &&
                   a.remote_out == b.remote_out;
        }
    };
    FlowCounts flow_counts() const;
    // The counts of a settled box: every message they count as arrived has been handled, and what it made the box
    // send is counted too. Empty while the box is not settled at t, or when something crossed its boundary meanwhile
    std::optional<FlowCounts> settled_counts(Time t);
    // Lockstep, for one waiting thread at a time (the sim target's stepping thread): waits until ready() holds or
    // until `until`, without polling. ready() is looked at again whenever what it reads may have changed: a count of
    // flow_counts(), the timer's PERIOD ticks or a group's cycles (settled, next_due), the box turned idle or its tap
    // queue emptied, or the box activated or deactivated; and after wake_waiter(). Returns ready()'s last value.
    bool wait_for_change(const std::function<bool()>& ready, std::chrono::steady_clock::time_point until);
    // Another thread changed what the waiter's ready() reads (a new step came, the stepping thread stops)
    void wake_waiter();
    void note_remote(std::size_t remote_in, RemoteEvent e, std::uint64_t n = 1);
    // The sender of a cross-box input uses another transport than this box (the boxes run
    // different profiles): the blocks it feeds are in error with source ros (message: why); ok clears it
    void remote_link_state(std::size_t remote_in, bool ok, const std::string& message = {});
    // ROS boundary ports of this box, valid from configure to cleanup
    std::vector<RosEndpoint> ros_inputs() const;
    std::vector<RosEndpoint> ros_outputs() const;
    // Delivers a message received on a ROS input. header_stamp: the message's header.stamp (types with a header);
    // the envelope stamp follows the port's RosStamp setting.
    // received: when it arrived (stamp: receive / header_or_receive); none: now.
    PushResult push_ros(std::size_t ros_in, std::shared_ptr<void> payload, std::optional<Time> header_stamp,
                        std::optional<Time> received = std::nullopt);
    // The box's ROS clock (Options::clock)
    Time now() const;
    // The ROS boundary's ingress: what a subscription received (deserialize, then push_remote
    // or push_ros) runs on the box's workers, in the order posted, one item at a time per lane; different lanes
    // run in parallel. A lane is made per subscription at configure and used until cleanup.
    std::shared_ptr<IngressLane> ingress_lane(std::size_t depth);
    // Queues work behind the lane's earlier items. It counts as unfinished work until it ran.
    // false when the box is not active: nothing was queued. With depth items waiting, the oldest is given up: its
    // `dropped` runs instead of its work, on the calling thread.
    bool post_ingress(IngressLane& lane, std::function<void()> work, std::function<void()> dropped);
    // The lane's turn on the calling thread, for work that takes less than waking a worker for it; leave_ingress()
    // ends it. In between it counts as unfinished work, and what is posted to the lane waits.
    // false: the box is not active, or the lane is at work or has items waiting, which come first
    bool enter_ingress(IngressLane& lane);
    void leave_ingress(IngressLane& lane);
    // qos_incompatible also reports the boundary block degraded, with detail (the offending QoS policy)
    void note_ros_in(std::size_t ros_in, RosEvent e, const std::string& detail = {});
    void note_ros_out(std::size_t ros_out, RosEvent e, const std::string& detail = {});
    // ROS service blocks of this box, valid from configure to cleanup
    std::vector<RosServiceEndpoint> ros_services_in() const;
    std::vector<RosServiceEndpoint> ros_services_out() const;
    // Calls on behalf of an external ROS client through a ros_service_in; done is called exactly once (also when
    // the box is not active: unavailable), possibly with internal locks held: it must only hand the outcome on.
    // The request's envelope stamp is the ROS clock on receipt. A call that does not end ok counts as unanswered
    // when the block has no on_error.
    PushResult call_ros(std::size_t service_in, std::shared_ptr<void> request, RosCallDone done);
    // The box this container runs, and its settings
    const std::string& box() const;
    const BoxSpec& box_spec() const;
    Mode mode() const;

    // Waits until the box is quiescent. Returns false on timeout.
    bool wait_quiescent(Duration timeout);
    // Waits until the box is idle: quiescent and the tap queue empty. Returns false on timeout.
    bool wait_idle(Duration timeout);

    // Taps. set_tap turns a tap on or off ("block.port"; both false: off) from configure to cleanup;
    // returns empty on success, else why the output cannot be tapped.
    std::string set_tap(const std::string& output, bool record, bool publish);
    // A resource tap: sampled every `period` on the ROS clock while active (both false: off)
    std::string set_resource_tap(const std::string& resource, bool record, bool publish, Duration period);
    // A behavior block's trace: /fw/tap/<box>/<block>/_trace and _tree_info; the tree info is sent when
    // it is turned on and at every activate
    std::string set_trace_tap(const std::string& block, bool record, bool publish);
    // A behavior block's key ("block/key", SubTree keys "block/approach/key"): every write
    std::string set_key_tap(const std::string& key, bool record, bool publish);
    std::vector<TapEndpoint> taps() const;

    // Streams: a tap's third destination, to fw_agent and the viewer, on while somebody watches.
    // kind: output ("block.port"), trace (a behavior block), key ("block/key"), resource (its tap's period: a
    // resource is streamed only while a tap with a period is on, or was turned on, since period is not guessed).
    // Returns empty on success, else why it cannot be streamed.
    enum class StreamKind { output, trace, key, resource };
    std::string set_stream(StreamKind kind, const std::string& name, bool on);
    // Turns every stream off (the agent went away: nobody watches any more)
    void clear_streams();
    // What a new watcher needs to begin with: a behavior block's tree info and a checkpoint (after its stream lost
    // messages too), a key's current value, a resource's next sample even when unchanged; nothing for an output
    void stream_resend(StreamKind kind, const std::string& name);
    // One streamed message, serialized, on the box's tap thread; the sink must only queue it. log_time: the box's
    // clock when written (what a recording's log time is). Unset (nullptr): streams go nowhere.
    struct StreamItem {
        std::size_t tap;        // index into taps()
        const TapEndpoint* ep;  // as it is
        StreamKind kind;        // what turned it on, and its name
        const std::string* name;
        bool trace;  // one of a behavior block's trace taps (_trace, _tree_info, _checkpoint)
        std::int64_t log_time;
        const std::uint8_t* data;
        std::size_t size;
    };
    void set_stream_sink(std::function<void(const StreamItem&)> sink);
    // Everything this box can tap or stream, from configure to cleanup
    struct Tappable {
        StreamKind kind;
        std::string name;     // as set_stream takes it
        std::string topic;    // a trace: its _trace topic
        std::string schema;   // the .msg type, or the view's
        bool period = false;  // a resource: whether it has a period, so it can stream
    };
    std::vector<Tappable> tappables() const;

    BoxStats stats() const;

    struct Core;

private:
    std::shared_ptr<Core> core_;
};

}  // namespace fw
