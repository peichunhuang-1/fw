// Container::Core: taps: the recording's run information, the tap thread, and resource, trace and key taps. Its methods
// in the sections "the tap recording's run information, once per configure" and "taps
//" and "resource taps", which container_core.hpp declares in this order.
#include "container_core.hpp"

namespace fw {

// ---- the tap recording's run information, once per configure ----

std::string Container::Core::yq(const std::string& v) {  // a YAML single-quoted scalar
    std::string r = "'";
    for (char ch : v) r += ch == '\'' ? std::string("''") : std::string(1, ch);
    return r + "'";
}

template <class Ports>
void Container::Core::yaml_ports(std::ostringstream& o, const char* what, const Ports& ports) {
    o << "    " << what << ":";
    if (ports.empty()) o << " []";
    o << "\n";
    for (const auto& p : ports) o << "      - {name: " << yq(p.name) << ", type: " << yq(std::string(p.type)) << "}\n";
}

// This box's blocks and its trees' leaf types: port names and types, bt_kind
std::string Container::Core::manifest_fragment() {
    std::ostringstream o;
    o << "box: " << yq(box_name) << "\nblocks:\n";
    std::map<std::string, const BlockDescriptor*> leaves;
    for (const auto& bp : blocks) {
        const auto& d = *bp->desc;
        o << "  - name: " << yq(bp->name) << "\n    type: " << yq(d.name) << "\n";
        yaml_ports(o, "inputs", d.inputs);
        yaml_ports(o, "outputs", d.outputs);
        if (bp->bt)
            for (const auto& n : bp->bt->plan->nodes)
                if (n.desc) leaves.emplace(n.desc->name, n.desc);
    }
    o << "leaves:";
    if (leaves.empty()) o << " []";
    o << "\n";
    for (const auto& [name, d] : leaves) {
        static const char* kinds[] = {"none", "action", "stateful", "condition"};
        o << "  - type: " << yq(name) << "\n    bt_kind: " << kinds[static_cast<int>(d->bt_kind)] << "\n";
        yaml_ports(o, "inputs", d->inputs);
        yaml_ports(o, "outputs", d->outputs);
    }
    return o.str();
}

void Container::Core::tree_files(const TreeSpec& t, std::vector<const TreeSpec*>& out) {
    if (std::find(out.begin(), out.end(), &t) != out.end()) return;
    out.push_back(&t);
    std::vector<const TreeNode*> stack{&t.root};
    while (!stack.empty()) {
        const TreeNode* n = stack.back();
        stack.pop_back();
        if (n->subtree) tree_files(*n->subtree, out);
        for (const auto& ch : n->children) stack.push_back(&ch);
    }
}

std::shared_ptr<const TapRecording> Container::Core::make_recording(const std::string& session) {
    namespace fs = std::filesystem;
    auto r = std::make_shared<TapRecording>();
    r->session = session;
    const std::string& rw_root = g.runtime_root.empty() ? g.root : g.runtime_root;
    r->path = (fs::path(internal::session_dir(rw_root, session)) / internal::next_recording_name(box_name)).string();
    char run[17];
    std::snprintf(run, sizeof run, "%016llx", static_cast<unsigned long long>(process_run_id()));
    bool dirty = false;
    const std::string commit = internal::git_commit(g.root, &dirty);
    auto& m = r->run;
    m["run_id"] = run;
    m["session"] = session;
    m["box"] = box_name;
#ifdef FW_VERSION
    m["fw_version"] = FW_VERSION;
#endif
    m["abi"] = std::to_string(kAbiVersion) + "/" + FW_ABI_ARCH;
    m["sim_time"] = g.use_sim_time ? "true" : "false";
    m["git_commit"] = commit;
    m["git_dirty"] = commit.empty() ? "" : dirty ? "true" : "false";
    m["graph_sha256"] = g.file_sha256;
    if (!g.file.empty())
        r->attachments.push_back({"graph/" + fs::path(g.file).filename().string(), "application/yaml", g.file_text});
    std::vector<const TreeSpec*> trees;
    for (const auto& bp : blocks)
        if (bp->bt && bp->bt->tree) tree_files(*bp->bt->tree, trees);
    std::set<std::string> shas;
    std::string tree_sha;
    for (const TreeSpec* t : trees) {
        if (!shas.insert(t->sha256).second) continue;  // one copy per content
        tree_sha += (tree_sha.empty() ? "" : ",") + t->sha256;
        r->attachments.push_back({"trees/" + t->path, "application/yaml", t->text});
    }
    m["tree_sha256"] = tree_sha;
    std::string manifest = manifest_fragment();
    m["manifest_sha256"] = internal::sha256_hex(manifest);
    r->attachments.push_back({"manifest/" + box_name + ".yaml", "application/yaml", std::move(manifest)});
    return r;
}

// ---- taps ----

// On the sending thread: a flag check and a pointer into the queue; a full queue drops (never back-pressure)
void Container::Core::tap(TapRt& t, const AnyMsg& msg) {
    const bool rec = t.record.load(std::memory_order_relaxed), pub = t.publish.load(std::memory_order_relaxed),
               str = t.stream.load(std::memory_order_relaxed);
    if (!rec && !pub && !str) return;
    tq_pending.fetch_add(1);  // before the item is visible: idle never misses it
    if (tq.push({&t, msg, rec, pub, str})) {
        t.queued.add();
        tq_wake.notify();  // without tq_mu, never waits
        return;
    }
    finish_tap_item();
    t.dropped.add();
    if (t.bt) {  // the next tick sends a checkpoint, so a replay is whole again
        if (t.bt_info) t.bt->resend_info = true;
        t.bt->resync = true;
    }
    if (!t.drop_logged.exchange(true))
        emit(Severity::warning, "tap '" + t.ep.block + "." + t.ep.port + "': the tap queue (tap_queue " +
                                    std::to_string(box.tap_queue) +
                                    ") is full, tapped messages are dropped "
                                    "(further drops are counted, not logged)");
}

// An item is done (written, dropped or refused by a full queue)
void Container::Core::finish_tap_item() {
    if (tq_pending.fetch_sub(1) == 1) {  // without tq_mu, as finished_one
        tq_idle.notify_all();
        changed();  // settled (wait_for_change)
    }
}

void Container::Core::tap_loop() {
    TapItem it;
    std::uint64_t pos = 0;
    std::uint64_t discarded = 0;
    SteadyTime next_tick = Steady::now();
    bool ticking = false;  // from a tapped message on, while tap_tick says it holds something
    bool tick_logged = false;
    for (;;) {
        if (ticking) {  // between messages, also while none come (the wait below ends at next_tick)
            const SteadyTime now = Steady::now();
            if (now >= next_tick) {
                next_tick = now + std::chrono::milliseconds(100);
                try {
                    ticking = tap_tick();
                } catch (const std::exception& e) {
                    if (!std::exchange(tick_logged, true))
                        emit(Severity::error, std::string("the recording could not be brought to its file: ") +
                                                  e.what() + " (further failures are not logged)");
                }
            }
        }
        if (tq.pop(it, pos)) {
            const bool drop = pos < tq_discard.load(std::memory_order_acquire);  // deactivate gave up on it
            if (drop) {
                it.tap->dropped.add();
                ++discarded;
            }
            // Warned at the end of a run of dropped items, before they count as done (so idle sees the warning)
            if (discarded && (!drop || !tq.ready())) {
                emit(Severity::warning, "deactivate: " + std::to_string(discarded) +
                                            " tapped message(s) were not "
                                            "recorded within stop_timeout and were dropped");
                discarded = 0;
            }
            if (!drop) write_tap(it);
            if (tap_tick && !ticking) {
                ticking = true;
                next_tick = Steady::now() + std::chrono::milliseconds(100);
            }
            it = {};  // release the message before reporting idle
            finish_tap_item();
            continue;
        }
        {
            std::lock_guard<std::mutex> lk(tq_mu);
            if (tq_stop && tq_pending.load(std::memory_order_acquire) == 0) return;  // stopping and drained
        }
        // Asleep until an item, the stop or the next tick: no polling (a sender's wake is never lost, wake.hpp)
        std::optional<SteadyTime> until;
        if (ticking) until = next_tick;
        tq_wake.wait(
            [this] {
                if (tq.ready()) return true;
                std::lock_guard<std::mutex> lk(tq_mu);
                return tq_stop;
            },
            until);
    }
}

// A serialized tapped message to its destinations: the recorder / publisher (tap_sink), and the stream
void Container::Core::sink(const TapRt& t, const TapItem& it, const AnyMsg& msg,
                           const std::vector<std::uint8_t>& bytes) {
    // ep is fixed once the tap exists: its strings are copied once, not for every message
    if (!t.sink_ep_set) {
        t.sink_ep = t.ep;
        t.sink_ep_set = true;
    }
    TapEndpoint& ep = t.sink_ep;
    ep.record = it.record && recording_on.load(std::memory_order_relaxed);  // no session: publish only
    ep.publish = it.publish;
    ep.stream = it.stream;
    if (tap_sink && (ep.record || ep.publish)) tap_sink(t.index, ep, msg, bytes.data(), bytes.size());
    if (!it.stream) return;
    std::lock_guard<std::mutex> lk(stream_mu);  // held while it runs: set_stream_sink waits for it
    if (stream_sink)
        stream_sink({t.index, &ep, t.skind, &t.sname, t.bt != nullptr, clock->now().ns, bytes.data(), bytes.size()});
}

void Container::Core::write_tap(const TapItem& it) {
    TapRt& t = *it.tap;
    if (t.res) return write_resource_tap(it);
    if (it.msg.stamp.ns < 0) t.stamp_invalid.add();
    try {
        TapBytes scratch(tap_bytes);  // the tap thread's buffer, used again for the next message
        std::vector<std::uint8_t>& bytes = scratch.bytes;
        t.codec->to_cdr(
            it.msg.data.get(), nullptr,
            [](void* c, const std::uint8_t* d, std::size_t n) {
                static_cast<std::vector<std::uint8_t>*>(c)->assign(d, d + n);
            },
            &bytes);
        sink(t, it, it.msg, bytes);
        t.written.add();
        t.bytes.add(bytes.size());
    } catch (const std::exception& e) {
        t.failed.add();
        if (!t.fail_logged.exchange(true))
            emit(Severity::error, "tap '" + t.ep.block + "." + t.ep.port + "' failed: " + e.what() +
                                      " (further failures are counted, not logged)");
    }
}

// ---- resource taps ----

// A sample, on the tap thread: versioned pins the published version; writer_pref takes a read lock through the
// FIFO wait list (a COW type is copied in O(1) and the lock goes at once; any other type stays locked while it is
// converted and serialized). Skipped when the resource did not change since the last sample.
void Container::Core::write_resource_tap(const TapItem& it) {
    TapRt& t = *it.tap;
    ResourceRt& r = *t.res;
    std::shared_ptr<void> obj;
    Time stamp;
    std::uint64_t change = 0;
    {
        std::lock_guard<std::mutex> lk(r.mu);
        if (!t.resample.exchange(false) && r.changes == t.last_change) {
            t.unchanged.add();
            return;
        }
        if (r.versioned) {
            obj = r.value;
            change = r.changes;
            stamp = r.change_stamp;
            r.reads.add();
        }
    }
    bool held = false;
    SteadyTime locked_at{};
    if (!obj) {
        locked_at = resource_read(r);
        {
            std::lock_guard<std::mutex> lk(r.mu);
            change = r.changes;
            stamp = r.change_stamp;
        }
        if (r.cow) {
            obj = r.cow->copy(r.value.get());
            resource_unread(r, locked_at);
        } else {
            obj = r.value;
            held = true;
        }
    }
    if (stamp.ns < 0) t.stamp_invalid.add();
    try {
        TapBytes scratch(tap_bytes);  // the tap thread's buffer, used again for the next message
        std::vector<std::uint8_t>& bytes = scratch.bytes;
        t.codec->to_cdr(
            obj.get(), nullptr,
            [](void* c, const std::uint8_t* d, std::size_t n) {
                static_cast<std::vector<std::uint8_t>*>(c)->assign(d, d + n);
            },
            &bytes);
        if (held) {  // the value is the resource itself: it goes back before the sink, which gets only the stamp
            resource_unread(r, locked_at);
            held = false;
            obj.reset();
        }
        t.last_change = change;
        t.sampled.add();
        sink(t, it, AnyMsg{r.type, stamp, nullptr, obj}, bytes);
        t.written.add();
        t.bytes.add(bytes.size());
    } catch (const std::exception& e) {
        if (held) resource_unread(r, locked_at);
        t.failed.add();
        if (!t.fail_logged.exchange(true))
            emit(Severity::error, "tap on resource '" + r.name + "' failed: " + e.what() +
                                      " (further failures are counted, not logged)");
    }
}

// A read lock for a resource tap, in the FIFO wait list like any reader (its entry has no block: it polls). Held, it
// counts as unfinished work, as a block holding it would.
SteadyTime Container::Core::resource_read(ResourceRt& r) {
    const SteadyTime since = Steady::now();
    bool queued = false;
    for (;;) {
        {
            std::lock_guard<std::mutex> lk(r.mu);
            bool writer_ahead = false;
            for (const auto& q : r.queue) {
                if (queued && !q.b) break;  // its own place
                writer_ahead = writer_ahead || q.write;
            }
            if (!r.writer && !writer_ahead) {
                ++r.readers;
                r.reads.add();
                outstanding.fetch_add(1);  // a block may wait for it: the box is not quiescent meanwhile
                if (queued) {
                    r.queue.erase(std::find_if(r.queue.begin(), r.queue.end(), [](const auto& q) { return !q.b; }));
                    r.wait.record(ns(Steady::now() - since));
                }
                return Steady::now();
            }
            if (!queued) {
                r.queue.push_back({nullptr, false});
                queued = true;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

void Container::Core::resource_unread(ResourceRt& r, SteadyTime locked_at) {
    {
        std::lock_guard<std::mutex> lk(r.mu);
        --r.readers;
        if (!r.queue.empty()) wake_later(&r);
    }
    r.hold.record(ns(Steady::now() - locked_at));
    drain_wakes();  // who waited goes on (counted) before this read stops counting
    finished_one();
}

// A resource tap's schedule starts when the sources start or the tap is set, not when the timer thread first
// looks: that may be after a simulated clock's last move. Before the first /clock (0) the timer starts it. tap_mu held
void Container::Core::start_resource_tap(TapRt& t) {
    const std::int64_t now_ros = clock->now().ns;
    const std::int64_t p = t.period_ns.load();
    t.next_ns = now_ros > 0 && p > 0 ? now_ros + p : 0;
}

// Due resource samples (timer thread): on the ROS clock while the sources run, missed ones skipped, started
// again when the clock went back. Returns when to look again on a real-time clock.
std::optional<SteadyTime> Container::Core::process_resource_taps(SteadyTime now) {
    std::lock_guard<std::mutex> lk(tap_mu);
    const std::int64_t now_ros = clock->now().ns;
    std::optional<std::int64_t> next;
    for (auto& tp : taps) {
        TapRt& t = *tp;
        if (!t.res) continue;
        const std::int64_t p = t.period_ns.load();
        if (!sources_on || now_ros <= 0 || p <= 0 || !t.on()) {
            t.next_ns = 0;
            continue;
        }
        std::int64_t n = t.next_ns.load();
        if (n == 0 || now_ros < n - p) {  // the first time, or the clock went back
            n = now_ros + p;
        } else if (now_ros >= n) {
            tap(t, AnyMsg{});
            n += p;
            if (n <= now_ros) n = now_ros + p;  // missed samples are skipped
        }
        t.next_ns = n;
        if (!next || n < *next) next = n;
    }
    if (!next || clock->simulated()) return std::nullopt;
    return now + std::chrono::nanoseconds(std::max<std::int64_t>(*next - now_ros, 0));
}

std::optional<SteadyTime> Container::Core::earliest(std::optional<SteadyTime> a, std::optional<SteadyTime> b) {
    if (!a) return b;
    if (!b) return a;
    return std::min(*a, *b);
}

// Finds or creates the tap of a resource of this box; tap_mu held
TapRt& Container::Core::resource_tap_of(BlockRt& node) {
    ResourceRt& r = *node.resource;
    if (TapRt* t = r.tap.load()) return *t;
    auto t = std::make_unique<TapRt>();
    t->index = taps.size();
    const auto& p = *r.port;
    t->ep.block = r.name;
    t->ep.topic = "/fw/tap/" + box_name + "/" + r.name;
    t->ep.type = r.type;
    t->ep.view = p.wire.empty();
    t->ep.schema = t->ep.view ? p.view : p.wire;
    t->ep.resource = true;
    t->codec = t->ep.view ? p.view_codec : p.codec;
    t->res = &r;
    t->skind = Container::StreamKind::resource;
    t->sname = r.name;
    r.tap.store(t.get(), std::memory_order_release);
    taps.push_back(std::move(t));
    return *taps.back();
}

// Waits until the tap queue is empty and nothing is in progress
bool Container::Core::wait_taps_until(SteadyTime deadline) {
    return wait_counter_zero(tq_pending, tq_idle_mu, tq_idle, deadline);
}

void Container::Core::start_taps() {
    tq.reset(std::max<std::size_t>(box.tap_queue, 1));  // no sender before configure finishes
    tq_discard = 0;
    {
        std::lock_guard<std::mutex> lk(tq_mu);
        tq_stop = false;
    }
    auto self = shared_from_this();
    tap_thread = std::thread([self] {
        internal::set_thread_name("fw:tap");
        self->tap_loop();
    });
}

void Container::Core::stop_taps() {
    {
        std::lock_guard<std::mutex> lk(tq_mu);
        tq_stop = true;
    }
    tq_wake.post();
    if (tap_thread.joinable()) tap_thread.join();
}

// Finds or creates the tap of a local output; tap_mu held
TapRt& Container::Core::tap_of(BlockRt& b, std::size_t j) {
    if (TapRt* t = b.out[j].tap.load()) return *t;
    auto t = std::make_unique<TapRt>();
    t->index = taps.size();
    const auto& p = b.desc->outputs[j];
    t->ep.block = b.name;
    t->ep.port = p.name;
    t->ep.topic = "/fw/tap/" + box_name + "/" + b.name + "/" + p.name;
    t->ep.type = p.type;
    t->ep.view = p.wire.empty();
    t->ep.schema = t->ep.view ? p.view : p.wire;
    t->codec = t->ep.view ? p.view_codec : p.codec;
    t->sname = b.name + "." + p.name;
    b.out[j].tap.store(t.get(), std::memory_order_release);
    taps.push_back(std::move(t));
    return *taps.back();
}

// A behavior block's trace taps: BtTrace per tick, BtTreeInfo, BtCheckpoint; all three are
// on together; tap_mu held
void Container::Core::set_trace_taps(BlockRt& b, bool record, bool publish) {
    for (TapRt* t : trace_taps_of(b)) {
        t->record = record;
        t->publish = publish;
    }
}

// A behavior block's three trace taps, made the first time; tap_mu held
std::array<TapRt*, 3> Container::Core::trace_taps_of(BlockRt& b) {
    TapRt* tr = b.bt->trace.load();
    if (!tr) {
        auto make = [&](const char* port, TypeId type, TypeId wire, const WireCodec* codec) {
            auto t = std::make_unique<TapRt>();
            t->index = taps.size();
            t->bt = b.bt.get();
            t->ep.block = b.name;
            t->ep.port = port;
            t->ep.topic = "/fw/tap/" + box_name + "/" + b.name + "/" + port;
            t->ep.type = type;
            t->ep.schema = wire;
            t->codec = codec;
            t->skind = Container::StreamKind::trace;
            t->sname = b.name;
            taps.push_back(std::move(t));
            return taps.back().get();
        };
        TapRt* info = make("_tree_info", type_id<BtTreeInfo>(), type_info<BtTreeInfo>().wire,
                           detail::bt_tree_info_codec());
        info->bt_info = true;
        TapRt* cp = make("_checkpoint", type_id<BtCheckpoint>(), type_info<BtCheckpoint>().wire,
                         detail::bt_checkpoint_codec());
        tr = make("_trace", type_id<BtTrace>(), type_info<BtTrace>().wire, detail::bt_trace_codec());
        b.bt->info.store(info, std::memory_order_release);
        b.bt->checkpoint.store(cp, std::memory_order_release);
        b.bt->trace.store(tr, std::memory_order_release);
    }
    return {b.bt->info.load(), b.bt->checkpoint.load(), tr};
}

// "block/key" (SubTree keys "block/approach/key") -> its slot in b, if b is that block
std::optional<std::size_t> Container::Core::key_slot(const BlockRt& b, const std::string& ref) {
    if (!b.bt || ref.size() <= b.name.size() + 1 || ref.compare(0, b.name.size(), b.name) != 0 ||
        ref[b.name.size()] != '/')
        return std::nullopt;
    const std::string key = ref.substr(b.name.size() + 1);
    const auto& slots = b.bt->plan->slots;
    for (std::size_t k = 0; k < slots.size(); ++k)
        if (slots[k].name == key) return k;
    for (std::size_t k = 0; k < slots.size(); ++k)  // a SubTree's interface key remapped to the parent's
        if (std::find(slots[k].aliases.begin(), slots[k].aliases.end(), key) != slots[k].aliases.end()) return k;
    return std::nullopt;
}

// A key tap; null when the key's type cannot be written out. tap_mu held
TapRt* Container::Core::key_tap_of(BlockRt& b, std::size_t slot) {
    if (TapRt* t = b.bt->key_taps[slot].load()) return t;
    const auto& sp = b.bt->slot_port[slot];
    if (!sp.codec && !sp.view_codec) return nullptr;
    auto t = std::make_unique<TapRt>();
    t->index = taps.size();
    t->ep.block = b.name;
    t->ep.port = "_key/" + b.bt->plan->slots[slot].name;
    t->ep.topic = "/fw/tap/" + box_name + "/" + b.name + "/" + t->ep.port;
    t->ep.type = b.bt->plan->slots[slot].type;
    t->ep.view = !sp.codec;
    t->ep.schema = sp.codec ? sp.wire : sp.view;
    t->codec = sp.codec ? sp.codec : sp.view_codec;
    t->skind = Container::StreamKind::key;
    t->sname = b.name + "/" + b.bt->plan->slots[slot].name;
    b.bt->key_taps[slot].store(t.get(), std::memory_order_release);
    taps.push_back(std::move(t));
    return taps.back().get();
}

}  // namespace fw
