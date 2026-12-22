// Shared resources: the scheduler takes the locks before a handler runs (all or none), a block that
// waits holds no worker, FIFO order (no starvation), NONBLOCKING reads, the version port, lifecycle callbacks,
// locks released on exceptions, writers end before readers (EOS), load-time checks.
// policy: versioned: readers never wait and see whole versions, a failed write publishes nothing, TileRefs
// end with the handler, retained-tile statistics and their warning.
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <functional>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "check.hpp"
#include "fw/fw.hpp"

using namespace std::chrono_literals;

namespace {

struct Grid {
    std::vector<int> cells;
};

std::mutex mu;
std::vector<std::string> events;
void note(std::string s) {
    std::lock_guard<std::mutex> lk(mu);
    events.push_back(std::move(s));
}
std::vector<std::string> notes() {
    std::lock_guard<std::mutex> lk(mu);
    return events;
}
void clear() {
    std::lock_guard<std::mutex> lk(mu);
    events.clear();
}

// Overlap watch: a writer alone, or readers
std::atomic<int> readers_in{0}, writers_in{0}, max_readers{0};
std::atomic<bool> overlap{false};
std::atomic<int> hold_ms{0};
struct Inside {
    bool write;
    explicit Inside(bool w) : write(w) {
        if (write) {
            if (writers_in.fetch_add(1) != 0 || readers_in.load() != 0) overlap = true;
        } else {
            const int r = readers_in.fetch_add(1) + 1;
            if (writers_in.load() != 0) overlap = true;
            int m = max_readers.load();
            while (r > m && !max_readers.compare_exchange_weak(m, r)) {}
        }
        if (const int ms = hold_ms.load()) std::this_thread::sleep_for(std::chrono::milliseconds(ms));
    }
    ~Inside() { (write ? writers_in : readers_in).fetch_sub(1); }
};

void fuse(const int& x, fw::Write<Grid> g) {
    Inside in(true);
    if (x < 0) throw std::runtime_error("bad input");
    g->cells.push_back(x);
    note("w" + std::to_string(x));
}
void plan(const int& x, fw::Read<Grid> g, int& n) {
    Inside in(false);
    n = static_cast<int>(g->cells.size());
    note("r" + std::to_string(x) + ":" + std::to_string(n));
}
void plan2(const int& x, fw::Read<Grid> g) {
    Inside in(false);
    note("r" + std::to_string(x) + ":" + std::to_string(g->cells.size()));
}
void peek(const int& x, fw::Optional<fw::Read<Grid>> g) {
    note("p" + std::to_string(x) + (g ? ":" + std::to_string((*g)->cells.size()) : ":busy"));
}
void other(const int& x) { note("o" + std::to_string(x)); }
void sink(const int&) {}
void version_sink(fw::Msg<fw::ResourceVersion> v) {
    note("v" + std::to_string(v->version) + "@" + std::to_string(v.stamp().ns));
}

void bump(const fw::ResourceVersion&, fw::Write<Grid> g) { g->cells.push_back(0); }

struct Seeded {  // its ON_CONFIGURE fills the resource; its handler reads it
    void on_configure(fw::Write<Grid> g) { g->cells = {7, 8, 9}; }
    void on_x(const int&, fw::Read<Grid> g) { note("seeded " + std::to_string(g->cells.size())); }
};

struct Final {  // reads at its end: the writers have ended by then
    void on_x(const int&) {}
    void on_eos(fw::Read<Grid> g) { note("final " + std::to_string(g->cells.size())); }
};

void five(fw::DriverContext& ctx) {
    for (int k = 1; k <= 5; ++k) ctx.emit("n", k, fw::Time{k});
    ctx.eos();
}

struct A {
    void on_x(const int&, fw::Write<Grid>, fw::Read<std::vector<int>>) {}
};
struct B {
    void on_x(const int&, fw::Write<std::vector<int>>, fw::Read<Grid>) {}
};

// A COW resource type (versioned)
using Tiles = fw::TiledMap<int, std::array<int, 4>>;
struct VGrid {
    int writes;
    Tiles tiles;
};

void vfuse(const int& x, fw::Write<VGrid> g) {
    if (const int ms = hold_ms.load()) std::this_thread::sleep_for(std::chrono::milliseconds(ms));
    g->tiles.edit(x < 0 ? 999 : x)[0] = x;
    if (x < 0) throw std::runtime_error("bad input");
    ++g->writes;
    note("w" + std::to_string(x));
}
void vplan(const int& x, fw::Read<VGrid> g) {
    note("r" + std::to_string(x) + ":" + std::to_string(g->writes) + (g->tiles.find(999) ? "+999" : ""));
}
void vpeek(const int& x, fw::Optional<fw::Read<VGrid>> g) {
    note("p" + std::to_string(x) + (g ? ":" + std::to_string((*g)->writes) : ":busy"));
}
struct Keeper {  // keeps a copy of every version it reads
    std::vector<VGrid> kept;
    void on_x(const int&, fw::Read<VGrid> g) {
        kept.push_back(*g);
        note("k");
    }
};
struct Stash {  // keeps a TileRef from one call to the next
    std::optional<fw::TileRef<std::array<int, 4>>> ref;
    void on_x(const int& x, fw::Write<VGrid> g) {
        if (!ref) {
            ref = g->tiles.edit(1);
            note("stored");
            return;
        }
        (*ref)[0] = x;  // throws: the handler that got it returned
        note("wrote");
    }
};
struct VSeeded {
    void on_configure(fw::Write<VGrid> g) {
        g->writes = 7;
        g->tiles.edit(1)[0] = 1;
    }
    void on_x(const int&) {}
};

struct Log {
    std::mutex mu;
    std::vector<std::string> lines;
    fw::LogSink sink() {
        return [this](fw::Severity, const std::string& m) {
            std::lock_guard<std::mutex> lk(mu);
            lines.push_back(m);
        };
    }
    std::vector<std::string> get() {
        std::lock_guard<std::mutex> lk(mu);
        return lines;
    }
};

bool wait_until(const std::function<bool()>& f, std::chrono::milliseconds limit = 3000ms) {
    const auto end = std::chrono::steady_clock::now() + limit;
    while (std::chrono::steady_clock::now() < end) {
        if (f()) return true;
        std::this_thread::sleep_for(2ms);
    }
    return f();
}

bool has(const std::vector<std::string>& v, const std::string& part) {
    for (const auto& s : v)
        if (s.find(part) != std::string::npos) return true;
    std::printf("  missing: %s\n", part.c_str());
    for (const auto& s : v) std::printf("    have: %s\n", s.c_str());
    return false;
}

}  // namespace

FW_COW_TYPE(VGrid, writes, tiles);
FW_REGISTER_TYPE(VGrid, "test/VGrid")
FW_REGISTER_ALGORITHM(vfuse, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))), RESOURCES(("map", VGrid, write)));
FW_REGISTER_ALGORITHM(vplan, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))), RESOURCES(("map", VGrid, read)));
FW_REGISTER_ALGORITHM(vpeek, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))),
                      RESOURCES(("map", VGrid, read, NONBLOCKING)));
FW_REGISTER_ALGORITHM_CLASS(Keeper, RESOURCES(("map", VGrid, read)),
                            ON(("x", int, trigger, QUEUE(64, drop_oldest)), &Keeper::on_x, USES("map")));
FW_REGISTER_ALGORITHM_CLASS(Stash, RESOURCES(("map", VGrid, write)),
                            ON(("x", int, trigger, QUEUE(64, drop_oldest)), &Stash::on_x, USES("map")));
FW_REGISTER_ALGORITHM_CLASS(VSeeded, RESOURCES(("map", VGrid, write)), ON(("x", int, trigger), &VSeeded::on_x),
                            ON_CONFIGURE(&VSeeded::on_configure, USES("map")));
FW_REGISTER_TYPE(Grid, "test/Grid")
FW_REGISTER_TYPE(std::vector<int>, "test/Ints")
FW_REGISTER_ALGORITHM(fuse, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))), RESOURCES(("map", Grid, write)));
FW_REGISTER_ALGORITHM(plan, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))), RESOURCES(("map", Grid, read)),
                      OUTPUTS(("n", int)));
FW_REGISTER_ALGORITHM(plan2, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))), RESOURCES(("map", Grid, read)));
FW_REGISTER_ALGORITHM(peek, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))),
                      RESOURCES(("map", Grid, read, NONBLOCKING)));
FW_REGISTER_ALGORITHM(other, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))));
FW_REGISTER_ALGORITHM(sink, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))));
FW_REGISTER_ALGORITHM(version_sink, INPUTS(("v", fw::ResourceVersion, trigger, QUEUE(64, drop_oldest))));
FW_REGISTER_ALGORITHM_CLASS(Seeded, RESOURCES(("map", Grid, write), ("ro", Grid, read)),
                            ON(("x", int, trigger), &Seeded::on_x, USES("ro")),
                            ON_CONFIGURE(&Seeded::on_configure, USES("map")));
FW_REGISTER_ALGORITHM_CLASS(Final, RESOURCES(("map", Grid, read)),
                            ON(("x", int, trigger, QUEUE(64, drop_oldest)), &Final::on_x),
                            ON_EOS(&Final::on_eos, USES("map")));
FW_REGISTER_DRIVER(five, OUTPUTS(("n", int)));
FW_REGISTER_ALGORITHM(bump, INPUTS(("v", fw::ResourceVersion, trigger)), RESOURCES(("map", Grid, write)));
FW_REGISTER_ALGORITHM_CLASS(A, RESOURCES(("g", Grid, write), ("i", std::vector<int>, read)),
                            ON(("x", int, trigger), &A::on_x, USES("g", "i")));
FW_REGISTER_ALGORITHM_CLASS(B, RESOURCES(("i", std::vector<int>, write), ("g", Grid, read)),
                            ON(("x", int, trigger), &B::on_x, USES("i", "g")));

namespace {

fw::GraphSpec base(std::size_t workers = 4) {
    fw::GraphSpec g;
    g.box("box").workers = workers;
    g.box("box").resources["grid"].type = "test/Grid";
    return g;
}

}  // namespace

TEST_CASE(write_then_read) {
    clear();
    auto g = base();
    g.add("w", "fuse")
        .add("r", "plan")
        .add("s", "sink")
        .connect("grid", "w.map")
        .connect("grid", "r.map")
        .connect("r.n", "s.x");
    fw::Container c(g);
    CHECK(c.validate().ok());
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    c.push("w.x", fw::make_msg(1, fw::Time{1}));
    CHECK(wait_until([] { return notes().size() == 1; }));
    c.push("w.x", fw::make_msg(2, fw::Time{2}));
    CHECK(wait_until([] { return notes().size() == 2; }));
    c.push("r.x", fw::make_msg(9, fw::Time{3}));
    CHECK(wait_until([] { return notes().size() == 3; }));
    CHECK((notes() == std::vector<std::string>{"w1", "w2", "r9:2"}));
    const auto st = c.stats();
    CHECK(st.resources.size() == 1 && st.resources[0].name == "grid" && st.resources[0].type == "test/Grid" &&
          st.resources[0].writes == 2 && st.resources[0].reads == 1 && st.resources[0].version == 2);
    c.shutdown();
}

TEST_CASE(writers_alone_readers_together) {
    clear();
    overlap = false;
    max_readers = 0;
    hold_ms = 3;
    auto g = base(6);
    g.add("w1", "fuse").add("w2", "fuse").add("r1", "plan2").add("r2", "plan2").add("r3", "plan2");
    for (const char* b : {"w1", "w2", "r1", "r2", "r3"}) g.connect("grid", std::string(b) + ".map");
    fw::Container c(g);
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    for (int k = 0; k < 40; ++k)
        for (const char* b : {"w1", "r1", "r2", "w2", "r3"})
            c.push(std::string(b) + ".x", fw::make_msg(k, fw::Time{k}));
    CHECK(wait_until([] { return notes().size() == 200; }, 20000ms));
    CHECK(c.wait_quiescent(2s));
    CHECK(!overlap.load());          // never a writer with anyone else
    CHECK(max_readers.load() >= 2);  // readers did share it
    hold_ms = 0;
    c.shutdown();
}

TEST_CASE(a_waiting_block_holds_no_worker) {
    // Two workers: a writer holds the resource; the reader waiting for it does not take the other worker
    clear();
    hold_ms = 300;
    auto g = base(2);
    g.add("w", "fuse").add("r", "plan2").add("o", "other").connect("grid", "w.map").connect("grid", "r.map");
    fw::Container c(g);
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    c.push("w.x", fw::make_msg(1, fw::Time{1}));
    std::this_thread::sleep_for(50ms);  // the writer holds it now
    c.push("r.x", fw::make_msg(2, fw::Time{2}));
    std::this_thread::sleep_for(20ms);
    c.push("o.x", fw::make_msg(3, fw::Time{3}));
    CHECK(wait_until([] { return notes().size() == 3; }));
    CHECK((notes() == std::vector<std::string>{"o3", "w1", "r2:1"}));  // o ran while the writer still held it
    hold_ms = 0;
    c.shutdown();
}

TEST_CASE(fifo_no_reader_passes_a_waiting_writer) {
    // A writer holds; then a reader, a writer and a reader wait: they go in that order (the second reader does not
    // join the first one ahead of the waiting writer)
    clear();
    hold_ms = 150;
    auto g = base(4);
    g.add("w1", "fuse").add("r1", "plan2").add("w2", "fuse").add("r2", "plan2");
    for (const char* b : {"w1", "r1", "w2", "r2"}) g.connect("grid", std::string(b) + ".map");
    fw::Container c(g);
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    c.push("w1.x", fw::make_msg(1, fw::Time{1}));
    std::this_thread::sleep_for(40ms);
    c.push("r1.x", fw::make_msg(2, fw::Time{2}));
    std::this_thread::sleep_for(20ms);
    c.push("w2.x", fw::make_msg(3, fw::Time{3}));
    std::this_thread::sleep_for(20ms);
    c.push("r2.x", fw::make_msg(4, fw::Time{4}));
    CHECK(wait_until([] { return notes().size() == 4; }));
    CHECK((notes() == std::vector<std::string>{"w1", "r2:1", "w3", "r4:2"}));
    const auto st = c.stats();
    CHECK(st.resources[0].wait.count >= 3);  // three of them waited
    hold_ms = 0;
    c.shutdown();
}

TEST_CASE(nonblocking_reads_do_not_wait) {
    clear();
    hold_ms = 200;
    auto g = base(4);
    g.add("w", "fuse").add("p", "peek").connect("grid", "w.map").connect("grid", "p.map");
    fw::Container c(g);
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    c.push("w.x", fw::make_msg(1, fw::Time{1}));
    std::this_thread::sleep_for(50ms);
    c.push("p.x", fw::make_msg(2, fw::Time{2}));  // the writer holds it: no value, no waiting
    CHECK(wait_until([] { return notes().size() >= 1; }));
    CHECK(notes()[0] == "p2:busy");
    CHECK(wait_until([] { return notes().size() >= 2; }));
    hold_ms = 0;
    c.push("p.x", fw::make_msg(3, fw::Time{3}));
    CHECK(wait_until([] { return notes().size() >= 3; }));
    CHECK(notes()[2] == "p3:1");
    c.shutdown();
}

TEST_CASE(version_port_after_each_write) {
    clear();
    auto g = base();
    g.add("w", "fuse").add("v", "version_sink").connect("grid", "w.map").connect("grid.version", "v.v");
    fw::Container c(g);
    CHECK(c.validate().ok());
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    c.push("w.x", fw::make_msg(1, fw::Time{100}));
    c.push("w.x", fw::make_msg(2, fw::Time{200}));
    CHECK(wait_until([] { return notes().size() == 4; }));
    const auto n = notes();
    CHECK(std::count(n.begin(), n.end(), "v1@100") == 1 && std::count(n.begin(), n.end(), "v2@200") == 1);
    c.shutdown();
}

TEST_CASE(lifecycle_callbacks_use_resources) {
    clear();
    auto g = base();
    g.add("s", "Seeded").connect("grid", "s.map");
    g.box("box").resources["view"].type = "test/Grid";  // a second resource: the same block's other port
    g.connect("view", "s.ro");
    fw::Container c(g);
    CHECK(c.validate().ok());
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    c.push("s.x", fw::make_msg(1, fw::Time{1}));
    CHECK(wait_until([] { return notes().size() == 1; }));
    CHECK(notes()[0] == "seeded 0");  // its ON_CONFIGURE filled grid; it reads view
    c.shutdown();
}

TEST_CASE(an_exception_releases_the_lock) {
    clear();
    auto g = base();
    g.add("w", "fuse").add("r", "plan2").connect("grid", "w.map").connect("grid", "r.map");
    fw::Container c(g);
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    c.push("w.x", fw::make_msg(-1, fw::Time{1}));  // throws while it writes
    std::this_thread::sleep_for(50ms);
    c.push("r.x", fw::make_msg(2, fw::Time{2}));
    CHECK(wait_until([] { return notes().size() == 1; }));
    CHECK(notes()[0] == "r2:0");
    c.shutdown();
}

TEST_CASE(writers_end_before_readers) {
    // The reader's ON_EOS sees every write: it ends after the writer
    clear();
    auto g = base();
    g.add("d", "five").add("w", "fuse").add("f", "Final");
    g.connect("d.n", "w.x").connect("d.n", "f.x").connect("grid", "w.map").connect("grid", "f.map");
    fw::Container c(g);
    CHECK(c.validate().ok());
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    CHECK(wait_until([&] { return c.eos_done(); }));
    const auto n = notes();
    CHECK(!n.empty() && n.back() == "final 5");
    c.shutdown();
}

TEST_CASE(load_checks) {
    auto errors = [](const fw::GraphSpec& g) {
        const auto r = fw::Container(g).validate();
        return r.errors;
    };
    {
        auto g = base();
        g.add("w", "fuse");  // not connected
        CHECK(
            has(errors(g),
                "resource port 'w.map' (test/Grid) is not connected to a resource of box 'box' (of this type: grid)"));
    }
    {
        auto g = base();
        g.box("box").resources["ints"].type = "test/Ints";
        g.add("w", "fuse").connect("ints", "w.map").connect("grid", "w.x");
        g.add("o", "other").connect("nothing", "o.x");
        const auto e = errors(g);
        CHECK(has(e, "connection 'ints -> w.map': resource 'ints' is test/Ints, the port takes test/Grid"));
        CHECK(has(e, "connection 'grid -> w.x': 'x' is not a resource port of 'fuse' (its resource ports: map)"));
        CHECK(has(e, "connection 'nothing -> o.x': 'nothing' is neither block.port nor a resource of a box"));
    }
    {
        auto g = base();
        g.box("other");
        g.add("w", "fuse", "other").connect("grid", "w.map");
        CHECK(
            has(errors(g), "'w' is in box 'other', resource 'grid' in 'box'; a resource is used in its own box only"));
    }
    {
        auto g = base();
        g.add("s", "Seeded").connect("grid", "s.map").connect("grid", "s.ro");
        CHECK(has(errors(g),
                  "block 's' has another port on resource 'grid'; one block uses a resource through one port"));
    }
    {
        auto g = base();
        g.add("grid", "other");
        CHECK(has(errors(g), "resource 'grid' has the name of a block"));
    }
    {  // A writes g and reads i; B writes i and reads g: each waits for the other to end
        fw::GraphSpec g;
        g.box("box").resources["g"].type = "test/Grid";
        g.box("box").resources["i"].type = "test/Ints";
        g.add("a", "A").add("b", "B").connect("g", "a.g").connect("i", "a.i").connect("i", "b.i").connect("g", "b.g");
        CHECK(has(errors(g), "R6: EOS could never complete"));
    }
    {  // the version port to a block that does not write it: fine
        auto g = base();
        g.add("w", "fuse").add("v", "version_sink").connect("grid", "w.map").connect("grid.version", "v.v");
        CHECK(errors(g).empty());
    }
    {  // a writer triggered by its own resource's version: each write triggers the next
        auto g = base();
        g.add("b", "bump").connect("grid", "b.map").connect("grid.version", "b.v");
        CHECK(has(errors(g), "R1"));
    }
    {
        auto g = base();
        const auto r = fw::Container(g).validate();
        CHECK(has(r.warnings, "resource 'grid' (box 'box') is used by no block"));
    }
}

namespace {
fw::GraphSpec vbase(std::size_t workers = 4) {
    fw::GraphSpec g;
    g.box("box").workers = workers;
    g.box("box").resources["grid"].type = "test/VGrid";
    g.box("box").resources["grid"].versioned = true;
    return g;
}
}  // namespace

TEST_CASE(versioned_readers_never_wait) {
    clear();
    hold_ms = 300;
    auto g = vbase();
    g.add("w", "vfuse")
        .add("r", "vplan")
        .add("p", "vpeek")
        .connect("grid", "w.map")
        .connect("grid", "r.map")
        .connect("grid", "p.map");
    fw::Container c(g);
    CHECK(c.validate().ok());
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    c.push("w.x", fw::make_msg(1, fw::Time{1}));
    std::this_thread::sleep_for(50ms);
    c.push("r.x", fw::make_msg(2, fw::Time{2}));  // the writer works on its copy: the reader sees version 0 at once
    c.push("p.x", fw::make_msg(3, fw::Time{3}));  // NONBLOCKING on a versioned resource: always a value
    CHECK(wait_until([] { return notes().size() >= 2; }, 200ms));
    hold_ms = 0;
    CHECK(wait_until([] { return notes().size() == 3; }));
    auto n = notes();
    CHECK(n[2] == "w1" && std::count(n.begin(), n.end(), "r2:0") == 1 && std::count(n.begin(), n.end(), "p3:0") == 1);
    c.push("r.x", fw::make_msg(4, fw::Time{4}));
    CHECK(wait_until([] { return notes().size() == 4; }));
    CHECK(notes()[3] == "r4:1");
    const auto st = c.stats();
    CHECK(st.resources.size() == 1 && st.resources[0].versioned && st.resources[0].version == 1 &&
          st.resources[0].writes == 1 && st.resources[0].tiles == 1 && st.resources[0].retained_tiles == 0);
    c.shutdown();
}

TEST_CASE(versioned_writers_queue) {
    clear();
    hold_ms = 20;
    auto g = vbase(4);
    g.add("w", "vfuse")
        .add("w2", "vfuse")
        .add("r", "vplan")
        .connect("grid", "w.map")
        .connect("grid", "w2.map")
        .connect("grid", "r.map");
    fw::Container c(g);
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    for (int i = 1; i <= 5; ++i) {
        c.push("w.x", fw::make_msg(i, fw::Time{i}));
        c.push("w2.x", fw::make_msg(10 + i, fw::Time{i}));
    }
    CHECK(wait_until([] { return notes().size() == 10; }));
    hold_ms = 0;
    c.push("r.x", fw::make_msg(0, fw::Time{100}));
    CHECK(wait_until([] { return notes().size() == 11; }));
    CHECK(notes()[10] == "r0:10");  // no write was lost: each writer started from the last published version
    c.shutdown();
}

TEST_CASE(versioned_failed_write_publishes_nothing) {
    clear();
    auto g = vbase();
    g.add("w", "vfuse")
        .add("r", "vplan")
        .add("v", "version_sink")
        .connect("grid", "w.map")
        .connect("grid", "r.map")
        .connect("grid.version", "v.v");
    fw::Container c(g);
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    c.push("w.x", fw::make_msg(-1, fw::Time{1}));  // edits tile 999, then throws
    std::this_thread::sleep_for(50ms);
    c.push("r.x", fw::make_msg(2, fw::Time{2}));
    CHECK(wait_until([] { return notes().size() == 1; }));
    CHECK(notes()[0] == "r2:0");  // no tile 999, no version
    CHECK(c.stats().resources[0].version == 0);
    c.push("w.x", fw::make_msg(5, fw::Time{3}));  // the next writer goes on
    CHECK(wait_until([] { return notes().size() == 3; }));
    c.shutdown();
}

TEST_CASE(tile_refs_end_with_the_handler) {
    for (bool versioned : {true, false}) {
        clear();
        auto g = vbase();
        g.box("box").resources["grid"].versioned = versioned;
        g.add("s", "Stash").add("r", "vplan").connect("grid", "s.map").connect("grid", "r.map");
        fw::Container c(g);
        CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
        c.push("s.x", fw::make_msg(1, fw::Time{1}));
        CHECK(wait_until([] { return notes().size() == 1; }));
        c.push("s.x", fw::make_msg(42, fw::Time{2}));  // writes through the stored TileRef: throws
        std::this_thread::sleep_for(50ms);
        c.push("r.x", fw::make_msg(3, fw::Time{3}));
        CHECK(wait_until([] { return notes().size() == 2; }));
        CHECK((notes() == std::vector<std::string>{"stored", "r3:0"}));
        c.shutdown();
    }
}

TEST_CASE(versioned_lifecycle_writes_are_published) {
    clear();
    auto g = vbase();
    g.add("s", "VSeeded").add("r", "vplan").connect("grid", "s.map").connect("grid", "r.map");
    fw::Container c(g);
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    c.push("r.x", fw::make_msg(1, fw::Time{1}));
    CHECK(wait_until([] { return notes().size() == 1; }));
    CHECK(notes()[0] == "r1:7");
    c.shutdown();
}

TEST_CASE(retained_tiles) {
    clear();
    Log log;
    auto g = vbase();
    g.box("box").stats_window = 30ms;
    g.box("box").resources["grid"].max_retained_tiles = 1;
    g.add("w", "vfuse").add("k", "Keeper").connect("grid", "w.map").connect("grid", "k.map");
    fw::Container::Options o;
    o.log = log.sink();
    fw::Container c(g, o);
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    for (int i = 1; i <= 3; ++i) c.push("w.x", fw::make_msg(i, fw::Time{i}));
    CHECK(wait_until([] { return notes().size() == 3; }));
    c.push("k.x", fw::make_msg(0, fw::Time{10}));  // Keeper keeps the version with tiles 1..3
    CHECK(wait_until([] { return notes().size() == 4; }));
    std::this_thread::sleep_for(100ms);
    CHECK(c.stats().resources[0].tiles == 3 && c.stats().resources[0].retained_tiles == 0);
    for (int i = 1; i <= 2; ++i) c.push("w.x", fw::make_msg(i, fw::Time{20 + i}));  // tiles 1 and 2 are copied
    CHECK(wait_until([] { return notes().size() == 6; }));
    const auto st = c.stats();
    CHECK(st.resources[0].tiles == 3 && st.resources[0].retained_tiles == 2 &&
          st.resources[0].retained_bytes == 2 * static_cast<std::int64_t>(sizeof(std::array<int, 4>)));
    CHECK(st.tiles_total >= 5);
    CHECK(wait_until([&] {
        for (const auto& l : log.get())
            if (l.find("resource 'grid' (box 'box'): old versions keep 2 tile(s) alive") != std::string::npos)
                return true;
        return false;
    }));
    c.shutdown();
}

TEST_CASE(versioned_load_checks) {
    auto g = base();
    g.box("box").resources["grid"].versioned = true;  // test/Grid is not a COW type
    g.add("w", "fuse").add("r", "plan2").connect("grid", "w.map").connect("grid", "r.map");
    const auto r = fw::Container(g).validate();
    CHECK(has(r.errors, "resource 'grid' is policy: versioned, but its type test/Grid is not a COW type"));
    CHECK(r.errors.size() == 1);
}

int main() { return fwtest::run_all(); }
