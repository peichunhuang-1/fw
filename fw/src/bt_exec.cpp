// The executor of behavior blocks' trees. Each built-in node follows BehaviorTree.CPP 4.11's
// tick() / halt(); the differences are fw's: timers are deadlines checked in a tick the host
// schedules, never a thread that halts a node; KeepRunningUntilFailure asks for a framework tick on SUCCESS.

#include "bt_exec.hpp"

#include <algorithm>
#include <chrono>
#include <stdexcept>

#include "fw/literal.hpp"

namespace fw::internal {
namespace {

using bt::Status;

bool completed(Status s) { return s == Status::SUCCESS || s == Status::FAILURE; }

bool is_decorator(BtNode k) { return k >= BtNode::inverter && k <= BtNode::subtree; }

Time later(Time t, Duration d) { return Time{t.ns + d.count()}; }

const char* kind_name(HandlerKind k) {
    switch (k) {
        case HandlerKind::configure: return "ON_CONFIGURE";
        case HandlerKind::activate: return "ON_ACTIVATE";
        case HandlerKind::deactivate: return "ON_DEACTIVATE";
        case HandlerKind::cleanup: return "ON_CLEANUP";
        default: return "handler";
    }
}

}  // namespace

TreeExec::TreeExec(std::shared_ptr<const TreePlan> plan, TreeHost& host)
    : plan_(std::move(plan)),
      host_(host),
      bb_(plan_->slots.size()),
      st_(plan_->nodes.size()),
      stats_(new BtNodeStats[plan_->nodes.size()]),
      inst_(plan_->nodes.size()),
      h_(plan_->nodes.size()) {
    for (std::size_t n = 0; n < plan_->nodes.size(); ++n) {
        const auto* d = plan_->nodes[n].desc;
        if (!d) continue;
        for (std::size_t k = 0; k < d->handlers.size(); ++k) switch (d->handlers[k].kind) {
                case HandlerKind::bt_tick: h_[n].tick = k; break;
                case HandlerKind::bt_start: h_[n].start = k; break;
                case HandlerKind::bt_running: h_[n].running = k; break;
                case HandlerKind::bt_halted: h_[n].halted = k; break;
                default: break;
            }
    }
}

TreeExec::~TreeExec() = default;

// ---- Lifecycle ----

void TreeExec::configure() {
    for (std::size_t n = 0; n < plan_->nodes.size(); ++n)
        if (const auto* d = plan_->nodes[n].desc) {
            if (!d->create) throw std::logic_error("fw: BT algorithm '" + d->name + "' has no factory");
            inst_[n] = d->create();
        }
    lifecycle(HandlerKind::configure, true);
}

void TreeExec::activate() {
    for (std::size_t i = 0; i < bb_.size(); ++i) {
        const auto& s = plan_->slots[i];
        bb_[i] = s.init ? BtKey{AnyMsg{s.type, Time{0}, nullptr, s.init}, 1} : BtKey{};
    }
    for (std::size_t n = 0; n < st_.size(); ++n) {
        st_[n] = State{};
        stats_[n].status.store(static_cast<std::uint8_t>(Status::IDLE), std::memory_order_relaxed);
        // tick_seq starts over: so do the ticks that refer to it
        stats_[n].last_tick.store(0, std::memory_order_relaxed);
        stats_[n].last_result.store(static_cast<std::uint8_t>(Status::IDLE), std::memory_order_relaxed);
    }
    tick_seq_ = root_ticks_ = 0;
    root_since_.reset();
    root_since_tick_ = 0;
    wake_ = false;
    trace_.clear();
    ticked_.clear();
    lifecycle(HandlerKind::activate, true);
}

void TreeExec::deactivate() {
    halt(host_.now());
    lifecycle(HandlerKind::deactivate, false);
    for (auto& k : bb_) k = BtKey{};
    for (auto& s : st_) s.deadline.reset();
    wake_ = false;
}

void TreeExec::cleanup() {
    lifecycle(HandlerKind::cleanup, false);
    for (auto& i : inst_) i.reset();
}

void TreeExec::lifecycle(HandlerKind kind, bool stop_on_throw) {
    for (std::size_t n = 0; n < plan_->nodes.size(); ++n) {
        const auto& p = plan_->nodes[n];
        if (!p.desc || !inst_[n]) continue;
        for (std::size_t k = 0; k < p.desc->handlers.size(); ++k) {
            if (p.desc->handlers[k].kind != kind) continue;
            Invocation inv;
            std::vector<AnyMsg> local, hold;
            prepare(n, inv, local, hold);
            try {
                inst_[n]->invoke(k, inv);
            } catch (const std::exception& e) {
                if (stop_on_throw) {
                    host_.leaf_done(n, false);
                    throw std::runtime_error("node '" + p.path + "' (" + p.type + "): " + kind_name(kind) +
                                             " threw: " + e.what());
                }
                stats_[n].exceptions.add();
                host_.leaf_done(n, false);
                host_.leaf_error(n, TreeHost::LeafError::lifecycle,
                                 std::string(kind_name(kind)) + " threw: " + e.what());
                continue;
            } catch (...) {
                if (stop_on_throw) {
                    host_.leaf_done(n, false);
                    throw std::runtime_error("node '" + p.path + "' (" + p.type + "): " + kind_name(kind) +
                                             " threw a non-standard exception");
                }
                stats_[n].exceptions.add();
                host_.leaf_done(n, false);
                host_.leaf_error(n, TreeHost::LeafError::lifecycle,
                                 std::string(kind_name(kind)) + " threw a non-standard exception");
                continue;
            }
            host_.leaf_done(n, true);
        }
    }
}

// ---- Blackboard ----

void TreeExec::set_input(std::size_t input, AnyMsg m) { write(plan_->input_slots.at(input), std::move(m)); }

void TreeExec::write(std::size_t slot, AnyMsg m) {
    auto& k = bb_[slot];
    k.value = std::move(m);
    ++k.seq;
    host_.key_written(slot, k.value);
    if (const auto o = plan_->slots[slot].output; o != kNoSlot && k.value) host_.emit(o, k.value);
}

void TreeExec::clear_key(std::size_t slot) {
    bb_[slot].value = AnyMsg{};
    ++bb_[slot].seq;
    host_.key_written(slot, bb_[slot].value);
}

// ---- Ticks ----

Status TreeExec::tick(Time stamp) {
    ++tick_seq_;
    stamp_ = stamp;
    now_ = host_.now();
    wake_ = false;
    tracing_ = host_.tracing();
    if (st_[0].status == Status::IDLE) root_ticks_ = 0;
    ++root_ticks_;
    const Status r = exec(0);
    if (r == Status::RUNNING) {
        if (!root_since_) root_since_ = now_;
        if (!root_since_tick_) root_since_tick_ = tick_seq_;
        return r;
    }
    // Completed, or SKIPPED: the round is over (SKIPPED sends no status)
    if (completed(r)) host_.status(r, tick_seq_, root_ticks_);
    reset(0);
    root_since_.reset();
    root_since_tick_ = 0;
    root_ticks_ = 0;
    return r;
}

void TreeExec::halt(Time stamp) {
    stamp_ = stamp;
    now_ = host_.now();
    tracing_ = host_.tracing();
    halt_child(0);
    for (auto& s : st_) s.deadline.reset();
    root_since_.reset();
    root_since_tick_ = 0;
    root_ticks_ = 0;
}

std::optional<Time> TreeExec::next_deadline() const {
    std::optional<Time> r;
    for (const auto& s : st_)
        if (s.deadline && (!r || *s.deadline < *r)) r = s.deadline;
    return r;
}

void TreeExec::clock_reset(Time now) {
    for (std::size_t n = 0; n < st_.size(); ++n)
        if (st_[n].deadline) st_[n].deadline = later(now, plan_->nodes[n].duration);
}

void TreeExec::set(std::size_t n, Status s) {
    if (st_[n].status == s) return;
    st_[n].status = s;
    stats_[n].status.store(static_cast<std::uint8_t>(s), std::memory_order_relaxed);
    if (tracing_) trace_.emplace_back(static_cast<std::uint32_t>(n), s);
}

// BT.CPP's TreeNode::executeTick (SKIPPED keeps the node IDLE), with DecoratorNode's reset of a completed child
Status TreeExec::exec(std::size_t n) {
    auto& s = stats_[n];
    s.ticks.add();
    // Once per tick, in the order first ticked (a Repeat or Retry may tick it again within the tick)
    if (tracing_ && s.last_tick.load(std::memory_order_relaxed) != tick_seq_)
        ticked_.push_back(static_cast<std::uint32_t>(n));
    s.last_tick.store(tick_seq_, std::memory_order_relaxed);
    const Status r = tick_node(n);
    switch (r) {
        case Status::SUCCESS: s.success.add(); break;
        case Status::FAILURE: s.failure.add(); break;
        case Status::RUNNING: s.running.add(); break;
        case Status::SKIPPED: s.skipped.add(); break;
        case Status::IDLE: throw std::logic_error("fw: tree node '" + plan_->nodes[n].path + "' returned IDLE");
    }
    s.last_result.store(static_cast<std::uint8_t>(r), std::memory_order_relaxed);
    if (r != Status::SKIPPED) set(n, r);
    // SKIPPED sets no status, but a node may have set its own (a decorator RUNNING before ticking its child): the
    // trace says what it returned, or a replay would take that status for its result
    else if (tracing_) trace_.emplace_back(static_cast<std::uint32_t>(n), Status::SKIPPED);
    const auto& p = plan_->nodes[n];
    if (is_decorator(p.kind) && r != Status::RUNNING && completed(st_[p.children[0]].status)) reset(p.children[0]);
    return r;
}

Status TreeExec::tick_node(std::size_t n) {
    const auto k = plan_->nodes[n].kind;
    if (k < BtNode::inverter) return control(n);
    if (k <= BtNode::subtree) return decorator(n);
    return leaf(n);
}

void TreeExec::halt_child(std::size_t c) {
    if (st_[c].status == Status::RUNNING) halt_node(c);
    reset(c);
}

void TreeExec::reset_children(std::size_t n) {
    for (auto c : plan_->nodes[n].children) halt_child(c);
}

// BT.CPP's halt(): the node's own state, then its children (first to last, recursively)
void TreeExec::halt_node(std::size_t n) {
    const auto& p = plan_->nodes[n];
    auto& s = st_[n];
    switch (p.kind) {
        case BtNode::sequence:
        case BtNode::async_sequence:
        case BtNode::fallback:
        case BtNode::async_fallback:
        case BtNode::if_then_else:
            s.idx = 0;
            s.skipped = 0;
            reset_children(n);
            break;
        case BtNode::sequence_with_memory:  // keeps its index
        case BtNode::while_do_else: reset_children(n); break;
        case BtNode::reactive_sequence:
        case BtNode::reactive_fallback:
        case BtNode::switch_n:
            s.running_child = -1;
            reset_children(n);
            break;
        case BtNode::parallel:
        case BtNode::parallel_all:
            s.completed.clear();
            s.successes = s.failures = 0;
            reset_children(n);
            break;
        case BtNode::repeat:
        case BtNode::retry:
            s.count = 0;
            halt_child(p.children[0]);
            break;
        case BtNode::delay:
        case BtNode::timeout:
            s.started = s.complete = false;
            s.deadline.reset();
            halt_child(p.children[0]);
            break;
        case BtNode::skip_unless_updated:
        case BtNode::wait_value_update:
            s.still = false;
            halt_child(p.children[0]);
            break;
        case BtNode::inverter:
        case BtNode::force_success:
        case BtNode::force_failure:
        case BtNode::keep_running:
        case BtNode::run_once:
        case BtNode::subtree:  // RunOnce keeps what it remembers
            halt_child(p.children[0]);
            break;
        case BtNode::sleep: s.deadline.reset(); break;
        case BtNode::leaf:
            if (p.desc->bt_kind == BtKind::stateful && s.status == Status::RUNNING && h_[n].halted != kNoSlot) {
                Invocation inv;
                std::vector<AnyMsg> local, hold;
                prepare(n, inv, local, hold);
                const bool ok = call(n, h_[n].halted, inv);
                if (ok) store(n, inv);
                host_.leaf_done(n, ok);
            }
            break;
        default: break;
    }
    reset(n);
}

// ---- Control nodes ----

Status TreeExec::control(std::size_t n) {
    const auto& p = plan_->nodes[n];
    const auto& ch = p.children;
    const std::size_t count = ch.size();
    auto& s = st_[n];
    switch (p.kind) {
        case BtNode::sequence:
        case BtNode::async_sequence:
        case BtNode::sequence_with_memory: {
            const bool memory = p.kind == BtNode::sequence_with_memory;
            const bool async = p.kind == BtNode::async_sequence || memory;
            if (s.status == Status::IDLE) s.skipped = 0;
            set(n, Status::RUNNING);
            while (s.idx < count) {
                const Status prev = st_[ch[s.idx]].status;
                const Status r = exec(ch[s.idx]);
                switch (r) {
                    case Status::RUNNING: return r;
                    case Status::FAILURE:
                        if (memory) {  // does not reset its index
                            for (std::size_t i = s.idx; i < count; ++i) halt_child(ch[i]);
                        } else {
                            reset_children(n);
                            s.idx = 0;
                        }
                        return r;
                    case Status::SUCCESS:
                        ++s.idx;
                        if (async && prev == Status::IDLE && s.idx < count) {
                            wake_ = true;
                            return Status::RUNNING;
                        }
                        break;
                    case Status::SKIPPED:
                        ++s.idx;
                        ++s.skipped;
                        break;
                    case Status::IDLE: break;
                }
            }
            const bool all_skipped = s.skipped == count;
            if (s.idx == count) {
                reset_children(n);
                s.idx = 0;
                s.skipped = 0;
            }
            return all_skipped ? Status::SKIPPED : Status::SUCCESS;
        }
        case BtNode::fallback:
        case BtNode::async_fallback: {
            const bool async = p.kind == BtNode::async_fallback;
            if (s.status == Status::IDLE) s.skipped = 0;
            set(n, Status::RUNNING);
            while (s.idx < count) {
                const Status prev = st_[ch[s.idx]].status;
                const Status r = exec(ch[s.idx]);
                switch (r) {
                    case Status::RUNNING: return r;
                    case Status::SUCCESS:
                        reset_children(n);
                        s.idx = 0;
                        return r;
                    case Status::FAILURE:
                        ++s.idx;
                        if (async && prev == Status::IDLE && s.idx < count) {
                            wake_ = true;
                            return Status::RUNNING;
                        }
                        break;
                    case Status::SKIPPED:
                        ++s.idx;
                        ++s.skipped;
                        break;
                    case Status::IDLE: break;
                }
            }
            const bool all_skipped = s.skipped == count;
            if (s.idx == count) {
                reset_children(n);
                s.idx = 0;
                s.skipped = 0;
            }
            return all_skipped ? Status::SKIPPED : Status::FAILURE;
        }
        case BtNode::reactive_sequence:
        case BtNode::reactive_fallback: {
            const bool seq = p.kind == BtNode::reactive_sequence;
            bool all_skipped = true;
            if (s.status == Status::IDLE) s.running_child = -1;
            set(n, Status::RUNNING);
            for (std::size_t i = 0; i < count; ++i) {
                const Status r = exec(ch[i]);
                all_skipped = all_skipped && r == Status::SKIPPED;
                switch (r) {
                    case Status::RUNNING:
                        for (std::size_t j = 0; j < count; ++j)
                            if (j != i) halt_child(ch[j]);
                        if (s.running_child == -1) s.running_child = static_cast<int>(i);
                        return r;  // several children RUNNING are allowed (BT.CPP's default)
                    case Status::FAILURE:
                        if (seq) {
                            reset_children(n);
                            return r;
                        }
                        break;
                    case Status::SUCCESS:
                        if (!seq) {
                            reset_children(n);
                            return r;
                        }
                        break;
                    case Status::SKIPPED: halt_child(ch[i]); break;
                    case Status::IDLE: break;
                }
            }
            reset_children(n);
            return all_skipped ? Status::SKIPPED : (seq ? Status::SUCCESS : Status::FAILURE);
        }
        case BtNode::parallel: {
            const auto threshold = [&](std::int64_t t) {
                return t < 0 ? static_cast<std::size_t>(
                                   std::max<std::int64_t>(static_cast<std::int64_t>(count) + t + 1, 0))
                             : static_cast<std::size_t>(t);
            };
            const std::size_t need_success = threshold(p.success_count), need_failure = threshold(p.failure_count);
            set(n, Status::RUNNING);
            if (s.completed.size() != count) s.completed.assign(count, false);
            std::size_t skipped = 0;
            const auto clear = [&] {
                s.completed.assign(count, false);
                s.successes = s.failures = 0;
            };
            for (std::size_t i = 0; i < count; ++i) {
                if (!s.completed[i]) {
                    switch (exec(ch[i])) {
                        case Status::SKIPPED: ++skipped; break;
                        case Status::SUCCESS:
                            s.completed[i] = true;
                            ++s.successes;
                            break;
                        case Status::FAILURE:
                            s.completed[i] = true;
                            ++s.failures;
                            break;
                        default: break;
                    }
                }
                if (s.successes >= need_success || (p.success_count < 0 && s.successes + skipped >= need_success)) {
                    clear();
                    reset_children(n);
                    return Status::SUCCESS;
                }
                if (count - s.failures < need_success || s.failures == need_failure) {
                    clear();
                    reset_children(n);
                    return Status::FAILURE;
                }
            }
            return skipped == count ? Status::SKIPPED : Status::RUNNING;
        }
        case BtNode::parallel_all: {
            const std::size_t max_failures = p.max_failures < 0
                                                 ? static_cast<std::size_t>(std::max<std::int64_t>(
                                                       static_cast<std::int64_t>(count) + p.max_failures + 1, 0))
                                                 : static_cast<std::size_t>(p.max_failures);
            std::size_t skipped = 0;
            set(n, Status::RUNNING);
            if (s.completed.size() != count) s.completed.assign(count, false);
            for (std::size_t i = 0; i < count; ++i) {
                if (s.completed[i]) continue;
                switch (exec(ch[i])) {
                    case Status::SUCCESS: s.completed[i] = true; break;
                    case Status::FAILURE:
                        s.completed[i] = true;
                        ++s.failures;
                        break;
                    case Status::SKIPPED: ++skipped; break;
                    default: break;
                }
            }
            if (skipped == count) return Status::SKIPPED;
            const auto done = static_cast<std::size_t>(std::count(s.completed.begin(), s.completed.end(), true));
            if (skipped + done >= count) {
                reset_children(n);
                s.completed.assign(count, false);
                const Status r = s.failures >= max_failures ? Status::FAILURE : Status::SUCCESS;
                s.failures = 0;
                return r;
            }
            return Status::RUNNING;
        }
        case BtNode::if_then_else: {
            set(n, Status::RUNNING);
            if (s.idx == 0) {
                const Status c = exec(ch[0]);
                if (c == Status::RUNNING) return c;
                if (c == Status::SKIPPED) {
                    reset_children(n);
                    return c;
                }
                if (c == Status::SUCCESS) s.idx = 1;
                else if (count == 3) s.idx = 2;
                else return c;
            }
            const Status r = exec(ch[s.idx]);
            if (r == Status::RUNNING) return r;
            reset_children(n);
            s.idx = 0;
            return r;
        }
        case BtNode::while_do_else: {
            set(n, Status::RUNNING);
            const Status c = exec(ch[0]);
            if (c == Status::RUNNING) return c;
            if (c == Status::SKIPPED) {
                reset_children(n);
                return c;
            }
            Status r = Status::FAILURE;
            if (c == Status::SUCCESS) {
                if (count == 3) halt_child(ch[2]);
                r = exec(ch[1]);
            } else if (count == 3) {
                halt_child(ch[1]);
                r = exec(ch[2]);
            }
            if (r == Status::RUNNING) return r;
            reset_children(n);
            return r;
        }
        case BtNode::switch_n: {
            int match = static_cast<int>(p.cases.size());  // default
            if (p.key != kNoSlot && bb_[p.key].value)
                for (std::size_t i = 0; i < p.cases.size(); ++i)
                    if (p.cases[i].data &&
                        literal_equal(p.key_type, bb_[p.key].value.data.get(), p.cases[i].data.get())) {
                        match = static_cast<int>(i);
                        break;
                    }
            if (s.running_child != -1 && s.running_child != match)
                halt_child(ch[static_cast<std::size_t>(s.running_child)]);
            const Status r = exec(ch[static_cast<std::size_t>(match)]);
            if (r == Status::SKIPPED) {
                s.running_child = -1;
                return r;
            }
            if (r == Status::RUNNING) {
                s.running_child = match;
            } else {
                reset_children(n);
                s.running_child = -1;
            }
            return r;
        }
        default: break;
    }
    throw std::logic_error("fw: tree node '" + p.path + "' is no control node");
}

// ---- Decorators ----

Status TreeExec::decorator(std::size_t n) {
    const auto& p = plan_->nodes[n];
    const std::size_t c = p.children[0];
    auto& s = st_[n];
    switch (p.kind) {
        case BtNode::inverter: {
            set(n, Status::RUNNING);
            const Status r = exec(c);
            if (!completed(r)) return r;
            halt_child(c);
            return r == Status::SUCCESS ? Status::FAILURE : Status::SUCCESS;
        }
        case BtNode::force_success:
        case BtNode::force_failure: {
            set(n, Status::RUNNING);
            const Status r = exec(c);
            if (!completed(r)) return r;
            halt_child(c);
            return p.kind == BtNode::force_success ? Status::SUCCESS : Status::FAILURE;
        }
        case BtNode::repeat:
        case BtNode::retry: {
            const bool repeat = p.kind == BtNode::repeat;
            // Repeat loops on SUCCESS, Retry on FAILURE; the other one ends it
            const Status loop_on = repeat ? Status::SUCCESS : Status::FAILURE;
            bool again = s.count < p.count || p.count == -1;
            set(n, Status::RUNNING);
            while (again) {
                const Status prev = st_[c].status;
                const Status r = exec(c);
                if (r == loop_on) {
                    ++s.count;
                    again = s.count < p.count || p.count == -1;
                    halt_child(c);
                    if (prev == Status::IDLE && again) {  // give the flow back, so that it can be halted
                        wake_ = true;
                        return Status::RUNNING;
                    }
                } else if (completed(r)) {
                    s.count = 0;
                    halt_child(c);
                    return r;
                } else if (r == Status::RUNNING) {
                    return r;
                } else {  // SKIPPED: skip too, keep the count
                    halt_child(c);
                    return r;
                }
            }
            s.count = 0;
            return repeat ? Status::SUCCESS : Status::FAILURE;
        }
        case BtNode::keep_running: {
            set(n, Status::RUNNING);
            switch (exec(c)) {
                case Status::FAILURE: halt_child(c); return Status::FAILURE;
                case Status::SUCCESS:
                    halt_child(c);
                    wake_ = true;  // fw has no polling: ask for the next tick (the one difference from BT.CPP)
                    return Status::RUNNING;
                case Status::RUNNING: return Status::RUNNING;
                default: return s.status;  // SKIPPED: BT.CPP returns its own status
            }
        }
        case BtNode::timeout: {
            if (!s.started) {
                s.started = true;
                set(n, Status::RUNNING);
                if (p.duration.count() > 0) s.deadline = later(now_, p.duration);
            }
            if (s.deadline && !(now_ < *s.deadline)) {  // expired: BT.CPP's timer halts a RUNNING child
                s.deadline.reset();
                if (st_[c].status == Status::RUNNING) {
                    halt_child(c);
                    s.started = false;
                    return Status::FAILURE;
                }
            }
            const Status r = exec(c);
            if (completed(r)) {
                s.started = false;
                s.deadline.reset();
                halt_child(c);
            }
            return r;
        }
        case BtNode::delay: {
            if (!s.started) {  // the first tick never ticks the child
                s.started = true;
                s.complete = false;
                set(n, Status::RUNNING);
                s.deadline = later(now_, p.duration);
                return Status::RUNNING;
            }
            if (!s.complete && s.deadline && !(now_ < *s.deadline)) {
                s.complete = true;
                s.deadline.reset();
            }
            if (!s.complete) return Status::RUNNING;
            const Status r = exec(c);
            if (completed(r)) {
                s.started = s.complete = false;
                halt_child(c);
            }
            return r;
        }
        case BtNode::run_once: {
            if (s.done) return p.then_skip ? Status::SKIPPED : s.returned;
            set(n, Status::RUNNING);
            const Status r = exec(c);
            if (completed(r)) {
                s.done = true;
                s.returned = r;
                halt_child(c);
            }
            return r;
        }
        case BtNode::skip_unless_updated:
        case BtNode::wait_value_update: {
            const Status not_updated = p.kind == BtNode::skip_unless_updated ? Status::SKIPPED : Status::RUNNING;
            if (s.still) {  // a running child: no check
                const Status r = exec(c);
                s.still = r == Status::RUNNING;
                return r;
            }
            const auto& k = bb_[p.key];
            if (!k.value) return not_updated;
            const std::uint64_t prev = s.seen;
            s.seen = k.seq;
            if (prev == k.seq) return not_updated;
            const Status r = exec(c);
            s.still = r == Status::RUNNING;
            return r;
        }
        case BtNode::subtree: {
            if (s.status == Status::IDLE) set(n, Status::RUNNING);
            const Status r = exec(c);
            if (completed(r)) halt_child(c);
            return r;
        }
        default: break;
    }
    throw std::logic_error("fw: tree node '" + p.path + "' is no decorator");
}

// ---- Leaves ----

Status TreeExec::leaf(std::size_t n) {
    const auto& p = plan_->nodes[n];
    auto& s = st_[n];
    switch (p.kind) {
        case BtNode::always_success: return Status::SUCCESS;
        case BtNode::always_failure: return Status::FAILURE;
        case BtNode::sleep:  // a stateful action
            if (s.status == Status::IDLE) {
                if (p.duration.count() <= 0) return Status::SUCCESS;
                s.deadline = later(now_, p.duration);
                return Status::RUNNING;
            }
            if (s.status != Status::RUNNING) return s.status;
            if (s.deadline && now_ < *s.deadline) return Status::RUNNING;
            s.deadline.reset();
            return Status::SUCCESS;
        case BtNode::set_blackboard:
            if (p.value_slot != kNoSlot) {
                if (!bb_[p.value_slot].value) {
                    stats_[n].missing_input.add();
                    return Status::FAILURE;
                }
                write(p.key, bb_[p.value_slot].value);  // the same value (shared), with its own stamp
            } else {
                write(p.key, AnyMsg{p.value.type, stamp_, nullptr, p.value.data});
            }
            return Status::SUCCESS;
        default: break;
    }
    // A BT algorithm
    const auto* d = p.desc;
    std::size_t h = h_[n].tick;
    if (d->bt_kind == BtKind::stateful) {
        if (s.status == Status::IDLE) h = h_[n].start;
        else if (s.status == Status::RUNNING) h = h_[n].running;
        else return s.status;  // completed, not reset by its parent yet: as is
    }
    Invocation inv;
    std::vector<AnyMsg> local, hold;
    prepare(n, inv, local, hold);
    for (const auto& u : d->handlers[h].uses)
        if (!u.optional && !inv.inputs[u.input]) {  // a const T& / Msg<T> input without a value
            stats_[n].missing_input.add();
            host_.leaf_done(n, false);
            return Status::FAILURE;
        }
    if (!call(n, h, inv)) {
        host_.leaf_done(n, false);
        return Status::FAILURE;
    }
    store(n, inv);
    host_.leaf_done(n, true);
    const Status r = inv.status;
    const bool ok = r == Status::SUCCESS || r == Status::FAILURE ||
                    (r == Status::RUNNING && d->bt_kind == BtKind::stateful);
    if (!ok) {
        stats_[n].bad_status.add();
        host_.leaf_error(n, TreeHost::LeafError::bad_status,
                         std::string("returned ") + bt::to_string(r) + ", which a " +
                             (d->bt_kind == BtKind::condition  ? "condition"
                              : d->bt_kind == BtKind::stateful ? "stateful action"
                                                               : "action") +
                             " cannot return; counted as FAILURE");
        return Status::FAILURE;
    }
    return r;
}

// The leaf's inputs: its key's value in place; else its literal / DEFAULTs; else its INIT; else none
void TreeExec::prepare(std::size_t n, Invocation& inv, std::vector<AnyMsg>& local, std::vector<AnyMsg>& hold) {
    const auto& p = plan_->nodes[n];
    const auto* d = p.desc;
    inv.block = d;
    inv.ctx = host_.context();
    inv.stamp = stamp_;
    inv.inputs.assign(d->inputs.size(), nullptr);
    inv.outputs.resize(d->outputs.size());
    local.reserve(d->inputs.size());  // inputs point into it
    for (std::size_t i = 0; i < d->inputs.size(); ++i) {
        const auto& in = d->inputs[i];
        if (const auto k = p.in_slots[i]; k != kNoSlot) {
            auto& key = bb_[k];
            if (in.inout) {
                inv.inputs[i] = &key.value;
                // Another port of the same leaf reads the key: hold a reference, so InOut works on a copy
                for (std::size_t j = 0; j < d->inputs.size(); ++j)
                    if (j != i && p.in_slots[j] == k && key.value) {
                        hold.push_back(key.value);
                        break;
                    }
                continue;
            }
            if (key.value) {
                inv.inputs[i] = &key.value;
                continue;
            }
        } else if (p.in_values[i]) {
            local.push_back(*p.in_values[i]);
            inv.inputs[i] = &local.back();
            continue;
        }
        if (in.init) {
            local.push_back(*in.init);
            inv.inputs[i] = &local.back();
        }
    }
    inv.resources.assign(d->resources.size(), nullptr);
    for (std::size_t r = 0; r < d->resources.size(); ++r)
        if (p.resources[r] != kNoSlot) inv.resources[r] = host_.resource(p.resources[r], d->resources[r].write);
}

bool TreeExec::call(std::size_t n, std::size_t handler, Invocation& inv) {
    const auto t0 = std::chrono::steady_clock::now();
    auto timed = [&] {
        const auto d =
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count();
        stats_[n].exec_total_ns.add(static_cast<std::uint64_t>(d));
        stats_[n].exec_max_ns.update(d);
    };
    std::string what;
    try {
        inst_[n]->invoke(handler, inv);
        timed();
        return true;
    } catch (const std::exception& e) { what = std::string("threw: ") + e.what(); } catch (...) {
        what = "threw a non-standard exception";
    }
    timed();
    stats_[n].exceptions.add();
    host_.leaf_error(n, TreeHost::LeafError::exception, what);
    return false;
}

// What a leaf's handler wrote: its outputs, then its InOut ports' values
void TreeExec::store(std::size_t n, Invocation& inv) {
    const auto& p = plan_->nodes[n];
    for (std::size_t o = 0; o < inv.outputs.size(); ++o)
        if (inv.outputs[o] && p.out_slots[o] != kNoSlot) write(p.out_slots[o], std::move(*inv.outputs[o]));
    for (auto& w : inv.inout) {
        const auto k = p.in_slots[w.input];
        if (k == kNoSlot) continue;
        if (w.value) write(k, std::move(*w.value));
        else clear_key(k);
    }
}

}  // namespace fw::internal
