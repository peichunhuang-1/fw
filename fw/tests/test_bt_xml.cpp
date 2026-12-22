// BT.CPP XML import / export: the node and parameter mapping, literals, keys, SubTrees and their
// interfaces, includes, what is not supported, the fw: comment, writing the files, and export -> import.

#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>

#include "check.hpp"
#include "fw/tree_file.hpp"
#include "../src/bt_xml.hpp"

namespace fs = std::filesystem;
using fw::btxml::Catalog;
using fw::btxml::PortDir;

namespace {

fs::path scratch() {
    static const fs::path d = [] {
        auto p = fs::temp_directory_path() / ("fw_bt_xml_" + std::to_string(::getpid()));
        fs::remove_all(p);
        fs::create_directories(p / "graphs");
        return p;
    }();
    return d;
}

std::string graphs() { return (scratch() / "graphs").string(); }

std::string put(const std::string& name, const std::string& text) {
    const auto p = scratch() / name;
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << text;
    return p.string();
}

std::string read(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::stringstream s;
    s << f.rdbuf();
    return s.str();
}

bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

bool any_note(const std::vector<fw::btxml::Note>& v, const std::string& part) {
    for (const auto& n : v)
        if (has(n.message, part)) return true;
    return false;
}

std::string notes(const std::vector<fw::btxml::Note>& v) {
    std::string s;
    for (const auto& n : v) s += n.file + ":" + std::to_string(n.line) + ": " + n.message + "\n";
    return s;
}

const std::string& file_of(const fw::btxml::ImportResult& r, const std::string& path) {
    static const std::string none;
    for (const auto& [p, t] : r.files)
        if (p == path) return t;
    return none;
}

Catalog catalog() {
    Catalog c;
    c["MoveTo"] = {"stateful",
                   {{"goal", "geometry_msgs/msg/PoseStamped", PortDir::in},
                    {"speed", "fw/float64", PortDir::in},
                    {"label", "fw/string", PortDir::in},
                    {"result", "fw/int32", PortDir::out}}};
    c["IsNear"] = {"condition",
                   {{"goal", "geometry_msgs/msg/PoseStamped", PortDir::in}, {"dist", "fw/float64", PortDir::in}}};
    c["Count"] = {"action", {{"n", "fw/int32", PortDir::inout}}};
    return c;
}

const char* kHead = "<?xml version=\"1.0\"?>\n<root BTCPP_format=\"4\" main_tree_to_execute=\"main\">\n";

std::string port(const fw::TreeNode& n, const std::string& name) {
    for (const auto& [k, v] : n.ports)
        if (k == name)
            return v.is_key ? "{" + v.key + "}"
                            : (v.literal.quoted ? "\"" + v.literal.scalar + "\"" : v.literal.scalar);
    return "<none>";
}

}  // namespace

TEST_CASE(builtin_nodes_and_parameters) {
    const auto xml = put("a.xml", std::string(kHead) + R"(
  <BehaviorTree ID="main">
    <Sequence name="top">
      <Timeout msec="500"><AlwaysSuccess/></Timeout>
      <Delay delay_msec="0"><AlwaysFailure name="af"/></Delay>
      <Sleep msec="1500"/>
      <Repeat num_cycles="-1"><AlwaysSuccess/></Repeat>
      <RetryUntilSuccessful num_attempts="3"><AlwaysSuccess/></RetryUntilSuccessful>
      <Parallel success_count="1" failure_count="-1"><AlwaysSuccess/><AlwaysSuccess/></Parallel>
      <ParallelAll max_failures="2"><AlwaysSuccess/><AlwaysSuccess/></ParallelAll>
      <RunOnce then_skip="false"><AlwaysSuccess/></RunOnce>
      <SkipUnlessUpdated entry="{goal}"><Action ID="MoveTo" goal="{goal}" speed="1.5" label="1.5" result="{r}"/></SkipUnlessUpdated>
      <WaitValueUpdate entry="goal"><AlwaysSuccess/></WaitValueUpdate>
      <SetBlackboard value="42" output_key="answer"/>
      <SetBlackboard name="copy" value="{answer}" output_key="{other}"/>
      <Switch2 variable="{answer}" case_1="1" case_2="two"><AlwaysSuccess/><AlwaysSuccess/><AlwaysFailure/></Switch2>
      <IfThenElse><Condition ID="IsNear" goal="{goal}" dist="0.5"/><AlwaysSuccess/></IfThenElse>
      <ReactiveFallback><AlwaysFailure/><KeepRunningUntilFailure><Inverter><AlwaysFailure/></Inverter></KeepRunningUntilFailure></ReactiveFallback>
    </Sequence>
  </BehaviorTree>
</root>)");
    auto r = fw::btxml::import_xml(xml, "trees/a", catalog());
    CHECK(r.report.errors.empty());
    if (!r.report.errors.empty()) std::fprintf(stderr, "%s", notes(r.report.errors).c_str());
    CHECK(r.files.size() == 1 && r.files[0].first == "trees/a/main.tree.yaml");
    const auto& text = file_of(r, "trees/a/main.tree.yaml");
    CHECK(has(text, "duration: 500ms") && has(text, "delay: 0") && has(text, "duration: 1500ms"));
    CHECK(has(text, "entry: goal") && has(text, "variable: \"{answer}\"") && has(text, "output_key: other"));

    // It is a tree file fw reads, and says what the XML said
    auto parsed = fw::parse_tree_text(text, graphs(), "trees/a/main.tree.yaml");
    CHECK(parsed.tree != nullptr);
    if (!parsed.tree) {
        for (const auto& e : parsed.errors) std::fprintf(stderr, "%s\n", e.c_str());
        std::fprintf(stderr, "%s", text.c_str());
        return;
    }
    const auto& root = parsed.tree->root;
    CHECK(root.kind == "Sequence" && root.name == "top" && root.children.size() == 15);
    const auto& c = root.children;
    CHECK(c[0].kind == "Timeout" && c[0].duration == std::chrono::milliseconds(500));
    CHECK(c[1].kind == "Delay" && c[1].duration == fw::Duration(0) && c[1].children[0].name == "af");
    CHECK(c[2].kind == "Sleep" && c[2].duration == std::chrono::milliseconds(1500));
    CHECK(c[3].count == -1 && c[4].count == 3);
    CHECK(c[5].success_count == 1 && c[5].failure_count == -1 && c[6].max_failures == 2);
    CHECK(!c[7].then_skip);
    CHECK(c[8].key == "goal" && c[8].children[0].kind == "MoveTo" && c[9].key == "goal");
    const auto& mv = c[8].children[0];
    // The float64 port's literal is plain, the string port's quoted
    CHECK(port(mv, "goal") == "{goal}" && port(mv, "speed") == "1.5" && port(mv, "label") == "\"1.5\"" &&
          port(mv, "result") == "{r}");
    CHECK(c[10].key == "answer" && !c[10].value.is_key && c[10].value.literal.scalar == "42" &&
          !c[10].value.literal.quoted);
    CHECK(c[11].name == "copy" && c[11].value.is_key && c[11].value.key == "answer" && c[11].key == "other");
    CHECK(c[12].kind == "Switch2" && c[12].key == "answer" && c[12].cases.size() == 2 &&
          c[12].cases[0].literal.scalar == "1" && !c[12].cases[0].literal.quoted && c[12].cases[1].literal.quoted);
    CHECK(c[13].children[0].kind == "IsNear" && port(c[13].children[0], "dist") == "0.5");
    CHECK(c[14].children[1].kind == "KeepRunningUntilFailure" && c[14].children[1].children[0].kind == "Inverter");
    CHECK(r.report.warnings.empty() && r.report.scaffold.empty());
    if (!r.report.warnings.empty()) std::fprintf(stderr, "%s", notes(r.report.warnings).c_str());
    // A root tree has no interface: keys only read are its candidates (goal); r and answer are written
    CHECK(r.report.candidates.size() == 1 && r.report.candidates[0].first == "trees/a/main.tree.yaml" &&
          r.report.candidates[0].second == std::vector<std::string>{"goal"});
}

TEST_CASE(names_literals_and_unknown_leaves) {
    const auto xml = put("b.xml", std::string(kHead) + R"(
  <TreeNodesModel>
    <Action ID="Dock"><input_port name="station" type="int"/><output_port name="ok" type="bool"/><inout_port name="tries" type="std::__cxx11::basic_string&lt;char, std::char_traits&lt;char&gt;, std::allocator&lt;char&gt; &gt;"/></Action>
  </TreeNodesModel>
  <BehaviorTree ID="main">
    <Sequence name="Go to goal">
      <Dock name="d" station="3" ok="{ok}" tries="{=}"/>
      <Dock name="d" station="4"/>
      <Condition ID="Ready" mode="fast" level="2" flag="true" note="a: b"/>
    </Sequence>
  </BehaviorTree>
</root>)");
    auto r = fw::btxml::import_xml(xml, "", catalog());
    CHECK(r.report.errors.empty());
    CHECK(r.files.size() == 1 && r.files[0].first == "main.tree.yaml");
    // A name that is not an instance name, or is used twice, gets the default one
    CHECK(any_note(r.report.dropped, "'Go to goal' is not an instance name") &&
          any_note(r.report.dropped, "'d' is used twice"));
    const auto& text = file_of(r, "main.tree.yaml");
    auto parsed = fw::parse_tree_text(text, graphs(), "main.tree.yaml");
    CHECK(parsed.tree != nullptr);
    if (!parsed.tree) return;
    const auto& root = parsed.tree->root;
    CHECK(root.name == "Sequence" && root.children[0].name == "d" && root.children[1].name == "Dock");
    // X4: {=} is the port's own name; X3 with a model: an int port's literal is plain
    CHECK(port(root.children[0], "tries") == "{tries}" && port(root.children[0], "station") == "3");
    // No model, no manifest: numbers and bools plain, the rest quoted
    const auto& ready = root.children[2];
    CHECK(port(ready, "mode") == "\"fast\"" && port(ready, "level") == "2" && port(ready, "flag") == "true" &&
          port(ready, "note") == "\"a: b\"");
    // Placeholders, with fw scaffold commands
    CHECK(any_note(r.report.warnings, "'Dock'") && any_note(r.report.warnings, "'Ready'"));
    CHECK(r.report.scaffold.size() == 2);
    CHECK(r.report.scaffold.size() == 2 &&
          r.report.scaffold[0] ==
              "fw scaffold Dock --kind bt_action --input station=fw/int32 --output ok=fw/bool --inout tries=fw/string");
    CHECK(r.report.scaffold.size() == 2 && has(r.report.scaffold[1], "fw scaffold Ready --kind bt_condition") &&
          has(r.report.scaffold[1], "direction not known") && has(r.report.scaffold[1], "mode, level, flag, note"));
}

TEST_CASE(subtrees_interfaces_and_autoremap) {
    const auto xml = put("c.xml", std::string(kHead) + R"(
  <TreeNodesModel>
    <SubTree ID="common__park"><input_port name="spot" type="fw/int32"/><output_port name="done" type="bool"/></SubTree>
  </TreeNodesModel>
  <BehaviorTree ID="main">
    <Sequence>
      <SubTree ID="approach" goal="{target}" result="{r}" speed="0.5"/>
      <SubTree ID="common__park" _autoremap="true"/>
      <SubTree ID="common__park" spot="7" _autoremap="1"/>
    </Sequence>
  </BehaviorTree>
  <BehaviorTree ID="approach">
    <MoveTo goal="{goal}" speed="{speed}" result="{result}"/>
  </BehaviorTree>
  <BehaviorTree ID="common__park">
    <Count n="{spot}"/>
  </BehaviorTree>
</root>)");
    auto r = fw::btxml::import_xml(xml, "trees", catalog());
    CHECK(r.report.errors.empty());
    if (!r.report.errors.empty()) std::fprintf(stderr, "%s", notes(r.report.errors).c_str());
    CHECK(r.files.size() == 3);
    const auto& app = file_of(r, "trees/approach.tree.yaml");
    // Names from the calls, direction and type from the leaves the manifest knows
    CHECK(has(app, "inputs:\n  goal: { type: geometry_msgs/msg/PoseStamped }\n  speed: { type: fw/float64 }\n"));
    CHECK(has(app, "outputs:\n  result: { type: fw/int32 }\n"));
    // ... and from the model; X1 C++ names become type IDs
    const auto& park = file_of(r, "trees/common/park.tree.yaml");
    CHECK(has(park, "inputs:\n  spot: { type: fw/int32 }\n") && has(park, "outputs:\n  done: { type: fw/bool }\n"));
    const auto& main = file_of(r, "trees/main.tree.yaml");
    CHECK(has(main, "tree: trees/approach.tree.yaml") && has(main, "tree: trees/common/park.tree.yaml"));
    CHECK(has(main, "speed: 0.5"));  // the interface's type: a float64
    // _autoremap writes each remap; one written stays
    const std::string pad(10, ' ');
    CHECK(has(main, "spot: \"{spot}\"\n" + pad + "done: \"{done}\"") &&
          has(main, "spot: 7\n" + pad + "done: \"{done}\""));
    // The files fw reads, SubTrees included
    for (const auto& [path, text] : r.files) put("graphs/" + path, text);
    auto parsed = fw::parse_tree_file(graphs(), "trees/main.tree.yaml");
    CHECK(parsed.tree != nullptr);
    for (const auto& e : parsed.errors) std::fprintf(stderr, "%s\n", e.c_str());
    if (parsed.tree) {
        const auto& sub = parsed.tree->root.children[0];
        CHECK(sub.cls == fw::TreeNodeClass::subtree && sub.subtree && sub.subtree->inputs.size() == 2 &&
              sub.subtree->outputs.size() == 1);
    }
    // main: target read (an input of approach), r written, spot and done: candidates are target and spot
    CHECK(r.report.candidates.size() == 1 &&
          r.report.candidates[0].second == (std::vector<std::string>{"spot", "target"}));

    // _autoremap of a tree whose interface nothing says
    const auto xml2 = put("c2.xml", std::string(kHead) + R"(
  <BehaviorTree ID="main"><SubTree ID="s" _autoremap="true"/></BehaviorTree>
  <BehaviorTree ID="s"><AlwaysSuccess/></BehaviorTree>
</root>)");
    auto r2 = fw::btxml::import_xml(xml2, "trees", catalog());
    CHECK(any_note(r2.report.errors, "_autoremap") && r2.files.empty());

    // A SubTree that refers back
    const auto xml3 = put("c3.xml", std::string(kHead) + R"(
  <BehaviorTree ID="main"><SubTree ID="s"/></BehaviorTree>
  <BehaviorTree ID="s"><SubTree ID="main" x="{y}"/></BehaviorTree>
</root>)");
    auto r3 = fw::btxml::import_xml(xml3, "trees", catalog());
    CHECK(any_note(r3.report.errors, "runs itself"));
}

TEST_CASE(includes) {
    put("inc/sub/part.xml", std::string(kHead) + R"(<BehaviorTree ID="part"><AlwaysSuccess/></BehaviorTree></root>)");
    const auto main = put("inc/main.xml", std::string(kHead) + R"(
  <include path="sub/part.xml"/>
  <BehaviorTree ID="main"><SubTree ID="part"/></BehaviorTree>
</root>)");
    auto r = fw::btxml::import_xml(main, "trees", catalog());
    CHECK(r.report.errors.empty() && r.files.size() == 2);
    put("inc/loop_a.xml",
        std::string(kHead) +
            R"(<include path="loop_b.xml"/><BehaviorTree ID="a"><AlwaysSuccess/></BehaviorTree></root>)");
    put("inc/loop_b.xml", std::string(kHead) + R"(<include path="loop_a.xml"/></root>)");
    auto loop = fw::btxml::import_xml((scratch() / "inc/loop_a.xml").string(), "trees", catalog());
    CHECK(any_note(loop.report.errors, "includes itself"));
    const auto pkg = put("inc/pkg.xml",
                         std::string(kHead) + R"(<include ros_pkg="nav2" path="x.xml"/><include path="nope.xml"/>
  <BehaviorTree ID="m"><AlwaysSuccess/></BehaviorTree></root>)");
    auto rp = fw::btxml::import_xml(pkg, "trees", catalog());
    CHECK(any_note(rp.report.errors, "ros_pkg") && any_note(rp.report.errors, "cannot read"));
}

TEST_CASE(not_supported) {
    const auto xml = put("d.xml", std::string(kHead) + R"(
  <BehaviorTree ID="main">
    <Sequence _description="the top">
      <Script code="x := 1"/>
      <Precondition if="x == 1" else="FAILURE"><AlwaysSuccess/></Precondition>
      <AlwaysSuccess _skipIf="x == 2"/>
      <SetBlackboard value="1" output_key="{@g}"/>
      <Repeat num_cycles="{n}"><AlwaysSuccess/></Repeat>
      <Inverter><AlwaysSuccess/><AlwaysSuccess/></Inverter>
      <Timeout msec="1.5s"><AlwaysSuccess/></Timeout>
      <Timeout msec="99999999999999999999999"><AlwaysSuccess/></Timeout>
      <Sequence bogus="1"><AlwaysSuccess/></Sequence>
      <Switch2 variable="mode" case_1="a" case_2="b"><AlwaysSuccess/><AlwaysSuccess/><AlwaysSuccess/></Switch2>
      <Delay><AlwaysSuccess/></Delay>
      <MyDecorator><AlwaysSuccess/></MyDecorator>
    </Sequence>
  </BehaviorTree>
  <BehaviorTree ID="bad id"><AlwaysSuccess/></BehaviorTree>
  <BehaviorTree ID="two"><AlwaysSuccess/><AlwaysSuccess/></BehaviorTree>
</root>)");
    auto r = fw::btxml::import_xml(xml, "trees", catalog());
    const auto& e = r.report.errors;
    CHECK(r.files.empty());
    CHECK(any_note(r.report.dropped, "scripts are not supported") && any_note(r.report.dropped, "_description"));
    CHECK(any_note(e, "fw has no <Precondition>") && any_note(e, "Precondition is a script"));
    CHECK(any_note(e, "_skipIf: pre / post conditions"));
    CHECK(any_note(e, "root blackboard key"));
    CHECK(any_note(e, "num_cycles is a constant"));
    CHECK(any_note(e, "decorator: it has one child, not 2"));
    CHECK(any_note(e, "msec is a number of milliseconds"));
    CHECK(any_note(e, "msec is too large a number of milliseconds"));  // told, not thrown
    CHECK(any_note(e, "has no attribute 'bogus'"));
    CHECK(any_note(e, "variable names a key"));
    CHECK(any_note(e, "<Delay> needs delay_msec"));
    CHECK(any_note(e, "fw has no <MyDecorator>"));
    CHECK(any_note(e, "BehaviorTree ID 'bad id'"));
    CHECK(any_note(e, "has 2 root nodes"));
    for (const auto& n : e) CHECK(n.line > 0);  // Each with its line

    auto v3 = fw::btxml::import_xml(
        put("v3.xml", "<root main_tree_to_execute=\"m\"><BehaviorTree ID=\"m\"><AlwaysSuccess/></BehaviorTree></root>"),
        "trees", catalog());
    CHECK(any_note(v3.report.errors, "BTCPP_format=\"4\"") && any_note(v3.report.errors, "Groot2"));
    auto bad = fw::btxml::import_xml(put("bad.xml", "<root BTCPP_format=\"4\"><BehaviorTree"), "trees", catalog());
    CHECK(any_note(bad.report.errors, "not well-formed"));
}

TEST_CASE(writing_and_force) {
    const auto xml = put("e.xml",
                         std::string(kHead) + R"(<BehaviorTree ID="w"><AlwaysSuccess/></BehaviorTree></root>)");
    auto r = fw::btxml::import_xml(xml, "trees/w", catalog());
    auto written = fw::btxml::write_import(r, graphs(), false);
    CHECK(written == std::vector<std::string>{"trees/w/w.tree.yaml"});
    const auto f = scratch() / "graphs/trees/w/w.tree.yaml";
    std::ofstream(f, std::ios::binary) << "mine\n";
    auto again = fw::btxml::import_xml(xml, "trees/w", catalog());
    CHECK(fw::btxml::write_import(again, graphs(), false).empty() && any_note(again.report.errors, "--force"));
    CHECK(again.report.exist == std::vector<std::string>{"trees/w/w.tree.yaml"});  // what to ask about before --force
    CHECK(read(f) == "mine\n");
    auto forced = fw::btxml::import_xml(xml, "trees/w", catalog());
    CHECK(fw::btxml::write_import(forced, graphs(), true).size() == 1 && has(read(f), "AlwaysSuccess"));
    CHECK(forced.report.exist.empty());
}

TEST_CASE(export_then_import) {
    put("graphs/trees/x/sub.tree.yaml", R"(version: 1
inputs:
  goal: { type: geometry_msgs/msg/PoseStamped }
outputs:
  result: { type: fw/int32 }
root:
  MoveTo: { name: mv, goal: "{goal}", speed: 0.25, label: "hi there", result: "{result}" }
)");
    put("graphs/trees/x/nav.tree.yaml", R"(version: 1
# the goal ticks the tree
inputs:
  goal: { type: geometry_msgs/msg/PoseStamped, mode: trigger, queue: { depth: 4, policy: drop_oldest } }
  speed: { type: fw/float64, init: 0.5 }
outputs:
  r: { type: fw/int32 }
blackboard:
  tries: { type: fw/int32, init: 0 }
tick: { period: 100ms }
root:
  Sequence:
    name: main
    children:
      - Timeout: { duration: 2s, child: { SubTree: { name: go, tree: trees/x/sub.tree.yaml, goal: "{goal}", result: "{r}" } } }
      - Delay: { delay: 250ms, child: { Count: { n: "{tries}" } } }
      - SkipUnlessUpdated: { entry: goal, child: { IsNear: { goal: "{goal}", dist: 1 } } }
      - SetBlackboard: { value: 3, output_key: tries }
      - Switch2: { variable: "{tries}", case_1: 1, case_2: 2, children: [ { AlwaysSuccess: {} }, { AlwaysSuccess: {} }, { Sleep: { duration: 0 } } ] }
)");
    auto ex = fw::btxml::export_tree(graphs(), "trees/x/nav.tree.yaml", catalog());
    CHECK(ex.report.errors.empty());
    if (!ex.report.errors.empty()) std::fprintf(stderr, "%s", notes(ex.report.errors).c_str());
    const auto& x = ex.xml;
    CHECK(has(x, "<root BTCPP_format=\"4\" main_tree_to_execute=\"x__nav\">"));  // __ for /
    CHECK(has(x, "<BehaviorTree ID=\"x__nav\">") && has(x, "<BehaviorTree ID=\"x__sub\">"));
    CHECK(has(x, "<Timeout name=\"Timeout\" msec=\"2000\">") && has(x, "<Delay name=\"Delay\" delay_msec=\"250\">"));
    CHECK(has(x, "<SubTree ID=\"x__sub\" name=\"go\" goal=\"{goal}\" result=\"{r}\"/>"));
    CHECK(has(x, "<SkipUnlessUpdated name=\"SkipUnlessUpdated\" entry=\"{goal}\">"));
    CHECK(has(x, "<SetBlackboard name=\"SetBlackboard\" value=\"3\" output_key=\"tries\"/>"));
    CHECK(has(x, "variable=\"{tries}\" case_1=\"1\" case_2=\"2\"") && has(x, "<Sleep name=\"Sleep\" msec=\"0\"/>"));
    CHECK(has(x, "<MoveTo name=\"mv\" goal=\"{goal}\" speed=\"0.25\" label=\"hi there\" result=\"{result}\"/>"));
    // Models of the leaves and the SubTree's interface
    CHECK(has(x, "<Action ID=\"MoveTo\">") &&
          has(x, "<input_port name=\"goal\" type=\"geometry_msgs/msg/PoseStamped\"/>"));
    CHECK(has(x, "<Condition ID=\"IsNear\">") && has(x, "<inout_port name=\"n\" type=\"fw/int32\"/>"));
    CHECK(has(x, "<SubTree ID=\"x__sub\">") && has(x, "<output_port name=\"result\" type=\"fw/int32\"/>"));
    // The fw sections as written
    CHECK(has(x, "fw: what only fw tree files have") && has(x, "tick: { period: 100ms }") &&
          has(x, "queue: { depth: 4, policy: drop_oldest }"));

    // Back again, into another folder: the same trees
    const auto xml = put("exported.xml", x);
    auto im = fw::btxml::import_xml(xml, "trees/y", catalog());
    CHECK(im.report.errors.empty() && im.report.candidates.empty());
    if (!im.report.errors.empty()) std::fprintf(stderr, "%s", notes(im.report.errors).c_str());
    CHECK(im.files.size() == 2);
    // ID x__nav -> trees/y/x/nav.tree.yaml; SubTree paths follow
    for (const auto& [path, text] : im.files) put("graphs/" + path, text);
    auto a = fw::parse_tree_file(graphs(), "trees/x/nav.tree.yaml");
    auto b = fw::parse_tree_file(graphs(), "trees/y/x/nav.tree.yaml");
    CHECK(a.tree && b.tree);
    for (const auto& e : b.errors) std::fprintf(stderr, "%s\n", e.c_str());
    if (!a.tree || !b.tree) return;
    CHECK(b.tree->inputs.size() == 2 && b.tree->inputs[0].mode == fw::TreeInputMode::trigger &&
          b.tree->inputs[0].queue && b.tree->inputs[0].queue->depth == 4 && b.tree->inputs[1].init);
    CHECK(b.tree->tick_period == std::chrono::milliseconds(100) && b.tree->blackboard.size() == 1 &&
          b.tree->outputs.size() == 1);
    std::function<bool(const fw::TreeNode&, const fw::TreeNode&)> same = [&](const fw::TreeNode& p,
                                                                             const fw::TreeNode& q) {
        if (p.kind != q.kind || p.name != q.name || p.count != q.count || p.duration != q.duration || p.key != q.key ||
            p.success_count != q.success_count || p.then_skip != q.then_skip || p.ports.size() != q.ports.size() ||
            p.cases.size() != q.cases.size() || p.children.size() != q.children.size())
            return false;
        for (std::size_t i = 0; i < p.ports.size(); ++i)
            if (p.ports[i].first != q.ports[i].first || port(p, p.ports[i].first) != port(q, q.ports[i].first))
                return false;
        if (p.cls == fw::TreeNodeClass::subtree &&
            (!p.subtree || !q.subtree || !same(p.subtree->root, q.subtree->root) ||
             q.tree_path != "trees/y/x/sub.tree.yaml"))
            return false;
        for (std::size_t i = 0; i < p.children.size(); ++i)
            if (!same(p.children[i], q.children[i])) return false;
        return true;
    };
    CHECK(same(a.tree->root, b.tree->root));
    // And once more: the XML is the same
    auto ex2 = fw::btxml::export_tree(graphs(), "trees/y/x/nav.tree.yaml", catalog());
    CHECK(ex2.report.errors.empty());
    CHECK(has(ex2.xml, "<root BTCPP_format=\"4\" main_tree_to_execute=\"y__x__nav\">") &&
          has(ex2.xml, "msec=\"2000\""));
}

TEST_CASE(export_problems) {
    put("graphs/trees/p/q.tree.yaml", R"(version: 1
blackboard:
  g: { type: fw/int32 }
root:
  Sequence:
    children:
      - Timeout: { duration: 1500us, child: { AlwaysSuccess: {} } }
      - Unknown: { cfg: { a: 1 }, x: "{g}" }
)");
    auto ex = fw::btxml::export_tree(graphs(), "trees/p/q.tree.yaml", catalog());
    CHECK(any_note(ex.report.errors, "whole milliseconds") && ex.xml.empty());
    CHECK(any_note(ex.report.dropped, "cfg"));
    CHECK(any_note(ex.report.warnings, "'Unknown'"));
    // Two files with one ID
    put("graphs/z.tree.yaml", "version: 1\nroot: { AlwaysSuccess: {} }\n");
    put("graphs/trees/z.tree.yaml", "version: 1\nroot: { SubTree: { tree: z.tree.yaml } }\n");
    auto two = fw::btxml::export_tree(graphs(), "trees/z.tree.yaml", catalog());
    CHECK(any_note(two.report.errors, "both become BehaviorTree ID 'z'"));
    // What the ID cannot carry back, or BT.CPP cannot take
    put("graphs/trees/a__b.tree.yaml", "version: 1\nroot: { AlwaysSuccess: {} }\n");
    CHECK(
        any_note(fw::btxml::export_tree(graphs(), "trees/a__b.tree.yaml", catalog()).report.errors, "cannot hold __"));
    put("graphs/trees/k_/m.tree.yaml", "version: 1\nroot: { AlwaysSuccess: {} }\n");
    CHECK(any_note(fw::btxml::export_tree(graphs(), "trees/k_/m.tree.yaml", catalog()).report.errors, "'k___m'"));
    put("graphs/trees/nav.v2.tree.yaml", "version: 1\nroot: { AlwaysSuccess: {} }\n");
    auto dotted = fw::btxml::export_tree(graphs(), "trees/nav.v2.tree.yaml", catalog());
    CHECK(any_note(dotted.report.errors, "BT.CPP does not take '.'") && dotted.xml.empty());
    // A tree file with errors is not exported
    put("graphs/trees/broken.tree.yaml", "version: 1\nroot: { Sequence: {} }\n");
    auto broken = fw::btxml::export_tree(graphs(), "trees/broken.tree.yaml", catalog());
    CHECK(!broken.report.errors.empty() && broken.report.errors[0].file == "trees/broken.tree.yaml" &&
          broken.report.errors[0].line > 0);
}

// __ in an ID is a folder; / and ___ are refused. W5: the only tree may go without ID
TEST_CASE(port_names_fw_cannot_write) {
    // BT.CPP takes goal-x as a port's name; a tree file with it would not be read
    auto r = fw::btxml::import_xml(put("p.xml", std::string(kHead) + R"(
  <BehaviorTree ID="main"><Sequence>
    <MoveTo goal="{goal}" goal-x="1"/>
    <SubTree ID="sub" to.dock="{goal}" speed="{sp-1}"/>
  </Sequence></BehaviorTree>
  <BehaviorTree ID="sub"><AlwaysSuccess/></BehaviorTree>
  <TreeNodesModel><SubTree ID="sub"><input_port name="at:end"/></SubTree></TreeNodesModel>
</root>)"),
                                   "trees", catalog());
    const auto& e = r.report.errors;
    CHECK(any_note(e, "<MoveTo> port 'goal-x' is not a name in fw (letters, digits and _"));
    CHECK(any_note(e, "<SubTree> port 'to.dock' is not a name in fw"));
    CHECK(any_note(e, "<SubTree> speed: the key 'sp-1' is not a name in fw"));
    CHECK(any_note(e, "TreeNodesModel: SubTree 'sub' port 'at:end' is not a name in fw"));
    CHECK(e.size() == 4 && r.files.empty());
}

TEST_CASE(ids_and_trees_without_id) {
    const auto xml = put("f.xml", std::string(kHead) + R"(
  <BehaviorTree ID="home"><SubTree ID="dock__station"/></BehaviorTree>
  <BehaviorTree ID="dock__station"><AlwaysSuccess/></BehaviorTree>
</root>)");
    auto r = fw::btxml::import_xml(xml, "trees", catalog());
    CHECK(r.report.errors.empty() && r.files.size() == 2);
    CHECK(has(file_of(r, "trees/home.tree.yaml"), "tree: trees/dock/station.tree.yaml"));
    const auto bad = put("f3.xml", std::string(kHead) + R"(
  <BehaviorTree ID="a/b"><AlwaysSuccess/></BehaviorTree>
  <BehaviorTree ID="c___d"><AlwaysSuccess/></BehaviorTree>
  <BehaviorTree ID="e____f"><AlwaysSuccess/></BehaviorTree>
  <BehaviorTree ID="__g"><AlwaysSuccess/></BehaviorTree>
</root>)");
    auto r3 = fw::btxml::import_xml(bad, "trees", catalog());
    CHECK(
        any_note(r3.report.errors, "BehaviorTree ID 'a/b'") && any_note(r3.report.errors, "BehaviorTree ID 'c___d'") &&
        any_note(r3.report.errors, "BehaviorTree ID 'e____f'") && any_note(r3.report.errors, "BehaviorTree ID '__g'"));
    CHECK(r3.files.empty());
    // The same for a SubTree whose tree is in another file, and an ID that would give trees/i..tree.yaml
    const auto elsewhere = put("f4.xml", std::string(kHead) + R"(
  <BehaviorTree ID="home"><Sequence><SubTree ID="dock"/><SubTree ID="go #1"/><SubTree ID="i."/></Sequence></BehaviorTree>
</root>)");
    auto r6 = fw::btxml::import_xml(elsewhere, "trees", catalog());
    CHECK(any_note(r6.report.warnings, "SubTree 'dock' is not in this XML"));
    CHECK(any_note(r6.report.errors, "SubTree ID 'go #1': it names the tree file"));
    CHECK(any_note(r6.report.errors, "SubTree ID 'i.': it names the tree file"));
    CHECK(r6.report.errors.size() == 2 && r6.files.empty());
    // W5
    const auto lone = put("lone_tree.xml",
                          std::string(kHead) + R"(<BehaviorTree><AlwaysSuccess/></BehaviorTree></root>)");
    auto r4 = fw::btxml::import_xml(lone, "trees", catalog());
    CHECK(r4.report.errors.empty() && r4.files.size() == 1 && r4.files[0].first == "trees/lone_tree.tree.yaml");
    CHECK(any_note(r4.report.warnings, "takes the file's name, 'lone_tree'"));
    const auto two = put("two.xml", std::string(kHead) + R"(<BehaviorTree><SubTree ID="t"/></BehaviorTree>
  <BehaviorTree ID="t"><AlwaysSuccess/></BehaviorTree></root>)");
    auto r5 = fw::btxml::import_xml(two, "trees", catalog());
    CHECK(any_note(r5.report.errors, "<BehaviorTree> needs ID when there are several trees: add ID=") &&
          r5.files.empty());
}

TEST_CASE(types_catalog_and_json) {
    using fw::btxml::type_id_of_cpp;
    CHECK(type_id_of_cpp("double") == "fw/float64" && type_id_of_cpp("int") == "fw/int32" &&
          type_id_of_cpp("bool") == "fw/bool");
    CHECK(type_id_of_cpp("std::string") == "fw/string" && type_id_of_cpp("long") == "fw/int64");
    CHECK(type_id_of_cpp("geometry_msgs::msg::PoseStamped_<std::allocator<void> >") == "geometry_msgs/msg/PoseStamped");
    CHECK(type_id_of_cpp("nav_msgs::msg::Path") == "nav_msgs/msg/Path" && type_id_of_cpp("fw/int32") == "fw/int32");
    CHECK(type_id_of_cpp("std::vector<double>").empty() && type_id_of_cpp("").empty() &&
          type_id_of_cpp("MyType").empty());

    auto c = fw::btxml::catalog_from_manifests({R"({"blocks": [
        {"name": "A", "bt_kind": "none", "inputs": [], "outputs": []},
        {"name": "B", "bt_kind": "stateful", "inputs": [{"name": "x", "type": "fw/int32", "inout": false},
                                                        {"name": "y", "type": "fw/bool", "inout": true}],
         "outputs": [{"name": "z", "type": "fw/string"}]}]})",
                                                "not json {"});
    CHECK(c.size() == 1 && c.count("B") && c["B"].bt_kind == "stateful" && c["B"].ports.size() == 3);
    CHECK(c["B"].ports[1].dir == PortDir::inout && c["B"].ports[2].dir == PortDir::out &&
          c["B"].ports[2].type == "fw/string");

    fw::btxml::Report r;
    r.errors.push_back({"a.xml", 3, "bad \"x\""});
    r.scaffold.push_back("fw scaffold A --kind bt_action");
    r.candidates.push_back({"t.tree.yaml", {"k"}});
    r.exist.push_back("e.tree.yaml");
    const std::string xml = "<root/>";
    const auto j = fw::btxml::report_json(r, {"w.tree.yaml"}, &xml);
    CHECK(
        j ==
        "{\"fw_bt\":1,\"ok\":false,\"errors\":[{\"file\":\"a.xml\",\"line\":3,\"message\":\"bad \\\"x\\\"\"}],"
        "\"warnings\":[],\"dropped\":[],\"written\":[\"w.tree.yaml\"],\"scaffold\":[\"fw scaffold A --kind bt_action\"],"
        "\"candidates\":[{\"tree\":\"t.tree.yaml\",\"keys\":[\"k\"]}],\"exist\":[\"e.tree.yaml\"],\"xml\":\"<root/>\"}");
}

int main() {
    const int rc = fwtest::run_all();
    fs::remove_all(scratch());
    return rc;
}
