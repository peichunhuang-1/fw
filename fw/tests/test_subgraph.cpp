// Sub-graphs: a *.subgraph.yaml placed as a block of a box is expanded into the
// graph before anything else sees it. Two instances of one file in one box, ports that fan out, nested sub-graphs,
// cycles, the keys a sub-graph cannot have, pkg:// files, taps and groups, where errors are told, the graph's sha256,
// and that the expanded graph runs exactly as the same graph written out by hand.

#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "check.hpp"
#include "fw/fw.hpp"
#include "fw/config_source.hpp"
#include "fw/graph_file.hpp"
#include "fw/package_deps.hpp"
#include "fw/package_index.hpp"
#include "fw/param_file.hpp"
#include "fw/runtime_dir.hpp"
#include "../src/model.hpp"
#include "../src/sha256.hpp"

using namespace std::chrono_literals;

namespace {

void inc(const int& x, int& y) { y = x + 1; }
void dbl(const int& x, int& y) { y = x * 2; }
std::mutex mu;
std::vector<std::pair<std::string, int>> seen;
void left_sink(const int& x) {
    std::lock_guard<std::mutex> lk(mu);
    seen.emplace_back("left", x);
}
void right_sink(const int& x) {
    std::lock_guard<std::mutex> lk(mu);
    seen.emplace_back("right", x);
}

namespace fs = std::filesystem;

struct Project {
    fs::path root = fs::temp_directory_path() / ("fw_subgraph_test_" + std::to_string(getpid()));
    Project() {
        fs::create_directories(root / "graphs" / "subgraphs");
        std::ofstream(root / "package.xml") << "<package/>";
    }
    ~Project() { fs::remove_all(root); }
    std::string graph(const std::string& name = "g.graph.yaml") const { return (root / "graphs" / name).string(); }
    void write(const std::string& rel, const std::string& text) const {
        fs::create_directories((root / "graphs" / rel).parent_path());
        std::ofstream(root / "graphs" / rel) << text;
    }
};

bool has(const std::vector<std::string>& v, const std::string& part) {
    for (const auto& s : v)
        if (s.find(part) != std::string::npos) return true;
    std::printf("  missing: %s\n", part.c_str());
    for (const auto& s : v) std::printf("    have: %s\n", s.c_str());
    return false;
}

std::set<std::string> edge_set(const fw::GraphSpec& g) {
    std::set<std::string> s;
    for (const auto& e : g.edges) s.insert(e.from + " -> " + e.to);
    return s;
}

const fw::GraphSpec::Block* block(const fw::GraphSpec& g, const std::string& name) {
    for (const auto& b : g.blocks)
        if (b.name == name) return &b;
    return nullptr;
}

// inc -> dbl: out = (in + 1) * 2; the input fans out to a second inc whose output is unused
const char* kChain = R"(version: 1
description: "inc then dbl"
blocks:
  a: { algorithm: inc }
  b: { algorithm: dbl }
  c: { algorithm: inc }
edges:
  - a.y -> b.x
ports:
  inputs:
    in: { to: [a.x, c.x] }
  outputs:
    out: { from: b.y }
)";

const char* kParent = R"(version: 1
ros_distro: humble
boxes:
  box:
    blocks:
      feed: { algorithm: inc }
      left:  { subgraph: subgraphs/chain.subgraph.yaml }
      right: { subgraph: subgraphs/chain.subgraph.yaml }
      ls: { algorithm: left_sink }
      rs: { algorithm: right_sink }
edges:
  - feed.y -> [left.in, right.in]
  - left.out -> ls.x
  - right.out -> rs.x
)";

}  // namespace

FW_REGISTER_ALGORITHM(inc, INPUTS(("x", int, trigger)), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM(dbl, INPUTS(("x", int, trigger)), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM(left_sink, INPUTS(("x", int, trigger)));
FW_REGISTER_ALGORITHM(right_sink, INPUTS(("x", int, trigger)));
namespace {
fw::bt::Status sg_twice(const int& x, int& out) {
    out = 2 * x;
    return fw::bt::Status::SUCCESS;
}
}  // namespace
FW_REGISTER_BT_ACTION(sg_twice, INPUTS(("x", int, latest)), OUTPUTS(("out", int)));
namespace {
struct SgOut {  // out://: a write port
    void on_x(fw::PluginContext&, const int&) {}
    void on_configure(fw::PluginContext&) {}
};
struct SgData {  // data://: a file read
    void on_configure(fw::PluginContext& ctx) { ctx.emit("v", 1); }
};
struct SgVoc {  // voc://: a plugin's own file, as orb's vocabulary
    void on_configure(fw::PluginContext& ctx) { ctx.emit("v", 1); }
};
}  // namespace
namespace {
struct SgGain {
    double k = 0;
};
}  // namespace
FW_PARAMS(SgGain, FIELD(k))
namespace {
void sg_gained(const int&, const SgGain&) {}
}  // namespace
FW_REGISTER_ALGORITHM(sg_gained, INPUTS(("x", int, trigger), ("gain", SgGain, latest)));
FW_REGISTER_FS_PLUGIN(SgOut, PREFIX("out"), ON(("x", int, trigger, QUEUE(8, drop_newest)), &SgOut::on_x),
                      ON_CONFIGURE(&SgOut::on_configure));
FW_REGISTER_FS_PLUGIN(SgData, PREFIX("data"), OUTPUTS(("v", int, GUARANTEED)), ON_CONFIGURE(&SgData::on_configure));
FW_REGISTER_FS_PLUGIN(SgVoc, PREFIX("voc"), OUTPUTS(("v", int, GUARANTEED)), ON_CONFIGURE(&SgVoc::on_configure));

TEST_CASE(two_instances_of_one_file_in_one_box) {
    Project p;
    p.write("subgraphs/chain.subgraph.yaml", kChain);
    const auto r = fw::parse_graph_text(kParent, p.graph());
    CHECK(r.errors.empty());
    for (const auto& e : r.errors) std::printf("  %s\n", e.c_str());
    if (!r.graph) return;
    const auto& gf = *r.graph;
    const auto& g = gf.spec;
    for (const char* n : {"left__a", "left__b", "left__c", "right__a", "right__b", "right__c"}) {
        const auto* b = block(g, n);
        CHECK(b && b->box == "box");
    }
    CHECK(!block(g, "left") && !block(g, "right"));  // an instance is not a block
    CHECK(block(g, "left__b")->type == "dbl");
    const std::set<std::string> want = {"left__a.y -> left__b.x", "right__a.y -> right__b.x", "feed.y -> left__a.x",
                                        "feed.y -> left__c.x",    "feed.y -> right__a.x",     "feed.y -> right__c.x",
                                        "left__b.y -> ls.x",      "right__b.y -> rs.x"};
    CHECK(edge_set(g) == want);
    // Instances and origins
    CHECK(gf.subgraphs.size() == 2);
    for (const auto& s : gf.subgraphs) {
        CHECK(s.subgraph == "subgraphs/chain.subgraph.yaml");
        CHECK(s.description == "inc then dbl");
        CHECK(s.box == "box");
        CHECK(s.outputs.at("out") == s.name + "__b.y");
        CHECK(s.inputs.at("in").size() == 2);
        CHECK(s.sha256 == fw::internal::sha256_hex(kChain));
    }
    const auto& o = gf.origins.at("right__b");
    CHECK(o.instance_path == std::vector<std::string>{"right"});
    CHECK(o.inner_name == "b");
    CHECK(fs::path(o.subgraph_file).filename() == "chain.subgraph.yaml");
    // Diagnostics about a flattened block point at its instance's line in the graph file
    fw::Diagnostic d;
    d.where.blocks = {"right__b"};
    gf.locate(d);
    CHECK(d.line == 8);  // right: { subgraph: ... }
    CHECK(gf.origin_of(d) == &o);
    // The graph's sha256 covers its sub-graphs; spec keeps the file's own
    CHECK(gf.spec.file_sha256 == fw::internal::sha256_hex(kParent));
    CHECK(gf.sha256 != gf.spec.file_sha256);
    // Each sub-graph file read, in order: the editor makes the graph's sha256 from its text and these
    CHECK(gf.sub_files.size() == 2);
    std::string all = kParent;
    for (const auto& [file, sha] : gf.sub_files) {
        CHECK(fs::path(file).filename() == "chain.subgraph.yaml");
        CHECK(sha == fw::internal::sha256_hex(kChain));
        all += "\n" + file + "\n" + sha;
    }
    CHECK(gf.sha256 == fw::internal::sha256_hex(all));
    CHECK(fw::Container(g).validate().ok());
}

TEST_CASE(expanded_graph_equals_the_graph_written_by_hand) {
    Project p;
    p.write("subgraphs/chain.subgraph.yaml", kChain);
    const auto sub = fw::parse_graph_text(kParent, p.graph());
    const auto hand = fw::parse_graph_text(R"(version: 1
ros_distro: humble
boxes:
  box:
    blocks:
      feed: { algorithm: inc }
      left__a: { algorithm: inc }
      left__b: { algorithm: dbl }
      left__c: { algorithm: inc }
      right__a: { algorithm: inc }
      right__b: { algorithm: dbl }
      right__c: { algorithm: inc }
      ls: { algorithm: left_sink }
      rs: { algorithm: right_sink }
edges:
  - left__a.y -> left__b.x
  - right__a.y -> right__b.x
  - feed.y -> [left__a.x, left__c.x, right__a.x, right__c.x]
  - left__b.y -> ls.x
  - right__b.y -> rs.x
)",
                                           p.graph("hand.graph.yaml"));
    CHECK(sub.graph && hand.graph);
    if (!sub.graph || !hand.graph) return;
    CHECK(edge_set(sub.graph->spec) == edge_set(hand.graph->spec));
    std::set<std::string> bs, bh;
    for (const auto& b : sub.graph->spec.blocks) bs.insert(b.name + ":" + b.kind + ":" + b.type + ":" + b.box);
    for (const auto& b : hand.graph->spec.blocks) bh.insert(b.name + ":" + b.kind + ":" + b.type + ":" + b.box);
    CHECK(bs == bh);
    // And both run the same: feed(1) = 2; each chain: (2 + 1) * 2 = 6
    for (const auto* spec : {&sub.graph->spec, &hand.graph->spec}) {
        seen.clear();
        fw::Container c(*spec);
        CHECK(c.configure() == fw::Result::ok);
        CHECK(c.activate() == fw::Result::ok);
        c.push("feed.x", fw::make_msg(1, fw::Time{1}));
        CHECK(c.wait_quiescent(5s));
        c.shutdown();
        std::lock_guard<std::mutex> lk(mu);
        auto got = seen;
        std::sort(got.begin(), got.end());
        CHECK((got == std::vector<std::pair<std::string, int>>{{"left", 6}, {"right", 6}}));
    }
}

TEST_CASE(nested_sub_graphs_and_groups_resources_taps) {
    Project p;
    p.write("subgraphs/chain.subgraph.yaml", kChain);
    // outer places chain twice and adds its own group and a private resource; nested ports pass through
    p.write("subgraphs/outer.subgraph.yaml", R"(version: 1
blocks:
  one: { subgraph: chain.subgraph.yaml }
  two: { subgraph: subgraphs/chain.subgraph.yaml }
  tail: { algorithm: inc }
resources:
  pad: { type: test/Pad }
groups:
  loop: { period: 10ms, blocks: [tail] }
edges:
  - one.out -> two.in
  - two.out -> tail.x
ports:
  inputs:
    in: { to: one.in }
  outputs:
    out: { from: tail.y }
)");
    const auto r = fw::parse_graph_text(R"(version: 1
ros_distro: humble
boxes:
  b1:
    blocks:
      feed: { algorithm: inc }
      nav: { subgraph: subgraphs/outer.subgraph.yaml }
      ls: { algorithm: left_sink }
edges:
  - feed.y -> nav.in
  - nav.out -> ls.x
taps:
  - { output: nav.out, record: true }
)",
                                        p.graph());
    CHECK(r.errors.empty());
    for (const auto& e : r.errors) std::printf("  %s\n", e.c_str());
    if (!r.graph) return;
    const auto& g = r.graph->spec;
    CHECK(block(g, "nav__one__a") && block(g, "nav__two__b") && block(g, "nav__tail"));
    const auto es = edge_set(g);
    CHECK(es.count("feed.y -> nav__one__a.x") && es.count("feed.y -> nav__one__c.x"));
    CHECK(es.count("nav__one__b.y -> nav__two__a.x") && es.count("nav__one__b.y -> nav__two__c.x"));
    CHECK(es.count("nav__two__b.y -> nav__tail.x") && es.count("nav__tail.y -> ls.x"));
    CHECK(g.groups.size() == 1 && g.groups[0].name == "nav__loop" &&
          g.groups[0].blocks == std::vector<std::string>{"nav__tail"});
    CHECK(g.boxes.at("b1").resources.count("nav__pad") == 1);
    CHECK(g.taps.size() == 1 && g.taps[0].output == "nav__tail.y");
    CHECK(r.graph->origins.at("nav__two__a").instance_path == (std::vector<std::string>{"nav", "two"}));
    CHECK(r.graph->origins.at("nav__loop").inner_name == "loop");
    CHECK(r.graph->subgraphs.size() == 3);
}

TEST_CASE(cycles_and_parent_only_keys_are_errors_in_the_sub_graph_file) {
    Project p;
    p.write("subgraphs/a.subgraph.yaml", "version: 1\nblocks:\n  x: { subgraph: b.subgraph.yaml }\n");
    p.write("subgraphs/b.subgraph.yaml", "version: 1\nblocks:\n  y: { subgraph: a.subgraph.yaml }\n");
    auto r = fw::parse_graph_text(
        "version: 1\nros_distro: humble\nboxes:\n  box:\n    blocks:\n      s: { subgraph: subgraphs/a.subgraph.yaml }\n",
        p.graph());
    CHECK(!r.graph);
    CHECK(has(r.errors, "the sub-graph places itself"));
    p.write("subgraphs/bad.subgraph.yaml", R"(version: 1
boxes: {}
robots: {}
taps: []
blocks:
  a: { algorithm: inc, hardware: { max: m } }
ports:
  calls: { svc: { to: a.svc } }
  inputs:
    in: { to: nope.x }
)");
    r = fw::parse_graph_text(
        "version: 1\nros_distro: humble\nboxes:\n  box:\n    blocks:\n      s: { subgraph: subgraphs/bad.subgraph.yaml }\n",
        p.graph());
    CHECK(!r.graph);
    CHECK(has(r.errors, "graphs/subgraphs/bad.subgraph.yaml:2:8: a sub-graph runs in the box of its instance"));
    CHECK(has(r.errors, "bad.subgraph.yaml:3:9: robots belongs to the parent graph"));
    CHECK(has(r.errors, "bad.subgraph.yaml:4:7: taps belongs to the parent graph"));
    CHECK(has(r.errors, "block 'a': hardware belongs to the parent graph"));
    CHECK(has(r.errors, "unknown key 'to' in ports calls 'svc'"));  // a call goes out: from:
    CHECK(has(r.errors, "'nope' is not a block of this sub-graph"));
    bool in_file = false;
    for (const auto& d : r.diagnostics) in_file = in_file || d.file == "subgraphs/bad.subgraph.yaml";
    CHECK(in_file);
    // A missing file, a wrong name
    r = fw::parse_graph_text(
        "version: 1\nros_distro: humble\nboxes:\n  box:\n    blocks:\n      s: { subgraph: nope.subgraph.yaml }\n"
        "      t: { subgraph: ../x.subgraph.yaml }\n      u: { subgraph: x.graph.yaml }\n",
        p.graph());
    CHECK(has(r.errors, "no sub-graph file 'nope.subgraph.yaml'"));
    CHECK(has(r.errors, "without .. or a leading /"));
    CHECK(has(r.errors, "ends with .subgraph.yaml"));
}

TEST_CASE(connections_to_ports_that_do_not_exist) {
    Project p;
    p.write("subgraphs/chain.subgraph.yaml", kChain);
    const auto r = fw::parse_graph_text(R"(version: 1
ros_distro: humble
boxes:
  box:
    blocks:
      feed: { algorithm: inc }
      left: { subgraph: subgraphs/chain.subgraph.yaml }
      ls: { algorithm: left_sink }
groups:
  g: { period: 10ms, blocks: [left] }
edges:
  - feed.y -> left.nope
  - left.in -> ls.x
  - feed.y -> left.out
)",
                                        p.graph());
    CHECK(!r.graph);
    CHECK(has(
        r.errors,
        "g.graph.yaml:12:5: edge 'feed.y -> left.nope': the sub-graph instance 'left' (subgraphs/chain.subgraph.yaml) has no input 'nope' (its inputs: in)"));
    CHECK(
        has(r.errors, "'left.in' is an input of the sub-graph instance 'left'; connect from one of its outputs (out)"));
    CHECK(has(r.errors, "'left.out' is an output of the sub-graph instance 'left'"));
    CHECK(has(r.errors, "group 'g' names the sub-graph instance 'left'"));
}

TEST_CASE(pkg_uri_and_unsaved_text) {
    Project p;
    const fs::path prefix = p.root / "install";
    fs::create_directories(prefix / "share" / "provider" / "subgraphs");
    std::ofstream(prefix / "share" / "provider" / "subgraphs" / "chain.subgraph.yaml") << kChain;
    const char* old = std::getenv("AMENT_PREFIX_PATH");
    const std::string saved = old ? old : "";
    setenv("AMENT_PREFIX_PATH", prefix.string().c_str(), 1);
    const auto r = fw::parse_graph_text(R"(version: 1
ros_distro: humble
boxes:
  box:
    blocks:
      feed: { algorithm: inc }
      left: { subgraph: pkg://provider/chain.subgraph.yaml }
      ls: { algorithm: left_sink }
edges:
  - feed.y -> left.in
  - left.out -> ls.x
)",
                                        p.graph());
    if (old) setenv("AMENT_PREFIX_PATH", saved.c_str(), 1);
    else unsetenv("AMENT_PREFIX_PATH");
    CHECK(r.errors.empty());
    for (const auto& e : r.errors) std::printf("  %s\n", e.c_str());
    if (r.graph) {
        CHECK(block(r.graph->spec, "left__b") != nullptr);
        CHECK(r.graph->subgraphs.at(0).subgraph_file ==
              (prefix / "share/provider/subgraphs/chain.subgraph.yaml").lexically_normal().string());
    }
    // The editor's unsaved text of a project sub-graph is read instead of the file
    p.write("subgraphs/chain.subgraph.yaml", kChain);
    const std::string edited = std::string(kChain) + "  # edited\n";
    const auto u = fw::parse_graph_text(kParent, p.graph(), {{"subgraphs/chain.subgraph.yaml", edited}});
    CHECK(u.graph && u.graph->subgraphs.at(0).sha256 == fw::internal::sha256_hex(edited));
}

// A tree an installed package's sub-graph names relative to graphs/ is that package's (share/<pkg>/trees/), not the
// placing project's, and so are its SubTrees: orb_slam3_fw's SLAM sub-graph, placed from diffbot_fw, names
// trees/tracking/tracking.tree.yaml, which names trees/tracking/track_frame.tree.yaml
TEST_CASE(trees_of_a_pkg_sub_graph_are_the_package_s) {
    Project p;
    const fs::path prefix = p.root / "install";
    const fs::path share = prefix / "share" / "provider";
    fs::create_directories(share / "subgraphs");
    fs::create_directories(share / "trees" / "inner");
    std::ofstream(share / "subgraphs" / "treed.subgraph.yaml") << R"(version: 1
blocks:
  t: { tree: trees/inner/t.tree.yaml }
ports:
  inputs:
    in: { to: t.x }
  outputs:
    out: { from: t.out }
)";
    std::ofstream(share / "trees" / "inner" / "t.tree.yaml") << R"(version: 1
inputs:
  x: { type: fw/int32, mode: trigger, queue: { depth: 2, policy: drop_oldest } }
outputs:
  out: { type: fw/int32 }
root:
  SubTree: { tree: trees/inner/leaf.tree.yaml, x: "{x}", out: "{out}" }
)";
    // ... whose SubTree, named relative to graphs/ as its project did, is the package's too
    std::ofstream(share / "trees" / "inner" / "leaf.tree.yaml") << R"(version: 1
inputs:
  x: { type: fw/int32 }
outputs:
  out: { type: fw/int32 }
root:
  sg_twice: { x: "{x}", out: "{out}" }
)";
    const char* old = std::getenv("AMENT_PREFIX_PATH");
    const std::string saved = old ? old : "";
    setenv("AMENT_PREFIX_PATH", prefix.string().c_str(), 1);
    const auto r = fw::parse_graph_text(R"(version: 1
ros_distro: humble
boxes:
  box:
    blocks:
      feed: { algorithm: inc }
      left: { subgraph: pkg://provider/treed.subgraph.yaml }
      ls: { algorithm: left_sink }
edges:
  - feed.y -> left.in
  - left.out -> ls.x
)",
                                        p.graph());
    if (old) setenv("AMENT_PREFIX_PATH", saved.c_str(), 1);
    else unsetenv("AMENT_PREFIX_PATH");
    CHECK(r.errors.empty());
    for (const auto& e : r.errors) std::printf("  %s\n", e.c_str());
    if (r.graph) {
        const auto* t = block(r.graph->spec, "left__t");
        CHECK(t != nullptr && t->type == "pkg://provider/inner/t.tree.yaml" && t->tree != nullptr);
    }
}

TEST_CASE(a_graph_without_sub_graphs_is_unchanged) {
    Project p;
    const std::string text =
        "version: 1\nros_distro: humble\nboxes:\n  box:\n    blocks:\n      a: { algorithm: inc }\n      b: { algorithm: dbl }\n"
        "edges:\n  - a.y -> b.x\n";
    const auto r = fw::parse_graph_text(text, p.graph());
    CHECK(r.graph && r.graph->sha256 == fw::internal::sha256_hex(text));
    CHECK(r.graph && r.graph->subgraphs.empty() && r.graph->origins.empty());
    // A name with __ is still allowed in a graph, and an instance's flattened name cannot be taken twice
    p.write("subgraphs/chain.subgraph.yaml", kChain);
    const auto c = fw::parse_graph_text(
        "version: 1\nros_distro: humble\nboxes:\n  box:\n    blocks:\n      x__a: { algorithm: inc }\n"
        "      x: { subgraph: subgraphs/chain.subgraph.yaml }\n",
        p.graph());
    CHECK(has(c.errors, "block 'a' is named x__a in the graph, which declares that name already"));
}

// What reaches outside the box belongs to the parent: a ROS boundary (every instance would share its topic and
// service names) and robot://, which the parent connects to one of the instance's inputs
TEST_CASE(ros_blocks_and_robot_uris_belong_to_the_parent) {
    Project p;
    p.write("subgraphs/ros.subgraph.yaml", R"(version: 1
blocks:
  a: { algorithm: inc }
  out: { ros: nav_ros_out, topics: { cmd: /cmd_vel } }
edges:
  - a.y -> out.cmd
  - robot://r1/hardware -> a.hw
ports:
  inputs: { x: { to: a.x } }
)");
    const auto r = fw::parse_graph_text(R"(version: 1
ros_distro: humble
robots:
  r1: { kind: rover }
boxes:
  box:
    blocks:
      left: { subgraph: subgraphs/ros.subgraph.yaml }
)",
                                        p.graph());
    CHECK(has(r.errors, "block 'out': a ROS boundary belongs to the parent graph"));
    CHECK(has(r.errors, "edge 'robot://r1/hardware -> a.hw': robot:// belongs to the parent graph"));
    bool coded = true;
    for (const auto& d : r.diagnostics)
        if (d.message.find("belongs to the parent graph") != std::string::npos)
            coded = coded && d.where.rule == "subgraph_parent_key";
    CHECK(coded);
    // Through ports, the same blocks are fine: the ROS block and robot:// are the parent's
    p.write("subgraphs/clean.subgraph.yaml", R"(version: 1
blocks:
  a: { algorithm: inc }
ports:
  inputs: { x: { to: a.x }, hw: { to: a.hw } }
  outputs: { y: { from: a.y } }
)");
    const auto ok = fw::parse_graph_text(R"(version: 1
ros_distro: humble
robots:
  r1: { kind: rover }
boxes:
  box:
    blocks:
      left: { subgraph: subgraphs/clean.subgraph.yaml }
      out: { ros: nav_ros_out, topics: { cmd: /cmd_vel } }
edges:
  - left.y -> out.cmd
  - robot://r1/hardware -> left.hw
)",
                                         p.graph());
    CHECK(ok.errors.empty());
    for (const auto& e : ok.errors) std::printf("  %s\n", e.c_str());
}

TEST_CASE(hardware_sim_calls_serves_and_inner_taps) {
    Project p;
    // A drive loop with a device bound to the world, two blocks taking the robot's hardware, a call and a service
    p.write("subgraphs/drive.subgraph.yaml", R"(version: 1
blocks:
  wheels: { device: Wheels }
  speed: { algorithm: Speed }
  motors: { algorithm: Motors }
  loc: { algorithm: Loc }
edges:
  - wheels.speeds -> speed.speeds
ports:
  inputs:
    hw: { to: [speed.hw, motors.hw] }
  outputs:
    speeds: { from: wheels.speeds }
  calls:
    plan: { from: speed.plan }
  serves:
    pose: { to: loc.pose }
  sim:
    wheel_speeds: { bind: wheels.speeds }
    wheel_cmd: { bind: wheels.cmd }
)");
    // Nested: the outer passes its ports on to the inner instance
    p.write("subgraphs/outer.subgraph.yaml", R"(version: 1
blocks:
  d: { subgraph: drive.subgraph.yaml }
ports:
  inputs:
    hw: { to: d.hw }
  sim:
    joints: { bind: d.wheel_speeds }
    cmd: { bind: d.wheel_cmd }
)");
    const auto r = fw::parse_graph_text(R"(version: 1
ros_distro: humble
robots:
  r1: { kind: rover }
boxes:
  box:
    blocks:
      left:
        subgraph: subgraphs/drive.subgraph.yaml
        hardware: { max_speed: left_max_wheel }
        sim: { wheel_speeds: left_joints, wheel_cmd: left_wheels }
      nav:
        subgraph: subgraphs/outer.subgraph.yaml
        hardware: { max_speed: right_max_wheel }
        sim: { joints: right_joints, cmd: right_wheels }
      planner: { algorithm: Planner }
      asker: { algorithm: Asker }
edges:
  - robot://r1/hardware -> [left.hw, nav.hw]
  - left.plan -> planner.plan
  - asker.pose -> left.pose
taps:
  - { output: left/speed.cmd, record: true }
  - { trace: nav/d/loc, record: true }
  - { key: nav/d/loc/pose, publish: true }
)",
                                        p.graph());
    CHECK(r.errors.empty());
    for (const auto& e : r.errors) std::printf("  %s\n", e.c_str());
    if (!r.graph) return;
    const auto& g = r.graph->spec;
    // hardware: on the blocks robot:// reaches through the instance, and not on the others
    CHECK(block(g, "left__speed")->hardware == (std::map<std::string, std::string>{{"max_speed", "left_max_wheel"}}));
    CHECK(block(g, "left__motors")->hardware.at("max_speed") == "left_max_wheel");
    CHECK(block(g, "left__wheels")->hardware.empty() && block(g, "left__loc")->hardware.empty());
    CHECK(block(g, "nav__d__speed")->hardware.at("max_speed") == "right_max_wheel");
    // sim: through ports: sim:, nested too; the graph has a sim target since a block is bound
    CHECK(block(g, "left__wheels")->sim ==
          (std::map<std::string, std::string>{{"speeds", "left_joints"}, {"cmd", "left_wheels"}}));
    CHECK(block(g, "nav__d__wheels")->sim ==
          (std::map<std::string, std::string>{{"speeds", "right_joints"}, {"cmd", "right_wheels"}}));
    CHECK(g.sim.has_value());
    // calls out, service in
    const auto es = edge_set(g);
    CHECK(es.count("left__speed.plan -> planner.plan") && es.count("asker.pose -> left__loc.pose"));
    CHECK(es.count("robot://r1/hardware -> left__speed.hw") && es.count("robot://r1/hardware -> nav__d__motors.hw"));
    // taps of inner blocks
    CHECK(g.taps.size() == 3 && g.taps[0].output == "left__speed.cmd" && g.taps[1].trace == "nav__d__loc" &&
          g.taps[2].key == "nav__d__loc/pose");
    const auto& inst = r.graph->subgraphs;
    const auto left = std::find_if(inst.begin(), inst.end(),
                                   [](const fw::SubgraphInstance& i) { return i.name == "left"; });
    CHECK(left != inst.end() && left->calls.at("plan") == "left__speed.plan" &&
          left->serves.at("pose") == "left__loc.pose" && left->sim_bindings.at("wheel_cmd") == "left_wheels");
}

TEST_CASE(hardware_and_sim_mistakes) {
    Project p;
    p.write("subgraphs/chain.subgraph.yaml", kChain);
    p.write("subgraphs/nested.subgraph.yaml",
            "version: 1\nblocks:\n  x: { subgraph: chain.subgraph.yaml, sim: { a: b } }\n");
    const auto r = fw::parse_graph_text(R"(version: 1
ros_distro: humble
boxes:
  box:
    blocks:
      left:
        subgraph: subgraphs/chain.subgraph.yaml
        hardware: { max_speed: m }
        sim: { nope: res }
      n: { subgraph: subgraphs/nested.subgraph.yaml }
      feed: { algorithm: inc }
edges:
  - feed.y -> left.in
taps:
  - { output: left/zz.y }
  - { key: left/zz/k }
)",
                                        p.graph());
    CHECK(!r.graph);
    CHECK(has(
        r.errors,
        "sub-graph instance 'left' sim 'nope': subgraphs/chain.subgraph.yaml has no ports: sim: 'nope' (it has none)"));
    CHECK(has(r.errors, "has hardware:, and no robot://<robot>/hardware connection reaches its blocks"));
    CHECK(has(r.errors, "nested.subgraph.yaml:3:"));
    CHECK(has(r.errors, "sub-graph instance 'x': sim belongs to the parent graph"));
    CHECK(has(r.errors, "tap 'left/zz.y': no such block inside a sub-graph instance"));
    CHECK(has(r.errors, "tap key 'left/zz/k': no such behavior block inside a sub-graph instance"));
}

// A sub-graph's probes: sets of taps its author offers; the parent turns one on by name, and each entry is tapped
// with its switches; a tap of the same output takes both. Mistakes say what the probes are.
TEST_CASE(probes_of_a_sub_graph) {
    Project p;
    p.write("subgraphs/probed.subgraph.yaml", R"(version: 1
blocks:
  a: { algorithm: inc }
  b: { algorithm: dbl }
edges:
  - a.y -> b.x
ports:
  inputs:
    in: { to: a.x }
  outputs:
    out: { from: b.y }
probes:
  chain: [a.y, b.y]
  last: [b.y]
)");
    const std::string head = R"(version: 1
ros_distro: humble
boxes:
  box:
    blocks:
      feed: { algorithm: inc }
      left: { subgraph: subgraphs/probed.subgraph.yaml }
edges:
  - feed.y -> left.in
)";
    const auto r = fw::parse_graph_text(head + R"(taps:
  - { probe: left/chain, record: true }
  - { output: left/b.y, publish: true }
)",
                                        p.graph());
    CHECK(r.errors.empty());
    for (const auto& e : r.errors) std::printf("  %s\n", e.c_str());
    if (!r.graph) return;
    const auto& taps = r.graph->spec.taps;
    const auto at = [&](const std::string& out) {
        return std::find_if(taps.begin(), taps.end(), [&](const fw::TapSpec& t) { return t.output == out; });
    };
    CHECK(taps.size() == 2);
    CHECK(at("left__a.y") != taps.end() && at("left__a.y")->record && !at("left__a.y")->publish);
    CHECK(at("left__b.y") != taps.end() && at("left__b.y")->record && at("left__b.y")->publish);
    const auto& inst = r.graph->subgraphs.at(0);
    CHECK(inst.probes.at("chain") == (std::vector<std::string>{"left__a.y", "left__b.y"}));

    const auto bad = fw::parse_graph_text(head + R"(taps:
  - { probe: left/nope }
  - { probe: chain }
)",
                                          p.graph());
    CHECK(!bad.graph);
    CHECK(has(bad.errors,
              "tap probe 'left/nope': subgraphs/probed.subgraph.yaml has no probe 'nope' (its probes: chain, last)"));
    CHECK(has(bad.errors, "tap probe 'chain': a probe is named <instance>/<probe>"));
    p.write("subgraphs/probed.subgraph.yaml",
            "version: 1\nblocks:\n  a: { algorithm: inc }\nprobes:\n  x: [zz.y]\n  y: a.y\n");
    const auto inner = fw::parse_graph_text(head, p.graph());
    CHECK(has(inner.errors, "probes 'x': 'zz' is not a block of this sub-graph"));
    CHECK(has(inner.errors, "probes 'y' is a list of outputs"));
}

// Where a sub-graph's URIs resolve: out/state/data are the instance's own; a data://
// read falls back to the shared file, then the installed package's; an installed package's config:// is its own only
TEST_CASE(uri_paths_in_a_sub_graph_scope) {
    Project p;
    const std::string root = p.root.string(), rt = (p.root / "rt").string();
    const std::string share = (p.root / "install" / "share" / "provider").string();
    fs::create_directories(share + "/config");
    fs::create_directories(share + "/voc");
    fs::create_directories(share + "/data");
    std::ofstream(share + "/config/k.yaml") << "k: 1\n";
    std::ofstream(share + "/voc/v.bin") << "v";
    std::ofstream(share + "/data/seed.txt") << "package";
    fs::create_directories(root + "/config");
    std::ofstream(root + "/config/k.yaml") << "k: 2\n";  // the placing project's file of that name is not read
    const fw::UriScope own{"left", "", ""}, nested{"nav/left", "", ""}, installed{"slam", share, ""};
    // A project's sub-graph, dev workspace (runtime = root)
    CHECK(fw::resolve_uri_path(root, root, "out", "traj.txt", true, own) == root + "/out/left/traj.txt");
    CHECK(fw::resolve_uri_path(root, root, "state", "s.yaml", false, nested) == root + "/state/nav/left/s.yaml");
    CHECK(fw::resolve_uri_path(root, root, "data", "seed.txt", false, own) ==
          root + "/data/left/seed.txt");  // none yet
    fs::create_directories(root + "/data");
    std::ofstream(root + "/data/seed.txt") << "shared";
    CHECK(fw::resolve_uri_path(root, root, "data", "seed.txt", false, own) == root + "/data/seed.txt");
    CHECK(fw::resolve_uri_path(root, root, "data", "seed.txt", true, own) == root + "/data/left/seed.txt");
    fs::create_directories(root + "/data/left");
    std::ofstream(root + "/data/left/seed.txt") << "own";
    CHECK(fw::resolve_uri_path(root, root, "data", "seed.txt", false, own) == root + "/data/left/seed.txt");
    CHECK(fw::resolve_uri_path(root, root, "config", "k.yaml", false, own) == root + "/config/k.yaml");  // shared
    // An installed package's sub-graph: its config only, its files after the runtime folder's, writes in the runtime
    CHECK(fw::resolve_uri_path(root, rt, "config", "k.yaml", false, installed) == share + "/config/k.yaml");
    CHECK(fw::resolve_uri_path(root, root, "config", "k.yaml", false, installed) == share + "/config/k.yaml");
    CHECK(fw::resolve_uri_path(root, rt, "voc", "v.bin", false, installed) == share + "/voc/v.bin");
    fs::create_directories(rt + "/voc");
    std::ofstream(rt + "/voc/v.bin") << "mine";
    CHECK(fw::resolve_uri_path(root, rt, "voc", "v.bin", false, installed) == rt + "/voc/v.bin");
    CHECK(fw::resolve_uri_path(root, rt, "data", "seed.txt", false, installed) == share + "/data/seed.txt");
    CHECK(fw::resolve_uri_path(root, rt, "out", "traj.txt", true, installed) == rt + "/out/slam/traj.txt");
    // A resource's data:// file: the instance's own, first copied from the shared default
    std::string err;
    const std::string seeded = fw::seed_instance_data(root, rt, "seed.txt", installed, err);
    CHECK(err.empty() && seeded == rt + "/data/slam/seed.txt");
    std::ifstream in(seeded);
    std::string text;
    in >> text;
    CHECK(text == "package");
    // Without a scope, nothing changes
    CHECK(fw::resolve_uri_path(root, root, "out", "traj.txt", true) == root + "/out/traj.txt");
}

// Two instances of one sub-graph write their own files, and an installed package's file is a plugin instance of its
// own beside the placing project's of the same URI
TEST_CASE(sub_graph_uris_are_the_instance_s_and_the_package_s) {
    Project p;
    const fs::path prefix = p.root / "install";
    const fs::path share = prefix / "share" / "provider";
    const char* kWriter = R"(version: 1
blocks:
  a: { algorithm: inc }
  r: { algorithm: left_sink }
  w: { algorithm: right_sink }
edges:
  - a.y -> out://traj.txt
  - data://seed.txt:v -> r.x
  - voc://v.bin -> w.x
ports:
  inputs:
    in: { to: a.x }
)";
    p.write("subgraphs/writer.subgraph.yaml", kWriter);
    fs::create_directories(share / "subgraphs");
    std::ofstream(share / "subgraphs" / "writer.subgraph.yaml") << kWriter;
    const char* old = std::getenv("AMENT_PREFIX_PATH");
    const std::string saved = old ? old : "";
    setenv("AMENT_PREFIX_PATH", prefix.string().c_str(), 1);
    const auto r = fw::parse_graph_text(R"(version: 1
ros_distro: humble
boxes:
  box:
    blocks:
      feed: { algorithm: inc }
      left:  { subgraph: subgraphs/writer.subgraph.yaml }
      right: { subgraph: subgraphs/writer.subgraph.yaml }
      slam:  { subgraph: pkg://provider/writer.subgraph.yaml }
      top: { algorithm: inc }
      sink: { algorithm: left_sink }
edges:
  - feed.y -> [left.in, right.in, slam.in]
  - voc://v.bin -> sink.x
  - top.y -> out://traj.txt
)",
                                        p.graph());
    if (old) setenv("AMENT_PREFIX_PATH", saved.c_str(), 1);
    else unsetenv("AMENT_PREFIX_PATH");
    CHECK(r.errors.empty());
    for (const auto& e : r.errors) std::printf("  %s\n", e.c_str());
    if (!r.graph) return;
    auto g = r.graph->spec;
    fw::LoadReport report;
    fw::internal::expand_sources(g, report);
    CHECK(report.ok());
    for (const auto& e : report.errors) std::printf("  %s\n", e.c_str());
    const std::string root = p.root.string();
    auto path_of = [&](const std::string& name) {
        const auto* b = block(g, name);
        if (!b) std::printf("  no plugin instance %s\n", name.c_str());
        return b ? b->path : std::string("(none)");
    };
    CHECK(path_of("out://traj.txt") == root + "/out/traj.txt");
    CHECK(path_of("left:out://traj.txt") == root + "/out/left/traj.txt");
    CHECK(path_of("right:out://traj.txt") == root + "/out/right/traj.txt");
    CHECK(path_of("slam:out://traj.txt") == root + "/out/slam/traj.txt");
    CHECK(path_of("left:data://seed.txt") == root + "/data/left/seed.txt");
    // voc:// is shared by the project's instances and the graph; the installed package's is its own
    CHECK(path_of("voc://v.bin") == root + "/voc/v.bin");
    CHECK(path_of("provider:voc://v.bin") ==
          root + "/voc/v.bin");  // not in its share either: where it would be written
    CHECK(block(g, "left:voc://v.bin") == nullptr);
    CHECK(edge_set(g).count("left__a.y -> left:out://traj.txt.x") == 1);
    CHECK(edge_set(g).count("provider:voc://v.bin.v -> slam__w.x") == 1);
    CHECK(edge_set(g).count("voc://v.bin.v -> left__w.x") == 1);
}

// Every top-level instance has a config pin: config://<file> -> <instance>.config. Its file's
// keys are the config files the sub-graph reads (d/g.yaml for a nested instance d's); its config:// become the
// instance's own plugin instances with the overrides; mistakes are told at the pin
TEST_CASE(an_instance_s_config_pin) {
    Project p;
    fs::create_directories(p.root / "config");
    std::ofstream(p.root / "config" / "g.yaml") << "k: 1\n";
    p.write("subgraphs/inner.subgraph.yaml", R"(version: 1
blocks:
  s: { algorithm: sg_gained }
edges:
  - config://g.yaml -> s.gain
ports:
  inputs:
    in: { to: s.x }
)");
    p.write("subgraphs/outer.subgraph.yaml", R"(version: 1
blocks:
  s: { algorithm: sg_gained }
  d: { subgraph: subgraphs/inner.subgraph.yaml }
edges:
  - config://g.yaml -> s.gain
ports:
  inputs:
    in: { to: [s.x, d.in] }
)");
    const char* kGraph = R"(version: 1
ros_distro: humble
boxes:
  box:
    blocks:
      feed: { algorithm: inc }
      left:  { subgraph: subgraphs/outer.subgraph.yaml }
      right: { subgraph: subgraphs/outer.subgraph.yaml }
edges:
  - feed.y -> [left.in, right.in]
  - config://over.yaml#/left -> left.config
)";
    std::ofstream(p.root / "config" / "over.yaml") << "left:\n  g.yaml: { k: 5 }\n  d/g.yaml: { k: 6 }\n";
    auto r = fw::parse_graph_text(kGraph, p.graph());
    CHECK(r.errors.empty());
    for (const auto& e : r.errors) std::printf("  %s\n", e.c_str());
    if (!r.graph) return;
    const fw::SubgraphInstance* left = nullptr;
    for (const auto& i : r.graph->subgraphs)
        if (i.name == "left") left = &i;
    CHECK(left && left->config == "config://over.yaml#/left");
    CHECK(left && left->config_files.size() == 2 && left->config_files[0].key == "d/g.yaml" &&
          left->config_files[0].file == "g.yaml" && left->config_files[1].key == "g.yaml");
    auto g = r.graph->spec;
    fw::LoadReport report;
    fw::internal::expand_sources(g, report);
    CHECK(report.ok());
    for (const auto& e : report.errors) std::printf("  %s\n", e.c_str());
    const auto* own = block(g, "left:config://g.yaml");
    const auto* nested = block(g, "left__d:config://g.yaml");
    CHECK(own && own->overrides && own->overrides->pointer == "/left/g.yaml" && own->overrides->instance == "left" &&
          own->overrides->path == (p.root / "config" / "over.yaml").string());
    CHECK(nested && nested->overrides && nested->overrides->pointer == "/left/d~1g.yaml");
    CHECK(block(g, "config://g.yaml") != nullptr);  // right: no pin, the file shared
    CHECK(fw::Container(r.graph->spec).validate().ok());
    // Mistakes
    auto errors_of = [&](const std::string& graph, const std::string& over) {
        std::ofstream(p.root / "config" / "over.yaml") << over;
        return fw::parse_graph_text(graph, p.graph()).errors;
    };
    CHECK(has(
        errors_of(kGraph, "left:\n  gg.yaml: { k: 5 }\n"),
        "over.yaml:2:3: 'gg.yaml' is not a config file that subgraphs/outer.subgraph.yaml reads (it reads d/g.yaml, g.yaml)"));
    std::string other = kGraph;
    const std::string pin = "config://over.yaml#/left -> left.config";
    other.replace(other.find(pin), pin.size(), "feed.y -> left.config");
    CHECK(has(errors_of(other, "left: {}\n"), "an instance's config pin takes a config overrides file"));
    std::string twice = kGraph;
    twice += "  - config://over.yaml#/left -> right__s.gain\n";
    CHECK(has(errors_of(twice, "left: {}\n"), "a config overrides file feeds only config pins"));
    CHECK(has(errors_of(kGraph, "left: [1]\n"), "the overrides are a mapping of the config files"));
    p.write("subgraphs/pinned.subgraph.yaml",
            "version: 1\nblocks:\n  s: { algorithm: sg_gained }\nports:\n  inputs:\n    config: { to: s.x }\n");
    CHECK(has(
        fw::parse_graph_text(
            "version: 1\nros_distro: humble\nboxes:\n  box:\n    blocks:\n      a: { subgraph: subgraphs/pinned.subgraph.yaml }\n",
            p.graph())
            .errors,
        "'config' is every instance's own input"));
}

// What a project's files use of installed packages (package.xml must name them, fw pack's .deb depends on them): a
// block type another package lists, a pkg:// file and a plugin's URI prefix, each at the block it is in; a tree's node
// names; not what an installed sub-graph uses inside it, which is that package's
TEST_CASE(package_uses_and_package_xml) {
    fw::PackageIndex idx;
    fw::PackageManifest prov;
    prov.package = "provider";
    prov.blocks = {{"ProvAlgo", "/x/libprov.so"}, {"ProvLeaf", "/x/libprov.so"}};
    prov.plugins = {{"provmap", "/x/libprov.so"}};
    fw::PackageManifest own;
    own.package = "me";
    own.blocks = {{"MyAlgo", "/x/libme.so"}};
    idx.packages = {prov, own};
    const auto uses = fw::package_uses(R"(version: 1
boxes:
  b:
    blocks:
      a: { algorithm: ProvAlgo }
      m: { algorithm: MyAlgo }
      s: { subgraph: pkg://other/deep.subgraph.yaml }
      u: { algorithm: Unknown }
edges:
  - provmap://x.yaml -> a.map
  - config://a.yaml -> a.params
)",
                                       false, idx);
    auto has_use = [&](const std::vector<fw::PackageUse>& us, const std::string& pkg, const std::string& block,
                       const std::string& what) {
        for (const auto& u : us)
            if (u.package == pkg && u.block == block && u.what == what) return true;
        return false;
    };
    CHECK(uses.size() == 4);
    CHECK(has_use(uses, "provider", "a", "block type 'ProvAlgo'"));
    CHECK(has_use(uses, "me", "m", "block type 'MyAlgo'"));
    CHECK(has_use(uses, "other", "s", "pkg://other/deep.subgraph.yaml"));
    CHECK(has_use(uses, "provider", "", "provmap://"));
    const auto in_tree = fw::package_uses(
        "version: 1\ninputs:\n  ProvAlgo: { type: fw/int }\nroot:\n  Sequence:\n    children:\n"
        "      - ProvLeaf: { x: \"{x}\" }\n      - SubTree: { tree: pkg://other/t.tree.yaml }\n",
        true, idx);
    CHECK(in_tree.size() == 2 && has_use(in_tree, "provider", "", "block type 'ProvLeaf'") &&
          has_use(in_tree, "other", "", "pkg://other/t.tree.yaml"));

    Project p;
    const fs::path xml = p.root / "package.xml";
    std::ofstream(xml) << "<package format=\"3\">\n  <name>me</name>\n  <!-- <depend>other</depend> -->\n"
                          "  <exec_depend>provider</exec_depend>\n  <depend> fw </depend>\n</package>\n";
    const auto px = fw::read_package_xml(xml.string());
    CHECK(px && px->name == "me" && px->depends == (std::set<std::string>{"provider", "fw"}));
    const auto missing = fw::undeclared_uses(uses, *px);
    CHECK(missing.size() == 1 && missing[0].package == "other");
    const auto w = fw::package_depend_warnings(missing);
    CHECK(w.size() == 1 && w[0].severity == fw::Severity::warning && w[0].where.rule == "package_depend" &&
          w[0].where.blocks == std::vector<std::string>{"s"});
    CHECK(w.size() == 1 && w[0].message.find("package.xml does not name other, which this graph uses: "
                                             "pkg://other/deep.subgraph.yaml (s)") == 0);
    CHECK(!fw::read_package_xml((p.root / "none.xml").string()));
}

int main() {
    fw::register_config_source();
    return fwtest::run_all();
}
