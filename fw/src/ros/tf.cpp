#include "fw/ros/tf.hpp"

#include <algorithm>
#include <cmath>
#include <set>

#include "fw/fw.hpp"

namespace fw {
namespace {

constexpr std::size_t kChunk = 64;  // samples per history block: an update copies at most this many

struct Tf {
    double t[3] = {0, 0, 0};
    double q[4] = {0, 0, 0, 1};
};

void rotate(const double q[4], const double v[3], double out[3]) {
    // v' = v + 2w (u x v) + 2 u x (u x v), u = (x, y, z)
    const double ux = q[0], uy = q[1], uz = q[2], w = q[3];
    const double cx = uy * v[2] - uz * v[1], cy = uz * v[0] - ux * v[2], cz = ux * v[1] - uy * v[0];
    const double ccx = uy * cz - uz * cy, ccy = uz * cx - ux * cz, ccz = ux * cy - uy * cx;
    out[0] = v[0] + 2 * (w * cx + ccx);
    out[1] = v[1] + 2 * (w * cy + ccy);
    out[2] = v[2] + 2 * (w * cz + ccz);
}

void qmul(const double a[4], const double b[4], double out[4]) {
    const double x = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
    const double y = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
    const double z = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
    const double w = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
    out[0] = x, out[1] = y, out[2] = z, out[3] = w;
}

// a * b: b expressed in a's parent
Tf compose(const Tf& a, const Tf& b) {
    Tf r;
    double rt[3];
    rotate(a.q, b.t, rt);
    for (int i = 0; i < 3; ++i) r.t[i] = a.t[i] + rt[i];
    qmul(a.q, b.q, r.q);
    return r;
}

Tf inverse(const Tf& a) {
    Tf r;
    r.q[0] = -a.q[0], r.q[1] = -a.q[1], r.q[2] = -a.q[2], r.q[3] = a.q[3];
    double t[3];
    rotate(r.q, a.t, t);
    for (int i = 0; i < 3; ++i) r.t[i] = -t[i];
    return r;
}

void slerp(const double a[4], const double b0[4], double r, double out[4]) {
    double b[4] = {b0[0], b0[1], b0[2], b0[3]};
    double dot = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
    if (dot < 0) {  // the shorter way round
        for (double& v : b) v = -v;
        dot = -dot;
    }
    double wa, wb;
    if (dot > 0.9995) {
        wa = 1 - r, wb = r;
    } else {
        const double th = std::acos(dot), s = std::sin(th);
        wa = std::sin((1 - r) * th) / s, wb = std::sin(r * th) / s;
    }
    double n = 0;
    for (int i = 0; i < 4; ++i) {
        out[i] = wa * a[i] + wb * b[i];
        n += out[i] * out[i];
    }
    n = std::sqrt(n);
    for (int i = 0; i < 4; ++i) out[i] /= n;
}

std::string seconds(std::int64_t ns) {
    char b[48];
    std::snprintf(b, sizeof b, "%.6f s", static_cast<double>(ns) * 1e-9);
    return b;
}

std::int64_t to_ns(const builtin_interfaces::msg::Time& t) {
    return static_cast<std::int64_t>(t.sec) * 1000000000 + t.nanosec;
}

}  // namespace

TfBuffer::TfBuffer(Duration cache) : cache_(cache), edges_(std::make_shared<Edges>()) {}

std::int64_t TfBuffer::newest(const Edge& e) { return e.chunks.back()->back().ns; }

bool TfBuffer::sample_at(const Edge& e, std::int64_t ns, Sample& out, std::string& error, const std::string& child) {
    if (e.is_static) {
        out = e.chunks.back()->back();
        return true;
    }
    const auto& first = e.chunks.front()->front();
    const auto& last = e.chunks.back()->back();
    const std::string edge = "'" + e.parent + "' -> '" + child + "'";
    if (ns > last.ns) {
        error = "extrapolation into the future: requested " + seconds(ns) + ", the latest data of " + edge + " is at " +
                seconds(last.ns);
        return false;
    }
    if (ns < first.ns) {
        error = "extrapolation into the past: requested " + seconds(ns) + ", the oldest data of " + edge + " is at " +
                seconds(first.ns);
        return false;
    }
    // The first chunk whose last sample is at or after ns, then the first sample at or after ns in it
    auto c = std::lower_bound(e.chunks.begin(), e.chunks.end(), ns,
                              [](const std::shared_ptr<const Chunk>& ch, std::int64_t t) { return ch->back().ns < t; });
    const Chunk& ch = **c;
    auto it = std::lower_bound(ch.begin(), ch.end(), ns, [](const Sample& s, std::int64_t t) { return s.ns < t; });
    if (it->ns == ns) {
        out = *it;
        return true;
    }
    const Sample* prev = it != ch.begin() ? &*(it - 1) : &(*(c - 1))->back();
    const Sample& next = *it;
    const double r = static_cast<double>(ns - prev->ns) / static_cast<double>(next.ns - prev->ns);
    out.ns = ns;
    for (int i = 0; i < 3; ++i) out.t[i] = prev->t[i] + r * (next.t[i] - prev->t[i]);
    slerp(prev->q, next.q, r, out.q);
    return true;
}

TfBuffer::Lookup TfBuffer::lookup(const std::string& target, const std::string& source, Time time) const {
    Lookup res;
    const Edges& edges = *edges_;
    auto exists = [&](const std::string& f) {
        if (edges.count(f)) return true;
        for (const auto& [child, e] : edges)
            if (e->parent == f) return true;
        return false;
    };
    for (const auto* f : {&target, &source}) {
        if (!exists(*f)) {
            res.error = "frame '" + *f + "' does not exist in the TF buffer";
            return res;
        }
    }
    // Paths to the root: frame, parent, grandparent, ...
    auto path = [&](const std::string& f) {
        std::vector<std::string> p{f};
        std::set<std::string> seen{f};
        for (auto it = edges.find(f); it != edges.end(); it = edges.find(p.back())) {
            if (!seen.insert(it->second->parent).second) break;  // a loop in the tree: stop
            p.push_back(it->second->parent);
        }
        return p;
    };
    const auto ps = path(source), pt = path(target);
    std::size_t is = ps.size(), it = pt.size();
    // Common ancestor: walk both from the root while equal
    if (ps.back() != pt.back()) {
        res.error = "'" + target + "' and '" + source + "' are not connected: their trees have no common frame";
        return res;
    }
    while (is > 0 && it > 0 && ps[is - 1] == pt[it - 1]) --is, --it;
    // ps[0..is) and pt[0..it) are the frames below the common ancestor
    std::vector<const std::string*> chain;
    for (std::size_t k = 0; k < is; ++k) chain.push_back(&ps[k]);
    for (std::size_t k = 0; k < it; ++k) chain.push_back(&pt[k]);

    std::int64_t ns = time.ns;
    if (ns == 0) {  // the latest time every dynamic edge has
        bool any = false;
        for (const auto* child : chain) {
            const auto& e = *edges.at(*child);
            if (e.is_static) continue;
            ns = any ? std::min(ns, newest(e)) : newest(e);
            any = true;
        }
    }
    auto to_ancestor = [&](std::size_t n, const std::vector<std::string>& p, Tf& out) {
        // T_ancestor_frame = T_ancestor_p[n-1] * ... * T_p[1]_p[0]
        out = Tf{};
        for (std::size_t k = n; k-- > 0;) {
            const auto& e = *edges.at(p[k]);
            Sample s;
            if (!sample_at(e, ns, s, res.error, p[k])) return false;
            Tf step;
            std::copy(s.t, s.t + 3, step.t);
            std::copy(s.q, s.q + 4, step.q);
            out = compose(out, step);
        }
        return true;
    };
    Tf a_source, a_target;
    if (!to_ancestor(is, ps, a_source) || !to_ancestor(it, pt, a_target)) return res;
    const Tf r = compose(inverse(a_target), a_source);
    res.ok = true;
    auto& t = res.transform;
    t.header.frame_id = target;
    t.child_frame_id = source;
    t.header.stamp.sec = static_cast<std::int32_t>(ns / 1000000000);
    t.header.stamp.nanosec = static_cast<std::uint32_t>(ns % 1000000000);
    t.transform.translation.x = r.t[0], t.transform.translation.y = r.t[1], t.transform.translation.z = r.t[2];
    t.transform.rotation.x = r.q[0], t.transform.rotation.y = r.q[1], t.transform.rotation.z = r.q[2];
    t.transform.rotation.w = r.q[3];
    return res;
}

TfBuffer TfBuffer::with(const std::vector<geometry_msgs::msg::TransformStamped>& transforms, bool is_static) const {
    TfBuffer r(cache_);
    auto edges = std::make_shared<Edges>(*edges_);  // pointers only; histories are shared
    for (const auto& ts : transforms) {
        Sample s;
        s.ns = is_static ? 0 : to_ns(ts.header.stamp);
        s.t[0] = ts.transform.translation.x, s.t[1] = ts.transform.translation.y, s.t[2] = ts.transform.translation.z;
        s.q[0] = ts.transform.rotation.x, s.q[1] = ts.transform.rotation.y, s.q[2] = ts.transform.rotation.z;
        s.q[3] = ts.transform.rotation.w;
        double n = std::sqrt(s.q[0] * s.q[0] + s.q[1] * s.q[1] + s.q[2] * s.q[2] + s.q[3] * s.q[3]);
        if (!(n > 0)) continue;  // not a rotation
        for (double& v : s.q) v /= n;
        const std::string& child = ts.child_frame_id;
        auto& slot = (*edges)[child];
        auto e = std::make_shared<Edge>();
        if (slot && slot->parent == ts.header.frame_id && slot->is_static == is_static) *e = *slot;
        e->parent = ts.header.frame_id;
        e->is_static = is_static;
        if (is_static || e->chunks.empty()) {
            e->chunks = {std::make_shared<const Chunk>(Chunk{s})};
            slot = e;
            continue;
        }
        if (s.ns >= newest(*e)) {
            if (e->chunks.back()->size() >= kChunk) {
                e->chunks.push_back(std::make_shared<const Chunk>(Chunk{s}));
            } else {
                auto last = std::make_shared<Chunk>(*e->chunks.back());
                if (last->back().ns == s.ns) last->back() = s;
                else last->push_back(s);
                e->chunks.back() = last;
            }
        } else {  // out of order: into the chunk it falls in
            auto c = std::lower_bound(
                e->chunks.begin(), e->chunks.end(), s.ns,
                [](const std::shared_ptr<const Chunk>& ch, std::int64_t t) { return ch->back().ns < t; });
            auto ch = std::make_shared<Chunk>(**c);
            auto at = std::lower_bound(ch->begin(), ch->end(), s.ns,
                                       [](const Sample& x, std::int64_t t) { return x.ns < t; });
            if (at != ch->end() && at->ns == s.ns) *at = s;
            else ch->insert(at, s);
            if (ch->size() > 2 * kChunk) {
                auto tail = std::make_shared<const Chunk>(ch->begin() + kChunk, ch->end());
                ch->resize(kChunk);
                *c = ch;
                e->chunks.insert(c + 1, tail);
            } else {
                *c = ch;
            }
        }
        // Drop history older than the cache, a chunk at a time
        const std::int64_t keep = newest(*e) - cache_.count();
        std::size_t drop = 0;
        while (drop + 1 < e->chunks.size() && e->chunks[drop]->back().ns < keep) ++drop;
        e->chunks.erase(e->chunks.begin(), e->chunks.begin() + static_cast<std::ptrdiff_t>(drop));
        slot = e;
    }
    r.edges_ = edges;
    return r;
}

std::vector<std::string> TfBuffer::frames() const {
    std::set<std::string> f;
    for (const auto& [child, e] : *edges_) {
        f.insert(child);
        f.insert(e->parent);
    }
    return {f.begin(), f.end()};
}

}  // namespace fw

// ---- Built-in blocks ----
namespace {

using TFMessage = tf2_msgs::msg::TFMessage;

// The envelope stamp of an update: the newest transform time in it, else the message's own (receive time)
fw::Time newest_stamp(const fw::Msg<TFMessage>& m) {
    std::int64_t ns = 0;
    for (const auto& t : m->transforms) ns = std::max(ns, fw::to_ns(t.header.stamp));
    return ns > 0 ? fw::Time{ns} : m.stamp();
}

}  // namespace

class tf_buffer {
public:
    void on_tf(fw::Msg<TFMessage> m, fw::Msg<fw::TfBuffer>& out) {
        buf_ = buf_.with(m->transforms, false);
        out = fw::make_msg(buf_, newest_stamp(m));
    }
    void on_static(fw::Msg<TFMessage> m, fw::Msg<fw::TfBuffer>& out) {
        buf_ = buf_.with(m->transforms, true);
        out = fw::make_msg(buf_, m.stamp());
    }

private:
    fw::TfBuffer buf_;
};

FW_REGISTER_ALGORITHM_CLASS(tf_buffer,
                            ON(("tf", TFMessage, trigger, QUEUE(100, drop_oldest)), &tf_buffer::on_tf, EMITS("buffer")),
                            ON(("tf_static", TFMessage, trigger, QUEUE(10, drop_oldest)), &tf_buffer::on_static,
                               EMITS("buffer")),
                            OUTPUTS(("buffer", fw::TfBuffer)));

namespace {

// tf_in: /tf and /tf_static with tf2_ros's listener QoS (reliable depth 100; static also transient_local)
fw::BlockDescriptor tf_in_descriptor(fw::BlockDescriptor d) {
    fw::RosPort tf, st;
    tf.topic = "/tf";
    tf.qos = {fw::Reliability::reliable, 100, fw::Durability::volatile_};
    st.topic = "/tf_static";
    st.qos = {fw::Reliability::reliable, 100, fw::Durability::transient_local};
    d.ros_defaults = {{"tf", tf}, {"tf_static", st}};
    return d;
}

}  // namespace

FW_DETAIL_REGISTER(tf_in_descriptor(
    ::fw::detail::build_ros_input("tf_in" FW_DETAIL_CLAUSES(OUTPUTS(("tf", TFMessage), ("tf_static", TFMessage))))));
