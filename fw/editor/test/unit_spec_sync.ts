// The sync groups of a block in the block editor: an input put in another group, what the handlers then are, and the
// rows they have over fw's last answer. No VS Code and no fw: the answers are as fw gives them, only shorter.
import assert from "node:assert/strict";
import test from "node:test";
import { manifestBlockToSpec } from "../shared/spec_edit_model";
import type { HandlerRow, HandlerTable } from "../shared/spec_handlers";
import {
  addHandler,
  changeHandler,
  fitHandlers,
  handlerRows,
  handlersToAdd,
  handlerTable,
  removeHandler,
  renameInHandlers,
  toSyncGroup,
  withFileHandlers,
} from "../shared/spec_handlers";
import type { SpecHandlerItem } from "../shared/spec_protocol";
import { groupsWithoutTimeout, syncGroups } from "../shared/spec_sync";

type Spec = Record<string, unknown>;

const IMAGE = { id: "pkg/Image" };
const input = (name: string, role: string) => ({ name, type: IMAGE, role });
// Two cameras: the images of each belong together
const CAMERAS: Spec = {
  fw_spec: "1.4",
  kind: "algorithm",
  name: "Cameras",
  inputs: [input("left", "sync"), input("right", "sync"), input("color", "sync"), input("depth", "sync")],
  outputs: [{ name: "o", type: IMAGE }],
  resources: [{ name: "map", type: { id: "pkg/Map" } }],
};
const ALL = { uses: [{ port: "map" }], emits: ["o"] };
const ONE_TABLE = tableOf([
  { kind: "sync", method: "Cameras", triggers: ["left", "right", "color", "depth"], ...ALL, always: true },
]);
const handlersOf = (spec: Spec) => spec.handlers as SpecHandlerItem[];
const keys = (spec: Spec, table: HandlerTable | null) => handlerRows(spec, table).map((r) => r.key);

function tableOf(handlers: (SpecHandlerItem & { always: boolean })[], form: "function" | "class" = "function") {
  const cells = (h: SpecHandlerItem) => ({
    ...Object.fromEntries((h.triggers ?? []).map((name) => [name, ["trigger"]])),
    map: ["uses"],
    o: ["emits"],
  });
  const table = handlerTable(
    {
      ...{ actuator: false, writes: [], files: {}, build: [], can_add: ["eos", "sync_timeout"] },
      form: { value: form, forced_by: null },
      handlers,
      matrix: Object.fromEntries(handlers.map((h) => [h.method ?? "", cells(h)])),
      signatures: Object.fromEntries(handlers.map((h) => [h.method ?? "", `void ${h.method}(…)`])),
    },
    null,
    [],
  );
  assert.ok(table);
  return table;
}
function row(spec: Spec, table: HandlerTable | null, key: string): HandlerRow {
  const r = handlerRows(spec, table).find((x) => x.key === key);
  assert.ok(r, `a row ${key}`);
  return r;
}
// left with right, color with depth: as the user makes it, one input after the other
function twoGroups(): Spec {
  return toSyncGroup(toSyncGroup(CAMERAS, ONE_TABLE, "color", null), ONE_TABLE, "depth", 1);
}

test("the sync inputs are one group until one is put in a new one; then each group has its handler in the spec", () => {
  assert.deepEqual(syncGroups(CAMERAS), [["left", "right", "color", "depth"]]);
  const apart = toSyncGroup(CAMERAS, ONE_TABLE, "color", null);
  assert.deepEqual(syncGroups(apart), [["left", "right", "depth"], ["color"]], "color waits for another");
  const two = twoGroups();
  assert.deepEqual(handlersOf(two), [
    { kind: "sync", triggers: ["left", "right"], ...ALL },
    { kind: "sync", triggers: ["color", "depth"], ...ALL },
  ]);
  // Before fw has answered once, the handler takes what fw's own would
  assert.deepEqual(toSyncGroup(toSyncGroup(CAMERAS, null, "color", null), null, "depth", 1), two);
  // And back: the group that has none left goes
  const back = toSyncGroup(toSyncGroup(two, ONE_TABLE, "depth", 0), ONE_TABLE, "color", 0);
  assert.deepEqual(syncGroups(back), syncGroups(CAMERAS), "the block's order again");
});

test("a group keeps the order of the block's inputs, and what its handler has", () => {
  const named = changeHandler(twoGroups(), ONE_TABLE, row(twoGroups(), ONE_TABLE, "sync:color,depth"), (h) => ({
    ...h,
    method: "on_rgbd",
    sync_slop: 2e7,
  }));
  const more = toSyncGroup(named, ONE_TABLE, "right", 1);
  assert.deepEqual(handlersOf(more), [
    { kind: "sync", triggers: ["left"], ...ALL },
    { kind: "sync", method: "on_rgbd", triggers: ["right", "color", "depth"], ...ALL, sync_slop: 2e7 },
  ]);
  assert.deepEqual(
    syncGroups(renameInHandlers(more, "right", "right_image")),
    [["left"], ["right_image", "color", "depth"]],
    "a new name goes along",
  );
});

test("the inputs change: a new one joins the group that has only one, else the last; a group ends with its inputs", () => {
  const two = twoGroups();
  const inputs = two.inputs as Spec[];
  const fifth = fitHandlers({ ...two, inputs: [...inputs, input("ir", "sync")] });
  assert.deepEqual(syncGroups(fifth), [
    ["left", "right"],
    ["color", "depth", "ir"],
  ]);
  const alone = fitHandlers({ ...two, inputs: inputs.filter((p) => p.name !== "right") });
  assert.deepEqual(syncGroups(alone), [["left"], ["color", "depth"]], "fw says that it waits for another");
  const again = fitHandlers({ ...alone, inputs: [...(alone.inputs as Spec[]), input("right_2", "sync")] });
  assert.deepEqual(syncGroups(again), [
    ["left", "right_2"],
    ["color", "depth"],
  ]);
  const read = inputs.map((p) => (p.name === "color" || p.name === "depth" ? { ...p, role: "latest" } : p));
  const waits = addHandler(two, ONE_TABLE, "sync_timeout:color,depth");
  assert.deepEqual(handlersOf(fitHandlers({ ...waits, inputs: read })), [
    { kind: "sync", triggers: ["left", "right"], ...ALL },
  ]);
});

test("each group may have a sync_timeout, which goes with its group's inputs", () => {
  const kinds = ["eos", "sync_timeout"];
  const timeout = { kind: "sync_timeout", timeout: 1e8 };
  assert.deepEqual(handlersToAdd(CAMERAS, kinds), [
    { key: "eos", kind: "eos" },
    { key: "sync_timeout:left,right,color,depth", kind: "sync_timeout" },
  ]);
  assert.deepEqual(handlersToAdd(CAMERAS, ["eos"]), [{ key: "eos", kind: "eos" }], "fw has none to add");
  const two = twoGroups();
  assert.deepEqual(handlersToAdd(two, ["sync_timeout"]), [
    { key: "sync_timeout:left,right", kind: "sync_timeout", group: ["left", "right"] },
    { key: "sync_timeout:color,depth", kind: "sync_timeout", group: ["color", "depth"] },
  ]);
  const waits = addHandler(two, ONE_TABLE, "sync_timeout:color,depth");
  assert.deepEqual(handlersOf(waits).at(-1), { ...timeout, triggers: ["color", "depth"] });
  assert.deepEqual(groupsWithoutTimeout(waits), [["left", "right"]]);
  const moved = toSyncGroup(waits, ONE_TABLE, "right", 1);
  assert.deepEqual(handlersOf(moved).at(-1), { ...timeout, triggers: ["right", "color", "depth"] });
  // Of one group, whose handler is fw's own
  const one = addHandler(CAMERAS, ONE_TABLE, "sync_timeout:left,right,color,depth");
  assert.deepEqual(handlersOf(one), [{ ...timeout, triggers: ["left", "right", "color", "depth"] }]);
  const inputs = (one.inputs as Spec[]).filter((p) => p.name !== "right");
  assert.deepEqual(handlersOf(fitHandlers({ ...one, inputs }))[0]!.triggers, ["left", "color", "depth"]);
});

test("the rows follow the groups before fw has answered for them", () => {
  const two = twoGroups();
  assert.deepEqual(keys(CAMERAS, ONE_TABLE), ["sync:left,right,color,depth"]);
  assert.deepEqual(keys(two, ONE_TABLE), ["sync:left,right", "sync:color,depth"]);
  const first = row(two, ONE_TABLE, "sync:left,right");
  assert.deepEqual([first.own, first.cells.o, first.cells.left], [0, ["emits"], []], "what fw said, but for the pairs");
  // fw has answered for the two; then right goes to the other group
  const answered = tableOf(
    handlersOf(two).map((h) => ({ ...h, method: `on_${h.triggers!.join("_")}`, always: true })),
    "class",
  );
  assert.deepEqual(keys(two, answered), ["sync:left,right", "sync:color,depth"]);
  const moved = toSyncGroup(two, answered, "right", 1);
  assert.deepEqual(
    handlerRows(moved, answered).map((r) => [r.key, r.method, r.own]),
    [
      ["sync:left", "on_left_right", 0],
      ["sync:right,color,depth", "on_color_depth", 1],
    ],
  );
  // A group taken out of the spec is not there as fw's: the spec has the others
  const gone = removeHandler(two, answered, row(two, answered, "sync:color,depth"));
  assert.deepEqual(keys(gone, answered), ["sync:left,right"]);
});

test("a file's two groups: one goes with its inputs, which join the other when they are sync inputs again", () => {
  const rgbd = { kind: "sync", method: "on_rgbd", triggers: ["color", "depth"], sync_exact: true, emits: ["o"] };
  const waits = { kind: "sync_timeout", method: "late", triggers: ["color", "depth"], timeout: 5e7 };
  const file: Spec = { ...CAMERAS, handlers: [{ kind: "sync", triggers: ["left", "right"], ...ALL }, rgbd, waits] };
  const pair = (file.inputs as Spec[]).slice(0, 2);
  const less = withFileHandlers(fitHandlers({ ...file, inputs: pair }), file);
  assert.deepEqual(handlersOf(less), [handlersOf(file)[0]]);
  const both = (file.inputs as Spec[]).map((p, i) => (i < 2 ? p : { ...p, role: "latest" }));
  const read = withFileHandlers(fitHandlers({ ...file, inputs: both }), file);
  assert.deepEqual(syncGroups(read), [["left", "right"]]);
  const again = withFileHandlers(fitHandlers({ ...read, inputs: file.inputs }), file);
  assert.deepEqual(syncGroups(again), [["left", "right", "color", "depth"]], "the group there is takes them");
});

test("a block of a manifest has its groups, and how each pairs", () => {
  const ports = { uses: [], calls: [], resources: [] };
  const spec = manifestBlockToSpec({
    name: "Cameras",
    kind: "algorithm",
    inputs: ["left", "right", "color", "depth"].map((name) => ({ name, type: "pkg/Image", trigger: "sync" as const })),
    outputs: [{ name: "o", type: "pkg/Image" }],
    resources: [],
    calls: [],
    serves: [],
    handlers: [
      { name: "on_pair", kind: "data", triggers: ["left", "right"], emits: ["o"], ...ports, sync_exact: true },
      { name: "on_rgbd", kind: "data", triggers: ["color", "depth"], emits: ["o"], ...ports, sync_slop_ns: 2e7 },
      { name: "late", kind: "data", triggers: ["color", "depth"], emits: [], ...ports, sync_timeout_ns: 5e7 },
    ],
  });
  assert.deepEqual(syncGroups(spec), [
    ["left", "right"],
    ["color", "depth"],
  ]);
  assert.deepEqual(groupsWithoutTimeout(spec), [["left", "right"]]);
  assert.deepEqual(spec.handlers, [
    { kind: "sync", method: "on_pair", triggers: ["left", "right"], sync_exact: true, emits: ["o"] },
    { kind: "sync", method: "on_rgbd", triggers: ["color", "depth"], sync_slop: 2e7, emits: ["o"] },
    { kind: "sync_timeout", method: "late", triggers: ["color", "depth"], timeout: 5e7 },
  ]);
});
