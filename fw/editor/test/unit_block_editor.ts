// The block editor's model: its Handlers table over fw's answers, what the schema says can be chosen, and the fields of
// a struct. No VS Code and no fw: the answers and the schema here are as fw gives them, only shorter.
import assert from "node:assert/strict";
import test from "node:test";
import { defaultQueue, queueInWords } from "../shared/queues";
import { stampOriginalNames } from "../shared/spec_edit_model";
import {
  changeGroup,
  fieldIsNumber,
  fieldsForKind,
  fieldShapes,
  fieldTypeGroups,
  fitField,
  formatFieldType,
  formatFieldValue,
  groupsInUse,
  groupsOf,
  hardwareFieldFromRobotEntry,
  parseFieldType,
  parseFieldValue,
  renameGroup,
} from "../shared/spec_fields";
import type { HandlerRow, HandlerTable } from "../shared/spec_handlers";
import {
  addHandler,
  asFunction,
  backToOperator,
  bringsHandler,
  changeHandler,
  fitHandlers,
  handlerPath,
  handlerRows,
  handlerTable,
  operatorHint,
  optionalToUses,
  periodOf,
  removeHandler,
  renameInHandlers,
  renameInTable,
  toggleCell,
  unusedPorts,
  withFileHandlers,
  withPeriod,
} from "../shared/spec_handlers";
import { forgetKinds, leftByKind, switchSpecKind } from "../shared/spec_kind_change";
import {
  cleanupSpecForSend,
  defaultSpecForKind,
  leavesAs,
  nearestPath,
  newPort,
  portNames,
  selectionFromPointer,
  withErrorFunction,
  withLeaves,
  withName,
  withoutExample,
} from "../shared/spec_model";
import type {
  SchemaProperty,
  SpecDerived,
  SpecHandlerItem,
  SpecKind,
  SpecSchema,
  SpecServiceRow,
  SpecTypeRow,
} from "../shared/spec_protocol";
import type { SpecContext } from "../shared/spec_schema";
import {
  canInclude,
  fitItem,
  handlerKinds,
  itemFields,
  kindNote,
  kindsToMake,
  ownFirst,
  servicesTaken,
  typesTaken,
  valueNote,
} from "../shared/spec_schema";

type Spec = Record<string, unknown>;
type FwRow = SpecHandlerItem & { always: boolean };

const F64 = { id: "fw/float64" };
const TRIGGER = { id: "std_srvs/srv/Trigger" };

// fw's answer for a block: its handlers in order, what may be chosen in each cell, and the kinds that can be added
function answer(
  form: "class" | "function",
  handlers: FwRow[],
  matrix: SpecDerived["matrix"],
  can_add: string[] = [],
): SpecDerived {
  const signatures = Object.fromEntries(handlers.map((h) => [h.method ?? "", `void ${h.method}()`]));
  const written = { writes: [], files: {}, build: [] };
  return { actuator: false, form: { value: form, forced_by: null }, handlers, matrix, can_add, signatures, ...written };
}
function table(derived: SpecDerived): HandlerTable {
  const t = handlerTable(derived, null, []);
  assert.ok(t);
  return t;
}
function row(spec: Spec, t: HandlerTable | null, key: string): HandlerRow {
  const r = handlerRows(spec, t).find((x) => x.key === key);
  assert.ok(r, `a row ${key}`);
  return r;
}
const keys = (spec: Spec, t: HandlerTable | null) => handlerRows(spec, t).map((r) => r.key);
const handlersOf = (spec: Spec) => spec.handlers as SpecHandlerItem[] | undefined;

// Two trigger inputs, one read, one call: fw gives each trigger input and the call its handler
const FUSE: Spec = {
  fw_spec: "1.4",
  kind: "algorithm",
  name: "Fuse",
  inputs: [
    { name: "imu", type: F64, role: "trigger" },
    { name: "scan", type: F64, role: "trigger" },
    { name: "pose", type: F64, role: "latest" },
  ],
  outputs: [{ name: "odom", type: F64 }],
  calls: [{ name: "reset", srv: TRIGGER }],
};
const NOT_BY_PORTS = ["eos", "configure", "activate", "deactivate", "cleanup", "safe_stop"];
const DATA_CELLS = { pose: ["uses", "optional"], reset: ["uses"], odom: ["emits"] };
const FUSE_TABLE = table(
  answer(
    "class",
    [
      {
        kind: "data",
        method: "on_imu",
        triggers: ["imu"],
        uses: [{ port: "pose" }, { port: "reset" }],
        emits: ["odom"],
        always: true,
      },
      {
        kind: "data",
        method: "on_scan",
        triggers: ["scan"],
        uses: [{ port: "pose" }, { port: "reset" }],
        emits: ["odom"],
        always: true,
      },
      {
        kind: "reply",
        method: "on_reset_reply",
        call: "reset",
        uses: [{ port: "pose" }],
        emits: ["odom"],
        always: true,
      },
    ],
    {
      on_imu: { ...DATA_CELLS, imu: ["trigger"], scan: [] },
      on_scan: { ...DATA_CELLS, imu: [], scan: ["trigger"] },
      on_reset_reply: { ...DATA_CELLS, imu: [], scan: [], reset: ["trigger", "uses"] },
    },
    NOT_BY_PORTS,
  ),
);
// One trigger input: a function, whose inputs say what it may run without
const HALF: Spec = {
  fw_spec: "1.4",
  kind: "algorithm",
  name: "Half",
  inputs: [
    { name: "a", type: F64, role: "trigger" },
    { name: "b", type: F64, role: "latest" },
  ],
  outputs: [{ name: "o", type: F64 }],
};
const HALF_TABLE = table(
  answer(
    "function",
    [{ kind: "data", method: "Half", triggers: ["a"], uses: [{ port: "b" }], emits: ["o"], always: true }],
    { Half: { a: ["trigger"], b: ["optional"], o: [] } },
    NOT_BY_PORTS,
  ),
);
const DEVICE: Spec = { fw_spec: "1.4", kind: "device", name: "Imu", outputs: [{ name: "o", type: F64 }] };
const DEVICE_TABLE = table(
  answer(
    "class",
    [
      { kind: "read", method: "read", always: true },
      { kind: "configure", method: "open", always: false },
      { kind: "cleanup", method: "close", always: false },
    ],
    { read: { o: [] }, open: { o: [] }, close: { o: [] } },
    ["activate", "deactivate"],
  ),
);

// ---- The Handlers table ----

test("the table's rows are fw's; a tick makes only its own row the spec's, so a new port still brings its handler", () => {
  assert.deepEqual(
    handlerRows(FUSE, FUSE_TABLE).map((r) => [r.key, r.method, r.always, r.own, r.signature]),
    [
      ["data:imu", "on_imu", true, -1, "void on_imu()"],
      ["data:scan", "on_scan", true, -1, "void on_scan()"],
      ["reply:reset", "on_reset_reply", true, -1, "void on_reset_reply()"],
    ],
  );
  const imu = row(FUSE, FUSE_TABLE, "data:imu");
  const ticked = toggleCell(FUSE, FUSE_TABLE, imu, "reset", "uses");
  // Not named: fw names it after its port, also after the port has another name
  assert.deepEqual(ticked.handlers, [{ kind: "data", triggers: ["imu"], uses: [{ port: "pose" }], emits: ["odom"] }]);
  assert.deepEqual(keys(ticked, FUSE_TABLE), ["data:imu", "data:scan", "reply:reset"], "fw's order stays");
  assert.deepEqual(row(ticked, FUSE_TABLE, "data:imu").handler.uses, [{ port: "pose" }]);
  assert.deepEqual(row(ticked, FUSE_TABLE, "data:scan").handler.uses, [{ port: "pose" }, { port: "reset" }]);
  // The next answer has the handler of one more input: it is a row like the others
  const third = { ...ticked, inputs: [...(ticked.inputs as Spec[]), { name: "gps", type: F64, role: "trigger" }] };
  const answered: HandlerTable = {
    ...FUSE_TABLE,
    rows: [
      ...FUSE_TABLE.rows,
      { ...FUSE_TABLE.rows[1]!, key: "data:gps", method: "on_gps", handler: { kind: "data", triggers: ["gps"] } },
    ],
  };
  assert.deepEqual(keys(third, answered), ["data:imu", "data:scan", "reply:reset", "data:gps"]);
});

test("each tick of a cell: uses, optional and emits", () => {
  const at = (spec: Spec) => row(spec, FUSE_TABLE, "data:imu");
  const tick = (spec: Spec, port: string, mark: "uses" | "optional" | "emits") =>
    toggleCell(spec, FUSE_TABLE, at(spec), port, mark);
  const optional = tick(FUSE, "pose", "optional");
  assert.deepEqual(at(optional).handler.uses, [{ port: "pose", optional: true }, { port: "reset" }]);
  assert.deepEqual(at(tick(optional, "pose", "optional")).handler.uses, [{ port: "pose" }, { port: "reset" }]);
  const unused = tick(optional, "pose", "uses");
  assert.deepEqual(at(unused).handler.uses, [{ port: "reset" }]);
  assert.deepEqual(at(tick(unused, "pose", "optional")).handler.uses, [
    { port: "reset" },
    { port: "pose", optional: true },
  ]);
  const silent = tick(FUSE, "odom", "emits");
  assert.equal(at(silent).handler.emits, undefined);
  assert.deepEqual(at(tick(silent, "odom", "emits")).handler.emits, ["odom"]);
});

test("a row goes with what brings it, before fw has answered; the others are there to be removed", () => {
  const noCall = { ...FUSE, calls: [] };
  assert.deepEqual(keys(noCall, FUSE_TABLE), ["data:imu", "data:scan"]);
  const read = { ...FUSE, inputs: (FUSE.inputs as Spec[]).map((p) => ({ ...p, role: "latest" })) };
  assert.deepEqual(keys(read, FUSE_TABLE), ["reply:reset"]);

  // A device's open and close are fw's until one goes: the list it leaves is the spec's, also when it is empty, and
  // fw adds none to a list that is given
  const row1 = row(DEVICE, DEVICE_TABLE, "configure");
  assert.deepEqual([row1.method, row1.always], ["open", false]);
  const noOpen = removeHandler(DEVICE, DEVICE_TABLE, row1);
  assert.deepEqual(noOpen.handlers, [{ kind: "cleanup" }]);
  assert.deepEqual(keys(noOpen, DEVICE_TABLE), ["read", "cleanup"]);
  const none = removeHandler(noOpen, DEVICE_TABLE, row(noOpen, DEVICE_TABLE, "cleanup"));
  assert.deepEqual(none.handlers, []);
  assert.deepEqual(keys(none, DEVICE_TABLE), ["read"], "they do not come back");
  assert.deepEqual(cleanupSpecForSend(none, SCHEMA).handlers, [], "and fw is told so");
});

test("what brings a handler is known before fw answers for it, also when the check finds an error first", () => {
  const block = (more: Spec): Spec => ({ kind: "algorithm", name: "B", form: "class", ...more });
  const input = (role?: string, name = "in"): Spec => ({ inputs: [{ name, type: F64, ...(role ? { role } : {}) }] });
  assert.equal(bringsHandler(block({})), false, "a class with nothing");
  assert.equal(bringsHandler(block(input("latest"))), false, "a latest input starts nothing");
  assert.equal(bringsHandler(block({ outputs: [{ name: "o", type: F64 }] })), false, "nor does an output");
  // fw stops at the lone sync input, and gives no rows: not for the trigger input beside it either
  const lone = block({ inputs: [...(input("sync").inputs as Spec[]), ...(input("trigger", "in1").inputs as Spec[])] });
  assert.deepEqual(handlerRows(lone, null), []);
  for (const spec of [
    lone,
    block(input("sync")),
    block(input()), // trigger is the role of an input that gives none
    block(input("trigger", "")), // its name is being typed
    block({ period: { period: 20_000_000 } }),
    block({ calls: [{ name: "c", type: "x/srv/Y" }] }),
    block({ serves: [{ name: "s", type: "x/srv/Y" }] }),
    { kind: "device", name: "D", outputs: [{ name: "o", type: F64 }] },
    { kind: "fs_plugin", name: "F", inputs: [{ name: "w", type: F64 }] },
    { kind: "bt_condition", name: "C" },
  ]) {
    assert.equal(bringsHandler(spec), true, JSON.stringify(spec));
  }
});

test("a handler is added next to fw's own ones, which then stay as they are", () => {
  const more = addHandler(DEVICE, DEVICE_TABLE, "activate");
  assert.deepEqual(more.handlers, [{ kind: "configure" }, { kind: "cleanup" }, { kind: "activate" }]);
  assert.deepEqual(keys(more, DEVICE_TABLE), ["read", "configure", "cleanup", "activate"]);
  const last = addHandler(FUSE, FUSE_TABLE, "eos");
  assert.deepEqual(last.handlers, [{ kind: "eos" }]);
  assert.equal(handlerPath(row(last, FUSE_TABLE, "eos")), "/handlers/0");
  assert.equal(handlerPath(row(last, FUSE_TABLE, "data:imu")), null);
  // An emergency handler takes a trigger input over from its data handler
  const stop = addHandler(FUSE, FUSE_TABLE, "emergency");
  assert.deepEqual(stop.handlers, [{ kind: "emergency", triggers: ["scan"] }]);
  assert.deepEqual(keys(stop, FUSE_TABLE), ["data:imu", "reply:reset", "emergency"]);
  const paired = { ...FUSE, inputs: (FUSE.inputs as Spec[]).map((p) => ({ ...p, role: "sync" })) };
  assert.deepEqual(handlersOf(addHandler(paired, null, "sync_timeout")), [
    { kind: "sync_timeout", triggers: ["imu", "scan", "pose"], timeout: 1e8 },
  ]);
});

test("a function: its inputs say what it may run without, and it has a handler of its own once that is changed", () => {
  const one = row(HALF, HALF_TABLE, "data:a");
  assert.deepEqual([one.single, one.method], [true, "Half"]);
  const optional = toggleCell(HALF, HALF_TABLE, one, "b", "optional");
  assert.equal(optional.handlers, undefined);
  assert.equal((optional.inputs as Spec[])[1]!.optional, true);
  assert.deepEqual(row(optional, HALF_TABLE, "data:a").handler.uses, [{ port: "b", optional: true }], "at once");
  assert.deepEqual(toggleCell(optional, HALF_TABLE, one, "b", "optional").inputs, HALF.inputs);

  const own = changeHandler(optional, HALF_TABLE, row(optional, HALF_TABLE, "data:a"), (h) => ({
    ...h,
    method: "take",
  }));
  assert.deepEqual(own.handlers, [
    { kind: "data", triggers: ["a"], uses: [{ port: "b", optional: true }], emits: ["o"], method: "take" },
  ]);
  assert.deepEqual(own.inputs, HALF.inputs, "optional is in its uses now");
  assert.deepEqual(asFunction({ ...own, form: "class" }, HALF_TABLE), optional, "and back");
});

test("a function that gets a second starter: each handler says what it may run without", () => {
  const optional = toggleCell(HALF, HALF_TABLE, row(HALF, HALF_TABLE, "data:a"), "b", "optional");
  assert.equal(optionalToUses(optional, HALF_TABLE), null, "a function's inputs say it");
  const two = { ...optional, inputs: [...(optional.inputs as Spec[]), { name: "c", type: F64, role: "trigger" }] };
  const of = (port: string): FwRow => ({
    kind: "data",
    method: `on_${port}`,
    triggers: [port],
    uses: [{ port: "b" }],
    emits: ["o"],
    always: true,
  });
  const answered = table(answer("class", [of("a"), of("c")], { on_a: {}, on_c: {} }, NOT_BY_PORTS));
  const moved = optionalToUses(two, answered);
  assert.ok(moved);
  assert.ok((moved.inputs as Spec[]).every((p) => !("optional" in p)));
  assert.deepEqual(
    handlersOf(moved)?.map((h) => [h.triggers, h.uses]),
    [
      [["a"], [{ port: "b", optional: true }]],
      [["c"], [{ port: "b", optional: true }]],
    ],
  );
  assert.equal(moved.form, "class", "by choice: it can be one function again when an input goes");
  assert.equal(optionalToUses(moved, answered), null);
  assert.equal(optionalToUses(FUSE, FUSE_TABLE), null, "nothing is optional");
});

test("handlers follow a port's new name, and only that port's", () => {
  const own: Spec = {
    ...FUSE,
    handlers: [
      { kind: "data", triggers: ["imu"], uses: [{ port: "pose", optional: true }, { port: "reset" }], emits: ["odom"] },
      { kind: "data", triggers: ["scan"], uses: [{ port: "pose" }] },
      { kind: "reply", call: "reset", emits: ["odom"] },
    ],
  };
  assert.deepEqual(renameInHandlers(own, "pose", "at").handlers, [
    { kind: "data", triggers: ["imu"], uses: [{ port: "at", optional: true }, { port: "reset" }], emits: ["odom"] },
    { kind: "data", triggers: ["scan"], uses: [{ port: "at" }] },
    { kind: "reply", call: "reset", emits: ["odom"] },
  ]);
  const called = renameInHandlers(own, "reset", "again").handlers as SpecHandlerItem[];
  assert.deepEqual(called[0]!.uses?.[1], { port: "again" });
  assert.equal(called[2]!.call, "again");
  assert.deepEqual(renameInHandlers(FUSE, "pose", "at"), FUSE, "no handlers of its own: fw names them");
  // fw's last rows too, so the table does not lose one until the next answer
  const renamed = renameInTable(FUSE_TABLE, "imu", "imu_raw");
  assert.deepEqual(
    renamed.rows.map((r) => r.key),
    ["data:imu_raw", "data:scan", "reply:reset"],
  );
  assert.deepEqual(renamed.rows[0]!.cells.imu_raw, ["trigger"]);
  // One port's name after another never takes it over: an input's own copy of the table's row is found by its port
  const inputs = [{ name: "imu_raw", type: F64, role: "trigger" }, ...(FUSE.inputs as Spec[]).slice(1)];
  assert.deepEqual(keys({ ...FUSE, inputs }, renamed), ["data:imu_raw", "data:scan", "reply:reset"]);
});

test("the spec's handlers fit its ports: none is left of a port that is gone, or that starts nothing any more", () => {
  const own: Spec = {
    ...FUSE,
    handlers: [
      { kind: "data", triggers: ["imu"], uses: [{ port: "pose" }, { port: "reset" }], emits: ["odom"] },
      { kind: "data", triggers: ["scan"], uses: [{ port: "pose" }] },
      { kind: "reply", call: "reset" },
      { kind: "emergency", triggers: ["scan"] },
      { kind: "eos", emits: ["odom"] },
    ],
  };
  const inputs = FUSE.inputs as Spec[];
  assert.deepEqual(fitHandlers({ ...own, inputs: [inputs[0]], outputs: [], calls: [] }).handlers, [
    { kind: "data", triggers: ["imu"] },
    { kind: "eos" },
  ]);
  // scan becomes one that is read: what it started goes
  const latest = { ...own, inputs: [inputs[0], { ...inputs[1], role: "latest" }, inputs[2]] };
  assert.deepEqual(
    handlersOf(fitHandlers(latest))?.map((h) => h.kind),
    ["data", "reply", "eos"],
  );
  assert.deepEqual(fitHandlers(FUSE), FUSE);
});

test("a period is the block's, or its period handler's once that is the spec's own: one place shows and sets it", () => {
  const timed: Spec = { ...HALF, period: { period: 50_000_000 } };
  assert.deepEqual(periodOf(timed), { period: 50_000_000 });
  const t = table(
    answer("class", [{ kind: "period", method: "on_period", period: 50_000_000, emits: ["o"], always: true }], {
      on_period: { o: ["emits"] },
    }),
  );
  assert.deepEqual(keys(timed, t), ["period"], "it is a row like any other");
  const own = toggleCell(timed, t, row(timed, t, "period"), "o", "emits");
  assert.deepEqual([own.period, own.handlers], [undefined, [{ kind: "period", period: 50_000_000 }]]);
  assert.deepEqual(periodOf(own), { period: 50_000_000 });
  assert.deepEqual(withPeriod(own, { period: 20, catchup: true }).handlers, [
    { kind: "period", period: 20, catchup: true },
  ]);
  assert.deepEqual(withPeriod(own, undefined).handlers, [], "no period: no handler of it");
  assert.deepEqual(withPeriod(timed, undefined).period, undefined);
  assert.deepEqual(asFunction(own, t).period, { period: 50_000_000 });
  // A row of a period that has just been taken off is gone before fw's next answer
  assert.deepEqual(keys(withPeriod(timed, undefined), t), []);
});

test("a function that nothing starts yet has a row; a class, and what fw has refused since, have none", () => {
  const empty: Spec = { fw_spec: "1.4", kind: "algorithm", name: "New", inputs: [], outputs: [] };
  const t = table(answer("function", [{ kind: "period", method: "New", always: true }], { New: {} }));
  assert.deepEqual(keys(empty, t), ["period"], "the function itself");
  assert.deepEqual(keys({ ...empty, form: "class" }, t), [], "a class has no handler until something starts it");
  assert.deepEqual(keys({ ...empty, outputs: [{ name: "o", type: F64, device: true }] }, t), [], "nor has an actuator");
  // A class whose period goes: no row is left, and the table says so
  const timed: Spec = { ...empty, form: "class", period: { period: 5 } };
  const answered = table(
    answer("class", [{ kind: "period", method: "operator()", period: 5, always: true }], { "operator()": {} }),
  );
  assert.deepEqual(keys(timed, answered), ["period"]);
  assert.deepEqual(keys(withPeriod(timed, undefined), answered), []);
  // A device that has lost its last output has nothing to read
  assert.deepEqual(keys({ ...DEVICE, outputs: [] }, DEVICE_TABLE), ["configure", "cleanup"]);
});

// ---- operator() ----

// A class of two trigger inputs, each with its handler, as the user changes one of them
const TWO: Spec = {
  fw_spec: "1.4",
  kind: "algorithm",
  name: "Two",
  form: "class",
  inputs: [
    { name: "a", type: F64, role: "trigger" },
    { name: "c", type: F64, role: "trigger" },
    { name: "b", type: F64, role: "latest" },
  ],
  outputs: [{ name: "o", type: F64 }],
};
const TAKES_ALL = { uses: [{ port: "b" }], emits: ["o"] };
const TWO_TABLE = table(
  answer(
    "class",
    (["a", "c"] as const).map((port) => ({
      kind: "data",
      method: `on_${port}`,
      triggers: [port],
      ...TAKES_ALL,
      always: true,
    })),
    { on_a: { b: ["uses", "optional"], o: ["emits"] }, on_c: { b: ["uses", "optional"], o: ["emits"] } },
    NOT_BY_PORTS,
  ),
);
const without = (spec: Spec, port: string): Spec =>
  fitHandlers({ ...spec, inputs: (spec.inputs as Spec[]).filter((p) => p.name !== port) });
const named = (spec: Spec, key: string, method: string | undefined): Spec =>
  changeHandler(spec, TWO_TABLE, row(spec, TWO_TABLE, key), (h) => {
    const { method: _method, ...rest } = h;
    return method ? { ...rest, method } : rest;
  });

test("the last handler left goes back to operator() when it was not named, or has fw's name", () => {
  const optional = toggleCell(TWO, TWO_TABLE, row(TWO, TWO_TABLE, "data:a"), "b", "optional");
  assert.equal(handlersOf(optional)?.length, 1, "a handler of the spec's own");
  assert.equal(backToOperator(TWO, optional), optional, "two things start it");
  const one = backToOperator(optional, without(optional, "c"));
  assert.deepEqual(one.handlers, [], "fw writes operator() for none");
  assert.deepEqual((one.inputs as Spec[])[1], { name: "b", type: F64, role: "latest", optional: true }, "said by b");
  const fws = named(TWO, "data:a", "on_a");
  assert.deepEqual(backToOperator(fws, without(fws, "c")).handlers, []);
  // What else had a handler, or started it: a call, a serve port, the period, a timeout of the sync group
  const sync = (TWO.inputs as Spec[]).map((p) => (p.name === "b" ? p : { ...p, role: "sync" }));
  const starts: [string, Spec, Spec][] = [
    ["a call goes", { ...without(TWO, "c"), calls: [{ name: "x", srv: TRIGGER }] }, without(TWO, "c")],
    ["a serve port goes", { ...without(TWO, "c"), serves: [{ name: "x", srv: TRIGGER }] }, without(TWO, "c")],
    ["the period goes", { ...without(TWO, "c"), period: { period: 5 } }, without(TWO, "c")],
  ];
  for (const [what, before, after] of starts) {
    const handlers = [{ kind: "data", triggers: ["a"], emits: ["o"] }]; // b left out, which no other handler has
    const both = { ...before, handlers };
    assert.equal(backToOperator(TWO, both), both, `before ${what}`);
    assert.deepEqual(backToOperator(both, { ...after, handlers }).handlers, [], what);
  }
  const pair = { kind: "sync", ...TAKES_ALL };
  const waits = { ...TWO, inputs: sync, handlers: [pair, { kind: "sync_timeout", timeout: 5 }] };
  assert.equal(backToOperator(TWO, waits), waits, "a group with a timeout has both handlers");
  assert.deepEqual(backToOperator(waits, { ...waits, handlers: [pair] }).handlers, []);
  // Its period is the block's again
  const timed = { ...without(without(TWO, "a"), "c"), handlers: [{ kind: "period", period: 5, catchup: true }] };
  const both = { ...timed, inputs: TWO.inputs };
  assert.deepEqual(backToOperator(both, timed).period, { period: 5, catchup: true });
});

test("a handler the user named keeps its name, and goes back to operator() once that is taken away", () => {
  const take = named(TWO, "data:a", "take");
  const one = without(take, "c");
  assert.equal(backToOperator(take, one), one);
  assert.match(operatorHint(one, row(one, TWO_TABLE, "data:a")) ?? "", /clear its name and it is operator\(\)/);
  const cleared = named(one, "data:a", undefined);
  assert.deepEqual(backToOperator(one, cleared).handlers, []);
  // Every port is what the hint says it takes: one left to another handler too
  const eos = { kind: "eos", uses: [{ port: "b" }], emits: ["o"] };
  const shared = { ...one, handlers: [{ kind: "data", triggers: ["a"], method: "take", emits: ["o"] }, eos] };
  assert.equal(backToOperator(one, shared), shared);
  assert.deepEqual(backToOperator(shared, named(shared, "data:a", undefined)).handlers, [eos]);
  assert.equal(operatorHint(take, row(take, TWO_TABLE, "data:a")), null, "another input starts it too");
  assert.equal(operatorHint(TWO, row(TWO, TWO_TABLE, "data:a")), null);
});

test("a port left out stays so while another handler has it, or until the user ticks it again", () => {
  // The last data goes out at the end only
  const eos = { kind: "eos", uses: [{ port: "b" }], emits: ["o"] };
  const ends = { ...TWO, handlers: [{ kind: "data", triggers: ["a"], uses: [{ port: "b" }] }, eos] };
  const one = without(ends, "c");
  assert.equal(backToOperator(ends, one), one);
  assert.match(operatorHint(one, row(one, TWO_TABLE, "data:a")) ?? "", /with every port ticked/);
  // Unticked where one thing starts it: not ticked again behind the user's back
  const alone = without(TWO, "c");
  const unticked = toggleCell(alone, TWO_TABLE, row(alone, TWO_TABLE, "data:a"), "b", "uses");
  assert.equal(backToOperator(alone, unticked), unticked);
  const again = toggleCell(unticked, TWO_TABLE, row(unticked, TWO_TABLE, "data:a"), "b", "uses");
  assert.deepEqual(backToOperator(unticked, again).handlers, []);
  // No other handler has it: fw refuses a port that none uses
  const left = toggleCell(TWO, TWO_TABLE, row(TWO, TWO_TABLE, "data:a"), "b", "uses");
  assert.deepEqual(backToOperator(left, without(left, "c")).handlers, []);
  const ended = { ...left, handlers: [...handlersOf(left)!, { kind: "eos" }] };
  assert.deepEqual(backToOperator(ended, without(ended, "c")).handlers, [{ kind: "eos" }], "the others stay");
});

// ---- The handlers of a file ----

// A class of a file, as fw spec show gives it: each handler with its method
const ON_A = { kind: "data", method: "take", triggers: ["a"], uses: [{ port: "b", optional: true }], emits: ["o"] };
const ON_C = { kind: "data", method: "on_c", triggers: ["c"], emits: ["o"] };
const ON_EOS = { kind: "eos", method: "finish" };
const IN_FILE: Spec = stampOriginalNames({ ...TWO, handlers: [ON_A, ON_C, ON_EOS] });
// As the page changes a file's spec
const changed = (spec: Spec, change: Spec, file = IN_FILE): Spec =>
  withFileHandlers(fitHandlers({ ...spec, ...change }), file);
const withRole = (spec: Spec, port: string, role: string): Spec => ({
  inputs: (spec.inputs as Spec[]).map((p) => (p.name === port ? { ...p, role } : p)),
});

test("a file's own handler comes back with what starts it", () => {
  assert.equal(withFileHandlers(IN_FILE, IN_FILE), IN_FILE, "nothing has gone");
  const read = changed(IN_FILE, withRole(IN_FILE, "c", "latest"));
  assert.deepEqual(handlersOf(read), [ON_A, ON_EOS]);
  assert.deepEqual(handlersOf(changed(read, withRole(read, "c", "trigger"))), [ON_A, ON_EOS, ON_C], "its method too");
  // A port removed and added again; its own ports may have other names by then, or be gone
  const inputs = (IN_FILE.inputs as Spec[]).filter((p) => p.name !== "a");
  const gone = renameInHandlers(
    changed(IN_FILE, { inputs: inputs.map((p) => (p.name === "b" ? { ...p, name: "gain" } : p)) }),
    "b",
    "gain",
  );
  const again = changed(gone, { inputs: [...(gone.inputs as Spec[]), { name: "a", type: F64, role: "trigger" }] });
  assert.deepEqual(handlersOf(again)?.at(-1), { ...ON_A, uses: [{ port: "gain", optional: true }] });
  const silent = changed(read, { ...withRole(read, "c", "trigger"), outputs: [] });
  assert.deepEqual(handlersOf(silent)?.at(-1), { kind: "data", method: "on_c", triggers: ["c"] });
  // One that the user took out stays out, and so does one of a new port that fw names
  const ended = removeHandler(IN_FILE, TWO_TABLE, row(IN_FILE, TWO_TABLE, "eos"));
  assert.equal(withFileHandlers(ended, IN_FILE), ended);
  const more = { inputs: [...(IN_FILE.inputs as Spec[]), { name: "d", type: F64, role: "trigger" }] };
  assert.deepEqual(handlersOf(changed(IN_FILE, more)), IN_FILE.handlers);
});

test("a file's period, sync group, device and call bring their handlers back", () => {
  const tick = { kind: "period", method: "tick", period: 5, catchup: true, emits: ["o"] };
  const timed: Spec = { ...IN_FILE, handlers: [ON_A, ON_C, tick] };
  const still = withFileHandlers(withPeriod(timed, undefined), timed);
  assert.deepEqual(handlersOf(still), [ON_A, ON_C]);
  const again = withFileHandlers(withPeriod(still, { period: 20 }), timed);
  assert.deepEqual(handlersOf(again)?.at(-1), { kind: "period", method: "tick", period: 20, emits: ["o"] });
  assert.equal("period" in again, false, "the period is in its handler");

  const pair = { kind: "sync", method: "on_pair", triggers: ["a", "c", "b"], emits: ["o"] };
  const synced = { inputs: (IN_FILE.inputs as Spec[]).map((p) => ({ ...p, role: "sync" })) };
  const group: Spec = { ...IN_FILE, ...synced, handlers: [pair] };
  const apart = changed(group, { inputs: IN_FILE.inputs }, group);
  assert.deepEqual(handlersOf(apart), [], "two inputs start it: fw writes their handlers");
  assert.deepEqual(handlersOf(changed(apart, synced, group)), [pair]);

  const halt = { kind: "safe_stop", method: "halt" };
  const motor: Spec = { ...IN_FILE, outputs: [{ name: "o", type: F64, device: true }], handlers: [ON_A, ON_C, halt] };
  const moved = { ...motor, outputs: TWO.outputs, handlers: [ON_A, ON_C] };
  assert.equal(withFileHandlers(moved, motor), moved);
  assert.deepEqual(handlersOf(changed(moved, { outputs: motor.outputs }, motor))?.at(-1), halt);

  const replied = { kind: "reply", method: "was_reset", call: "reset" };
  const calls: Spec = { ...IN_FILE, calls: [{ name: "reset", srv: TRIGGER }], handlers: [ON_A, ON_C, replied] };
  const quiet = changed(calls, { calls: [] }, calls);
  assert.deepEqual(handlersOf(quiet), [ON_A, ON_C]);
  assert.deepEqual(handlersOf(changed(quiet, { calls: calls.calls }, calls))?.at(-1), replied);
});

test("the one start left in a file whose clauses declare them has a handler: no clause declares operator()'s", () => {
  const one: Spec = { ...IN_FILE, inputs: (IN_FILE.inputs as Spec[]).slice(1), handlers: [ON_C] };
  const other = { inputs: [{ name: "z", type: F64, role: "trigger" }, (IN_FILE.inputs as Spec[])[2]] };
  const all = { uses: [{ port: "b" }], emits: ["o"] };
  assert.deepEqual(handlersOf(changed(one, other, one)), [{ kind: "data", triggers: ["z"], ...all }]);
  const timed = withPeriod(changed(one, { inputs: other.inputs.slice(1) }, one), { period: 5 });
  assert.deepEqual(handlersOf(withFileHandlers(timed, one)), [{ kind: "period", ...all, period: 5 }]);
  // operator() in the file: its spec names the other handlers only
  const called: Spec = { ...one, handlers: [ON_EOS] };
  assert.deepEqual(handlersOf(changed(called, other, called)), [ON_EOS]);
  const bare = { ...one, handlers: undefined };
  assert.equal(withFileHandlers(bare, bare), bare);
});

test("a call that no handler uses: fw says so at its port, and the table says where to tick it", () => {
  const ports = [{ name: "reset", path: "/calls/0" }];
  const problem = { severity: "error", path: "/calls/0", message: "'reset' is used by no handler" } as const;
  const none = (["data:imu", "data:scan"] as const).reduce<Spec>(
    (spec, key) => toggleCell(spec, FUSE_TABLE, row(spec, FUSE_TABLE, key), "reset", "uses"),
    FUSE,
  );
  const rows = handlerRows(none, FUSE_TABLE);
  assert.ok(
    rows.some((r) => r.key === "reply:reset"),
    "its reply's handler is there, and does not call it",
  );
  assert.deepEqual(unusedPorts(ports, rows, [problem]), [{ ...ports[0], mark: "uses" }]);
  assert.deepEqual(unusedPorts(ports, rows, []), [], "fw has nothing against it");
  assert.deepEqual(unusedPorts(ports, handlerRows(FUSE, FUSE_TABLE), [problem]), [], "a handler uses it");
  const input = [{ name: "imu", path: "/inputs/0" }];
  assert.deepEqual(unusedPorts(input, rows, [{ ...problem, path: "/inputs/0" }]), [], "a trigger has nothing to tick");
});

test("an answer without a matrix leaves the table as it was; an older fw's has the spec's handlers", () => {
  assert.equal(handlerTable(null, null, []), null);
  assert.equal(handlerTable({ matrix: null } as unknown as SpecDerived, null, []), null);
  const older = { matrix: { on_x: { o: ["emits"] } }, signatures: { on_x: "void on_x()" } } as unknown as SpecDerived;
  const t = handlerTable(older, { handlers: [{ kind: "data", method: "on_x", triggers: ["x"] }] }, ["eos"]);
  assert.deepEqual(
    [t?.rows[0]!.key, t?.rows[0]!.signature, t?.rows[0]!.always, t?.canAdd],
    ["data:x", "void on_x()", false, ["eos"]],
  );
});

test("a problem of a handler selects it by what starts it", () => {
  const own = toggleCell(FUSE, FUSE_TABLE, row(FUSE, FUSE_TABLE, "data:scan"), "reset", "uses");
  assert.deepEqual(selectionFromPointer("/handlers/0/uses/0", own), { kind: "handler", key: "data:scan" });
});

test("a problem goes to the control of what it is of, or of what that is in", () => {
  const paths = ["/inputs/1/type", "/inputs/1", "/inputs/1/queue", "/inputs/1/queue/depth", "/inputs/11/type", "/name"];
  assert.equal(nearestPath(paths, "/inputs/1/type/id"), "/inputs/1/type");
  assert.equal(nearestPath(paths, "/inputs/1/queue/depth"), "/inputs/1/queue/depth");
  assert.equal(nearestPath(paths, "/inputs/1/queue/policy"), "/inputs/1/queue");
  assert.equal(nearestPath(paths, "/inputs/1/role"), "/inputs/1");
  assert.equal(nearestPath(paths, "/inputs/2/type"), undefined);
  assert.equal(nearestPath(paths, ""), undefined, "of the whole spec: there is no one place");
});

// ---- What the schema says ----

const ROLES: SchemaProperty = {
  enum: ["trigger", "latest", "sync", "inout"],
  "x-fw-clause": "trigger, latest, sync, inout",
  "x-fw-values": {
    trigger: { description: "each new value runs a handler", "x-fw-kinds": ["algorithm", "device"] },
    latest: { description: "the newest value" },
    sync: { description: "paired by time", "x-fw-kinds": ["algorithm"] },
    inout: { description: "read and written", "x-fw-kinds": ["bt_action"] },
  },
};
const LIST: SchemaProperty = { type: "array" };
const SCHEMA: SpecSchema = {
  $schema: "https://json-schema.org/draft/2020-12/schema",
  "x-fw-version": "1.4",
  "x-fw-kinds": ["algorithm", "bt_action", "bt_condition", "device", "ros_input", "type", "params", "msg", "enum"],
  $defs: {
    spec: {
      type: "object",
      required: ["fw_spec", "kind", "name"],
      properties: {
        fw_spec: { type: "string" },
        kind: { type: "string", "x-fw-values": { algorithm: { description: "computes" } } },
        name: { type: "string" },
        inputs: { ...LIST, "x-fw-kinds": ["algorithm", "bt_action", "bt_condition", "device"] },
        outputs: { ...LIST, "x-fw-kinds": ["algorithm", "bt_action", "device", "ros_input"] },
        resources: { ...LIST, "x-fw-kinds": ["algorithm", "bt_action"] },
        calls: { ...LIST, "x-fw-kinds": ["algorithm"] },
        handlers: { ...LIST, "x-fw-kinds": ["algorithm", "bt_action", "device"] },
        period: { $ref: "#/$defs/period", "x-fw-kinds": ["algorithm", "device"] },
        options: { $ref: "#/$defs/options", "x-fw-kinds": ["algorithm"] },
        fields: { ...LIST, "x-fw-kinds": ["type", "params", "hardware", "msg"] },
        groups: { ...LIST, "x-fw-kinds": ["params"] },
        wire: { $ref: "#/$defs/type", "x-fw-kinds": ["type"], "x-fw-types": { "*": ["message"] } },
        values: { type: "array", items: { type: "string" }, "x-fw-kinds": ["enum"] },
      },
    },
    field: {
      type: "object",
      required: ["name", "type"],
      properties: {
        name: { type: "string" },
        type: { $ref: "#/$defs/field_type" },
        default: { $ref: "#/$defs/field_value", "x-fw-kinds": ["params"] },
        init: { $ref: "#/$defs/field_value", "x-fw-kinds": ["type"] },
        min: { type: "number", "x-fw-kinds": ["params"] },
        max: { type: "number", "x-fw-kinds": ["params"] },
        desc: { type: "string", "x-fw-kinds": ["params", "hardware"] },
        unit: { type: "string", "x-fw-kinds": ["params", "hardware"] },
        group: { type: "string", "x-fw-kinds": ["params"] },
      },
    },
    group: {
      type: "object",
      properties: {
        name: { type: "string" },
        persist: { enum: ["ask", "never"], default: "ask", "x-fw-clause": "PERSIST(ask|never)" },
      },
    },
    period: {
      type: "object",
      properties: {
        period: { $ref: "#/$defs/duration" },
        catchup: { type: "boolean", "x-fw-kinds": ["algorithm"] },
      },
    },
    options: {
      type: "object",
      properties: {
        sync_exact: { type: "boolean", "x-fw-when": { "/inputs/*/role": ["sync"] } },
        sync_slop: {
          $ref: "#/$defs/duration",
          "x-fw-when": { "/inputs/*/role": ["sync"], sync_exact: { not: [true] } },
          "x-fw-why": { sync_exact: "there is no slop" },
        },
      },
    },
    input: {
      type: "object",
      required: ["name", "type"],
      properties: {
        name: { type: "string" },
        type: { $ref: "#/$defs/type", "x-fw-types": { ros_output: ["wire"] } },
        role: ROLES,
        queue: {
          $ref: "#/$defs/queue",
          "x-fw-kinds": ["algorithm"],
          "x-fw-when": { role: ["trigger", "sync"] },
        },
        init: { $ref: "#/$defs/value", "x-fw-when": { role: ["latest"] } },
        watchdog: {
          $ref: "#/$defs/duration",
          "x-fw-kinds": ["algorithm"],
          "x-fw-when": { role: ["trigger"], "/derived/actuator": [true] },
        },
      },
    },
    output: { type: "object", properties: { name: { type: "string" }, type: { $ref: "#/$defs/type" } } },
    resource: {
      type: "object",
      properties: {
        name: { type: "string" },
        type: { $ref: "#/$defs/type", "x-fw-values": { "fw/File": { description: "a file" } } },
        access: {
          enum: ["read", "write", "read_write"],
          "x-fw-clause": "read, write, read_write",
          "x-fw-values": {
            read: { description: "a snapshot" },
            write: {
              description: "it changes it",
              "x-fw-when": { "type/id": { not: ["fw/File"] } },
              "x-fw-why": { "type/id": "not of a file" },
            },
            read_write: {
              description: "both",
              "x-fw-when": { "type/id": ["fw/File"] },
              "x-fw-why": { "type/id": "of a file only" },
            },
          },
        },
        nonblocking: { type: "boolean", "x-fw-when": { access: ["read"], "type/id": { not: ["fw/File"] } } },
      },
    },
    handler: {
      type: "object",
      properties: {
        kind: {
          enum: ["data", "eos", "tick"],
          "x-fw-values": {
            data: { description: "an input", "x-fw-kinds": ["algorithm"] },
            eos: { description: "the last", "x-fw-kinds": ["algorithm"] },
            tick: { description: "the tree", "x-fw-kinds": ["bt_action"] },
          },
        },
      },
    },
  },
};
const context = (kind: string, spec: Spec = {}, derived: Partial<SpecDerived> | null = null): SpecContext => ({
  schema: SCHEMA,
  kind,
  spec,
  derived: derived as SpecDerived | null,
});
const shown = (ctx: SpecContext, object: string, item: Spec) => itemFields(ctx, object, item).map((f) => f.name);
const fieldOf = (ctx: SpecContext, object: string, item: Spec, key: string) =>
  itemFields(ctx, object, item).find((f) => f.name === key);

test("a panel shows the keys that apply to the item, and those that have a value", () => {
  const alg = context("algorithm", {}, { actuator: false });
  assert.deepEqual(shown(alg, "input", { role: "trigger" }), ["name", "type", "role", "queue"]);
  assert.deepEqual(shown(alg, "input", { role: "latest" }), ["name", "type", "role", "init"]);
  assert.deepEqual(shown(context("algorithm", {}, { actuator: true }), "input", { role: "trigger" }), [
    "name",
    "type",
    "role",
    "queue",
    "watchdog",
  ]);
  assert.deepEqual(shown(context("bt_action"), "input", { role: "latest" }), ["name", "type", "role", "init"]);
  assert.deepEqual(shown(alg, "input", { role: "latest", queue: { depth: 2 } }), [
    "name",
    "type",
    "role",
    "queue",
    "init",
  ]);
  assert.deepEqual(shown(alg, "resource", { access: "read", type: { id: "fw/File" } }), ["name", "type", "access"]);
});

test("a menu has what can be chosen there: by kind, by the item itself, and the value it has", () => {
  const choices = (ctx: SpecContext, object: string, item: Spec, key: string) =>
    fieldOf(ctx, object, item, key)?.choices?.flatMap((c) => (c.off ? [] : [c.value]));
  assert.deepEqual(choices(context("algorithm"), "input", {}, "role"), ["trigger", "latest", "sync"]);
  assert.deepEqual(choices(context("device"), "input", {}, "role"), ["trigger", "latest"]);
  assert.deepEqual(choices(context("bt_action"), "input", {}, "role"), ["latest", "inout"]);
  assert.deepEqual(choices(context("bt_action"), "input", { role: "sync" }, "role"), ["latest", "inout", "sync"]);
  const file = { type: { id: "fw/File" } };
  assert.deepEqual(choices(context("algorithm"), "resource", file, "access"), ["read", "read_write"]);
  assert.deepEqual(choices(context("algorithm"), "resource", { type: F64 }, "access"), ["read", "write"]);
  assert.deepEqual(handlerKinds(SCHEMA, "algorithm"), ["data", "eos"]);
  assert.deepEqual(handlerKinds(SCHEMA, "bt_action"), ["tick"]);
  assert.equal(kindNote(SCHEMA, "algorithm"), "computes");
  assert.equal(valueNote(SCHEMA, "resource", "access", "write"), "it changes it");
  assert.equal(valueNote(SCHEMA, "resource", "access", "newer"), "");
});

test("a clause that is its choices names those that can be chosen there, as the menu has them", () => {
  const clause = (kind: string, object: string, item: Spec, key: string) =>
    fieldOf(context(kind), object, item, key)?.clause;
  assert.equal(clause("algorithm", "input", {}, "role"), "trigger, latest, sync");
  assert.equal(clause("bt_action", "input", {}, "role"), "latest, inout");
  assert.equal(clause("bt_action", "input", { role: "sync" }, "role"), "latest, inout", "not the one fw refuses");
  assert.equal(clause("algorithm", "resource", { type: { id: "fw/File" } }, "access"), "read, read_write");
  assert.equal(clause("algorithm", "resource", { type: F64, access: "read_write" }, "access"), "read, write");
  assert.equal(clause("params", "group", {}, "persist"), "PERSIST(ask|never)", "any other says what is written");
});

test("what does not apply is greyed where fw says why, and is not there where it does not", () => {
  const paired = context("algorithm", { inputs: [{ name: "a", role: "sync" }] });
  const slop = (ctx: SpecContext, options: Spec) => fieldOf(ctx, "options", options, "sync_slop");
  assert.equal(slop(paired, {})?.off, undefined);
  assert.equal(slop(paired, { sync_exact: true })?.off, "there is no slop");
  assert.equal(slop(paired, { sync_exact: true, sync_slop: 5 })?.off, undefined, "one that is there can be taken away");
  assert.deepEqual(shown(context("algorithm"), "options", { sync_exact: true }), ["sync_exact"], "nothing is paired");
  const offs = (item: Spec) =>
    fieldOf(context("algorithm"), "resource", item, "access")?.choices?.map((c) => [c.value, c.off]);
  const file = { type: { id: "fw/File" } };
  assert.deepEqual(offs(file), [
    ["read", undefined],
    ["write", "not of a file"],
    ["read_write", undefined],
  ]);
  assert.deepEqual(offs({ type: F64 })?.at(-1), ["read_write", "of a file only"]);
  assert.deepEqual(
    offs({ type: F64, access: "read_write" })?.at(-1),
    ["read_write", undefined],
    "fw says what is wrong",
  );
});

test("a type's menu has the types that fw types does not list, from the schema", () => {
  const of = (object: string) => fieldOf(context("algorithm"), object, {}, "type")?.choices;
  assert.deepEqual(of("resource"), [{ value: "fw/File", description: "a file" }]);
  assert.deepEqual(of("input"), []);
});

test("an item fits after a change of it: a choice that is gone gives way, and what no longer applies goes", () => {
  const alg = context("algorithm");
  assert.deepEqual(fitItem(alg, "options", { sync_exact: true, sync_slop: 5 }), { sync_exact: true });
  assert.deepEqual(fitItem(alg, "options", { sync_slop: 5 }), { sync_slop: 5 });
  assert.equal(fitItem(alg, "resource", { type: F64, access: "read_write" }).access, "read");
  assert.deepEqual(fitItem(alg, "input", { name: "x", role: "latest", queue: { depth: 1 } }), {
    name: "x",
    role: "latest",
  });
  const file = { name: "db", type: { id: "fw/File" }, access: "write", nonblocking: true };
  assert.deepEqual(fitItem(alg, "resource", file), { name: "db", type: { id: "fw/File" }, access: "read" });
  // A port of another kind of block: its role is not one there
  assert.deepEqual(fitItem(context("bt_action"), "input", { name: "x", role: "trigger", queue: { depth: 1 } }), {
    name: "x",
    role: "latest",
  });
  // What depends on the rest of the spec is for fw to say
  const watched = { name: "x", role: "trigger", watchdog: 5 };
  assert.deepEqual(fitItem(alg, "input", watched), watched);
});

const TRANSFORM = "geometry_msgs/msg/TransformStamped";
const TYPES: SpecTypeRow[] = [
  { id: "fw/float64", source: "fw", group: "fw", wire: null, tag: "value" },
  { id: "fw/Imu", source: "fw_messages", group: "fw", wire: "sensor_msgs/msg/Imu", tag: "message" },
  { id: "sensor_msgs/msg/Imu", source: "ros", group: "sensor_msgs", wire: "sensor_msgs/msg/Imu", tag: "message" },
  { id: "pkg/msg/Status", source: "ros", group: "pkg (not built)", wire: "pkg/msg/Status", tag: "message" },
  { id: "pkg/Pose", source: "package", group: "pkg", wire: null, tag: "type" },
  { id: "pkg::Gains", source: "package", group: "pkg", wire: null, tag: "params" },
  { id: "fw/TransformStamped", source: "fw_messages", group: "fw", wire: TRANSFORM, tag: "message" },
  { id: TRANSFORM, source: "ros", group: "geometry_msgs", wire: TRANSFORM, tag: "message" },
].map((t) => ({ cpp: "", header: "types/pose.hpp", enum: null, ...t }) as SpecTypeRow);
const SERVICES: SpecServiceRow[] = [
  { id: "std_srvs/srv/Trigger", group: "std_srvs", cpp: "std_srvs::srv::Trigger" },
  { id: null, group: "pkg", cpp: "pkg::Reset" },
].map((s) => ({ header: null, source: "ros", ...s }) as unknown as SpecServiceRow);

test("a type menu has the types its key takes, the project's own first; and what can be made for it", () => {
  const taken = (takes?: string[]) => typesTaken(TYPES, takes).map((t) => t.id);
  assert.equal(taken().length, TYPES.length);
  const ros = ["sensor_msgs/msg/Imu", "pkg/msg/Status", TRANSFORM];
  assert.deepEqual(taken(["message"]), ros);
  assert.deepEqual(taken(["wire"]), ["fw/Imu", ...ros.slice(0, 2), "fw/TransformStamped", TRANSFORM]);
  assert.deepEqual(taken(["params"]), ["pkg::Gains"]);
  assert.deepEqual(taken(["pkg/Pose"]), ["pkg/Pose"]);
  assert.deepEqual(taken([TRANSFORM]), ["fw/TransformStamped", TRANSFORM], "what crosses as that .msg is taken too");
  assert.deepEqual(
    ownFirst(TYPES, "pkg").map((t) => t.id),
    ["pkg/msg/Status", "pkg/Pose", "pkg::Gains"].concat(
      TYPES.flatMap((t) => (t.group.startsWith("pkg") ? [] : [t.id])),
    ),
  );
  assert.ok(TYPES.every(canInclude));
  const pose = TYPES.find((t) => t.id === "pkg/Pose")!;
  assert.equal(canInclude({ ...pose, header: null }), false, "declared in a .cpp: there is no header to include");
  assert.deepEqual(
    servicesTaken(SERVICES, ["srv"]).map((s) => s.cpp),
    ["std_srvs::srv::Trigger"],
  );
  assert.equal(servicesTaken(SERVICES, ["service"]).length, 2);
  assert.deepEqual(kindsToMake(undefined), ["type", "enum", "params", "hardware", "msg"]);
  assert.deepEqual(kindsToMake(["wire"]), ["msg", "type"]);
  assert.deepEqual(kindsToMake(["params"]), ["params"]);
  assert.deepEqual(kindsToMake(["service"]), ["service"]);
  assert.deepEqual(kindsToMake(["srv"]), [], "fw writes no .srv");
});

// ---- Queues ----

test("the queue of an input that gives none, in words", () => {
  assert.equal(queueInWords(defaultQueue("trigger")), "depth 1, only the newest value is kept");
  assert.equal(queueInWords(defaultQueue("sync")), "depth 10, drop_oldest");
  assert.equal(queueInWords({ depth: 1, policy: "drop_newest" }), "depth 1, drop_newest");
});

// ---- Ports, and the change of kind ----

test("a new port has the type its kind starts with, and a name no other port has", () => {
  assert.deepEqual(newPort("algorithm", "inputs", "in", SERVICES), { name: "in", type: F64, role: "trigger" });
  assert.deepEqual(newPort("ros_output", "inputs", "in", []), { name: "in", type: { id: "sensor_msgs/msg/Imu" } });
  assert.deepEqual(newPort("bt_action", "inputs", "in", []).role, "latest");
  assert.deepEqual(newPort("algorithm", "resources", "map", []), { name: "map", type: F64, access: "read" });
  assert.deepEqual(newPort("algorithm", "calls", "call", SERVICES), { name: "call", srv: TRIGGER });
  assert.deepEqual(newPort("algorithm", "calls", "call", [SERVICES[1]!]).srv, { cpp: "pkg::Reset" }, "it has no ID");
  assert.deepEqual(portNames(FUSE), ["imu", "scan", "pose", "odom", "reset"]);
});

test("another kind of block keeps the user's ports as that kind can have them, not what the old kind began with", () => {
  const bt = switchSpecKind({ ...FUSE, handlers: [{ kind: "eos" }], form: "class" }, "bt_action", SCHEMA);
  assert.deepEqual([bt.name, bt.handlers, bt.form, bt.calls], ["Fuse", undefined, undefined, undefined]);
  assert.deepEqual(
    (bt.inputs as Spec[]).map((p) => p.role),
    ["latest", "latest", "latest"],
  );
  const began = switchSpecKind({ fw_spec: "1.4", kind: "device", name: "MyDevice" }, "ros_input", SCHEMA);
  assert.equal(began.name, "MyRosInput");
  // The period of a handler of its own is the block's
  const timed = { ...DEVICE, handlers: [{ kind: "period", period: 5, catchup: true }] };
  assert.deepEqual(switchSpecKind(timed, "algorithm", SCHEMA).period, { period: 5, catchup: true });
  assert.deepEqual(switchSpecKind({ ...timed, kind: "algorithm" }, "device", SCHEMA).period, { period: 5 });
});

// A spec as its page draws it: without what it keeps of its other kinds
const drawn = (spec: Spec): Spec => JSON.parse(JSON.stringify(forgetKinds(spec))) as Spec;
const became = (spec: Spec, ...kinds: SpecKind[]) => kinds.reduce((s, kind) => switchSpecKind(s, kind, SCHEMA), spec);

test("what another kind cannot have is said, and is there again once the kind has it", () => {
  const dock: Spec = {
    fw_spec: "1.4",
    kind: "bt_action",
    name: "Dock",
    inputs: [
      { name: "battery", type: F64, role: "inout" },
      { name: "pose", type: F64, role: "latest", init: 1 },
    ],
    outputs: [
      { name: "cmd", type: F64 },
      { name: "status", type: F64 },
    ],
  };
  const asked = became(dock, "bt_condition");
  assert.deepEqual(drawn(asked), {
    fw_spec: "1.4",
    kind: "bt_condition",
    name: "Dock",
    inputs: [
      { name: "battery", type: F64, role: "latest" },
      { name: "pose", type: F64, role: "latest", init: 1 },
    ],
  });
  assert.deepEqual(leftByKind(asked), ["outputs: cmd, status", "role inout (now latest): battery"]);
  assert.deepEqual(Object.keys(cleanupSpecForSend(asked, SCHEMA)), ["fw_spec", "kind", "name", "inputs"], "fw's");
  for (const back of [became(asked, "bt_action"), became(asked, "ros_input", "params", "bt_action")]) {
    assert.deepEqual(drawn(back), dock);
    assert.deepEqual(leftByKind(back), []);
  }
  // With what has changed since: that is the user's too
  const [battery, pose] = asked.inputs as Spec[];
  const changed = {
    ...asked,
    name: "Undock",
    inputs: [
      { ...pose, init: 2 },
      { ...battery, type: TRIGGER },
      { name: "map", type: F64, role: "latest" },
    ],
  };
  assert.deepEqual(drawn(became(changed, "device", "bt_action")), {
    ...dock,
    name: "Undock",
    inputs: [
      { name: "pose", type: F64, role: "latest", init: 2 },
      { name: "battery", type: TRIGGER, role: "inout" },
      { name: "map", type: F64, role: "latest" },
    ],
  });
  assert.deepEqual(leftByKind(forgetKinds(asked)), [], "once it is in a file nothing is left");
  assert.deepEqual((became(forgetKinds(asked), "bt_action").inputs as Spec[])[0]!.role, "latest");
});

test("what a kind begins with is not the user's: it is neither taken along nor said", () => {
  const first = { fw_spec: "1.4", kind: "device", name: "MyDevice", inputs: [], outputs: [{ name: "out", type: F64 }] };
  assert.deepEqual(leftByKind(became(first, "bt_condition")), []);
  assert.deepEqual(drawn(became(first, "bt_condition", "device")), first);
  // One more port, and the one it began with is there too
  const more = { ...first, outputs: [...first.outputs, { name: "amps", type: F64 }] };
  assert.deepEqual(leftByKind(became(more, "bt_condition")), ["outputs: out, amps"]);
  // A trigger is what an input is when nothing is said of it
  const alg = { ...FUSE, calls: [] };
  assert.deepEqual(leftByKind(became(alg, "device")), []);
  assert.deepEqual(leftByKind(became(alg, "bt_condition")), ["outputs: odom", "role trigger (now latest): imu, scan"]);
});

test("a kind's handlers are its own: they are there again with it, as its ports are then", () => {
  const ticked = toggleCell(FUSE, FUSE_TABLE, row(FUSE, FUSE_TABLE, "data:imu"), "reset", "uses");
  const own: Spec = {
    ...ticked,
    form: "class",
    handlers: [...handlersOf(ticked)!, { kind: "period", method: "tick", period: 5, catchup: true }],
  };
  const device = became(own, "device");
  assert.deepEqual([device.handlers, device.form, device.period], [undefined, undefined, { period: 5 }]);
  assert.deepEqual(leftByKind(device), ["calls: reset", "algorithm's handlers", "period: catchup"]);
  assert.deepEqual(drawn(became(device, "algorithm")), own);
  const less = { ...device, outputs: [], period: { period: 7 } };
  const back = became(less, "algorithm");
  assert.deepEqual(handlersOf(back), [
    { kind: "data", triggers: ["imu"], uses: [{ port: "pose" }] },
    { kind: "period", method: "tick", period: 7, catchup: true },
  ]);
  assert.equal(back.period, undefined, "its handler has it");
  assert.deepEqual(backToOperator(less, back), back, "none of them has just gone");
});

test("the fields of a struct go along, and come back, as its ports do", () => {
  const gains: Spec = {
    fw_spec: "1.4",
    kind: "params",
    name: "Gains",
    fields: [
      { name: "kp", type: "float64", default: 2, min: 0, max: 5, desc: "proportional gain" },
      { name: "mode", type: "string", default: "fast", group: "tuning" },
    ],
    groups: [{ name: "tuning", persist: "never" }],
  };
  const type = became(gains, "type");
  assert.deepEqual(type.fields, [
    { name: "kp", type: "float64", init: 2 },
    { name: "mode", type: "string", init: "fast" },
  ]);
  const left = ["groups: tuning", "min: kp", "max: kp", "desc: kp", "group: mode"];
  assert.deepEqual(leftByKind(type), left, "its default is there: the member's first value");
  assert.deepEqual((became(gains, "hardware").fields as Spec[])[0], {
    name: "kp",
    type: "float64",
    desc: "proportional gain",
    unit: "1",
  });
  assert.deepEqual(drawn(became(type, "msg", "params")), gains);
  const set = { ...type, fields: (type.fields as Spec[]).map((f) => ({ ...f, init: undefined })) };
  assert.equal((became(set, "params").fields as Spec[])[1]!.default, undefined, "a value taken away stays away");

  const mode: Spec = { fw_spec: "1.4", kind: "enum", name: "Mode", values: ["Idle", "Fast"] };
  assert.deepEqual(leftByKind(became(mode, "msg")), ["values: Idle, Fast"]);
  assert.deepEqual(drawn(became(mode, "msg", "enum")), mode);
  const at: Spec = { fw_spec: "1.4", kind: "type", name: "At", fields: [{ name: "at", type: "pkg/Pose" }] };
  assert.deepEqual(leftByKind(became(at, "params")), ["type pkg/Pose (now float64): at"]);
});

test("what a type leaves its box as is one choice, and the functions fw writes follow the name", () => {
  const msg = { id: "geometry_msgs/msg/Pose" };
  const pose: Spec = { fw_spec: "1.4", kind: "type", name: "RobotPose", fields: [] };
  const wired = withLeaves(pose, "wire", msg);
  assert.deepEqual([wired.wire, wired.view, leavesAs(wired)], [msg, undefined, "wire"]);
  const viewed = withLeaves(wired, "view", msg);
  assert.deepEqual([viewed.wire, viewed.view, leavesAs(viewed)], [undefined, { msg, fn: "robot_pose_view" }, "view"]);
  assert.deepEqual(withName(viewed, "Pose2").view, { msg, fn: "pose2_view" });
  const own = { ...viewed, view: { msg, fn: "draw" } };
  assert.deepEqual(withName(own, "Pose2").view, { msg, fn: "draw" }, "a name of its own stays");
  assert.deepEqual(withLeaves(viewed, null, msg), pose);
  assert.equal(leavesAs(pose), null);

  const service: Spec = { kind: "ros_service_in", name: "SetMap" };
  assert.equal(withErrorFunction(service, true).on_error, "on_set_map_error");
  assert.equal(withName(withErrorFunction(service, true), "Load").on_error, "on_load_error");
  assert.deepEqual(withErrorFunction(withErrorFunction(service, true), false), service);
});

// ---- Fields ----

test("a field's type is taken apart for its menus, and put together again", () => {
  for (const [text, parts] of [
    ["float64", { base: "float64", shape: "one" }],
    ["float64[]", { base: "float64", shape: "list" }],
    ["int32[3]", { base: "int32", shape: "array", size: 3 }],
    ["string<=8", { base: "string", limit: 8, shape: "one" }],
    ["string<=8[<=4]", { base: "string", limit: 8, shape: "bounded", size: 4 }],
    ["geometry_msgs/msg/Pose[]", { base: "geometry_msgs/msg/Pose", shape: "list" }],
    ["pkg::Gains", { base: "pkg::Gains", shape: "one" }],
  ] as const) {
    assert.deepEqual(parseFieldType(text), parts, text);
    assert.equal(formatFieldType(parts), text);
  }
  for (const bad of ["", "[]", "a b", "int32[", "int32[<=]"]) assert.equal(parseFieldType(bad), null, bad);
  assert.equal(formatFieldType({ base: "int32", shape: "array" }), "int32[1]", "an array has a size");
});

test("the types of a field: those that kind of struct takes, a message by its package's own way of naming it", () => {
  const bases = (kind: SpecKind) =>
    fieldTypeGroups(kind, TYPES, "pkg")
      .slice(1)
      .flatMap((g) => g.bases.map((b) => b.base));
  assert.deepEqual(bases("params"), ["pkg::Gains"]);
  assert.deepEqual(bases("hardware"), []);
  assert.deepEqual(bases("msg"), ["sensor_msgs/Imu", "Status", "geometry_msgs/TransformStamped"]);
  const odd = fieldTypeGroups("msg", [{ ...TYPES.find((t) => t.id === "pkg/msg/Status")!, id: "Status" }], "pkg");
  assert.deepEqual(
    odd.slice(1).flatMap((g) => g.bases.map((b) => b.base)),
    ["Status"],
    "an id that is not <pkg>/msg/<name>: as it is",
  );
  assert.ok(bases("type").includes("pkg/Pose") && !bases("type").includes("fw/float64"));
  const plain = (kind: SpecKind) => fieldTypeGroups(kind, [], "pkg")[0]!.bases.map((b) => b.base);
  assert.ok(plain("msg").includes("byte") && !plain("type").includes("byte"));
  assert.deepEqual(fieldShapes("msg", "string"), ["one", "list", "array", "bounded"]);
  assert.deepEqual(fieldShapes("hardware", "bool"), ["one"]);
  assert.deepEqual(fieldShapes("params", "pkg::Gains"), ["one"]);
});

test("a field keeps what its new type can have, and gets what that needs", () => {
  const gain = { name: "k", type: "float64", default: 1, min: 0, max: 5, unit: "m" };
  assert.deepEqual(fitField("params", { ...gain, type: "int32" }), { ...gain, type: "int32" });
  assert.deepEqual(fitField("params", { ...gain, type: "bool" }), { name: "k", type: "bool", default: false });
  assert.deepEqual(fitField("params", { ...gain, type: "string" }), { name: "k", type: "string" });
  assert.deepEqual(fitField("params", { ...gain, type: "float64[]" }).default, undefined);
  assert.deepEqual(fitField("params", { ...gain, type: "float64[]", default: { cpp: "{1, 2}" } }).default, {
    cpp: "{1, 2}",
  });
  assert.deepEqual(fitField("hardware", { name: "r", type: "float64" }), { name: "r", type: "float64", unit: "1" });
  assert.deepEqual(fitField("hardware", { name: "r", type: "string", unit: "m" }), { name: "r", type: "string" });
  assert.equal(fieldIsNumber({ type: "float32[4]" }), true);
  assert.equal(fieldIsNumber({ type: { cpp: "Eigen::Vector3d" } }), false);
  // The fields of a struct that becomes one of another kind
  const fields = [
    { name: "at", type: "pkg/Pose", init: { cpp: "Pose{1}" } },
    { name: "w", type: "float64[3]", default: [1, 2, 3], group: "g" },
  ];
  assert.deepEqual(fieldsForKind(SCHEMA, "params", fields), [
    { name: "at", type: "float64" },
    { name: "w", type: "float64[3]", default: [1, 2, 3], group: "g" },
  ]);
  assert.deepEqual(fieldsForKind(SCHEMA, "type", fields), [
    { name: "at", type: "pkg/Pose", init: { cpp: "Pose{1}" } },
    { name: "w", type: "float64[3]", init: [1, 2, 3] },
  ]);
});

test("a value is read as it is typed: text is a string field's own, and a list is one once it is whole", () => {
  assert.equal(parseFieldValue("0.05", "float64"), 0.05);
  assert.equal(parseFieldValue("-1e-3", "float64"), -0.001);
  assert.equal(parseFieldValue("5", "string"), "5", "not a number: the field is text");
  assert.equal(parseFieldValue("true", "bool"), true);
  assert.equal(parseFieldValue("  ", "float64"), undefined);
  assert.equal(parseFieldValue("0.", "float64"), "0.", "not a number yet");
  assert.deepEqual(parseFieldValue("[1, 2]", "float64[]"), [1, 2]);
  assert.deepEqual(parseFieldValue("[[1, 0], [0, 1]]"), [
    [1, 0],
    [0, 1],
  ]);
  assert.equal(parseFieldValue("[1, 2,]", "float64[]"), "[1, 2,]");
  assert.equal(formatFieldValue([1, 2]), "[1,2]");
  assert.equal(formatFieldValue({ cpp: "kGain" }), "kGain");
  assert.equal(formatFieldValue(undefined), "");
});

test("parameter groups: a field names one by choosing it, and a new name or an end reaches its fields", () => {
  const spec: Spec = {
    kind: "params",
    groups: [{ name: "speed", persist: "never" }, { name: "empty" }],
    fields: [
      { name: "kp", type: "float64", group: "speed" },
      { name: "ki", type: "float64", group: "slow" },
      { name: "kd", type: "float64" },
    ],
  };
  assert.deepEqual(
    groupsOf(spec).map((g) => g.name),
    ["speed", "empty", "slow"],
    "one that only a field names is there too",
  );
  assert.deepEqual(groupsInUse(spec), [{ name: "speed", persist: "never" }]);
  assert.deepEqual(changeGroup(spec, "slow", (g) => ({ ...g, apply_immediate: true })).groups, [
    { name: "speed", persist: "never" },
    { name: "empty" },
    { name: "slow", apply_immediate: true },
  ]);
  const renamed = renameGroup(spec, "speed", "fast");
  assert.deepEqual((renamed.groups as Spec[])[0], { name: "fast", persist: "never" });
  assert.equal((renamed.fields as Spec[])[0]!.group, "fast");
  const gone = renameGroup(spec, "speed", undefined);
  assert.equal("group" in (gone.fields as Spec[])[0]!, false);
  // fw refuses a group with no fields: it is sent once one is in it
  assert.deepEqual(cleanupSpecForSend({ ...spec, fw_spec: "1.4", name: "Gains" }, SCHEMA).groups, [
    { name: "speed", persist: "never" },
  ]);
});

test("robot.yaml's values as fields of a FW_HARDWARE, which has no list of bools or strings", () => {
  const field = (value: string, unit?: string) => hardwareFieldFromRobotEntry({ key: "k", value, unit });
  assert.deepEqual(field("0.08", "m"), { name: "k", type: "float64", unit: "m" });
  assert.deepEqual(field("3"), { name: "k", type: "float64", unit: "1" });
  assert.deepEqual(field("[0.0, 0.0, 1.57]", "rad"), { name: "k", type: "float64[]", unit: "rad" });
  assert.deepEqual(field("true"), { name: "k", type: "bool" });
  assert.deepEqual(field("base_link"), { name: "k", type: "string" });
  assert.equal(field("[true, false]"), null);
  assert.equal(field("[front, rear]"), null);
});

test("the example a new FW_HARDWARE starts with gives way to robot.yaml's fields, and nothing else does", () => {
  const example = defaultSpecForKind("hardware").fields as Spec[];
  const [radius] = example;
  const track = { name: "track", type: "float64", unit: "m" };
  assert.deepEqual(withoutExample(example, [track]), []);
  // robot.yaml's own of that name, in another unit
  assert.deepEqual(withoutExample(example, [{ ...radius, unit: "mm" }, track]), []);
  // The same as robot.yaml's: taken from it a moment ago, or as good as
  assert.deepEqual(withoutExample(example, [track, { ...radius }]), example);
  // Changed, or with one of the user's: all of it is theirs
  assert.deepEqual(withoutExample([{ ...radius, unit: "mm" }], [track]), [{ ...radius, unit: "mm" }]);
  assert.deepEqual(withoutExample([...example, track], [track]), [...example, track]);
  assert.deepEqual(withoutExample([], [track]), []);
});
