#pragma once

// Call connections and the handler context.
//
//   FW_REGISTER_ALGORITHM_CLASS(PoseInit,
//       ON(("gnss", NavSatFix, trigger), &PoseInit::on_gnss, USES("align")),   // ctx.call("align", req)
//       CALLS(("align", NdtAlign, MAX_INFLIGHT(1), TIMEOUT(2s)), &PoseInit::on_align));
//   FW_REGISTER_ALGORITHM_CLASS(NdtMatcher, SERVES(("align", NdtAlign), &NdtMatcher::serve), ...);
//
//   void PoseInit::on_gnss(fw::Context& ctx, const NavSatFix& fix) { ctx.call("align", make_request(fix)); }
//   void PoseInit::on_align(const fw::Reply<NdtAlign>& r);              // r.ok(), r.request(), r.response()
//   void NdtMatcher::serve(const NdtAlign::Request& req, fw::Responder<NdtAlign> res);  // reply now or later
//
// A service type Srv is any type with nested Request and Response types (ROS .srv types qualify).
// Every call gets exactly one reply: ok, or one of timeout / unavailable / busy / abandoned, or failed when
// the provider calls res.fail(...).

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "fw/msg.hpp"
#include "fw/type_id.hpp"

namespace fw {

enum class CallStatus { ok, failed, timeout, unavailable, busy, abandoned };
enum class Health { ok, degraded, error };

const char* to_string(CallStatus s);

namespace detail {

struct CallRecord;

// Implemented by the container: completes a call exactly once
class CallSink {
public:
    virtual ~CallSink() = default;
    virtual void complete(const std::shared_ptr<CallRecord>& r, CallStatus s, AnyMsg response, std::string error) = 0;
};

struct CallRecord {
    AnyMsg request;
    std::weak_ptr<CallSink> sink;
    // queued -> held (the provider took the request: in progress) -> done. One atomic, so a timeout and
    // the provider taking the request at the same moment agree on who releases the quiescence hold.
    enum class State { queued, held, done };
    std::atomic<State> state{State::queued};
    std::size_t caller_block = 0;
    std::size_t call_port = 0;
    std::uint64_t caller_gen = 0;    // the calling block's instance: a later instance does not get the reply
    std::size_t provider_block = 0;  // the provider (block, serve port): requests it holds delay its EOS
    std::size_t serve_port = 0;
    std::uint64_t generation = 0;
    std::chrono::steady_clock::time_point deadline;
    // A call made for an external ROS client (ros_service_in): the reply goes here instead of a reply queue
    std::function<void(CallStatus, AnyMsg, std::string)> external;
    // A call forwarded to an external ROS service (ros_service_out): forgets the pending ROS request once the
    // call ended without its reply (timeout, abandoned)
    std::mutex cancel_mu;
    std::function<void()> cancel;
};

inline void complete(const std::shared_ptr<CallRecord>& r, CallStatus s, AnyMsg response, std::string error) {
    if (auto sink = r->sink.lock()) sink->complete(r, s, std::move(response), std::move(error));
}

// Payloads of the internal reply / request queues
struct ReplyAny {
    AnyMsg request;
    AnyMsg response;
    CallStatus status = CallStatus::ok;
    std::string error;
    std::uint64_t caller_gen = 0;  // the instance that made the call
};

struct RequestAny {
    AnyMsg request;
    std::shared_ptr<CallRecord> record;
};

}  // namespace detail

template <class Srv>
class Reply {
public:
    using Request = typename Srv::Request;
    using Response = typename Srv::Response;

    explicit Reply(const detail::ReplyAny* r) : r_(r) {}

    bool ok() const { return r_->status == CallStatus::ok; }
    CallStatus status() const { return r_->status; }
    const std::string& error() const { return r_->error; }
    const Request& request() const { return *static_cast<const Request*>(r_->request.data.get()); }
    const Response& response() const {
        if (!ok()) throw std::logic_error(std::string("fw: no response, the call ended with ") + to_string(r_->status));
        return *static_cast<const Response*>(r_->response.data.get());
    }
    Time stamp() const { return r_->request.stamp; }

private:
    const detail::ReplyAny* r_;
};

// Answers one request; reply now, or keep it (move it into a member) and reply later. Dropping it without
// replying answers abandoned. Replies made inside a handler are sent when the handler returns.
template <class Srv>
class Responder {
public:
    using Request = typename Srv::Request;
    using Response = typename Srv::Response;

    explicit Responder(std::shared_ptr<detail::CallRecord> r) : r_(std::move(r)) {}
    Responder(Responder&& o) noexcept : r_(std::move(o.r_)) {}
    Responder& operator=(Responder&& o) noexcept {
        if (this != &o) {
            abandon();
            r_ = std::move(o.r_);
        }
        return *this;
    }
    Responder(const Responder&) = delete;
    Responder& operator=(const Responder&) = delete;
    ~Responder() { abandon(); }

    const Request& request() const { return *static_cast<const Request*>(r_->request.data.get()); }
    explicit operator bool() const { return r_ != nullptr; }

    void reply(Response response) {
        auto r = take();
        AnyMsg m{type_id<Response>(), r->request.stamp, nullptr, std::make_shared<Response>(std::move(response))};
        detail::complete(r, CallStatus::ok, std::move(m), {});
    }
    void fail(std::string error) { detail::complete(take(), CallStatus::failed, {}, std::move(error)); }

private:
    std::shared_ptr<detail::CallRecord> take() {
        if (!r_) throw std::logic_error("fw: this request was already answered");
        return std::move(r_);
    }
    void abandon() {
        if (r_)
            detail::complete(std::move(r_), CallStatus::abandoned, {},
                             "the provider dropped the request without replying");
    }

    std::shared_ptr<detail::CallRecord> r_;
};

// The exceptions a block's handlers have thrown (ctx.exceptions())
struct ExceptionCount {
    std::uint64_t total = 0;   // since this instance of the block was made: a restart (on_error) begins at 0
    std::uint64_t recent = 0;  // in the statistics window now running and the one before it; 0 once health is ok again
};

// Runtime interface of a handler: declare `fw::Context& ctx` as its first parameter to use it.
class Context {
public:
    virtual ~Context() = default;

    // Sends a request on a CALLS port listed in this handler's USES; it leaves when the handler returns.
    template <class Req>
    void call(std::string_view port, Req request) {
        call_any(port, type_id<Req>(), std::make_shared<Req>(std::move(request)));
    }

    // Reports the block's health
    virtual void report(Health h, std::string message) = 0;

    // What all the block's handlers have thrown, for a block that acts on it itself: reports error, starts over. fw
    // reports degraded by itself while there are recent ones. In a behavior tree: what the whole tree has thrown.
    virtual ExceptionCount exceptions() const = 0;

    // The block's thread budget (THREADS), for OpenMP / TBB and fw::parallel_for
    virtual std::size_t threads() const = 0;

    // Use fw::parallel_for(ctx, begin, end, fn) instead; this is its implementation: runs chunk(lo, hi) over [begin,
    // end) on the block's pool and this thread
    virtual void parallel_chunks(std::size_t begin, std::size_t end, std::size_t grain,
                                 const std::function<void(std::size_t, std::size_t)>& chunk) = 0;

protected:
    virtual void call_any(std::string_view port, TypeId type, std::shared_ptr<void> payload) = 0;
};

// Runs fn(i) for every i in [begin, end), on the block's THREADS budget: a pool of THREADS - 1 threads made on first
// use, and the calling thread. Returns when all are done; the first exception is rethrown here. Nested calls
// run sequentially. The body must not use ctx (call, report) or reply: those belong to the handler's own thread.
template <class F>
void parallel_for(Context& ctx, std::size_t begin, std::size_t end, F&& fn, std::size_t grain = 0) {
    if (end <= begin) return;
    ctx.parallel_chunks(begin, end, grain, [&fn](std::size_t lo, std::size_t hi) {
        for (std::size_t i = lo; i < hi; ++i) fn(i);
    });
}

}  // namespace fw

FW_REGISTER_TYPE(fw::detail::ReplyAny, "fw/internal/Reply")
FW_REGISTER_TYPE(fw::detail::RequestAny, "fw/internal/Request")
