// What more than one of the unit tests uses
import assert from "node:assert/strict";
import type { EditResult } from "../src/graph_edits";
import { parseGraph } from "../src/graph_model";

export const HEAD = "version: 1\nros_distro: humble\nboxes:\n  main:\n    blocks:\n";

export function parse(text: string) {
  const r = parseGraph(text);
  assert.ok(r.graph, "should parse");
  return r.graph!;
}

export function ok(r: EditResult): string {
  assert.ok("text" in r, "error" in r ? r.error : "");
  return r.text;
}

export const MANIFEST = JSON.stringify({
  fw_manifest: 1,
  packages: [
    {
      package: "p",
      blocks: [
        {
          name: "Plan",
          kind: "algorithm",
          source: { file: "src/plan.cpp", line: 42 },
          inputs: [{ name: "g", type: "a/G", trigger: "latest" }],
          outputs: [
            { name: "o", type: "a/O", stream: 8 },
            { name: "t", type: "T", generic: true },
          ],
          calls: [{ name: "c", request: "a/Q", response: "a/R" }],
          serves: [{ name: "s", request: "a/Q", response: "a/R" }],
          resources: [
            { name: "m", type: "a/M" },
            { name: "f", type: "fw/File" },
          ],
        },
        { name: "cam", kind: "driver", inputs: [], outputs: [], calls: [], serves: [], resources: [] },
        { name: "bus", kind: "device", inputs: [], outputs: [], calls: [], serves: [], resources: [] },
        { name: "in", kind: "ros_input", inputs: [], outputs: [], calls: [], serves: [], resources: [] },
        { name: "cfg", kind: "fs_plugin", inputs: [], outputs: [], calls: [], serves: [], resources: [] },
      ],
    },
  ],
  builtin: [{ name: "fw/Not", kind: "algorithm", inputs: [], outputs: [], calls: [], serves: [], resources: [] }],
});
