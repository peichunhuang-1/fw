#pragma once

// The cross-box envelope fw_msgs/msg/Envelope (§4.3), encoded and decoded by hand so that the content's CDR
// (from the port's WireCodec) is copied once into the message and read in place on the receiving side.
// Layout (XCDR1, little endian): encapsulation, int64 stamp, uint64 seq, uint64 run, string type, uint8[] payload.
// The three 8-byte fields come first, so the layout is the same under every RMW's alignment rules. The legacy
// layout (before M4, no run) is still read from mcap files.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <rclcpp/serialized_message.hpp>

namespace fw::ros {

inline constexpr const char* kEnvelopeType = "fw_msgs/msg/Envelope";

struct EnvelopeView {
    std::int64_t stamp = 0;
    std::uint64_t seq = 0;
    std::uint64_t run = 0;  // 0 in the legacy layout
    std::string_view type;
    const std::uint8_t* payload = nullptr;  // points into the serialized message
    std::size_t size = 0;
};

enum class EnvelopeLayout { current, legacy };

// This process's run id (§4.3): random, drawn once per process, never 0
std::uint64_t process_run_id();

// Writes a whole envelope into out (seq 0; set it with set_envelope_seq just before publishing)
void encode_envelope(rclcpp::SerializedMessage& out, std::int64_t stamp, std::uint64_t run, std::string_view type,
                     const std::uint8_t* payload, std::size_t size);
void set_envelope_seq(rclcpp::SerializedMessage& msg, std::uint64_t seq);
// False when the bytes are not a well-formed envelope
bool decode_envelope(const rclcpp::SerializedMessage& in, EnvelopeView& out,
                     EnvelopeLayout layout = EnvelopeLayout::current);
// The layout of a recorded envelope channel, from its ros2msg definition; nullopt when the definition is empty
std::optional<EnvelopeLayout> envelope_layout_of(std::string_view definition);

// fw_msgs/msg/Flow (§4.3 EOS): a box's cross-box outputs and whether each ended, by hand like the envelope
inline constexpr const char* kFlowType = "fw_msgs/msg/Flow";

struct FlowOutputState {
    std::string topic;
    bool ended = false;
    std::uint64_t sent = 0;
    std::uint64_t run = 0;
    // How it travels (§4.3 同機快速連線): over DDS on its topic, and/or its shared memory ring (empty: none)
    bool over_ros = true;
    std::string ring;
};

void encode_flow(rclcpp::SerializedMessage& out, const std::string& box, const std::vector<FlowOutputState>& outputs);
bool decode_flow(const rclcpp::SerializedMessage& in, std::string& box, std::vector<FlowOutputState>& outputs);

}  // namespace fw::ros
