#pragma once

// The names fw gives its own ROS topics. A name with a part that starts with _ is hidden: ros2 topic list and
// ros2 service list leave it out unless asked (--include-hidden-topics). What carries a graph from box to box is
// hidden; what the user asked for (a ROS boundary, a tap with publish) is not.

#include <string>

namespace fw::internal {

// A cross-box connection: fw's envelopes
inline std::string cross_box_topic(const std::string& box, const std::string& block, const std::string& port) {
    return "/_fw/" + box + "/" + block + "/" + port;
}

// What a box says of its cross-box outputs: ended or not, and the last number sent
inline std::string flow_topic(const std::string& box) { return "/_fw/" + box + "/flow"; }

// The box of a cross_box_topic; empty: not one
inline std::string source_box(const std::string& topic) {
    const auto a = topic.find('/', 1), b = a == std::string::npos ? a : topic.find('/', a + 1);
    return b == std::string::npos ? std::string() : topic.substr(a + 1, b - a - 1);
}

// Where a tap is published. `channel` is its name in a recording, /fw/tap/<box>/<block>/<port>, and the port of a
// behavior block's trace or key starts with _: published, it is bt/trace, bt/tree_info, bt/checkpoint or key/<key>
inline std::string published_tap_topic(const std::string& channel, const std::string& port) {
    if (port.empty() || channel.size() < port.size()) return channel;
    const std::string block = channel.substr(0, channel.size() - port.size());
    if (port == "_trace" || port == "_tree_info" || port == "_checkpoint") return block + "bt/" + port.substr(1);
    if (port.compare(0, 5, "_key/") == 0) return block + port.substr(1);
    return channel;
}

}  // namespace fw::internal
