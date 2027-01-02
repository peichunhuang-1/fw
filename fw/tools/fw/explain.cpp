// fw explain <code> [--json], fw explain --list [--json]: what a diagnostic's code in
// fw check --json means, when it happens, and the smallest change that fixes it. The codes are the `code` field of
// fw check --json's diagnostics; tests/check_fw_explain.py keeps this table and the codes the checks report the same.
#include "cli.hpp"

namespace fw_cli {

namespace {

struct Explanation {
    const char* code;
    const char* severity;  // error, warning
    const char* title;
    const char* cause;
    std::vector<const char*> when;
    const char* fix;  // a minimal example
};

const std::vector<Explanation>& explanations() {
    static const std::vector<Explanation> all = {
        {"R1",
         "error",
         "a cycle of trigger connections",
         "Every connection on a cycle triggers its handler, so one message would run the cycle forever.",
         {"a feedback loop (controller -> plant -> controller) written with trigger inputs only"},
         "Make one input on the cycle latest: it keeps the last value and does not trigger.\n"
         "  FW_REGISTER_ALGORITHM(pid, INPUTS((\"target\", double, trigger), (\"measured\", double, latest)), ...)"},
        {"R2",
         "error",
         "a latest input on a cycle with no first value",
         "The handler needs a value on that latest input to run, and the value only comes from the cycle itself: "
         "start-up would wait forever.",
         {"a feedback loop whose latest input has no INIT"},
         "Give the latest input a first value: (\"measured\", double, latest, INIT(0.0)), or take it as fw::Optional<double> "
         "in the handler, which then runs without it."},
        {"R3",
         "error",
         "a sync input on a cycle",
         "Sync inputs wait for messages with matching stamps from every upstream; on a cycle one of them waits for its "
         "own output, so they never align.",
         {"ON_SYNC over an input that depends on the same block's output"},
         "Use a latest input for the input on the cycle instead of sync."},
        {"R5",
         "warning",
         "a trigger input on a cycle with queue depth 1",
         "Feedback messages arriving while the handler runs replace each other; some are dropped.",
         {"a feedback loop with the default queue"},
         "Give the input a deeper queue: (\"fb\", int, trigger, QUEUE(4, drop_oldest)), or the graph's queue: { fb: 4 }."},
        {"R6",
         "error",
         "end of stream could never complete",
         "Outputs sent from ON_EOS or PERIOD wait for each other in a ring, so the box's end of stream never finishes.",
         {"two blocks that each emit from ON_EOS into the other"},
         "Make one connection on the ring latest, or do not emit that output from ON_EOS / PERIOD."},
        {"type_mismatch",
         "error",
         "an output and an input of different types",
         "A connection carries one type: the output's type must be the input's.",
         {"a double output into an int input", "a custom type into a ROS message of another name"},
         "Connect ports of the same type, or put a converting algorithm between them. fw types --json lists them."},
        {"unconnected",
         "warning",
         "an input or a ROS output with nothing connected",
         "A trigger input that is never connected never runs its handler; a ROS output with no connection publishes "
         "nothing.",
         {"a block added before its connections", "a sub-graph input left open in one instance"},
         "Connect it (edges: - src.out -> blk.in), or remove the block. Inside a sub-graph the diagnostic names the "
         "instance (instance_path) and the inner block."},
        {"fan_in",
         "error",
         "an input with more than one upstream",
         "An input has one upstream connection.",
         {"two sensors written into one input"},
         "Add another input port, or merge the streams with fw/Merge first."},
        {"stream_depth",
         "warning",
         "an input queue shallower than its upstream's STREAM",
         "The upstream declares STREAM(n): it sends bursts of n. A shorter queue drops part of every burst.",
         {"queue: { in: 1 } on an input fed by a STREAM(8) output"},
         "Raise the input's queue depth to at least n, or leave it unset."},
        {"thread_budget",
         "warning",
         "more threads than cores",
         "The box (or the boxes together) need more threads than the machine (or cores:) has; they will share cores and "
         "latency rises.",
         {"many THREADS(n) blocks in one box", "several boxes each with many workers"},
         "Lower workers / THREADS, move blocks to another box, or declare the target's cores: in the graph."},
        {"file_writer",
         "error",
         "a file with two writers",
         "A file written through a URI or a read_write file resource has one writer; there is no lock on a file.",
         {"two boxes writing the same state:// file", "two blocks using one file resource read_write"},
         "Write it from one box, through one URI; make the other users read."},
        {"one_instance",
         "error",
         "a ONE_INSTANCE plugin opened twice",
         "The plugin keeps the file to itself; two blocks opened the same path.",
         {"the same map:// file in two boxes"},
         "Use it from one box, through one URI; connect its outputs to the others."},
        {"endless_loop",
         "warning",
         "a behavior tree that repeats without a limit and never waits",
         "The loop never yields, so the box ends only when the tree is stopped.",
         {"a Repeat without a limit around a subtree that always succeeds at once"},
         "Give the loop a limit, or put a node in it that waits (a condition on an input, a Delay)."},
        {"call_chain",
         "warning",
         "a call timeout not longer than the call it makes",
         "A served call that calls another service with a timeout as long or longer times out first, before it can "
         "report the inner failure.",
         {"a.svc (100ms) serves by calling b.svc (100ms)"},
         "Make the outer CALLS timeout longer than the inner one."},
        {"subgraph_path",
         "error",
         "a sub-graph file that cannot be found or is misnamed",
         "A sub-graph instance names its file relative to the project's graphs/ folder (or the placing sub-graph), or "
         "as pkg://<package>/<rel>.subgraph.yaml of an installed package; the name ends with .subgraph.yaml.",
         {"a typo in the path", "pkg:// of a package that is not on AMENT_PREFIX_PATH (fw packages lists them)"},
         "boxes: { main: { blocks: { left: { subgraph: subgraphs/drive.subgraph.yaml } } } }"},
        {"subgraph_cycle",
         "error",
         "a sub-graph that places itself",
         "Expanding the sub-graph would never end: the file places itself, directly or through other sub-graphs.",
         {"a.subgraph.yaml places b.subgraph.yaml, which places a.subgraph.yaml"},
         "Remove the instance that closes the ring; the message lists the files on it."},
        {"package_depend",
         "warning",
         "an installed package the project uses that its package.xml does not name",
         "A block type, a pkg:// file (a sub-graph, a tree) or a URI prefix of another installed fw package is used in a "
         "file under graphs/, which the package installs, but package.xml has no dependency on that package: the .deb fw "
         "pack makes would install without it, and fw pack refuses to make one. What another package's sub-graph uses is "
         "that package's dependency, installed with it. A graph under systems/ is not installed and is not checked.",
         {"a sub-graph placed as pkg://<package>/... of a package the project does not link against",
          "a block type of another package written only in a graph file"},
         "<exec_depend>orb_slam3_fw</exec_depend> in package.xml (<depend> when the project also builds against it), or "
         "move a graph that combines packages to systems/"},
        {"robot_differs",
         "warning",
         "the project's robot and the shared one of its name are not the same",
         "The simulated world reads the shared robot (/robots/<name>); the graph names the project's own by its path. A "
         "box compares the two when it connects to the world, and does not start when they differ: another rate, frame "
         "or joint name would connect and go wrong. Comments and layout do not count.",
         {"robot.yaml, or the file its model: names, was changed on one side only",
          "the shared robot is another version of it"},
         "fw robots diff shows each difference. fw robots sync <robot> --to-shared (then reload the robot in fw sim), or "
         "--from-shared. A robot that is meant to be another one gets another name:."},
        {"subgraph_parent_key",
         "error",
         "a key a sub-graph cannot have",
         "A sub-graph runs inside one box of its parent and drives no robot of its own: boxes, robots, sim, mode, cores, "
         "use_sim_time, ros_distro and taps belong to the parent graph, and so do an inner block's (or a nested instance's) "
         "hardware, sim and robot: the parent writes hardware: and sim: on the instance. So do ROS boundary blocks (ros:), "
         "whose topic and service names every instance would share, and robot:// connections: the parent connects "
         "robot://<robot>/hardware to one of the instance's inputs.",
         {"a graph file renamed to .subgraph.yaml", "a device's hardware: mapping inside the sub-graph",
          "a ros: block publishing /cmd_vel inside the sub-graph",
          "robot://rover/hardware -> speed.hw inside the sub-graph"},
         "Keep version, description, blocks, resources, groups, edges and ports; move the rest to the parent graph, and "
         "expose what it connects as ports (ports: inputs: { hw: { to: speed.hw } })."},
        {"subgraph_port",
         "error",
         "a connection to a sub-graph port that does not exist or goes the wrong way",
         "A connection into an instance names one of its ports: inputs (or resources); a connection from it names one "
         "of its ports: outputs.",
         {"a misspelled port", "an output used as a target", "a block's port connected to a resources: port"},
         "edges: [ mission.cmd -> left.target, left.speeds -> telemetry.left ]   (ports as the sub-graph's ports: lists "
         "them; fw check --json lists each instance's ports under subgraphs)"},
        {"subgraph_config",
         "error",
         "an instance's config overrides file that cannot be used",
         "Every top-level sub-graph instance has a config pin: config://<file>.yaml[#/part] -> <instance>.config. The "
         "file's top-level keys are the config files the sub-graph reads, written as in the sub-graph (orb_tracking.yaml; "
         "d/drive.yaml for nested instance d's), and their values override those files' defaults key by key. The "
         "overrides file is no parameter structure, so it feeds config pins only.",
         {"a misspelled file key (orb_traking.yaml:)", "an overrides file that does not exist or does not parse",
          "config://slam.yaml connected to the config pin and to a block's params port"},
         "Keep the keys fw check --json lists under subgraphs[].config.files; the editor's Create Config Overrides... "
         "writes them all, commented out."},
        {"subgraph_probe",
         "error",
         "a probe that a sub-graph does not declare, or that names what it does not have",
         "A sub-graph's probes: are sets of taps its author offers, each entry an inner output (block.port) or a "
         "behavior block's trace (block). The parent turns one on in its taps: as { probe: <instance>/<name>, record, "
         "publish }, which taps every entry with those switches.",
         {"a misspelled probe name", "a probe of a block that is not in the sub-graph",
          "probe: tracking without the instance"},
         "taps: [ { probe: slam/tracking, record: true } ]   (fw check --json lists each instance's probes under "
         "subgraphs[].probes)"},
        {"subgraph_group",
         "error",
         "a group that names a sub-graph instance",
         "An instance is not a block: its blocks run in the groups its sub-graph declares.",
         {"groups: { loop: { blocks: [left_ctrl] } } in the parent graph"},
         "Declare the control loop in the sub-graph's own groups:, or name the parent's blocks only."},
    };
    return all;
}

}  // namespace

const char* explanation_cause(const std::string& code) {
    for (const auto& e : explanations())
        if (code == e.code) return e.cause;
    return nullptr;
}
const char* explanation_fix(const std::string& code) {
    for (const auto& e : explanations())
        if (code == e.code) return e.fix;
    return nullptr;
}

namespace {

std::string json_of(const Explanation& e) {
    std::vector<std::string> when(e.when.begin(), e.when.end());
    return std::string("{\"code\":") + fw::json_string(e.code) + ",\"severity\":" + fw::json_string(e.severity) +
           ",\"title\":" + fw::json_string(e.title) + ",\"cause\":" + fw::json_string(e.cause) +
           ",\"when\":" + strings_json(when) + ",\"fix\":" + fw::json_string(e.fix) + "}";
}

}  // namespace

int explain(int argc, char** argv) {
    bool json = false, list = false;
    std::string code;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--json") json = true;
        else if (a == "--list") list = true;
        else if (!a.empty() && a[0] != '-' && code.empty()) code = a;
        else return bad_argument("explain", a);
    }
    const auto& all = explanations();
    if (list || code.empty()) {
        if (!list) return bad_usage("explain", "name a code, or --list for all of them");
        if (json) {
            std::string out = "{\"fw_explain\":1,\"codes\":[";
            for (std::size_t i = 0; i < all.size(); ++i) out += (i ? "," : "") + json_of(all[i]);
            std::printf("%s]}\n", out.c_str());
        } else {
            for (const auto& e : all) std::printf("%-20s %-8s %s\n", e.code, e.severity, e.title);
        }
        return 0;
    }
    for (const auto& e : all) {
        if (code != e.code) continue;
        if (json) {
            std::printf("{\"fw_explain\":1,\"explanation\":%s}\n", json_of(e).c_str());
        } else {
            std::printf("%s (%s): %s\n\n%s\n\nWhen:\n", e.code, e.severity, e.title, e.cause);
            for (const auto* w : e.when) std::printf("  - %s\n", w);
            std::printf("\nFix:\n  %s\n", e.fix);
        }
        return 0;
    }
    std::string known;
    for (const auto& e : all) known += (known.empty() ? "" : ", ") + std::string(e.code);
    std::fprintf(stderr, "fw explain: no code '%s' (codes: %s)\n", code.c_str(), known.c_str());
    return 1;
}

}  // namespace fw_cli
