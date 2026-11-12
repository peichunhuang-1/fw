#pragma once

// Messages of behavior blocks (§4.13): the built-in output `status`, and the trace a `taps: trace` records. Their
// .msg forms are fw_msgs/msg/BtStatus, BtTrace, BtTreeInfo and BtCheckpoint; fw encodes them itself (CDR, no ROS needed), so they
// cross boxes and can be tapped in any build.

#include <cstdint>
#include <string>
#include <vector>

#include "fw/bt.hpp"
#include "fw/time.hpp"
#include "fw/type_id.hpp"

namespace fw {

struct WireCodec;

// The root completed (sent once per round, never while RUNNING)
struct BtStatus {
    bt::Status result = bt::Status::IDLE;  // SUCCESS or FAILURE
    std::uint64_t tick_seq = 0;            // the tick that completed it (1, 2, ... since activate)
    std::uint64_t root_ticks = 0;          // ticks of this round, from IDLE to completion
};

// One tick: the nodes whose status changed, in order (node: index in BtTreeInfo), and the nodes ticked (each once,
// in the order first ticked)
struct BtTrace {
    std::uint64_t tick_seq = 0;
    Time stamp;
    std::vector<std::uint32_t> node;
    std::vector<bt::Status> status;
    std::vector<std::uint32_t> ticked;
};

// A tree's whole state after tick tick_seq (§6 M9 C2), per node index; a replay seeks to one and applies later traces
struct BtCheckpoint {
    enum class Reason : std::uint8_t { activate = 0, period = 1, tap_on = 2, resync = 3 };
    std::uint64_t tick_seq = 0;
    Time stamp;
    Reason reason = Reason::activate;
    std::vector<bt::Status> status;
    std::vector<bt::Status> result;          // last result (IDLE: never ticked)
    std::vector<std::uint64_t> last_tick;    // 0: never ticked
    std::uint64_t root_since = 0;            // the tick from which the root is RUNNING (0: not RUNNING)
};

// The tree a trace refers to: per node index, its instance path, kind and parent (-1: the root)
struct BtTreeInfo {
    std::string block;
    std::string tree;    // the tree file, relative to graphs/
    std::string sha256;  // of its bytes
    std::vector<std::string> path;
    std::vector<std::string> kind;
    std::vector<std::int32_t> parent;
};

namespace detail {
const WireCodec* bt_status_codec();
const WireCodec* bt_trace_codec();
const WireCodec* bt_tree_info_codec();
const WireCodec* bt_checkpoint_codec();
}  // namespace detail

}  // namespace fw

// The type IDs, with fw's own codecs (builtin_wire: the .msg form, codec(): its encoding)
#define FW_DETAIL_BT_MSG(T, name, msg, codec_fn)                                    \
    namespace fw {                                                                  \
    template <>                                                                     \
    struct TypeName<T, void> {                                                      \
        static constexpr bool registered = true;                                    \
        static constexpr ::fw::TypeId id() { return name; }                         \
        static constexpr ::fw::TypeId builtin_wire = msg;                           \
        static const ::fw::WireCodec* codec() { return ::fw::detail::codec_fn(); }  \
    };                                                                              \
    }
FW_DETAIL_BT_MSG(fw::BtStatus, "fw/BtStatus", "fw_msgs/msg/BtStatus", bt_status_codec)
FW_DETAIL_BT_MSG(fw::BtTrace, "fw/BtTrace", "fw_msgs/msg/BtTrace", bt_trace_codec)
FW_DETAIL_BT_MSG(fw::BtTreeInfo, "fw/BtTreeInfo", "fw_msgs/msg/BtTreeInfo", bt_tree_info_codec)
FW_DETAIL_BT_MSG(fw::BtCheckpoint, "fw/BtCheckpoint", "fw_msgs/msg/BtCheckpoint", bt_checkpoint_codec)
#undef FW_DETAIL_BT_MSG
