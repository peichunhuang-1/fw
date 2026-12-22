// Built-in blocks: Gate, Switch, Select, Merge; the basic operations and fw/Compare; their type variable, init:,
// op:, STREAM through them, the manifest.

#include <unistd.h>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "check.hpp"
#include "fw/fw.hpp"
#include "fw/manifest.hpp"
#include "fw/param_file.hpp"
#include "../src/model.hpp"

using namespace std::chrono_literals;

namespace {

struct Seen {
    int value;
    std::int64_t stamp;
    const void* data;
    bool operator==(const Seen& o) const { return value == o.value && stamp == o.stamp; }
};

std::mutex mu;
std::map<std::string, std::vector<Seen>> seen;

void record(const std::string& who, const fw::Msg<int>& m) {
    std::lock_guard<std::mutex> lk(mu);
    seen[who].push_back({*m, m.stamp().ns, m.get()});
}
std::vector<Seen> take(const std::string& who) {
    std::lock_guard<std::mutex> lk(mu);
    return std::move(seen[who]);
}
using Got = std::vector<Seen>;

void relay_int(const fw::Msg<int>& x, fw::Msg<int>& y) { y = x; }
void relay_bool(const fw::Msg<bool>& x, fw::Msg<bool>& y) { y = x; }
void stream_int(const fw::Msg<int>& x, fw::Msg<int>& y) { y = x; }
void stream_small(const fw::Msg<int>& x, fw::Msg<int>& y) { y = x; }
void sink(const fw::Msg<int>& x) { record("sink", x); }
void sink2(const fw::Msg<int>& x) { record("sink2", x); }
void float_sink(const float&) {}
void no_init(const int&, const bool&) {}

// a: 1, 2; then b: 3; a ends first
void two_ends(fw::DriverContext& ctx) {
    ctx.emit("a", 1, fw::Time{1});
    ctx.emit("a", 2, fw::Time{2});
    ctx.emit("b", 3, fw::Time{3});
}
struct EosSink {
    void on_x(fw::Msg<int> x) { record("eos_sink", x); }
    void on_eos() {
        std::lock_guard<std::mutex> lk(mu);
        seen["eos"].push_back({0, 0, nullptr});
    }
};

// What the basic operations give, by type
template <class T>
std::vector<fw::Msg<T>>& got() {
    static std::vector<fw::Msg<T>> v;
    return v;
}
template <class T>
void keep(const fw::Msg<T>& x) {
    std::lock_guard<std::mutex> lk(mu);
    got<T>().push_back(x);
}
void relay_i64(const fw::Msg<std::int64_t>& x, fw::Msg<std::int64_t>& y) { y = x; }
void relay_f32(const fw::Msg<float>& x, fw::Msg<float>& y) { y = x; }
void relay_f64(const fw::Msg<double>& x, fw::Msg<double>& y) { y = x; }
void relay_text(const fw::Msg<std::string>& x, fw::Msg<std::string>& y) { y = x; }
void keep_i32(const fw::Msg<std::int32_t>& x) { keep(x); }
void keep_i64(const fw::Msg<std::int64_t>& x) { keep(x); }
void keep_f32(const fw::Msg<float>& x) { keep(x); }
void keep_f64(const fw::Msg<double>& x) { keep(x); }
void keep_bool(const fw::Msg<bool>& x) { keep(x); }

template <class T> struct Names;
template <> struct Names<std::int32_t> {
    static constexpr const char* relay = "relay_int";
    static constexpr const char* keeper = "keep_i32";
};
template <> struct Names<std::int64_t> {
    static constexpr const char* relay = "relay_i64";
    static constexpr const char* keeper = "keep_i64";
};
template <> struct Names<float> {
    static constexpr const char* relay = "relay_f32";
    static constexpr const char* keeper = "keep_f32";
};
template <> struct Names<double> {
    static constexpr const char* relay = "relay_f64";
    static constexpr const char* keeper = "keep_f64";
};
template <> struct Names<bool> {
    static constexpr const char* relay = "relay_bool";
    static constexpr const char* keeper = "keep_bool";
};

fw::Container::Options quiet() {
    return fw::Container::Options{nullptr, [](fw::Severity, const std::string&) {}};
}

// Block `type` named p, each input fed by a relay r_<port>
struct Box {
    std::unique_ptr<fw::Container> c;
    explicit Box(const fw::GraphSpec& g) : c(std::make_unique<fw::Container>(g, quiet())) {
        take("sink");
        take("sink2");
    }
    bool start() { return c->configure() == fw::Result::ok && c->activate() == fw::Result::ok; }
    void value(const std::string& relay, int v, std::int64_t t) {
        CHECK(c->push(relay + ".x", fw::make_msg(v, fw::Time{t})) == fw::PushResult::accepted);
        c->wait_quiescent(2s);
    }
    void flag(const std::string& relay, bool v, std::int64_t t = 1) {
        CHECK(c->push(relay + ".x", fw::make_msg(v, fw::Time{t})) == fw::PushResult::accepted);
        c->wait_quiescent(2s);
    }
};

// One message each: b, then a. The result of `type` for (a, b), if it gave one.
template <class R, class T>
std::optional<R> compute(const std::string& type, T a, T b) {
    fw::GraphSpec g;
    g.add("p", type).add("ra", Names<T>::relay).add("rb", Names<T>::relay).add("s", Names<R>::keeper);
    g.connect("ra.y", "p.a").connect("rb.y", "p.b").connect("p.out", "s.x");
    Box box(g);
    CHECK(box.start());
    got<R>().clear();
    CHECK(box.c->push("rb.x", fw::make_msg(b, fw::Time{1})) == fw::PushResult::accepted);
    CHECK(box.c->wait_quiescent(2s));
    CHECK(box.c->push("ra.x", fw::make_msg(a, fw::Time{2})) == fw::PushResult::accepted);
    CHECK(box.c->wait_quiescent(2s));
    box.c->shutdown();
    std::lock_guard<std::mutex> lk(mu);
    return got<R>().empty() ? std::nullopt : std::optional<R>(*got<R>().back());
}

template <class T>
void check_arithmetic() {
    CHECK(compute<T>("fw/Add", T(7), T(2)) == T(9));
    CHECK(compute<T>("fw/Sub", T(7), T(2)) == T(5));
    CHECK(compute<T>("fw/Mul", T(7), T(2)) == T(14));
    CHECK(compute<T>("fw/Div", T(8), T(2)) == T(4));
}

template <class T>
void check_comparisons() {
    const auto is = [](const char* type, T a, T b, bool want) { CHECK(compute<bool>(type, a, b) == want); };
    is("fw/Eq", T(2), T(2), true);
    is("fw/Eq", T(1), T(2), false);
    is("fw/Ne", T(1), T(2), true);
    is("fw/Lt", T(1), T(2), true);
    is("fw/Lt", T(2), T(2), false);
    is("fw/Le", T(2), T(2), true);
    is("fw/Gt", T(3), T(2), true);
    is("fw/Gt", T(2), T(2), false);
    is("fw/Ge", T(2), T(2), true);
}

// A project root with config/limit.yaml
struct Project {
    std::filesystem::path root;
    explicit Project(const std::string& text) {
        root = std::filesystem::temp_directory_path() / ("fw_builtin_" + std::to_string(::getpid()));
        std::filesystem::remove_all(root);
        std::filesystem::create_directories(root / "config");
        write(text);
    }
    ~Project() { std::filesystem::remove_all(root); }
    void write(const std::string& text) const { std::ofstream(root / "config" / "limit.yaml") << text; }
};

fw::GraphSpec compared(const Project& p, const std::string& relay, const std::string& op) {
    fw::GraphSpec g;
    g.root = p.root.string();
    g.add("p", "fw/Compare").add("r", relay).add("s", "keep_bool");
    g.blocks[0].op = op;
    g.connect("r.y", "p.a").connect("config://limit.yaml", "p.k").connect("p.out", "s.x");
    return g;
}

// `a <op> value` through fw/Compare
template <class T>
std::optional<bool> compared_to(double value, T a, const std::string& op) {
    char text[64];
    std::snprintf(text, sizeof text, "value: %.17g\n", value);
    Project p(text);
    Box box(compared(p, Names<T>::relay, op));
    CHECK(box.start());
    got<bool>().clear();
    CHECK(box.c->push("r.x", fw::make_msg(a, fw::Time{1})) == fw::PushResult::accepted);
    CHECK(box.c->wait_quiescent(2s));
    box.c->shutdown();
    std::lock_guard<std::mutex> lk(mu);
    return got<bool>().empty() ? std::nullopt : std::optional<bool>(*got<bool>().back());
}

fw::GraphSpec routed(const std::string& type) {
    fw::GraphSpec g;
    g.add("p", type).add("r", "relay_int").add("w", "relay_bool").add("s", "sink");
    g.connect("r.y", "p.in").connect("w.y", "p.when");
    return g;
}

fw::LoadReport report(const fw::GraphSpec& g) { return fw::Container(g, quiet()).validate(); }

bool load_error(const fw::GraphSpec& g, const std::string& part) {
    const auto e = report(g).errors;
    for (const auto& x : e)
        if (x.find(part) != std::string::npos) return true;
    std::printf("  no such load error: %s\n", part.c_str());
    for (const auto& x : e) std::printf("    have: %s\n", x.c_str());
    return false;
}

// What a block's output / input resolved to in the model
fw::internal::Model model(const fw::GraphSpec& g) {
    fw::LoadReport r;
    auto m = fw::internal::resolve(g, r);
    for (const auto& e : r.errors) std::printf("    error: %s\n", e.c_str());
    CHECK(r.ok());
    return m;
}
std::size_t block_of(const fw::internal::Model& m, const std::string& name) {
    for (std::size_t b = 0; b < m.names.size(); ++b)
        if (m.names[b] == name) return b;
    CHECK(false);
    return 0;
}
std::optional<std::size_t> stream_of(const fw::internal::Model& m, const std::string& block, std::size_t out = 0) {
    return m.desc[block_of(m, block)]->outputs[out].stream;
}
std::size_t depth_of(const fw::internal::Model& m, const std::string& block, std::size_t in = 0) {
    return m.queue[block_of(m, block)][in].depth;
}

}  // namespace

FW_REGISTER_ALGORITHM(relay_int, INPUTS(("x", int, trigger, QUEUE(16, drop_oldest))), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM(relay_bool, INPUTS(("x", bool, trigger, QUEUE(16, drop_oldest))), OUTPUTS(("y", bool)));
FW_REGISTER_ALGORITHM(stream_int, INPUTS(("x", int, trigger)), OUTPUTS(("y", int, STREAM(5))));
FW_REGISTER_ALGORITHM(stream_small, INPUTS(("x", int, trigger)), OUTPUTS(("y", int, STREAM(3))));
FW_REGISTER_ALGORITHM(sink, INPUTS(("x", int, trigger, QUEUE(16, drop_oldest))));
FW_REGISTER_ALGORITHM(sink2, INPUTS(("x", int, trigger, QUEUE(16, drop_oldest))));
FW_REGISTER_ALGORITHM(float_sink, INPUTS(("x", float, trigger)));
FW_REGISTER_ALGORITHM(no_init, INPUTS(("x", int, trigger), ("when", bool, latest)));
FW_REGISTER_ALGORITHM(relay_i64, INPUTS(("x", std::int64_t, trigger, QUEUE(16, drop_oldest))),
                      OUTPUTS(("y", std::int64_t)));
FW_REGISTER_ALGORITHM(relay_f32, INPUTS(("x", float, trigger, QUEUE(16, drop_oldest))), OUTPUTS(("y", float)));
FW_REGISTER_ALGORITHM(relay_f64, INPUTS(("x", double, trigger, QUEUE(16, drop_oldest))), OUTPUTS(("y", double)));
FW_REGISTER_ALGORITHM(relay_text, INPUTS(("x", std::string, trigger)), OUTPUTS(("y", std::string)));
FW_REGISTER_ALGORITHM(keep_i32, INPUTS(("x", std::int32_t, trigger, QUEUE(16, drop_oldest))));
FW_REGISTER_ALGORITHM(keep_i64, INPUTS(("x", std::int64_t, trigger, QUEUE(16, drop_oldest))));
FW_REGISTER_ALGORITHM(keep_f32, INPUTS(("x", float, trigger, QUEUE(16, drop_oldest))));
FW_REGISTER_ALGORITHM(keep_f64, INPUTS(("x", double, trigger, QUEUE(16, drop_oldest))));
FW_REGISTER_ALGORITHM(keep_bool, INPUTS(("x", bool, trigger, QUEUE(16, drop_oldest))));
FW_REGISTER_DRIVER(two_ends, OUTPUTS(("a", int), ("b", int)));
FW_REGISTER_ALGORITHM_CLASS(EosSink, ON(("x", int, trigger, QUEUE(16, drop_oldest)), &EosSink::on_x),
                            ON_EOS(&EosSink::on_eos));

// ---- routing ----

TEST_CASE(gate_forwards_only_while_when_is_true) {
    auto g = routed("fw/Gate");
    g.connect("p.out", "s.x");
    Box b(g);
    CHECK(b.start());
    b.value("r", 1, 100);  // no value yet: blocked, the general rule
    CHECK(take("sink").empty());
    b.flag("w", true);  // that resolves the blocked item
    CHECK((take("sink") == Got{{1, 100, nullptr}}));
    b.value("r", 2, 200);
    CHECK((take("sink") == Got{{2, 200, nullptr}}));
    b.flag("w", false);
    b.value("r", 3, 300);  // no message at all
    CHECK(take("sink").empty());
    b.flag("w", true);  // and that one is gone: only a blocked item waits
    CHECK(take("sink").empty());
    b.c->shutdown();
}

TEST_CASE(a_forward_is_the_same_message) {
    auto g = routed("fw/Gate");
    g.connect("p.out", "s.x");
    Box b(g);
    CHECK(b.start());
    b.flag("w", true);
    auto m = fw::make_msg(7, fw::Time{70});
    CHECK(b.c->push("r.x", m) == fw::PushResult::accepted);
    b.c->wait_quiescent(2s);
    const auto got = take("sink");
    CHECK(got.size() == 1 && got[0].data == m.get() && got[0].stamp == 70);  // not a copy, the stamp unchanged
    b.c->shutdown();
}

TEST_CASE(graph_init_gives_when_its_first_value) {
    for (const bool open : {true, false}) {
        auto g = routed("fw/Gate");
        g.connect("p.out", "s.x");
        g.blocks[0].init["when"] = open;
        Box b(g);
        CHECK(b.start());
        b.value("r", 1, 100);
        CHECK(take("sink").size() == (open ? 1u : 0u));
        b.flag("w", !open);  // a message replaces it
        b.value("r", 2, 200);
        CHECK(take("sink").size() == (open ? 0u : 1u));
        b.c->shutdown();
    }
}

TEST_CASE(graph_init_without_a_connection_needs_no_warning) {
    fw::GraphSpec g;
    g.add("p", "fw/Gate").add("r", "relay_int").add("s", "sink");
    g.connect("r.y", "p.in").connect("p.out", "s.x");
    g.blocks[0].init["when"] = true;
    const auto r = report(g);
    CHECK(r.ok());
    for (const auto& w : r.warnings) CHECK(w.find("no INIT") == std::string::npos);
    Box b(g);
    CHECK(b.start());
    b.value("r", 1, 100);
    CHECK(take("sink").size() == 1);
    b.c->shutdown();
}

TEST_CASE(switch_takes_one_path) {
    auto g = routed("fw/Switch");
    g.add("s2", "sink2");
    g.connect("p.on_true", "s.x").connect("p.on_false", "s2.x");
    Box b(g);
    CHECK(b.start());
    b.flag("w", true);
    b.value("r", 1, 100);
    CHECK((take("sink") == Got{{1, 100, nullptr}}));
    CHECK(take("sink2").empty());
    b.flag("w", false);
    b.value("r", 2, 200);
    CHECK(take("sink").empty());
    CHECK((take("sink2") == Got{{2, 200, nullptr}}));
    b.c->shutdown();
}

TEST_CASE(select_always_outputs_the_chosen_value) {
    fw::GraphSpec g;
    g.add("p", "fw/Select").add("ra", "relay_int").add("rb", "relay_int").add("w", "relay_bool").add("s", "sink");
    g.connect("ra.y", "p.a").connect("rb.y", "p.b").connect("w.y", "p.when").connect("p.out", "s.x");
    Box b(g);
    CHECK(b.start());
    b.value("ra", 1, 100);
    b.flag("w", true);  // b has no value yet: blocked, though a is chosen
    CHECK(take("sink").empty());
    b.value("rb", 2, 200);
    CHECK((take("sink") == Got{{1, 100, nullptr}}));
    b.flag("w", false, 900);
    CHECK((take("sink") == Got{{2, 200, nullptr}}));
    b.flag("w", false, 901);  // the same value again, with its own stamp: every when gives an output
    CHECK((take("sink") == Got{{2, 200, nullptr}}));
    b.value("ra", 3, 300);  // a latest input does not trigger
    CHECK(take("sink").empty());
    b.flag("w", true, 902);
    CHECK((take("sink") == Got{{3, 300, nullptr}}));
    b.c->shutdown();
}

TEST_CASE(merge_keeps_the_arrival_order) {
    fw::GraphSpec g;
    g.add("p", "fw/Merge").add("ra", "relay_int").add("rb", "relay_int").add("s", "sink");
    g.connect("ra.y", "p.a").connect("rb.y", "p.b").connect("p.out", "s.x");
    Box b(g);
    CHECK(b.start());
    b.value("ra", 1, 100);
    b.value("rb", 2, 50);  // an older stamp stays where it arrived
    b.value("ra", 3, 150);
    CHECK((take("sink") == Got{{1, 100, nullptr}, {2, 50, nullptr}, {3, 150, nullptr}}));
    b.c->shutdown();
}

TEST_CASE(merge_ends_when_all_its_inputs_ended) {
    fw::GraphSpec g;
    g.add("d", "two_ends").add("p", "fw/Merge").add("s", "EosSink");
    g.connect("d.a", "p.a").connect("d.b", "p.b").connect("p.out", "s.x");
    fw::Container c(g, quiet());
    take("eos_sink");
    take("eos");
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    const auto end = std::chrono::steady_clock::now() + 5s;
    while (!c.eos_done() && std::chrono::steady_clock::now() < end) std::this_thread::sleep_for(2ms);
    CHECK(c.eos_done());
    CHECK(take("eos_sink").size() >= 1);
    CHECK(take("eos").size() == 1);
    c.shutdown();
}

TEST_CASE(gate_passes_eos_with_its_in_port) {
    fw::GraphSpec g;
    g.add("d", "two_ends").add("p", "fw/Gate").add("s", "EosSink");
    g.blocks[1].init["when"] = true;
    g.connect("d.a", "p.in").connect("p.out", "s.x");
    fw::Container c(g, quiet());
    take("eos");
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    const auto end = std::chrono::steady_clock::now() + 5s;
    while (!c.eos_done() && std::chrono::steady_clock::now() < end) std::this_thread::sleep_for(2ms);
    CHECK(c.eos_done());
    CHECK(take("eos").size() == 1);
    c.shutdown();
}

// ---- the type variable ----

TEST_CASE(t_resolves_along_connections_either_way) {
    fw::GraphSpec g;  // r -> g1 -> g2 -> g3 -> s, written from the middle; g4's only concrete port is downstream
    g.add("g1", "fw/Gate").add("g2", "fw/Merge").add("g3", "fw/Select").add("g4", "fw/Gate");
    g.add("r", "relay_int").add("s", "sink").add("w", "relay_bool");
    g.connect("g2.out", "g3.a").connect("g1.out", "g2.a").connect("r.y", "g1.in").connect("g3.out", "s.x");
    g.connect("w.y", "g1.when").connect("w.y", "g3.when").connect("g4.out", "g2.b").connect("w.y", "g4.when");
    const auto m = model(g);
    for (const char* b : {"g1", "g2", "g3", "g4"}) {
        const auto& d = *m.desc[block_of(m, b)];
        for (const auto& p : d.inputs) CHECK(p.type != fw::kTypeVar);
        for (const auto& p : d.outputs) CHECK(p.type == fw::type_id<int>());
    }
    // The registered descriptor keeps T
    CHECK(fw::Registry::instance().find("fw/Gate")->outputs[0].type == fw::kTypeVar);
}

TEST_CASE(t_taken_from_a_downstream_port_only) {
    fw::GraphSpec g;
    g.add("p", "fw/Merge").add("s", "sink").connect("p.out", "s.x");
    const auto m = model(g);
    CHECK(m.desc[block_of(m, "p")]->inputs[0].type == fw::type_id<int>());
}

TEST_CASE(t_conflicts_are_load_errors) {
    fw::GraphSpec g;
    g.add("p", "fw/Merge").add("ra", "relay_int").add("f", "float_sink");
    g.connect("ra.y", "p.a").connect("p.out", "f.x");
    CHECK(load_error(g, "its type T would be both fw/int32"));
    CHECK(report(g).errors.size() == 1);  // not once more as a type mismatch of the edge

    fw::GraphSpec h;  // through another generic block
    h.add("p", "fw/Merge").add("q", "fw/Merge").add("ra", "relay_int").add("f", "float_sink");
    h.connect("ra.y", "p.a").connect("p.out", "q.a").connect("q.out", "f.x");
    CHECK(load_error(h, "its type T would be both fw/int32"));
}

TEST_CASE(t_unresolved_is_a_load_error) {
    fw::GraphSpec g;
    g.add("p", "fw/Gate").add("q", "fw/Gate").connect("p.out", "q.in");
    CHECK(load_error(g, "block 'p' (fw/Gate): its type T cannot be resolved"));
    CHECK(load_error(g, "block 'q' (fw/Gate): its type T cannot be resolved"));
}

TEST_CASE(when_is_bool_not_generic) {
    fw::GraphSpec g;
    g.add("p", "fw/Gate").add("r", "relay_int").add("s", "sink");
    g.connect("r.y", "p.in").connect("r.y", "p.when").connect("p.out", "s.x");
    CHECK(load_error(g, "does not match input type fw/bool"));
}

TEST_CASE(init_is_only_for_the_when_port) {
    const std::string why = "init: applies to the 'when' port of fw/Gate and fw/Switch";
    auto a = routed("fw/Gate");
    a.connect("p.out", "s.x");
    a.blocks[0].init["in"] = true;
    CHECK(load_error(a, why));
    a.blocks[0].init.clear();
    a.blocks[0].init["nope"] = true;
    CHECK(load_error(a, why));

    fw::GraphSpec b;  // Select's when is its trigger: INIT applies to latest ports
    b.add("p", "fw/Select").add("ra", "relay_int").add("s", "sink");
    b.connect("ra.y", "p.a").connect("ra.y", "p.b").connect("p.out", "s.x");
    b.blocks[0].init["when"] = true;
    CHECK(load_error(b, why));

    fw::GraphSpec c;  // a user's block, even with a port called when
    c.add("n", "no_init");
    c.blocks[0].init["when"] = true;
    CHECK(load_error(c, why));
}

TEST_CASE(r1_sees_through_generic_blocks) {
    auto g = routed("fw/Gate");  // the data loops: an all-trigger cycle
    g.connect("p.out", "r.x");
    CHECK(load_error(g, "R1"));

    fw::GraphSpec h;  // through when, a latest port: allowed
    h.add("p", "fw/Gate").add("r", "relay_int").add("s", "sink").add("c", "relay_bool");
    h.connect("r.y", "p.in").connect("p.out", "s.x").connect("c.y", "p.when");
    CHECK(report(h).ok());
}

TEST_CASE(a_uri_connection_gets_the_resolved_type) {
    fw::GraphSpec g;
    g.root = "/tmp/fw_builtin_no_such_root";
    g.add("p", "fw/Merge").add("r", "relay_int").connect("r.y", "p.a").connect("p.out", "out://x.txt");
    const auto e = report(g).errors;
    for (const auto& x : e) {
        CHECK(x.find(" T ") == std::string::npos);
        CHECK(x.find("out:T") == std::string::npos);
    }

    fw::GraphSpec h;  // nothing else says what it is
    h.root = "/tmp/fw_builtin_no_such_root";
    h.add("p", "fw/Merge").connect("p.out", "out://x.txt");
    CHECK(load_error(h, "the type T of 'p' is not known"));

    fw::GraphSpec i;
    i.root = "/tmp/fw_builtin_no_such_root";
    i.add("p", "fw/Merge").connect("state://x", "p.a");
    CHECK(load_error(i, "the type T of 'p' is not known"));
}

TEST_CASE(a_tap_sees_the_resolved_type) {
    auto g = routed("fw/Gate");
    g.connect("p.out", "s.x");
    fw::TapSpec t;
    t.output = "p.out";
    g.taps.push_back(t);
    CHECK(load_error(g, "carries the in-process type 'fw/int32'"));
}

TEST_CASE(cross_box_checks_see_the_resolved_type) {
    fw::GraphSpec g;
    g.box("a");
    g.box("b");
    g.add("p", "fw/Merge", "a").add("r", "relay_int", "a").add("s", "sink", "b");
    g.connect("r.y", "p.a").connect("p.out", "s.x");
    auto o = quiet();
    o.box = "a";
    bool named = false;
    for (const auto& e : fw::Container(g, o).validate().errors)
        named = named || e.find("fw/int32") != std::string::npos;
    CHECK(named);
}

// ---- STREAM ----

TEST_CASE(stream_passes_through_generic_blocks) {
    fw::GraphSpec g;  // written downstream first
    g.add("g2", "fw/Gate").add("g1", "fw/Gate").add("u", "stream_int").add("s", "sink2");
    g.add("w", "relay_bool").add("x", "no_init");
    g.connect("g2.out", "x.x").connect("g1.out", "g2.in").connect("u.y", "g1.in");
    g.connect("w.y", "g1.when").connect("w.y", "g2.when").connect("w.y", "x.when");
    const auto m = model(g);
    CHECK(stream_of(m, "g1") == 5u && stream_of(m, "g2") == 5u);
    CHECK(depth_of(m, "g1") == 5 && depth_of(m, "g2") == 5);
    CHECK(depth_of(m, "x") == 5);  // not 1: the block after the Gates keeps every item
}

TEST_CASE(stream_of_a_merge_is_the_sum) {
    fw::GraphSpec g;
    g.add("p", "fw/Merge").add("u", "stream_int").add("v", "stream_small").add("x", "no_init").add("w", "relay_bool");
    g.connect("u.y", "p.a").connect("v.y", "p.b").connect("p.out", "x.x").connect("w.y", "x.when");
    const auto m = model(g);
    CHECK(stream_of(m, "p") == 8u);
    CHECK(depth_of(m, "x") == 8);

    fw::GraphSpec h;  // one side without STREAM counts as its default depth
    h.add("p", "fw/Merge").add("u", "stream_int").add("v", "relay_int").add("x", "no_init").add("w", "relay_bool");
    h.connect("u.y", "p.a").connect("v.y", "p.b").connect("p.out", "x.x").connect("w.y", "x.when");
    CHECK(stream_of(model(h), "p") == 6u);

    fw::GraphSpec i;  // no STREAM at all: nothing to carry
    i.add("p", "fw/Merge").add("u", "relay_int").add("v", "relay_int").add("x", "no_init").add("w", "relay_bool");
    i.connect("u.y", "p.a").connect("v.y", "p.b").connect("p.out", "x.x").connect("w.y", "x.when");
    CHECK(!stream_of(model(i), "p"));
    CHECK(depth_of(model(i), "x") == 1);
}

TEST_CASE(stream_of_select_comes_from_when_only) {
    fw::GraphSpec g;
    g.add("p", "fw/Select").add("u", "stream_int").add("w", "relay_bool").add("x", "no_init");
    g.connect("u.y", "p.a")
        .connect("u.y", "p.b")
        .connect("w.y", "p.when")
        .connect("p.out", "x.x")
        .connect("w.y", "x.when");
    CHECK(!stream_of(model(g), "p"));  // a latest input keeps one value whatever its upstream declares
}

TEST_CASE(a_smaller_explicit_queue_after_a_gate_warns) {
    fw::GraphSpec g;
    g.add("p", "fw/Gate").add("u", "stream_int").add("w", "relay_bool").add("x", "no_init");
    g.connect("u.y", "p.in").connect("w.y", "p.when").connect("p.out", "x.x").connect("w.y", "x.when");
    g.blocks[3].queue["x"] = fw::QueueOverride{2, {}};
    bool warned = false;
    for (const auto& w : report(g).warnings) warned = warned || w.find("STREAM(5)") != std::string::npos;
    CHECK(warned);
}

// ---- basic operations ----

TEST_CASE(arithmetic_of_each_numeric_type) {
    check_arithmetic<std::int32_t>();
    check_arithmetic<std::int64_t>();
    check_arithmetic<float>();
    check_arithmetic<double>();
}

TEST_CASE(comparisons_of_each_numeric_type) {
    check_comparisons<std::int32_t>();
    check_comparisons<std::int64_t>();
    check_comparisons<float>();
    check_comparisons<double>();
}

TEST_CASE(integer_overflow_wraps) {
    using L32 = std::numeric_limits<std::int32_t>;
    using L64 = std::numeric_limits<std::int64_t>;
    CHECK(compute<std::int32_t>("fw/Add", L32::max(), 1) == L32::min());
    CHECK(compute<std::int32_t>("fw/Sub", L32::min(), 1) == L32::max());
    CHECK(compute<std::int32_t>("fw/Mul", L32::max(), 2) == -2);
    CHECK(compute<std::int64_t>("fw/Add", L64::max(), std::int64_t{1}) == L64::min());
    CHECK(compute<std::int64_t>("fw/Mul", L64::max(), std::int64_t{2}) == -2);
    // The hardware traps on these two
    CHECK(compute<std::int32_t>("fw/Div", L32::min(), -1) == L32::min());
    CHECK(compute<std::int64_t>("fw/Div", L64::min(), std::int64_t{-1}) == L64::min());
    CHECK(compute<std::int32_t>("fw/Div", 7, -1) == -7);
    CHECK(compute<std::int32_t>("fw/Div", -7, 2) == -3);  // toward zero
}

TEST_CASE(floats_follow_ieee_754) {
    const double inf = std::numeric_limits<double>::infinity();
    const double nan = std::numeric_limits<double>::quiet_NaN();
    CHECK(compute<double>("fw/Div", 1.0, 0.0) == inf);
    CHECK(compute<double>("fw/Div", -1.0, 0.0) == -inf);
    const auto undefined = compute<double>("fw/Div", 0.0, 0.0);
    CHECK(undefined && std::isnan(*undefined));
    CHECK(compute<float>("fw/Div", 1.0f, 0.0f) == std::numeric_limits<float>::infinity());
    CHECK(compute<bool>("fw/Eq", nan, nan) == false);
    CHECK(compute<bool>("fw/Ne", nan, nan) == true);
    CHECK(compute<bool>("fw/Lt", nan, 1.0) == false);
    CHECK(compute<bool>("fw/Ge", nan, 1.0) == false);
}

TEST_CASE(integer_division_by_zero_gives_nothing_and_is_degraded) {
    fw::GraphSpec g;
    g.add("p", "fw/Div").add("ra", "relay_int").add("rb", "relay_int").add("s", "keep_i32");
    g.connect("ra.y", "p.a").connect("rb.y", "p.b").connect("p.out", "s.x");
    Box box(g);
    CHECK(box.start());
    got<std::int32_t>().clear();
    const auto health = [&] {
        for (const auto& h : box.c->stats().health)
            if (h.block == "p") return h.health;
        return fw::Health::ok;
    };
    box.value("rb", 0, 1);
    box.value("ra", 6, 2);
    CHECK(got<std::int32_t>().empty());
    CHECK(health() == fw::Health::degraded);
    box.value("ra", 7, 3);  // still zero
    CHECK(got<std::int32_t>().empty());
    CHECK(health() == fw::Health::degraded);
    box.value("rb", 2, 4);
    CHECK(health() == fw::Health::degraded);  // only a division can tell
    box.value("ra", 8, 5);
    CHECK(got<std::int32_t>().size() == 1 && *got<std::int32_t>()[0] == 4);
    CHECK(health() == fw::Health::ok);
    box.c->shutdown();
}

TEST_CASE(the_output_takes_the_stamp_of_a) {
    fw::GraphSpec g;
    g.add("p", "fw/Add").add("ra", "relay_int").add("rb", "relay_int").add("s", "keep_i32");
    g.connect("ra.y", "p.a").connect("rb.y", "p.b").connect("p.out", "s.x");
    Box box(g);
    CHECK(box.start());
    got<std::int32_t>().clear();
    box.value("ra", 1, 5);  // b has no value: it waits, like any latest port
    CHECK(got<std::int32_t>().empty());
    box.value("rb", 2, 100);
    CHECK(got<std::int32_t>().size() == 1);
    CHECK(*got<std::int32_t>()[0] == 3);
    CHECK(got<std::int32_t>()[0].stamp().ns == 5);
    box.value("rb", 9, 101);  // b does not trigger
    CHECK(got<std::int32_t>().size() == 1);
    box.value("ra", 3, 200);
    CHECK(got<std::int32_t>().size() == 2);
    CHECK(*got<std::int32_t>()[1] == 12);
    CHECK(got<std::int32_t>()[1].stamp().ns == 200);
    box.c->shutdown();
}

TEST_CASE(a_comparison_drives_a_gate) {
    fw::GraphSpec g;
    g.add("lt", "fw/Lt")
        .add("gate", "fw/Gate")
        .add("c", "relay_int")
        .add("limit", "relay_int")
        .add("x", "relay_int")
        .add("s", "sink");
    g.connect("c.y", "lt.a").connect("limit.y", "lt.b").connect("lt.out", "gate.when");
    g.connect("x.y", "gate.in").connect("gate.out", "s.x");
    Box box(g);
    CHECK(box.start());
    box.value("limit", 10, 1);
    box.value("c", 1, 2);
    box.value("x", 100, 3);
    box.value("c", 20, 4);
    box.value("x", 200, 5);
    box.value("c", 2, 6);
    box.value("x", 300, 7);
    box.c->shutdown();
    CHECK((take("sink") == Got{{100, 3, nullptr}, {300, 7, nullptr}}));
}

TEST_CASE(logic_truth_tables) {
    for (const bool a : {false, true})
        for (const bool b : {false, true}) {
            CHECK(compute<bool>("fw/And", a, b) == (a && b));
            CHECK(compute<bool>("fw/Or", a, b) == (a || b));
        }
    for (const bool a : {false, true}) {
        fw::GraphSpec g;
        g.add("p", "fw/Not").add("r", "relay_bool").add("s", "keep_bool");
        g.connect("r.y", "p.a").connect("p.out", "s.x");
        Box box(g);
        CHECK(box.start());
        got<bool>().clear();
        box.flag("r", a);
        CHECK(got<bool>().size() == 1 && *got<bool>()[0] == !a);
        box.c->shutdown();
    }
}

TEST_CASE(numeric_operations_check_their_type_at_load) {
    const auto with = [](const std::string& type, const std::string& relay) {
        fw::GraphSpec g;
        g.add("p", type).add("ra", relay).add("rb", relay);
        g.connect("ra.y", "p.a").connect("rb.y", "p.b");
        return g;
    };
    for (const char* type :
         {"fw/Add", "fw/Sub", "fw/Mul", "fw/Div", "fw/Eq", "fw/Ne", "fw/Lt", "fw/Le", "fw/Gt", "fw/Ge"}) {
        CHECK(load_error(with(type, "relay_text"), "its type T is fw/string"));
        CHECK(load_error(with(type, "relay_bool"), "its type T is fw/bool"));
    }
    fw::GraphSpec g;  // no implicit conversion
    g.add("p", "fw/Add").add("ra", "relay_int").add("rb", "relay_f32");
    g.connect("ra.y", "p.a").connect("rb.y", "p.b");
    CHECK(load_error(g, "its type T would be both fw/int32"));

    fw::GraphSpec h;  // logic is bool
    h.add("p", "fw/And").add("ra", "relay_int").add("rb", "relay_bool");
    h.connect("ra.y", "p.a").connect("rb.y", "p.b");
    CHECK(!report(h).ok());

    fw::GraphSpec i;  // a comparison's result is bool whatever T is
    i.add("p", "fw/Lt").add("ra", "relay_int").add("rb", "relay_int").add("s", "sink");
    i.connect("ra.y", "p.a").connect("rb.y", "p.b").connect("p.out", "s.x");
    CHECK(!report(i).ok());

    fw::GraphSpec j;  // the output of an operation fixes T too
    j.add("p", "fw/Add").add("s", "keep_f64").connect("p.out", "s.x");
    CHECK(report(j).ok());
}

TEST_CASE(stream_passes_through_the_operations) {
    fw::GraphSpec g;
    g.add("add", "fw/Add")
        .add("u", "stream_int")
        .add("v", "relay_int")
        .add("lt", "fw/Lt")
        .add("no", "fw/Not")
        .add("s", "keep_bool");
    g.connect("u.y", "add.a").connect("v.y", "add.b").connect("add.out", "lt.a").connect("v.y", "lt.b");
    g.connect("lt.out", "no.a").connect("no.out", "s.x");
    const auto m = model(g);
    CHECK(stream_of(m, "add") == std::size_t{5});
    CHECK(stream_of(m, "lt") == std::size_t{5});
    CHECK(stream_of(m, "no") == std::size_t{5});
}

// ---- fw/Compare ----

TEST_CASE(compare_with_each_op) {
    const auto is = [](const char* op, double a, bool want) { CHECK(compared_to<double>(3.0, a, op) == want); };
    is("lt", 2, true);
    is("lt", 3, false);
    is("le", 3, true);
    is("le", 4, false);
    is("gt", 4, true);
    is("gt", 3, false);
    is("ge", 3, true);
    is("ge", 2, false);
    is("eq", 3, true);
    is("eq", 2, false);
    is("ne", 2, true);
    is("ne", 3, false);
    CHECK(compared_to<std::int32_t>(2.5, 2, "lt") == true);
    CHECK(compared_to<std::int32_t>(2.5, 3, "lt") == false);
    CHECK(compared_to<float>(0.5, 0.5f, "eq") == true);
}

TEST_CASE(compare_with_integers_is_exact) {
    const std::int64_t two53 = std::int64_t{1} << 53;  // the next integer has no double; converting a would round it
    CHECK(compared_to<std::int64_t>(9007199254740992.0, two53, "eq") == true);
    CHECK(compared_to<std::int64_t>(9007199254740992.0, two53 + 1, "eq") == false);
    CHECK(compared_to<std::int64_t>(9007199254740992.0, two53 + 1, "gt") == true);
    CHECK(compared_to<std::int64_t>(9007199254740992.0, two53 + 1, "le") == false);
    using L = std::numeric_limits<std::int64_t>;
    CHECK(compared_to<std::int64_t>(9223372036854775808.0, L::max(), "lt") == true);  // 2^63 is beyond int64
    CHECK(compared_to<std::int64_t>(9223372036854775808.0, L::max(), "eq") == false);
    CHECK(compared_to<std::int64_t>(-9223372036854775808.0, L::min(), "eq") == true);
    CHECK(compared_to<std::int64_t>(-1e300, L::min(), "gt") == true);
    CHECK(compared_to<std::int64_t>(1e300, L::max(), "lt") == true);
    CHECK(compared_to<std::int64_t>(-2.5, std::int64_t{-2}, "gt") == true);  // truncation goes toward zero
    CHECK(compared_to<std::int64_t>(-2.5, std::int64_t{-3}, "lt") == true);
    CHECK(compared_to<std::int64_t>(2.5, std::int64_t{2}, "lt") == true);
    CHECK(compared_to<std::int64_t>(2.5, std::int64_t{3}, "gt") == true);
}

TEST_CASE(compare_takes_a_new_value_while_running) {
    Project p("value: 5\n");
    Box box(compared(p, "relay_int", "lt"));
    CHECK(box.start());
    got<bool>().clear();
    box.value("r", 3, 1);
    CHECK(got<bool>().size() == 1 && *got<bool>()[0] == true);
    p.write("value: 2\n");
    bool changed = false;
    for (int i = 0; i < 400 && !changed; ++i) {  // a macOS fallback polls: about a second
        box.value("r", 3, 2 + i);
        changed = !*got<bool>().back();
        if (!changed) std::this_thread::sleep_for(10ms);
    }
    CHECK(changed);
    box.c->shutdown();
}

TEST_CASE(op_is_checked_at_load) {
    Project p("value: 5\n");
    CHECK(load_error(compared(p, "relay_int", ""), "needs op: one of lt, le, gt, ge, eq, ne"));
    CHECK(load_error(compared(p, "relay_int", "less"), "op: 'less' is not one of"));
    CHECK(load_error(compared(p, "relay_text", "lt"), "its type T is fw/string"));
    CHECK(load_error(compared(p, "relay_bool", "lt"), "its type T is fw/bool"));
    fw::GraphSpec g;
    g.add("p", "fw/Add").add("s", "keep_f64").connect("p.out", "s.x");
    g.blocks[0].op = "lt";
    CHECK(load_error(g, "op: applies to fw/Compare, not to fw/Add"));
    fw::GraphSpec h;
    h.add("s", "sink");
    h.blocks[0].op = "lt";
    CHECK(load_error(h, "op: applies to fw/Compare, not to sink"));
}

TEST_CASE(compare_needs_its_value) {
    fw::GraphSpec g;  // no DEFAULT: the threshold is the graph's to give
    g.add("p", "fw/Compare").add("r", "relay_int").connect("r.y", "p.a");
    g.blocks[0].op = "lt";
    CHECK(load_error(g, "parameter port 'p.k' is not connected"));
    Project p("other: 1\n");  // an unknown key, and no value
    CHECK(load_error(compared(p, "relay_int", "lt"), "limit.yaml"));
}

// ---- manifest ----

TEST_CASE(the_manifest_shows_t) {
    const std::string j = fw::builtin_manifest_json();
    for (const char* n :
         {"fw/Gate", "fw/Merge", "fw/Select", "fw/Switch", "fw/Add", "fw/Sub", "fw/Mul", "fw/Div", "fw/Eq", "fw/Ne",
          "fw/Lt", "fw/Le", "fw/Gt", "fw/Ge", "fw/And", "fw/Or", "fw/Not", "fw/Compare"})
        CHECK(j.find(n) != std::string::npos);
    CHECK(j.find("fw::CompareParams") != std::string::npos);
    CHECK(j.find("\"type\": \"T\"") != std::string::npos);
    CHECK(j.find("\"type\": \"fw/bool\"") != std::string::npos);
    CHECK(j.find("relay_int") == std::string::npos);
}

int main() {
    fw::register_config_source();  // the graphs here are built in code
    return fwtest::run_all();
}
