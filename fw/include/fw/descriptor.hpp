#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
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
inline constexpr std::uint32_t kAbiVersion = 1;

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

struct InputPortDesc {
    std::string name;
    TypeId type;
    Trigger trigger = Trigger::trigger;
    std::optional<QueueSpec> queue;  // unset: resolved at load time (default 1 / sync 10 / upstream STREAM(n))
    std::optional<MaxWait> max_wait;
    std::optional<AnyMsg> init;      // INIT(v)
};

struct OutputPortDesc {
    std::string name;
    TypeId type;
    std::optional<std::size_t> stream;  // STREAM(n)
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

struct Invocation {
    const BlockDescriptor* block = nullptr;
    Time stamp;                              // stamp of the triggering input (PERIOD: time of the tick)
    std::vector<AnyMsg*> inputs;             // one per input port; nullptr = no value (Optional parameters only)
    std::vector<std::optional<AnyMsg>> outputs;  // one per output port; empty = no message
};

class BlockInstance {
public:
    virtual ~BlockInstance() = default;
    virtual void invoke(std::size_t handler, Invocation& inv) = 0;
};

enum class BlockKind { algorithm, driver };

class DriverContext;

struct BlockDescriptor {
    AbiTag abi = kAbiTag;
    std::string name;
    BlockKind kind = BlockKind::algorithm;
    std::vector<InputPortDesc> inputs;
    std::vector<OutputPortDesc> outputs;
    std::vector<HandlerDesc> handlers;
    BlockOptions options;
    std::function<std::unique_ptr<BlockInstance>()> create;   // algorithms
    std::function<void(DriverContext&)> run;                  // drivers (§4.7)

    // Number of data handlers (ON / ON_PERIOD / shorthand); lifecycle callbacks do not count
    std::size_t data_handlers() const {
        std::size_t n = 0;
        for (const auto& h : handlers) n += (h.kind == HandlerKind::data || h.kind == HandlerKind::period) ? 1 : 0;
        return n;
    }
    const HandlerDesc* lifecycle(HandlerKind k) const {
        for (const auto& h : handlers) if (h.kind == k) return &h;
        return nullptr;
    }
};

}  // namespace fw
