// Filesystem plugins with write ports: connections into a URI, the plugin's writer thread (never a
// worker, arrival order, exclusive with its lifecycle), the queue set on the connection, drops make it degraded,
// EOS waits for the writes and ON_EOS, write statistics, load-time errors
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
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

// Writes through ctx.output(), and at a negative value the whole file at once
struct Lines {
    void on_x(fw::PluginContext& ctx, const int& x) {
        if (x < 0) ctx.write_file("latest " + std::to_string(x) + "\n");
        else ctx.output() << x << "\n";
    }
};
// The same, with a first and a last line. A test says what goes wrong
std::atomic<bool> eos_throws{false}, writes_late{false};
struct Framed {
    void on_configure(fw::PluginContext& ctx) { ctx.output() << "begin\n"; }
    void on_x(fw::PluginContext& ctx, const int& x) { ctx.output() << x << "\n"; }
    void on_eos(fw::PluginContext& ctx) {
        ctx.output() << "end\n";
        if (eos_throws) throw std::runtime_error("no end");
    }
    void on_cleanup(fw::PluginContext& ctx) {
        if (writes_late) ctx.output() << "late\n";
    }
};
struct NoStart {
    void operator()(const int&) {}
    void on_configure() { throw std::runtime_error("no device"); }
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
FW_REGISTER_FS_PLUGIN(Lines, PREFIX("lines"), ON(("x", int, trigger, QUEUE(64, drop_newest)), &Lines::on_x));
FW_REGISTER_FS_PLUGIN(Framed, PREFIX("framed"), ON(("x", int, trigger, QUEUE(64, drop_newest)), &Framed::on_x),
                      ON_CONFIGURE(&Framed::on_configure), ON_EOS(&Framed::on_eos), ON_CLEANUP(&Framed::on_cleanup));
FW_REGISTER_ALGORITHM_CLASS(NoStart, INPUTS(("x", int, trigger)), ON_CONFIGURE(&NoStart::on_configure));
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

std::string text_of(const fs::path& file) {
    std::ifstream in(file);
    return {std::istreambuf_iterator<char>(in), {}};
}
std::string lines_to(int n) {
    std::string s;
    for (int k = 1; k <= n; ++k) s += std::to_string(k) + "\n";
    return s;
}
// What is wrong with a plugin, and its message
std::pair<fw::Health, std::string> health_of(const fw::BoxStats& s, const std::string& block) {
    for (const auto& h : s.health)
        if (h.block == block) return {h.health, h.sources.empty() ? "" : h.sources.front().message};
    return {fw::Health::ok, "no such block"};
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

// A file of the last run in <root>/<prefix>/run.txt, and a graph that writes it: 1 to 20, then the data ends
struct Output : Project {
    explicit Output(const std::string& prefix, bool ends = true) : uri(prefix + "://run.txt") {
        file = root / prefix / "run.txt";
        partial = file.string() + ".partial";
        fs::create_directories(file.parent_path());
        std::ofstream(file) << "old\n";
        g.root = root.string();
        g.add("r", "relay").connect("r.y", uri);
        if (ends) g.add("d", "count").connect("d.n", "r.x");
    }
    std::string uri;
    fs::path file, partial;
    fw::GraphSpec g;
};

TEST_CASE(an_output_file_gets_its_name_when_the_data_ends) {
    eos_throws = writes_late = false;
    for (const std::string prefix : {"lines", "framed"}) {  // without ON_EOS, and with it
        Output p(prefix);
        fw::Container c(p.g);
        CHECK(c.configure() == fw::Result::ok);
        CHECK(text_of(p.file) == "old\n");
        CHECK(c.activate() == fw::Result::ok);
        CHECK(wait_until([&] { return c.eos_done(); }));
        const std::string want = prefix == "lines" ? lines_to(20) : "begin\n" + lines_to(20) + "end\n";
        CHECK(text_of(p.file) == want && !fs::exists(p.partial));  // the box still runs
        const auto st = c.stats();
        const auto* w = writes_of(st, p.uri);
        CHECK(w && w->writes == 20 && w->bytes >= lines_to(20).size() && w->bytes <= want.size());
        CHECK(health_of(st, p.uri).first == fw::Health::ok);
        // Started again, it is another file
        CHECK(c.deactivate() == fw::Result::ok && c.activate() == fw::Result::ok);
        CHECK(wait_until([&] { return c.eos_done(); }));
        CHECK(c.deactivate() == fw::Result::ok && c.cleanup() == fw::Result::ok);
        CHECK(text_of(p.file) == (prefix == "lines" ? lines_to(20) : lines_to(20) + "end\n"));
        CHECK(!fs::exists(p.partial));
    }
}

TEST_CASE(an_output_file_of_a_stopped_graph_has_what_there_was) {
    eos_throws = writes_late = false;
    Output p("lines", false);
    fw::Container c(p.g);
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    CHECK(!fs::exists(p.partial));
    for (int k = 1; k <= 3; ++k) c.push("r.x", fw::make_msg(k, fw::Time{k}));
    CHECK(c.wait_quiescent(3s));
    CHECK(text_of(p.file) == "old\n" && fs::exists(p.partial));  // who reads it now gets the last run's
    c.shutdown();
    CHECK(text_of(p.file) == lines_to(3) && !fs::exists(p.partial));

    Output none("lines", false);  // nothing came: the file is left as it is
    fw::Container d(none.g);
    CHECK(d.configure() == fw::Result::ok && d.activate() == fw::Result::ok);
    d.shutdown();
    CHECK(text_of(none.file) == "old\n" && !fs::exists(none.partial));
}

TEST_CASE(an_output_file_that_is_not_complete_does_not_replace_the_old_one) {
    eos_throws = writes_late = false;
    {  // A full disk
        Output p("lines", false);
        fs::create_symlink("/dev/full", p.partial);
        fw::Container c(p.g);
        CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
        for (int round = 0; round < 200; ++round) {  // more than a stream keeps in memory
            for (int k = 0; k < 50; ++k) c.push("r.x", fw::make_msg(1000000000 + k, fw::Time{1}));
            CHECK(c.wait_quiescent(3s));
        }
        auto [health, why] = health_of(c.stats(), p.uri);
        CHECK(health == fw::Health::error && why.find("cannot write " + p.partial.string()) == 0);
        c.shutdown();
        CHECK(text_of(p.file) == "old\n");
        fs::remove(p.partial);
    }
    {  // A folder that cannot be made: each value is an exception, as from any handler
        Output p("lines", false);
        fs::remove_all(p.file.parent_path());
        std::ofstream(p.file.parent_path()) << "a file";
        fw::Container c(p.g);
        CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
        c.push("r.x", fw::make_msg(1, fw::Time{1}));
        CHECK(c.wait_quiescent(3s));
        auto [health, why] = health_of(c.stats(), p.uri);
        CHECK(health == fw::Health::degraded && why.find("cannot create " + p.partial.string()) != std::string::npos);
        c.shutdown();
    }
    {  // ON_EOS threw: what it wrote may be half of it
        eos_throws = true;
        Output p("framed");
        fw::Container c(p.g);
        CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
        CHECK(wait_until([&] { return c.eos_done(); }));
        auto [health, why] = health_of(c.stats(), p.uri);
        CHECK(health == fw::Health::error && text_of(p.file) == "old\n" && fs::exists(p.partial));
        c.shutdown();
        CHECK(text_of(p.file) == "old\n");
        eos_throws = false;
    }
    {  // Another block did not start: the graph never ran
        Output p("framed");
        p.g.add("n", "NoStart").connect("r.y", "n.x");
        fw::Container c(p.g);
        CHECK(c.configure() == fw::Result::error);
        CHECK(text_of(p.file) == "old\n" && !fs::exists(p.partial));
    }
    {  // Written to after its end: said, and the file stays whole
        writes_late = true;
        fwtest::Logs logs;
        Output p("framed");
        fw::Container c(p.g, {nullptr, logs.sink()});
        CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
        CHECK(wait_until([&] { return c.eos_done(); }));
        c.shutdown();
        CHECK(logs.has("cleanup: fw: ctx.output() after the end"));
        CHECK(text_of(p.file) == "begin\n" + lines_to(20) + "end\n" && !fs::exists(p.partial));
        writes_late = false;
    }
}

TEST_CASE(a_plugin_writes_its_file_whole) {
    Output p("lines", false);
    fw::Container c(p.g);
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    for (const int x : {-1, -22}) {
        c.push("r.x", fw::make_msg(x, fw::Time{1}));
        CHECK(c.wait_quiescent(3s));
        CHECK(text_of(p.file) == "latest " + std::to_string(x) + "\n" && !fs::exists(p.partial));
    }
    const auto st = c.stats();
    const auto* w = writes_of(st, p.uri);
    CHECK(w && w->bytes == 10 + 11);
    // Not while it is being written piece by piece
    c.push("r.x", fw::make_msg(1, fw::Time{1}));
    c.push("r.x", fw::make_msg(-3, fw::Time{2}));
    CHECK(c.wait_quiescent(3s));
    CHECK(health_of(c.stats(), p.uri).second.find("replaces the whole file that ctx.output() is writing") !=
          std::string::npos);
    c.shutdown();
    CHECK(text_of(p.file) == "1\n");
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
