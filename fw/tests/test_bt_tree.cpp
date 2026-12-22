// Tree files: parsing, the load-time checks of behavior blocks, SubTree
// aliases and cycles, and the behavior block's descriptor in the graph.

#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "check.hpp"
#include "fw/fw.hpp"
#include "fw/graph_file.hpp"
#include "fw/tree_file.hpp"

namespace bt2 {
enum class Mode { IDLE, TRACK, LOST };
struct Gains {
    double kp = 1.0;
    double ki = 0.0;
};
struct Grid {
    int cells = 0;
};
}  // namespace bt2

FW_ENUM(bt2::Mode, "bt2/Mode", IDLE, TRACK, LOST)
FW_PARAMS(bt2::Gains, FIELD(kp), FIELD(ki, DEFAULT(0.0)))
FW_REGISTER_TYPE(bt2::Grid, "bt2/Grid")

namespace {

using fw::bt::Status;
namespace fs = std::filesystem;

Status scale(const int& x, fw::Optional<const double&> gain, int& out) {
    out = static_cast<int>(x * (gain ? *gain : 2.0));
    return Status::SUCCESS;
}
Status flag(fw::Optional<const bool&> f) { return f && *f ? Status::SUCCESS : Status::FAILURE; }
Status mark(fw::Write<bt2::Grid> g) {
    g->cells++;
    return Status::SUCCESS;
}
Status look(fw::Read<bt2::Grid> g) { return g->cells > 0 ? Status::SUCCESS : Status::FAILURE; }
Status tune(const bt2::Gains& g) { return g.kp > 0 ? Status::SUCCESS : Status::FAILURE; }
Status set_mode(bt2::Mode& m) {
    m = bt2::Mode::TRACK;
    return Status::SUCCESS;
}
struct Count {
    Status tick(fw::InOut<int>& n) {
        n.emplace(n ? *n + 1 : 1);
        return Status::SUCCESS;
    }
};
void relay(const int& x, int& y) { y = x; }
void sink(const int&) {}

}  // namespace

FW_REGISTER_BT_ACTION(scale, INPUTS(("x", int, latest), ("gain", double, latest)), OUTPUTS(("out", int)));
FW_REGISTER_BT_CONDITION(flag, INPUTS(("f", bool, latest)));
FW_REGISTER_BT_ACTION(mark, RESOURCES(("map", bt2::Grid, write)));
FW_REGISTER_BT_CONDITION(look, RESOURCES(("map", bt2::Grid, read)));
FW_REGISTER_BT_ACTION(tune, INPUTS(("gains", bt2::Gains, latest)));
FW_REGISTER_BT_ACTION(set_mode, OUTPUTS(("m", bt2::Mode)));
FW_REGISTER_BT_ACTION_CLASS(Count, INPUTS(("n", int, inout)), ON_TICK(&Count::tick, USES("n")));
FW_REGISTER_ALGORITHM(relay, INPUTS(("x", int, trigger)), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM(sink, INPUTS(("x", int, trigger)));

namespace {

// A project folder with a package.xml; graphs in graphs/, trees in graphs/trees/
struct Project {
    fs::path root = fs::temp_directory_path() / ("fw_bt_tree_test_" + std::to_string(getpid()));
    Project() {
        fs::create_directories(root / "graphs" / "trees");
        std::ofstream(root / "package.xml") << "<package/>";
    }
    ~Project() { fs::remove_all(root); }
    std::string graphs() const { return (root / "graphs").string(); }
    void write(const std::string& rel, const std::string& text) const { std::ofstream(root / "graphs" / rel) << text; }
};

bool has(const std::vector<std::string>& v, const std::string& part) {
    for (const auto& s : v)
        if (s.find(part) != std::string::npos) return true;
    std::printf("  missing: %s\n", part.c_str());
    for (const auto& s : v) std::printf("    have: %s\n", s.c_str());
    return false;
}

const fw::Diagnostic* find(const std::vector<fw::Diagnostic>& v, const std::string& part) {
    for (const auto& d : v)
        if (d.message.find(part) != std::string::npos) return &d;
    std::printf("  missing diagnostic: %s\n", part.c_str());
    for (const auto& d : v) std::printf("    have: %s\n", d.message.c_str());
    return nullptr;
}

fw::TreeFileResult parse(const Project& p, const std::string& text, const std::string& rel = "trees/t.tree.yaml") {
    return fw::parse_tree_text(text, p.graphs(), rel);
}

// The tree as one block "nav", fed and read by ordinary blocks where it says; validated as the container does
fw::LoadReport check(const Project& p, const std::string& text, const std::vector<std::string>& edges = {},
                     const std::vector<std::pair<std::string, std::string>>& blocks = {}) {
    auto r = parse(p, text);
    if (!r.tree) {
        fw::LoadReport bad;
        for (const auto& e : r.errors) bad.errors.push_back("parse: " + e);
        return bad;
    }
    fw::GraphSpec g;
    g.add_tree("nav", r.tree);
    for (const auto& [name, type] : blocks) g.add(name, type);
    for (const auto& e : edges) {
        const auto arrow = e.find(" -> ");
        g.connect(e.substr(0, arrow), e.substr(arrow + 4));
    }
    return fw::Container(g).validate();
}

const char* kMinimal = R"(
version: 1
inputs:
  x: { type: fw/int32, mode: trigger, queue: { depth: 2, policy: drop_oldest } }
outputs:
  out: { type: fw/int32 }
root:
  scale: { x: "{x}", out: "{out}" }
)";

}  // namespace

// ---- parsing ----

TEST_CASE(parses_nodes_names_and_parameters) {
    Project p;
    auto r = parse(p, R"(
version: 1
inputs:
  x: { type: fw/int32, mode: trigger, queue: { depth: 4, policy: drop_newest } }
  gain: { type: fw/float64, init: 1.5 }
blackboard:
  attempts: { type: fw/int32, init: 0 }
tick: { period: 100ms }
root:
  Sequence:
    name: main
    children:
      - scale: { x: "{x}", gain: 0.5, out: "{y}" }
      - scale: { x: "{y}", out: "{z}" }
      - Repeat: { num_cycles: 3, child: { AlwaysSuccess: } }
      - Timeout: { duration: 0, child: { Sleep: { duration: 20ms } } }
      - Parallel: { success_count: -2, children: [ AlwaysSuccess: {}, AlwaysFailure: {}, AlwaysSuccess: {} ] }
      - SkipUnlessUpdated: { entry: x, child: { scale: { name: scale_2_, x: "{x}" } } }
)");
    CHECK(r.errors.empty());
    if (!r.tree) return;
    const auto& t = *r.tree;
    CHECK(t.inputs.size() == 2 && t.inputs[0].mode == fw::TreeInputMode::trigger && t.inputs[0].queue->depth == 4 &&
          t.inputs[0].queue->policy == fw::QueuePolicy::drop_newest);
    CHECK(t.inputs[1].mode == fw::TreeInputMode::latest && t.inputs[1].init);
    CHECK(t.tick_period && *t.tick_period == std::chrono::milliseconds(100));
    const auto& main = t.root;
    CHECK(main.name == "main" && main.cls == fw::TreeNodeClass::control && main.children.size() == 6);
    CHECK(main.children[0].name == "scale" && main.children[1].name == "scale_2");  // numbered in preorder
    CHECK(main.children[0].ports.size() == 3 && main.children[0].ports[0].second.is_key &&
          main.children[0].ports[0].second.key == "x" && !main.children[0].ports[1].second.is_key);
    CHECK(main.children[2].count == 3 && main.children[2].children[0].name == "AlwaysSuccess");
    CHECK(main.children[3].duration && main.children[3].duration->count() == 0);
    CHECK(main.children[4].success_count == -2 && main.children[4].failure_count == 1);
    CHECK(main.children[5].key == "x" && main.children[5].children[0].name == "scale_2_");
    CHECK(t.root_only.size() == 3);  // mode, queue, tick
}

TEST_CASE(parse_errors_with_positions) {
    Project p;
    auto r = parse(p, R"(
version: 2
inputs:
  goal: { type: fw/int32, mode: trigger }
  pose: { type: fw/int32, mode: wake, queue: 1, init: 3 }
  status: { type: fw/int32 }
  lat: { type: fw/int32, queue: 2 }
outputs:
  cmd: { typ: fw/int32 }
root:
  Sequence:
    children:
      - Sequense: { children: [ AlwaysSuccess: {} ] }
      - Inverter: { child: [ AlwaysSuccess: {} ] }
      - Repeat: { child: { AlwaysSuccess: {} } }
      - IfThenElse: { children: [ AlwaysSuccess: {} ] }
      - Switch2: { variable: mode, case_1: A, child: {} }
      - SkipUnlessUpdated: { entry: "{goal}", child: { AlwaysSuccess: {} } }
      - Parallel: { failure_count: 3, children: [ AlwaysSuccess: {}, AlwaysSuccess: {} ] }
      - SetBlackboard: { value: 1, output_key: status }
      - scale: { x: "{bad key}", out: "{status}" }
      - Sequence: { name: dup, children: [ AlwaysSuccess: { name: dup } ] }
      - SubTree: { tree: ../x.tree.yaml }
)");
    CHECK(!r.tree);
    CHECK(has(r.errors, "version 2 is not supported"));
    CHECK(has(r.errors, "input 'goal' is trigger, so it needs a queue"));
    CHECK(has(r.errors, "input 'pose': init applies to latest inputs"));
    CHECK(has(r.errors, "input 'status': status is the behavior block's built-in output"));
    CHECK(has(r.errors, "input 'lat': queue applies to trigger and wake inputs"));
    CHECK(has(r.errors, "unknown key 'typ' in output 'cmd' (did you mean 'type'?)"));
    CHECK(has(r.errors,
              "'Sequense' is not a built-in node, so it is a leaf (a BT algorithm), and a leaf has no "
              "children (did you mean 'Sequence'?)"));
    CHECK(has(r.errors, "node Inverter: child is one node"));
    CHECK(has(r.errors, "node Repeat needs num_cycles"));
    CHECK(has(r.errors, "node IfThenElse has 2 or 3 children"));
    CHECK(has(r.errors, "node Switch2 variable names the key it switches on"));
    CHECK(has(r.errors, "node Switch2 needs case_2"));
    CHECK(has(r.errors, "unknown key 'child' in node Switch2"));
    CHECK(has(r.errors, "node SkipUnlessUpdated entry names the key itself: write goal, without braces"));
    CHECK(has(r.errors, "node Parallel failure_count 3 cannot be met by its 2 children"));
    CHECK(has(r.errors, "node SetBlackboard output_key: 'status' is the behavior block's built-in output"));
    CHECK(has(r.errors, "'{bad key}' names a blackboard key, and key names are letters"));
    CHECK(has(r.errors, "node scale out: 'status' is the behavior block's built-in output, not a key"));
    CHECK(has(r.errors, "node instance name 'dup' is used twice"));
    CHECK(has(r.errors, "tree '../x.tree.yaml': a tree file is named relative to the project's graphs/ folder"));
    // file:line:col, and the diagnostic's own file and place
    CHECK(has(r.errors, "graphs/trees/t.tree.yaml:2:10: version 2"));
    const auto* d = find(r.diagnostics, "Sequense");
    CHECK(d && d->file == "trees/t.tree.yaml" && d->line == 13);
}

TEST_CASE(sync_and_tick_rules) {
    Project p;
    auto one = parse(p, R"(
version: 1
inputs:
  a: { type: fw/int32, mode: sync }
root: { AlwaysSuccess: }
)");
    CHECK(has(one.errors, "input 'a' is the only sync input"));
    CHECK(has(one.errors, "needs sync: { slop: <duration> } or sync: { exact: true }"));
    auto stray = parse(p, R"(
version: 1
sync: { slop: 10ms, exact: true }
tick: {}
root: { AlwaysSuccess: }
)");
    CHECK(has(stray.errors, "sync sets both slop and exact"));
    CHECK(has(stray.errors, "sync: applies to a tree with sync inputs"));
    CHECK(has(stray.errors, "tick needs a period"));
    auto ok = parse(p, R"(
version: 1
inputs:
  a: { type: fw/int32, mode: sync }
  b: { type: fw/int32, mode: sync }
sync: { slop: 20ms }
root: { AlwaysSuccess: }
)");
    CHECK(ok.errors.empty() && ok.tree && ok.tree->sync_slop && !ok.tree->sync_exact);
}

TEST_CASE(subtree_cycles_and_unreadable_files) {
    Project p;
    p.write("trees/a.tree.yaml", "version: 1\nroot: { SubTree: { tree: trees/b.tree.yaml } }\n");
    p.write("trees/b.tree.yaml",
            "version: 1\nroot: { Sequence: { children: [ SubTree: { tree: trees/a.tree.yaml } ] } }\n");
    auto r = fw::parse_tree_file(p.graphs(), "trees/a.tree.yaml");
    CHECK(!r.tree);
    CHECK(has(r.errors,
              "SubTree 'trees/a.tree.yaml' refers back to a tree that contains it: trees/a.tree.yaml -> "
              "trees/b.tree.yaml -> trees/a.tree.yaml"));
    const auto* d = find(r.diagnostics, "refers back");
    CHECK(d && d->file == "trees/b.tree.yaml" && d->line == 2);
    CHECK(find(r.diagnostics, "SubTree 'trees/b.tree.yaml' has errors; they are reported in that file") &&
          find(r.diagnostics, "has errors; they are reported")->severity == fw::Severity::info);
    auto missing = parse(p, "version: 1\nroot: { SubTree: { tree: trees/none.tree.yaml } }\n");
    CHECK(has(missing.errors, "SubTree 'trees/none.tree.yaml': cannot read"));
    auto ext = parse(p, "version: 1\nroot: { SubTree: { tree: trees/none.yaml } }\n");
    CHECK(has(ext.errors, "a tree file's name ends with .tree.yaml"));
}

// ---- load-time checks ----

TEST_CASE(minimal_tree_is_a_block_of_the_graph) {
    Project p;
    auto r = check(p, kMinimal, {"src.y -> nav.x", "nav.out -> dst.x"}, {{"src", "relay"}, {"dst", "sink"}});
    CHECK(r.ok());
    for (const auto& e : r.errors) std::printf("    %s\n", e.c_str());
    // its descriptor: x trigger with the tree's queue, out and status
    auto t = parse(p, kMinimal);
    fw::GraphSpec g;
    g.add_tree("nav", t.tree);
    fw::Container c(g);
    CHECK(c.validate().ok());
    CHECK(c.configure() == fw::Result::ok);
    CHECK(c.cleanup() == fw::Result::ok);
    auto bad = check(p, kMinimal, {"nav.out -> nav.x"});
    CHECK(has(bad.errors, "R1"));  // every trigger input reaches every output
}

TEST_CASE(leaves_ports_and_literals) {
    Project p;
    auto r = check(p, R"(
version: 1
inputs:
  x: { type: fw/int32, mode: trigger, queue: { depth: 1 } }
root:
  Sequence:
    children:
      - nope: {}
      - scal: {}
      - relay: { x: "{x}" }
      - scale: { x: "{x}", gian: 1, out: 3 }
      - scale: { x: abc }
      - scale: { name: s3 }
      - Count: { n: 3 }
      - Count: { name: c2 }
      - tune: { name: t1 }
      - tune: { name: t2, gains: { kp: 2.0 } }
      - tune: { name: t3, gains: { kp: x } }
      - mark: { map: 1 }
)");
    CHECK(has(r.errors, "node 'nope' is neither a built-in node nor a registered BT algorithm"));
    CHECK(has(r.errors, "node 'scal' is neither a built-in node nor a registered BT algorithm; did you mean 'scale'?"));
    CHECK(has(r.errors, "'relay' is an ordinary block, not a BT algorithm"));
    CHECK(has(r.errors, "'scale' has no port 'gian'; did you mean 'gain'?"));
    CHECK(has(r.errors, "scale.out is an output: it writes a key"));
    CHECK(has(r.errors, "expected int32, got 'abc' (scale_2.x)"));
    CHECK(has(r.errors, "s3.x is a const T& input with no INIT"));
    CHECK(has(r.errors, "Count.n is an inout port (fw::InOut): it reads and writes a key"));
    CHECK(has(r.errors, "c2.n is an inout port (fw::InOut) and is not connected"));
    CHECK(has(r.errors, "parameter port t1.gains is not connected, and bt2::Gains has fields without DEFAULT (kp)"));
    CHECK(!has(r.errors, "t2.gains"));
    CHECK(has(r.errors, "(t3.gains)"));
    CHECK(has(r.errors, "mark.map is a resource port"));
    // in the tree file, at the value
    const auto* d = find(r.diagnostics, "has no port 'gian'");
    CHECK(d && d->file == "trees/t.tree.yaml" && d->line == 11 && d->where.tree == "trees/t.tree.yaml" &&
          d->where.nodes.size() == 1 && d->where.nodes[0] == "scale" && d->where.blocks[0] == "nav");
}

TEST_CASE(keys_types_and_readers) {
    Project p;
    auto r = check(p, R"(
version: 1
inputs:
  x: { type: fw/int32, mode: trigger, queue: { depth: 1 } }
  flag: { type: fw/bool }
outputs:
  out: { type: fw/float64 }
blackboard:
  y: { type: fw/int32 }
  x: { type: fw/int32 }
  weird: { type: no/Such }
root:
  Sequence:
    children:
      - scale: { x: "{x}", out: "{out}" }
      - scale: { x: "{xx}" }
      - flag: { f: "{nobody}" }
      - flag: { name: f2, f: "{flag}" }
      - scale: { name: w, x: "{y}", out: "{x}" }
      - Count: { n: "{flag}" }
)");
    CHECK(has(r.errors, "key 'x' is declared in inputs and in blackboard"));
    CHECK(has(r.errors, "blackboard 'weird': no registered type 'no/Such'"));
    CHECK(has(r.errors, "key 'out' is fw/float64 (outputs of trees/t.tree.yaml), but scale.out is fw/int32"));
    CHECK(has(r.errors,
              "scale_2.x reads key 'xx', which nothing writes or declares, so every tick of it would fail; "
              "did you mean 'x'?"));
    CHECK(!has(r.errors, "nobody"));  // an fw::Optional reader: a warning
    CHECK(has(r.warnings, "flag.f reads key 'nobody', which nothing writes or declares: it never has a value"));
    CHECK(has(r.errors, "w.out writes 'x', an input of trees/t.tree.yaml; a tree's inputs are read-only inside it"));
    CHECK(has(r.errors, "Count.n writes 'flag', an input"));
    // undeclared keys take the type of their first writer
    auto ok = check(p, R"(
version: 1
inputs:
  x: { type: fw/int32, mode: trigger, queue: { depth: 1 } }
root:
  Sequence:
    children:
      - scale: { x: "{x}", out: "{tmp}" }
      - scale: { x: "{tmp}", out: "{tmp2}" }
      - Count: { n: "{tmp2}" }
)");
    CHECK(ok.ok());
    for (const auto& e : ok.errors) std::printf("    %s\n", e.c_str());
}

TEST_CASE(builtin_nodes_with_keys) {
    Project p;
    auto r = check(p, R"(
version: 1
inputs:
  x: { type: fw/int32, mode: trigger, queue: { depth: 1 } }
blackboard:
  mode: { type: bt2/Mode, init: TRAKC }
  grid_key: { type: bt2/Grid }
root:
  Sequence:
    children:
      - Switch2: { variable: "{mode}", case_1: TRACK, case_2: LOS, children: [ AlwaysSuccess: {}, AlwaysSuccess: {}, AlwaysFailure: {} ] }
      - Switch2: { variable: "{grid_key}", case_1: 1, case_2: 2, children: [ AlwaysSuccess: {}, AlwaysSuccess: {}, AlwaysFailure: {} ] }
      - SetBlackboard: { value: 7, output_key: fresh }
      - SetBlackboard: { name: sb2, value: TRACK, output_key: mode }
      - SetBlackboard: { name: sb3, value: "{x}", output_key: mode }
      - SetBlackboard: { name: sb4, value: 1, output_key: x }
      - SkipUnlessUpdated: { entry: goal, child: { AlwaysSuccess: {} } }
      - set_mode: { m: "{mode}" }
)");
    CHECK(has(r.errors, "'TRAKC' is not a name of bt2/Mode (IDLE, TRACK, LOST); did you mean 'TRACK'?"));
    CHECK(has(r.errors, "'LOS' is not a name of bt2/Mode (IDLE, TRACK, LOST); did you mean 'LOST'?"));
    CHECK(has(r.errors, "Switch2_2 switches on 'grid_key' (bt2/Grid), which a Switch cannot compare"));
    CHECK(has(r.errors, "key 'fresh' has no type"));
    CHECK(!has(r.errors, "sb2"));
    CHECK(has(r.errors, "sb3 copies 'x' (fw/int32) into 'mode' (bt2/Mode)"));
    CHECK(has(r.errors, "sb4.output_key writes 'x', an input"));
    CHECK(has(r.errors, "SkipUnlessUpdated entry 'goal' is no key of trees/t.tree.yaml"));
}

TEST_CASE(resources_and_tick_source) {
    Project p;
    auto r = check(p, R"(
version: 1
resources:
  grid: { type: bt2/Grid }
  other: { type: fw/int32 }
root:
  Sequence:
    children:
      - mark: { map: "{grid}" }
      - look: {}
)");
    CHECK(has(r.errors, "resource 'other': no registered resource type 'fw/int32'"));
    CHECK(has(r.errors, "look.map uses resource 'map', which trees/t.tree.yaml does not declare"));
    CHECK(has(r.errors, "the tree has no tick source"));
    // a resource of the box, read and written by the tree's leaves
    auto t = parse(p, R"(
version: 1
inputs:
  x: { type: fw/int32, mode: trigger, queue: { depth: 1 } }
resources:
  map: { type: bt2/Grid }
root:
  Sequence: { children: [ mark: {}, look: {} ] }
)");
    CHECK(t.tree != nullptr);
    if (!t.tree) return;
    fw::GraphSpec g;
    g.box("box").resources["grid"].type = "bt2/Grid";
    g.add_tree("nav", t.tree);
    g.connect("grid", "nav.map");
    auto ok = fw::Container(g).validate();
    CHECK(ok.ok());
    for (const auto& e : ok.errors) std::printf("    %s\n", e.c_str());
}

TEST_CASE(subtree_interface_aliases) {
    Project p;
    p.write("trees/inc.tree.yaml", R"(
version: 1
inputs:
  start: { type: fw/int32, mode: trigger, queue: { depth: 1 } }
  gain: { type: fw/float64, init: 2.0 }
outputs:
  result: { type: fw/int32 }
tick: { period: 1s }
root:
  Sequence:
    children:
      - scale: { x: "{start}", gain: "{gain}", out: "{result}" }
      - Count: { n: "{result}" }
)");
    auto r = check(p, R"(
version: 1
inputs:
  x: { type: fw/int32, mode: trigger, queue: { depth: 1 } }
outputs:
  out: { type: fw/int32 }
root:
  Sequence:
    children:
      - SubTree: { tree: trees/inc.tree.yaml, name: inc, start: "{x}", result: "{out}" }
      - SubTree: { tree: trees/inc.tree.yaml, name: inc2, start: 5, gain: 0.5 }
      - SubTree: { tree: trees/inc.tree.yaml, name: inc3, start: "{x}", result: "{x}", bogus: 1, gain: "{f}" }
      - flag: { f: "{f}" }
)");
    CHECK(has(r.errors, "inc3.result writes 'x', an input of trees/t.tree.yaml"));
    CHECK(has(r.errors, "trees/inc.tree.yaml has no input, output or resource 'bogus'"));
    CHECK(has(r.errors, "key 'f' is fw/float64 (inc3.gain), but flag.f is fw/bool"));
    // the SubTree's root-only keys do nothing there (once per file)
    int infos = 0;
    for (const auto& d : r.diagnostics)
        if (d.severity == fw::Severity::info && d.file == "trees/inc.tree.yaml") ++infos;
    CHECK(infos == 3);  // mode, queue, tick
    CHECK(has(r.notes, "tick has no effect here: trees/inc.tree.yaml is used as a SubTree"));
    // the subtree's own inputs are read-only in it
    p.write("trees/w.tree.yaml", R"(
version: 1
inputs:
  i: { type: fw/int32 }
root: { scale: { x: "{i}", out: "{i}" } }
)");
    auto w = check(p, R"(
version: 1
inputs:
  x: { type: fw/int32, mode: trigger, queue: { depth: 1 } }
root: { SubTree: { tree: trees/w.tree.yaml, i: "{x}" } }
)");
    CHECK(has(w.errors, "SubTree/scale.out writes 'i', an input of trees/w.tree.yaml"));
    const auto* d = find(w.diagnostics, "SubTree/scale.out writes");
    CHECK(d && d->file == "trees/w.tree.yaml" && d->line == 5);
}

// ---- the graph file ----

TEST_CASE(graph_file_reads_trees) {
    Project p;
    p.write("trees/nav.tree.yaml", kMinimal);
    p.write("trees/bad.tree.yaml", "version: 1\nroot: { Sequence: {} }\n");
    const auto graph = (p.root / "graphs" / "g.graph.yaml").string();
    auto r = fw::parse_graph_text(R"(
version: 1
ros_distro: humble
boxes:
  box:
    blocks:
      src: { algorithm: relay }
      nav: { tree: trees/nav.tree.yaml }
      nav2: { tree: trees/nav.tree.yaml }
      bad: { tree: trees/bad.tree.yaml, queue: { x: 1 } }
edges:
  - src.y -> [nav.x, nav2.x]
)",
                                  graph);
    CHECK(has(r.errors, "graphs/trees/bad.tree.yaml:2:7: node Sequence is a control node and needs children"));
    CHECK(has(r.errors, "block 'bad': a behavior block's input queues are set in its tree file"));
    const auto* d = find(r.diagnostics, "needs children");
    CHECK(d && d->file == "trees/bad.tree.yaml" && d->where.tree == "trees/bad.tree.yaml");
    const auto* n = find(r.diagnostics, "block 'bad': trees/bad.tree.yaml has errors");
    CHECK(n && n->severity == fw::Severity::info && n->file.empty() && n->line == 10);
    auto good = fw::parse_graph_text(R"(
version: 1
ros_distro: humble
boxes:
  box:
    blocks:
      src: { algorithm: relay }
      nav: { tree: trees/nav.tree.yaml }
      nav2: { tree: trees/nav.tree.yaml }
edges:
  - src.y -> [nav.x, nav2.x]
)",
                                     graph);
    CHECK(good.graph.has_value());
    if (!good.graph) return;
    const auto& blocks = good.graph->spec.blocks;
    CHECK(blocks[1].kind == "tree" && blocks[1].type == "trees/nav.tree.yaml" && blocks[1].tree &&
          blocks[1].tree == blocks[2].tree);  // read once
    auto report = fw::Container(good.graph->spec).validate();
    CHECK(report.ok());
    for (const auto& e : report.errors) std::printf("    %s\n", e.c_str());
}

int main() { return fwtest::run_all(); }
