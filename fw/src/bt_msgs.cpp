// Behavior block messages: CDR (XCDR1, little endian, as ROS 2's rmw writes) of fw_msgs/msg/BtStatus,
// BtTrace, BtTreeInfo and BtCheckpoint, by hand so that the core needs no ROS (test_ros_types compares them with
// rmw's).

#include "fw/bt_msgs.hpp"

#include <cstring>
#include <memory>
#include <sstream>
#include <stdexcept>

#include "fw/descriptor.hpp"

namespace fw::detail {
namespace {

// Offsets are relative to the data after the 4-byte encapsulation header (CDR_LE)
class CdrOut {
public:
    CdrOut() : b_{0x00, 0x01, 0x00, 0x00} {}
    template <class T>
    void put(T v) {
        align(sizeof(T));
        const auto at = b_.size();
        b_.resize(at + sizeof(T));
        std::memcpy(b_.data() + at, &v, sizeof(T));  // little endian hosts only (checked below)
    }
    void str(const std::string& s) {
        put(static_cast<std::uint32_t>(s.size() + 1));
        b_.insert(b_.end(), s.begin(), s.end());
        b_.push_back(0);
    }
    template <class T>
    void seq(const std::vector<T>& v) {
        put(static_cast<std::uint32_t>(v.size()));
        for (const auto& e : v) put(e);
    }
    void strs(const std::vector<std::string>& v) {
        put(static_cast<std::uint32_t>(v.size()));
        for (const auto& e : v) str(e);
    }
    std::size_t send(WireCodec::Place place, void* ctx) const { return place_bytes(place, ctx, b_.data(), b_.size()); }

private:
    void align(std::size_t n) {
        while ((b_.size() - 4) % n) b_.push_back(0);
    }
    std::vector<std::uint8_t> b_;
};

class CdrIn {
public:
    CdrIn(const std::uint8_t* d, std::size_t n) : d_(d), n_(n) {
        if (n < 4 || d[0] != 0x00 || d[1] != 0x01)
            throw std::runtime_error(
                "fw: not little-endian CDR (fw decodes fw_msgs behavior tree messages as CDR_LE only)");
        at_ = 4;
    }
    template <class T>
    T get() {
        while ((at_ - 4) % sizeof(T)) ++at_;
        need(sizeof(T));
        T v;
        std::memcpy(&v, d_ + at_, sizeof(T));
        at_ += sizeof(T);
        return v;
    }
    std::string str() {
        const auto len = get<std::uint32_t>();
        need(len);
        if (len == 0) return {};
        std::string s(reinterpret_cast<const char*>(d_ + at_), len - 1);
        at_ += len;
        return s;
    }
    template <class T>
    std::vector<T> seq() {
        const auto n = get<std::uint32_t>();
        if (static_cast<std::size_t>(n) * sizeof(T) > n_)
            throw std::runtime_error("fw: malformed CDR (sequence length)");
        std::vector<T> v;
        v.reserve(n);
        for (std::uint32_t i = 0; i < n; ++i) v.push_back(get<T>());
        return v;
    }
    std::vector<std::string> strs() {
        const auto n = get<std::uint32_t>();
        if (n > n_) throw std::runtime_error("fw: malformed CDR (sequence length)");
        std::vector<std::string> v;
        for (std::uint32_t i = 0; i < n; ++i) v.push_back(str());
        return v;
    }

private:
    void need(std::size_t k) const {
        if (at_ + k > n_) throw std::runtime_error("fw: malformed CDR (truncated)");
    }
    const std::uint8_t* d_;
    std::size_t n_, at_ = 0;
};

void check_host() {
    const std::uint16_t one = 1;
    std::uint8_t b;
    std::memcpy(&b, &one, 1);
    if (b != 1) throw std::runtime_error("fw: behavior tree messages are encoded on little-endian hosts only");
}

std::uint8_t status_byte(bt::Status s) { return static_cast<std::uint8_t>(s); }

bt::Status status_of(std::uint8_t v) {
    if (v > 4) throw std::runtime_error("fw: malformed behavior tree status " + std::to_string(v));
    return static_cast<bt::Status>(v);
}

// ---- BtStatus: uint8 result, uint64 tick_seq, uint64 root_ticks ----
std::size_t status_to(const void* p, const Time*, WireCodec::Place place, void* ctx) {
    check_host();
    const auto& m = *static_cast<const BtStatus*>(p);
    CdrOut o;
    o.put(status_byte(m.result));
    o.put(m.tick_seq);
    o.put(m.root_ticks);
    return o.send(place, ctx);
}

std::shared_ptr<void> status_from(const std::uint8_t* d, std::size_t n, Time*) {
    check_host();
    CdrIn in(d, n);
    auto m = std::make_shared<BtStatus>();
    m->result = status_of(in.get<std::uint8_t>());
    m->tick_seq = in.get<std::uint64_t>();
    m->root_ticks = in.get<std::uint64_t>();
    return m;
}

std::string status_yaml(const void* p) {
    const auto& m = *static_cast<const BtStatus*>(p);
    std::ostringstream s;
    s << "result: " << static_cast<int>(status_byte(m.result)) << "\ntick_seq: " << m.tick_seq
      << "\nroot_ticks: " << m.root_ticks << "\n";
    return s.str();
}

// ---- BtTrace: uint64 tick_seq, int64 stamp, uint32[] node, uint8[] status, uint32[] ticked ----
std::size_t trace_to(const void* p, const Time*, WireCodec::Place place, void* ctx) {
    check_host();
    const auto& m = *static_cast<const BtTrace*>(p);
    CdrOut o;
    o.put(m.tick_seq);
    o.put(m.stamp.ns);
    o.seq(m.node);
    o.put(static_cast<std::uint32_t>(m.status.size()));
    for (auto s : m.status) o.put(status_byte(s));
    o.seq(m.ticked);
    return o.send(place, ctx);
}

std::shared_ptr<void> trace_from(const std::uint8_t* d, std::size_t n, Time*) {
    check_host();
    CdrIn in(d, n);
    auto m = std::make_shared<BtTrace>();
    m->tick_seq = in.get<std::uint64_t>();
    m->stamp = Time{in.get<std::int64_t>()};
    m->node = in.seq<std::uint32_t>();
    for (auto v : in.seq<std::uint8_t>()) m->status.push_back(status_of(v));
    m->ticked = in.seq<std::uint32_t>();
    return m;
}

template <class V>
void yaml_list(std::ostringstream& s, const char* name, const V& v) {
    s << name << ":";
    if (v.empty()) s << " []";
    s << "\n";
    for (const auto& e : v) s << "- " << e << "\n";
}

std::string trace_yaml(const void* p) {
    const auto& m = *static_cast<const BtTrace*>(p);
    std::ostringstream s;
    s << "tick_seq: " << m.tick_seq << "\nstamp: " << m.stamp.ns << "\n";
    yaml_list(s, "node", m.node);
    std::vector<int> st;
    for (auto x : m.status) st.push_back(status_byte(x));
    yaml_list(s, "status", st);
    yaml_list(s, "ticked", m.ticked);
    return s.str();
}

// ---- BtCheckpoint: uint64 tick_seq, int64 stamp, uint8 reason, uint8[] status, uint8[] result, uint64[] last_tick,
// uint64 root_since ----
void put_statuses(CdrOut& o, const std::vector<bt::Status>& v) {
    o.put(static_cast<std::uint32_t>(v.size()));
    for (auto s : v) o.put(status_byte(s));
}

std::size_t checkpoint_to(const void* p, const Time*, WireCodec::Place place, void* ctx) {
    check_host();
    const auto& m = *static_cast<const BtCheckpoint*>(p);
    CdrOut o;
    o.put(m.tick_seq);
    o.put(m.stamp.ns);
    o.put(static_cast<std::uint8_t>(m.reason));
    put_statuses(o, m.status);
    put_statuses(o, m.result);
    o.seq(m.last_tick);
    o.put(m.root_since);
    return o.send(place, ctx);
}

std::shared_ptr<void> checkpoint_from(const std::uint8_t* d, std::size_t n, Time*) {
    check_host();
    CdrIn in(d, n);
    auto m = std::make_shared<BtCheckpoint>();
    m->tick_seq = in.get<std::uint64_t>();
    m->stamp = Time{in.get<std::int64_t>()};
    const auto r = in.get<std::uint8_t>();
    if (r > 3) throw std::runtime_error("BtCheckpoint: reason " + std::to_string(r) + " is not 0..3");
    m->reason = static_cast<BtCheckpoint::Reason>(r);
    for (auto v : in.seq<std::uint8_t>()) m->status.push_back(status_of(v));
    for (auto v : in.seq<std::uint8_t>()) m->result.push_back(status_of(v));
    m->last_tick = in.seq<std::uint64_t>();
    m->root_since = in.get<std::uint64_t>();
    return m;
}

std::string checkpoint_yaml(const void* p) {
    const auto& m = *static_cast<const BtCheckpoint*>(p);
    std::ostringstream s;
    s << "tick_seq: " << m.tick_seq << "\nstamp: " << m.stamp.ns << "\nreason: " << static_cast<int>(m.reason) << "\n";
    std::vector<int> st, re;
    for (auto x : m.status) st.push_back(status_byte(x));
    for (auto x : m.result) re.push_back(status_byte(x));
    yaml_list(s, "status", st);
    yaml_list(s, "result", re);
    yaml_list(s, "last_tick", m.last_tick);
    s << "root_since: " << m.root_since << "\n";
    return s.str();
}

// ---- BtTreeInfo: string block, string tree, string sha256, string[] path, string[] kind, int32[] parent ----
std::size_t info_to(const void* p, const Time*, WireCodec::Place place, void* ctx) {
    check_host();
    const auto& m = *static_cast<const BtTreeInfo*>(p);
    CdrOut o;
    o.str(m.block);
    o.str(m.tree);
    o.str(m.sha256);
    o.strs(m.path);
    o.strs(m.kind);
    o.seq(m.parent);
    return o.send(place, ctx);
}

std::shared_ptr<void> info_from(const std::uint8_t* d, std::size_t n, Time*) {
    check_host();
    CdrIn in(d, n);
    auto m = std::make_shared<BtTreeInfo>();
    m->block = in.str();
    m->tree = in.str();
    m->sha256 = in.str();
    m->path = in.strs();
    m->kind = in.strs();
    m->parent = in.seq<std::int32_t>();
    return m;
}

std::string quoted(const std::string& v) { return "'" + v + "'"; }

std::string info_yaml(const void* p) {
    const auto& m = *static_cast<const BtTreeInfo*>(p);
    std::ostringstream s;
    s << "block: " << quoted(m.block) << "\ntree: " << quoted(m.tree) << "\nsha256: " << quoted(m.sha256) << "\n";
    std::vector<std::string> path, kind;
    for (const auto& x : m.path) path.push_back(quoted(x));
    for (const auto& x : m.kind) kind.push_back(quoted(x));
    yaml_list(s, "path", path);
    yaml_list(s, "kind", kind);
    yaml_list(s, "parent", m.parent);
    return s.str();
}

const WireCodec kStatus{&status_to, &status_from, &status_yaml, false};
const WireCodec kTrace{&trace_to, &trace_from, &trace_yaml, false};
const WireCodec kInfo{&info_to, &info_from, &info_yaml, false};
const WireCodec kCheckpoint{&checkpoint_to, &checkpoint_from, &checkpoint_yaml, false};

}  // namespace

const WireCodec* bt_status_codec() { return &kStatus; }
const WireCodec* bt_trace_codec() { return &kTrace; }
const WireCodec* bt_tree_info_codec() { return &kInfo; }
const WireCodec* bt_checkpoint_codec() { return &kCheckpoint; }

}  // namespace fw::detail
