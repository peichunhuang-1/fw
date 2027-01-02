// The operations the canvas sends are those fw graph edit has, with the same parameters. tests/fixtures/graph_operations.json
// is what `fw graph operations --json` says, which fw's own test (check_fw_graph.py) holds it to.
import assert from "node:assert/strict";
import * as fs from "node:fs";
import * as path from "node:path";
import test from "node:test";
import type { GraphOperation } from "../src/graph_operations";

type Kind = "text" | "number" | "flag" | "list" | "map" | "edges";
// Every operation of GraphOperation and every key of it: one that is missing here, or too many, does not compile
const SENT: { [O in GraphOperation as O["op"]]: Record<Exclude<keyof O, "op">, Kind> } = {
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
  set_queue: { block: "text", port: "text", depth: "number", policy: "text" },
  set_on_error: { block: "text", value: "text", backoff: "text" },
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
  add_box: { name: "text" },
  rename_box: { from: "text", to: "text" },
  set_box: { box: "text", key: "text", value: "text" },
  move_to_box: { nodes: "list", box: "text" },
  add_group: {
    name: "text",
    blocks: "list",
    period: "text",
    jitter_warn: "text",
    rt_priority: "number",
    cpu: "number",
  },
  set_group_blocks: { group: "text", blocks: "list" },
  set_group: { group: "text", key: "text", value: "text" },
  set_sim_time: { on: "flag" },
  set_sim: { key: "text", value: "text" },
  add_robot: { kind: "text", name: "text", path: "text", instance: "text", sim_mode: "text" },
  replace_robot: { kind: "text", path: "text", instance: "text" },
  set_instance: { instance: "text" },
  bind_sim: { block: "text", port: "text", resource: "text" },
  add_sim_block: { name: "text", port: "text", resource: "text", box: "text" },
  map_hardware: { block: "text", field: "text", entry: "text" },
  add_port: { side: "text", name: "text", end: "text" },
  add_probe: { probe: "text", entries: "list" },
  drop_probe: { probe: "text", entry: "text" },
  rename_probe: { from: "text", to: "text" },
};

test("the operations the canvas sends are fw graph edit's, parameter for parameter", () => {
  const file = path.resolve(__dirname, "../../../tests/fixtures/graph_operations.json");
  const has = JSON.parse(fs.readFileSync(file, "utf8")) as { op: string; parameters: { name: string; kind: Kind }[] }[];
  assert.deepEqual(
    SENT,
    Object.fromEntries(has.map((o) => [o.op, Object.fromEntries(o.parameters.map((p) => [p.name, p.kind]))])),
  );
});
