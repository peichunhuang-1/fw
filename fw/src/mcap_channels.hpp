#pragma once

// What an mcap driver can play of a recording's channels: it refuses the others when its graph starts, and fw rec
// topics says so before

#include <string>

#include <mcap/types.hpp>

namespace fw::internal {

inline std::string channel_meta(const mcap::Channel& c, const std::string& key) {
    auto it = c.metadata.find(key);
    return it == c.metadata.end() ? std::string() : it->second;
}

// Why no port can play the channel, whose messages are of `type`: "is ...", after the topic's name. Empty: a port whose
// type crosses as `type` can.
inline std::string unplayable(const mcap::Channel& c, const std::string& type) {
    if (c.messageEncoding != "cdr") return "is " + c.messageEncoding + ", not cdr";
    if (channel_meta(c, "fw_tap") == "1" && channel_meta(c, "fw_view") == "1")
        return "is a tap of " + channel_meta(c, "fw_type") + " recorded through its VIEW (" + type +
               "), which cannot be turned back into it";
    return {};
}

}  // namespace fw::internal
