// fw::testing: the fake contexts record what a block does, and refuse what a box refuses

#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <functional>
#include <thread>

#include "check.hpp"
#include "fw/testing.hpp"

using namespace std::chrono_literals;
namespace ft = fw::testing;

namespace {

struct Limits {
    int count = 3;
};

struct Add {
    struct Request {
        int a = 0, b = 0;
    };
    struct Response {
        int sum = 0;
    };
};

// A finite driver, one that runs until it is stopped, one that does not sleep, one that waits for its hardware, and one
// whose hardware has threads of its own
void counter(fw::DriverContext& ctx) {
    const int n = ctx.params<Limits>()->count;
    for (int k = 0; k < n; ++k) {
        ctx.emit("n", k, fw::Time{k});
        if (!ctx.sleep_period(10ms)) return;
    }
    ctx.eos();
}
void ticker(fw::DriverContext& ctx) {
    while (ctx.sleep_period(100ms)) ctx.emit("n", 1, fw::Time{});
    ctx.emit("n", 2, fw::Time{});  // stopped: a box sends nothing any more
    ctx.eos();                     // and this is not the end of its data
}
void spinner(fw::DriverContext& ctx) {
    while (ctx.ok()) {}
}
std::function<std::optional<int>()> lens;  // the next frame, or none when the wait for it timed out
void camera(fw::DriverContext& ctx) {
    while (ctx.ok())
        if (const auto frame = lens()) ctx.emit("n", *frame, fw::Time{});
}
void callbacks(fw::DriverContext& ctx) {
    std::vector<std::thread> sdk;
    for (int t = 0; t < 4; ++t)
        sdk.emplace_back([&ctx] {
            for (int k = 0; k < 500; ++k) ctx.emit("n", k, fw::Time{});
        });
    for (int k = 0; k < 500; ++k) ctx.sleep_period(1ms);
    for (auto& t : sdk) t.join();
}

class Caller {
public:
    void on_x(fw::Context& ctx, const int& x) { ctx.call("add", Add::Request{x, 1}); }
    void on_y(fw::Context& ctx, const int& y) {
        if (y < 0) ctx.call("add", Add::Request{});  // not in its USES
        ctx.report(fw::Health::degraded, "y");
    }
    void on_sum(const fw::Reply<Add>& r) { last = r.ok() ? r.response().sum : -1; }
    int last = 0;
};

class Adder {
public:
    void serve(const Add::Request& q, fw::Responder<Add> res) {
        if (q.a < 0) return res.fail("negative");
        if (q.a == 0) held.emplace(std::move(res));
        else res.reply({q.a + q.b});
    }
    std::optional<fw::Responder<Add>> held;
};

class Gauge {
public:
    void read(fw::ReadContext& ctx) {
        ctx.emit("v", 0.5 * ++reads, ctx.now());
        if (reads == 2) ctx.eos();
        if (reads == 7) ctx.emit("v", 0.0, ctx.now());
        ctx.report(fw::Health::ok, "read");
    }
    int reads = 0;
};

class Notes {
public:
    void configure(fw::PluginContext& ctx) {
        ctx.emit("text", ctx.params<Limits>()->count);
        later = ctx.keep();
    }
    void on_n(fw::PluginContext& ctx, const int& n) {
        std::ofstream(ctx.path(), std::ios::app) << n << "\n";
        ctx.wrote(2);
        if (n < 0) ctx.warn("negative");
    }
    std::shared_ptr<fw::PluginContext> later;
};

template <class E, class F>
std::string thrown(F&& f) {
    try {
        f();
    } catch (const E& e) { return e.what(); }
    return {};
}
bool has(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }

}  // namespace

FW_PARAMS(Limits, FIELD(count));
FW_REGISTER_TYPE(Add::Request, "test/Add_Request")
FW_REGISTER_TYPE(Add::Response, "test/Add_Response")
FW_REGISTER_DRIVER(counter, PARAMS(Limits), OUTPUTS(("n", int)));
FW_REGISTER_DRIVER(ticker, OUTPUTS(("n", int)));
FW_REGISTER_DRIVER(spinner, OUTPUTS(("n", int)));
FW_REGISTER_DRIVER(camera, OUTPUTS(("n", int)));
FW_REGISTER_DRIVER(callbacks, OUTPUTS(("n", int)));
FW_REGISTER_ALGORITHM_CLASS(Caller, OPTIONS(THREADS(4)), ON(("x", int, trigger), &Caller::on_x, USES("add")),
                            ON(("y", int, trigger), &Caller::on_y), CALLS(("add", Add), &Caller::on_sum));
FW_REGISTER_ALGORITHM_CLASS(Adder, SERVES(("add", Add), &Adder::serve));
FW_REGISTER_DEVICE(Gauge, OUTPUTS(("v", double)), ON_READ(&Gauge::read), PERIOD(10ms));
FW_REGISTER_FS_PLUGIN(Notes, PREFIX("notes"), PARAMS(Limits), OUTPUTS(("text", int)),
                      ON(("n", int, trigger, QUEUE(8, drop_newest)), &Notes::on_n), ON_CONFIGURE(&Notes::configure));

TEST_CASE(driver_runs_to_its_end_without_waiting) {
    ft::FakeDriverContext ctx("counter");
    ctx.set_params(Limits{1000});
    const auto before = std::chrono::steady_clock::now();
    counter(ctx);
    CHECK(std::chrono::steady_clock::now() - before < 5s);  // 10 s of its own time
    const auto n = ctx.sent<int>("n");
    CHECK(n.size() == 1000 && *n[7] == 7 && n[7].stamp().ns == 7);
    CHECK(ctx.ended() && ctx.elapsed() == 10s);
    CHECK(has(thrown<std::logic_error>([&] { ctx.emit("n", 1, fw::Time{}); }), "emitted after ctx.eos()"));
}

TEST_CASE(driver_is_stopped) {
    ft::FakeDriverContext ctx("ticker");
    ctx.stop_at(1s);
    ticker(ctx);
    CHECK(ctx.sent<int>("n").size() == 9);  // at 1 s it is stopped
    CHECK(!ctx.ok() && !ctx.ended() && ctx.elapsed() == 1s);
}

TEST_CASE(driver_is_stopped_by_its_hardware) {
    ft::FakeDriverContext ctx("camera");
    int left = 3;
    lens = [&]() -> std::optional<int> {
        if (left > 0) return left--;
        ctx.stop();
        return std::nullopt;
    };
    camera(ctx);
    CHECK(ctx.sent<int>("n").size() == 3 && !ctx.ok() && !ctx.ended());
    ctx.stop_at(2s);
    ctx.stop();  // now, which is before that
    CHECK(!ctx.sleep_for(1s) && ctx.elapsed() == 0s);
}

TEST_CASE(driver_sends_from_its_own_threads) {
    ft::FakeDriverContext ctx("callbacks");
    callbacks(ctx);
    CHECK(ctx.sent<int>("n").size() == 2000 && ctx.elapsed() == 500ms);
}

TEST_CASE(driver_mistakes) {
    ft::FakeDriverContext ctx("counter");
    CHECK(has(thrown<std::logic_error>([&] { counter(ctx); }), "set_params() first"));
    CHECK(has(thrown<std::invalid_argument>([&] { ctx.set_params(1.5); }), "no PARAMS"));
    CHECK(has(thrown<std::invalid_argument>([&] { ctx.emit("m", 1, fw::Time{}); }), "no output port 'm'"));
    CHECK(has(thrown<std::invalid_argument>([&] { ctx.emit("n", 1.5, fw::Time{}); }), "declared as"));
    CHECK(has(thrown<std::invalid_argument>([&] { ctx.sent<double>("n"); }), "not fw/float64"));
    CHECK(has(thrown<std::invalid_argument>([&] { ctx.sent<int>("m"); }), "no output 'm'"));
    ft::FakeDriverContext still("spinner");
    CHECK(has(thrown<std::logic_error>([&] { spinner(still); }), "its time never moves"));
    const auto unknown = thrown<std::invalid_argument>([] { ft::FakeDriverContext c("nobody"); });
    CHECK(has(unknown, "include its .cpp") && has(unknown, "counter"));
    CHECK(has(thrown<std::invalid_argument>([] { ft::FakeDriverContext c("Gauge"); }), "is no driver"));
}

TEST_CASE(calls_and_replies) {
    Caller block;
    ft::FakeContext ctx("Caller", "on_x");
    block.on_x(ctx, 4);
    const auto asked = ctx.called<Add::Request>("add");
    CHECK(asked.size() == 1 && asked[0]->a == 4);
    block.on_sum(ft::FakeReply<Add>({4, 1}, Add::Response{5}));
    CHECK(block.last == 5);
    block.on_sum(ft::FakeReply<Add>({4, 1}, fw::CallStatus::timeout));
    CHECK(block.last == -1);

    ft::FakeContext other("Caller", "on_y");
    block.on_y(other, 1);
    CHECK(other.reports().size() == 1 && other.reports()[0].health == fw::Health::degraded);
    CHECK(has(thrown<std::logic_error>([&] { block.on_y(other, -1); }), "without listing it in its USES"));
    CHECK(has(thrown<std::invalid_argument>([] { ft::FakeContext c("Caller", "on_z"); }), "no handler 'on_z'"));

    CHECK(ctx.exceptions().total == 0);
    ctx.set_exceptions({7, 2});
    CHECK(ctx.exceptions().total == 7 && ctx.exceptions().recent == 2);
}

TEST_CASE(requests) {
    Adder block;
    ft::FakeRequest<Add> now({2, 3}), bad({-1, 0}), later({0, 9});
    block.serve(now.request(), now.responder());
    CHECK(now.status() == fw::CallStatus::ok && now.response().sum == 5);
    block.serve(bad.request(), bad.responder());
    CHECK(bad.status() == fw::CallStatus::failed && bad.error() == "negative");
    block.serve(later.request(), later.responder());
    CHECK(!later.status());
    block.held->reply({9});
    CHECK(later.response().sum == 9);
}

TEST_CASE(parallel_for) {
    ft::FakeContext ctx("Caller");
    std::vector<int> seen(10);
    std::size_t chunks = 0;
    fw::parallel_for(ctx, 0, 10, [&](std::size_t i) { ++seen[i]; });
    ctx.parallel_chunks(0, 10, 0, [&](std::size_t, std::size_t) { ++chunks; });
    CHECK(seen == std::vector<int>(10, 1) && chunks == 4);  // 3, 3, 3, 1
    const auto why = thrown<std::logic_error>(
        [&] { fw::parallel_for(ctx, 0, 2, [&](std::size_t) { ctx.call("add", Add::Request{}); }); });
    CHECK(has(why, "inside fw::parallel_for"));
    ctx.call("add", Add::Request{});  // after it, as before
    CHECK(ctx.called<Add::Request>("add").size() == 1);
}

TEST_CASE(device_reads) {
    Gauge block;
    ft::FakeReadContext ctx("Gauge", fw::Time{100});
    block.read(ctx);
    CHECK(has(thrown<std::logic_error>([&] { ctx.emit("v", 1.0, ctx.now()); }), "twice in one read"));
    ctx.next_read(fw::Time{200});
    block.read(ctx);
    const auto v = ctx.sent<double>("v");
    CHECK(v.size() == 2 && *v[1] == 1.0 && v[1].stamp().ns == 200);
    CHECK(ctx.ended() && ctx.reports().size() == 2);
    CHECK(has(thrown<std::logic_error>([&] { ctx.next_read(fw::Time{300}); }), "not read again"));
    ctx.set_exceptions({3, 1});
    CHECK(ctx.exceptions().total == 3 && ctx.exceptions().recent == 1);
}

TEST_CASE(plugin_reads_and_writes) {
    const auto file = std::filesystem::temp_directory_path() / ("fw_testing_" + std::to_string(::getpid()) + ".txt");
    Notes block;
    ft::FakePluginContext ctx("Notes", file.string());
    CHECK(ctx.uri() == "notes://" + file.filename().string());
    CHECK(has(thrown<std::logic_error>([&] { block.configure(ctx); }), "set_params() first"));
    ctx.set_params(Limits{6});
    ctx.set_now(fw::Time{42});
    block.configure(ctx);
    block.on_n(ctx, 1);
    block.on_n(ctx, -1);
    std::thread([&] { block.later->emit("text", 7); }).join();  // the plugin's own thread, with what keep() gave
    const auto text = ctx.sent<int>("text");
    CHECK(text.size() == 2 && *text[0] == 6 && text[0].stamp().ns == 42 && *text[1] == 7);
    CHECK(ctx.bytes_written() == 4 && ctx.warnings() == std::vector<std::string>{"negative"});
    CHECK(std::filesystem::file_size(file) == 5);
    ctx.set_exceptions({2, 2});
    CHECK(block.later->exceptions().total == 2);  // what keep() gave has it too
    CHECK(has(thrown<std::logic_error>([&] { ctx.target(); }), "set_target() first"));
    std::filesystem::remove(file);

    // What fw does with the file it writes, without fw
    const auto content = [&] {
        std::ifstream in(file);
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    std::ofstream(file) << "old";
    ft::FakePluginContext out("Notes", file.string());
    out.output() << "new" << 1;
    CHECK(content() == "old" && out.bytes_written() == 4);
    out.output() << 2;
    out.end_output();
    CHECK(content() == "new12" && out.bytes_written() == 5 && out.reports().empty());
    CHECK(has(thrown<std::logic_error>([&] { out.output() << 3; }), "after the end"));
    out.write_file("whole");
    CHECK(content() == "whole" && out.bytes_written() == 10);
    CHECK(has(thrown<std::logic_error>([&] { out.keep()->output(); }), "its own threads"));
    ft::FakePluginContext broken("Notes", file.string() + "/none/x");
    CHECK(has(thrown<std::runtime_error>([&] { broken.output(); }), "cannot create"));
    CHECK(has(thrown<std::runtime_error>([&] { broken.write_file("x"); }), "cannot create"));
    std::filesystem::remove(file);
}

int main() { return fwtest::run_all(); }
