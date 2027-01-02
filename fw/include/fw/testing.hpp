#pragma once

// Stand-ins for the contexts that fw gives a block, so that a test calls the block's functions without a graph.
// For tests only: a test made by fw_add_test() has this header and its library, a block library cannot.
//
//   fw_add_test(test_sine tests/test_sine.cpp)                     # CMakeLists.txt, after fw_add_blocks()
//
//   #include "drivers/sine/sine.cpp"                               // tests/test_sine.cpp: the block, as it is
//   #include "fw/testing.hpp"
//   TEST(Sine, sends_ten) {
//       fw::testing::FakeDriverContext ctx("sine");                // its registered name: its ports are known
//       ctx.set_params(SineParams{10});
//       sine(ctx);
//       EXPECT_EQ(ctx.sent<double>("y").size(), 10u);
//       EXPECT_TRUE(ctx.ended());
//   }
//
// They refuse what fw refuses, with the same exception: a port the block does not declare, another type, a call
// missing from the handler's USES, a value after eos(). Time does not pass by itself: sleep_for and sleep_period
// return at once and move the context's own time.

#ifndef FW_TESTING
#error "fw/testing.hpp is for tests only: build the test with fw_add_test(), and do not include it in a block"
#endif

#include <chrono>
#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "fw/fw.hpp"

namespace fw::testing {

// The registered block of this name; throws when the test does not include its .cpp
const BlockDescriptor& block(const std::string& name);

struct Report {
    Health health;
    std::string message;
};

namespace detail {
// What a context sent, by output. Safe from several threads: a plugin's own threads send too
class Sent {
public:
    explicit Sent(const BlockDescriptor& b) : block_(b), by_output_(b.outputs.size()) {}
    void add(std::size_t output, AnyMsg m);
    std::vector<AnyMsg> of(std::string_view port, TypeId type) const;
    template <class T>
    std::vector<Msg<T>> as(std::string_view port) const {
        std::vector<Msg<T>> out;
        for (auto& m : of(port, type_id<T>())) out.push_back(Msg<T>::from_any(std::move(m)));
        return out;
    }

private:
    const BlockDescriptor& block_;
    mutable std::mutex mu_;
    std::vector<std::vector<AnyMsg>> by_output_;
};
// Throws unless the block has an input of this type
void check_params(const BlockDescriptor& b, TypeId type);
}  // namespace detail

// The fw::Context of an algorithm's handler
class FakeContext final : public Context {
public:
    // handler: the method the test calls ("on_gnss"); its USES then decides what it may call, as in a graph. Without
    // it, any CALLS port of the block
    explicit FakeContext(const std::string& block_name, const std::string& handler = {});

    // The requests it sent on a CALLS port, in order
    template <class Req>
    std::vector<Msg<Req>> called(std::string_view port) const {
        std::vector<Msg<Req>> out;
        for (const auto& m : requests(port, type_id<Req>())) out.push_back(Msg<Req>::from_any(m));
        return out;
    }
    const std::vector<Report>& reports() const { return reports_; }
    void set_exceptions(ExceptionCount n) { exceptions_ = n; }  // what ctx.exceptions() gives; 0 without it

    void report(Health h, std::string message) override { reports_.push_back({h, std::move(message)}); }
    ExceptionCount exceptions() const override { return exceptions_; }
    std::size_t threads() const override { return block_.options.threads; }
    // In the ranges fw would give the block's threads, one after the other on this thread
    void parallel_chunks(std::size_t begin, std::size_t end, std::size_t grain,
                         const std::function<void(std::size_t, std::size_t)>& chunk) override;

protected:
    void call_any(std::string_view port, TypeId type, std::shared_ptr<void> payload) override;

private:
    std::size_t call_port(std::string_view port, TypeId type) const;
    std::vector<AnyMsg> requests(std::string_view port, TypeId type) const;

    const BlockDescriptor& block_;
    const HandlerDesc* handler_ = nullptr;
    bool in_parallel_ = false;
    std::vector<std::vector<AnyMsg>> calls_;
    std::vector<Report> reports_;
    ExceptionCount exceptions_;
};

// The fw::DriverContext of a driver. Its time starts at 0 and moves only when the driver sleeps. Safe from several
// threads: a driver may send from its hardware's own
class FakeDriverContext final : public DriverContext {
public:
    explicit FakeDriverContext(const std::string& block_name);

    // The box stops the driver at this time: ok() is then false, and it sends nothing any more. For a driver that runs
    // until it is stopped; without it the box stops after an hour of its time
    void stop_at(Duration t);
    // The same, now. For a driver that waits for its hardware and not in ctx, so that its time does not move: the
    // test's stand-in for the hardware calls it when it has nothing more to give
    void stop();
    template <class T>
    void set_params(T value) {
        testing::detail::check_params(block_, type_id<T>());
        params_ = make_msg(std::move(value), Time{}).any();
    }

    // What it emitted on an output, in order
    template <class T>
    std::vector<Msg<T>> sent(std::string_view port) const {
        return sent_.as<T>(port);
    }
    bool ended() const;        // it called eos()
    Duration elapsed() const;  // its own time now

    bool ok() const override;
    bool sleep_for(Duration d) override;
    bool sleep_period(Duration period) override;
    void eos() override;
    const BlockDescriptor& descriptor() const override { return block_; }

protected:
    void emit_any(std::size_t output, AnyMsg msg) override;
    AnyMsg params_any() const override;

private:
    bool running() const;  // mu_ held, as in sleep()
    bool sleep(Duration d);

    const BlockDescriptor& block_;
    testing::detail::Sent sent_;
    AnyMsg params_;
    mutable std::mutex mu_;  // what follows
    Duration elapsed_{}, due_{}, stop_at_ = std::chrono::hours(1);
    mutable std::size_t awake_ = 0;  // ok() asked and values sent since it last slept
    bool due_set_ = false, ended_ = false;
};

namespace detail {
struct ReadState {
    explicit ReadState(const std::string& block_name);
    const BlockDescriptor& desc;
    FakeContext health;
    Invocation inv;
    Sent sent;
};
}  // namespace detail

// The fw::ReadContext of a device's ON_READ: one read. next_read() starts another
class FakeReadContext final : private detail::ReadState, public ReadContext {
public:
    // now: when this read was due, which ctx.now() gives
    explicit FakeReadContext(const std::string& block_name, Time now = {});
    void next_read(Time now);

    // What it emitted on an output in all its reads, in order
    template <class T>
    std::vector<Msg<T>> sent(std::string_view port) {
        collect();
        return detail::ReadState::sent.as<T>(port);
    }
    bool ended() const { return inv.eos; }  // it called eos()
    const std::vector<Report>& reports() const { return health.reports(); }
    void set_exceptions(ExceptionCount n) { health.set_exceptions(n); }

private:
    void collect();
};

// The fw::PluginContext of a filesystem plugin, for a file of the test's own
class FakePluginContext final : public PluginContext {
public:
    // block_name: the plugin's class as registered; path: the file ctx.path() gives
    FakePluginContext(const std::string& block_name, std::string path);

    void set_uri(std::string uri);  // without it, <prefix>://<the file's name>
    void set_fragment(std::string fragment);
    void set_root(std::string root);  // without it, the file's folder
    void set_now(Time now);
    void set_target(InputPortDesc target);
    void set_source(std::size_t input, Source source);
    void set_exceptions(ExceptionCount n);
    template <class T>
    void set_params(T value) {
        testing::detail::check_params(descriptor(), type_id<T>());
        set_params_any(make_msg(std::move(value), Time{}).any());
    }

    // What it emitted on an output, in order
    template <class T>
    std::vector<Msg<T>> sent(std::string_view port) const {
        return sent_().template as<T>(port);
    }
    std::vector<Report> reports() const;
    std::vector<std::string> warnings() const;
    std::size_t bytes_written() const;  // what it wrote to output() and write_file(), and the sum of wrote()
    // What fw does once ON_EOS, or ON_CLEANUP, has returned: the file written to output() gets its name. A file that is
    // not complete is reported, as in a graph
    void end_output();

    const std::string& uri() const override;
    const std::string& path() const override;
    const std::string& fragment() const override;
    const BlockDescriptor& descriptor() const override;
    const InputPortDesc& target() const override;
    const std::string& root() const override;
    void report(Health h, std::string message) override;
    ExceptionCount exceptions() const override;
    std::ostream& output() override;
    void write_file(std::string_view content) override;
    void wrote(std::size_t bytes) override;
    Source source(std::size_t input) const override;
    Time now() const override;
    void warn(const std::string& message) override;
    std::shared_ptr<PluginContext> keep() const override;

protected:
    void emit_any(std::size_t output, std::shared_ptr<const void> payload) override;
    AnyMsg params_any() const override;

private:
    struct State;
    explicit FakePluginContext(std::shared_ptr<State> s) : s_(std::move(s)), kept_(true) {}
    void in_callback(const char* what) const;
    const detail::Sent& sent_() const;
    void set_params_any(AnyMsg m);
    std::shared_ptr<State> s_;  // shared with what keep() gave
    bool kept_ = false;
};

// The reply a handler of a CALLS port gets: FakeReply<Srv>(request, response), or how the call failed
template <class Srv>
class FakeReply {
public:
    using Request = typename Srv::Request;
    using Response = typename Srv::Response;
    FakeReply(Request request, Response response) {
        r_.request = make_msg(std::move(request), Time{}).any();
        r_.response = make_msg(std::move(response), Time{}).any();
    }
    FakeReply(Request request, CallStatus status, std::string error = {}) {
        r_.request = make_msg(std::move(request), Time{}).any();
        r_.status = status;
        r_.error = std::move(error);
    }
    operator Reply<Srv>() const { return Reply<Srv>(&r_); }  // NOLINT: passed where the handler takes the Reply

private:
    fw::detail::ReplyAny r_;
};

// A request to a SERVES handler, and what the handler answered: now, later, or never
template <class Srv>
class FakeRequest {
public:
    using Request = typename Srv::Request;
    using Response = typename Srv::Response;
    explicit FakeRequest(Request request) : sink_(std::make_shared<Sink>()) {
        record_ = std::make_shared<fw::detail::CallRecord>();
        record_->request = make_msg(std::move(request), Time{}).any();
        record_->sink = sink_;
    }
    const Request& request() const { return *static_cast<const Request*>(record_->request.data.get()); }
    Responder<Srv> responder() { return Responder<Srv>(record_); }  // the handler's second argument, once

    std::optional<CallStatus> status() const { return sink_->status; }  // empty: not answered yet
    const std::string& error() const { return sink_->error; }
    const Response& response() const {
        if (sink_->status != CallStatus::ok) throw std::logic_error("fw::testing: the request has no response");
        return *static_cast<const Response*>(sink_->response.data.get());
    }

private:
    struct Sink final : fw::detail::CallSink {
        void complete(const std::shared_ptr<fw::detail::CallRecord>&, CallStatus s, AnyMsg m, std::string e) override {
            status = s;
            response = std::move(m);
            error = std::move(e);
        }
        std::optional<CallStatus> status;
        AnyMsg response;
        std::string error;
    };
    std::shared_ptr<Sink> sink_;
    std::shared_ptr<fw::detail::CallRecord> record_;
};

}  // namespace fw::testing
