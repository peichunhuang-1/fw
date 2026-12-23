// Container::Core: call connections: sending, forwarding and finishing a call, and its timeout. Its methods in the
// section "call connections", which container_core.hpp declares in this order.
#include "container_core.hpp"

namespace fw {

// ---- call connections ----

void Container::Core::complete(const std::shared_ptr<detail::CallRecord>& r, CallStatus s, AnyMsg response,
                               std::string error) {
    if (current) {
        current->replies.push_back({r, s, std::move(response), std::move(error)});
        return;
    }
    finish_call(r, s, std::move(response), std::move(error));
}

void Container::Core::deliver_reply(BlockRt& b, std::size_t k, detail::ReplyAny reply) {
    const Time stamp = reply.request.stamp;  // the reply inherits the request's stamp
    AnyMsg m{type_id<detail::ReplyAny>(), stamp, nullptr, std::make_shared<detail::ReplyAny>(std::move(reply))};
    deliver_and_post(TargetRt{&b, b.n_in + k}, std::move(m));
}

// external: a call for an external ROS client (ros_service_in), answered through it instead of a reply queue
void Container::Core::send_call(BlockRt& b, std::size_t k, AnyMsg request, RosCallDone external) {
    CallRt& cr = b.calls[k];
    const auto& cd = b.desc->calls[k];
    cr.sent.add();
    auto answer_now = [&](CallStatus s, std::string error) {
        if (external) external(s, {}, std::move(error));
        else deliver_reply(b, k, {std::move(request), {}, s, std::move(error), b.inst_gen.load()});
    };
    const auto& target = model.call_target[b.index][k];
    if (!target) {
        cr.unavailable.add();
        answer_now(CallStatus::unavailable, "no provider is connected");
        return;
    }
    bool busy = false;
    {
        std::lock_guard<std::mutex> lk(b.mu);
        if (cr.inflight >= cd.max_inflight) busy = true;
        else ++cr.inflight;
    }
    if (busy) {
        cr.busy.add();
        answer_now(CallStatus::busy, "MAX_INFLIGHT(" + std::to_string(cd.max_inflight) + ") reached");
        return;
    }
    auto r = std::make_shared<detail::CallRecord>();
    r->request = request;
    r->external = std::move(external);
    r->sink = std::weak_ptr<detail::CallSink>(shared_from_this());
    r->caller_block = b.index;
    r->caller_gen = b.inst_gen.load();
    r->call_port = k;
    r->provider_block = target->block;
    r->serve_port = target->port;
    r->generation = generation;
    r->deadline = Steady::now() + cd.timeout;  // real time: it guards against an unresponsive provider
    {
        std::lock_guard<std::mutex> lk(calls_mu);
        pending.emplace(r->deadline, r);
    }
    {
        std::lock_guard<std::mutex> lk(timer_mu);
        timer_kick = true;
    }
    timer_cv.notify_all();
    BlockRt& p = *blocks[target->block];
    if (p.desc->kind == BlockKind::ros_service_out) return forward_call(p, r);
    AnyMsg req{type_id<detail::RequestAny>(), request.stamp, nullptr,
               std::make_shared<detail::RequestAny>(detail::RequestAny{std::move(request), r})};
    deliver_and_post(TargetRt{&p, p.n_in + p.desc->calls.size() + target->port}, std::move(req));
}

// A call to a ros_service_out: the external service holds it from now on, like a provider that took the
// request, so the box is not quiescent until it ends
void Container::Core::forward_call(BlockRt& p, const std::shared_ptr<detail::CallRecord>& r) {
    r->state = detail::CallRecord::State::held;
    {
        std::lock_guard<std::mutex> lk(p.mu);
        ++p.held[0];
    }
    outstanding.fetch_add(1);
    p.srv_requests.add();
    const std::size_t i = *model.srv_of[p.index];
    const std::string service = model.srv_out[i].service;
    std::weak_ptr<Core> weak = shared_from_this();
    BlockRt* pb = &p;
    const std::uint64_t gen = generation;
    RosCallDone done = [weak, r, pb, gen, service](CallStatus s, AnyMsg response, std::string error) {
        auto self = weak.lock();
        if (!self) return;
        {
            std::shared_lock<std::shared_timed_mutex> lk(self->blocks_mu);
            if (self->generation != gen) return;
            if (s == CallStatus::unavailable) {
                pb->srv_unavailable.add();
                self->set_health(*pb, HealthSource::ros, Health::degraded,
                                 "external service " + service + " is not available");
            } else {
                self->set_health(*pb, HealthSource::ros, Health::ok, {});
            }
        }
        self->complete(r, s, std::move(response), std::move(error));  // deferred if inside a handler
    };
    if (!ros_call) {
        done(CallStatus::unavailable, {}, "the box does not run through the ROS boundary");
        return;
    }
    auto cancel = ros_call(i, r->request, done);
    bool ended;
    {
        // finish_call takes the cancel after marking the call done: whoever comes second calls it
        std::lock_guard<std::mutex> lk(r->cancel_mu);
        ended = r->state.load() == detail::CallRecord::State::done;
        if (!ended) r->cancel = std::move(cancel);
    }
    if (ended && cancel) cancel();
}

// Completes a call exactly once; a second completion is a late reply.
void Container::Core::finish_call(const std::shared_ptr<detail::CallRecord>& r, CallStatus s, AnyMsg response,
                                  std::string error) {
    if (r->generation != generation) return;  // a call of a previous run
    std::shared_lock<std::shared_timed_mutex> lk(blocks_mu);
    if (r->generation != generation) return;
    BlockRt& b = *blocks[r->caller_block];
    CallRt& cr = b.calls[r->call_port];
    const detail::CallRecord::State was = r->state.exchange(detail::CallRecord::State::done);
    if (was == detail::CallRecord::State::done) {
        if (s != CallStatus::timeout) cr.late.add();
        return;
    }
    {
        std::lock_guard<std::mutex> clk(calls_mu);
        auto range = pending.equal_range(r->deadline);
        for (auto it = range.first; it != range.second; ++it)
            if (it->second == r) {
                pending.erase(it);
                break;
            }
    }
    switch (s) {
        case CallStatus::ok: cr.ok.add(); break;
        case CallStatus::failed: cr.failed.add(); break;
        case CallStatus::timeout: cr.timeouts.add(); break;
        case CallStatus::abandoned: cr.abandoned.add(); break;
        default: break;
    }
    EosFlux flux(*this);
    {
        std::lock_guard<std::mutex> blk(b.mu);
        --cr.inflight;
        ++cr.in_transit;
    }
    if (s == CallStatus::timeout || s == CallStatus::abandoned) {  // a forwarded ROS request is no longer awaited
        std::function<void()> cancel;
        {
            std::lock_guard<std::mutex> clk(r->cancel_mu);
            cancel = std::move(r->cancel);
        }
        if (cancel) cancel();
    }
    if (r->external) r->external(s, std::move(response), std::move(error));
    else if (r->caller_gen != b.inst_gen.load()) cr.orphaned.add();  // the caller was restarted
    else deliver_reply(b, r->call_port, {r->request, std::move(response), s, std::move(error), r->caller_gen});
    {
        std::lock_guard<std::mutex> blk(b.mu);
        --cr.in_transit;
    }
    BlockRt* provider = r->provider_block < blocks.size() ? blocks[r->provider_block].get() : nullptr;
    if (was == detail::CallRecord::State::held && provider) {
        std::lock_guard<std::mutex> plk(provider->mu);
        if (r->serve_port < provider->held.size() && provider->held[r->serve_port] > 0) --provider->held[r->serve_port];
    }
    // The caller's and the provider's EOS may wait for this call
    if (provider) eos_eval_at({&b, provider});
    else eos_eval_at({&b});
    if (eos_check) eos_check_now("a call ended", &b, 1);
    flux.end();
    if (was == detail::CallRecord::State::held)
        finished_one();  // releases the provider's hold, after the reply was claimed
}

void Container::Core::expire_calls(SteadyTime now) {
    std::vector<std::shared_ptr<detail::CallRecord>> expired;
    {
        std::lock_guard<std::mutex> lk(calls_mu);
        for (auto it = pending.begin(); it != pending.end() && it->first <= now; ++it) expired.push_back(it->second);
    }
    for (auto& r : expired) {
        const auto& cd = blocks[r->caller_block]->desc->calls[r->call_port];
        finish_call(r, CallStatus::timeout, {},
                    "no reply within " +
                        std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(cd.timeout).count()) +
                        " ms");
    }
}

// One source of a block's health; each source is set and cleared only by itself. Not with b.mu held: a
// block entering error may schedule its restart, which takes it.
void Container::Core::set_health(BlockRt& b, HealthSource src, Health h, std::string message) {
    Health before, after;
    {
        std::lock_guard<std::mutex> lk(b.health_write_mu);
        const auto* cur = b.health.load();
        BlockRt::HealthSnap next = cur ? *cur : BlockRt::HealthSnap{};
        const auto i = static_cast<std::size_t>(src);
        if (next.level[i] == h && next.message[i] == message) return;
        before = next.level[next.worst()];
        next.level[i] = h;
        next.message[i] = std::move(message);
        after = next.level[next.worst()];
        b.health_snaps.push_back(std::make_unique<BlockRt::HealthSnap>(std::move(next)));
        b.health.store(b.health_snaps.back().get());
        // A reader that started before the store may still copy an older snapshot: free them only when none
        // is reading (a reader that starts after this check loads the new one)
        if (b.health_readers.load() == 0) b.health_snaps.erase(b.health_snaps.begin(), b.health_snaps.end() - 1);
    }
    const auto snap = b.read_health();
    const auto& msg = snap.message[static_cast<std::size_t>(src)];
    emit(h == Health::error      ? Severity::error
         : h == Health::degraded ? Severity::warning
                                 : Severity::info,
         "block '" + b.name + "' reports " + to_string(h) +
             (src == HealthSource::report ? std::string() : std::string(" (") + to_string(src) + ")") +
             (msg.empty() ? "" : ": " + msg));
    if (health_changed) health_changed();
    if (after == Health::error && before != Health::error) on_block_error(b);
}

}  // namespace fw
