// The operations the canvases send are those fw graph edit and fw tree edit have, with the same parameters.
// tests/fixtures/<graph|tree>_operations.json is what `fw <graph|tree> operations --json` says, which fw's own tests
// (check_fw_graph.py, check_fw_tree.py) hold it to.
import assert from "node:assert/strict";
import * as fs from "node:fs";
import * as path from "node:path";
import test from "node:test";
import type { GraphOperation } from "../src/graph_operations";
import type { TreeOperation } from "../src/tree_operations";
import { nodeAt } from "../src/tree_operations";

type Kind = "text" | "number" | "flag" | "list" | "map" | "edges";
// Every operation of the type and every key of it: one that is missing here, or too many, does not compile
type Sent<All extends { op: string }> = { [O in All as O["op"]]: Record<Exclude<keyof O, "op">, Kind> };

const GRAPH: Sent<GraphOperation> = {
  add_block: {
    name: "text",
    kind: "text",
    type: "text",
    box: "text",
    new_box: "flag",
    files: "list",
    topics: "map",
    service: "text",
    timeout: "text",
  },
  add_resource: { name: "text", type: "text", plugin: "text", box: "text", new_box: "flag" },
  replace_block: { block: "text", kind: "text", type: "text" },
  rename: { from: "text", to: "text" },
  remove: { nodes: "list", edges: "edges", boxes: "list", groups: "list" },
  connect: { from: "text", to: "text" },
  set_edge_qos: { from: "text", to: "text", reliability: "text", depth: "number" },
  set_edge_link: { from: "text", to: "text", link: "text" },
  set_edge_queue: { from: "text", to: "text", depth: "number", policy: "text" },
  set_queue: { block: "text", port: "text", depth: "number", policy: "text" },
  set_on_error: { block: "text", value: "text", backoff: "text" },
  set_block: { block: "text", key: "text", value: "text" },
  set_input: { block: "text", port: "text", key: "text", value: "text" },
  set_targets: { block: "text", targets: "list" },
  set_files: { block: "text", files: "list" },
  set_ros: { block: "text", map: "text", key: "text", value: "text" },
  set_topic_options: {
    block: "text",
    port: "text",
    stamp: "text",
    static: "flag",
    reliability: "text",
    depth: "number",
    durability: "text",
  },
  set_service_option: { block: "text", key: "text", value: "text" },
  set_resource: { resource: "text", key: "text", value: "text" },
  set_tap: { kind: "text", ref: "text", switch: "text", on: "flag", period: "text" },
  set_tap_option: { kind: "text", ref: "text", key: "text", value: "text" },
  add_box: { name: "text" },
  rename_box: { from: "text", to: "text" },
  set_box: { box: "text", key: "text", value: "text" },
  set_on_crash: { box: "text", value: "text", backoff: "text" },
  set_priority: { box: "text", nice: "number", realtime: "number", cpus: "list", lock_memory: "flag" },
  move_to_box: { nodes: "list", box: "text" },
  add_group: {
    name: "text",
    blocks: "list",
    period: "text",
    jitter_warn: "text",
    rt_priority: "number",
    cpu: "number",
  },
  rename_group: { from: "text", to: "text" },
  set_group_blocks: { group: "text", blocks: "list" },
  set_group: { group: "text", key: "text", value: "text" },
  set_sim_time: { on: "flag" },
  set_graph: { key: "text", value: "text" },
  set_description: { value: "text" },
  set_sim: { key: "text", value: "text" },
  add_robot: { kind: "text", name: "text", path: "text", instance: "text", sim_mode: "text" },
  replace_robot: { kind: "text", path: "text", instance: "text" },
  rename_robot: { name: "text" },
  set_instance: { instance: "text" },
  bind_sim: { block: "text", port: "text", resource: "text" },
  add_sim_block: { name: "text", port: "text", resource: "text", box: "text" },
  map_hardware: { block: "text", field: "text", entry: "text" },
  add_port: { side: "text", name: "text", end: "text" },
  rename_port: { from: "text", to: "text" },
  add_probe: { probe: "text", entries: "list" },
  drop_probe: { probe: "text", entry: "text" },
  rename_probe: { from: "text", to: "text" },
};

const INPUT = { mode: "text", depth: "number", policy: "text", init: "text" } as const;
const TREE: Sent<TreeOperation> = {
  add_node: { kind: "text", name: "text", parent: "text", index: "number", tree: "text" },
  remove_nodes: { nodes: "list" },
  move_node: { node: "text", parent: "text", index: "number" },
  set_node: { node: "text", key: "text", value: "text" },
  connect: { node: "text", port: "text", key: "text" },
  add_key: { section: "text", name: "text", type: "text", ...INPUT },
  set_key: { key: "text", field: "text", value: "text" },
  set_mode: { key: "text", mode: "text", depth: "number", policy: "text" },
  set_queue: { key: "text", depth: "number", policy: "text" },
  move_key: { key: "text", to: "text", type: "text", ...INPUT },
  rename_key: { from: "text", to: "text" },
  remove_key: { key: "text" },
  remove_resource: { resource: "text" },
  set_tick: { period: "text" },
  set_sync: { slop: "text", exact: "flag" },
};

for (const [what, sent] of [
  ["graph", GRAPH],
  ["tree", TREE],
] as const)
  test(`the operations the ${what} canvas sends are fw ${what} edit's, parameter for parameter`, () => {
    const file = path.resolve(__dirname, `../../../tests/fixtures/${what}_operations.json`);
    const has = JSON.parse(fs.readFileSync(file, "utf8")) as {
      op: string;
      parameters: { name: string; kind: Kind }[];
    }[];
    assert.deepEqual(
      sent,
      Object.fromEntries(has.map((o) => [o.op, Object.fromEntries(o.parameters.map((p) => [p.name, p.kind]))])),
    );
  });

test("a node is named to fw by where it is", () => {
  assert.equal(nodeAt([]), ".");
  assert.equal(nodeAt([0]), "0");
  assert.equal(nodeAt([0, 2, 11]), "0.2.11");
});
