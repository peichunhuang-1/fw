// The form of a parameter file: what it shows of the file, what each field takes, and which structure reads which URI
import assert from "node:assert/strict";
import * as fs from "node:fs";
import * as os from "node:os";
import * as path from "node:path";
import test from "node:test";
import { parse } from "yaml";
import type { ConfigField } from "../shared/config_form";
import { rangeText, valueProblem } from "../shared/config_form";
import { structuresOf, subgraphConfigs } from "../src/config_reads";
import { configView, yamlOf } from "../src/config_view";
import { parseGraph } from "../src/graph_model";
import type { Manifest } from "../src/manifest";
import type { ParamsField, ParamsSchema } from "../src/params_template";

const field = (key: string, type: string, more: Partial<ParamsField> = {}): ParamsField => ({
  ...{ key, group: "", type, default: null, min: null, max: null, desc: "", unit: "" },
  ...more,
});
const GAINS: ParamsSchema = {
  type: "p::Gains",
  groups: [
    { name: "", persist: "ask" },
    { name: "debug", persist: "never" },
  ],
  fields: [
    field("kp", "float64", { default: "0.5", min: 0, max: 10, desc: "proportional" }),
    field("rate", "int32"),
    field("name", "string", { default: '"base"' }),
    field("limits", "float64[2]", { default: "[1, 2]", min: 0 }),
    field("verbose", "bool", { default: "false", group: "debug" }),
    field("filter", "p::Filter"),
    field("mode", "p/Mode", { default: "AUTO" }),
  ],
};
const FILTER: ParamsSchema = { type: "p::Filter", fields: [field("cut/off", "float32", { default: "3" })] };
const SCHEMAS = new Map([GAINS, FILTER].map((s) => [s.type, s]));
const ENUMS = new Map([["p/Mode", ["AUTO", "MANUAL"]]]);

const view = (text: string | null, at: string[] = []) =>
  configView("g.yaml", text, [{ path: at, type: "p::Gains" }], SCHEMAS, ENUMS)!;
const fields = (text: string | null, at: string[] = []) =>
  Object.fromEntries(view(text, at).parts[0]!.fields.map((f) => [f.name, f]));

test("a parameter file's fields: what is written, what there is without, and where each is", () => {
  const now = fields('kp: 1.50\nrate: 20\nname: "a b"\nlimits: [3, 4]\nfilter: { cut/off: 2 }\nmode: MANUAL\n');
  const written = Object.fromEntries(Object.entries(now).map(([name, f]) => [name, f.written]));
  assert.deepEqual(written, {
    ...{ kp: "1.50", rate: "20", name: "a b", limits: "[3, 4]", verbose: null },
    ...{ "filter.cut/off": "2", mode: "MANUAL" },
  });
  const byDefault = Object.values(now).map((f) => f.byDefault);
  assert.deepEqual(byDefault, ["0.5", null, "base", "[1, 2]", "false", "3", "AUTO"]);
  const kinds = Object.values(now).map((f) => f.kind);
  assert.deepEqual(kinds, ["number", "integer", "text", "list", "flag", "number", "choice"]);
  assert.equal(now["filter.cut/off"]!.key, "/filter/cut~1off");
  assert.deepEqual(now["mode"]!.options, ["AUTO", "MANUAL"]);
  assert.deepEqual([now["kp"]!.persist, now["verbose"]!.persist], [true, false]);
  assert.ok(Object.values(now).every((f) => f.problem === null));
});

test("what fw refuses in the file is told at its field, and what is no field by name", () => {
  const now = view("kp: 20\nlimits: [1]\nname: 3\nverbose: yes\nold: 1\nfilter: { cut/off: 1, a/b: 2 }\n");
  const problems = Object.fromEntries(now.parts[0]!.fields.flatMap((f) => (f.problem ? [[f.name, f.problem]] : [])));
  assert.deepEqual(problems, {
    kp: "It has to be 0 to 10",
    rate: "It has to be given",
    limits: "It has to be a list of 2",
    verbose: "It has to be true or false",
  });
  assert.deepEqual(now.parts[0]!.unknown, [
    { key: "/old", name: "old" },
    { key: "/filter/a~1b", name: "filter.a/b" },
  ]);
});

test("a part of a file, no file, a file that cannot be read, and a structure that is not known", () => {
  assert.equal(fields("left:\n  kp: 2\nright: 3\n", ["left"])["kp"]!.written, "2");
  assert.equal(fields("left:\n  kp: 2\n", ["left"])["kp"]!.key, "/left/kp");
  assert.equal(fields("right: 3\n", ["left"])["kp"]!.written, null);
  const none = view(null);
  assert.ok(none.missing && none.error === null && none.parts[0]!.fields.every((f) => f.written === null));
  assert.ok(!view("").missing);
  assert.match(view("kp: [1").error!, /\S/);
  assert.match(view("- 1\n").error!, /not a map/);
  assert.equal(configView("g.yaml", "", [{ path: [], type: "p::None" }], SCHEMAS), null);
});

test("an overrides file shows each file it stands over, whose values are what there is without", () => {
  const over = { file: "sub/g.yaml", text: "kp: 7\nrate: 30\n" };
  const now = configView(
    "slam.yaml",
    "sub/g.yaml:\n  kp: 8\n",
    [{ path: [], type: "p::Gains", over }],
    SCHEMAS,
    ENUMS,
  )!;
  const [kp, rate, name] = now.parts[0]!.fields;
  assert.equal(now.parts[0]!.of, "sub/g.yaml");
  assert.deepEqual([kp!.key, kp!.written, kp!.byDefault], ["/sub~1g.yaml/kp", "8", "7"]);
  assert.deepEqual([rate!.written, rate!.byDefault, rate!.problem], [null, "30", null]);
  assert.equal(name!.byDefault, "base");
});

test("what a field takes", () => {
  const problem = (type: string, kind: ConfigField["kind"], value: string, more: Partial<ConfigField> = {}) =>
    valueProblem({ type, kind, min: null, max: null, ...more }, value);
  assert.equal(problem("float64", "number", "-1.5e3"), null);
  assert.equal(problem("float64", "number", "fast"), "a number");
  assert.equal(problem("float64", "number", " "), "a number");
  assert.equal(problem("int32", "integer", "1.5"), "a whole number");
  assert.equal(problem("uint8", "integer", "-1"), "not below 0");
  assert.equal(problem("int32", "integer", "9", { min: 1, max: 8 }), "1 to 8");
  assert.equal(problem("float64[]", "list", "[]"), null);
  assert.equal(problem("float64[]", "list", "1, 2"), "a list: [1, 2]");
  assert.equal(problem("float64[2]", "list", "[1, 2, 3]"), "a list of 2");
  assert.equal(problem("float64[]", "list", "[1, -2]", { min: 0 }), "each from 0");
  assert.equal(problem("string[]", "list", "[a, b]"), null);
  assert.equal(problem("string", "text", ""), null);
  assert.deepEqual([rangeText(null, 3), rangeText(null, null)], ["up to 3", ""]);
});

test("a typed text is written so that YAML reads the same text", () => {
  for (const t of ["slow", "true", "1.0", "", "a: b", "~", "null", "a b", "{x}", "# no", "maps/a.pgm", 'say "x"', "no"])
    assert.equal(parse(yamlOf({ kind: "text" }, t)), t, t);
  assert.equal(yamlOf({ kind: "text" }, "maps/a.pgm"), "maps/a.pgm");
  assert.equal(yamlOf({ kind: "number" }, " 2.50 "), "2.50");
});

test("which structure reads a URI, in the graph and in the sub-graphs of a sub-graph", () => {
  const io = (name: string, type: string) => ({ name, type, trigger: "latest" });
  const block = (name: string, inputs: object[], outputs: object[] = []) => [
    name,
    { name, kind: "algorithm", inputs, outputs, resources: [], calls: [], serves: [], handlers: [], options: {} },
  ];
  const manifest = {
    blocks: new Map([
      block("ctl", [io("gains", "p::Gains")], [{ name: "better", type: "p::Gains" }]),
      block("lp", [io("f", "p::Filter")]),
    ] as never),
    params: SCHEMAS,
  } as unknown as Manifest;
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "fw-configs-"));
  try {
    const inner = path.join(dir, "inner.subgraph.yaml");
    const outer = path.join(dir, "outer.subgraph.yaml");
    fs.writeFileSync(inner, "version: 1\nblocks:\n  l: { algorithm: lp }\nedges:\n  - config://f.yaml#/a/b -> l.f\n");
    fs.writeFileSync(
      outer,
      "version: 1\nblocks:\n  c: { algorithm: ctl }\n  i: { subgraph: inner.subgraph.yaml }\n  me: { subgraph: outer.subgraph.yaml }\n" +
        "edges:\n  - config://g.yaml -> c.gains\n",
    );
    assert.deepEqual(subgraphConfigs(outer, dir, [], manifest), [
      { key: "g.yaml", path: [], type: "p::Gains" },
      { key: "i/f.yaml", path: ["a", "b"], type: "p::Filter" },
    ]);
  } finally {
    fs.rmSync(dir, { recursive: true });
  }
  const { graph } = parseGraph(
    "version: 1\nboxes:\n  m:\n    blocks:\n      c: { algorithm: ctl }\n      l: { algorithm: lp }\n" +
      "edges:\n  - config://a.yaml -> [c.gains]\n  - config://b.yaml#/x -> l.f\n  - c.better -> config://new.yaml\n",
    manifest,
  );
  const of = (uri: string) => structuresOf(graph!, uri, SCHEMAS);
  assert.deepEqual(of("config://a.yaml"), ["p::Gains"]);
  assert.deepEqual(of("config://b.yaml#/x"), ["p::Filter"]);
  assert.deepEqual(of("config://new.yaml"), ["p::Gains"], "a file that is only proposed to");
  assert.deepEqual(of("config://none.yaml"), []);
});
