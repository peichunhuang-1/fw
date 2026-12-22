// Filesystem plugins and parameters: URI connections become plugin instances in the box of the block
// they feed; config:// decodes FW_PARAMS structures at configure, before the blocks configure; a driver's PARAMS
// port; DEFAULTs for an unconnected parameter port; lifecycle callbacks and guaranteed sources; load-time errors
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

#include "check.hpp"
#include "fw/fw.hpp"
#include "fw/param_file.hpp"

using namespace std::chrono_literals;

namespace {
struct Gains {
    double kp = 0, ki = 0;
    int mode = 0;
};
struct Defaults {
    double rate = 0;
    bool on = false;
};
}  // namespace

FW_PARAMS(Gains, FIELD(kp), FIELD(ki, DEFAULT(0.5)), FIELD(mode, DEFAULT(1), RANGE(0, 3)))
FW_PARAMS(Defaults, FIELD(rate, DEFAULT(2.5)), FIELD(on, DEFAULT(true)))

namespace {

std::mutex mu;
std::vector<std::string> seen;  // what the blocks and plugins saw, in order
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
}

// An algorithm with parameters: its ON_CONFIGURE reads them (guaranteed: config:// is there before it configures)
struct Pid {
    void on_x(const int& x, const Gains& g, int& y) {
        y = static_cast<int>(x * g.kp);
        note("x " + std::to_string(x) + " kp " + std::to_string(g.kp));
    }
    void on_configure(const Gains& g) { note("configure kp " + std::to_string(g.kp) + " ki " + std::to_string(g.ki)); }
};

// A driver with PARAMS: emits what its parameters say
void param_driver(fw::DriverContext& ctx) {
    const auto p = ctx.params<Defaults>();
    note("driver rate " + std::to_string(p->rate) + (p->on ? " on" : " off"));
    ctx.emit("n", 7, fw::Time{1});
    ctx.eos();
}

void sink(const int& x) { note("sink " + std::to_string(x)); }

// Uses a latest port fed by an algorithm in its ON_CONFIGURE: no value then
struct EarlyUse {
    void on_x(const int&) {}
    void on_configure(const int&) {}
};
struct EarlyOptional {
    void on_x(const int&) {}
    void on_configure(fw::Optional<const int&> v) { note(std::string("optional ") + (v ? "set" : "empty")); }
};
void relay(const int& x, int& y) { y = x; }

// A user plugin with two outputs, one GUARANTEED; it records its callbacks
struct Pair {
    int a = 0, b = 0;
};
struct TablePlugin {
    void on_configure(fw::PluginContext& ctx) {
        note("plugin configure " + ctx.uri() + " path=" + std::filesystem::path(ctx.path()).filename().string() +
             " fragment=" + ctx.fragment());
        ctx.emit("size", 42);
    }
    void on_activate(fw::PluginContext&) { note("plugin activate"); }
    void on_deactivate(fw::PluginContext&) { note("plugin deactivate"); }
    void on_cleanup(fw::PluginContext&) { note("plugin cleanup"); }
};
// Declares a GUARANTEED output it never sends
struct Broken {
    void on_configure(fw::PluginContext&) {}
};
struct UsesSize {
    void on_x(const int&, const int& size) { note("size " + std::to_string(size)); }
    void on_configure(const int& size) { note("configure size " + std::to_string(size)); }
};

std::atomic<bool> go{false};
void gated(fw::DriverContext& ctx) {
    while (!go && ctx.sleep_for(1ms)) {}
    if (!ctx.ok()) return;
    ctx.emit("n", 3, fw::Time{1});
    ctx.eos();
}

}  // namespace

FW_REGISTER_TYPE(Pair, "test/Pair")
FW_REGISTER_ALGORITHM_CLASS(Pid, INPUTS(("gains", Gains, latest)),
                            ON(("x", int, trigger), &Pid::on_x, USES("gains"), EMITS("y")), OUTPUTS(("y", int)),
                            ON_CONFIGURE(&Pid::on_configure, USES("gains")));
FW_REGISTER_DRIVER(param_driver, PARAMS(Defaults), OUTPUTS(("n", int)));
FW_REGISTER_DRIVER(gated, OUTPUTS(("n", int)));
FW_REGISTER_ALGORITHM(sink, INPUTS(("x", int, trigger, QUEUE(8, drop_oldest))));
FW_REGISTER_ALGORITHM(relay, INPUTS(("x", int, trigger)), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM_CLASS(EarlyUse, INPUTS(("v", int, latest)), ON(("x", int, trigger), &EarlyUse::on_x),
                            ON_CONFIGURE(&EarlyUse::on_configure, USES("v")));
FW_REGISTER_ALGORITHM_CLASS(EarlyOptional, INPUTS(("v", int, latest)), ON(("x", int, trigger), &EarlyOptional::on_x),
                            ON_CONFIGURE(&EarlyOptional::on_configure, USES("v")));
FW_REGISTER_FS_PLUGIN(TablePlugin, PREFIX("table"), OUTPUTS(("size", int, GUARANTEED), ("pairs", Pair)),
                      ON_CONFIGURE(&TablePlugin::on_configure), ON_ACTIVATE(&TablePlugin::on_activate),
                      ON_DEACTIVATE(&TablePlugin::on_deactivate), ON_CLEANUP(&TablePlugin::on_cleanup));
FW_REGISTER_FS_PLUGIN(Broken, PREFIX("broken"), OUTPUTS(("v", int, GUARANTEED)), ON_CONFIGURE(&Broken::on_configure));
FW_REGISTER_ALGORITHM_CLASS(UsesSize, INPUTS(("size", int, latest)),
                            ON(("x", int, trigger), &UsesSize::on_x, USES("size")),
                            ON_CONFIGURE(&UsesSize::on_configure, USES("size")));

namespace {

namespace fs = std::filesystem;

// A project root with config/ files
struct Project {
    fs::path root;
    Project() {
        root = fs::temp_directory_path() / ("fw_sources_" + std::to_string(::getpid()));
        fs::remove_all(root);
        fs::create_directories(root / "config" / "sub");
    }
    ~Project() { fs::remove_all(root); }
    void write(const std::string& rel, const std::string& text) const {
        fs::create_directories((root / rel).parent_path());
        std::ofstream(root / rel) << text;
    }
};

bool has(const std::vector<std::string>& v, const std::string& part) {
    for (const auto& s : v)
        if (s.find(part) != std::string::npos) return true;
    std::printf("  missing: %s\n", part.c_str());
    for (const auto& s : v) std::printf("    have: %s\n", s.c_str());
    return false;
}

bool wait_until(const std::function<bool()>& f, std::chrono::milliseconds limit = 2000ms) {
    const auto end = std::chrono::steady_clock::now() + limit;
    while (std::chrono::steady_clock::now() < end) {
        if (f()) return true;
        std::this_thread::sleep_for(2ms);
    }
    return f();
}

std::vector<std::string> errors_of(const fw::GraphSpec& g, const std::string& box = "") {
    fw::Container::Options o;
    o.box = box;
    return fw::Container(g, o).validate().errors;
}

}  // namespace

TEST_CASE(config_feeds_parameters_before_configure) {
    clear();
    Project p;
    p.write("config/pid.yaml", "# gains\nkp: 2.0\nmode: 3\n");
    fw::GraphSpec g;
    g.root = p.root.string();
    g.add("pid", "Pid").add("s", "sink").connect("config://pid.yaml", "pid.gains").connect("pid.y", "s.x");
    fw::Container c(g);
    CHECK(c.validate().ok());
    CHECK(c.configure() == fw::Result::ok);
    CHECK(c.activate() == fw::Result::ok);
    c.push("pid.x", fw::make_msg(5, fw::Time{1}));
    CHECK(wait_until([] { return notes().size() >= 3; }));
    const auto n = notes();
    CHECK(n.size() == 3 && n[0] == "configure kp 2.000000 ki 0.500000" && n[1] == "x 5 kp 2.000000" &&
          n[2] == "sink 10");
    // The plugin instance is a block of the box, named by its URI
    const auto st = c.stats();
    bool listed = false;
    for (const auto& b : st.health) listed = listed || b.block == "config://pid.yaml";
    CHECK(listed);
    c.shutdown();
}

TEST_CASE(fragments_and_one_instance_per_uri) {
    Project p;
    p.write("config/all.yaml", "left: {kp: 1}\nright: {kp: 3}\n");
    fw::GraphSpec g;
    g.root = p.root.string();
    g.add("l", "Pid").add("r", "Pid").add("r2", "Pid");
    g.connect("config://all.yaml#/left", "l.gains").connect("config://all.yaml#/right", "r.gains");
    g.connect("config://all.yaml#/right", "r2.gains");  // the same URI: one instance feeds both
    fw::Container c(g);
    CHECK(c.validate().ok());
    CHECK(c.configure() == fw::Result::ok);
    std::size_t sources = 0;
    for (const auto& b : c.stats().health) sources += b.block.rfind("config://", 0) == 0 ? 1 : 0;
    CHECK(sources == 2);
    c.shutdown();
}

TEST_CASE(decode_errors_at_load_with_positions) {
    Project p;
    p.write("config/pid.yaml", "kp: fast\nkd: 1\nmode: 9\n");
    fw::GraphSpec g;
    g.root = p.root.string();
    g.add("pid", "Pid").connect("config://pid.yaml", "pid.gains");
    const auto e = errors_of(g);
    const std::string f = (p.root / "config" / "pid.yaml").string();
    CHECK(has(e, f + ":1:5: /kp: expected float64, got 'fast'"));
    CHECK(has(e, f + ":2:1: unknown key 'kd' in Gains (did you mean 'kp'?)"));
    CHECK(has(e, f + ":3:7: /mode: 9 is outside RANGE(0, 3)"));
    // configure fails the same way, and nothing is built
    fw::Container c(g);
    CHECK(c.configure() == fw::Result::error);
    // A missing file, a missing fragment
    fw::GraphSpec g2;
    g2.root = p.root.string();
    g2.add("a", "Pid")
        .add("b", "Pid")
        .connect("config://none.yaml", "a.gains")
        .connect("config://pid.yaml#/x", "b.gains");
    const auto e2 = errors_of(g2);
    CHECK(has(e2, (p.root / "config" / "none.yaml").string() + ": cannot be read"));
    CHECK(has(e2, f + ": #/x: 'x' not found"));
}

TEST_CASE(bad_uris) {
    Project p;
    fw::GraphSpec g;
    g.root = p.root.string();
    g.add("pid", "Pid").add("s", "sink").add("u", "UsesSize");
    g.connect("nothing://a.yaml", "pid.gains");
    g.connect("config://../a.yaml", "pid.gains");
    g.connect("config:///etc/a.yaml", "pid.gains");
    g.connect("config://a:b.yaml", "pid.gains");
    g.connect("config://a.yaml", "s.x");   // not a parameter port
    g.connect("table://t.csv", "u.size");  // two outputs: must name one
    g.connect("table://t.csv:nope", "u.size");
    g.connect("bags://a.mcap", "s.x");
    g.connect("config://a.yaml", "zz.gains");
    const auto e = errors_of(g);
    CHECK(has(e, "connection 'nothing://a.yaml -> pid.gains': no filesystem plugin for nothing:// (known: "));
    CHECK(has(e, "'..' would leave config/"));
    CHECK(has(e, "the path is relative to config/ in the project; remove the leading /"));
    CHECK(has(e, "connection 'config://a:b.yaml -> pid.gains': plugin 'config:Gains' has no output 'b.yaml'") ||
          has(e, "a URI path cannot contain ':'"));
    CHECK(has(e, "config:// feeds parameter ports (a FW_PARAMS structure); 'x' takes fw/int32"));
    CHECK(has(e, "plugin 'TablePlugin' has several outputs; name one with uri:port (outputs: size, pairs)"));
    CHECK(has(e, "plugin 'TablePlugin' has no output 'nope' (outputs: size, pairs)"));
    CHECK(has(e, "bags:// is the data of an mcap driver"));
    CHECK(has(e, "'zz.gains' is not an input of a block in the graph"));
    fw::GraphSpec rootless;
    rootless.add("pid", "Pid").connect("config://a.yaml", "pid.gains");
    CHECK(has(errors_of(rootless), "the graph has no project root to resolve config:// against"));
}

TEST_CASE(one_uri_one_type) {
    Project p;
    p.write("config/x.yaml", "kp: 1\n");
    fw::GraphSpec g;
    g.root = p.root.string();
    g.add("pid", "Pid")
        .add("d", "param_driver")
        .connect("config://x.yaml", "pid.gains")
        .connect("config://x.yaml", "d.params");
    CHECK(
        has(errors_of(g), "config://x.yaml already feeds Gains, and 'd.params' takes Defaults; one URI is one value"));
}

TEST_CASE(driver_params_and_defaults) {
    Project p;
    p.write("config/drv.yaml", "rate: 9\non: false\n");
    for (bool connected : {true, false}) {
        clear();
        fw::GraphSpec g;
        g.root = p.root.string();
        g.add("d", "param_driver").add("s", "sink").connect("d.n", "s.x");
        if (connected) g.connect("config://drv.yaml", "d.params");
        fw::Container c(g);
        CHECK(c.validate().ok());
        CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
        CHECK(wait_until([] { return notes().size() >= 2; }));
        const auto n = notes();
        // Unconnected: every field has a DEFAULT, so the port has them
        CHECK(!n.empty() && n[0] == (connected ? "driver rate 9.000000 off" : "driver rate 2.500000 on"));
        // A driver's PARAMS input is reported in BoxStats.ports (received once when fed by config://, 0 when DEFAULTs)
        const auto st = c.stats();
        const fw::PortStats* dp = nullptr;
        for (const auto& ps : st.ports)
            if (ps.block == "d" && ps.port == "params") dp = &ps;
        CHECK(dp && dp->received == (connected ? 1u : 0u));
        c.shutdown();
    }
    // A parameter port without a source and a field without DEFAULT: a load error naming the fields
    fw::GraphSpec g;
    g.add("pid", "Pid");
    CHECK(has(errors_of(g), "parameter port 'pid.gains' is not connected, and Gains has fields without DEFAULT (kp)"));
}

TEST_CASE(lifecycle_uses_need_guaranteed_sources) {
    fw::GraphSpec g;
    g.add("r", "relay").add("e", "EarlyUse").connect("r.y", "e.v");
    CHECK(has(errors_of(g),
              "block 'e': ON_CONFIGURE (on_configure) uses latest input 'v', which has no value then: data "
              "does not flow yet; connect it to a guaranteed source"));
    clear();
    fw::GraphSpec ok;
    ok.add("r", "relay").add("e", "EarlyOptional").connect("r.y", "e.v");  // fw::Optional: allowed, empty
    fw::Container c(ok);
    CHECK(c.validate().ok() && c.configure() == fw::Result::ok);
    CHECK(notes() == std::vector<std::string>{"optional empty"});
    c.shutdown();
}

TEST_CASE(user_plugin_callbacks_and_ports) {
    clear();
    Project p;
    fw::GraphSpec g;
    g.root = p.root.string();
    g.add("u", "UsesSize").connect("table://sub/t.csv#/rows:size", "u.size");
    fw::Container c(g);
    CHECK(c.validate().ok());
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    c.push("u.x", fw::make_msg(1, fw::Time{1}));
    CHECK(wait_until([] { return notes().size() >= 4; }));
    CHECK(c.deactivate() == fw::Result::ok && c.cleanup() == fw::Result::ok);
    const auto n = notes();
    CHECK((n == std::vector<std::string>{"plugin configure table://sub/t.csv#/rows path=t.csv fragment=/rows",
                                         "configure size 42", "plugin activate", "size 42", "plugin deactivate",
                                         "plugin cleanup"}));
    c.shutdown();
}

TEST_CASE(guaranteed_output_not_sent_fails_configure) {
    Project p;
    std::vector<std::string> log;
    fw::GraphSpec g;
    g.root = p.root.string();
    g.add("u", "UsesSize").connect("broken://x", "u.size");
    fw::Container c(g, {nullptr, [&](fw::Severity, const std::string& m) { log.push_back(m); }});
    CHECK(c.configure() == fw::Result::error);
    CHECK(has(log,
              "plugin 'broken://x' (Broken): configure: output 'v' is GUARANTEED but its ON_CONFIGURE sent no value"));
}

TEST_CASE(sources_in_two_boxes) {
    Project p;
    p.write("config/pid.yaml", "kp: 1\n");
    fw::GraphSpec g;
    g.root = p.root.string();
    g.box("a");
    g.box("b");
    g.add("x", "Pid", "a").add("y", "Pid", "b");
    g.connect("config://pid.yaml", "x.gains").connect("config://pid.yaml", "y.gains");
    for (const char* box : {"a", "b"}) {
        fw::Container::Options o;
        o.box = box;
        fw::Container c(g, o);
        CHECK(c.validate().ok());
        CHECK(c.configure() == fw::Result::ok);
        bool found = false;
        for (const auto& b : c.stats().health) found = found || b.block == std::string("config://pid.yaml@") + box;
        CHECK(found);  // one instance per box, the box in its name since the URI is used in two
        c.shutdown();
    }
}

TEST_CASE(sources_do_not_keep_the_box_from_ending) {
    // A parameter source feeds a latest port only: not a trigger source, so EOS completes with the driver
    clear();
    go = false;
    Project p;
    p.write("config/pid.yaml", "kp: 2\n");
    fw::GraphSpec g;
    g.root = p.root.string();
    g.add("d", "gated").add("pid", "Pid").add("s", "sink");
    g.connect("d.n", "pid.x").connect("pid.y", "s.x").connect("config://pid.yaml", "pid.gains");
    fw::Container c(g);
    const auto r = c.validate();
    CHECK(r.ok());
    for (const auto& w : r.warnings) CHECK(w.find("ON_EOS") == std::string::npos);
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    go = true;
    CHECK(wait_until([&] { return c.eos_done(); }));
    c.shutdown();
}

int main() {
    fw::register_config_source();  // the graphs here are built in code
    return fwtest::run_all();
}
