// The questions for new blocks, trees and parameter files
import assert from "node:assert/strict";
import * as fs from "node:fs";
import * as path from "node:path";
import test from "node:test";
import { FW_UNITS } from "../shared/spec_model";
import { readManifest } from "../src/manifest";
import type { Asker } from "../src/new_block";
import {
  buildNeeds,
  packageName,
  periodProblem,
  readTypes,
  scaffoldAdded,
  typeIdProblem,
  typeLabel,
} from "../src/new_block";
import type { ParamsSchema } from "../src/params_template";
import { configTarget, paramsFileText } from "../src/params_template";
import { askPortFields, askSync, durationProblem, keyKinds } from "../src/tree_header";

// Answers in the order the questions come; what was asked is kept to compare
function scripted(
  answers: (string | undefined)[],
): Asker & { asked: string[]; problems: ((v: string) => string | null)[] } {
  const queue = [...answers];
  const asked: string[] = [];
  const problems: ((v: string) => string | null)[] = [];
  const next = (q: string) => {
    asked.push(q);
    assert.ok(queue.length > 0, `no answer for: ${q}`);
    return queue.shift();
  };
  return {
    asked,
    problems,
    pick: async (title, choices) => {
      const a = next(`pick ${title}: ${choices.map((c) => c.value).join("|")}`);
      assert.ok(a === undefined || choices.some((c) => c.value === a), `${a} is not a choice of ${title}`);
      return a as never;
    },
    ask: async (prompt, _hint, problem) => {
      problems.push(problem);
      return next(`ask ${prompt}`);
    },
    pickType: async (title) => next(`type ${title}`),
  };
}

test("periods, the fw types rows, and what a written file still needs", () => {
  assert.equal(periodProblem("100ms"), null);
  assert.equal(periodProblem(" 2s "), null);
  for (const bad of ["", "100", "0ms", "1.5s", "10 ms", "5m"]) assert.notEqual(periodProblem(bad), null, bad);
  const rows = readTypes(
    JSON.stringify({
      fw_types: 1,
      types: [
        { id: "fw/bool", source: "fw", group: "fw", wire: null, cpp: "bool", header: null, enum: null },
        {
          id: "fw/Imu",
          source: "fw_messages",
          group: "fw sensor",
          wire: "sensor_msgs/msg/Imu",
          cpp: "fw::Imu",
          header: "fw/ros/msgs/sensor.hpp",
          enum: null,
        },
        {
          id: "std_msgs/msg/Bool",
          source: "ros",
          group: "std_msgs",
          wire: "std_msgs/msg/Bool",
          cpp: "std_msgs::msg::Bool",
          header: "std_msgs/msg/bool.hpp",
          enum: null,
        },
      ],
      errors: [],
    }),
  );
  assert.ok(Array.isArray(rows));
  assert.deepEqual(rows.map(typeLabel), [
    { label: "fw/bool", description: "bool · in this box only" },
    { label: "fw/Imu", description: "fw::Imu · sensor_msgs/msg/Imu" },
    { label: "std_msgs/msg/Bool", description: "std_msgs::msg::Bool" },
  ]);
  // Typed by hand: parameters are named as in C++, and a lone ':' would be read as a port's role
  for (const ok of ["my_pkg/Grid", "nav::SimParams", "a::b::C"]) assert.equal(typeIdProblem(ok), null, ok);
  for (const bad of ["", "my pkg/Grid", "nav:SimParams", "nav/Grid:latest", "a:::b", "[a", "a,b", "'a", "x#", ">a"])
    assert.match(typeIdProblem(bad) ?? "", /only as '::'/, bad);
  assert.match(readTypes(JSON.stringify({ fw_types: 2, types: [] })) as string, /format than 1/);
  assert.equal(readTypes("nope"), "fw types gave no result");
  assert.deepEqual(buildNeeds("// x: written by fw scaffold.\nvoid x() {}\n"), { todo: false, cmake: null });
  assert.deepEqual(
    buildNeeds("// x: written by fw scaffold. Each TODO_ name stops the build\nTODO_type y;\n").todo,
    true,
  );
  assert.deepEqual(
    buildNeeds(
      "// CMakeLists.txt needs find_package() of std_msgs and fw_add_blocks(LIBRARIES fw::ros ${std_msgs_TARGETS});\n// package.xml needs its <depend>.\n",
    ),
    {
      todo: false,
      cmake:
        "CMakeLists.txt needs find_package() of std_msgs and fw_add_blocks(LIBRARIES fw::ros ${std_msgs_TARGETS});",
    },
  );
  assert.equal(packageName('<package format="3">\n  <name> demo </name>\n</package>'), "demo");
  assert.equal(packageName("<package/>"), null);
  // What fw scaffold added to the build's files; what it left is not one of them
  assert.deepEqual(
    scaffoldAdded(
      "fw scaffold: wrote /p/algorithms/x/x.cpp\nfw scaffold: CMakeLists.txt: added find_package(std_msgs REQUIRED)\n" +
        "fw scaffold: package.xml: added <depend>std_msgs</depend>\nfw scaffold: CMakeLists.txt was not changed: it has no fw_add_blocks() call\n",
    ),
    ["CMakeLists.txt: added find_package(std_msgs REQUIRED)", "package.xml: added <depend>std_msgs</depend>"],
  );
  assert.deepEqual(scaffoldAdded("fw scaffold: wrote /p/x.cpp\n"), []);
});

test("a tree input's or output's questions (C1): type, mode, a queue for trigger and wake, init for latest", async () => {
  let a = scripted(["geometry_msgs/PoseStamped", "trigger", "4", "drop_oldest"]);
  assert.deepEqual(await askPortFields("inputs", "goal", null, a), {
    fields: "{ type: geometry_msgs/PoseStamped, mode: trigger, queue: { depth: 4, policy: drop_oldest } }",
    mode: "trigger",
  });
  assert.match(a.problems[0]!("0")!, /1 or more/, "a depth is 1 or more");
  assert.ok(a.problems[0]!("x"));
  assert.equal(a.problems[0]!("12"), null);
  a = scripted(["wake", "1", "drop_newest"]);
  assert.equal(
    (await askPortFields("inputs", "done", "fw/bool", a))?.fields,
    "{ type: fw/bool, mode: wake, queue: { depth: 1, policy: drop_newest } }",
  );
  assert.ok(!a.asked.some((q) => q.startsWith("type")), "a type known is not asked");
  a = scripted(["latest", "0.5"]);
  assert.equal(
    (await askPortFields("inputs", "gain", "fw/float64", a))?.fields,
    "{ type: fw/float64, mode: latest, init: 0.5 }",
  );
  a = scripted(["latest", ""]);
  assert.equal(
    (await askPortFields("inputs", "gain", "fw/float64", a))?.fields,
    "{ type: fw/float64, mode: latest }",
    "empty: no init",
  );
  a = scripted(["latest"]);
  assert.equal(
    (await askPortFields("inputs", "gain", "fw/float64", a, "3"))?.fields,
    "{ type: fw/float64, mode: latest, init: 3 }",
    "a key's own init is kept, not asked",
  );
  a = scripted(["sync"]);
  assert.deepEqual(await askPortFields("inputs", "scan", "fw/float64", a), {
    fields: "{ type: fw/float64, mode: sync }",
    mode: "sync",
  });
  a = scripted(["none"]);
  assert.deepEqual(
    await askPortFields("inputs", "pose", "fw/float64", a),
    { fields: "{ type: fw/float64 }", mode: null },
    "a SubTree's input: no mode, which would have no effect there",
  );
  a = scripted(["fw/int32"]);
  assert.deepEqual(await askPortFields("outputs", "n", null, a), { fields: "{ type: fw/int32 }", mode: null });
  assert.equal(a.asked.length, 1, "an output has a type only");
  for (const n of [1, 2, 3]) {
    const answers: (string | undefined)[] = ["fw/int32", "trigger", "4", "drop_oldest"];
    answers.length = n;
    answers.push(undefined);
    assert.equal(
      await askPortFields("inputs", "x", null, scripted(answers)),
      undefined,
      `a cancel at question ${n + 1} writes nothing`,
    );
  }
  a = scripted(["slop", "10ms"]);
  assert.deepEqual(await askSync(a), ["slop", "10ms"]);
  assert.deepEqual(await askSync(scripted(["exact"])), ["exact", "true"]);
  assert.equal(await askSync(scripted(["slop", undefined])), undefined);
  assert.equal(durationProblem("100ms"), null);
  assert.equal(durationProblem("1.5s"), null);
  assert.match(durationProblem("100")!, /unit/);
  assert.match(durationProblem("0ms")!, /greater than 0/);
  // A key for a port let go over empty space
  assert.deepEqual(
    keyKinds("in").map((c) => c.value),
    ["implicit", "blackboard", "inputs"],
  );
  assert.deepEqual(
    keyKinds("out").map((c) => c.value),
    ["implicit", "blackboard", "outputs"],
  );
  assert.deepEqual(
    keyKinds("inout").map((c) => c.value),
    ["implicit", "blackboard", "inputs", "outputs"],
  );
});

test("a parameter file's first text: each field with its default, what it is in a comment, under the URI's scope", () => {
  const field = (
    key: string,
    type: string,
    def: string | null,
    min: number | null = null,
    max: number | null = null,
    desc = "",
  ) => ({ key, group: "", type, default: def, min, max, desc });
  const schemas = new Map<string, ParamsSchema>([
    [
      "nav::Ekf",
      {
        type: "nav::Ekf",
        fields: [
          field("q_pos", "float64", null, 0, 10),
          field("gain", "float64", "0.2", 0, 1, "how much of a correction is taken"),
          field("frame", "string", '"map"'),
          field("noise", "nav::Noise", null, null, null, "per sensor"),
        ],
      },
    ],
    ["nav::Noise", { type: "nav::Noise", fields: [field("gps", "float64", "1", 0.0001, null)] }],
    ["nav::Other", { type: "nav::Other", fields: [field("gain", "int32", "3"), field("extra", "bool", "false")] }],
  ]);
  assert.equal(
    paramsFileText([{ scope: "", type: "nav::Ekf" }], schemas),
    "# nav::Ekf: its fields and their defaults\n" +
      "q_pos:  # required: float64, 0 .. 10\n" +
      "gain: 0.2  # float64, 0 .. 1: how much of a correction is taken\n" +
      'frame: "map"  # string\n' +
      "noise:  # per sensor\n" +
      "  gps: 1  # float64, from 0.0001\n",
  );
  // A scope is the keys above it; two structures at one scope share its keys, the first to name one saying what it is
  assert.equal(
    paramsFileText(
      [
        { scope: "left/cam", type: "nav::Noise" },
        { scope: "", type: "nav::Noise" },
        { scope: "", type: "nav::Other" },
        { scope: "", type: "nav::Noise" },
        { scope: "", type: "not::Known" },
      ],
      schemas,
    ),
    "# nav::Noise, nav::Other: its fields and their defaults\n" +
      "gps: 1  # float64, from 0.0001\n" +
      "gain: 3  # int32\n" +
      "extra: false  # bool\n" +
      "left:\n  cam:\n" +
      "    # nav::Noise: its fields and their defaults\n" +
      "    gps: 1  # float64, from 0.0001\n",
  );
  assert.equal(paramsFileText([{ scope: "", type: "not::Known" }], schemas), null);
  assert.equal(paramsFileText([], schemas), null);
  assert.deepEqual(configTarget("config://sensors/imu.yaml"), { file: "sensors/imu.yaml", scope: "" });
  assert.deepEqual(configTarget("config://a.yaml#/left/cam:tuning"), { file: "a.yaml", scope: "left/cam" });
  assert.equal(configTarget("out://a.mcap"), null);
  assert.equal(configTarget("config://"), null);
  const m = readManifest(
    JSON.stringify({
      fw_manifest: 1,
      builtin: [],
      packages: [
        { package: "nav", blocks: [], params: [schemas.get("nav::Noise")] },
        { package: "old", blocks: [] },
      ],
    }),
  );
  assert.ok(typeof m !== "string" && m.params.get("nav::Noise")?.fields[0]!.key === "gps");
});

test("the units of FW_HARDWARE are fw's: src/units.cpp's table", () => {
  const table = fs.readFileSync(path.join(path.resolve(__dirname, "../.."), "../src/units.cpp"), "utf8");
  const cpp = [...table.matchAll(/\{"([^"]+)", "([^"]+)", [^}]+\}/g)].map((m) => ({ name: m[1], dimension: m[2] }));
  assert.ok(cpp.length > 10, "the table was read");
  assert.deepEqual(FW_UNITS, cpp);
});
