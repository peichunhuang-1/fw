#pragma once

// Tap recording to mcap (§4.10): one file per box, written on the box's tap thread. Schemas are ros2msg (the .msg
// definitions from the ament index, dependencies expanded as rosbag2 does), messages cdr, so ros2 bag and
// Foxglove read the files; channels carry fw_tap metadata, publish_time is the envelope stamp.

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>

#include "fw/container.hpp"

namespace fw::ros {

// The ros2msg definition of a .msg type ("pkg/msg/Type"): its .msg text followed by every type it uses, each after
// a line of 80 '=' and "MSG: pkg/Type". Empty when a definition cannot be found.
std::string message_definition(const std::string& type);

class TapRecorder {
public:
    // path: the box's tap_record resolved (§4.10, out:// rules): written as <path>.partial from the first write,
    // renamed to path when closed; a file of that name is replaced. warn reports a schema whose definition was not
    // found (once per type). box: the fw_box channel metadata.
    TapRecorder(std::string path, std::string box, std::function<void(const std::string&)> warn);
    ~TapRecorder();
    TapRecorder(const TapRecorder&) = delete;
    TapRecorder& operator=(const TapRecorder&) = delete;

    // Throws on failure (the file cannot be created or written)
    void write(std::size_t tap, const TapEndpoint& ep, std::int64_t log_time, std::int64_t publish_time,
               const std::uint8_t* data, std::size_t size);
    void close();

    std::string path() const;
    std::uint64_t bytes() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace fw::ros
