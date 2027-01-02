// The settings that are one value each (shared/settings.ts): their defaults are the reference page's, and a setting is
// offered where it means something, or where the file has it
import assert from "node:assert/strict";
import * as fs from "node:fs";
import * as path from "node:path";
import test from "node:test";
import { blockSettings, BOX_SETTINGS, durationText, inputSettings, restartsOf } from "../shared/settings";
import { parseGraph } from "../src/graph_model";
import { readManifest } from "../src/manifest";
import { manifestBlock } from "./suite/package";
import { HEAD } from "./support";

const page = (lang: "" | "en/") =>
  fs.readFileSync(path.resolve(__dirname, `../../../docs/${lang}reference/graph-file.md`), "utf8");

test("a box's defaults are those of the reference page, in both languages", () => {
  for (const lang of ["", "en/"] as const) {
    const rows = new Map(
      [...page(lang).matchAll(/^\| `(\w+)` \| ([^|]+) \|/gm)].map(([, key, value]) => [
        key!,
        value!.trim().replaceAll("`", ""),
      ]),
    );
    for (const s of BOX_SETTINGS) assert.equal(rows.get(s.key), s.byDefault, `${lang}graph-file.md: ${s.key}`);
  }
});

test("a time as the file writes one: the largest unit that gives a whole number", () => {
  assert.deepEqual([5e9, 250e6, 1500e3, 1, 0].map(durationText), ["5s", "250ms", "1500us", "1ns", "0ns"]);
});

const input = (name: string, trigger: string, more: object = {}) => ({ name, type: "fw/int32", trigger, ...more });
const handler = (kind: string, more: object = {}) => ({
  ...{ name: kind, kind, triggers: [], uses: [], emits: [], calls: [], resources: [] },
  ...more,
});
const manifest = readManifest(
  JSON.stringify({
    fw_manifest: 1,
    packages: [
      {
        package: "p",
        blocks: [
          manifestBlock("Arm", "algorithm", {
            inputs: [
              input("joint", "trigger", { watchdog_ns: 250_000_000, max_wait_ns: 20_000_000 }),
              input("halt", "trigger"),
              input("pose", "latest"),
              input("params", "latest", { params: "p::Gains" }),
            ],
            handlers: [
              handler("data", { triggers: ["joint"] }),
              handler("data", { triggers: ["halt"], emergency: true }),
              handler("safe_stop"),
            ],
            options: { threads: 2 },
          }),
          manifestBlock("Encoder", "device", {
            handlers: [handler("period", { period: { period_ns: 10_000_000, catchup: false } })],
          }),
          manifestBlock("Gyro", "device", { handlers: [handler("period", { period: null })] }),
          manifestBlock("Motor", "device", { inputs: [input("cmd", "trigger")], handlers: [handler("data")] }),
          manifestBlock("pair", "algorithm", {
            inputs: [input("a", "sync"), input("b", "sync")],
            options: { max_wait_ns: "unbounded" },
          }),
        ],
      },
    ],
    builtin: [
      manifestBlock("fw/Compare", "algorithm", { inputs: [input("a", "trigger"), input("b", "latest")] }),
      manifestBlock("fw/Gate", "algorithm", { inputs: [input("in", "trigger"), input("when", "latest")] }),
    ],
  }),
);
assert.ok(typeof manifest !== "string");
const block = (spec: string) => parseGraph(`${HEAD}      b: { ${spec} }\n`, manifest).graph!.blocks[0]!;
// key=what the file says (or the default), ! where it cannot be written
const shown = (rows: { key: string; written: string | null; byDefault: string | null; off?: string }[]) =>
  rows.map((s) => `${s.key}${s.off ? "!" : ""}=${s.written ?? `(${s.byDefault ?? ""})`}`).join(" ");
const of = (spec: string, group: string | null = null) => shown(blockSettings(block(spec), group));

test("a block's settings are those that its kind has, and what the file says besides", () => {
  assert.equal(of("algorithm: Arm"), "threads=(2)");
  assert.equal(of("algorithm: Arm, threads: 4"), "threads=4");
  assert.equal(of("algorithm: NotBuilt"), "threads=()");
  assert.equal(of("device: Encoder"), "period=(10ms) actuate=(false)");
  assert.equal(of("device: Gyro, period: 5ms"), "period=5ms actuate=(false)", "no PERIOD in its code");
  assert.equal(of("device: Motor, actuate: true"), "actuate=true", "it reads nothing");
  assert.equal(of("algorithm: fw/Compare"), "threads=() op=()");
  assert.equal(of("driver: x"), "");
  assert.equal(of("driver: x, op: lt, period: 1ms"), "period=1ms op=lt", "what does not belong can be taken out");
  // In a group the group says when it runs: what the file has all the same can be taken out
  assert.equal(of("algorithm: Arm", "loop"), "threads!=(2)");
  assert.equal(of("device: Encoder", "loop"), "period!=(10ms) actuate=(false)");
  assert.equal(of("device: Encoder, period: 5ms", "loop"), "period=5ms actuate=(false)");
  assert.match(blockSettings(block("device: Encoder"), "loop")[0]!.off!, /loop/);
  assert.equal(
    shown(restartsOf(block("algorithm: Arm, max_restarts: 3").written, 1)),
    "max_restarts=3 restart_window=()",
  );
});

test("an input's settings: what waits has a limit, an actuator's commands a watchdog, a gate's when a first value", () => {
  const ports = (spec: string) =>
    Object.fromEntries(block(spec).inputs.map((p) => [p.name, shown(inputSettings(block(spec), p))]));
  assert.deepEqual(ports("algorithm: Arm"), {
    joint: "watchdog=(250ms) input_timeout=() max_wait=(20ms)",
    halt: "input_timeout=() max_wait=()", // its ON_EMERGENCY: no command
    pose: "",
    params: "",
  });
  assert.deepEqual(ports("algorithm: pair, input_timeout: { a: 2s }, max_wait: { b: 1ms }"), {
    a: "input_timeout=2s max_wait=(unbounded)",
    b: "input_timeout=() max_wait=1ms",
  });
  assert.equal(ports("algorithm: fw/Gate, init: { when: false }").when, "init=false");
  assert.equal(ports("algorithm: fw/Gate").when, "init=()");
  assert.equal(ports("algorithm: fw/Compare").b, "");
  assert.equal(
    ports("algorithm: fw/Compare, watchdog: { b: 0 }").b,
    "watchdog=0",
    "what does not belong can be taken out",
  );
});

test("a box's settings and priority, and a connection's link and queue, as the file writes them", () => {
  const g = parseGraph(
    `version: 1
ros_distro: humble
cores: 8
boxes:
  p:
    workers: 4
    on_crash: restart
    restart_backoff: 2s
    priority: { realtime: 50, cpus: [2, 3], lock_memory: true }
    blocks: { a: { device: Motor }, n: { algorithm: fw/Not } }
  q: { blocks: { b: { algorithm: Arm } } }
  empty:
edges:
  - { from: n.out, to: b.joint, link: shm }
  - { from: n.out, to: "out://x.mcap", queue: 16 }
  - { from: n.more, to: "state://x", queue: { depth: 2, policy: drop_newest } }
  - n.out -> out://y.mcap
  - n.out -> state://y
`,
    manifest,
  ).graph!;
  assert.equal(g.cores, "8");
  assert.equal(g.rosDistro, "humble");
  assert.deepEqual(g.boxSettings!.p, {
    written: { workers: "4", on_crash: "restart", restart_backoff: "2s" },
    priority: { nice: null, realtime: 50, cpus: ["2", "3"], lockMemory: true },
  });
  assert.deepEqual(g.boxSettings!.empty, {
    written: {},
    priority: { nice: null, realtime: null, cpus: [], lockMemory: false },
  });
  const queue = (to: string) => {
    const q = g.edges.find((e) => e.to === to)!.queue;
    return q && [q.depth, q.policy, q.from, q.without.depth, q.without.policy];
  };
  assert.equal(g.edges[0]!.link, "shm");
  assert.equal(g.edges[1]!.link, undefined);
  assert.equal(queue("b.joint"), undefined);
  assert.deepEqual(queue("out://x.mcap"), [16, "drop_newest", "graph", 1024, "drop_newest"]);
  assert.deepEqual(queue("out://y.mcap"), [1024, "drop_newest", "default", 1024, "drop_newest"]);
  assert.deepEqual(queue("state://x"), [2, "drop_newest", "graph", 1, "drop_oldest"]);
  assert.equal(queue("state://y"), undefined, "only the newest is kept: nothing to choose");
});
