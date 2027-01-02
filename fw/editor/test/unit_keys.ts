// What the text of a graph or a tree file can say, the canvas can write: for every key a file may have, at every place
// it may be in (tests/fixtures/<graph|tree>_keys.yaml, which fw's own tests hold to the files' readers), one of the
// operations that write it is one that the canvas sends, with that key where the operation takes one.
import assert from "node:assert/strict";
import * as fs from "node:fs";
import * as path from "node:path";
import test from "node:test";
import { parse } from "yaml";
import type { FromWebview } from "../shared/protocol";
import { optionsOf } from "../shared/resource_options";
import { BOX_SETTINGS, restartSettings } from "../shared/settings";
import type { FromTreeWebview } from "../shared/tree_protocol";
import type { GraphOperation } from "../src/graph_operations";
import type { TreeOperation } from "../src/tree_operations";

// What a person does on the canvas that sends an operation: a message of its page, or a command of its menus
type Graph = FromWebview["type"] | `fw.${string}`;
type Tree = FromTreeWebview["type"] | `fw.${string}`;

const GRAPH: Record<GraphOperation["op"], Graph[]> = {
  add_block: ["add", "newBlock"],
  add_resource: ["add"],
  replace_block: ["fw.replaceBlock"],
  rename: ["rename"],
  remove: ["remove"],
  connect: ["connect", "fw.connectUri", "configPin"],
  set_edge_qos: ["setEdgeQos"],
  set_edge_link: ["setEdgeLink"],
  set_edge_queue: ["setEdgeQueue"],
  set_queue: ["setQueue"],
  set_on_error: ["setOnError"],
  set_block: ["setBlock"],
  set_input: ["setInput"],
  set_targets: ["setTargets"],
  set_files: ["bindRos", "fw.bindRecording"],
  set_ros: ["bindRos", "fw.bindRos"],
  set_topic_options: ["setTopicOptions"],
  set_service_option: ["setServiceOption"],
  set_resource: ["setResourceOption"],
  set_tap: ["setFileTap"],
  set_tap_option: ["setTapOption"],
  add_box: ["newBox"],
  rename_box: ["renameBox"],
  set_box: ["setBox"],
  set_on_crash: ["setOnCrash"],
  set_priority: ["setPriority"],
  move_to_box: ["moveToBox"],
  add_group: ["newGroup"],
  rename_group: ["renameGroup"],
  set_group_blocks: ["groupMembers"],
  set_group: ["setGroup"],
  set_sim_time: ["setSimTime"],
  set_graph: ["setGraph"],
  set_description: ["setDescription"],
  set_sim: ["setSimMode", "setStepTimeout"],
  add_robot: ["addRobot"],
  replace_robot: ["addRobot"],
  rename_robot: ["renameRobot"],
  set_instance: ["setInstance"],
  bind_sim: ["bind", "newSimOutput"],
  add_sim_block: ["newSimBlock"],
  map_hardware: ["mapHardware"],
  add_port: ["fw.exposePort"],
  rename_port: ["renamePort"],
  add_probe: ["probeAdd", "fw.probeFromSelection"],
  drop_probe: ["probeDrop"],
  rename_probe: ["probeRename"],
};

const TREE: Record<TreeOperation["op"], Tree[]> = {
  add_node: ["add"],
  remove_nodes: ["remove"],
  move_node: ["move"],
  set_node: ["set"],
  connect: ["connect", "disconnect", "connectThrough"],
  add_key: ["addPort", "newKey"],
  set_key: ["keyType", "setInit", "setPort"],
  set_mode: ["setPort"],
  set_queue: ["setPort"],
  move_key: ["changeRole"],
  rename_key: ["renameKey"],
  remove_key: ["removeKey"],
  remove_resource: ["removeResource"],
  set_tick: ["setTree"],
  set_sync: ["setTree"],
};

// Of the operations that take the key they write, the keys that the canvas offers. The type of a message lists them,
// and what is not one of them does not compile
const keys = <K extends string>(all: Record<K, true>) => Object.keys(all);
type KeyOf<M extends FromWebview["type"]> =
  Extract<FromWebview, { type: M }> extends { key: infer K extends string } ? K : never;
const restart = restartSettings(1).map((s) => s.key);
const OFFERED: Partial<Record<GraphOperation["op"], string[]>> = {
  set_box: [...BOX_SETTINGS.map((s) => s.key), ...restart],
  set_block: keys<KeyOf<"setBlock">>({
    ...{ threads: true, period: true, actuate: true, op: true },
    ...{ max_restarts: true, restart_window: true },
  }),
  set_input: keys<KeyOf<"setInput">>({ max_wait: true, input_timeout: true, watchdog: true, init: true }),
  set_group: keys<KeyOf<"setGroup">>({ period: true, jitter_warn: true, rt_priority: true, cpu: true }),
  set_graph: keys<KeyOf<"setGraph">>({ mode: true, cores: true, ros_distro: true }),
  set_tap_option: keys<KeyOf<"setTapOption">>({ period: true, checkpoint: true }),
  set_service_option: keys<KeyOf<"setServiceOption">>({ timeout: true, max_inflight: true }),
  set_resource: ["type", "plugin", ...optionsOf(true, {}), ...optionsOf(false, { policy: "versioned" })],
  set_sim: ["mode", "step_timeout"],
  set_ros: ["name", "timeout"],
};

const EDITOR = path.join(__dirname, "..", ".."); // dist/test -> editor
const source = (file: string) => fs.readFileSync(path.join(EDITOR, "src", file), "utf8");
type Place = { keys: Record<string, string | Written[] | { ops: Written[] }> };
type Written = { op: string; key?: string };

for (const [what, sent, from] of [
  ["graph", GRAPH, ["graph_editor.ts"]],
  ["tree", TREE, ["tree_editor.ts", "bt_xml.ts"]],
] as const) {
  test(`every key of a ${what} file is written from the canvas, or has the reason why not`, () => {
    const file = path.resolve(EDITOR, `../tests/fixtures/${what}_keys.yaml`);
    const places = parse(fs.readFileSync(file, "utf8")) as Record<string, Place>;
    assert.ok(Object.keys(places).length > 5, "the table is read");
    for (const [place, { keys }] of Object.entries(places))
      for (const [key, how] of Object.entries(keys)) {
        if (typeof how === "string") continue; // why none writes it
        const ops = Array.isArray(how) ? how : how.ops;
        const last = ops.at(-1)!; // those before it make what it is written in
        const at = `${place}.${key}`;
        assert.ok(last.op in sent, `${at}: the canvas sends no ${last.op}`);
        const offered = OFFERED[last.op as GraphOperation["op"]];
        if (last.key !== undefined && what === "graph")
          assert.ok(offered?.includes(last.key), `${at}: the canvas does not offer ${last.op}'s ${last.key}`);
      }
  });

  test(`the ${what} editor has each of its operations`, () => {
    const code = from.map((f) => (fs.existsSync(path.join(EDITOR, "src", f)) ? source(f) : "")).join("\n");
    for (const op of Object.keys(sent)) assert.ok(code.includes(`op: "${op}"`), `no message sends ${op}`);
  });
}
