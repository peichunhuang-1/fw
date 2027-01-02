// A box's statistics as JSON: what the agent forwards to the editor. Every field of BoxStats, under the same
// names; durations in ns, as "<name>_ns".

#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "fw/agent.hpp"
#include "fw/container.hpp"

namespace fw {

namespace {

class Obj {
public:
    Obj& raw(const char* k, const std::string& json) {
        s_ += s_.empty() ? "{\"" : ",\"";
        s_ += k;
        s_ += "\":";
        s_ += json;
        return *this;
    }
    Obj& str(const char* k, const std::string& v) { return raw(k, json_string(v)); }
    Obj& num(const char* k, std::uint64_t v) { return raw(k, std::to_string(v)); }
    Obj& snum(const char* k, std::int64_t v) { return raw(k, std::to_string(v)); }
    Obj& flag(const char* k, bool v) { return raw(k, v ? "true" : "false"); }
    Obj& ns(const char* k, Duration d) {
        return raw((std::string(k) + "_ns").c_str(),
                   std::to_string(std::chrono::duration_cast<std::chrono::nanoseconds>(d).count()));
    }
    std::string done() const { return s_.empty() ? "{}" : s_ + "}"; }

private:
    std::string s_;
};

std::string latency(const LatencyStats& l) {
    return Obj().num("count", l.count).ns("mean", l.mean).ns("p95", l.p95).ns("max", l.max).done();
}

template <typename T, typename F>
std::string list(const std::vector<T>& v, F one) {
    std::string s = "[";
    for (const auto& x : v) {
        if (s.size() > 1) s += ',';
        s += one(x);
    }
    return s + "]";
}

}  // namespace

std::string stats_json(const BoxStats& b) {
    Obj o;
    o.raw("ports", list(b.ports, [](const PortStats& p) {
              return Obj()
                  .str("block", p.block)
                  .str("port", p.port)
                  .num("received", p.received)
                  .num("dropped", p.dropped)
                  .num("coalesced", p.coalesced)
                  .num("discarded", p.discarded)
                  .num("expired", p.expired)
                  .flag("blocking_detection", p.blocking_detection)
                  .num("detection_records", p.detection_records)
                  .raw("wait", latency(p.wait))
                  .raw("blocked", latency(p.blocked))
                  .num("sync_unmatched", p.sync_unmatched)
                  .num("sync_out_of_order", p.sync_out_of_order)
                  .done();
          }));
    o.raw("syncs", list(b.syncs, [](const SyncStats& s) {
              return Obj()
                  .str("block", s.block)
                  .str("handler", s.handler)
                  .num("groups", s.groups)
                  .num("timeouts", s.timeouts)
                  .num("ready_dropped", s.ready_dropped)
                  .raw("span", latency(s.span))
                  .done();
          }));
    o.raw("remote_out", list(b.remote_out, [](const RemoteOutStats& r) {
              return Obj()
                  .str("block", r.block)
                  .str("port", r.port)
                  .str("topic", r.topic)
                  .num("sent", r.sent)
                  .num("failed", r.failed)
                  .raw("serialize", latency(r.serialize))
                  .num("bytes", r.bytes)
                  .num("max_bytes", r.max_bytes)
                  .done();
          }));
    o.raw("remote_in", list(b.remote_in, [](const RemoteInStats& r) {
              return Obj()
                  .str("topic", r.topic)
                  .flag("latest", r.latest)
                  .num("received", r.received)
                  .num("lost", r.lost)
                  .num("not_active", r.not_active)
                  .num("type_mismatch", r.type_mismatch)
                  .num("malformed", r.malformed)
                  .num("dropped", r.dropped)
                  .num("after_end", r.after_end)
                  .done();
          }));
    o.raw("ros_in", list(b.ros_in, [](const RosInStats& r) {
              return Obj()
                  .str("block", r.block)
                  .str("port", r.port)
                  .str("topic", r.topic)
                  .num("received", r.received)
                  .num("zero_stamp", r.zero_stamp)
                  .num("not_active", r.not_active)
                  .num("malformed", r.malformed)
                  .num("qos_incompatible", r.qos_incompatible)
                  .num("dropped", r.dropped)
                  .num("old_epoch", r.old_epoch)
                  .done();
          }));
    o.raw("ros_out", list(b.ros_out, [](const RosOutStats& r) {
              return Obj()
                  .str("block", r.block)
                  .str("port", r.port)
                  .str("topic", r.topic)
                  .num("sent", r.sent)
                  .num("failed", r.failed)
                  .num("qos_incompatible", r.qos_incompatible)
                  .raw("serialize", latency(r.serialize))
                  .done();
          }));
    o.raw("ros_services", list(b.ros_services, [](const RosServiceStats& r) {
              return Obj()
                  .str("block", r.block)
                  .str("service", r.service)
                  .num("requests", r.requests)
                  .num("unanswered", r.unanswered)
                  .num("unavailable", r.unavailable)
                  .done();
          }));
    o.raw("taps", list(b.taps, [](const TapStats& t) {
              return Obj()
                  .str("block", t.block)
                  .str("port", t.port)
                  .str("topic", t.topic)
                  .flag("record", t.record)
                  .flag("publish", t.publish)
                  .flag("stream", t.stream)
                  .num("queued", t.queued)
                  .num("written", t.written)
                  .num("dropped", t.dropped)
                  .num("failed", t.failed)
                  .num("stamp_invalid", t.stamp_invalid)
                  .num("bytes", t.bytes)
                  .num("sampled", t.sampled)
                  .num("unchanged", t.unchanged)
                  .done();
          }));
    o.raw("resources", list(b.resources, [](const ResourceStats& r) {
              return Obj()
                  .str("name", r.name)
                  .str("type", r.type)
                  .num("reads", r.reads)
                  .num("writes", r.writes)
                  .num("version", r.version)
                  .raw("wait", latency(r.wait))
                  .raw("hold", latency(r.hold))
                  .flag("versioned", r.versioned)
                  .snum("tiles", r.tiles)
                  .snum("bytes", r.bytes)
                  .snum("retained_tiles", r.retained_tiles)
                  .snum("retained_bytes", r.retained_bytes)
                  .done();
          }));
    o.raw("plugin_writes", list(b.plugin_writes, [](const PluginWriteStats& p) {
              return Obj()
                  .str("block", p.block)
                  .num("writes", p.writes)
                  .num("bytes", p.bytes)
                  .num("dropped", p.dropped)
                  .num("max_queued", p.max_queued)
                  .raw("write", latency(p.write))
                  .str("last_error", p.last_error)
                  .done();
          }));
    o.snum("tiles_total", b.tiles_total).snum("tile_bytes_total", b.tile_bytes_total);
    o.raw("threads", list(b.threads, [](const BlockThreadStats& t) {
              return Obj()
                  .str("block", t.block)
                  .num("threads", t.threads)
                  .num("pool", t.pool)
                  .snum("configure_created", t.configure_created)
                  .done();
          }));
    o.raw("process_threads", Obj()
                                 .flag("checked", b.process_threads.checked)
                                 .snum("current", b.process_threads.current)
                                 .snum("baseline", b.process_threads.baseline)
                                 .snum("framework", b.process_threads.framework)
                                 .snum("allowed", b.process_threads.allowed)
                                 .done());
    o.raw("calls", list(b.calls, [](const CallStats& c) {
              return Obj()
                  .str("block", c.block)
                  .str("port", c.port)
                  .num("sent", c.sent)
                  .num("ok", c.ok)
                  .num("failed", c.failed)
                  .num("timeouts", c.timeouts)
                  .num("unavailable", c.unavailable)
                  .num("busy", c.busy)
                  .num("abandoned", c.abandoned)
                  .num("late", c.late)
                  .num("orphaned", c.orphaned)
                  .done();
          }));
    o.raw("health", list(b.health, [](const BlockHealth& h) {
              return Obj()
                  .str("block", h.block)
                  .str("health", to_string(h.health))
                  .str("message", h.message)
                  .raw("sources", list(h.sources,
                                       [](const HealthEntry& e) {
                                           return Obj()
                                               .str("source", to_string(e.source))
                                               .str("health", to_string(e.health))
                                               .str("message", e.message)
                                               .done();
                                       }))
                  .num("restarts", h.restarts)
                  .ns("restart_time", h.restart_time)
                  .done();
          }));
    o.raw("actuators", list(b.actuators, [](const ActuatorStats& e) {
              Obj stops;
              for (std::size_t r = 0; r < kStopReasons; ++r)
                  stops.num(to_string(static_cast<StopReason>(r)), e.safe_stops[r]);
              return Obj()
                  .str("block", e.block)
                  .flag("latched", e.latched)
                  .raw("safe_stops", stops.done())
                  .num("latched_commands", e.latched_commands)
                  .num("watchdog_trips", e.watchdog_trips)
                  .done();
          }));
    o.raw("devices", list(b.devices, [](const DeviceStats& d) {
              return Obj()
                  .str("block", d.block)
                  .flag("drives", d.drives)
                  .num("writes", d.writes)
                  .num("write_errors", d.write_errors)
                  .num("reads", d.reads)
                  .num("read_errors", d.read_errors)
                  .num("suppressed", d.suppressed)
                  .done();
          }));
    o.raw("groups", list(b.groups, [](const GroupStats& g) {
              return Obj()
                  .str("name", g.name)
                  .ns("period", g.period)
                  .num("cycles", g.cycles)
                  .num("late_starts", g.late_starts)
                  .num("overruns", g.overruns)
                  .num("skipped", g.skipped)
                  .num("aborted", g.aborted)
                  .raw("start_delay", latency(g.start_delay))
                  .raw("cycle_time", latency(g.cycle_time))
                  .ns("longest_gap", g.longest_gap)
                  .done();
          }));
    o.raw("outputs", list(b.outputs, [](const OutputStats& p) {
              return Obj()
                  .str("block", p.block)
                  .str("port", p.port)
                  .num("sent", p.sent)
                  .raw("age", latency(p.age))
                  .num("stamp_in_future", p.stamp_in_future)
                  .done();
          }));
    o.raw("handlers", list(b.handlers, [](const HandlerStats& h) {
              return Obj()
                  .str("block", h.block)
                  .str("handler", h.handler)
                  .num("calls", h.calls)
                  .num("exceptions", h.exceptions)
                  .num("coalesced_ticks", h.coalesced_ticks)
                  .num("discarded_ticks", h.discarded_ticks)
                  .num("blocking_warnings", h.blocking_warnings)
                  .ns("exec_total", h.exec_total)
                  .ns("exec_max", h.exec_max)
                  .done();
          }));
    o.raw("trees", list(b.trees, [](const TreeStats& t) {  // behavior blocks; status values as fw::bt::Status
              return Obj()
                  .str("block", t.block)
                  .str("tree", t.tree)
                  .str("sha256", t.sha256)
                  .raw("files", list(t.files,
                                     [](const TreeFileStats& f) {
                                         return Obj().str("path", f.path).str("sha256", f.sha256).done();
                                     }))
                  .num("tick_seq", t.tick_seq)
                  .num("root", static_cast<std::uint64_t>(t.root))
                  .ns("root_running", t.root_running)
                  .num("snapshot_tick", t.snapshot_tick)
                  .raw("nodes", list(t.nodes,
                                     [](const TreeNodeStats& n) {
                                         return Obj()
                                             .str("path", n.path)
                                             .str("kind", n.kind)
                                             .num("status", static_cast<std::uint64_t>(n.status))
                                             .num("last_result", static_cast<std::uint64_t>(n.last_result))
                                             .num("last_tick", n.last_tick)
                                             .num("ticks", n.ticks)
                                             .num("success", n.success)
                                             .num("failure", n.failure)
                                             .num("running", n.running)
                                             .num("skipped", n.skipped)
                                             .num("missing_input", n.missing_input)
                                             .num("bad_status", n.bad_status)
                                             .num("exceptions", n.exceptions)
                                             .ns("exec_total", n.exec_total)
                                             .ns("exec_max", n.exec_max)
                                             .done();
                                     }))
                  .raw("keys", list(t.keys,
                                    [](const TreeKeyStats& k) {
                                        return Obj()
                                            .str("name", k.name)
                                            .raw("aliases",
                                                 list(k.aliases, [](const std::string& a) { return json_string(a); }))
                                            .str("type", k.type)
                                            .num("writes", k.writes)
                                            .flag("has_value", k.has_value)
                                            .snum("stamp", k.stamp.ns)
                                            .str("value", k.value)
                                            .done();
                                    }))
                  .done();
          }));
    o.num("discarded_blocked", b.discarded_blocked)
        .str("box_health", to_string(b.box_health))
        .str("box_message", b.box_message);
    return o.done();
}

}  // namespace fw
