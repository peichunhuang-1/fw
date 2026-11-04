#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "fw/msg.hpp"
#include "fw/time.hpp"
#include "fw/type_id.hpp"

namespace fw {

// ---- ABI (§5) ----
// Descriptors carry an ABI tag; fw_container compares it with its own at load time and rejects mismatches.
inline constexpr std::uint32_t kAbiVersion = 4;  // 2: port type information; 3: ROS boundary blocks, header stamps (M2);
                                                  // 4: source location (M3)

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
enum class Trigger { trigger, latest, sync };
enum class QueuePolicy { drop_oldest, drop_newest };

struct QueueSpec {
    std::size_t depth;
    QueuePolicy policy;
};

// Allowed wait time (§4.3 cross-handler blocking detection); defaults to the mean arrival interval
struct MaxWait {
    bool unbounded = false;
    Duration value{};
};

// Serialization of a port type's .msg form (§4.3 cross-box, §4.7 / §4.12 ROS boundary), generated in the
// block's .so where the type is known; null when the type has no .msg form or the block was built without ROS 2.
struct WireCodec {
    using Sink = void (*)(void* ctx, const std::uint8_t* data, std::size_t size);
    // CDR (with its encapsulation header) of the payload's .msg form, handed to sink; throws on failure.
    // header_stamp set: written to the top-level header.stamp of the serialized form (stamp: envelope); the
    // payload itself is never modified. Only for stamped types.
    void (*to_cdr)(const void* payload, const Time* header_stamp, Sink sink, void* ctx);
    // A new payload of the port type from CDR bytes; throws on failure. header_stamp set (stamped types only):
    // receives the top-level header.stamp of the .msg form.
    std::shared_ptr<void> (*from_cdr)(const std::uint8_t* data, std::size_t size, Time* header_stamp);
};

struct InputPortDesc {
    std::string name;
    TypeId type;
    TypeId wire;           // ID of the .msg form; empty for an in-process type (§4.5)
    bool stamped = false;  // the .msg form has a top-level std_msgs/Header
    const WireCodec* codec = nullptr;
    Trigger trigger = Trigger::trigger;
    std::optional<QueueSpec> queue;  // unset: resolved at load time (default 1 / sync 10 / upstream STREAM(n))
    std::optional<MaxWait> max_wait;
    std::optional<AnyMsg> init;      // INIT(v)
};

struct OutputPortDesc {
    std::string name;
    TypeId type;
    TypeId wire;           // ID of the .msg form; empty for an in-process type (§4.5)
    bool stamped = false;  // the .msg form has a top-level std_msgs/Header
    const WireCodec* codec = nullptr;
    TypeId view;                         // ID of its view (VIEW): what a tap records for an in-process type
    const WireCodec* view_codec = nullptr;  // serializes the view (to_cdr only); null without a view or ROS 2
    std::optional<std::size_t> stream;  // STREAM(n)
};

// Call connections (§4.3)
struct CallPortDesc {
    std::string name;
    TypeId request;
    TypeId response;
    std::size_t max_inflight = 1;  // MAX_INFLIGHT(n)
    Duration timeout = std::chrono::seconds(1);  // TIMEOUT(t), real time
    std::optional<MaxWait> max_wait;  // for its reply handler
};

struct ServePortDesc {
    std::string name;
    TypeId request;
    TypeId response;
    std::optional<MaxWait> max_wait;  // for its serve handler
};

// ---- ROS boundary (§4.7, §4.12) ----
enum class Reliability { best_effort, reliable };
enum class Durability { volatile_, transient_local };

// QoS of a ROS boundary topic; unset fields keep the default (reliable, depth 10, volatile: rclcpp's default)
struct RosQos {
    std::optional<Reliability> reliability;
    std::optional<std::size_t> depth;
    std::optional<Durability> durability;
};

// Envelope stamp <-> header.stamp at the ROS boundary (§4.3)
enum class RosStamp {
    // ROS input ports
    header,             // header.stamp; a zero stamp is dropped and counted (default for types with a header)
    header_or_receive,  // header.stamp; a zero stamp is replaced by the ROS clock on receipt
    receive,            // the ROS clock on receipt (the only choice for types without a header)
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
    bool static_ = false;           // tf_out ports: publish on /tf_static (§4.12)
};

// ---- Handlers ----
struct PeriodSpec {
    Duration period;
    bool catchup = false;
};

enum class HandlerKind {
    data,        // ON / the single-handler shorthand: triggered by trigger ports (or a sync group)
    period,      // ON_PERIOD / PERIOD
    eos,         // ON_EOS
    configure,   // ON_CONFIGURE / ON_ACTIVATE / ON_DEACTIVATE / ON_CLEANUP
    activate,
    deactivate,
    cleanup,
    reply,       // CALLS: handles the reply of a call port
    serve,       // SERVES: handles requests on a serve port
};

// A latest port (or, from M4, a resource) a handler reads (§4.1 USES)
struct UseDesc {
    std::size_t input;
    bool optional = false;  // the parameter is fw::Optional: the handler may run without a value
};

// One handler of a block. The single-handler shorthand (plain function / operator()) is one handler
// that USES every latest port and EMITS every output (§4.1).
struct HandlerDesc {
    std::string name;
    HandlerKind kind = HandlerKind::data;
    std::vector<std::size_t> trigger_ports;  // indices into inputs (kind == data)
    std::optional<PeriodSpec> period;        // kind == period
    std::vector<UseDesc> uses;
    std::vector<std::size_t> emits;          // indices into outputs
    std::vector<std::size_t> calls;          // call ports this handler may call (USES), indices into calls
    std::optional<std::size_t> call_port;    // kind == reply: its call port
    std::optional<std::size_t> serve_port;   // kind == serve: its serve port
};

struct BlockOptions {
    bool reentrant = false;  // FW_REENTRANT
    std::optional<MaxWait> max_wait;
    std::size_t threads = 1;
    bool restart_process = false;
    bool sync_exact = false;
};

// ---- Execution ----
// Inputs and outputs of one handler call. The block fills the outputs; the scheduler sends them
// only after the call returns (R4).
struct BlockDescriptor;
class Context;

struct Invocation {
    const BlockDescriptor* block = nullptr;
    Context* ctx = nullptr;
    AnyMsg* trigger = nullptr;  // reply / serve handlers: the reply or request item
    Time stamp;                              // stamp of the triggering input (PERIOD: time of the tick)
    std::vector<AnyMsg*> inputs;             // one per input port; nullptr = no value (Optional parameters only)
    std::vector<std::optional<AnyMsg>> outputs;  // one per output port; empty = no message
};

class BlockInstance {
public:
    virtual ~BlockInstance() = default;
    virtual void invoke(std::size_t handler, Invocation& inv) = 0;
};

// ros_input / ros_output: ROS boundary blocks (§4.7, §4.12). They have ports only; the ROS layer subscribes and
// publishes the topics bound to them in the graph. ros_service_in has one CALLS port and calls on behalf of
// external ROS clients; ros_service_out has one SERVES port and forwards to an external ROS service (§4.7).
enum class BlockKind { algorithm, driver, ros_input, ros_output, ros_service_in, ros_service_out };

class DriverContext;

// An mcap driver's binding in the graph (§4.7): its files (absolute paths), port -> topic, and the YAML file of
// its play settings (absolute; empty: the defaults)
struct ReplayBinding {
    std::vector<std::string> files;
    std::map<std::string, std::string> topics;
    std::string params;
};

struct BlockDescriptor {
    AbiTag abi = kAbiTag;
    std::string name;
    BlockKind kind = BlockKind::algorithm;
    // Where the block is registered (__FILE__ / __LINE__ of the registration macro), for the manifest (§4.9)
    std::string source_file;
    int source_line = 0;
    std::vector<InputPortDesc> inputs;
    std::vector<OutputPortDesc> outputs;
    std::vector<CallPortDesc> calls;
    std::vector<ServePortDesc> serves;
    std::vector<HandlerDesc> handlers;
    BlockOptions options;
    // ROS boundary blocks: per-port defaults of the graph's topic binding (built-in blocks such as tf_in)
    std::map<std::string, RosPort> ros_defaults;
    bool tf_output = false;  // tf_out: ports publish TransformStamped / TFMessage on /tf or /tf_static (§4.12)
    // ROS service blocks: the typed service operations, generated in the block's .so (fw::ros::ServiceOps; opaque
    // to the core), and whether ros_service_in has an on_error that answers failed calls
    const void* ros_service = nullptr;
    bool service_error_reply = false;
    std::function<std::unique_ptr<BlockInstance>()> create;   // algorithms
    std::function<void(DriverContext&)> run;                  // drivers (§4.7)
    // mcap drivers (FW_REGISTER_MCAP_DRIVER, §4.7): checks the binding at configure (files, topics, types, play
    // settings); empty when it can play
    bool mcap_player = false;
    std::string (*check_replay)(const BlockDescriptor&, const ReplayBinding&) = nullptr;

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
        for (const auto& h : handlers) if (h.kind == k) return &h;
        return nullptr;
    }
};

}  // namespace fw
