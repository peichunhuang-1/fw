// The world and the robots: targets, bindings and hardware
import assert from "node:assert/strict";
import * as fs from "node:fs";
import * as os from "node:os";
import * as path from "node:path";
import test from "node:test";
import { foldGroups, groupOnly, groupPins } from "../shared/group_view";
import type { GraphView, SimPort } from "../shared/protocol";
import { HARDWARE_HANDLE, WORLD_ID } from "../shared/protocol";
import { replaceCandidates } from "../src/block_ports";
import type { SimInfo } from "../src/check";
import {
  addSimBlock,
  emptyGraphText,
  replaceRobot,
  setHardwareMap,
  setInstance,
  setRobot,
  setSimBinding,
  setSimKey,
  setTargets,
} from "../src/graph_edits";
import { parseGraph } from "../src/graph_model";
import { readManifest } from "../src/manifest";
import { readWorldProbe, worldResources } from "../src/sim_world";
import { readSubgraphInfo } from "../src/subgraph_files";
import { heldOf, wireProblem } from "../webview/graph/layout";
import {
  bindProblem,
  hardwareFix,
  hardwareProblem,
  missingAdapter,
  modeNote,
  unmappedFields,
} from "../webview/sim_bind";
import { HEAD, ok } from "./support";

// ---- The simulated world ----

const SIM: SimInfo = {
  robot: "/r/rover/robot.yaml",
  name: "rover",
  instance: "",
  mode: "realtime",
  resources: [
    { name: "imu", kind: "imu", type: "sensor_msgs/msg/Imu", actuator: false },
    { name: "joints", kind: "joint_state", type: "sensor_msgs/msg/JointState", actuator: false },
    { name: "truth/base_link", kind: "truth", type: "geometry_msgs/msg/PoseStamped", actuator: false },
    { name: "wheels", kind: "joint_velocity", type: "sensor_msgs/msg/JointState", actuator: true },
  ],
  ports: {
    wheels: [
      {
        port: "speeds",
        dir: "output",
        type: "sensor_msgs/msg/JointState",
        wire: "sensor_msgs/msg/JointState",
        cpp: "",
      },
      {
        port: "cmd",
        dir: "input",
        type: "drive/MotorCommand",
        wire: "drive_msgs/msg/MotorCommand",
        cpp: "drive::MotorCommand",
      },
      { port: "raw", dir: "input", type: "drive/Raw", wire: "", cpp: "drive::Raw" },
    ],
  },
};
const SIM_GRAPH = `version: 1
ros_distro: humble
robots:
  rover: { kind: rover, path: ../rover }
sim: { mode: lockstep }
boxes:
  main:
    blocks:
      wheels: { device: WheelBus, sim: { speeds: joints } }
      truth: { sim: { pose: truth/base_link }, targets: [sim] }
      lidar: { driver: Lidar, targets: [real] }
      plan: { algorithm: fw/Not }
edges: []
`;

test("sim: the world node, the blocks' bindings and targets, and a block only in the world", () => {
  const g = parseGraph(SIM_GRAPH, null, { "@world": { x: 900, y: 10 } }, [], SIM).graph!;
  assert.deepEqual(
    { ...g.world!, resources: g.world!.resources!.length },
    {
      id: "@world",
      robot: "../rover",
      name: "rover",
      instance: null,
      mode: "lockstep",
      stepTimeout: null,
      resources: 4,
      robotName: "rover",
      inRobots: true,
      none: false,
      hardware: null,
      x: 900,
      y: 10,
    },
  );
  const b = (id: string) => g.blocks.find((x) => x.id === id)!;
  assert.deepEqual(b("wheels").sim, { speeds: "joints" });
  assert.equal(b("wheels").simPorts!.length, 3);
  assert.equal(b("wheels").targets, null);
  assert.deepEqual(b("lidar").targets, ["real"]);
  assert.deepEqual(
    [b("truth").kind, b("truth").targets, b("truth").outputs.map((p) => [p.name, p.type])],
    ["", ["sim"], [["pose", "geometry_msgs/msg/PoseStamped"]]],
  );
  // Before fw check read the robot: the world is there, what it offers is not known yet
  const before = parseGraph(SIM_GRAPH).graph!;
  assert.equal(before.world!.resources, null);
  assert.equal(before.blocks.find((x) => x.id === "truth")!.outputs[0]!.type, null);
  // Not placed: left of everything, and as high as the highest: nothing is under it
  const auto = parseGraph(SIM_GRAPH, null, {}, [], SIM).graph!;
  assert.ok(auto.world!.x + 300 < Math.min(...auto.blocks.map((x) => x.x)));
  // A graph with no robot has one not chosen yet, for both targets
  const bare = parseGraph(HEAD + "      a: { algorithm: fw/Not }\n").graph!.world;
  assert.equal(bare.none, true);
  assert.equal(bare.robotName, null);
  assert.equal(auto.world.none, false);
});

// A block only in the world (diffbot_slam's cameras): its message fits an input whose type decodes from it, as fw
// check's sim target gives the port the type of the inputs it feeds; a type that does not is still refused
test("sim: a block only in the world wires to an input whose type decodes from its message", () => {
  const m = readManifest(
    JSON.stringify({
      fw_manifest: 1,
      builtin: [],
      packages: [
        {
          package: "p",
          blocks: [
            {
              name: "Fuse",
              kind: "algorithm",
              inputs: [
                { name: "imu", type: "fw/Imu" },
                { name: "pose", type: "fw/PoseStamped" },
              ],
              outputs: [],
              calls: [],
              serves: [],
              resources: [],
            },
          ],
          types: [
            { name: "fw/Imu", wire: "sensor_msgs/msg/Imu" },
            { name: "fw/PoseStamped", wire: "geometry_msgs/msg/PoseStamped" },
            { name: "p/Inner", wire: null },
          ],
        },
      ],
    }),
  );
  assert.ok(typeof m !== "string");
  assert.deepEqual(
    [...m.wires!],
    [
      ["fw/Imu", "sensor_msgs/msg/Imu"],
      ["fw/PoseStamped", "geometry_msgs/msg/PoseStamped"],
    ],
  );
  const text = SIM_GRAPH.replace(
    "      plan: { algorithm: fw/Not }\n",
    "      plan: { algorithm: fw/Not }\n      sensor: { sim: { imu: imu }, targets: [sim] }\n      fuse: { algorithm: Fuse }\n",
  );
  const g = parseGraph(text, m, {}, [], SIM).graph!;
  const out = g.blocks.find((x) => x.id === "sensor")!.outputs[0];
  assert.deepEqual([out!.type, out!.decodes], ["sensor_msgs/msg/Imu", ["fw/Imu"]]);
  assert.equal(wireProblem(g, g, { source: "sensor", sourceHandle: "imu", target: "fuse", targetHandle: "imu" }), null);
  assert.equal(
    wireProblem(g, g, { source: "sensor", sourceHandle: "imu", target: "fuse", targetHandle: "pose" }),
    "sensor.imu is sensor_msgs/msg/Imu, fuse.pose is fw/PoseStamped",
  );
});

// The canvas's wire rule against fw check's: what fw check accepts, the canvas draws. A sub-graph pin on
// a generic inner port takes the instance's T; a folded group's pin is its block's port, of its block's type; a block
// only in the world binds any of the world's sensors; Replace with… takes the type a world-only port decodes into
test("the canvas's wire rules follow fw check: generic sub-graph pins, folded group pins, world-only blocks", () => {
  const m = readManifest(
    JSON.stringify({
      fw_manifest: 1,
      builtin: [],
      packages: [
        {
          package: "p",
          blocks: [
            {
              name: "Mix",
              kind: "algorithm",
              inputs: [{ name: "in", type: "T", generic: true }],
              outputs: [{ name: "out", type: "T", generic: true }],
              calls: [],
              serves: [],
              resources: [],
            },
            {
              name: "Fuse",
              kind: "algorithm",
              inputs: [{ name: "imu", type: "fw/Imu" }],
              outputs: [{ name: "pose", type: "fw/PoseStamped" }],
              calls: [],
              serves: [],
              resources: [],
            },
          ],
          types: [{ name: "fw/Imu", wire: "sensor_msgs/msg/Imu" }],
        },
      ],
    }),
  );
  assert.ok(typeof m !== "string");
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "fw-wire-"));
  try {
    fs.writeFileSync(
      path.join(dir, "mix.subgraph.yaml"),
      "version: 1\nblocks:\n  x: { algorithm: Mix }\nports:\n  inputs: { in: { to: x.in } }\n  outputs: { out: { from: x.out } }\n",
    );
    const info = readSubgraphInfo("mix.subgraph.yaml", dir, null, [], m);
    assert.deepEqual(
      info.inputs.map((p) => [p.name, p.type, p.generic]),
      [["in", "T", true]],
    );
    const text =
      SIM_GRAPH.replace(
        "      plan: { algorithm: fw/Not }\n",
        "      plan: { algorithm: fw/Not }\n      mix: { subgraph: mix.subgraph.yaml }\n      fuse: { algorithm: Fuse }\n" +
          "      sensor: { sim: { imu: imu }, targets: [sim] }\n      gone: { algorithm: Missing }\n",
      ) + "groups:\n  loop: { period: 10ms, blocks: [fuse] }\n";
    const g = parseGraph(
      text.replace("edges: []", "edges:\n  - sensor.imu -> gone.in"),
      m,
      {},
      [],
      SIM,
      [],
      [],
      [info],
    ).graph!;
    // fw check settles the instance's T: any type goes in
    assert.equal(wireProblem(g, g, { source: "fuse", sourceHandle: "pose", target: "mix", targetHandle: "in" }), null);
    // The folded group's pin is fuse.imu, an fw/Imu: an fw/PoseStamped is refused, as fw check would; the world's IMU fits
    const shown = foldGroups(g, {}, "sim");
    assert.equal(
      wireProblem(g, shown, { source: "mix", sourceHandle: "out", target: "loop:loop", targetHandle: "fuse.imu" }),
      null,
    );
    assert.equal(
      wireProblem(g, shown, {
        source: "loop:loop",
        sourceHandle: "fuse.pose",
        target: "loop:loop",
        targetHandle: "fuse.imu",
      }),
      "fuse.pose is fw/PoseStamped, fuse.imu is fw/Imu",
    );
    assert.equal(
      wireProblem(g, shown, { source: "sensor", sourceHandle: "imu", target: "loop:loop", targetHandle: "fuse.imu" }),
      null,
    );
    // A block only in the world binds another sensor, not an actuator
    assert.equal(bindProblem(g, "sensor", "imu", "joints"), null);
    assert.match(
      bindProblem(g, "sensor", "imu", "wheels") ?? "",
      /wheels is an actuator.*a block only in the world has outputs only/,
    );
    // A block missing from the manifest, fed by the world's IMU: one whose input is fw/Imu replaces it
    assert.equal(replaceCandidates(g, m, "gone").find((c) => c.name === "Fuse")?.why, "it has no input 'in'");
    const fed = parseGraph(
      text.replace("edges: []", "edges:\n  - sensor.imu -> gone.imu"),
      m,
      {},
      [],
      SIM,
      [],
      [],
      [info],
    ).graph!;
    assert.equal(replaceCandidates(fed, m, "gone").find((c) => c.name === "Fuse")?.why, null);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("sim: what a binding may name, and why not", () => {
  const g = parseGraph(SIM_GRAPH, null, {}, [], SIM).graph!;
  assert.equal(bindProblem(g, "wheels", "speeds", "joints"), null);
  assert.match(bindProblem(g, "wheels", "speeds", "wheels")!, /wheels is an actuator.*written input binds it/);
  assert.match(bindProblem(g, "wheels", "cmd", "imu")!, /imu is a sensor.*an output binds it/);
  // A native type through its .msg form: the TypeAdapter it would need
  assert.equal(
    bindProblem(g, "wheels", "cmd", "wheels"),
    "wheels.cmd is drive_msgs/msg/MotorCommand, and wheels is sensor_msgs/msg/JointState; to bind it, register drive::MotorCommand with sensor_msgs/msg/JointState and a TypeAdapter",
  );
  assert.match(bindProblem(g, "wheels", "raw", "wheels")!, /drive\/Raw, which has no .msg form.*register drive::Raw/);
  assert.match(bindProblem(g, "wheels", "nope", "imu")!, /not a port the world serves/);
  assert.match(bindProblem(g, "plan", "out", "imu")!, /only devices and drivers/);
});

// The robot's hardware: the robot node's one port, into FW_HARDWARE inputs
const HW_MANIFEST = JSON.stringify({
  fw_manifest: 1,
  builtin: [],
  packages: [
    {
      package: "p",
      blocks: [
        {
          name: "Pid",
          kind: "algorithm",
          inputs: [
            { name: "hw", type: "p::Geom", trigger: "latest", params: "p::Geom" },
            { name: "gains", type: "p::Gains", trigger: "latest", params: "p::Gains" },
            { name: "x", type: "fw/float64", trigger: "trigger" },
          ],
          outputs: [{ name: "y", type: "fw/float64" }],
          calls: [],
          serves: [],
          resources: [],
        },
      ],
      params: [
        {
          type: "p::Geom",
          hardware: true,
          groups: [],
          fields: [
            {
              key: "wheel_radius",
              group: "",
              type: "float64",
              default: null,
              min: null,
              max: null,
              desc: "",
              unit: "m",
            },
            {
              key: "max_speed",
              group: "",
              type: "float64",
              default: null,
              min: null,
              max: null,
              desc: "",
              unit: "rad/s",
            },
          ],
        },
        {
          type: "p::Gains",
          hardware: false,
          groups: [],
          fields: [{ key: "kp", group: "", type: "float64", default: "1", min: null, max: null, desc: "", unit: "" }],
        },
      ],
    },
  ],
});
const HW_ROBOTS = [
  {
    name: "rover",
    kind: "rover",
    file: "/robots/rover/robot.yaml",
    instance: "",
    hardware: [
      { name: "wheel_radius", value: "60", unit: "mm", doc: "to the tread" },
      { name: "max_wheel", value: "30", unit: "rad/s", doc: "" },
    ],
  },
];
const HW_GRAPH = `version: 1
ros_distro: humble
robots:
  rover: { kind: rover, path: /robots/rover }
boxes:
  main:
    blocks:
      pid: { algorithm: Pid, hardware: { max_speed: max_wheel } }
      other: { algorithm: Pid }
edges:
  - robot://rover/hardware -> pid.hw
`;

test("hardware: the robot node in both targets, its port, and a line from it to a FW_HARDWARE input", () => {
  const m = readManifest(HW_MANIFEST);
  assert.ok(typeof m !== "string");
  const g = parseGraph(HW_GRAPH, m, {}, [], null, HW_ROBOTS).graph!;
  assert.deepEqual(
    [g.world!.robotName, g.world!.name, g.world!.robot, g.world!.inRobots],
    ["rover", "rover", "/robots/rover", true],
  );
  assert.deepEqual(
    g.world!.hardware!.map((h) => `${h.name} ${h.value} ${h.unit}`),
    ["wheel_radius 60 mm", "max_wheel 30 rad/s"],
  );
  // robot://rover/hardware is the robot node's port, not a URI node
  assert.deepEqual(g.uris, []);
  assert.deepEqual(
    g.edges.map((e) => [e.source, e.sourcePort, e.target, e.targetPort]),
    [[WORLD_ID, HARDWARE_HANDLE, "pid", "hw"]],
  );
  const pid = g.blocks.find((b) => b.id === "pid")!;
  assert.deepEqual(pid.inputs.find((p) => p.name === "hw")!.hardware, [
    { key: "wheel_radius", unit: "m" },
    { key: "max_speed", unit: "rad/s" },
  ]);
  assert.equal(pid.inputs.find((p) => p.name === "gains")!.hardware, undefined);
  assert.deepEqual(pid.hardware, { max_speed: "max_wheel" });
  // What a line may do: from the hardware port to a FW_HARDWARE input only, and that input only from it
  assert.equal(hardwareProblem(g, "other", "hw", true), null);
  assert.match(
    hardwareProblem(g, "other", "gains", true)!,
    /other\.gains is p::Gains, not hardware: the robot's hardware feeds a FW_HARDWARE input only/,
  );
  assert.match(hardwareProblem(g, "other", "x", true)!, /not hardware/);
  assert.match(
    hardwareProblem(g, "other", "hw", false)!,
    /other\.hw is hardware \(FW_HARDWARE p::Geom\): it takes only the robot's hardware/,
  );
  assert.equal(hardwareProblem(g, "other", "gains", false), null);
  // Same names need nothing; another is named in the block's hardware:, or it shows as missing
  assert.deepEqual(unmappedFields(g, "pid", "hw"), []);
  assert.deepEqual(unmappedFields(g, "other", "hw"), ["max_speed"]);
  // sim: alone names no robot
  const none = parseGraph("version: 1\nros_distro: humble\nsim: { mode: lockstep }\nboxes: {}\n").graph!;
  assert.deepEqual(
    [
      none.world!.inRobots,
      none.world!.robotName,
      none.world!.hardware,
      none.world!.none,
      none.world!.robot,
      none.world!.instance,
    ],
    [false, null, null, true, "", null],
  );
  assert.match(hardwareProblem({ ...g, world: { ...g.world!, robotName: null } }, "other", "hw", true)!, /Add robot/);
});

// The mapping on the canvas: fw check's word on each field, on its port; the problem a click
// fixes; hardware: written from the details
const HW_FILLED = [
  {
    block: "other",
    port: "hw",
    type: "p::Geom",
    robot: "rover",
    fields: [
      {
        field: "wheel_radius",
        unit: "m",
        entry: "wheel_radius",
        mapped: false,
        value: "0.06",
        problem: "",
        closest: "",
        fits: [{ entry: "wheel_radius", value: "0.06" }],
      },
      {
        field: "max_speed",
        unit: "rad/s",
        entry: "max_speed",
        mapped: false,
        value: "",
        problem: "the robot has no 'max_speed'",
        closest: "max_wheel",
        fits: [{ entry: "max_wheel", value: "30" }],
      },
    ],
  },
];

test("hardware: each field as fw check read it, the problem a click fixes, and hardware: written from the details", () => {
  const m = readManifest(HW_MANIFEST);
  assert.ok(typeof m !== "string");
  const g = parseGraph(HW_GRAPH, m, {}, [], null, HW_ROBOTS, HW_FILLED).graph!;
  const fields = g.blocks.find((b) => b.id === "other")!.inputs.find((p) => p.name === "hw")!.hardware!;
  assert.deepEqual(
    fields.map((f) => [f.key, f.unit, f.filled?.entry, f.filled?.value, f.filled?.closest]),
    [
      ["wheel_radius", "m", "wheel_radius", "0.06", ""],
      ["max_speed", "rad/s", "max_speed", "", "max_wheel"],
    ],
  );
  assert.deepEqual(fields[1]!.filled!.fits, [{ entry: "max_wheel", value: "30" }]);
  // a block fw check said nothing of: its fields only
  assert.deepEqual(g.blocks.find((b) => b.id === "pid")!.inputs.find((p) => p.name === "hw")!.hardware, [
    { key: "wheel_radius", unit: "m" },
    { key: "max_speed", unit: "rad/s" },
  ]);

  // The problem fw check gave, fixed by the entry near the name, in the block's hardware:
  const problem = {
    message:
      "other.hw: p::Geom.max_speed: robot 'rover' has no 'max_speed' (closest: max_wheel); map it: <block>: { hardware: { max_speed: <entry> } }",
    ports: ["other.hw"],
  };
  assert.deepEqual(hardwareFix(g, problem), { node: "other", field: "max_speed", entry: "max_wheel" });
  assert.equal(hardwareFix(g, { ...problem, ports: [] }), null);
  assert.equal(
    hardwareFix(g, {
      message: "other.hw: p::Geom.wheel_radius: robot 'rover' has 'wheel_radius' in kg; the field is in m",
      ports: ["other.hw"],
    }),
    null,
  );
  // the file maps it otherwise now: fw check's word on the field is old until it runs again, so no fix
  const remapped = HW_GRAPH.replace(
    "other: { algorithm: Pid }",
    "other: { algorithm: Pid, hardware: { max_speed: max_whel } }",
  );
  assert.equal(hardwareFix(parseGraph(remapped, m, {}, [], null, HW_ROBOTS, HW_FILLED).graph!, problem), null);
  // a mapping to a name the robot has not: the same fix, from its own message
  const misnamed = [
    {
      ...HW_FILLED[0]!,
      fields: [
        HW_FILLED[0]!.fields[0]!,
        { ...HW_FILLED[0]!.fields[1]!, entry: "max_whel", mapped: true, problem: "the robot has no 'max_whel'" },
      ],
    },
  ];
  assert.deepEqual(
    hardwareFix(parseGraph(remapped, m, {}, [], null, HW_ROBOTS, misnamed).graph!, {
      message: "other.hw: hardware: max_speed: robot 'rover' has no 'max_whel' (closest: max_wheel)",
      ports: ["other.hw"],
    }),
    { node: "other", field: "max_speed", entry: "max_wheel" },
  );

  // hardware: added as the block is written, changed in place, a field taken out, and hardware: with the last
  let text = ok(setHardwareMap(HW_GRAPH, "other", "max_speed", "max_wheel"));
  assert.match(text, /other: \{ algorithm: Pid, hardware: \{ max_speed: max_wheel \} \}/);
  text = ok(setHardwareMap(text, "other", "max_speed", "top_speed"));
  assert.match(text, /other: \{ algorithm: Pid, hardware: \{ max_speed: top_speed \} \}/);
  text = ok(setHardwareMap(text, "other", "wheel_radius", "radius"));
  assert.match(text, /other: \{ algorithm: Pid, hardware: \{ max_speed: top_speed, wheel_radius: radius \} \}/);
  text = ok(setHardwareMap(text, "other", "max_speed", null));
  assert.match(text, /other: \{ algorithm: Pid, hardware: \{ wheel_radius: radius \} \}/);
  text = ok(setHardwareMap(text, "other", "wheel_radius", null));
  assert.match(text, /other: \{ algorithm: Pid \}/);
  assert.equal(ok(setHardwareMap(text, "other", "wheel_radius", null)), text); // nothing to take out
  // a block written over lines
  const lines = HW_GRAPH.replace("      other: { algorithm: Pid }\n", "      other:\n        algorithm: Pid\n");
  const mapped = ok(setHardwareMap(lines, "other", "max_speed", "max_wheel"));
  assert.equal(
    mapped,
    lines.replace(
      "        algorithm: Pid\n",
      "        algorithm: Pid\n        hardware:\n          max_speed: max_wheel\n",
    ),
  );
  assert.equal(ok(setHardwareMap(mapped, "other", "max_speed", null)), lines);
});

// A FW_HARDWARE input in a group: only the robot's hardware feeds it and the robot is outside every group
// (a group's tab has no robot node), so it is on the group's node in both targets, and its line drawn to it there
test("hardware: a group's FW_HARDWARE input is on the group's node in both targets, a line to it from the robot's hardware", () => {
  const m = readManifest(HW_MANIFEST);
  assert.ok(typeof m !== "string");
  const g = parseGraph(
    HW_GRAPH + "groups:\n  loop: { period: 10ms, blocks: [other] }\n",
    m,
    {},
    [],
    null,
    HW_ROBOTS,
  ).graph!;
  for (const target of ["real", "sim"] as const)
    assert.deepEqual(
      groupPins(g, "loop", {}, target).inputs.map((p) => [p.port.name, p.locked, p.hardware]),
      [["other.hw", true, true]],
      target,
    );
  const shown = foldGroups(g, {}, "real");
  assert.deepEqual(
    shown.blocks.find((b) => b.id === "loop:loop")!.inputs.map((p) => p.name),
    ["other.hw"],
  );
  // From the robot's hardware to the pin: it stands; from another block's output: refused, naming the group's block
  assert.equal(
    wireProblem(g, shown, {
      source: WORLD_ID,
      sourceHandle: HARDWARE_HANDLE,
      target: "loop:loop",
      targetHandle: "other.hw",
    }),
    null,
  );
  assert.match(
    wireProblem(g, shown, { source: "pid", sourceHandle: "y", target: "loop:loop", targetHandle: "other.hw" }) ?? "",
    /^other\.hw is hardware \(FW_HARDWARE p::Geom\): it takes only the robot's hardware/,
  );
  // In the group's tab, to the outline's side: no line, so no line's rule
  assert.equal(
    wireProblem(g, groupOnly(g, "loop")!, {
      source: "group:loop",
      sourceHandle: null,
      target: "other",
      targetHandle: "hw",
    }),
    null,
  );
});

test("hardware: robots: written by Add robot or from the world; one robot only", () => {
  const head = "version: 1\nros_distro: humble\nboxes:\n  main:\n    blocks:\n      a: { algorithm: fw/Not }\n";
  let text = ok(setRobot(head, "rover", "rover", "/robots/rover", null));
  assert.match(text, /^robots:\n  rover: \{ kind: rover, path: \/robots\/rover \}$/m);
  assert.ok(
    text.startsWith("version: 1\nros_distro: humble\nrobots:\n  rover:"),
    "after ros_distro:, as the guide writes it (03-tutorial-b1 F3)",
  );
  assert.ok(
    ok(setRobot("version: 1\nboxes: {}\n", "rover", "rover", null, null)).startsWith("version: 1\nrobots:\n  rover:"),
    "or version:",
  );
  assert.ok(
    ok(setRobot("{ version: 1 }\n", "rover", "rover", null, null)).includes("robots"),
    "a flow root: as before",
  );
  assert.ok(emptyGraphText("humble").startsWith("version: 1\nros_distro: humble\n"), "unquoted when it can be");
  assert.equal(ok(setRobot(text, "rover", "rover", "/robots/rover", null)), text); // there already
  assert.match(
    String((setRobot(text, "r2", "rover", null, null) as { error: string }).error),
    /the graph has the robot rover already: multi-robot is not supported yet/,
  );
  text = ok(setRobot(head, "r1", "rover", null, "r1", "lockstep"));
  assert.match(text, /r1: \{ kind: rover, instance: r1 \}/);
  assert.ok(
    text.startsWith(
      "version: 1\nros_distro: humble\nrobots:\n  r1: { kind: rover, instance: r1 }\nsim: { mode: lockstep }\nboxes:",
    ),
    text,
  );
  const g = parseGraph(text).graph!;
  assert.deepEqual(
    [g.world!.robotName, g.world!.name, g.world!.instance, g.world!.mode],
    ["r1", "rover", "r1", "lockstep"],
  );
});

test("the world's instance goes in the robots: entry", () => {
  const head =
    "version: 1\nros_distro: humble\nsim: { mode: lockstep }\nrobots:\n  rover: { kind: rover, path: /robots/rover }\nboxes: {}\n";
  const text = ok(setInstance(head, "r2"));
  assert.match(text, /^  rover: \{ kind: rover, path: \/robots\/rover, instance: r2 \}$/m);
  assert.match(text, /^sim: \{ mode: lockstep \}$/m);
  assert.equal(parseGraph(text).graph!.world.instance, "r2");
  const again = ok(setInstance(text, "r3"));
  assert.match(again, /instance: r3 \}/);
  assert.doesNotMatch(ok(setInstance(again, null)), /instance/);
  const none = "version: 1\nros_distro: humble\nsim: {}\nboxes: {}\n";
  assert.match(String((setInstance(none, "r1") as { error: string }).error), /no robot yet: Add robot… first/);
});

test("sim: mode and step_timeout from the robot node: written after robots:, set in place, and taken out", () => {
  const head =
    "version: 1\nros_distro: humble\nrobots:\n  rover: { kind: rover, path: /robots/rover }\nboxes:\n  main:\n    blocks:\n      a: { algorithm: fw/Not }\nedges: []\n";
  // lockstep: a new sim: after robots:, as the guide writes it
  const lock = ok(setSimKey(head, "mode", "lockstep"));
  assert.equal(lock, head.replace("/robots/rover }\n", "/robots/rover }\nsim: { mode: lockstep }\n"));
  assert.deepEqual([parseGraph(lock).graph!.world.mode, parseGraph(lock).graph!.world.stepTimeout], ["lockstep", null]);
  // its step timeout goes in beside it, and is changed in place
  const timed = ok(setSimKey(lock, "step_timeout", "500ms"));
  assert.match(timed, /^sim: \{ mode: lockstep, step_timeout: 500ms \}$/m);
  assert.equal(parseGraph(timed).graph!.world.stepTimeout, "500ms");
  assert.match(ok(setSimKey(timed, "step_timeout", "3s")), /^sim: \{ mode: lockstep, step_timeout: 3s \}$/m);
  // realtime takes mode out; the step timeout stays for lockstep again
  const real = ok(setSimKey(timed, "mode", null));
  assert.match(real, /^sim: \{ step_timeout: 500ms \}$/m);
  assert.deepEqual(
    [parseGraph(real).graph!.world.mode, parseGraph(real).graph!.world.stepTimeout],
    ["realtime", "500ms"],
  );
  assert.equal(ok(setSimKey(real, "mode", null)), real); // realtime already
  // a sim: left with nothing stays as sim: {}, the graph's sim target, while no block is bound to the world
  assert.equal(ok(setSimKey(lock, "mode", null)), head.replace("/robots/rover }\n", "/robots/rover }\nsim: {}\n"));
  // with one bound, sim: goes, and only its line
  const bound = head.replace("a: { algorithm: fw/Not }", "a: { driver: Imu, sim: { imu: imu } }");
  assert.equal(ok(setSimKey(ok(setSimKey(bound, "mode", "lockstep")), "mode", null)), bound);
  // a block sim: is set in place, its other lines and comments kept
  const block = head.replace("boxes:", "sim:\n  mode: realtime  # the world's pace\n  step_timeout: 1.5s\nboxes:");
  const set = ok(setSimKey(block, "mode", "lockstep"));
  assert.equal(set, block.replace("mode: realtime", "mode: lockstep"));
  assert.equal(ok(setSimKey(set, "step_timeout", null)), set.replace("  step_timeout: 1.5s\n", ""));
  assert.equal(ok(setSimKey(set, "mode", null)), set.replace("  mode: lockstep  # the world's pace\n", ""));
  // no robots: yet: at the end; a sim: that is not a map is the text's to change
  assert.match(
    ok(setSimKey("version: 1\nboxes: {}\n", "mode", "lockstep")),
    /^boxes: \{\}\nsim: \{ mode: lockstep \}\n$/m,
  );
  assert.match(
    String((setSimKey("version: 1\nsim: lockstep\n", "mode", "lockstep") as { error: string }).error),
    /sim: is not a map/,
  );
});

test("sim: what Run does to a running world of the other mode", () => {
  assert.equal(modeNote("lockstep", "lockstep"), null);
  assert.equal(modeNote("lockstep", null), null); // no world known
  assert.match(
    String(modeNote("lockstep", "realtime")),
    /^the world runs realtime: Run switches it to lockstep, and it starts over from step 0/,
  );
  assert.match(
    String(modeNote("realtime", "lockstep")),
    /^the world runs lockstep: Run switches it to realtime, and it goes on from where it is/,
  );
});

test("hardware: Change robot keeps the robot's name in the graph; a graph with sim: only gets robots:", () => {
  const head =
    "version: 1\nros_distro: humble\nrobots:\n  rover: { kind: rover, path: /robots/rover, instance: r1 }\nboxes:\n  main:\n    blocks:\n      a: { algorithm: fw/Not }\n" +
    "edges:\n  - robot://rover/hardware -> a.hw\n";
  const text = ok(replaceRobot(head, "crawler", "../robots/crawler", null));
  assert.match(text, /^  rover: \{ kind: crawler, path: \.\.\/robots\/crawler \}$/m); // robot://rover/ lines still name it
  assert.match(text, /robot:\/\/rover\/hardware -> a\.hw/);
  const simOnly = "version: 1\nros_distro: humble\nsim: { mode: lockstep }\nboxes: {}\n";
  const added = ok(replaceRobot(simOnly, "crawler", "/robots/crawler", null));
  assert.match(added, /^robots:\n  crawler: \{ kind: crawler, path: \/robots\/crawler \}$/m);
  assert.match(added, /mode: lockstep/);
  const w = parseGraph(added).graph!.world;
  assert.deepEqual([w.inRobots, w.robotName, w.none], [true, "crawler", false]);
});

test("sim: a binding refused for a missing TypeAdapter offers to write it, and only that one", () => {
  const g = parseGraph(SIM_GRAPH, null, {}, [], SIM).graph!;
  assert.deepEqual(missingAdapter(g, "wheels", "raw", "wheels"), {
    portType: "drive/Raw",
    msg: "sensor_msgs/msg/JointState",
  });
  assert.equal(missingAdapter(g, "wheels", "cmd", "wheels"), null); // it crosses as another .msg: a type has one
  assert.equal(missingAdapter(g, "wheels", "speeds", "joints"), null); // it binds
  assert.equal(missingAdapter(g, "wheels", "speeds", "wheels"), null); // the direction is wrong
  assert.equal(missingAdapter(g, "plan", "out", "imu"), null);
});

test("sim: a group's device shows on the group's node what the world binds, so that it is bound, and drawn, there", () => {
  const port = (name: string, role: "input" | "output", type: string) => ({
    name,
    role,
    type,
    trigger: null,
    generic: false,
    unknown: false,
  });
  const bindable = (p: string, dir: "output" | "input", type: string): SimPort => ({
    port: p,
    dir,
    type,
    wire: "",
    cpp: type.replace("/", "::"),
  });
  const block = (
    id: string,
    kind: string,
    inputs: [string, string][],
    outputs: [string, string][],
    simPorts: SimPort[] | null,
    y: number,
  ) => ({
    id,
    label: id,
    box: "drive",
    kind,
    type: id,
    missing: false,
    handlers: [],
    threads: 1,
    reentrant: false,
    onError: null,
    restartBackoff: null,
    canRestart: true,
    actuator: false,
    watchdogs: [],
    actuate: null,
    sim: {},
    targets: null,
    simPorts,
    x: 0,
    y,
    inputs: inputs.map(([n, t]) => port(n, "input", t)),
    outputs: outputs.map(([n, t]) => port(n, "output", t)),
  });
  const graph: GraphView = {
    boxes: ["drive"],
    resources: [],
    uris: [],
    blocks: [
      block(
        "wheels",
        "device",
        [["cmd", "ekf_nav/MotorCommand"]],
        [["speeds", "ekf_nav/WheelSpeeds"]],
        [bindable("speeds", "output", "ekf_nav/WheelSpeeds"), bindable("cmd", "input", "ekf_nav/MotorCommand")],
        0,
      ),
      block("speed", "algorithm", [["speeds", "ekf_nav/WheelSpeeds"]], [["cmd", "ekf_nav/WheelSpeeds"]], null, 100),
    ],
    edges: [
      {
        id: "wheels.speeds -> speed.speeds",
        from: "wheels.speeds",
        to: "speed.speeds",
        source: "wheels",
        sourcePort: "speeds",
        target: "speed",
        targetPort: "speeds",
        crossesBoxes: false,
      },
    ],
    groups: [
      { id: "drive_loop", period: "10ms", blocks: ["wheels", "speed"], jitterWarn: null, rtPriority: null, cpu: null },
    ],
    world: {
      id: WORLD_ID,
      robot: "/r/rover/robot.yaml",
      name: "rover",
      instance: null,
      mode: "realtime",
      stepTimeout: null,
      resources: SIM.resources,
      robotName: "rover",
      inRobots: true,
      none: false,
      hardware: null,
      x: 0,
      y: 0,
    },
  };
  const loop = (g: GraphView) => g.blocks.find((b) => b.id === "loop:drive_loop")!;
  // Under real, what only joins its blocks stays in its tab
  assert.deepEqual([loop(foldGroups(graph)).inputs, loop(foldGroups(graph)).outputs], [[], []]);
  // Under sim, each port of its device that the world binds is on its node, and cannot be hidden
  const sim = loop(foldGroups(graph, {}, "sim"));
  assert.deepEqual(
    [sim.inputs.map((p) => p.name), sim.outputs.map((p) => p.name)],
    [["wheels.cmd"], ["wheels.speeds"]],
  );
  const pins = groupPins(graph, "drive_loop", {}, "sim");
  assert.deepEqual(
    [...pins.inputs, ...pins.outputs].map((p) => [p.port.name, p.locked, p.world]),
    [
      ["wheels.cmd", true, true],
      ["wheels.speeds", true, true],
    ],
  );
  // One joined to outside the group too is locked for that line: its hint says so
  const joined = {
    ...graph,
    edges: [
      ...graph.edges,
      {
        id: "wheels.speeds -> x.in",
        from: "wheels.speeds",
        to: "x.in",
        source: "wheels",
        sourcePort: "speeds",
        target: "x",
        targetPort: "in",
        crossesBoxes: false,
      },
    ],
  };
  assert.deepEqual(
    groupPins(joined, "drive_loop", {}, "sim").outputs.map((p) => [p.port.name, p.locked, p.world]),
    [["wheels.speeds", true, undefined]],
  );
  // From that pin to the world: a type with no .msg form yet is refused, and its TypeAdapter offered
  assert.match(
    bindProblem(graph, "loop:drive_loop", "wheels.speeds", "joints") ?? "",
    /^wheels\.speeds is ekf_nav\/WheelSpeeds, which has no \.msg form/,
  );
  assert.deepEqual(missingAdapter(graph, "loop:drive_loop", "wheels.speeds", "joints"), {
    portType: "ekf_nav/WheelSpeeds",
    msg: "sensor_msgs/msg/JointState",
  });
  assert.deepEqual(missingAdapter(graph, "loop:drive_loop", "wheels.cmd", "wheels"), {
    portType: "ekf_nav/MotorCommand",
    msg: "sensor_msgs/msg/JointState",
  });
  // as the canvas asks, which shows the group as its node, not its blocks: refused there too, with the same why and offer
  const shown = foldGroups(graph, {}, "sim");
  const fromPin = {
    source: "loop:drive_loop",
    sourceHandle: "wheels.speeds",
    target: WORLD_ID,
    targetHandle: "joints",
  };
  assert.match(
    wireProblem(graph, shown, fromPin) ?? "",
    /^wheels\.speeds is ekf_nav\/WheelSpeeds, which has no \.msg form/,
  );
  assert.deepEqual(heldOf(graph, shown, fromPin)?.adapter, {
    portType: "ekf_nav/WheelSpeeds",
    msg: "sensor_msgs/msg/JointState",
  });
  assert.deepEqual(
    heldOf(graph, shown, {
      source: WORLD_ID,
      sourceHandle: "wheels",
      target: "loop:drive_loop",
      targetHandle: "wheels.cmd",
    })?.adapter,
    { portType: "ekf_nav/MotorCommand", msg: "sensor_msgs/msg/JointState" },
  );
});

test("sim: a block's targets, from the toggle on the block: real only, sim only, both again", () => {
  let text = SIM_GRAPH;
  text = ok(setTargets(text, "wheels", ["real"]));
  assert.match(text, /wheels: \{ device: WheelBus, sim: \{ speeds: joints \}, targets: \[real\] \}/);
  text = ok(setTargets(text, "wheels", ["sim"]));
  assert.match(text, /wheels: \{ device: WheelBus, sim: \{ speeds: joints \}, targets: \[sim\] \}/);
  text = ok(setTargets(text, "wheels", null));
  assert.match(text, /wheels: \{ device: WheelBus, sim: \{ speeds: joints \} \}/);
  assert.equal(ok(setTargets(text, "wheels", null)), text); // nothing to take out
  text = ok(setTargets(text, "lidar", ["sim"])); // one that had them: changed in place
  assert.match(text, /lidar: \{ driver: Lidar, targets: \[sim\] \}/);
  const g = parseGraph(text, null, {}, [], SIM).graph!;
  assert.deepEqual(g.blocks.find((x) => x.id === "lidar")!.targets, ["sim"]);
  assert.match(String((setTargets(text, "lidar", []) as { error: string }).error), /in no target/);
  assert.match(String((setTargets(text, "nope", ["real"]) as { error: string }).error), /no block 'nope'/);
  // Written over lines: its own line
  const long = HEAD + "      a:\n        algorithm: fw/Not\nedges: []\n";
  assert.match(
    ok(setTargets(long, "a", ["real"])),
    /      a:\n        algorithm: fw\/Not\n        targets: \[real\]\n/,
  );
});

test("sim: binding a port writes the block's sim:, unbinding takes it out, and sim: with the last", () => {
  let text = SIM_GRAPH;
  text = ok(setSimBinding(text, "wheels", "cmd", "wheels"));
  assert.match(text, /wheels: \{ device: WheelBus, sim: \{ speeds: joints, cmd: wheels \} \}/);
  text = ok(setSimBinding(text, "wheels", "speeds", "imu"));
  assert.match(text, /sim: \{ speeds: imu, cmd: wheels \}/);
  text = ok(setSimBinding(text, "wheels", "speeds", null));
  assert.match(text, /wheels: \{ device: WheelBus, sim: \{ cmd: wheels \} \}/);
  text = ok(setSimBinding(text, "wheels", "cmd", null));
  assert.match(text, /wheels: \{ device: WheelBus \}/);
  assert.equal(ok(setSimBinding(text, "wheels", "cmd", null)), text); // nothing to take out
  // A block written over lines
  const block = HEAD + "      imu:\n        driver: ImuSerial\n";
  const bound = ok(setSimBinding(block, "imu", "imu", "imu"));
  assert.equal(bound, HEAD + "      imu:\n        driver: ImuSerial\n        sim:\n          imu: imu\n");
  assert.equal(ok(setSimBinding(bound, "imu", "imu", null)), block);
  // A block only in the world is its bindings: with its last one it goes, its tap too; with more, the one goes
  const world = SIM_GRAPH.replace("edges: []\n", "edges: []\ntaps:\n  - { output: truth.pose, publish: true }\n");
  const gone = ok(setSimBinding(world, "truth", "pose", null));
  assert.ok(!gone.includes("truth"), gone);
  assert.match(gone, /wheels: \{ device: WheelBus, sim: \{ speeds: joints \} \}/);
  const two = world.replace(
    "truth: { sim: { pose: truth/base_link }",
    "truth: { sim: { pose: truth/base_link, imu: imu }",
  );
  assert.match(
    ok(setSimBinding(two, "truth", "imu", null)),
    /truth: \{ sim: \{ pose: truth\/base_link \}, targets: \[sim\] \}/,
  );
});

test("sim: a block only in the world, and the robot the graph drives", () => {
  const text = ok(addSimBlock(SIM_GRAPH, "main", "base", "base_link", "truth/base_link"));
  assert.match(text, /base: \{ sim: \{ base_link: truth\/base_link \}, targets: \[sim\] \}/);
  assert.ok("error" in addSimBlock(SIM_GRAPH, "main", "truth", "x", "imu"));
  // Add robot… to a graph that has sim: already: the world's settings stay as they are
  const added = ok(
    setRobot(
      "version: 1\nros_distro: humble\nsim: { mode: lockstep }\nboxes: {}\n",
      "rover",
      "rover",
      "/robots/rover",
      "r2",
    ),
  );
  assert.match(added, /^robots:\n  rover: \{ kind: rover, path: \/robots\/rover, instance: r2 \}$/m);
  assert.match(added, /^sim: \{ mode: lockstep \}$/m);
});

test("sim: which of the world's robots, written and taken out", () => {
  const text = ok(setInstance(SIM_GRAPH, "r2"));
  assert.match(text, /rover: \{ kind: rover, path: \.\.\/rover, instance: r2 \}/);
  assert.match(ok(setInstance(text, "r1")), /instance: r1 \}/);
  assert.equal(ok(setInstance(text, null)), SIM_GRAPH);
  assert.equal(ok(setInstance(SIM_GRAPH, null)), SIM_GRAPH);
});

test("sim: the running world as fw sim world says it", () => {
  const live = readWorldProbe(
    JSON.stringify({
      fw_sim_world: 1,
      where: "ROS_DOMAIN_ID 77, RMW the default",
      world: {
        op: "world",
        name: "isaac",
        mode: "realtime",
        instances: [
          { ns: "r1", robot: "rover" },
          { ns: "r2", robot: "rover" },
        ],
      },
      problem: "the world has several rover: r1, r2; name one",
      instance: "",
      clock: { count: 980, rate: 490, rtf: 0.98 },
      topics: [],
      ok: false,
    }),
  );
  assert.ok(typeof live !== "string");
  assert.deepEqual(
    [live.found, live.name, live.instances.map((i) => i.ns), live.rate, live.ok],
    [true, "isaac", ["r1", "r2"], 490, false],
  );
  assert.deepEqual(live.instances[0]!.resources, []);
  const none = readWorldProbe(
    '{"fw_sim_world":1,"where":"ROS_DOMAIN_ID 0 (not set), RMW the default","world":null,"problem":"","instance":"","clock":{"count":0,"rate":0.0,"rtf":0.000},"topics":[],"ok":false}',
  );
  assert.ok(typeof none !== "string" && !none.found && none.where.startsWith("ROS_DOMAIN_ID 0"));
  assert.match(readWorldProbe('{"fw_sim_world":2}') as string, /format 1/);
  assert.equal(readWorldProbe("nope"), "fw sim world gave no result");
});

test("sim: what the world built of a robot, as resources", () => {
  const r = worldResources({
    ns: "r1",
    robot: "rover",
    sensors: {
      imu: { kind: "imu", type: "sensor_msgs/msg/Imu" },
      front: { kind: "camera", type: "sensor_msgs/msg/Image" },
    },
    actuators: { wheels: { kind: "joint_velocity", type: "sensor_msgs/msg/JointState" } },
    truth: { base_link: "/r1/truth/base_link" },
  });
  assert.deepEqual(
    r.map((x) => [x.name, x.type, x.actuator]),
    [
      ["front", "sensor_msgs/msg/Image", false],
      ["front/camera_info", "sensor_msgs/msg/CameraInfo", false],
      ["imu", "sensor_msgs/msg/Imu", false],
      ["truth/base_link", "nav_msgs/msg/Odometry", false],
      ["wheels", "sensor_msgs/msg/JointState", true],
    ],
  );
  assert.deepEqual(worldResources({ ns: "r1", robot: "rover" }), []); // nothing built yet
});
