#pragma once

// The shared memory link between boxes on one machine (§4.3 同機快速連線), Linux only.
//
// One Writer per cross-box output: a control segment (its readers, how many messages were written, the current data
// segment) and data segments of depth slots each. A message of k messages written before it goes to slot k % depth
// of the current data segment under a per-slot sequence lock; the writer never waits for a reader, a full ring
// overwrites its oldest slot. A message larger than the slots moves the ring to a new data segment with slots twice
// as large (or as large as needed); the old one says where the messages after it are. Readers are known from the
// graph (one per subscription a box would have, "<box>#stream" / "<box>#latest"); each has its own cursor and names
// its box's Doorbell, which the writer bumps after every message (a futex wake only while the reader sleeps).
//
// Segments are named /fw.<uid>.d<ROS domain>.<box>.<pid>.<n>...: the process's own, removed with the objects that
// made them, and by remove_segments_of() once the process is gone (fw_container's outer process).

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <sys/types.h>
#include <vector>

namespace fw::ros::shm {

// The name prefix of a box's segments in process pid ("/fw.<uid>.d<domain>.<box>.<pid>.")
std::string segment_prefix(const std::string& box, pid_t pid);
// A fresh name of this process for box: prefix + a number unique in this process + what
std::string new_segment_name(const std::string& box, const std::string& what);
// Removes the segments of box that process pid made (it ended)
void remove_segments_of(const std::string& box, pid_t pid);
// Removes the segments of box whose process is gone (a crash, before fw_container's outer process cleaned up)
void remove_stale_segments(const std::string& box);

// A box's doorbell: one futex word that every writer to the box's readers bumps
class Doorbell {
public:
    explicit Doorbell(const std::string& box);  // creates it; throws std::runtime_error (why)
    ~Doorbell();
    Doorbell(const Doorbell&) = delete;
    Doorbell& operator=(const Doorbell&) = delete;
    const std::string& name() const { return name_; }
    // The receiving thread: the count before it looks at its readers, then sleeps unless it changed since
    std::uint32_t seen() const;
    void sleep_unless_rung_since(std::uint32_t seen);
    // Wakes the receiving thread (from this process: readers changed, or stop)
    void ring();

    struct State;

private:
    std::string name_;
    State* s_ = nullptr;
};

class Writer {
public:
    // Creates the ring of an output of box; readers: the keys of its readers. Throws std::runtime_error (why)
    Writer(const std::string& box, std::size_t depth, const std::vector<std::string>& readers);
    ~Writer();
    Writer(const Writer&) = delete;
    Writer& operator=(const Writer&) = delete;
    const std::string& name() const { return name_; }  // the control segment, for the readers (Flow)
    // One message (the writer's thread only, or under its lock). False with why when it cannot be written (no
    // memory for a larger data segment): the message is lost
    bool write(const std::uint8_t* data, std::size_t size, std::string& why);
    std::uint64_t written() const;
    // A reader of this key is attached (job: its box is ready, §4.3)
    bool attached(const std::string& key) const;
    // Every attached reader took every message written
    bool all_taken() const;

    struct Control;
    struct Data;

private:
    void grow(std::size_t size);
    void ring_readers();
    std::string box_, name_;
    std::size_t depth_;
    Control* c_ = nullptr;
    std::size_t c_bytes_ = 0;
    struct Segment {
        std::string name;
        Data* d = nullptr;
        std::size_t bytes = 0;
    };
    Segment data_;
    std::uint32_t gen_ = 0;
    // The readers' doorbells as mapped here, by reader slot: remapped when a reader names another one
    struct Bell {
        std::uint64_t gen = 0;
        Doorbell::State* s = nullptr;
    };
    std::vector<Bell> bells_;
};

class Reader {
public:
    // Attaches as key to the ring a writer named (Flow), with this box's doorbell. from_last: start at the last
    // message written (latest inputs); otherwise at the next one. Throws std::runtime_error (why)
    Reader(const std::string& ring, const std::string& key, const Doorbell& bell, bool from_last);
    ~Reader();  // detaches
    Reader(const Reader&) = delete;
    Reader& operator=(const Reader&) = delete;
    const std::string& ring() const { return ring_; }
    // The next message: alloc(size) gives where to copy it; false when there is none. A message overwritten
    // before it was read is skipped (the envelope's sequence shows the gap)
    bool take(const std::function<std::uint8_t*(std::size_t)>& alloc);

private:
    bool remap();
    std::string ring_;
    Writer::Control* c_ = nullptr;
    std::size_t c_bytes_ = 0;
    std::size_t slot_ = 0;
    Writer::Data* d_ = nullptr;
    std::size_t d_bytes_ = 0;
    std::uint64_t next_ = 0;
};

}  // namespace fw::ros::shm
