#pragma once

// The shared memory link between boxes on one machine, Linux only.
//
// One Writer per cross-box output: a control segment (its readers, how many messages were written, the current data
// segment) and data segments, each a pool of buffers and a table of which buffer the last `depth` messages lie in. A
// message is written straight into the buffer it stays in and read there: a reader holds the buffer of a message it
// took until it lets go of it. The writer never waits for a reader. It takes the first buffer nobody needs: its message
// was taken by every reader, or `depth` newer ones were written (a reader that lags loses the oldest), and no reader
// holds it. There are enough of them for that, but a buffer takes memory only once it is used: readers that keep up
// cost two or three. A message larger than the buffers moves the ring to a new data segment with larger ones; the old
// one says where the messages after it are. Readers are known from the graph (one per subscription a box would have,
// "<box>#stream" / "<box>#latest"); each has its own cursor and names its box's Doorbell, which the writer bumps after
// every message (a futex wake only while the reader sleeps).
//
// Who may use a buffer when is modelled in tests/model/ring.tla; docker/check_model.sh tries every order. Change the
// model first.
//
// Segments are named /fw.<uid>.d<ROS domain>.<box>.<pid>.<n>...: the process's own, removed with the objects that
// made them, and by remove_segments_of() once the process is gone (fw_container's outer process).

#include <atomic>
#include <cstddef>
#include <cstdint>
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
    // One message, by one thread at a time: reserve() gives the memory it is written to, commit() hands it to the
    // readers (it stays readable here until the next reserve()). What was reserved and not committed is forgotten.
    // nullptr: there is no room for it, for the reason in `why`. Memory and a `why`: there was none for another
    // buffer, so it takes the place of a message that a reader had yet to take
    std::uint8_t* reserve(std::size_t size, std::string& why);
    void commit();
    bool write(const std::uint8_t* data, std::size_t size, std::string& why);  // both; false: no room
    std::uint64_t written() const;
    // A reader of this key is attached (job: its box is ready)
    bool attached(const std::string& key) const;
    // Every attached reader took every message written
    bool all_taken() const;

    struct Control;
    struct Data;

private:
    static constexpr std::uint64_t kNone = ~std::uint64_t{0};
    struct Segment {
        std::string name;
        int fd = -1;  // its buffers get their memory through it
        Data* d = nullptr;
        std::size_t bytes = 0;
        struct Buffer {
            std::uint64_t message = kNone;  // the one in it
            std::size_t backed = 0;         // how many of its bytes have memory
        };
        std::vector<Buffer> buffers;
        std::uint32_t reserved = 0;  // the buffer being written
        void remove();               // readers that map it keep it
    };
    void grow(std::size_t size);
    std::uint64_t first_wanted() const;  // the oldest message a reader has yet to take and still can
    // Makes a buffer the writer's own; not when it holds a message from `wanted` on or the last one, or a reader holds
    // it
    bool take_over(std::uint32_t buffer, std::uint64_t wanted);
    int back(std::uint32_t buffer, std::size_t size);  // gives it memory; an errno
    void ring_readers();
    std::string box_, name_;
    std::size_t depth_;
    Control* c_ = nullptr;
    std::size_t c_bytes_ = 0;
    Segment data_;
    std::uint32_t gen_ = 0;
    // The readers' doorbells as mapped here, by reader slot: remapped when a reader names another one
    struct Bell {
        std::uint64_t gen = 0;
        Doorbell::State* s = nullptr;
    };
    std::vector<Bell> bells_;
};

// A message a reader took: readable where it lies as long as `keep`, or a copy of it, lives
struct Message {
    const std::uint8_t* data = nullptr;  // nullptr: there was none
    std::size_t size = 0;
    std::shared_ptr<const void> keep;
};

class Reader {
public:
    // Attaches as key to the ring a writer named (Flow), with this box's doorbell. from_last: start at the last
    // message written (latest inputs); otherwise at the next one. Throws std::runtime_error (why)
    Reader(const std::string& ring, const std::string& key, const Doorbell& bell, bool from_last);
    ~Reader();  // detaches; the messages it took stay
    Reader(const Reader&) = delete;
    Reader& operator=(const Reader&) = delete;
    const std::string& ring() const { return ring_; }
    // The next message. One that was overwritten before it was taken is skipped (the envelope's sequence shows the gap)
    Message take();

private:
    struct Mapping;
    class Held;
    bool remap();
    std::string ring_;
    Writer::Control* c_ = nullptr;
    std::size_t c_bytes_ = 0;
    std::uint32_t slot_ = 0;
    std::shared_ptr<const Mapping> d_;  // shared with the messages it took
    std::uint64_t next_ = 0;
};

}  // namespace fw::ros::shm
