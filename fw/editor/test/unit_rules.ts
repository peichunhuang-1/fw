// The editor's group, binding, queue, stamp and resource rules decide as fw check does: the cases of
// tests/fixtures/rules (README.md there), on each graph as the canvas has it from what fw says of it (fw.json, which the
// ctest rules keeps current). fw check's side of the same cases is tests/check_rules.py.
import assert from "node:assert/strict";
import * as fs from "node:fs";
import * as path from "node:path";
import test from "node:test";
import type { YAMLMap } from "yaml";
import { parse as parseYaml, parseDocument } from "yaml";
import type { QueuePolicy } from "../shared/queues";
import { optionOff } from "../shared/resource_options";
import type { RosStamp } from "../shared/ros_topics";
import type { RobotInfo, SimInfo } from "../src/check";
import { parseGraph } from "../src/graph_model";
import { groupNameProblem, groupProblem } from "../src/group_check";
import { FILE_RESOURCE, readManifest } from "../src/manifest";
import { bindProblem } from "../webview/sim_bind";

interface Case {
  case: string;
  group?: string[];
  name?: string;
  own?: string;
  bind?: { block: string; sim: Record<string, string> };
  expect: "ok" | "refused";
  fw?: string;
  editor?: string;
  queue?: { port: string; graph?: number | { depth: number; policy: QueuePolicy } };
  depth?: number;
  stamps?: { port: string; takes: RosStamp[] };
  resource?: { name: string; options: Record<string, string | number | boolean> };
}

const dir = path.join(path.resolve(__dirname, "../.."), "../tests/fixtures/rules");
const said = JSON.parse(fs.readFileSync(path.join(dir, "fw.json"), "utf8")) as {
  manifest: unknown;
  fixtures: Record<string, { sim: SimInfo | null; robots: RobotInfo[] }>;
};
const manifest = readManifest(JSON.stringify(said.manifest));
const files = fs
  .readdirSync(dir)
  .filter((f) => f.endsWith(".yaml"))
  .sort();

// The graph with this queue written for the input
function queued(graph: string, block: string, port: string, queue: object): string {
  const doc = parseDocument(graph);
  const box = (doc.get("boxes") as YAMLMap).items.find((b) => (b.value as YAMLMap).hasIn(["blocks", block]))!;
  doc.setIn(["boxes", box.key, "blocks", block, "queue"], doc.createNode({ [port]: queue }));
  return String(doc);
}

test("the rule fixtures: fw.json has the blocks and every graph", () => {
  assert.ok(typeof manifest !== "string" && manifest.blocks.size > 0, `fw.json's manifest: ${String(manifest)}`);
  assert.deepEqual(Object.keys(said.fixtures).sort(), files);
});

for (const file of files) {
  test(`the rule fixtures: ${file} decides as fw check`, () => {
    if (typeof manifest === "string") return assert.fail(manifest);
    const fixture = parseYaml(fs.readFileSync(path.join(dir, file), "utf8")) as { graph: string; cases: Case[] };
    const { sim, robots } = said.fixtures[file]!;
    const read = (text: string) => {
      const parsed = parseGraph(text, manifest, {}, [], sim, robots);
      assert.ok(parsed.graph, `${file}: ${parsed.error}`);
      return parsed.graph!;
    };
    const graph = read(fixture.graph);
    assert.ok(fixture.cases.length > 0);
    for (const c of fixture.cases) {
      const what = `${file}: ${c.case}`;
      if (c.queue) {
        const [block, port] = c.queue.port.split(".") as [string, string];
        const over = typeof c.queue.graph === "number" ? { depth: c.queue.graph } : c.queue.graph;
        const changed = over ? read(queued(fixture.graph, block, port, over)) : graph;
        const queue = changed.blocks.find((b) => b.id === block)?.inputs.find((p) => p.name === port)?.queue;
        assert.equal(queue?.depth, c.depth, what);
        if (over && "policy" in over) assert.equal(queue?.policy, over.policy, what);
        continue;
      }
      if (c.stamps) {
        const [block, port] = c.stamps.port.split(".") as [string, string];
        const topic = graph.blocks.find((b) => b.id === block)?.ros?.find((n) => n.key === port)?.topic;
        assert.deepEqual(topic?.stamps, c.stamps.takes, what);
        continue;
      }
      let problem: string | null;
      if (c.group) {
        problem =
          c.own !== undefined
            ? groupProblem(graph, c.group, c.own)
            : (groupNameProblem(
                c.name ?? "cycle",
                graph.groups.map((g) => g.id),
              ) ?? groupProblem(graph, c.group));
      } else if (c.bind) {
        const { block, sim: bindings } = c.bind;
        problem =
          Object.entries(bindings)
            .map(([port, res]) => bindProblem(graph, block, port, res))
            .find((p) => p !== null) ?? null;
      } else if (c.resource) {
        // Each option as the panel has it once the others are there
        const { name, options } = c.resource;
        const written = Object.entries(options).map(([k, v]) => [k, String(v)] as const);
        const file = graph.resources.find((r) => r.id === name)!.type === FILE_RESOURCE;
        const off = (key: string) => optionOff(file, Object.fromEntries(written.filter(([k]) => k !== key)), key);
        problem = written.map(([k]) => off(k)).find((p) => p !== null) ?? null;
      } else {
        return assert.fail(`${what}: a case is a group, a bind, a queue, stamps or a resource`);
      }
      if (c.expect === "ok") assert.equal(problem, null, what);
      else {
        assert.equal(c.expect, "refused", what);
        assert.ok(
          c.editor && problem?.includes(c.editor),
          `${what}: the editor says ${JSON.stringify(problem)}, not '${c.editor}'`,
        );
      }
    }
  });
}
