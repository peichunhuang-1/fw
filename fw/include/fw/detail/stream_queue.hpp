#pragma once

// Streams on the fw_agent socket (§6 M9 L2, L4, S5-6, S5-7): binary frames between the JSON lines, and the queue a
// sender keeps per connection. Used by the box (AgentLink), fw_agent and the tests; header-only.
//
// A frame: 0x00, u32 length (of what follows), u32 channel id, i64 log time (ns), the CDR payload; little-endian.
// A JSON line starts with '{', so the first byte tells them apart.

#include <cstdint>
#include <cstring>
#include <deque>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace fw::detail {

constexpr std::size_t kStreamHeader = 1 + 4 + 4 + 8;
constexpr std::size_t kStreamBudget = 16 * 1024 * 1024;  // per channel (a block's trace: its three together)

inline void put_le(std::string& s, std::uint64_t v, int n) {
    for (int i = 0; i < n; ++i) s.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
}
inline std::uint64_t get_le(const char* p, int n) {
    std::uint64_t v = 0;
    for (int i = 0; i < n; ++i) v |= static_cast<std::uint64_t>(static_cast<unsigned char>(p[i])) << (8 * i);
    return v;
}

inline std::string stream_frame(std::uint32_t channel, std::int64_t log_time, const std::uint8_t* data, std::size_t size) {
    std::string f;
    f.reserve(kStreamHeader + size);
    f.push_back('\0');
    put_le(f, 4 + 8 + size, 4);
    put_le(f, channel, 4);
    put_le(f, static_cast<std::uint64_t>(log_time), 8);
    f.append(reinterpret_cast<const char*>(data), size);
    return f;
}

// The same frame for another channel id (the agent renumbers per client)
inline std::string with_channel(const std::string& frame, std::uint32_t channel) {
    std::string f = frame;
    for (int i = 0; i < 4; ++i) f[5 + i] = static_cast<char>((channel >> (8 * i)) & 0xff);
    return f;
}

struct StreamMessage {
    bool frame = false;
    std::string line;           // a JSON line, without its '\n'
    std::string raw;            // a frame as it came
    std::uint32_t channel = 0;
    std::int64_t log_time = 0;
    std::size_t payload = 0;    // offset of the payload in raw
    bool broken = false;        // no message: a frame whose length cannot be, so nothing after it can be read
};

// Reads the next whole message of buf at off and moves off past it; false: none yet, or (m.broken) there never will
// be one: the connection is of no use any more. Nothing is removed from buf:
// a caller taking many messages erases what it read once, at the end (erasing per message is quadratic in the
// number of buffered messages).
inline bool take_message(const std::string& buf, std::size_t& off, StreamMessage& m) {
    m.broken = false;
    if (off >= buf.size()) return false;
    const std::size_t left = buf.size() - off;
    if (buf[off] == '\0') {
        if (left < 5) return false;
        const std::size_t len = get_le(buf.data() + off + 1, 4);
        if (len < 12 || len - 12 > kStreamBudget) {  // less than its own header, or more than is ever sent (L4)
            m.broken = true;
            return false;
        }
        if (left < 5 + len) return false;
        m.frame = true;
        m.raw.assign(buf, off, 5 + len);
        m.channel = static_cast<std::uint32_t>(get_le(buf.data() + off + 5, 4));
        m.log_time = static_cast<std::int64_t>(get_le(buf.data() + off + 9, 8));
        m.payload = kStreamHeader;
        off += 5 + len;
        return true;
    }
    const auto nl = buf.find('\n', off);
    if (nl == std::string::npos) return false;
    m.frame = false;
    m.line.assign(buf, off, nl - off);
    off = nl + 1;
    return true;
}

// Takes the next whole message off buf; false: none yet
inline bool take_message(std::string& buf, StreamMessage& m) {
    std::size_t off = 0;
    if (!take_message(buf, off, m)) return false;
    buf.erase(0, off);
    return true;
}

// Bytes waiting for a socket, in the order they came, each counted against its group's budget (L4). Over budget,
// an ordinary group loses its oldest; a trace group (S5-6) loses everything it has queued, and push says so: the
// sender then asks for a checkpoint, from which the receiver can go on (C5).
class StreamQueue {
public:
    explicit StreamQueue(std::size_t budget = kStreamBudget) : budget_(budget) {}

    // true: a trace group lost what it had queued
    bool push(const std::string& group, bool trace, std::string bytes) {
        Group& g = groups_[group];
        if (!trace && bytes.size() > budget_) {  // alone it is over: it goes, and what is queued before it stays
            ++g.dropped;
            ++dropped_;
            return false;
        }
        bool lost = false;
        if (g.bytes + bytes.size() > budget_) {
            if (trace) {
                while (!g.frames.empty()) drop_oldest(g);
                lost = true;
            } else {
                while (!g.frames.empty() && g.bytes + bytes.size() > budget_) drop_oldest(g);
            }
        }
        if (bytes.size() > budget_) {  // alone it is over: it goes too
            ++g.dropped;
            ++dropped_;
            return lost || trace;
        }
        g.bytes += bytes.size();
        total_ += bytes.size();
        q_.push_back({std::move(bytes), group, true});
        g.frames.push_back(&q_.back());
        return lost;
    }

    // The next bytes to write; false: none
    bool pop(std::string& out) {
        while (!q_.empty()) {
            Frame& f = q_.front();
            if (f.alive) {
                Group& g = groups_[f.group];
                g.frames.pop_front();  // it is the group's oldest: groups keep the queue's order
                g.bytes -= f.bytes.size();
                total_ -= f.bytes.size();
                out = std::move(f.bytes);
                q_.pop_front();
                return true;
            }
            q_.pop_front();
        }
        return false;
    }

    bool empty() const { return total_ == 0; }
    std::size_t bytes() const { return total_; }
    std::uint64_t dropped() const { return dropped_; }
    std::uint64_t dropped(const std::string& group) const {
        auto it = groups_.find(group);
        return it == groups_.end() ? 0 : it->second.dropped;
    }
    void clear() {
        q_.clear();
        groups_.clear();
        total_ = 0;
    }
    // Forgets a group's queued bytes (its channel was turned off)
    void forget(const std::string& group) {
        auto it = groups_.find(group);
        if (it == groups_.end()) return;
        for (Frame* f : it->second.frames) {
            f->alive = false;
            total_ -= f->bytes.size();
            std::string().swap(f->bytes);
        }
        groups_.erase(it);
    }

private:
    struct Frame {
        std::string bytes;
        std::string group;
        bool alive = true;
    };
    struct Group {
        std::size_t bytes = 0;
        std::deque<Frame*> frames;  // its alive frames, oldest first; std::deque keeps them where they are
        std::uint64_t dropped = 0;
    };
    void drop_oldest(Group& g) {
        Frame* f = g.frames.front();
        g.frames.pop_front();
        g.bytes -= f->bytes.size();
        total_ -= f->bytes.size();
        f->alive = false;
        std::string().swap(f->bytes);
        ++g.dropped;
        ++dropped_;
    }
    std::size_t budget_;
    std::size_t total_ = 0;
    std::uint64_t dropped_ = 0;
    std::deque<Frame> q_;
    std::map<std::string, Group> groups_;
};

}  // namespace fw::detail
