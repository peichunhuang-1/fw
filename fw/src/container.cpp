// The container: Container, which runs one box through its Container::Core (container_core.hpp, whose methods
// are in container_<part>.cpp by its sections), and the helpers above Core's first section.
#include "container_core.hpp"

namespace fw {

Time SystemClock::now() const {
    using namespace std::chrono;
    return Time{duration_cast<nanoseconds>(system_clock::now().time_since_epoch()).count()};
}

const char* to_string(HealthSource s) {
    switch (s) {
        case HealthSource::report: return "report";
        case HealthSource::exceptions: return "exceptions";
        case HealthSource::driver: return "driver";
        case HealthSource::lifecycle: return "lifecycle";
        case HealthSource::input: return "input";
        case HealthSource::ros: return "ros";
        case HealthSource::ticks: return "ticks";
        case HealthSource::actuator: return "actuator";
    }
    return "unknown";
}

const char* to_string(Link l) { return l == Link::shm ? "shm" : "ros"; }
const char* to_string(Profile p) { return p == Profile::prod ? "prod" : "dev"; }
const char* to_string(Target t) { return t == Target::sim ? "sim" : "real"; }

const char* to_string(Health h) {
    switch (h) {
        case Health::ok: return "ok";
        case Health::degraded: return "degraded";
        case Health::error: return "error";
    }
    return "unknown";
}

const char* to_string(CallStatus s) {
    switch (s) {
        case CallStatus::ok: return "ok";
        case CallStatus::failed: return "failed";
        case CallStatus::timeout: return "timeout";
        case CallStatus::unavailable: return "unavailable";
        case CallStatus::busy: return "busy";
        case CallStatus::abandoned: return "abandoned";
    }
    return "unknown";
}

// ---- Core's helpers, used by every section ----

Container::Core::EosCheckStats& Container::Core::eos_check_stats() {
    static EosCheckStats s;
    return s;
}

void Container::Core::emit(Severity s, const std::string& msg) const {
    if (log) {
        log(s, msg);
        return;
    }
    const char* tag = s == Severity::error ? "error" : s == Severity::warning ? "warn" : "info";
    std::cerr << "[fw:" << box_name << "] [" << tag << "] " << msg << "\n";
}

// Whether a check's finding names something of this box: a block of it (by itself, a port or an end of an edge),
// the box, one of its resources, or a tree when the box runs one. What names nothing is about the graph as a whole.
// When in doubt (a URI that is no block's name) it counts as this box's: a warning is rather said twice than not.
bool Container::Core::about_this_box(const Where& w) const {
    auto block_here = [&](const std::string& name) {
        for (const auto& b : g.blocks)
            if (b.name == name) return internal::box_of(b) == box_name;
        return false;
    };
    auto here = [&](const std::string& ref) {
        if (block_here(ref) || box.resources.count(ref)) return true;
        const auto dot = ref.rfind('.');
        if (dot != std::string::npos && (block_here(ref.substr(0, dot)) || box.resources.count(ref.substr(0, dot))))
            return true;
        const auto colon = ref.rfind(':');  // a plugin's port: map://site.bin:snapshot
        if (colon != std::string::npos && colon > 0 && ref[colon - 1] != ':' && block_here(ref.substr(0, colon)))
            return true;
        if (ref.find("://") == std::string::npos) return false;
        bool elsewhere = false;  // a URI: here unless it is only another box's plugin instance
        for (const auto& b : g.blocks) {
            if (b.name != ref && b.uri != ref) continue;
            if (internal::box_of(b) == box_name) return true;
            elsewhere = true;
        }
        return !elsewhere;
    };
    if (std::find(w.boxes.begin(), w.boxes.end(), box_name) != w.boxes.end()) return true;
    for (const auto& b : w.blocks)
        if (here(b)) return true;
    for (const auto& p : w.ports)
        if (here(p)) return true;
    for (const auto& [from, to] : w.edges)
        if (here(from) || here(to)) return true;
    for (const auto& res : w.resources)
        if (box.resources.count(res)) return true;
    if (!w.tree.empty() || !w.nodes.empty() || !w.keys.empty())
        for (const auto& b : g.blocks)
            if (b.tree && internal::box_of(b) == box_name) return true;
    return false;
}

// A cross-box input ended (EOS): what of it this box lost, said once, so a replay that lost data across boxes
// says how much (lossless covers the driver's own box only). The counts are final: nothing more comes on
// that input, and an input has no other source (no fan-in). A latest input keeps only the newest: not loss.
// Caller holds blocks_mu.
void Container::Core::warn_remote_loss(std::size_t remote_in) const {
    if (remote_in >= model.remote_in.size() || model.remote_in[remote_in].latest) return;
    auto rin = std::atomic_load(&this->rin);
    std::uint64_t way = 0, away = 0, queues = 0, ingress = 0;
    if (remote_in < rin->size()) {
        const auto& r = (*rin)[remote_in];
        way = r.lost.get();
        away = r.not_active.get() + r.type_mismatch.get() + r.malformed.get();
        ingress = r.dropped.get();
    }
    std::string where;
    for (const auto& t : model.remote_in_targets[remote_in]) {
        const auto& tb = *blocks[t.block];
        if (t.port >= tb.in.size()) continue;
        const auto d = tb.in[t.port].dropped.get();
        if (d == 0) continue;
        queues += d;
        where += std::string(where.empty() ? "" : ", ") + tb.name + "." + tb.in[t.port].name + " " + std::to_string(d);
    }
    const auto total = way + away + ingress + queues;
    if (total == 0) return;
    std::string parts;
    auto part = [&parts](std::uint64_t n, const std::string& what) {
        if (n) parts += std::string(parts.empty() ? "" : "; ") + std::to_string(n) + " " + what;
    };
    part(way, "lost on the way (sequence gaps, or not arrived within eos_timeout)");
    part(away, "turned away (box not active, wrong type or malformed)");
    part(ingress, "dropped at the ROS boundary (waiting for a worker; more workers would take them)");
    part(queues, "dropped by full input queues (" + where + ")");
    emit(Severity::warning, "input " + model.remote_in[remote_in].topic + " ended; box '" + box_name + "' lost " +
                                std::to_string(total) + " of its message(s) (received " +
                                std::to_string(remote_in < rin->size() ? (*rin)[remote_in].received.get() : 0) +
                                "): " + parts);
}

// ---- Container ----

// What wait_for_change's ready() may read changed (flow_counts, settled, the state): its waiter looks again, on every
// return of the function that holds it
struct ChangedOnReturn {
    Container::Core& c;
    ~ChangedOnReturn() { c.changed(); }
};

Container::Container(GraphSpec graph) : Container(std::move(graph), Options{}) {}

Container::Container(GraphSpec graph, Options options) : core_(std::make_shared<Core>()) {
    internal::container_created();
    core_->g = std::move(graph);
    core_->clock = options.clock ? options.clock : std::make_shared<SystemClock>();
    core_->log = std::move(options.log);
    core_->egress = std::move(options.egress);
    core_->before_start = std::move(options.before_start);
    core_->ros_egress = std::move(options.ros_egress);
    core_->ros_call = std::move(options.ros_call);
    core_->tap_sink = std::move(options.tap_sink);
    core_->tap_tick = std::move(options.tap_tick);
    core_->health_changed = std::move(options.health_changed);
    core_->remote_output_ended = std::move(options.remote_output_ended);
    core_->eos_done_cb = std::move(options.eos_done);
    core_->clock_sink = std::move(options.clock_sink);
    core_->stop_request = std::move(options.stop_request);
    if (!core_->stop_request) core_->self_stop = [this] { deactivate(); };  // stop_box without a ROS boundary
    auto& c = *core_;
    internal::expand_target(c.g, c.box_report);     // the run's target: sim bridges (sim-protocol.md)
    internal::expand_trees(c.g, c.box_report);      // tree files -> behavior block descriptors
    internal::expand_sources(c.g, c.box_report);    // URI connections -> plugin instances
    internal::expand_resources(c.g, c.box_report);  // box resources -> resource nodes and bindings
    c.box_name = internal::choose_box(c.g, options.box, c.box_report);
    if (c.box_name.empty()) c.box_name = options.box.empty() ? std::string(kDefaultBox) : options.box;  // for messages
    if (auto it = c.g.boxes.find(c.box_name); it != c.g.boxes.end()) c.box = it->second;
    if (c.has_realtime()) {  // the locks that live as long as the core; those of the blocks: build_groups
        for (std::mutex* m : {&c.wake_mu, &c.eos_mu, &c.calls_mu, &c.timer_mu}) internal::inherit_priority(*m);
        c.pool.inherit_priority();
    }
}

Container::~Container() {
    internal::container_destroyed();
    if (!core_) return;
    if (core_->state != LifecycleState::needs_restart) shutdown();
    if (core_->state == LifecycleState::needs_restart) {
        // Threads that did not return still use the core; keep it alive until the process is restarted.
        core_->pool.detach();
        if (core_->tap_thread.joinable()) core_->tap_thread.detach();
        for (auto& bp : core_->blocks) {
            if (bp->driver.joinable()) bp->driver.detach();
            if (bp->writer) bp->writer->detach();
        }
        {
            std::lock_guard<std::mutex> sl(core_->stopper_mu);
            if (core_->stopper.joinable()) core_->stopper.detach();
        }
        new std::shared_ptr<Core>(core_);  // intentional leak
    }
}

std::string Container::tap_record_path() const {
    std::lock_guard<std::mutex> lk(core_->tap_record_mu);
    return core_->recording ? core_->recording->path : std::string();
}

std::shared_ptr<const TapRecording> Container::tap_recording() const {
    std::lock_guard<std::mutex> lk(core_->tap_record_mu);
    return core_->recording;
}

LoadReport Container::validate() const {
    LoadReport r = core_->box_report;
    auto m = internal::resolve(core_->g, r);
    if (r.ok()) internal::check(core_->g, m, r);
    return r;
}

const std::string& Container::box() const { return core_->box_name; }
Mode Container::mode() const { return core_->g.mode; }

const BoxSpec& Container::box_spec() const { return core_->box; }

LifecycleState Container::state() const {
    std::lock_guard<std::mutex> lk(core_->lifecycle_mu);
    return core_->state;
}

LifecycleState Container::state_now() const { return core_->state.load(); }

Result Container::configure() {
    auto& c = *core_;
    std::lock_guard<std::mutex> lk(c.lifecycle_mu);
    if (c.state != LifecycleState::unconfigured) {
        c.emit(Severity::error, "configure: the box is not unconfigured");
        return Result::error;
    }
    // The whole graph is checked in every box, so all boxes report the same problems
    LoadReport r = c.box_report;
    const auto whole = internal::resolve(c.g, r);
    if (r.ok()) internal::check(c.g, whole, r);
    // Started by fw launch (it sets FW_LAUNCH_PID), which printed the whole graph's warnings before it started any
    // box: this box repeats only those about itself. Started alone, it says them all. Errors are always all said.
    const bool launched = std::getenv("FW_LAUNCH_PID") != nullptr;
    for (const auto& d : r.diagnostics)
        if (d.severity == Severity::warning && (!launched || c.about_this_box(d.where)))
            c.emit(Severity::warning, d.message);
    for (const auto& e : r.errors) c.emit(Severity::error, e);
    if (!r.ok()) return Result::error;
    // Box priority: checked before anything is built (platform, permission); a priority that cannot be applied
    // is an error, never a silent fallback to normal scheduling
    if (auto why = prepare_priority(c.box.priority); !why.empty()) {
        c.emit(Severity::error, "box '" + c.box_name + "': " + why);
        return Result::error;
    }
    // mcap drivers: files, topics, types and play settings, before anything is built
    bool replay_ok = true;
    for (const auto& blk : c.g.blocks) {
        if (internal::box_of(blk) != c.box_name) continue;
        const auto* d = internal::descriptor_of(blk);
        if (!d || !d->mcap_player || !d->check_replay) continue;
        ReplayBinding rb{blk.files, {}};
        for (const auto& [port, rp] : blk.ros) rb.topics[port] = rp.topic;
        if (auto why = d->check_replay(*d, rb); !why.empty()) {
            c.emit(Severity::error, "block '" + blk.name + "': " + why);
            replay_ok = false;
        }
    }
    if (!replay_ok) return Result::error;

    bool tapped;
    {
        std::unique_lock<std::shared_timed_mutex> ingress(c.ingress_mu);
        std::unique_lock<std::shared_timed_mutex> blocks(c.blocks_mu);
        c.model = internal::restrict(c.g, whole, c.box_name);
        c.build();
        tapped = !c.taps.empty();  // here: once the box has its blocks, set_tap may add one at any time
    }
    if (!c.model.remote_out.empty() && !c.egress)
        c.emit(Severity::warning, "box '" + c.box_name +
                                      "' has cross-box outputs but no egress; they are not sent "
                                      "(run the box through the ROS boundary)");
    if (!c.model.ros_out.empty() && !c.ros_egress)
        c.emit(Severity::warning, "box '" + c.box_name +
                                      "' has ROS outputs but no ROS egress; they are not published "
                                      "(run the box through the ROS boundary)");
    if (tapped && !c.tap_sink)
        c.emit(Severity::warning, "box '" + c.box_name +
                                      "' has taps but no tap sink; tapped messages are serialized "
                                      "and discarded (run the box through the ROS boundary)");
    c.pool.start(c.box.workers, [core = &c] { core->apply_box_priority("worker"); }, true);  // the pool lives in core
    for (auto& bp : c.blocks)  // plugins' writer threads: joined when the blocks go (cleanup)
        if (bp->writer) bp->writer->start(1, [core = &c] { core->apply_box_priority("plugin writer"); });
    c.start_taps();
    c.dispatch = false;
    // Filesystem sources first: their values are there when the blocks configure
    {  // plugin paths: {box}, and {start} as the system time of this configure
        const std::time_t t = std::time(nullptr);
        std::tm tm{};
        localtime_r(&t, &tm);
        char start[32];
        std::strftime(start, sizeof start, "%Y%m%d-%H%M%S", &tm);
        c.start_text = start;
        std::string session;  // {session}: reserved only when something uses it
        auto need_session = [&] {
            if (!session.empty()) return true;
            // in the runtime folder, as the recordings (an installed package's share/ is not where the launch made it)
            const std::string why = internal::session(c.g.runtime_root.empty() ? c.g.root : c.g.runtime_root, c.g.file,
                                                      session);
            if (!why.empty()) c.emit(Severity::error, "box '" + c.box_name + "': no session: " + why);
            return why.empty();
        };
        for (auto& bp : c.blocks)
            if (bp->plugin) {
                const bool uses = bp->path_pattern.find("{session}") != std::string::npos;
                bp->path = internal::fill_path(bp->path_pattern, c.box_name, start,
                                               uses && need_session() ? session : std::string("{session}"));
            }
        std::shared_ptr<const TapRecording> rec;
        if (c.box.tap_record && !c.g.root.empty() && need_session()) rec = c.make_recording(session);
        else if (c.box.tap_record)
            c.emit(Severity::error,
                   "box '" + c.box_name + "': taps are not recorded this run (see above); they are still published");
        std::lock_guard<std::mutex> tl(c.tap_record_mu);
        c.recording = rec;
        c.recording_on = static_cast<bool>(rec);
    }
    c.start_watching();                                // hot reload, until cleanup: before the plugins read their files
    const bool files_ok = c.open_files(c.start_text);  // fw::File and store:, before the blocks
    if (!files_ok || !c.run_plugins(HandlerKind::configure) || !c.run_lifecycle(HandlerKind::configure)) {
        c.close_files(false);  // not clean: a user may have failed halfway
        c.stop_watching();
        c.pool.stop();
        c.stop_taps();
        ++c.generation;
        std::unique_lock<std::shared_timed_mutex> ingress(c.ingress_mu);
        std::unique_lock<std::shared_timed_mutex> blocks(c.blocks_mu);
        c.release_pools();
        c.groups.clear();  // they point into the blocks
        c.blocks.clear();
        c.inputs_by_name.clear();
        return Result::error;
    }
    c.watch_go_live();
    c.state = LifecycleState::inactive;
    return Result::ok;
}

void Container::world_started_over() { core_->started_over = true; }

void Container::ros_input_drained(std::size_t ros_in) {
    const auto ri = std::atomic_load(&core_->rosin);
    if (ros_in < ri->size()) (*ri)[ros_in].drained = true;
}

Result Container::activate() {
    auto& c = *core_;
    std::lock_guard<std::mutex> lk(c.lifecycle_mu);
    ChangedOnReturn changed{c};  // after the state is set
    if (c.state != LifecycleState::inactive) {
        c.emit(Severity::error, "activate: the box is not inactive");
        return Result::error;
    }
    if (!c.run_plugins(HandlerKind::activate) || !c.run_lifecycle(HandlerKind::activate)) return Result::error;
    // The sim target: the world started over (its time went back), so its data from before, still on its way, is not
    // taken as this epoch's: it is stamped at or after the time the box stopped
    {
        const bool over = c.started_over.exchange(false) && c.stopped_at_ns.load() >= 0;
        c.stale_until = Steady::now() + std::chrono::seconds(1);
        if (auto ri = std::atomic_load(&c.rosin))
            for (auto& r : *ri) r.stale_gate = !r.drained.exchange(false) && over;
    }
    // Filesystem sources sent their values at configure; drivers and timers start below
    {
        const std::int64_t now_ros = c.clock->now().ns;              // input_timeout counts from activate
        c.ticks_seen_ns = std::numeric_limits<std::int64_t>::min();  // lockstep: the timer has not looked yet
        c.ticks_next_ns = 0;
        for (auto& bp : c.blocks) {
            std::lock_guard<std::mutex> bl(bp->mu);
            for (auto& in : bp->in) {
                in.last_seen_ns = now_ros;
                in.timed_out = false;
                in.upstream_ended = false;  // a new round
                in.sync_last.reset();
                in.wd_armed = false;  // an actuator's watchdog waits for the first command again
            }
            if (bp->actuator) {  // driving again; an emergency latch ends here
                bp->actuator->stopped = false;
                bp->actuator->latched = false;
                bp->actuator->pending.reset();
                bp->actuator->last_ns = std::numeric_limits<std::int64_t>::min();  // a new epoch's time may start over
            }
            if (bp->sim_state) {  // a sim device bridge reads nothing from before (a world that started over)
                std::lock_guard<std::mutex> sl(bp->sim_state->mu);
                for (auto& m : bp->sim_state->latest) m.reset();
            }
            for (auto& s : bp->syncs) {
                s->formed = false;
                s->lost_unformed = false;
                s->no_group_warned = false;
            }
        }
        for (auto& bp : c.blocks) {
            c.set_health(*bp, HealthSource::input, Health::ok, {});
            c.set_health(*bp, HealthSource::ticks, Health::ok, {});
            c.set_health(*bp, HealthSource::actuator, Health::ok, {});
            if (bp->bt) {  // per activation
                bp->bt->overflow_warned = false;
                bp->bt->bad_status_warned = false;
            }
        }
        std::lock_guard<std::mutex> bl(c.box_health_mu);
        c.box_error.clear();  // a stop_box stop, or a cleanup failure, is over once the box runs again
    }
    c.stop_pending = false;
    {
        std::lock_guard<std::mutex> sl(c.stopper_mu);
        c.closing = false;  // a shutdown that did not finish (it could not deactivate) is over once the box runs again
    }
    c.eos_reset();  // a new round
    c.replay_lossless = false;
    c.replay_last_ns = 0;
    c.dispatch = !c.before_start;
    c.sources_on = true;
    {
        std::lock_guard<std::mutex> lk(c.tap_mu);
        for (auto& tp : c.taps)
            if (tp->res) c.start_resource_tap(*tp);
    }
    bool start = true;
    if (c.before_start) {
        start = c.before_start();
        c.dispatch = true;
        for (auto& bp : c.blocks)  // what arrived meanwhile
            if (auto w = c.claim(*bp)) c.post(std::move(w));
    }
    if (start) {
        c.start_timer();
        c.start_drivers();
        c.start_groups();          // after every member activated
        for (auto& bp : c.blocks)  // a device that is not opened (a replay or job) has nothing to read: it ends
            if (bp->dev && !bp->dev->drive && bp->desc->device_reads()) c.driver_ended(*bp);
    }
    internal::box_activated();
    c.thread_baseline_now();
    c.state = LifecycleState::active;
    return start ? Result::ok : Result::error;
}

Result Container::deactivate() {
    auto& c = *core_;
    std::lock_guard<std::mutex> lk(c.lifecycle_mu);
    ChangedOnReturn changed{c};  // after the state is set
    if (c.state != LifecycleState::active) {
        c.emit(Severity::error, "deactivate: the box is not active");
        return Result::error;
    }
    const SteadyTime deadline = Steady::now() + c.box.stop_timeout;
    internal::box_deactivated();
    {
        std::lock_guard<std::mutex> tl(c.thread_mu);
        c.thread_baseline = -1;
    }

    // 1. stop the sources: external input, drivers, timers
    c.sources_on = false;  // new pushes return false without taking the lock
    if (c.g.target == Target::sim)
        c.stopped_at_ns = c.clock->now().ns;  // a reset: what is stamped later is from before it
    {
        std::unique_lock<std::shared_timed_mutex> ingress(c.ingress_mu, deadline);  // pushes already in flight
        if (!ingress.owns_lock()) {
            c.emit(Severity::error,
                   "deactivate: external input did not stop within stop_timeout; the process must be restarted");
            c.stop_timer();  // the timer is ours and never blocks; only user threads are left behind
            c.state = LifecycleState::needs_restart;
            return Result::restart_required;
        }
    }
    c.stop_cv.notify_all();  // PERIOD stops with sources_on; the timer keeps expiring calls while draining
    // Restarts: a driver's is cancelled (the sources stop); an algorithm's skips the rest of its backoff, so
    // the drain below is done by the new instance
    for (auto& bp : c.blocks) {
        std::lock_guard<std::mutex> bl(bp->mu);
        if (bp->restart != BlockRt::Restart::backoff) continue;
        if (bp->is_driver()) bp->restart = BlockRt::Restart::none;
        else bp->restart_due = Steady::now();
    }
    c.kick_timer();
    if (!c.join_drivers_until(deadline)) {
        c.stop_timer();
        c.state = LifecycleState::needs_restart;
        return Result::restart_required;
    }
    // Groups stop after their running cycle; their actuators' SAFE_STOP comes before the drain
    if (!c.stop_groups_until(deadline)) {
        c.stop_timer();
        c.state = LifecycleState::needs_restart;
        return Result::restart_required;
    }

    // 2. drain: process everything already in the box until it is quiescent. Once quiescent, endings
    // that can still produce data come first, each followed by another drain: (a) sync groups: complete ones, then
    // SYNC_TIMEOUT, (b) blocked requests answered abandoned, whose reply handlers may emit what other blocked data
    // waits for. (c) Only when none is left, the rest of the blocked data is discarded, which produces nothing.
    std::map<std::pair<std::size_t, std::size_t>, std::size_t> abandon_rounds;  // caller (block, call port) -> rounds
    for (;;) {
        if (!c.wait_quiescent_until(deadline)) {
            std::string why;
            std::vector<std::pair<std::size_t, std::string>> repeat;
            for (const auto& [port, rounds] : abandon_rounds)
                if (rounds >= 2)
                    repeat.push_back({rounds, "'" + c.blocks[port.first]->name + "." +
                                                  c.blocks[port.first]->desc->calls[port.second].name + "'"});
            std::sort(repeat.rbegin(), repeat.rend());
            for (const auto& [rounds, name] : repeat)
                why += (why.empty() ? "; " : ", ") + name + " kept calling again after abandoned replies (" +
                       std::to_string(rounds) + " rounds)";
            if (!why.empty()) why += ". A reply handler should not retry on abandoned";
            c.emit(Severity::error,
                   "deactivate: the box did not drain within stop_timeout" + why + "; the process must be restarted");
            c.stop_timer();  // the timer is ours and never blocks; only user threads are left behind
            c.state = LifecycleState::needs_restart;
            return Result::restart_required;
        }
        // (a) sync groups
        bool sync_ran = false;
        for (auto& bp : c.blocks) {
            if (bp->syncs.empty()) continue;
            bool runnable;
            {
                std::lock_guard<std::mutex> blk(bp->mu);
                runnable = c.sync_flush(*bp);
            }
            if (!runnable) continue;
            if (auto w = c.claim(*bp)) {  // a block that cannot run any more leaves them to step c
                sync_ran = true;
                c.post(std::move(w));
            }
        }
        if (sync_ran) continue;  // they may emit what other blocked data waits for: drain again
        // (b) blocked requests
        std::vector<std::shared_ptr<detail::CallRecord>> abandoned;
        for (auto& bp : c.blocks) {
            std::lock_guard<std::mutex> blk(bp->mu);
            Core::take_blocked_requests(*bp, abandoned);
        }
        if (!abandoned.empty()) {
            c.discarded_blocked += abandoned.size();
            c.emit(Severity::warning,
                   "deactivate: answered " + std::to_string(abandoned.size()) + " blocked request(s) abandoned");
            std::set<std::pair<std::size_t, std::size_t>> callers;
            for (const auto& r : abandoned) callers.insert({r->caller_block, r->call_port});
            for (const auto& k : callers) ++abandon_rounds[k];
            for (auto& r : abandoned)
                c.finish_call(r, CallStatus::abandoned, {}, "the request was still blocked when the box stopped");
            continue;  // the replies may make other blocked data runnable: drain again
        }
        // Behavior blocks whose root is RUNNING halt, and their halted outputs drain like the rest
        if (c.halt_running_trees()) continue;
        // (c) the rest of the blocked data
        std::uint64_t discarded = 0;
        for (auto& bp : c.blocks) {
            std::lock_guard<std::mutex> blk(bp->mu);
            discarded += Core::discard_blocked(*bp);
        }
        if (discarded) {
            c.discarded_blocked += discarded;
            c.emit(Severity::warning,
                   "deactivate: discarded " + std::to_string(discarded) +
                       " blocked item(s): sync items that never paired, or latest inputs that never arrived");
        }
        break;
    }
    // The tap queue: only for the rest of stop_timeout; what is left is dropped, never a restart
    // The tap thread drops what is still queued (counted, and warned once it got to them); the item it is writing
    // finishes. Deactivate does not wait for that.
    if (!c.wait_taps_until(deadline)) c.tq_discard.store(c.tq.tail(), std::memory_order_release);
    c.stop_timer();
    c.dispatch = false;

    // 3. lifecycle callback, then the filesystem plugins' (they serve the blocks to the end)
    c.run_lifecycle(HandlerKind::deactivate);
    c.run_plugins(HandlerKind::deactivate);
    c.state = LifecycleState::inactive;
    return Result::ok;
}

Result Container::cleanup() {
    auto& c = *core_;
    std::lock_guard<std::mutex> lk(c.lifecycle_mu);
    if (c.state != LifecycleState::inactive) {
        c.emit(Severity::error, "cleanup: the box is not inactive");
        return Result::error;
    }
    c.stop_watching();  // no reload while the plugins clean up
    const bool users_clean = c.run_lifecycle(HandlerKind::cleanup);
    c.run_plugins(HandlerKind::cleanup);
    c.close_files(users_clean);  // after all users: the clean mark, store: saved
    c.pool.stop();
    c.stop_taps();   // the queue is empty or was dropped by deactivate
    ++c.generation;  // replies to calls of this run are ignored from now on
    std::unique_lock<std::shared_timed_mutex> ingress(c.ingress_mu);
    std::unique_lock<std::shared_timed_mutex> blocks(c.blocks_mu);
    c.release_pools();
    c.groups.clear();  // they point into the blocks
    c.blocks.clear();  // clean restart: instances, queues and latest values are destroyed
    {
        std::lock_guard<std::mutex> clk(c.calls_mu);
        c.pending.clear();
    }
    c.inputs_by_name.clear();
    c.state = LifecycleState::unconfigured;
    return Result::ok;
}

Result Container::shutdown() {
    // A stop_box stop under way finishes first (it runs deactivate on its own thread), and none starts from now on: a
    // block's error during the deactivate below would start one this join had already missed
    {
        std::unique_lock<std::mutex> lk(core_->stopper_mu);
        core_->closing = true;
        if (core_->stopper.joinable() && core_->stopper.get_id() != std::this_thread::get_id()) {
            std::thread t = std::move(core_->stopper);
            lk.unlock();  // it may itself take stopper_mu (a block's error as it deactivates)
            t.join();
        }
    }
    LifecycleState s = state();
    if (s == LifecycleState::needs_restart) return Result::restart_required;
    if (s == LifecycleState::active) {
        Result r = deactivate();
        if (r != Result::ok) return r;
        s = state();
    }
    if (s == LifecycleState::inactive) {
        Result r = cleanup();
        if (r != Result::ok) return r;
    }
    std::lock_guard<std::mutex> lk(core_->lifecycle_mu);
    if (core_->state == LifecycleState::unconfigured) core_->state = LifecycleState::finalized;
    return Result::ok;
}

PushResult Container::push_any(const std::string& port, AnyMsg msg) {
    auto& c = *core_;
    if (!c.sources_on)
        return PushResult::not_active;  // only while active; checked before the lock so
                                        // that a stopped box is never contended by pushes
    std::shared_lock<std::shared_timed_mutex> ingress(c.ingress_mu);
    if (!c.sources_on) return PushResult::not_active;  // deactivate started between the check and the lock
    auto it = c.inputs_by_name.find(port);
    if (it == c.inputs_by_name.end()) return PushResult::no_such_port;
    if (it->second.b->desc->inputs[it->second.port].type != msg.type) return PushResult::type_mismatch;
    c.deliver_and_post(it->second, std::move(msg));
    return PushResult::accepted;
}

PushResult Container::push_remote(std::size_t remote_in, AnyMsg msg) {
    auto& c = *core_;
    ChangedOnReturn changed{c};
    auto count = [&c, remote_in](internal::Counter RemoteInRt::* field) {
        auto rin = std::atomic_load(&c.rin);
        if (remote_in < rin->size()) ((*rin)[remote_in].*field).add();
    };
    if (!c.sources_on) {
        count(&RemoteInRt::not_active);
        return PushResult::not_active;
    }
    std::shared_lock<std::shared_timed_mutex> ingress(c.ingress_mu);
    if (!c.sources_on) {
        count(&RemoteInRt::not_active);
        return PushResult::not_active;
    }
    if (remote_in >= c.model.remote_in.size()) return PushResult::no_such_port;
    if (c.model.remote_in[remote_in].type != msg.type) {
        count(&RemoteInRt::type_mismatch);
        return PushResult::type_mismatch;
    }
    // After the input ended nothing it brings may trigger; checked and delivered under the gate (RemoteGate)
    auto& gate = c.remote_gates[remote_in];
    {
        std::lock_guard<std::mutex> gl(gate.mu);
        if (!gate.closed) {
            // Counted once its work is posted, as push_ros counts: lockstep's done takes the count and quiescence
            // after it to mean that work has run
            c.deliver_and_post(c.remote_targets[remote_in], std::move(msg));
            count(&RemoteInRt::received);
            return PushResult::accepted;
        }
    }
    count(&RemoteInRt::after_end);
    if (!gate.said.exchange(true))
        c.emit(Severity::warning,
               "input " + c.model.remote_in[remote_in].topic +
                   ": a message came after its end (its sender's "
                   "last message did not arrive within eos_timeout); box '" +
                   c.box_name +
                   "' turns away what comes on it until the next activate (see after_end in its input statistics)");
    return PushResult::ended;
}

// ---- the ROS boundary's ingress ----
// One lane per subscription: items run on the box's workers in the order posted, one at a time, at most
// kIngressRun in a row before the lane goes to the back of the pool (as a block that keeps finding work)
class IngressLane : public std::enable_shared_from_this<IngressLane> {
public:
    IngressLane(std::shared_ptr<Container::Core> core, std::size_t depth)
        : core_(std::move(core)), depth_(std::max<std::size_t>(depth, 1)) {}

    bool post(internal::Task work, internal::Task dropped) {
        auto& c = *core_;
        // Counted before sources_on is read, both seq_cst, as in ask_tree: deactivate turns sources_on off and then
        // waits for quiescence, so it either sees this count or this sees sources_on off. Not under ingress_mu
        // (docs/plans/issues/2026-12-27-ingress-lane-counted-after-check.md)
        c.outstanding.fetch_add(1, std::memory_order_seq_cst);
        if (!c.sources_on.load(std::memory_order_seq_cst)) {
            c.finished_one();
            return false;
        }
        internal::Task gone;
        bool start = false;
        bool extra = false;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (q_.size() >= depth_) {  // the newest takes the oldest one's place (and its unfinished count)
                gone = std::move(q_.pop_front().dropped);
                extra = true;
            }
            q_.push_back({std::move(work), std::move(dropped)});
            if (!running_) running_ = start = true;
        }
        if (extra) c.finished_one();
        if (gone) gone();
        if (start) c.pool.post([self = shared_from_this()] { self->run(); });
        return true;
    }

    bool enter() {
        auto& c = *core_;
        c.outstanding.fetch_add(1, std::memory_order_seq_cst);
        if (!c.sources_on.load(std::memory_order_seq_cst)) {
            c.finished_one();
            return false;
        }
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (!running_) {
                running_ = true;
                return true;
            }
        }
        c.finished_one();
        return false;
    }
    void leave() {
        auto& c = *core_;
        {
            std::lock_guard<std::mutex> lk(mu_);
            running_ = !q_.empty();
            if (running_) c.pool.post([self = shared_from_this()] { self->run(); });
        }
        c.finished_one();
    }

private:
    static constexpr int kIngressRun = 16;
    struct Item {
        internal::Task work, dropped;
    };

    void run() {
        auto& c = *core_;
        for (int n = 0;; ++n) {
            Item it;
            {
                std::lock_guard<std::mutex> lk(mu_);
                if (q_.empty()) {
                    running_ = false;
                    return;
                }
                if (n == kIngressRun) {
                    c.pool.post([self = shared_from_this()] { self->run(); });
                    return;
                }
                it = q_.pop_front();
            }
            try {
                it.work();
            } catch (...) {  // the ROS layer's work reports its own failures; nothing may escape a worker
            }
            c.finished_one();
        }
    }

    std::shared_ptr<Container::Core> core_;
    const std::size_t depth_;
    std::mutex mu_;
    internal::Fifo<Item> q_;
    bool running_ = false;  // a task of this lane is in the pool or running, or a thread entered it
};

std::shared_ptr<IngressLane> Container::ingress_lane(std::size_t depth) {
    return std::make_shared<IngressLane>(core_, depth);
}

bool Container::post_ingress(IngressLane& lane, std::function<void()> work, std::function<void()> dropped) {
    return lane.post(std::move(work), std::move(dropped));
}

bool Container::enter_ingress(IngressLane& lane) { return lane.enter(); }
void Container::leave_ingress(IngressLane& lane) { lane.leave(); }

Time Container::now() const { return core_->clock->now(); }

void Container::note_remote(std::size_t remote_in, RemoteEvent e, std::uint64_t n) {
    ChangedOnReturn changed{*core_};
    auto rin = std::atomic_load(&core_->rin);
    if (remote_in >= rin->size()) return;
    auto& r = (*rin)[remote_in];
    switch (e) {
        case RemoteEvent::lost: r.lost.add(n); break;
        case RemoteEvent::type_mismatch: r.type_mismatch.add(n); break;
        case RemoteEvent::malformed: r.malformed.add(n); break;
        case RemoteEvent::dropped: r.dropped.add(n); break;
    }
}

void Container::remote_link_state(std::size_t remote_in, bool ok, const std::string& message) {
    auto& c = *core_;
    std::shared_lock<std::shared_timed_mutex> lk(c.blocks_mu);
    if (remote_in >= c.model.remote_in_targets.size()) return;
    for (const auto& t : c.model.remote_in_targets[remote_in])
        if (t.block < c.blocks.size())
            c.set_health(*c.blocks[t.block], HealthSource::ros, ok ? Health::ok : Health::error,
                         ok ? std::string() : message);
}

PushResult Container::push_ros(std::size_t ros_in, std::shared_ptr<void> payload, std::optional<Time> header_stamp,
                               std::optional<Time> received) {
    auto& c = *core_;
    ChangedOnReturn changed{c};
    auto stats = std::atomic_load(&c.rosin);
    auto count = [&](internal::Counter RosInRt::* field) {
        if (ros_in < stats->size()) ((*stats)[ros_in].*field).add();
    };
    if (!c.sources_on) {
        count(&RosInRt::not_active);
        return PushResult::not_active;
    }
    std::shared_lock<std::shared_timed_mutex> ingress(c.ingress_mu);
    if (!c.sources_on) {
        count(&RosInRt::not_active);
        return PushResult::not_active;
    }
    if (ros_in >= c.model.ros_in.size()) return PushResult::no_such_port;
    stats = std::atomic_load(&c.rosin);  // current under the lock
    const auto& ep = c.model.ros_in[ros_in];
    auto& rs = (*stats)[ros_in];
    // Envelope stamp from the port's setting
    Time stamp;
    const bool zero = !header_stamp || header_stamp->ns == 0;
    switch (ep.stamp) {
        case RosStamp::header:
            if (zero) {
                rs.zero_stamp.add();
                if (!rs.zero_logged.exchange(true)) {
                    const std::string m = "ROS input '" + ep.block + "." + ep.port + "' (" + ep.topic +
                                          ") received header.stamp 0 and dropped it (stamp: header); use stamp: "
                                          "header_or_receive to stamp such messages with the receive time";
                    c.set_health(*c.blocks[c.model.ros_in_ref[ros_in].block], HealthSource::ros, Health::degraded, m);
                }
                return PushResult::zero_stamp;
            }
            stamp = *header_stamp;
            break;
        case RosStamp::header_or_receive: stamp = zero ? (received ? *received : c.clock->now()) : *header_stamp; break;
        case RosStamp::world: stamp = header_stamp ? *header_stamp : received ? *received : c.clock->now(); break;
        default: stamp = received ? *received : c.clock->now(); break;
    }
    if (rs.stale_gate.load(std::memory_order_relaxed) && header_stamp) {  // judged by the time the world wrote
        // Not for longer than anything can be on its way: a box that stopped right after the world's start has only
        // newer messages to come
        if (header_stamp->ns >= c.stopped_at_ns.load() && Steady::now() < c.stale_until.load()) {
            rs.old_epoch.add();
            return PushResult::old_epoch;
        }
        rs.stale_gate = false;  // the new epoch's data has come
    }
    // Counted once its work is posted (or the bridge holds it): lockstep's done takes a count and quiescence after it
    // to mean that work has run; counted first, a look between the two saw it arrived and nothing in flight
    // (docs/plans/issues/2026-12-19-sim-reset-readings-shifted.md)
    const auto& ref = c.model.ros_in_ref[ros_in];
    if (auto& sim = c.blocks[ref.block]->sim_state) {  // a sim device bridge: kept until it is read
        sim->store(ref.port, AnyMsg{ep.type, stamp, nullptr, std::move(payload)});
        rs.received.add();
        return PushResult::accepted;
    }
    c.emit_source(*c.blocks[ref.block], ref.port, AnyMsg{ep.type, stamp, nullptr, std::move(payload)});
    rs.received.add();
    return PushResult::accepted;
}

void Container::note_ros_in(std::size_t ros_in, RosEvent e, const std::string& detail) {
    auto& c = *core_;
    ChangedOnReturn changed{c};
    auto s = std::atomic_load(&c.rosin);
    if (ros_in >= s->size()) return;
    auto& r = (*s)[ros_in];
    if (e == RosEvent::malformed) {
        r.malformed.add();
        return;
    }
    if (e == RosEvent::dropped) {
        r.dropped.add();
        return;
    }
    // Health first, then the count: whoever has seen the count sees the block degraded
    {
        std::shared_lock<std::shared_timed_mutex> lk(c.blocks_mu);
        if (ros_in < c.model.ros_in.size() && c.model.ros_in_ref[ros_in].block < c.blocks.size()) {
            const auto& ep = c.model.ros_in[ros_in];
            c.set_health(*c.blocks[c.model.ros_in_ref[ros_in].block], HealthSource::ros, Health::degraded,
                         "ROS input '" + ep.block + "." + ep.port + "' (" + ep.topic +
                             "): a publisher's QoS is incompatible with the subscription" +
                             (detail.empty() ? "" : " (" + detail + ")") + "; its messages are not received");
        }
    }
    r.qos_incompatible.add();
}

void Container::note_ros_out(std::size_t ros_out, RosEvent e, const std::string& detail) {
    auto& c = *core_;
    ChangedOnReturn changed{c};
    auto s = std::atomic_load(&c.rosout);
    if (ros_out >= s->size()) return;
    auto& r = (*s)[ros_out];
    if (e == RosEvent::malformed) {
        r.failed.add();
        return;
    }
    {  // health first, then the count (as note_ros_in)
        std::shared_lock<std::shared_timed_mutex> lk(c.blocks_mu);
        if (ros_out < c.model.ros_out.size() && c.model.ros_out_ref[ros_out].block < c.blocks.size()) {
            const auto& ep = c.model.ros_out[ros_out];
            c.set_health(*c.blocks[c.model.ros_out_ref[ros_out].block], HealthSource::ros, Health::degraded,
                         "ROS output '" + ep.block + "." + ep.port + "' (" + ep.topic +
                             "): a subscriber's QoS is incompatible with the publisher" +
                             (detail.empty() ? "" : " (" + detail + ")") + "; it receives nothing");
        }
    }
    r.qos_incompatible.add();
}

PushResult Container::call_ros(std::size_t service_in, std::shared_ptr<void> request, RosCallDone done) {
    auto& c = *core_;
    // New external requests are refused once deactivate starts; calls already made finish with the drain
    if (!c.sources_on) {
        done(CallStatus::unavailable, {}, "box '" + c.box_name + "' is not active");
        return PushResult::not_active;
    }
    std::shared_lock<std::shared_timed_mutex> ingress(c.ingress_mu);
    if (!c.sources_on) {
        ingress.unlock();
        done(CallStatus::unavailable, {}, "box '" + c.box_name + "' is not active");
        return PushResult::not_active;
    }
    if (service_in >= c.model.srv_in.size()) {
        ingress.unlock();
        done(CallStatus::unavailable, {}, "no such service");
        return PushResult::no_such_port;
    }
    auto& b = *c.blocks[c.model.srv_in_block[service_in]];
    b.srv_requests.add();
    if (!b.desc->service_error_reply) {
        BlockRt* pb = &b;
        done = [pb, done = std::move(done)](CallStatus st, AnyMsg response, std::string error) {
            if (st != CallStatus::ok) pb->srv_unanswered.add();
            done(st, std::move(response), std::move(error));
        };
    }
    AnyMsg req{c.model.srv_in[service_in].request, c.clock->now(), nullptr, std::move(request)};
    c.send_call(b, 0, std::move(req), std::move(done));
    return PushResult::accepted;
}

std::vector<RosServiceEndpoint> Container::ros_services_in() const {
    std::shared_lock<std::shared_timed_mutex> lk(core_->blocks_mu);
    return core_->model.srv_in;
}

std::vector<RosServiceEndpoint> Container::ros_services_out() const {
    std::shared_lock<std::shared_timed_mutex> lk(core_->blocks_mu);
    return core_->model.srv_out;
}

std::vector<RosEndpoint> Container::ros_inputs() const {
    std::shared_lock<std::shared_timed_mutex> lk(core_->blocks_mu);
    return core_->model.ros_in;
}

std::vector<RosEndpoint> Container::ros_outputs() const {
    std::shared_lock<std::shared_timed_mutex> lk(core_->blocks_mu);
    return core_->model.ros_out;
}

const char* to_string(RosStamp s) {
    switch (s) {
        case RosStamp::header: return "header";
        case RosStamp::header_or_receive: return "header_or_receive";
        case RosStamp::receive: return "receive";
        case RosStamp::world: return "world";
        case RosStamp::envelope: return "envelope";
        case RosStamp::message: return "message";
    }
    return "?";
}

std::vector<RemoteEndpoint> Container::remote_outputs() const {
    std::shared_lock<std::shared_timed_mutex> lk(core_->blocks_mu);
    return core_->model.remote_out;
}

std::vector<RemoteEndpoint> Container::remote_inputs() const {
    std::shared_lock<std::shared_timed_mutex> lk(core_->blocks_mu);
    return core_->model.remote_in;
}

const char* to_string(PushResult r) {
    switch (r) {
        case PushResult::accepted: return "accepted";
        case PushResult::not_active: return "not_active";
        case PushResult::no_such_port: return "no_such_port";
        case PushResult::type_mismatch: return "type_mismatch";
        case PushResult::zero_stamp: return "zero_stamp";
        case PushResult::old_epoch: return "old_epoch";
        case PushResult::ended: return "ended";
    }
    return "?";
}

void Container::remote_input_ended(std::size_t remote_in) {
    auto& c = *core_;
    std::shared_lock<std::shared_timed_mutex> lk(c.blocks_mu);
    if (remote_in >= c.remote_ended.size() || !c.sources_on) return;
    {  // first: what is pushed from now on is turned away, what was pushed is queued and seen by the evaluation
        std::lock_guard<std::mutex> gl(c.remote_gates[remote_in].mu);
        c.remote_gates[remote_in].closed = true;
    }
    Core::EosFlux flux(c);
    Core::EosNotes n;
    {
        std::lock_guard<std::mutex> el(c.eos_mu);
        if (c.remote_ended[remote_in]) return;
        c.remote_ended[remote_in] = 1;
        c.eos_any = true;
        for (const auto& t : c.model.remote_in_targets[remote_in]) {
            auto& tb = *c.blocks[t.block];
            if (t.port < tb.in_ended.size() && tb.desc->inputs[t.port].trigger != Trigger::latest)
                tb.in_ended[t.port] = 1;
            tb.eos_touched = true;
            if (t.port < tb.in.size()) c.mark_upstream_ended(tb.in[t.port]);
        }
    }
    c.warn_remote_loss(remote_in);
    c.eos_dispatch(n);
    c.eos_eval();
}

bool Container::eos_done() const { return core_->eos_complete && core_->remote_ends_pending == 0; }

void Container::reload_file(const std::string& path) { core_->file_changed(path); }

bool Container::settled(Time t) {
    auto& c = *core_;
    if (!c.sources_on || !c.seen_time(t.ns)) return false;
    const SteadyTime now = Steady::now();
    return c.wait_quiescent_until(now) && c.wait_taps_until(now) && c.wait_quiescent_until(now);
}

std::optional<Time> Container::next_due() {
    auto& c = *core_;
    std::optional<std::int64_t> next;
    auto take = [&](std::int64_t ns) {
        if (ns > 0 && (!next || ns < *next)) next = ns;
    };
    take(c.ticks_next_ns.load());
    std::shared_lock<std::shared_timed_mutex> lk(c.blocks_mu);
    for (auto& gp : c.groups) {
        std::lock_guard<std::mutex> gl(gp->mu);
        if (!gp->stop && !gp->ended && !gp->exited) take(gp->next_ns.load());
    }
    for (auto& bp : c.blocks) {
        std::lock_guard<std::mutex> bl(bp->mu);
        if (bp->ended) continue;
        for (const auto& in : bp->in) {
            if (in.upstream_ended) continue;
            if (in.timeout_ns && !in.timed_out) take(in.last_seen_ns + *in.timeout_ns + 1);  // input_timeout
            if (bp->actuator && !bp->actuator->stopped && in.watchdog_ns && in.wd_armed)
                take(in.wd_last_ns + *in.watchdog_ns + 1);  // WATCHDOG
        }
    }
    if (!next) return std::nullopt;
    return Time{*next};
}

Container::FlowCounts Container::flow_counts() const {
    auto& c = *core_;
    FlowCounts f;
    if (auto ri = std::atomic_load(&c.rosin))
        for (const auto& r : *ri)
            f.ros_in.push_back(r.received.get() + r.zero_stamp.get() + r.not_active.get() + r.malformed.get() +
                               r.dropped.get() + r.old_epoch.get());
    if (auto ro = std::atomic_load(&c.rosout))
        for (const auto& r : *ro) f.ros_out.push_back(r.sent.get() + r.failed.get());
    if (auto ri = std::atomic_load(&c.rin))
        for (const auto& r : *ri)
            f.remote_in.push_back(r.received.get() + r.lost.get() + r.not_active.get() + r.type_mismatch.get() +
                                  r.malformed.get() + r.dropped.get() + r.after_end.get());
    std::shared_lock<std::shared_timed_mutex> lk(c.blocks_mu);
    for (const auto& r : c.rout) f.remote_out.push_back(r.sent.get() + r.failed.get());
    return f;
}

std::optional<Container::FlowCounts> Container::settled_counts(Time t) {
    // settled alone does not tell which counts it goes with: a message that arrives after it is counted as well, its
    // work still to run. The same counts before and after it are of what had run when it was true
    auto before = flow_counts();
    if (!settled(t) || !(flow_counts() == before)) return std::nullopt;
    return before;
}

bool Container::wait_for_change(const std::function<bool()>& ready, std::chrono::steady_clock::time_point until) {
    auto& c = *core_;
    for (;;) {  // after a change, wait looks at ready() again, once it marked itself asleep (wake.hpp)
        bool r = false;
        c.change_wake.wait([&] { return r = ready(); }, until);
        if (r) return true;
        if (Steady::now() >= until) return ready();
    }
}

void Container::wake_waiter() { core_->changed(); }

void Container::clock_changed() { core_->wake_clock(); }

void Container::Core::wake_clock() {
    kick_timer();
    std::shared_lock<std::shared_timed_mutex> lk(blocks_mu, std::try_to_lock);  // groups poll anyway
    if (lk.owns_lock())
        for (auto& gp : groups) gp->wake();  // a cycle may be due on the simulated clock
}

bool Container::Core::seen_time(std::int64_t t) {
    // A time past now was seen before the clock went back (a world that started over, its box activated on the
    // old time; a replay played again): not this one
    const std::int64_t now_ros = clock->now().ns;
    auto seen = [&](std::int64_t s) { return s >= t && s <= now_ros; };
    if (!seen(ticks_seen_ns.load())) return false;
    std::shared_lock<std::shared_timed_mutex> lk(blocks_mu);
    for (auto& gp : groups) {
        std::lock_guard<std::mutex> gl(gp->mu);
        if (gp->stop || gp->ended || gp->exited) continue;
        if (!seen(gp->seen_ns.load())) return false;
    }
    return true;
}

bool Container::wait_quiescent(Duration timeout) { return core_->wait_quiescent_until(Steady::now() + timeout); }

bool Container::wait_idle(Duration timeout) {
    // The tap thread produces no work for the box, so quiescent then taps done is idle
    const SteadyTime deadline = Steady::now() + timeout;
    return core_->wait_quiescent_until(deadline) && core_->wait_taps_until(deadline) &&
           core_->wait_quiescent_until(deadline);
}

std::string Container::set_tap(const std::string& output, bool record, bool publish) {
    auto& c = *core_;
    std::shared_lock<std::shared_timed_mutex> lk(c.blocks_mu);
    std::string blk, port;
    if (!internal::split_port_ref(output, blk, port)) return "tap '" + output + "': outputs are written block.port";
    if (c.blocks.empty()) return "box '" + c.box_name + "' is not configured";
    for (auto& bp : c.blocks) {
        if (bp->name != blk) continue;
        if (auto why = internal::tap_problem(*bp->desc, blk, port, record, c.box_name, c.box.tap_record); !why.empty())
            return why;
        for (std::size_t j = 0; j < bp->desc->outputs.size(); ++j) {
            if (bp->desc->outputs[j].name != port) continue;
            std::lock_guard<std::mutex> tl(c.tap_mu);
            TapRt& t = c.tap_of(*bp, j);
            t.record = record;
            t.publish = publish;
        }
        return {};
    }
    return "tap '" + output + "': block '" + blk + "' is not in box '" + c.box_name + "'";
}

std::string Container::set_resource_tap(const std::string& resource, bool record, bool publish, Duration period) {
    auto& c = *core_;
    std::shared_lock<std::shared_timed_mutex> lk(c.blocks_mu);
    if (c.blocks.empty()) return "box '" + c.box_name + "' is not configured";
    for (auto& bp : c.blocks) {
        if (!bp->resource || bp->name != resource) continue;
        const bool on = record || publish;
        if (on)
            if (auto why = internal::resource_tap_problem(*bp->desc, resource, record, period, c.box_name,
                                                          c.box.tap_record);
                !why.empty())
                return why;
        std::lock_guard<std::mutex> tl(c.tap_mu);
        if (bp->resource->file) return "tap on resource '" + resource + "': it is a fw::File; a file is not tapped";
        TapRt& t = c.resource_tap_of(*bp);
        if (on) t.period_ns = period.count();
        c.start_resource_tap(t);  // sampled from now on
        t.record = record;
        t.publish = publish;
        lk.unlock();
        c.kick_timer();
        return {};
    }
    return "tap on resource '" + resource + "': box '" + c.box_name + "' has no resource of that name";
}

std::string Container::set_trace_tap(const std::string& block, bool record, bool publish) {
    auto& c = *core_;
    std::shared_lock<std::shared_timed_mutex> lk(c.blocks_mu);
    if (c.blocks.empty()) return "box '" + c.box_name + "' is not configured";
    if (record && !c.box.tap_record)
        return "trace tap on '" + block + "': recording needs tap_record: true, and box '" + c.box_name +
               "' does not set it";
    for (auto& bp : c.blocks) {
        if (bp->name != block) continue;
        if (!bp->bt) return "trace tap on '" + block + "': it is not a behavior block";
        bool was;
        {
            std::lock_guard<std::mutex> tl(c.tap_mu);
            was = Core::tap_on(bp->bt->trace.load());
            c.set_trace_taps(*bp, record, publish);
        }
        // Tree info and a checkpoint, sent by the tree's thread; activate sends them otherwise
        if (!was && (record || publish) && c.state == LifecycleState::active) {
            bp->bt->want_tap_on = true;
            c.ask_tree(*bp);
        }
        return {};
    }
    return "trace tap on '" + block + "': block '" + block + "' is not in box '" + c.box_name + "'";
}

std::string Container::set_key_tap(const std::string& key, bool record, bool publish) {
    auto& c = *core_;
    std::shared_lock<std::shared_timed_mutex> lk(c.blocks_mu);
    if (c.blocks.empty()) return "box '" + c.box_name + "' is not configured";
    if (record && !c.box.tap_record)
        return "tap on key '" + key + "': recording needs tap_record: true, and box '" + c.box_name +
               "' does not set it";
    for (auto& bp : c.blocks) {
        if (!bp->bt || key.compare(0, bp->name.size() + 1, bp->name + "/") != 0) continue;
        const auto slot = Core::key_slot(*bp, key);
        if (!slot) return "tap on key '" + key + "': behavior block '" + bp->name + "' has no such key";
        std::lock_guard<std::mutex> tl(c.tap_mu);
        TapRt* t = c.key_tap_of(*bp, *slot);
        if (!t)
            return "tap on key '" + key + "': its type " + std::string(bp->bt->plan->slots[*slot].type) +
                   " is an in-process type without a view; it cannot be tapped";
        const bool was = Core::tap_on(t);
        t->record = record;
        t->publish = publish;
        // Its current value, sent by the tree's thread; activate sends it otherwise
        if (!was && (record || publish) && c.state == LifecycleState::active) {
            bp->bt->key_resend[*slot] = true;
            bp->bt->want_keys = true;
            c.ask_tree(*bp);
        }
        return {};
    }
    return "tap on key '" + key + "': write it block/key, with a behavior block of box '" + c.box_name + "'";
}

std::string Container::set_stream(StreamKind kind, const std::string& name, bool on) {
    auto& c = *core_;
    std::shared_lock<std::shared_timed_mutex> lk(c.blocks_mu);
    if (c.blocks.empty()) return "box '" + c.box_name + "' is not configured";
    const bool active = c.state == LifecycleState::active;
    switch (kind) {
        case StreamKind::output: {
            std::string blk, port;
            if (!internal::split_port_ref(name, blk, port))
                return "stream '" + name + "': outputs are written block.port";
            for (auto& bp : c.blocks) {
                if (bp->name != blk) continue;
                if (auto why = internal::tap_problem(*bp->desc, blk, port, false, c.box_name, c.box.tap_record);
                    !why.empty())
                    return why;
                for (std::size_t j = 0; j < bp->desc->outputs.size(); ++j)
                    if (bp->desc->outputs[j].name == port) {
                        std::lock_guard<std::mutex> tl(c.tap_mu);
                        c.tap_of(*bp, j).stream = on;
                    }
                return {};
            }
            return "stream '" + name + "': block '" + blk + "' is not in box '" + c.box_name + "'";
        }
        case StreamKind::trace:
            for (auto& bp : c.blocks) {
                if (bp->name != name) continue;
                if (!bp->bt) return "stream of the trace of '" + name + "': it is not a behavior block";
                bool was;
                {
                    std::lock_guard<std::mutex> tl(c.tap_mu);
                    auto ts = c.trace_taps_of(*bp);
                    was = ts[2]->stream;
                    for (TapRt* t : ts) t->stream = on;
                }
                // The watcher starts from tree info and a checkpoint, sent by the tree's thread
                if (on && !was && active) {
                    bp->bt->want_tap_on = true;
                    c.ask_tree(*bp);
                }
                return {};
            }
            return "stream of the trace of '" + name + "': block '" + name + "' is not in box '" + c.box_name + "'";
        case StreamKind::key:
            for (auto& bp : c.blocks) {
                if (!bp->bt || name.compare(0, bp->name.size() + 1, bp->name + "/") != 0) continue;
                const auto slot = Core::key_slot(*bp, name);
                if (!slot) return "stream of key '" + name + "': behavior block '" + bp->name + "' has no such key";
                bool was;
                {
                    std::lock_guard<std::mutex> tl(c.tap_mu);
                    TapRt* t = c.key_tap_of(*bp, *slot);
                    if (!t)
                        return "stream of key '" + name + "': its type " +
                               std::string(bp->bt->plan->slots[*slot].type) +
                               " is an in-process type without a view; it cannot be tapped";
                    was = t->stream;
                    t->stream = on;
                }
                if (on && !was && active) {  // its current value
                    bp->bt->key_resend[*slot] = true;
                    bp->bt->want_keys = true;
                    c.ask_tree(*bp);
                }
                return {};
            }
            return "stream of key '" + name + "': write it block/key, with a behavior block of box '" + c.box_name +
                   "'";
        case StreamKind::resource:
            for (auto& bp : c.blocks) {
                if (!bp->resource || bp->name != name) continue;
                if (bp->resource->file)
                    return "stream of resource '" + name + "': it is a fw::File; a file is not tapped";
                if (auto why = internal::resource_tap_problem(*bp->desc, name, false, Duration{1}, c.box_name,
                                                              c.box.tap_record);
                    !why.empty())
                    return why;
                std::lock_guard<std::mutex> tl(c.tap_mu);
                TapRt& t = c.resource_tap_of(*bp);
                if (on && t.period_ns.load() <= 0)
                    return "stream of resource '" + name +
                           "': a resource tap needs a period, and none was given; turn its "
                           "tap on with a period first (taps: in the graph, or the editor), then stream it";
                const bool was = t.on();
                t.stream = on;
                if (on) t.resample = true;
                if (on && !was) c.start_resource_tap(t);
                lk.unlock();
                c.kick_timer();
                return {};
            }
            return "stream of resource '" + name + "': box '" + c.box_name + "' has no resource of that name";
    }
    return "unknown stream kind";
}

void Container::clear_streams() {
    auto& c = *core_;
    std::lock_guard<std::mutex> tl(c.tap_mu);
    for (auto& t : c.taps) t->stream = false;
}

void Container::stream_resend(StreamKind kind, const std::string& name) {
    auto& c = *core_;
    std::shared_lock<std::shared_timed_mutex> lk(c.blocks_mu);
    if (c.state != LifecycleState::active) return;  // activate sends them anyway
    for (auto& bp : c.blocks) {
        if (kind == StreamKind::trace && bp->name == name && bp->bt) {
            bp->bt->resend_info = true;
            bp->bt->resync = true;  // a RESYNC checkpoint, also after the stream dropped some
            c.ask_tree(*bp);
            return;
        }
        if (kind == StreamKind::key && bp->bt && name.compare(0, bp->name.size() + 1, bp->name + "/") == 0) {
            if (const auto slot = Core::key_slot(*bp, name)) {
                bp->bt->key_resend[*slot] = true;
                bp->bt->want_keys = true;
                c.ask_tree(*bp);
            }
            return;
        }
        if (kind == StreamKind::resource && bp->resource && bp->name == name) {
            if (TapRt* t = bp->resource->tap.load()) t->resample = true;
            return;
        }
    }
}

void Container::set_stream_sink(std::function<void(const StreamItem&)> sink) {
    auto& c = *core_;
    std::lock_guard<std::mutex> lk(c.stream_mu);
    c.stream_sink = std::move(sink);
}

std::vector<Container::Tappable> Container::tappables() const {
    auto& c = *core_;
    std::shared_lock<std::shared_timed_mutex> lk(c.blocks_mu);
    std::vector<Tappable> r;
    const std::string pre = "/fw/tap/" + c.box_name + "/";
    for (auto& bp : c.blocks) {
        if (bp->resource) {
            if (bp->resource->file ||
                !internal::resource_tap_problem(*bp->desc, bp->name, false, Duration{1}, c.box_name, c.box.tap_record)
                     .empty())
                continue;
            const auto& p = *bp->resource->port;
            const TapRt* t = bp->resource->tap.load();
            r.push_back({StreamKind::resource, bp->name, pre + bp->name, std::string(p.wire.empty() ? p.view : p.wire),
                         t && t->period_ns.load() > 0});
            continue;
        }
        for (const auto& p : bp->desc->outputs)
            if (internal::tap_problem(*bp->desc, bp->name, p.name, false, c.box_name, c.box.tap_record).empty())
                r.push_back({StreamKind::output, bp->name + "." + p.name, pre + bp->name + "/" + p.name,
                             std::string(p.wire.empty() ? p.view : p.wire), false});
        if (!bp->bt) continue;
        r.push_back(
            {StreamKind::trace, bp->name, pre + bp->name + "/_trace", std::string(type_info<BtTrace>().wire), false});
        const auto& slots = bp->bt->plan->slots;
        for (std::size_t k = 0; k < slots.size(); ++k) {
            const auto& sp = bp->bt->slot_port[k];
            if (!sp.codec && !sp.view_codec) continue;
            r.push_back({StreamKind::key, bp->name + "/" + slots[k].name, pre + bp->name + "/_key/" + slots[k].name,
                         std::string(sp.codec ? sp.wire : sp.view), false});
        }
    }
    return r;
}

std::vector<TapEndpoint> Container::taps() const {
    auto& c = *core_;
    std::lock_guard<std::mutex> lk(c.tap_mu);
    std::vector<TapEndpoint> r;
    for (const auto& t : c.taps) {
        TapEndpoint ep = t->ep;
        ep.record = t->record;
        ep.publish = t->publish;
        ep.stream = t->stream;
        ep.period = Duration{t->period_ns.load()};
        r.push_back(std::move(ep));
    }
    return r;
}

BoxStats Container::stats() const {
    BoxStats s;
    auto& c = *core_;
    // Only guards the blocks' lifetime (configure / cleanup); no scheduler lock is taken
    std::shared_lock<std::shared_timed_mutex> lk(c.blocks_mu);
    Health box_worst = Health::ok;
    std::string box_worst_message;
    for (auto& bp : c.blocks) {
        for (std::size_t j = 0; j < bp->out.size(); ++j) {
            const auto& o = bp->out[j];
            s.outputs.push_back(
                {bp->name, bp->desc->outputs[j].name, o.sent.get(), o.age.snapshot(), o.stamp_in_future.get()});
        }
        for (std::size_t j = 0; j < bp->remote.size(); ++j) {
            if (!bp->remote[j]) continue;
            const auto& ro = c.rout[*bp->remote[j]];
            s.remote_out.push_back({bp->name, bp->desc->outputs[j].name, c.model.remote_out[*bp->remote[j]].topic,
                                    ro.sent.get(), ro.failed.get(), ro.serialize.snapshot(), ro.bytes.get(),
                                    static_cast<std::uint64_t>(ro.max_bytes.get())});
        }
        {  // health: every block, drivers included
            const auto hs = bp->read_health();
            const auto w = hs.worst();
            BlockHealth bh;
            bh.block = bp->name;
            bh.health = hs.level[w];
            bh.message = hs.level[w] == Health::ok ? std::string() : hs.message[w];
            for (std::size_t i = 0; i < kHealthSources; ++i)
                if (hs.level[i] != Health::ok)
                    bh.sources.push_back({static_cast<HealthSource>(i), hs.level[i], hs.message[i]});
            bh.restarts = bp->restarts.get();
            bh.restart_time = Duration(static_cast<std::int64_t>(bp->restart_ns.get()));
            if (bh.health > box_worst) {
                box_worst = bh.health;
                box_worst_message = "block '" + bp->name + "': " + bh.message;
            }
            s.health.push_back(std::move(bh));
        }
        if (bp->actuator) {
            ActuatorStats es;
            es.block = bp->name;
            {
                std::lock_guard<std::mutex> bl(bp->mu);
                es.latched = bp->actuator->latched;
            }
            for (std::size_t r = 0; r < kStopReasons; ++r) es.safe_stops[r] = bp->actuator->safe_stops[r].get();
            es.latched_commands = bp->actuator->latched_commands.get();
            es.watchdog_trips = bp->actuator->watchdog_trips.get();
            s.actuators.push_back(std::move(es));
        }
        if (bp->dev) {
            DeviceStats ds;
            ds.block = bp->name;
            ds.drives = bp->dev->drive;
            ds.writes = bp->dev->writes.get();
            ds.write_errors = bp->dev->write_errors.get();
            ds.reads = bp->dev->reads.get();
            ds.read_errors = bp->dev->read_errors.get();
            ds.suppressed = bp->dev->suppressed.get();
            s.devices.push_back(std::move(ds));
        }
        for (std::size_t i = 0; i < bp->in.size(); ++i) {
            const auto& in = bp->in[i];
            s.ports.push_back({bp->name, in.name, in.received.get(), in.dropped.get(), in.coalesced.get(),
                               in.discarded.get(), in.expired.get(), in.track,
                               in.records.load(std::memory_order_relaxed), in.wait.snapshot(), in.blocked.snapshot(),
                               in.sync_unmatched.get(), in.sync_out_of_order.get()});
        }
        if (bp->is_driver()) continue;
        for (const auto& g : bp->syncs)
            s.syncs.push_back({bp->name, bp->desc->handlers[g->handler].name, g->groups.get(), g->timeouts.get(),
                               g->ready_dropped.get(), g->span.snapshot()});
        for (std::size_t k = 0; k < bp->calls.size(); ++k) {
            const auto& cr = bp->calls[k];
            s.calls.push_back({bp->name, bp->desc->calls[k].name, cr.sent.get(), cr.ok.get(), cr.failed.get(),
                               cr.timeouts.get(), cr.unavailable.get(), cr.busy.get(), cr.abandoned.get(),
                               cr.late.get(), cr.orphaned.get()});
        }
        if (bp->writer) {  // a plugin's writes
            PluginWriteStats pw;
            pw.block = bp->name;
            for (const auto& hr : bp->h)
                if (hr.d->kind != HandlerKind::eos) pw.writes += hr.calls.get();
            for (std::size_t i = 0; i < bp->n_in; ++i) pw.dropped += bp->in[i].dropped.get();
            pw.bytes = bp->bytes_written.get();
            pw.write = bp->write_time.snapshot();
            {
                std::lock_guard<std::mutex> bl(bp->mu);
                pw.max_queued = bp->max_queued;
            }
            for (const auto& h : s.health)
                if (h.block == bp->name && h.health != Health::ok) pw.last_error = h.message;
            s.plugin_writes.push_back(std::move(pw));
        }
        for (std::size_t k = 0; k < bp->h.size(); ++k) {
            const auto& hr = bp->h[k];
            std::uint64_t warnings = 0;
            for (std::size_t p : hr.d->trigger_ports) warnings += bp->in[p].blocking_warnings.get();
            s.handlers.push_back({bp->name, hr.d->name, hr.calls.get(), hr.exceptions.get(), hr.coalesced.get(),
                                  hr.discarded_ticks.get(), warnings,
                                  Duration(static_cast<std::int64_t>(hr.exec_total_ns.get())),
                                  Duration(hr.exec_max_ns.get())});
        }
    }
    {
        auto rin = std::atomic_load(&c.rin);
        for (std::size_t i = 0; i < rin->size() && i < c.model.remote_in.size(); ++i) {
            const auto& r = (*rin)[i];
            s.remote_in.push_back({c.model.remote_in[i].topic, c.model.remote_in[i].latest, r.received.get(),
                                   r.lost.get(), r.not_active.get(), r.type_mismatch.get(), r.malformed.get(),
                                   r.dropped.get(), r.after_end.get()});
        }
    }
    {
        auto ri = std::atomic_load(&c.rosin);
        for (std::size_t i = 0; i < ri->size() && i < c.model.ros_in.size(); ++i) {
            const auto& r = (*ri)[i];
            const auto& ep = c.model.ros_in[i];
            s.ros_in.push_back({ep.block, ep.port, ep.topic, r.received.get(), r.zero_stamp.get(), r.not_active.get(),
                                r.malformed.get(), r.qos_incompatible.get(), r.dropped.get(), r.old_epoch.get()});
        }
        auto ro = std::atomic_load(&c.rosout);
        for (std::size_t i = 0; i < ro->size() && i < c.model.ros_out.size(); ++i) {
            const auto& r = (*ro)[i];
            const auto& ep = c.model.ros_out[i];
            s.ros_out.push_back({ep.block, ep.port, ep.topic, r.sent.get(), r.failed.get(), r.qos_incompatible.get(),
                                 r.serialize.snapshot()});
        }
    }
    for (std::size_t k = 0; k < c.model.srv_in.size() && c.model.srv_in_block[k] < c.blocks.size(); ++k) {
        const auto& b = *c.blocks[c.model.srv_in_block[k]];
        s.ros_services.push_back({b.name, c.model.srv_in[k].service, b.srv_requests.get(), b.srv_unanswered.get(), 0});
    }
    for (std::size_t k = 0; k < c.model.srv_out.size() && c.model.srv_out_block[k] < c.blocks.size(); ++k) {
        const auto& b = *c.blocks[c.model.srv_out_block[k]];
        s.ros_services.push_back(
            {b.name, c.model.srv_out[k].service, b.srv_requests.get(), 0, b.srv_unavailable.get()});
    }
    {
        std::lock_guard<std::mutex> tl(c.tap_mu);
        for (const auto& t : c.taps)
            s.taps.push_back({t->ep.block, t->ep.port, t->ep.topic, t->record, t->publish, t->stream, t->queued.get(),
                              t->written.get(), t->dropped.get(), t->failed.get(), t->stamp_invalid.get(),
                              t->bytes.get(), t->sampled.get(), t->unchanged.get()});
    }
    for (auto& bp : c.blocks) s.threads.push_back({bp->name, bp->threads, bp->pool_size.load(), bp->configure_created});
    for (auto& bp : c.blocks) {  // behavior blocks: the snapshot of the last tick asked for
        if (!bp->bt) continue;
        auto& bt = *bp->bt;
        std::shared_ptr<const BehaviorRt::Snapshot> snap;
        {
            std::lock_guard<std::mutex> sl(bt.snap_mu);
            snap = bt.snapshot;
        }
        c.ask_snapshot(*bp);  // the next tick makes a new one, or a work item if the tree is idle
        TreeStats t = snap ? snap->stats : TreeStats{};
        t.block = bp->name;
        t.tree = bt.tree ? bt.tree->path : std::string();
        t.sha256 = bt.tree ? bt.tree->sha256 : std::string();
        t.files.clear();
        if (bt.plan)
            for (const auto& f : bt.plan->files) t.files.push_back({f.path, f.sha256});
        if (snap && snap->since)
            t.root_running = Duration(std::max<std::int64_t>(c.clock->now().ns - snap->since->ns, 0));
        s.trees.push_back(std::move(t));
    }
    for (auto& bp : c.blocks) {
        if (!bp->resource) continue;
        auto& r = *bp->resource;
        std::uint64_t version;
        {
            std::lock_guard<std::mutex> rl(r.mu);
            version = r.version;
        }
        ResourceStats rs{r.name,  std::string(r.type), r.reads.get(),    r.writes.get(),
                         version, r.wait.snapshot(),   r.hold.snapshot()};
        if (r.versioned) {
            const auto t = c.tiles_of(r);
            rs.versioned = true;
            rs.tiles = t.tiles;
            rs.bytes = t.bytes;
            rs.retained_tiles = t.retained_tiles;
            rs.retained_bytes = t.retained_bytes;
        }
        s.resources.push_back(std::move(rs));
    }
    {
        const auto t = detail::tile_totals();
        s.tiles_total = t.tiles;
        s.tile_bytes_total = t.bytes;
    }
    {
        std::lock_guard<std::mutex> tl(c.thread_mu);
        s.process_threads = {c.thread_baseline >= 0 && internal::active_boxes() <= 1, c.thread_current,
                             c.thread_baseline, c.fw_threads.load() - c.fw_threads_at_baseline, c.thread_allowed};
    }
    for (const auto& gp : c.groups)
        if (!gp->implicit)
            s.groups.push_back({gp->name, Duration(gp->period_ns), gp->cycles.get(), gp->late_starts.get(),
                                gp->overruns.get(), gp->skipped.get(), gp->aborted.get(), gp->start_delay.snapshot(),
                                gp->cycle_time.snapshot(), Duration(gp->longest_gap.get())});
    s.discarded_blocked = c.discarded_blocked;
    {
        std::lock_guard<std::mutex> bl(c.box_health_mu);
        if (!c.box_error.empty()) {  // stopped by stop_box, or a lifecycle callback threw at cleanup
            s.box_health = Health::error;
            s.box_message = c.box_error;
        } else {
            s.box_health = box_worst;
            s.box_message = box_worst == Health::ok ? std::string() : box_worst_message;
        }
    }
    return s;
}

thread_local Container::Core::InvCtx* Container::Core::current = nullptr;

}  // namespace fw
