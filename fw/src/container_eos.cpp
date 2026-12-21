// Container::Core: EOS: when a block, a source and the box have ended. Its methods in the section "EOS (§4.3)", which
// container_core.hpp declares in this order.
#include "container_core.hpp"

namespace fw {

// ---- EOS (§4.3) ----

bool Container::Core::is_unit(const HandlerDesc& h) {  // handlers that wait for an upstream or a caller
    return h.kind == HandlerKind::data || h.kind == HandlerKind::reply || h.kind == HandlerKind::serve;
}

// Nothing more comes from a block that is a source of the box's trigger data
bool Container::Core::trigger_sources_ended() {
    if (trigger_sources.empty() && trigger_remotes.empty()) return false;  // no source at all: never (§4.3)
    for (auto* b : trigger_sources)
        if (!b->ended) return false;
    for (auto r : trigger_remotes)
        if (!remote_ended[r]) return false;
    return true;
}

// eos_mu held
void Container::Core::end_output(BlockRt& b, std::size_t j, EosNotes& n) {
    if (b.out_ended[j]) return;
    b.out_ended[j] = 1;
    for (const auto& t : b.targets[j]) {
        BlockRt& tb = *blocks[t.block];
        if (t.port < tb.in_ended.size()) tb.in_ended[t.port] = 1;
        tb.eos_touched = true;  // latest ones too: blocked items may now be given up
        if (t.port < tb.in.size()) mark_upstream_ended(tb.in[t.port]);
    }
    if (b.remote[j]) {
        n.remote_outs.push_back(*b.remote[j]);
        remote_ends_pending.fetch_add(1);  // before eos_complete can be set: eos_done waits for its dispatch
    }
}

// input_timeout (§5) stops on a port EOS reached; a port already late is cleared on the timer
void Container::Core::mark_upstream_ended(InputRt& in) {
    if (in.upstream_ended.exchange(true) || !in.timeout_ns) return;
    kick_timer();
}

// eos_mu held
void Container::Core::end_block(BlockRt& b, EosNotes& n) {
    if (b.ended) return;
    b.ended = true;
    for (auto& in : b.in)
        if (in.timeout_ns) kick_timer();  // its input_timeout stops with it (§5)
    for (std::size_t j = 0; j < b.out_ended.size(); ++j) end_output(b, j, n);
    std::fill(b.call_done.begin(), b.call_done.end(), 1);
    bool all = true;
    for (auto& bp : blocks)
        if (!bp->ended && !never_ends_quietly(*bp)) all = false;
    if (all && !eos_complete.exchange(true)) n.done = true;
}

// A source that never ends but feeds only latest inputs (or nothing) does not keep the box from ending
bool Container::Core::never_ends_quietly(const BlockRt& b) const {
    if (b.desc->kind != BlockKind::ros_input && b.desc->kind != BlockKind::driver && !b.desc->device_reads() &&
        !b.desc->source_plugin())
        return false;
    return std::find(trigger_sources.begin(), trigger_sources.end(), &b) == trigger_sources.end();
}

void Container::Core::eos_dispatch(EosNotes& n) {
    for (auto r : n.remote_outs) {
        if (remote_output_ended) remote_output_ended(r);
        remote_ends_pending.fetch_sub(1);
    }
    for (auto& [b, why] : n.errors) set_health(*b, HealthSource::lifecycle, Health::error, why);
    for (auto& [b, count] : n.discarded)
        emit(Severity::warning, "EOS: block '" + b->name + "' discarded " + std::to_string(count) +
                                    " blocked item(s): sync items that never paired, or latest inputs that will never arrive");
    for (auto& [b, count] : n.unrun)
        emit(Severity::warning, "EOS: block '" + b->name + "' has no instance (its restart failed): " + std::to_string(count) +
                                    " queued item(s) discarded");
    for (auto& r : n.abandon)
        finish_call(r, CallStatus::abandoned, {}, "the request was still blocked when the provider ended (EOS)");
    for (auto& w : n.posts) post(std::move(w));
    for (auto* b : n.kicks)
        if (auto w = claim(*b)) post(std::move(*w));
    if (n.done) {
        emit(Severity::info, "box '" + box_name + "': every block has ended (EOS)");
        if (eos_done_cb) eos_done_cb();
    }
    if (eos_quiescence && outstanding.load() == 0) post_eos_quiescent();
}

// Whether a handler that is not ready never will be: a latest value it needs can no longer come (the cases are
// listed below). b.mu held.
bool Container::Core::latest_never_comes(const BlockRt& b, std::size_t h, bool global) const {
    auto port_dead = [&](std::size_t input) {
        if (input >= b.in_upstream.size()) return false;
        if (!b.in_connected[input]) return true;
        const auto& up = b.in_upstream[input];
        // Cross-box: its sender reported the output ended and its last message is in (remote_input_ended)
        if (!up) return global || (input < b.in.size() && b.in[input].upstream_ended.load());
        const BlockRt& ub = *blocks[up->block];
        if (ub.out_ended[up->port]) return true;
        return global && ub.desc->kind == BlockKind::ros_input;
    };
    for (const auto& u : b.h[h].d->uses)
        if (!u.optional && !b.in[u.input].latest && !port_dead(u.input)) return false;
    return true;
}

// Whether every blocked item of the block waits for latest values that can no longer come: the port has no
// upstream, its in-box upstream output ended, or that upstream is a ROS input (it never ends: a value that did
// not come by now is not waited for once the box is otherwise done). A cross-box latest is given up once its
// sender reported the output ended (and its last message arrived, or eos_timeout passed); a sender that never
// says so (it is gone, or runs an older version) is given up by `global` (every trigger source ended, the box
// quiescent). A block still running upstream, a driver feeding only latest inputs included, may still send.
// b.mu held.
bool Container::Core::blocked_resolvable(const BlockRt& b, bool global) const {
    auto handler_dead = [&](std::size_t h) { return latest_never_comes(b, h, global); };
    if (b.sync) {
        for (const auto& g : b.sync->ready)
            if (!g.it.runnable_since && !handler_dead(b.sync->handler)) return false;
        for (const auto& g : b.sync->timed)
            if (!g.it.runnable_since && !handler_dead(*b.sync->timeout_handler)) return false;
    }
    for (std::size_t i = 0; i < b.in.size(); ++i) {
        const auto& in = b.in[i];
        if (in.trigger == Trigger::sync) continue;  // what is left there can never align: nothing to wait for
        for (const auto& it : in.items) {
            if (it.runnable_since) continue;
            int h = in.handler;
            if (in.kind == InputRt::Kind::reply)
                for (std::size_t k = 0; k < b.h.size(); ++k)
                    if (b.h[k].d->kind == HandlerKind::reply && b.h[k].d->call_port == i - b.n_in) h = static_cast<int>(k);
            if (in.kind == InputRt::Kind::request)
                for (std::size_t k = 0; k < b.h.size(); ++k)
                    if (b.h[k].d->kind == HandlerKind::serve && b.h[k].d->serve_port == i - b.n_in - b.calls.size())
                        h = static_cast<int>(k);
            if (h >= 0 && !handler_dead(static_cast<std::size_t>(h))) return false;
        }
    }
    return true;
}

// The block's blocked requests, taken out to be answered abandoned (deactivate's drain step b, EOS); b.mu held
void Container::Core::take_blocked_requests(BlockRt& b, std::vector<std::shared_ptr<detail::CallRecord>>& abandon) {
    for (auto& in : b.in) {
        if (in.kind != InputRt::Kind::request) continue;
        purge_expired(in);
        in.discarded.add(in.items.size());
        for (const auto& it : in.items)
            abandon.push_back(static_cast<const detail::RequestAny*>(it.msg.data.get())->record);
        in.items.clear();
    }
}

// The block's other blocked data, discarded (deactivate's drain step c, EOS); b.mu held. Returns the count.
std::uint64_t Container::Core::discard_blocked(BlockRt& b) {
    std::uint64_t n = 0;
    for (auto& in : b.in) {
        n += in.items.size();
        in.discarded.add(in.items.size());
        in.items.clear();
    }
    if (b.sync) {
        const auto groups = b.sync->ready.size() + b.sync->timed.size();
        n += groups;
        b.in[b.sync->ports[0]].discarded.add(groups);
        b.sync->ready.clear();
        b.sync->timed.clear();
    }
    for (auto& hr : b.h) {
        if (hr.tick_pending) {
            ++n;
            hr.discarded_ticks.add();
        }
        hr.tick_pending = false;
        hr.tick_runnable.reset();
    }
    return n;
}

// eos_mu held, b.mu not held: ON_EOS, or the end at once
void Container::Core::begin_finish(BlockRt& b, EosNotes& n) {
    std::size_t he = b.h.size();
    for (std::size_t k = 0; k < b.h.size(); ++k)
        if (b.h[k].d->kind == HandlerKind::eos) he = k;
    std::optional<Work> w;
    std::string why;
    {
        std::lock_guard<std::mutex> lk(b.mu);
        b.finishing = true;
        std::optional<StopReason> stop;  // an actuator: SAFE_STOP instead of ON_EOS, unless it stopped (§4.7)
        if (b.actuator && (!b.actuator->stopped || b.actuator->pending)) {
            stop = b.actuator->pending ? *b.actuator->pending : StopReason::eos;
            b.actuator->stopped = true;
            b.actuator->pending.reset();
            he = b.actuator->safe_stop;
        }
        if (he < b.h.size()) {  // a behavior block has none: it halted before (eval_block)
            if (!b.has_handlers()) {
                why = std::string(b.actuator ? "SAFE_STOP" : "ON_EOS") + " not called: the block has no instance (its restart failed)";
            } else if (!ready(b, he)) {
                for (const auto& u : b.h[he].d->uses)
                    if (!u.optional && !b.in[u.input].latest)
                        why = "ON_EOS not called: latest input '" + b.in[u.input].name + "' has no value";
            } else {
                Work x;
                x.b = &b;
                x.h = he;
                x.eos_finish = true;
                x.stop = stop;
                // §4.3: the current ROS time; in a lossless replay the last replayed data's
                x.stamp = replay_lossless ? Time{replay_last_ns.load()} : clock->now();
                if (stop) x.stamp = stop_stamp(b, x.stamp);  // SAFE_STOP: not before its last command
                x.latest.resize(b.in.size());
                for (const auto& u : b.h[he].d->uses)
                    if (b.in[u.input].latest) x.latest[u.input] = b.in[u.input].latest;
                ++b.running;
                b.running_h = -1;
                b.run_start = Steady::now();
                w = std::move(x);
            }
        }
    }
    if (w) {
        outstanding.fetch_add(1);
        n.posts.push_back(std::move(*w));
        return;
    }
    if (!why.empty()) n.errors.push_back({&b, why});
    end_block(b, n);
}

// After ON_EOS returned (run(), outputs sent): the block ends
void Container::Core::eos_block_done(BlockRt& b, bool ok, const std::string& error) {
    EosNotes n;
    if (!ok) n.errors.push_back({&b, std::string(b.actuator ? "SAFE_STOP (eos)" : "ON_EOS") + " threw: " + error});
    {
        std::lock_guard<std::mutex> lk(eos_mu);
        end_block(b, n);
    }
    eos_dispatch(n);
    eos_eval();
}

// eos_mu and b.mu held: a behavior block whose tree is RUNNING once its draining is done halts it (§4.13 "After
// EOS"), holding the block as a tick does. It does not wait for what the tree reads (its halted handlers may see
// old values): only the block's end does.
void Container::Core::begin_tree_halt(BlockRt& b, EosNotes& n) {
    Work x;
    x.b = &b;
    x.h = b.bt->fw_h;
    x.tree_eos_halt = true;
    ++b.running;
    b.running_h = -1;
    b.run_start = Steady::now();
    outstanding.fetch_add(1);
    n.posts.push_back(std::move(x));
}

// After that halt (run(), what it sent delivered): the outputs it could send end; the block ends once what it
// reads has (eval_block). A halt that failed was reported by tree_run; the tree still moves on.
void Container::Core::tree_halt_done(BlockRt& b) {
    EosNotes n;
    {
        std::lock_guard<std::mutex> lk(eos_mu);
        b.bt->eos = BehaviorRt::Eos::closed;
        for (std::size_t j = 0; j < b.out_ended.size(); ++j) end_output(b, j, n);
    }
    eos_dispatch(n);
    eos_eval();
}

// eos_mu held. One block: handlers that can no longer run, ended outputs, and its end. True when it changed.
bool Container::Core::eval_block(BlockRt& b, bool global, EosNotes& n) {
    const auto kind = b.desc->kind;
    if (kind == BlockKind::resource) {  // with its last writer (§4.4)
        if (b.ended) return false;
        for (const BlockRt* wr : b.resource->writers)
            if (!wr->ended) return false;
        end_block(b, n);
        if (TapRt* t = b.resource->tap.load()) tap(*t, AnyMsg{});  // its final state (§4.10), unless unchanged
        return true;
    }
    if (b.ended || kind == BlockKind::driver || b.desc->device_reads() || kind == BlockKind::ros_input ||
        kind == BlockKind::ros_service_in || b.desc->source_plugin())
        return false;  // sources: a driver or a device that reads ends with ctx.eos(), the others never
    auto callers_done = [&](std::size_t serve) {
        for (const auto& [cb, k] : callers[b.index][serve])
            if (!blocks[cb]->call_done[k]) return false;
        return true;
    };
    if (kind == BlockKind::ros_output) {
        for (std::size_t i = 0; i < b.in_ended.size(); ++i)
            if (!b.in_ended[i]) return false;
        end_block(b, n);
        return true;
    }
    if (kind == BlockKind::ros_service_out) {
        std::size_t held = 0;
        {
            std::lock_guard<std::mutex> lk(b.mu);
            held = b.held.empty() ? 0 : b.held[0];
        }
        if (held || !callers_done(0)) return false;
        end_block(b, n);
        return true;
    }
    bool changed = false;
    std::unique_lock<std::mutex> lk(b.mu);
    if (b.finishing) return false;
    if (b.sync && sync_after_eos(b)) n.kicks.push_back(&b);
    for (auto& in : b.in) purge_expired(in);  // a request whose call ended is not waited for
    // No instance and none to come (the restart failed for good, §5): what is queued can never run. inst is
    // read only once the restart is over.
    const bool no_instance = b.restart == BlockRt::Restart::none && b.restart_off && !b.has_handlers();
    if (no_instance) take_blocked_requests(b, n.abandon);  // its callers are told now, not at their timeout
    // Whether handler h still has work in what is queued: something it can run now, or something blocked whose
    // latest value may still come. Its outputs stay open for that: what it emits then is before their end (§4.3)
    bool waits_for_latest = false;
    auto pending = [&](bool any, bool runnable, std::size_t h) {
        if (!any || no_instance) return false;
        // ready: replies and requests that were blocked are not marked runnable when their latest value comes
        if (runnable || ready(b, h)) return true;
        if (latest_never_comes(b, h, global)) return false;  // discarded at the block's end
        waits_for_latest = true;
        return true;
    };
    auto pending_in = [&](std::size_t i, std::size_t h) {
        bool runnable = false;
        for (const auto& it : b.in[i].items) runnable = runnable || it.runnable_since.has_value();
        return pending(!b.in[i].items.empty(), runnable, h);
    };
    auto reply_handler = [&](std::size_t k) {
        for (std::size_t h = 0; h < b.h.size(); ++h)
            if (b.h[h].d->kind == HandlerKind::reply && b.h[h].d->call_port == k) return h;
        return b.h.size();
    };
    for (std::size_t h = 0; h < b.h.size(); ++h) {
        const auto& hd = *b.h[h].d;
        if (b.h_done[h] || !is_unit(hd)) continue;
        bool done = b.h_running[h] == 0;
        if (hd.kind == HandlerKind::data) {
            for (auto p : hd.trigger_ports) {
                if (!b.in_ended[p]) done = false;
                // what is left on a sync port can never align; its groups are below
                else if (b.in[p].trigger != Trigger::sync && pending_in(p, h)) done = false;
            }
            if (b.sync && (h == b.sync->handler || b.sync->timeout_handler == h)) {
                const auto& q = h == b.sync->handler ? b.sync->ready : b.sync->timed;
                bool runnable = false;
                for (const auto& g : q) runnable = runnable || g.it.runnable_since.has_value();
                if (pending(!q.empty(), runnable, h)) done = false;
            }
        } else if (hd.kind == HandlerKind::reply) {
            if (!b.call_done[*hd.call_port]) done = false;  // done with its port (below)
        } else {
            const auto m = *hd.serve_port;
            if (!callers_done(m) || b.held[m] > 0 || pending_in(b.n_in + b.calls.size() + m, h)) done = false;
        }
        if (done) {
            b.h_done[h] = 1;
            changed = true;
        }
    }
    // A call port is done when no handler can call it any more: the handlers using it are done (its own reply
    // handler aside), no call is in flight, no reply is waiting and its reply handler is not running. The reply
    // handler is then done with it (retrying from there ended with the last reply).
    for (std::size_t k = 0; k < b.call_done.size(); ++k) {
        if (b.call_done[k]) continue;
        const std::size_t rh = reply_handler(k);
        bool done = b.calls[k].inflight == 0 && b.calls[k].in_transit == 0 &&
                    !(rh < b.h.size() && pending_in(b.n_in + k, rh));  // replies it can still take
        for (std::size_t h = 0; h < b.h.size() && done; ++h) {
            const auto& hd = *b.h[h].d;
            const bool own_reply = hd.kind == HandlerKind::reply && hd.call_port == k;
            if (own_reply && b.h_running[h] > 0) done = false;
            if (!own_reply && is_unit(hd) && !b.h_done[h] && std::find(hd.calls.begin(), hd.calls.end(), k) != hd.calls.end())
                done = false;
        }
        if (done) {
            b.call_done[k] = 1;
            changed = true;
            for (std::size_t h = 0; h < b.h.size(); ++h)
                if (b.h[h].d->kind == HandlerKind::reply && b.h[h].d->call_port == k) b.h_done[h] = 1;
        }
    }
    bool all_units = true;
    for (std::size_t h = 0; h < b.h.size(); ++h)
        if (is_unit(*b.h[h].d) && !b.h_done[h]) all_units = false;
    // Outputs whose emitters can no longer run. A behavior block's end at its draining's (below): a wake or
    // framework tick may still run after its trigger units are done.
    for (std::size_t j = 0; !b.bt && j < b.out_ended.size(); ++j) {
        if (b.out_ended[j]) continue;
        bool done = true;
        for (std::size_t h = 0; h < b.h.size(); ++h) {
            const auto& em = b.h[h].d->emits;
            if (std::find(em.begin(), em.end(), j) == em.end()) continue;
            if (!is_unit(*b.h[h].d) || !b.h_done[h]) done = false;  // PERIOD / ON_EOS: at the block's end
        }
        if (done) {
            end_output(b, j, n);
            changed = true;
        }
    }
    if (!all_units) {
        // A latest value from another box or a ROS input is given up only once every source ended and the box is
        // quiescent (latest_never_comes)
        if (waits_for_latest && !global && trigger_sources_ended()) eos_quiescence = true;
        return changed;
    }
    if (b.bt) {
        if (b.bt->period) return changed;  // tick: period: it never ends (§4.13)
        if (b.bt->eos == BehaviorRt::Eos::active) b.bt->eos = BehaviorRt::Eos::draining;
        b.bt->ending = true;               // no tick is claimed any more: the running one finishes
    }
    if (!b.eos_waits && !global) {  // the sources rule: once every source ended and the box is quiescent
        if (trigger_sources_ended()) eos_quiescence = true;
        return changed;
    }
    if (b.running > 0 || b.restart != BlockRt::Restart::none) return changed;
    if (b.bt) {  // its framework tick, timers and wake data are cancelled (§4.13 R3)
        auto& f = b.h[b.bt->fw_h];
        f.tick_pending = false;
        f.tick_runnable.reset();
        b.bt->deadline_ns = 0;
        for (const auto& hd : b.bt->extra)
            for (auto p : hd.trigger_ports) {
                b.in[p].discarded.add(b.in[p].items.size());
                b.in[p].items.clear();
            }
    }
    if (b.bt && b.bt->eos != BehaviorRt::Eos::closed) {
        if (b.bt->eos == BehaviorRt::Eos::halting) return changed;  // its halt is posted or running
        // Its draining is done: no tick runs or can be claimed, and exec is not in use (running == 0, b.mu held).
        // What a halt cannot send ends now, status too; a RUNNING tree halts first, before what it reads ended,
        // and the outputs its halted handlers send end after that (tree_halt_done).
        const bool halts = b.bt->exec && b.bt->exec->node_status(0) == bt::Status::RUNNING;
        for (std::size_t j = 0; j < b.out_ended.size(); ++j)
            if (!(halts && b.bt->halt_out[j])) end_output(b, j, n);
        if (halts) {
            b.bt->eos = BehaviorRt::Eos::halting;
            begin_tree_halt(b, n);
            return true;
        }
        b.bt->eos = BehaviorRt::Eos::closed;
        changed = true;
    }
    // A reader ends after the writers of what it reads: its ON_EOS sees their last writes (§4.4)
    for (std::size_t k = 0; k < b.res.size(); ++k)
        if (b.res[k] && !b.desc->resources[k].write && !b.res[k]->node->ended) return changed;
    bool blocked = false;
    for (std::size_t h = 0; h < b.h.size(); ++h)
        if (b.h[h].tick_pending) {
            if (b.h[h].tick_runnable) return changed;  // a tick to run first
            blocked = true;
        }
    for (const auto& in : b.in)
        if (!in.items.empty()) blocked = true;  // only blocked items are left (the handlers are done)
    if (b.sync && (!b.sync->ready.empty() || !b.sync->timed.empty())) blocked = true;
    if (blocked) {
        if (!no_instance && !blocked_resolvable(b, global)) {
            if (!global && trigger_sources_ended()) eos_quiescence = true;
            return changed;
        }
        take_blocked_requests(b, n.abandon);
        const auto count = discard_blocked(b);
        if (count) (no_instance ? n.unrun : n.discarded).push_back({&b, count});
    }
    // Set while running == 0 is still known: a claim or a tree's snapshot item (ask_snapshot) cannot take the
    // block before begin_finish holds it
    b.finishing = true;
    lk.unlock();
    begin_finish(b, n);
    return true;
}

// Evaluates EOS after any change; global: every source ended and the box is quiescent (the check below)
void Container::Core::eos_eval(bool global) {
    if (!sources_on || !eos_any) return;
    EosNotes n;
    {
        std::lock_guard<std::mutex> lk(eos_mu);
        eval_all(global, n);
    }
    eos_dispatch(n);
}

// After a change that only these blocks can see (a handler of theirs finished, a call of theirs ended): what
// another block's evaluation reads of them is under eos_mu and changes only in an evaluation, so the rest of
// the box is evaluated only when one of them moved (review E9)
void Container::Core::eos_eval_at(std::initializer_list<BlockRt*> at) {
    if (!sources_on || !eos_any) return;
    EosNotes n;
    {
        std::lock_guard<std::mutex> lk(eos_mu);
        bool changed = false;
        for (BlockRt* b : at) changed = eval_block(*b, false, n) || changed;
        if (changed) eval_all(false, n);
    }
    eos_dispatch(n);
}

// eos_mu held: every block, until nothing changes. moved: the blocks that changed (FW_EOS_CHECK)
void Container::Core::eval_all(bool global, EosNotes& n, std::vector<std::string>* moved) {
    for (bool changed = true; changed;) {
        changed = false;
        for (auto& bp : blocks) {
            if (!eval_block(*bp, global, n)) continue;
            changed = true;
            if (moved && std::find(moved->begin(), moved->end(), bp->name) == moved->end()) moved->push_back(bp->name);
        }
    }
}

// FW_EOS_CHECK: nothing is expected to be due here. own: the caller's own EosFlux, 0 or 1.
// FW_EOS_CHECK: an output is ended only once nothing can send on it any more (§4.3, §4.13 "After EOS"), so a
// send after its end is a wrong end, never a race. eos_mu is not held where blocks send; while the box is not
// running (lifecycle callbacks) out_ended is the last round's and is not checked.
void Container::Core::check_not_ended(const BlockRt& b, std::size_t j) {
    if (!eos_check || !sources_on) return;
    bool ended = false;
    {
        std::lock_guard<std::mutex> lk(eos_mu);
        ended = j < b.out_ended.size() && b.out_ended[j];
    }
    if (!ended) return;
    const std::string what = "FW_EOS_CHECK: box '" + box_name + "': block '" + b.name + "' sent '" +
                             b.desc->outputs[j].name + "' after its end\n";
    std::fputs(what.c_str(), stderr);
    EosCheckStats::append(what);
    std::abort();
}

void Container::Core::eos_check_now(const char* where, const BlockRt* at, int own) {
    if (!eos_check || !sources_on || !eos_any) return;
    const auto seq = eos_flux_seq.load();
    if (eos_flux.load() != own) {
        eos_check_stats().skipped.fetch_add(1);
        return;
    }
    EosNotes n;
    std::vector<std::string> moved;
    {
        std::lock_guard<std::mutex> lk(eos_mu);
        eval_all(false, n, &moved);
    }
    const bool alone = eos_flux.load() == own && eos_flux_seq.load() == seq;
    if (!moved.empty() && alone) {
        std::string what = "FW_EOS_CHECK: box '" + box_name + "': an evaluation was due when " + where;
        if (at) what += " (block '" + at->name + "')";
        what += "; it moved:";
        for (const auto& m : moved) what += " " + m;
        what += "\n";
        std::fputs(what.c_str(), stderr);
        EosCheckStats::append(what);
        std::abort();
    }
    (moved.empty() ? eos_check_stats().checked : eos_check_stats().skipped).fetch_add(1);
    eos_dispatch(n);
}

// When a block waits for every source to end and the box to be quiescent: checked at the next quiescence,
// as unfinished work itself
void Container::Core::post_eos_quiescent() {
    if (!sources_on || eos_task.exchange(true)) return;
    outstanding.fetch_add(1);
    auto self = shared_from_this();
    pool.post([self] {
        self->eos_task = false;
        self->eos_quiescence = false;
        const bool global = self->outstanding.load() == 1 && self->trigger_sources_ended();
        if (global) self->eos_eval(true);
        else self->eos_quiescence = self->trigger_sources_ended();  // try again at the next quiescence
        if (self->outstanding.fetch_sub(1) == 1) {
            self->idle_cv.notify_all();
            if (self->eos_quiescence) self->post_eos_quiescent();  // other work ended while this ran
        }
    });
}

void Container::Core::driver_ended(BlockRt& b) {
    EosFlux flux(*this);
    EosNotes n;
    {
        std::lock_guard<std::mutex> lk(eos_mu);
        if (b.ended) return;
        eos_any = true;
        end_block(b, n);
    }
    eos_dispatch(n);
    eos_eval();
}

// The EOS structure of the box (§4.3), once its blocks exist
void Container::Core::build_eos() {
    remote_ended.assign(model.remote_in.size(), 0);
    remote_gates = std::vector<RemoteGate>(model.remote_in.size());
    callers.assign(blocks.size(), {});
    trigger_sources.clear();
    trigger_remotes.clear();
    for (auto& bp : blocks) {
        BlockRt& b = *bp;
        const auto& d = *b.desc;
        const std::size_t n_data = runs_handlers(d.kind) ? b.n_in : d.inputs.size();
        b.in_connected.assign(n_data, 0);
        b.in_upstream.assign(n_data, std::nullopt);
        b.in_ended.assign(n_data, 1);
        b.h_done.assign(b.h.size(), 0);
        b.h_running.assign(b.h.size(), 0);
        b.call_done.assign(d.calls.size(), 0);
        b.out_ended.assign(d.outputs.size(), 0);
        b.held.assign(std::max<std::size_t>(d.serves.size(), d.kind == BlockKind::ros_service_out ? 1 : 0), 0);
        callers[b.index].assign(b.held.size(), {});
    }
    for (auto& bp : blocks)  // in-box upstreams
        for (std::size_t j = 0; j < bp->targets.size(); ++j)
            for (const auto& t : bp->targets[j]) {
                BlockRt& tb = *blocks[t.block];
                if (t.port >= tb.in_connected.size()) continue;
                tb.in_connected[t.port] = 1;
                tb.in_upstream[t.port] = internal::PortRef{bp->index, j};
            }
    for (std::size_t r = 0; r < model.remote_in.size(); ++r) {  // cross-box upstreams
        bool trig = false;
        for (const auto& t : model.remote_in_targets[r]) {
            BlockRt& tb = *blocks[t.block];
            if (t.port < tb.in_connected.size()) tb.in_connected[t.port] = 1;
            if (tb.desc->inputs[t.port].trigger != Trigger::latest) trig = true;
        }
        if (trig) trigger_remotes.push_back(r);
    }
    for (auto& bp : blocks) {  // callers of each serve port, in this box (calls never cross boxes)
        for (std::size_t k = 0; k < model.call_target[bp->index].size(); ++k)
            if (const auto& t = model.call_target[bp->index][k]; t && t->port < callers[t->block].size())
                callers[t->block][t->port].push_back({bp->index, k});
    }
    for (auto& bp : blocks) {
        BlockRt& b = *bp;
        const auto& d = *b.desc;
        // Trigger sources (§4.3): drivers and ROS inputs feeding trigger / sync inputs (in this box or another),
        // and ros_service_in. A source feeding only latest inputs does not count (R6)
        bool source = d.kind == BlockKind::ros_service_in;
        if (d.kind == BlockKind::ros_input || d.kind == BlockKind::driver || d.device_reads() ||
            d.source_plugin()) {
            for (const auto& tl : b.targets)
                for (const auto& t : tl)
                    if (blocks[t.block]->desc->inputs[t.port].trigger != Trigger::latest) source = true;
            for (const auto& r : b.remote)
                if (r && model.remote_out[*r].feeds_trigger) source = true;
        }
        if (source) trigger_sources.push_back(&b);
        // Whether a handler waits for something (else the sources rule)
        b.eos_waits = false;
        for (const auto& h : d.handlers) {
            if (h.kind == HandlerKind::data)
                for (auto p : h.trigger_ports)
                    if (b.in_connected[p]) b.eos_waits = true;
            if (h.kind == HandlerKind::serve && !callers[b.index][*h.serve_port].empty()) b.eos_waits = true;
        }
        bool has_data = false;
        for (const auto& h : d.handlers) has_data = has_data || h.kind == HandlerKind::data;
        bool has_res = false;
        for (const auto* r : b.res) has_res = has_res || r;
        b.eos_always = !runs_handlers(d.kind) || !has_data || !d.calls.empty() || !d.serves.empty() ||
                       has_res || b.sync || b.bt;
    }
}

// A handler of b finished: whether EOS may have moved on (review E9)
bool Container::Core::eos_may_move(const BlockRt& b) const { return eos_any && (b.eos_always || b.eos_touched); }

// At activate: a new round (§4.3)
void Container::Core::eos_reset() {
    for (auto& gt : remote_gates) {  // not under eos_mu: a push holds mu and may evaluate EOS
        std::lock_guard<std::mutex> gl(gt.mu);
        gt.closed = false;
        gt.said = false;
    }
    std::lock_guard<std::mutex> lk(eos_mu);
    eos_any = false;
    eos_quiescence = false;
    eos_complete = false;
    std::fill(remote_ended.begin(), remote_ended.end(), 0);
    for (auto& bp : blocks) {
        BlockRt& b = *bp;
        std::lock_guard<std::mutex> bl(b.mu);
        bool touched = false;
        for (std::size_t i = 0; i < b.in_ended.size(); ++i) {
            b.in_ended[i] = b.in_connected[i] ? 0 : 1;
            touched = touched || b.in_ended[i];
        }
        b.eos_touched = touched;
        std::fill(b.h_done.begin(), b.h_done.end(), 0);
        std::fill(b.call_done.begin(), b.call_done.end(), 0);
        std::fill(b.out_ended.begin(), b.out_ended.end(), 0);
        b.ended = false;
        b.finishing = false;
        b.eos_called = false;
        if (b.bt) {
            b.bt->ending = false;
            b.bt->eos = BehaviorRt::Eos::active;
        }
    }
}

}  // namespace fw
