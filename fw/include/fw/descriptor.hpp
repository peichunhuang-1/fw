#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "fw/bt.hpp"
#include "fw/msg.hpp"
#include "fw/time.hpp"
#include "fw/type_id.hpp"

// ---- ABI anchor ----
// libfw_core defines fw_abi_v<N> for its own ABI version only, and every translation unit that includes this header
// refers to the one of the version it is compiled with. A library built against another version therefore fails at
// dlopen with an undefined fw_abi_v<old> (the loader reports it as an ABI mismatch), before any of its code runs:
// the descriptor's tag below is compared only after a descriptor has crossed, too late when its layout changed.
#define FW_ABI_VERSION 16
#define FW_ABI_CAT(a, b) FW_ABI_CAT_I(a, b)
#define FW_ABI_CAT_I(a, b) a##b
#define FW_ABI_ANCHOR FW_ABI_CAT(fw_abi_v, FW_ABI_VERSION)
extern "C" const char FW_ABI_ANCHOR;
namespace {
// Kept by `used` even where nothing reads it: the relocation is what makes the loader need the anchor
[[maybe_unused]] __attribute__((used)) const void* const fw_abi_anchor_ref = &FW_ABI_ANCHOR;
}  // namespace

namespace fw {

// ---- ABI ----
// Descriptors carry an ABI tag; fw_container compares it with its own at load time and rejects mismatches. Raise
// FW_ABI_VERSION (above) with every change to what a block library was compiled against: a descriptor's fields, a
// virtual function, a public class's layout.
inline constexpr std::uint32_t kAbiVersion = FW_ABI_VERSION;

#if defined(__aarch64__)
#define FW_ABI_ARCH "arm64"
#elif defined(__x86_64__)
#define FW_ABI_ARCH "amd64"
#else
#error "fw: unsupported architecture (arm64 / amd64 only)"
#endif

#if defined(__clang__)
#define FW_ABI_COMPILER "clang" FW_ABI_STR(__clang_major__)
#elif defined(__GNUC__)
#define FW_ABI_COMPILER "gcc" FW_ABI_STR(__GNUC__)
#endif
#define FW_ABI_STR(x) FW_ABI_STR_I(x)
#define FW_ABI_STR_I(x) #x

struct AbiTag {
    std::uint32_t version;
    const char* arch;
    const char* compiler;
};

// Values at the time the user's .so is compiled (header inline, so this is the user's build environment)
inline constexpr AbiTag kAbiTag{kAbiVersion, FW_ABI_ARCH, FW_ABI_COMPILER};

// ---- Ports ----
// The type of a generic port until the graph resolves it (built-in blocks only)
inline constexpr TypeId kTypeVar = "T";

enum class Trigger { trigger, latest, sync };
enum class QueuePolicy { drop_oldest, drop_newest };

struct QueueSpec {
    std::size_t depth;
    QueuePolicy policy;
};

// Allowed wait time (blocking detection); defaults to the mean arrival interval
struct MaxWait {
    bool unbounded = false;
    Duration value{};
};

// Serialization of a port type's .msg form, generated in the
// block's .so where the type is known; null when the type has no .msg form or the block was built without ROS 2.
struct WireCodec {
    // Where a serialized message goes: the memory for one of this size. Throws when there is none
    using Place = std::uint8_t* (*)(void* ctx, std::size_t size);
    // Writes the CDR (with its encapsulation header) of the payload's .msg form where `place` says, which is asked
    // once; returns its size, throws on failure.
    // header_stamp set: written to the top-level header.stamp of the serialized form (stamp: envelope); the
    // payload itself is never modified. Only for stamped types.
    std::size_t (*to_cdr)(const void* payload, const Time* header_stamp, Place place, void* ctx);
    // A new payload of the port type from CDR bytes; throws on failure. header_stamp set (stamped types only):
    // receives the top-level header.stamp of the .msg form.
    std::shared_ptr<void> (*from_cdr)(const std::uint8_t* data, std::size_t size, Time* header_stamp);
    // YAML of the payload's .msg form (block style, as ros2 topic echo); null for a view
    std::string (*to_yaml)(const void* payload) = nullptr;
    bool user_code = true;  // to_cdr and from_cdr run the user's (a TypeAdapter)
};

// Puts a message whose bytes are there already where `place` says; returns its size
inline std::size_t place_bytes(WireCodec::Place place, void* ctx, const void* data, std::size_t size) {
    std::uint8_t* const to = place(ctx, size);
    if (size) std::memcpy(to, data, size);
    return size;
}
// A WireCodec::Place: ctx is a std::vector<std::uint8_t>, which becomes the message
inline std::uint8_t* place_in_vector(void* ctx, std::size_t size) {
    auto& bytes = *static_cast<std::vector<std::uint8_t>*>(ctx);
    bytes.resize(size);
    return bytes.data();
}
inline std::vector<std::uint8_t> to_cdr(const WireCodec& codec, const void* payload,
                                        const Time* header_stamp = nullptr) {
    std::vector<std::uint8_t> bytes;
    codec.to_cdr(payload, header_stamp, &place_in_vector, &bytes);
    return bytes;
}

struct ParamsSchema;

struct InputPortDesc {
    std::string name;
    TypeId type;
    TypeId wire;           // ID of the .msg form; empty for an in-process type
    bool stamped = false;  // the .msg form has a top-level std_msgs/Header
    const WireCodec* codec = nullptr;
    TypeId type_cpp;   // FW_REGISTER_TYPE / FW_PARAMS: the type's C++ spelling and the file it is registered in,
    TypeId type_file;  // for fw scaffold (fw manifest `types`); empty for .msg types
    Trigger trigger = Trigger::trigger;
    std::optional<QueueSpec> queue;  // unset: resolved at load time (default 1 / sync 10 / upstream STREAM(n))
    bool coalesce = false;           // COALESCE: an item replaced in the queue is superseded, not lost
    std::optional<MaxWait> max_wait;
    std::optional<AnyMsg> init;            // INIT(v)
    const ParamsSchema* params = nullptr;  // a FW_PARAMS type: the port takes parameters
    bool generic = false;                  // the type is the block instance's variable T
    bool graph_init = false;               // the graph may set INIT: init: { when: true } (built-in `when` ports)
    bool inout = false;                    // BT algorithms: a read-modify-write port (fw::InOut<T>); trigger is latest
    std::optional<Duration> watchdog;      // actuators: WATCHDOG(port, d), SAFE_STOP when no command came for d
};

struct OutputPortDesc {
    std::string name;
    TypeId type;
    TypeId wire;           // ID of the .msg form; empty for an in-process type
    bool stamped = false;  // the .msg form has a top-level std_msgs/Header
    const WireCodec* codec = nullptr;
    TypeId type_cpp;  // as on InputPortDesc
    TypeId type_file;
    TypeId view;                            // ID of its view (VIEW): what a tap records for an in-process type
    const WireCodec* view_codec = nullptr;  // serializes the view (to_cdr only); null without a view or ROS 2
    std::optional<std::size_t> stream;      // STREAM(n)
    bool guaranteed = false;                // filesystem plugins: GUARANTEED, a value is there once configure is done
    const ParamsSchema* params = nullptr;   // a FW_PARAMS type: its structure (config://, proposals)
    bool generic = false;                   // the type is the block instance's variable T
};

// Call connections
struct CallPortDesc {
    std::string name;
    TypeId request;
    TypeId response;
    std::size_t max_inflight = 1;                // MAX_INFLIGHT(n)
    Duration timeout = std::chrono::seconds(1);  // TIMEOUT(t), real time
    std::optional<MaxWait> max_wait;             // for its reply handler
};

// A resource port: the block reads or writes a resource of the box, connected in the graph
namespace detail {
struct TileAccount;
}  // namespace detail

// What the box does with a value of a COW type (fw::TiledMap, FW_COW_TYPE), type-erased
struct CowOps {
    std::shared_ptr<void> (*copy)(const void*);  // a writer's copy (versioned); it keeps counting tiles where they were
    void (*freeze)(void*);                       // every TileRef into it becomes invalid (the handler returned)
    void (*bind)(void*, detail::TileAccount*);   // its maps count their tiles in this account, tiles made elsewhere too
    void (*count)(const void*, std::int64_t& tiles, std::int64_t& bytes);  // its tiles now (bytes: sizeof(Tile) each)
};

struct ResourcePortDesc {
    std::string name;
    TypeId type;
    bool write = false;
    bool nonblocking = false;                     // read only: the handler does not wait for a writer
    std::shared_ptr<void> (*create)() = nullptr;  // a new value of the type (the box makes its resources)
    const CowOps* cow = nullptr;                  // a COW type: it can be policy: versioned
    bool file = false;                            // fw::File: no lock; write means read_write
    // store:: the type's fw_save / fw_load, found by ADL; null when it has none
    void (*save)(const void*, const std::string& path) = nullptr;
    void (*load)(void*, const std::string& path) = nullptr;
    // Serialization, for a resource tap: the .msg form, or the view of an in-process type
    TypeId wire;
    const WireCodec* codec = nullptr;
    TypeId view;
    const WireCodec* view_codec = nullptr;
    TypeId type_cpp;  // as on InputPortDesc
    TypeId type_file;
};

struct ServePortDesc {
    std::string name;
    TypeId request;
    TypeId response;
    std::optional<MaxWait> max_wait;  // for its serve handler
};

// ---- ROS boundary ----
enum class Reliability { best_effort, reliable };
enum class Durability { volatile_, transient_local };

// QoS of a ROS boundary topic; unset fields keep the default (reliable, depth 10, volatile: rclcpp's default)
struct RosQos {
    std::optional<Reliability> reliability;
    std::optional<std::size_t> depth;
    std::optional<Durability> durability;
};

// Envelope stamp <-> header.stamp at the ROS boundary
enum class RosStamp {
    // ROS input ports
    header,             // header.stamp; a zero stamp is dropped and counted (default for types with a header)
    header_or_receive,  // header.stamp; a zero stamp is replaced by the ROS clock on receipt
    receive,            // the ROS clock on receipt (the only choice for types without a header)
    world,              // the sim target's bridges: header.stamp as the world wrote it; 0 is a time like any other (the
                        // world's time starts at 0, and again at a reset). Not written in a graph
    // ROS output ports
    envelope,  // the envelope stamp is written to header.stamp (default for types with a header)
    message,   // header.stamp as the handler wrote it
};

const char* to_string(RosStamp s);

// One port of a ROS boundary block: the external topic it is bound to
struct RosPort {
    std::string topic;              // tf_out ports: empty (they publish on /tf or /tf_static)
    std::optional<RosStamp> stamp;  // unset: the default for the port's type
    RosQos qos;
    bool static_ = false;  // tf_out ports: publish on /tf_static
};

// ---- Handlers ----
struct PeriodSpec {
    Duration period;
    bool catchup = false;
};

enum class HandlerKind {
    data,       // ON / ON_SYNC / the single-handler shorthand: triggered by trigger ports (or a sync group)
    period,     // ON_PERIOD / PERIOD
    eos,        // ON_EOS
    configure,  // ON_CONFIGURE / ON_ACTIVATE / ON_DEACTIVATE / ON_CLEANUP
    activate,
    deactivate,
    cleanup,
    reply,  // CALLS: handles the reply of a call port
    serve,  // SERVES: handles requests on a serve port
    // BT algorithms: called by the tree, never by the scheduler. They set Invocation::status (halted: none).
    bt_tick,     // ON_TICK / the function of FW_REGISTER_BT_ACTION / FW_REGISTER_BT_CONDITION
    bt_start,    // ON_START: a stateful action ticked from IDLE
    bt_running,  // ON_RUNNING: ticked while RUNNING
    bt_halted,   // ON_HALTED: halted while RUNNING
    // Actuators: SAFE_STOP, called by the framework whenever normal commands stop (StopReason); it EMITS the
    // stop values the devices it writes are sent
    safe_stop,
};

// Why an actuator's SAFE_STOP is called
enum class StopReason { deactivate, error, watchdog, emergency, eos };
inline constexpr std::size_t kStopReasons = 5;
inline const char* to_string(StopReason r) {
    switch (r) {
        case StopReason::deactivate: return "deactivate";
        case StopReason::error: return "error";
        case StopReason::watchdog: return "watchdog";
        case StopReason::emergency: return "emergency";
        case StopReason::eos: return "eos";
    }
    return "?";
}

// A latest port or a resource a handler reads
struct UseDesc {
    std::size_t input;
    bool optional = false;  // the parameter is fw::Optional: the handler may run without a value
};

// One handler of a block. The single-handler shorthand (plain function / operator()) is one handler
// that USES every latest port and EMITS every output.
struct HandlerDesc {
    std::string name;
    HandlerKind kind = HandlerKind::data;
    std::vector<std::size_t> trigger_ports;  // indices into inputs (kind == data)
    std::optional<PeriodSpec> period;        // kind == period
    std::vector<UseDesc> uses;
    std::vector<std::size_t> emits;         // indices into outputs
    std::vector<std::size_t> calls;         // call ports this handler may call (USES), indices into calls
    std::optional<std::size_t> call_port;   // kind == reply: its call port
    std::optional<std::size_t> serve_port;  // kind == serve: its serve port
    std::optional<Duration> sync_timeout;   // SYNC_TIMEOUT (kind == data, the same ports as its ON_SYNC)
    // ON_SYNC: how its group pairs, as its own SYNC_EXACT / SYNC_SLOP says, or the block's (BlockOptions)
    bool sync_exact = false;
    std::optional<Duration> sync_slop;
    std::vector<std::size_t> resources;  // resource ports it USES (the shorthand: all), indices into resources
    bool emergency = false;              // actuators: ON_EMERGENCY (kind data); its function returns bool
};

struct BlockOptions {
    bool reentrant = false;  // FW_REENTRANT
    std::optional<MaxWait> max_wait;
    std::size_t threads = 1;
    bool restart_process = false;
    // For the sync groups that do not say it themselves (HandlerDesc has what each group does)
    bool sync_exact = false;
    std::optional<Duration> sync_slop;  // SYNC_SLOP(t): the largest span of an approximate group
};

// ---- Execution ----
// Inputs and outputs of one handler call. The block fills the outputs; the scheduler sends them
// only after the call returns.
struct BlockDescriptor;
class Context;
class PluginContext;

struct Invocation {
    const BlockDescriptor* block = nullptr;
    Context* ctx = nullptr;
    PluginContext* plugin_ctx = nullptr;         // a filesystem plugin's write handlers
    AnyMsg* trigger = nullptr;                   // reply / serve handlers: the reply or request item
    Time stamp;                                  // stamp of the triggering input (PERIOD: time of the tick)
    std::vector<AnyMsg*> inputs;                 // one per input port; nullptr = no value (Optional parameters only)
    std::vector<void*> resources;                // one per resource port, locked as declared; nullptr = not taken
                                                 // (NONBLOCKING, a writer held it)
    std::vector<std::optional<AnyMsg>> outputs;  // one per output port; empty = no message
    // BT algorithms: what the handler returned (bt_tick / bt_start / bt_running), and its fw::InOut ports
    // that write back to their keys, in parameter order. Both are set only when the handler returns.
    bt::Status status = bt::Status::IDLE;
    struct InOutWrite {
        std::size_t input;
        std::optional<AnyMsg> value;  // empty: reset(), the key is cleared
    };
    std::vector<InOutWrite> inout;
    // Actuators: SAFE_STOP's reason, and what an ON_EMERGENCY handler returned (true: stop and latch)
    StopReason stop_reason = StopReason::deactivate;
    bool stop = false;
    bool eos = false;  // a device's ON_READ called ctx.eos(): its data ended
};

class BlockInstance {
public:
    virtual ~BlockInstance() = default;
    virtual void invoke(std::size_t handler, Invocation& inv) = 0;
};

// ros_input / ros_output: ROS boundary blocks. They have ports only; the ROS layer subscribes and
// publishes the topics bound to them in the graph. ros_service_in has one CALLS port and calls on behalf of
// external ROS clients; ros_service_out has one SERVES port and forwards to an external ROS service.
// fs_plugin: a filesystem plugin: an instance per (URI, box), its outputs feed the blocks the graph connects
// it to. Its callbacks get a PluginContext; it sends with ctx.emit (configure, or later from its own threads).
// resource: a box's shared resource, made from the graph's resources; its one output is the version port.
// behavior: a behavior block, its descriptor made at load time from its tree file's interface (never registered)
// device: a hardware connection: the only block that calls the hardware. Its inputs are what it writes (each a
// trigger port with its own ON handler, run where the value is sent, at once); its outputs are what it reads, by its
// ON_READ (handler 0, kind period): once a cycle in its group, outside one on a thread of its own at its
// period. It is not opened (no lifecycle, no reads, no writes) in a replay or a job, unless actuate: true.
enum class BlockKind {
    algorithm,
    driver,
    ros_input,
    ros_output,
    ros_service_in,
    ros_service_out,
    fs_plugin,
    resource,
    behavior,
    device
};

// Blocks whose handlers the box runs on its workers (or a group's thread): algorithms and devices
inline bool runs_handlers(BlockKind k) { return k == BlockKind::algorithm || k == BlockKind::device; }

// BT algorithms are algorithms that only a tree uses: action (ON_TICK), stateful (ON_START / ON_RUNNING /
// ON_HALTED), condition (ON_TICK, no outputs). none: an ordinary block, for the graph only.
enum class BtKind { none, action, stateful, condition };

// A FW_ENUM type: the names a tree file writes for its values (literals, Switch cases)
struct EnumDesc {
    TypeId type;
    std::vector<std::pair<std::string, std::int64_t>> values;  // in declaration order
    std::shared_ptr<void> (*make)(std::int64_t) = nullptr;     // a new value of the type
    std::int64_t (*value)(const void*) = nullptr;
};

class DriverContext;
class PluginContext;

class PluginInstance {
public:
    virtual ~PluginInstance() = default;
    // Its ON_CONFIGURE / ON_ACTIVATE / ON_DEACTIVATE / ON_CLEANUP; nothing when it has none
    virtual void call(HandlerKind kind, PluginContext& ctx) = 0;
    // ON_FILE_CHANGED: its file changed or was removed (descriptor watches_file)
    virtual void file_changed(PluginContext&) {}
    // Its write handlers (ON write ports, ON_EOS, SERVES), as BlockDescriptor::handlers numbers them
    virtual void invoke(std::size_t, Invocation&) {}
};

// An mcap driver's binding in the graph: its files (absolute paths) and port -> topic. Its play settings are
// parameters (fw::ros::McapPlay, its PARAMS port).
struct ReplayBinding {
    std::vector<std::string> files;
    std::map<std::string, std::string> topics;
};

// A sub-graph instance's config overrides (its config pin), for one config:// inside it: the
// overrides file (absolute) and the JSON Pointer of the part that overrides this file; instance: the instance's
// flattened name (nav__left), file: the inner URI without its fragment (config://orb_tracking.yaml)
struct ConfigOverrides {
    std::string instance, file, path, pointer;
};

struct BlockDescriptor {
    AbiTag abi = kAbiTag;
    std::string name;
    BlockKind kind = BlockKind::algorithm;
    BtKind bt_kind = BtKind::none;  // a BT algorithm (kind algorithm): tree files only
    bool builtin = false;           // compiled into libfw_core: `fw manifest` lists it apart from the packages
    // Built-in blocks that read the data: called at load on the instance's own descriptor, its T resolved, with
    // the graph's op:. Sets `create`; returns what is wrong, empty when it is usable.
    std::string (*specialize)(BlockDescriptor& own, const std::string& op) = nullptr;
    bool graph_op = false;  // the graph writes op: (fw/Compare)
    // Where the block is registered (__FILE__ / __LINE__ of the registration macro), for the manifest
    std::string source_file;
    int source_line = 0;
    std::vector<InputPortDesc> inputs;
    std::vector<OutputPortDesc> outputs;
    std::vector<CallPortDesc> calls;
    std::vector<ServePortDesc> serves;
    std::vector<ResourcePortDesc> resources;
    std::vector<HandlerDesc> handlers;
    BlockOptions options;
    // ROS boundary blocks: per-port defaults of the graph's topic binding (built-in blocks such as tf_in)
    std::map<std::string, RosPort> ros_defaults;
    bool tf_output = false;  // tf_out: ports publish TransformStamped / TFMessage on /tf or /tf_static
    // ROS service blocks: the typed service operations, generated in the block's .so (fw::ros::ServiceOps; opaque
    // to the core), and whether ros_service_in has an on_error that answers failed calls
    const void* ros_service = nullptr;
    bool service_error_reply = false;
    std::function<std::unique_ptr<BlockInstance>()> create;  // algorithms
    std::shared_ptr<const void> thunks;  // the handlers' calls (a std::vector<detail::Thunk>), for filesystem plugins
    std::function<void(DriverContext&)> run;  // drivers
    // mcap drivers (FW_REGISTER_MCAP_DRIVER): checks the binding at configure (files, topics, types, play
    // settings); empty when it can play
    bool mcap_player = false;
    std::string (*check_replay)(const BlockDescriptor&, const ReplayBinding&) = nullptr;
    // Filesystem plugins: the URI prefix (x:// -> <project root>/x/), the instance, and a load-time check of
    // one URI (path, fragment; e.g. config:// decodes the YAML): every problem, empty when it is usable
    std::string prefix;
    bool per_port_type = false;  // made by a source factory for one port type (Registry::add_source_factory)
    bool watches_file = false;   // ON_FILE_CHANGED: the box watches its file (hot reload)
    bool one_instance = false;   // ONE_INSTANCE: one instance per file in the whole graph
    std::function<std::unique_ptr<PluginInstance>()> create_plugin;
    std::vector<std::string> (*check_source)(const BlockDescriptor&, const std::string& path,
                                             const std::string& fragment) = nullptr;
    // The same for a file read with a sub-graph instance's config overrides merged on top (config://);
    // null: the plugin takes none
    std::vector<std::string> (*check_overridden)(const BlockDescriptor&, const std::string& path,
                                                 const std::string& fragment,
                                                 const ConfigOverrides& overrides) = nullptr;

    // A filesystem plugin that only provides values (no write port): a source that never ends. One with write
    // ports ends like an algorithm, once its upstreams ended and its writes are done
    bool source_plugin() const { return kind == BlockKind::fs_plugin && handlers.empty(); }

    // A device with ON_READ (handler 0): what it reads starts a cycle of its group, or runs at its period
    bool device_reads() const {
        return kind == BlockKind::device && !handlers.empty() && handlers[0].kind == HandlerKind::period;
    }
    // An actuator: an algorithm with SAFE_STOP; the graph lets only actuators write a device
    std::optional<std::size_t> safe_stop_handler() const {
        for (std::size_t k = 0; k < handlers.size(); ++k)
            if (handlers[k].kind == HandlerKind::safe_stop) return k;
        return std::nullopt;
    }

    bool has_generic_ports() const {
        for (const auto& p : inputs)
            if (p.generic) return true;
        for (const auto& p : outputs)
            if (p.generic) return true;
        return false;
    }

    // Number of data handlers (ON / ON_PERIOD / shorthand); lifecycle callbacks do not count
    std::size_t data_handlers() const {
        std::size_t n = 0;
        for (const auto& h : handlers)
            n += (h.kind == HandlerKind::data || h.kind == HandlerKind::period || h.kind == HandlerKind::reply ||
                  h.kind == HandlerKind::serve)
                     ? 1
                     : 0;
        return n;
    }
    const HandlerDesc* lifecycle(HandlerKind k) const {
        for (const auto& h : handlers)
            if (h.kind == k) return &h;
        return nullptr;
    }
};

}  // namespace fw
