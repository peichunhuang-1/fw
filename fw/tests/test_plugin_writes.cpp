// Filesystem plugins with write ports: connections into a URI, the plugin's writer thread (never a
// worker, arrival order, exclusive with its lifecycle), the queue set on the connection, drops make it degraded,
// EOS waits for the writes and ON_EOS, write statistics, load-time errors
#include <atomic>
#include <chrono>
#include <filesystem>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

#include "box_test.hpp"
#include "check.hpp"
#include "fw/fw.hpp"

using namespace std::chrono_literals;

namespace {

using fwtest::wait_until;

std::mutex mu;
std::vector<std::string> seen;
std::set<std::thread::id> writer_threads, worker_threads;
std::atomic<int> slow_ms{0};
std::atomic<bool> in_callback{false}, overlap{false};
void note(std::string s) {
    std::lock_guard<std::mutex> lk(mu);
    seen.push_back(std::move(s));
}
std::vector<std::string> notes() {
    std::lock_guard<std::mutex> lk(mu);
    return seen;
}
void clear() {
    std::lock_guard<std::mutex> lk(mu);
    seen.clear();
    writer_threads.clear();
    worker_threads.clear();
}
struct Exclusive {  // the plugin's callbacks never overlap
    Exclusive() {
        if (in_callback.exchange(true)) overlap = true;
    }
    ~Exclusive() { in_callback = false; }
};

// A writer plugin: rec://<file> takes ints and strings
struct Recorder {
    void on_x(fw::PluginContext& ctx, const int& x) {
        Exclusive ex;
        {
            std::lock_guard<std::mutex> lk(mu);
            writer_threads.insert(std::this_thread::get_id());
        }
        if (const int ms = slow_ms.load()) std::this_thread::sleep_for(std::chrono::milliseconds(ms));
        if (x < 0) throw std::runtime_error("no space");
        note("x" + std::to_string(x) + "@" + ctx.uri());
        if (const auto thrown = ctx.exceptions().total) note("thrown " + std::to_string(thrown));
        ctx.wrote(4);
    }
    void on_s(fw::PluginContext& ctx, fw::Msg<std::string> s) {
        Exclusive ex;
        note("s" + *s + "@" + std::to_string(s.stamp().ns));
        ctx.wrote(s->size());
    }
    void on_eos(fw::PluginContext&) {
        Exclusive ex;
        note("eos");
    }
    void on_c(fw::PluginContext&, const int& x) {  // only the latest matters
        if (const int ms = slow_ms.load()) std::this_thread::sleep_for(std::chrono::milliseconds(ms));
        note("c" + std::to_string(x));
    }
    void on_configure(fw::PluginContext& ctx) {
        Exclusive ex;
        note("configure " + ctx.path().substr(ctx.root().size()));
    }
};

// A source-only plugin: it takes no writes
struct Source {
    void on_configure(fw::PluginContext& ctx) { ctx.emit("v", 1); }
};

void relay(const int& x, int& y) {
    {
        std::lock_guard<std::mutex> lk(mu);
        worker_threads.insert(std::this_thread::get_id());
    }
    y = x;
}
void text(const int& x, std::string& s) { s = std::to_string(x); }
void count(fw::DriverContext& ctx) {
    for (int k = 1; k <= 20; ++k) ctx.emit("n", k, fw::Time{k});
    ctx.eos();
}
void sink(const int&) {}

}  // namespace

FW_REGISTER_FS_PLUGIN(Recorder, PREFIX("rec"), ON(("x", int, trigger, QUEUE(64, drop_newest)), &Recorder::on_x),
                      ON(("s", std::string, trigger, QUEUE(64, drop_newest)), &Recorder::on_s),
                      ON(("c", int, trigger, QUEUE(1, drop_oldest), COALESCE), &Recorder::on_c),
                      ON_EOS(&Recorder::on_eos), ON_CONFIGURE(&Recorder::on_configure));
FW_REGISTER_FS_PLUGIN(Source, PREFIX("src"), OUTPUTS(("v", int, GUARANTEED)), ON_CONFIGURE(&Source::on_configure));
FW_REGISTER_ALGORITHM(relay, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM(text, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))), OUTPUTS(("s", std::string)));
FW_REGISTER_DRIVER(count, OUTPUTS(("n", int)));
FW_REGISTER_ALGORITHM(sink, INPUTS(("x", int, trigger)));

namespace {

namespace fs = std::filesystem;

struct Project : fwtest::TempFolder {
    Project() : TempFolder("writes_test") {}
};

bool has(const std::vector<std::string>& v, const std::string& part) {
    for (const auto& s : v)
        if (s.find(part) != std::string::npos) return true;
    std::printf("  missing: %s\n", part.c_str());
    for (const auto& s : v) std::printf("    have: %s\n", s.c_str());
    return false;
}

const fw::PluginWriteStats* writes_of(const fw::BoxStats& s, const std::string& block) {
    for (const auto& w : s.plugin_writes)
        if (w.block == block) return &w;
    return nullptr;
}

}  // namespace

TEST_CASE(writes_run_on_the_plugin_writer_thread_in_order) {
    clear();
    overlap = false;
    Project p;
    fw::GraphSpec g;
    g.root = p.root.string();
    g.box("box").workers = 4;
    g.add("r", "relay").add("t", "text").connect("r.y", "rec://log.txt:x").connect("t.s", "rec://log.txt:s");
    fw::Container c(g);
    CHECK(c.validate().ok());
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    for (int k = 1; k <= 10; ++k) c.push("r.x", fw::make_msg(k, fw::Time{k}));
    c.push("t.x", fw::make_msg(7, fw::Time{77}));
    CHECK(wait_until([] { return notes().size() == 12; }));
    const auto n = notes();
    CHECK(n[0] == "configure /rec/log.txt");
    std::vector<std::string> xs;
    for (const auto& s : n)
        if (s[0] == 'x') xs.push_back(s);
    CHECK(xs.size() == 10 && xs.front() == "x1@rec://log.txt" && xs.back() == "x10@rec://log.txt");  // in order
    CHECK(has(n, "s7@77"));
    {
        std::lock_guard<std::mutex> lk(mu);
        CHECK(writer_threads.size() == 1);  // one writer thread, never a worker
        for (auto id : writer_threads) CHECK(!worker_threads.count(id));
    }
    CHECK(!overlap);
    const auto st = c.stats();
    const auto* w = writes_of(st, "rec://log.txt");
    CHECK(w && w->writes == 11 && w->bytes == 10 * 4 + 1 && w->dropped == 0 && w->max_queued >= 1 &&
          w->write.count == 11);
    c.shutdown();
}

TEST_CASE(a_write_handler_that_throws_is_degraded_and_counted) {
    clear();
    Project p;
    fw::GraphSpec g;
    g.root = p.root.string();
    g.add("r", "relay").connect("r.y", "rec://log.txt:x");
    fw::Container c(g);
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    for (const int x : {1, -1, -1, 2}) c.push("r.x", fw::make_msg(x, fw::Time{1}));
    CHECK(c.wait_quiescent(3s));
    const auto n = notes();
    CHECK(n.size() == 4 && n[1] == "x1@rec://log.txt" && n[3] == "thrown 2");
    const auto st = c.stats();
    const auto* w = writes_of(st, "rec://log.txt");
    CHECK(w && w->last_error.find("no space") != std::string::npos);
    c.shutdown();
}

TEST_CASE(queue_on_the_connection_and_drops_degrade) {
    clear();
    Project p;
    fw::GraphSpec g;
    g.root = p.root.string();
    g.add("r", "relay").connect("r.y", "rec://slow.txt:x");
    g.edges.back().queue = fw::QueueOverride{2, fw::QueuePolicy::drop_newest};
    fw::Container c(g);
    CHECK(c.validate().ok());
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    slow_ms = 100;
    for (int k = 1; k <= 6; ++k) c.push("r.x", fw::make_msg(k, fw::Time{k}));
    CHECK(wait_until([&] {
        for (const auto& h : c.stats().health)
            if (h.block == "rec://slow.txt" && h.health == fw::Health::degraded) return true;
        return false;
    }));
    slow_ms = 0;
    CHECK(c.wait_quiescent(3s));
    const auto st = c.stats();
    const auto* w = writes_of(st, "rec://slow.txt");
    CHECK(w && w->dropped >= 1 && w->max_queued <= 2 && w->writes + w->dropped == 6);
    CHECK(w && w->last_error.find("write port 'x' dropped data (its queue of 2 was full)") != std::string::npos);
    c.shutdown();
}

TEST_CASE(coalesce_is_not_a_drop) {
    clear();
    Project p;
    fw::GraphSpec g;
    g.root = p.root.string();
    g.add("r", "relay").connect("r.y", "rec://latest.txt:c");
    fw::Container c(g);
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    slow_ms = 50;
    for (int k = 1; k <= 6; ++k) c.push("r.x", fw::make_msg(k, fw::Time{k}));
    CHECK(c.wait_quiescent(3s));
    slow_ms = 0;
    CHECK(notes().back() == "c6");  // the latest is always written
    const auto st = c.stats();
    for (const auto& h : st.health)
        if (h.block == "rec://latest.txt") CHECK(h.health == fw::Health::ok);
    for (const auto& ps : st.ports)
        if (ps.block == "rec://latest.txt" && ps.port == "c") CHECK(ps.coalesced >= 1 && ps.dropped == 0);
    c.shutdown();
}

TEST_CASE(eos_waits_for_the_writes) {
    clear();
    Project p;
    fw::GraphSpec g;
    g.root = p.root.string();
    g.mode = fw::Mode::job;
    g.add("d", "count").add("r", "relay").connect("d.n", "r.x").connect("r.y", "rec://job.txt:x");
    fw::Container c(g);
    CHECK(c.validate().ok());
    slow_ms = 5;
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    CHECK(wait_until([&] { return c.eos_done(); }));
    slow_ms = 0;
    const auto n = notes();
    CHECK(n.size() == 22 && n.back() == "eos" && n[20] == "x20@rec://job.txt");  // configure, 20 writes, then ON_EOS
    c.shutdown();
}

TEST_CASE(load_errors) {
    Project p;
    auto errors = [&](fw::GraphSpec g) {
        g.root = p.root.string();
        return fw::Container(g).validate().errors;
    };
    {
        fw::GraphSpec g;
        g.add("r", "relay").add("s", "sink").connect("r.y", "s.x");
        g.edges.back().queue = fw::QueueOverride{4, std::nullopt};
        CHECK(has(errors(g),
                  "connection 'r.y -> s.x': queue applies to a connection into a URI (a plugin's write port)"));
    }
    {
        fw::GraphSpec g;
        g.add("r", "relay").connect("r.y", "src://v.txt");
        CHECK(has(errors(g), "plugin 'Source' (src://) has no write port; it only provides values"));
    }
    {
        fw::GraphSpec g;
        g.add("r", "relay").connect("r.y", "rec://a.txt");
        CHECK(has(errors(g), "plugin 'Recorder' has several write ports; name one with uri:port (x, s, c)"));
    }
    {
        fw::GraphSpec g;
        g.add("r", "relay").connect("r.y", "rec://a.txt:z");
        CHECK(has(errors(g), "plugin 'Recorder' has no write port 'z' (x, s, c)"));
    }
    {
        fw::GraphSpec g;
        g.add("r", "relay").connect("r.y", "nope://a.txt");
        CHECK(has(errors(g), "no filesystem plugin for nope://"));
    }
    {
        fw::GraphSpec g;
        g.add("r", "relay").connect("src://v.txt", "rec://a.txt:x");
        CHECK(has(errors(g), "connect a block between two URIs"));
    }
    {
        fw::GraphSpec g;
        g.add("t", "text").connect("t.s", "rec://a.txt:x");  // a string into an int port
        CHECK(!errors(g).empty());
    }
}

int main() { return fwtest::run_all(); }
