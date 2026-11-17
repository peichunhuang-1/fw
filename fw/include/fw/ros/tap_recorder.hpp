#pragma once

// Tap recording to mcap (§4.10): one file per box, written on the box's tap thread. Schemas are ros2msg (the .msg
// definitions from the ament index, dependencies expanded as rosbag2 does), messages cdr, so ros2 bag and
// Foxglove read the files; channels carry fw_tap metadata, publish_time is the envelope stamp.

#include <chrono>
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
    // path: the recording's file (§6 M9 R2): written as <path>.partial from the first write, renamed to path when
    // closed; a file of that name is replaced. warn reports a schema whose definition was not found (once per type).
    // box: the fw_box channel metadata. run: written when the file is created, as metadata fw_run and attachments
    // (the graph, trees, manifest fragment; §6 M9 D1, D2, D4)
    TapRecorder(std::string path, std::string box, std::function<void(const std::string&)> warn,
                std::shared_ptr<const TapRecording> run = nullptr);
    ~TapRecorder();
    TapRecorder(const TapRecorder&) = delete;
    TapRecorder& operator=(const TapRecorder&) = delete;

    // Throws on failure (the file cannot be created or written)
    void write(std::size_t tap, const TapEndpoint& ep, std::int64_t log_time, std::int64_t publish_time,
               const std::uint8_t* data, std::size_t size);
    // Brings what was written to the file when the open chunk is older than max_age (§4.10): an mcap chunk is
    // written when it is full (768 KB), which a box with little data reaches after minutes, and a process that
    // ends abnormally loses the open chunk. A box with much data fills its chunks sooner and is left as it is.
    // Throws on failure.
    // True: it still holds something (an open chunk, unwritten bytes) to bring to the file later
    bool flush_older(std::chrono::nanoseconds max_age);
    void close();

    std::string path() const;
    std::uint64_t bytes() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace fw::ros
