#pragma once

// The cross-box envelope fw_msgs/msg/Envelope, encoded and decoded by hand so that the content's CDR
// (from the port's WireCodec) is copied once into the message and read in place on the receiving side.
// Layout (XCDR1, little endian): encapsulation, int64 stamp, uint64 seq, uint64 run, string type, uint8[] payload.
// The three 8-byte fields come first, so the layout is the same under every RMW's alignment rules.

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
    std::uint64_t run = 0;
    std::string_view type;
    const std::uint8_t* payload = nullptr;  // points into the serialized message
    std::size_t size = 0;
};

// This process's run id: random, drawn once per process, never 0
std::uint64_t process_run_id();

// The size of an envelope whose payload has `size` bytes
std::size_t envelope_size(std::string_view type, std::size_t size);
// Writes an envelope up to its payload (seq 0; set it with set_envelope_seq just before publishing) at `to`, which has
// room for all of it. Returns where the payload goes
std::uint8_t* open_envelope(std::uint8_t* to, std::int64_t stamp, std::uint64_t run, std::string_view type,
                            std::size_t size);
// A whole envelope
void encode_envelope(rclcpp::SerializedMessage& out, std::int64_t stamp, std::uint64_t run, std::string_view type,
                     const std::uint8_t* payload, std::size_t size);
void set_envelope_seq(std::uint8_t* envelope, std::uint64_t seq);
void set_envelope_seq(rclcpp::SerializedMessage& msg, std::uint64_t seq);
// False when the bytes are not a well-formed envelope
bool decode_envelope(const std::uint8_t* data, std::size_t size, EnvelopeView& out);
bool decode_envelope(const rclcpp::SerializedMessage& in, EnvelopeView& out);

// fw_msgs/msg/Flow: a box's cross-box outputs and whether each ended, by hand like the envelope
inline constexpr const char* kFlowType = "fw_msgs/msg/Flow";

struct FlowOutputState {
    std::string topic;
    bool ended = false;
    std::uint64_t sent = 0;
    std::uint64_t run = 0;
    // How it travels: over DDS on its topic, and/or its shared memory ring (empty: none)
    bool over_ros = true;
    std::string ring;
};

void encode_flow(rclcpp::SerializedMessage& out, const std::string& box, const std::vector<FlowOutputState>& outputs);
bool decode_flow(const rclcpp::SerializedMessage& in, std::string& box, std::vector<FlowOutputState>& outputs);

}  // namespace fw::ros
