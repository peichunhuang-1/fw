// What the canvas reads of a graph file's text: names, bindings, taps (what it changes there is fw's: tests/check_fw_graph.py)
import assert from "node:assert/strict";
import test from "node:test";
import { minimalChange } from "../src/edit_command";
import { parseGraph } from "../src/graph_model";
import {
  boxNames,
  declaredNames,
  freshName,
  probesOf,
  rosBoundOf,
  simTimeOf,
  subgraphPortSide,
  tapsOf,
} from "../src/graph_reads";
import { HEAD } from "./support";

test("a name for a new block", () => {
  assert.equal(freshName("fw/Not", new Set()), "not_1");
  assert.equal(freshName("fw/Not", new Set(["not_1", "not_3"])), "not_2");
  assert.equal(freshName("ImagePub", new Set()), "image_pub_1");
  assert.equal(freshName("3d-map", new Set()), "b_3d_map_1");
});

test("the smallest change between two texts", () => {
  assert.equal(minimalChange("abc", "abc"), null);
  assert.deepEqual(minimalChange("abXc", "abYZc"), { start: 2, end: 3, text: "YZ" });
  assert.deepEqual(minimalChange("aaa", "aaaa"), { start: 3, end: 3, text: "a" });
  assert.deepEqual(minimalChange("aaaa", "aaa"), { start: 3, end: 4, text: "" });
});

test("the details' ROS names and a resource's options: read from the file", () => {
  const port = (name: string) => ({ name, type: "fw/Imu" }) as never;
  const block = (name: string, kind: string, more: object = {}) => ({
    name,
    kind,
    inputs: [],
    outputs: [],
    calls: [],
    serves: [],
    resources: [],
    ...more,
  });
  const manifest = {
    blocks: new Map<string, unknown>([
      ["nav_ros_out", block("nav_ros_out", "ros_output", { inputs: [port("pose"), port("map")] })],
      ["nav_reset_in", block("nav_reset_in", "ros_service_in")],
    ]),
    palette: [],
    btBuiltins: [],
    btBlocks: [],
    params: new Map(),
  } as never;
  const text = `version: 1
boxes:
  io:
    blocks:
      ros: { ros: nav_ros_out, topics: { pose: /nav/pose } }
      reset: { ros: nav_reset_in, service: { name: /nav/reset } }
    resources:
      grid: { type: ekf_nav/Grid, policy: versioned, max_retained_tiles: 100000 }
      graph:
        type: ekf_nav/PoseGraph
resources:
  db: { plugin: "data://db/run.txt", keep: 2 }
`;
  const g = parseGraph(text, manifest).graph!;
  assert.deepEqual(
    g.blocks.find((b) => b.id === "ros")!.ros!.map(({ map, key, value }) => [map, key, value]),
    [
      ["topics", "pose", "/nav/pose"],
      ["topics", "map", null],
    ],
  );
  assert.deepEqual(g.blocks.find((b) => b.id === "reset")!.ros, [
    { map: "service", key: "name", value: "/nav/reset" },
    { map: "service", key: "timeout", value: null },
    { map: "service", key: "max_inflight", value: null },
  ]);
  assert.deepEqual(
    parseGraph(text, null).graph!.blocks.find((b) => b.id === "ros")!.ros,
    [],
    "no manifest: what it needs is not known",
  );
  assert.deepEqual(g.resources.find((r) => r.id === "grid")!.options, {
    policy: "versioned",
    max_retained_tiles: "100000",
  });
  assert.deepEqual(g.resources.find((r) => r.id === "graph")!.options, {});
  assert.deepEqual(
    g.resources.find((r) => r.id === "db")!.options,
    { keep: "2" },
    "plugin: is the file, not an option",
  );
});

test("a ROS topic's options: each as the file writes it, with what applies where it says nothing", () => {
  const ros = (name: string, kind: string, ports: object, more: object = {}) =>
    [name, { name, kind, inputs: [], outputs: [], calls: [], serves: [], resources: [], ...ports, ros: more }] as const;
  const port = (name: string, type: string) => ({ name, type });
  const manifest = {
    blocks: new Map([
      ros("scan_in", "ros_input", { outputs: [port("scan", "sensor/Scan"), port("go", "std/Bool")] }),
      ros("pose_out", "ros_output", { inputs: [port("pose", "geo/PoseStamped"), port("cmd", "geo/Twist")] }),
      ros("tf_out", "ros_output", { inputs: [port("base", "geo/Tf")] }, { tf_output: true }),
      ros(
        "tf_in",
        "ros_input",
        { outputs: [port("tf_static", "tf/TF")] },
        { defaults: { tf_static: { topic: "/tf_static", qos: { depth: 100, durability: "transient_local" } } } },
      ),
    ]),
    stamped: new Map([
      ["sensor/Scan", true],
      ["std/Bool", false],
      ["geo/PoseStamped", true],
      ["geo/Twist", false],
    ]),
  } as never;
  const text = `${HEAD}      scan:
        ros: scan_in
        topics:
          scan: { topic: /scan, stamp: header_or_receive, qos: { reliability: best_effort, depth: 5 } }
          go: /go
      pose: { ros: pose_out, topics: { pose: /pose, cmd: { topic: /cmd, stamp: odd, qos: { depth: many } } } }
      tf: { ros: tf_out, topics: { base: { static: true } } }
      heard: { ros: tf_in }
`;
  const shown = (id: string, from = manifest) => parseGraph(text, from).graph!.blocks.find((b) => b.id === id)!.ros!;
  const nothing = { stamp: null, reliability: null, depth: null, durability: null };
  const without = { topic: null, reliability: "reliable", depth: 10, durability: "volatile" };
  assert.deepEqual(shown("scan"), [
    {
      map: "topics",
      key: "scan",
      value: "/scan",
      topic: {
        dir: "in",
        stamps: ["header", "header_or_receive", "receive"],
        written: { ...nothing, stamp: "header_or_receive", reliability: "best_effort", depth: 5 },
        without,
      },
    },
    { map: "topics", key: "go", value: "/go", topic: { dir: "in", stamps: ["receive"], written: nothing, without } },
  ]);
  assert.deepEqual(
    shown("pose").map((n) => [n.topic!.stamps, n.topic!.written.stamp, n.topic!.written.depth]),
    [
      [["envelope", "message"], null, null],
      [["message"], "odd", null],
    ],
    "a value that fw does not know is shown as it is",
  );
  assert.deepEqual(shown("tf"), [{ map: "topics", key: "base", value: null, tf: { static: true } }]);
  assert.deepEqual(shown("heard"), [
    {
      map: "topics",
      key: "tf_static",
      value: null,
      topic: {
        dir: "in",
        stamps: [], // its type is in no package's manifest: nothing is said of its header
        written: nothing,
        without: { topic: "/tf_static", reliability: "reliable", depth: 100, durability: "transient_local" },
      },
    },
  ]);
});

test("what an mcap driver plays is shown with its details: its recordings, and a topic for each output", () => {
  const block = (file: string) =>
    HEAD + `      bag:\n        driver: sense_bag\n${file}        topics: { imu: /imu }\n      m: { algorithm: X }\n`;
  const manifest = {
    blocks: new Map([
      [
        "sense_bag",
        {
          name: "sense_bag",
          kind: "driver",
          inputs: [{ name: "params", type: "fw::ros::McapPlay", params: "fw::ros::McapPlay" }],
          outputs: [
            { name: "imu", type: "sensor_msgs/msg/Imu" },
            { name: "fix", type: "sensor_msgs/msg/NavSatFix" },
          ],
          calls: [],
          serves: [],
          resources: [],
        },
      ],
    ]),
    palette: [],
    btBuiltins: [],
    btBlocks: [],
    params: new Map(),
  } as never;
  const shown = (file: string) => parseGraph(block(file), manifest).graph!.blocks.find((x) => x.id === "bag")!.ros;
  assert.deepEqual(shown("        file: [bags://a.mcap, bags://b.mcap]\n"), [
    { map: "file", key: "file", value: "bags://a.mcap, bags://b.mcap" },
    { map: "topics", key: "imu", value: "/imu" },
    { map: "topics", key: "fix", value: null },
  ]);
  assert.equal(shown("")![0]!.value, null, "no recording yet: shown as not set");
});

test("what a ROS boundary or an mcap driver is bound to, in either way of writing it", () => {
  const bound = (...lines: string[]) => rosBoundOf(HEAD + lines.map((l) => `      ${l}\n`).join(""), "n");
  const one = bound(
    'n: { ros: scan_in, topics: { scan: /scan, imu: "/imu,raw" }, service: { name: /reset } }  # kept',
  )!;
  assert.deepEqual(
    [...one.topics],
    [
      ["scan", "/scan"],
      ["imu", "/imu,raw"],
    ],
  );
  assert.deepEqual(one.service, { name: "/reset", timeout: null });
  assert.deepEqual(one.files, []);
  assert.deepEqual(bound("n: { ros: reset_in, service: /reset }")!.service, { name: "/reset", timeout: null });
  assert.equal(bound("n:", "  ros: scan_in", "m: { ros: x }")!.service, null);
  assert.equal(bound("m: { ros: x }"), null, "no such block");
  // A topic written in full: bound to its topic; with none in it, unset
  const full = "n: { ros: goal_in, topics: { goal: { topic: /goal_pose, stamp: header_or_receive } } }";
  assert.deepEqual([...bound(full)!.topics], [["goal", "/goal_pose"]]);
  assert.equal(bound("n:", "  ros: goal_in", "  topics:", "    goal:", "      stamp: receive")!.topics.size, 0);
  // Recordings: one, several, none yet
  const files = (written: string) => bound(`n: { driver: bag${written} }`)!.files;
  assert.deepEqual(files(""), []);
  assert.deepEqual(files(", file: bags://a.mcap"), ["bags://a.mcap"]);
  assert.deepEqual(files(", file: [bags://a.mcap, bags://b.mcap]"), ["bags://a.mcap", "bags://b.mcap"]);
  assert.deepEqual(files(", file: "), []);
});

test("on_error as the graph shows it, and which blocks can restart", () => {
  const g = parseGraph(
    HEAD + "      imu: { algorithm: Imu, on_error: restart, restart_backoff: 2s }\n      r: { ros: scan_in }\n",
  ).graph!;
  const imu = g.blocks.find((b) => b.id === "imu")!;
  assert.deepEqual([imu.written, imu.canRestart], [{ on_error: "restart", restart_backoff: "2s" }, true]);
  const r = g.blocks.find((b) => b.id === "r")!;
  assert.deepEqual([r.written, r.canRestart], [{}, false]);
});

test("the taps a file writes, those inside a sub-graph instance too, and the boxes that record", () => {
  const text = `version: 1
boxes:
  main: { tap_record: true, blocks: { imu: { driver: x }, slam: { subgraph: s.subgraph.yaml } } }
  aux: { tap_record: false, blocks: {} }
taps:
  - { output: imu.imu, record: true, publish: true }
  - { resource: grid, period: 5s, publish: true }
  - { trace: slam/tracking, record: true }
  - { key: slam/tracking/state, publish: true }
  - { probe: slam/tracking, record: false }
  - not a tap
  - { nothing: known }
`;
  const { taps, recording } = tapsOf(text);
  assert.deepEqual(recording, ["main"]);
  assert.deepEqual(
    taps.map((t) => [t.kind, t.ref, t.record, t.publish, t.period]),
    [
      ["output", "imu.imu", true, true, null],
      ["resource", "grid", false, true, "5s"],
      ["trace", "slam/tracking", true, false, null],
      ["key", "slam/tracking/state", false, true, null],
      ["probe", "slam/tracking", false, false, null],
    ],
  );
  assert.deepEqual(tapsOf("version: 1\n"), { taps: [], recording: [] });
});

test("the names a graph has: its boxes, its blocks and resources wherever they are, and its clock", () => {
  const text = `boxes:
  one: { blocks: { a: { algorithm: x } }, resources: { r: { type: y } } }
  two: { blocks: {} }
resources: { shared: { type: z } }
use_sim_time: true
`;
  assert.deepEqual(boxNames(text), ["one", "two"]);
  assert.deepEqual([...declaredNames(text)], ["a", "r", "shared"]);
  assert.equal(simTimeOf(text), true);
  assert.equal(simTimeOf(text.replace("true", "false")), false);
  assert.equal(simTimeOf("version: 1\n"), false);
});

test("a text that does not read yet has nothing in it, rather than an error", () => {
  for (const text of ["", "boxes: [", "- a\n", "boxes: 3\ntaps: {}\nprobes: x\n"]) {
    assert.deepEqual(boxNames(text), []);
    assert.equal(declaredNames(text).size, 0);
    assert.equal(rosBoundOf(text, "a"), null);
    assert.deepEqual(tapsOf(text), { taps: [], recording: [] });
    assert.deepEqual(probesOf(text), {});
    assert.equal(subgraphPortSide(text, "a"), null);
    assert.equal(simTimeOf(text), false);
  }
});
