// The spec the block editor edits: its first form for each kind, its ports and names, its values as text, where fw's
// problems point (no React, no Node or VS Code imports).
import type { InputSource } from "./input_source";
import { inputSource } from "./input_source";
import { FIRST_QUEUE } from "./queues";
import { stripOriginKeys } from "./spec_edit_model";
import { fieldsForKind, groupsInUse, isCppExpr } from "./spec_fields";
import { handlerKeyAt, periodOf } from "./spec_handlers";
import type { SpecKind, SpecProblem, SpecSchema, SpecServiceRow, SpecTypeRow } from "./spec_protocol";
import { filterSpecBySchema, SPEC_VERSION } from "./spec_protocol";
import type { SpecContext } from "./spec_schema";
import { fitItem, kindApplies } from "./spec_schema";

export const TYPE_EDITOR_KINDS: readonly SpecKind[] = [
  "type",
  "params",
  "hardware",
  "enum",
  "msg",
  "service",
  "file_validator",
] as const;

// The units of FW_HARDWARE (fw/units.hpp): src/units.cpp has the table, and a unit test holds this one to it
export const FW_UNITS: readonly { name: string; dimension: string }[] = [
  { name: "m", dimension: "length" },
  { name: "cm", dimension: "length" },
  { name: "mm", dimension: "length" },
  { name: "rad", dimension: "angle" },
  { name: "deg", dimension: "angle" },
  { name: "s", dimension: "time" },
  { name: "ms", dimension: "time" },
  { name: "kg", dimension: "mass" },
  { name: "m/s", dimension: "speed" },
  { name: "rad/s", dimension: "angular speed" },
  { name: "rpm", dimension: "angular speed" },
  { name: "N", dimension: "force" },
  { name: "N*m", dimension: "torque" },
  { name: "A", dimension: "current" },
  { name: "V", dimension: "voltage" },
  { name: "Hz", dimension: "frequency" },
  { name: "1", dimension: "no unit" },
];

export type DurationUnit = "ns" | "us" | "ms" | "s" | "min" | "h";

const DURATION_UNITS: { unit: DurationUnit; ns: number }[] = [
  { unit: "h", ns: 3_600_000_000_000 },
  { unit: "min", ns: 60_000_000_000 },
  { unit: "s", ns: 1_000_000_000 },
  { unit: "ms", ns: 1_000_000 },
  { unit: "us", ns: 1_000 },
  { unit: "ns", ns: 1 },
];

export const UNIT_NS: Record<DurationUnit, number> = {
  ns: 1,
  us: 1_000,
  ms: 1_000_000,
  s: 1_000_000_000,
  min: 60_000_000_000,
  h: 3_600_000_000_000,
};

// Parses human duration strings like "20ms", "1.5s", "500us", "100", or "unbounded" (when allowed) into integer ns.
export function parseDurationText(text: string, allowUnbounded = false): number | "unbounded" | null {
  const s = text.trim();
  if (!s) return null;
  if (s === "unbounded") return allowUnbounded ? "unbounded" : null;
  const m = /^(\d+(?:\.\d+)?)\s*(ns|us|ms|min|s|h)?$/.exec(s);
  if (!m) return null;
  const num = Number(m[1]);
  if (!Number.isFinite(num) || num <= 0) return null;
  const unit = (m[2] ?? "ns") as DurationUnit;
  const ns = Math.round(num * UNIT_NS[unit]);
  if (!Number.isSafeInteger(ns) || ns < 1) return null;
  return ns;
}

// Splits a positive integer nanosecond value into its largest exact unit (e.g. 20_000_000 -> { amount: 20, unit: "ms" }).
export function splitDurationNs(ns: number): { amount: number; unit: DurationUnit } {
  if (!Number.isFinite(ns) || ns <= 0) return { amount: 0, unit: "ms" };
  for (const { unit, ns: mult } of DURATION_UNITS) {
    if (ns % mult === 0) return { amount: ns / mult, unit };
  }
  return { amount: Math.round(ns), unit: "ns" };
}

export function formatDurationValue(val: unknown): string {
  if (val === "unbounded") return "unbounded";
  if (typeof val === "number" && Number.isFinite(val) && val > 0) {
    const { amount, unit } = splitDurationNs(val);
    return `${amount}${unit}`;
  }
  if (isCppExpr(val)) return val.cpp;
  return "";
}

// ---- JSON Pointer matching & Problem navigation ----

export function decodeJsonPointer(ptr: string): string[] {
  if (!ptr || ptr === "/") return [];
  const trimmed = ptr.startsWith("/") ? ptr.slice(1) : ptr;
  return trimmed.split("/").map((seg) => seg.replace(/~1/g, "/").replace(/~0/g, "~"));
}

export function problemsAtPath(problems: readonly SpecProblem[], pathPrefix: string, exact = false): SpecProblem[] {
  if (!pathPrefix || pathPrefix === "/") {
    return exact ? problems.filter((p) => !p.path || p.path === "/") : [...problems];
  }
  return problems.filter((p) =>
    exact ? p.path === pathPrefix : p.path === pathPrefix || p.path.startsWith(pathPrefix + "/"),
  );
}

export function highestSeverity(problems: readonly SpecProblem[]): "error" | "warning" | "note" | null {
  if (problems.some((p) => p.severity === "error")) return "error";
  if (problems.some((p) => p.severity === "warning")) return "warning";
  if (problems.length > 0) return "note";
  return null;
}

export type SpecSelection =
  | { kind: "block" }
  | { kind: "input"; index: number }
  | { kind: "output"; index: number }
  | { kind: "resource"; index: number }
  | { kind: "call"; index: number }
  | { kind: "serve"; index: number }
  | { kind: "handler"; key: string } // handlerKey: its place in the spec changes
  | { kind: "field"; index: number }
  | { kind: "request"; index: number }
  | { kind: "response"; index: number }
  | { kind: "group"; index: number }
  | { kind: "constant"; index: number };

export function selectionFromPointer(ptr: string, spec: Record<string, unknown>): SpecSelection {
  const segs = decodeJsonPointer(ptr);
  const at = segs[1];
  const idx = at !== undefined && /^\d+$/.test(at) ? Number(at) : -1;
  if (idx >= 0) {
    switch (segs[0]) {
      case "inputs":
        return { kind: "input", index: idx };
      case "outputs":
        return { kind: "output", index: idx };
      case "resources":
        return { kind: "resource", index: idx };
      case "calls":
        return { kind: "call", index: idx };
      case "serves":
        return { kind: "serve", index: idx };
      case "handlers": {
        const key = handlerKeyAt(spec, idx);
        return key ? { kind: "handler", key } : { kind: "block" };
      }
      case "fields":
        return { kind: "field", index: idx };
      case "request":
        return { kind: "request", index: idx };
      case "response":
        return { kind: "response", index: idx };
      case "groups":
        return { kind: "group", index: idx };
      case "constants":
        return { kind: "constant", index: idx };
    }
  }
  return { kind: "block" };
}

// ---- A new spec, and the change of its kind ----

export function defaultSpecForKind(kind: SpecKind): Record<string, unknown> {
  const base: Record<string, unknown> = { fw_spec: SPEC_VERSION, kind, name: "" };
  switch (kind) {
    case "algorithm":
      return { ...base, name: "MyAlgorithm", inputs: [], outputs: [] };
    case "bt_action":
      return { ...base, name: "MyAction", inputs: [], outputs: [] };
    case "bt_stateful":
      return { ...base, name: "MyStatefulAction", inputs: [], outputs: [] };
    case "bt_condition":
      return { ...base, name: "MyCondition", inputs: [] };
    case "device":
      return { ...base, name: "MyDevice", inputs: [], outputs: [{ name: "out", type: { id: "fw/float64" } }] };
    case "driver":
      return { ...base, name: "MyDriver", outputs: [{ name: "out", type: { id: "fw/float64" } }] };
    case "mcap_driver":
      return { ...base, name: "MyMcapDriver", outputs: [{ name: "out", type: { id: "sensor_msgs/msg/Imu" } }] };
    case "fs_plugin":
      return {
        ...base,
        name: "MyPlugin",
        prefix: "my_data",
        inputs: [],
        outputs: [{ name: "out", type: { id: "fw/float64" } }],
      };
    case "ros_input":
      return { ...base, name: "MyRosInput", outputs: [{ name: "out", type: { id: "sensor_msgs/msg/Imu" } }] };
    case "ros_output":
      return { ...base, name: "MyRosOutput", inputs: [{ name: "in", type: { id: "sensor_msgs/msg/Imu" } }] };
    case "tf_output":
      return {
        ...base,
        name: "MyTfOutput",
        inputs: [{ name: "in", type: { id: "geometry_msgs/msg/TransformStamped" } }],
      };
    case "ros_service_in":
      return withErrorFunction({ ...base, name: "MyServiceIn", srv: { id: "std_srvs/srv/Trigger" } }, true);
    case "ros_service_out":
      return { ...base, name: "MyServiceOut", srv: { id: "std_srvs/srv/Trigger" } };
    case "params":
      return { ...base, name: "MyParams", fields: [{ name: "gain", type: "float64", default: 1.0 }] };
    case "hardware":
      return { ...base, name: "MyHardware", fields: [{ name: "wheel_radius", type: "float64", unit: "m" }] };
    case "type":
      return { ...base, name: "MyType", fields: [{ name: "value", type: "float64" }] };
    case "enum":
      return { ...base, name: "MyEnum", values: ["Idle", "Active"] };
    case "msg":
      return { ...base, name: "MyMsg", fields: [{ name: "value", type: "float64" }] };
    case "service":
      return {
        ...base,
        name: "MyService",
        request: [{ name: "value", type: "float64" }],
        response: [{ name: "ok", type: "bool" }],
      };
    case "file_validator":
      return { ...base, name: "my_format" };
  }
}

// The object of the schema each list of ports holds
export const PORT_LISTS = {
  inputs: "input",
  outputs: "output",
  resources: "resource",
  calls: "call",
  serves: "serve",
} as const;
export type PortList = keyof typeof PORT_LISTS;

// A port's name is its own in the whole block: its handlers name it, whatever list it is in
export function portNames(spec: Record<string, unknown>): string[] {
  return Object.keys(PORT_LISTS).flatMap((list) =>
    (Array.isArray(spec[list]) ? (spec[list] as { name?: unknown }[]) : []).map((p) => String(p.name ?? "")),
  );
}

// The row of fw types a type reference names, for its tag and its file: none for a {cpp} spelling or an ID not listed
export function typeRowOf(t: unknown, types: readonly SpecTypeRow[]): SpecTypeRow | undefined {
  const id = (t as { id?: string } | undefined)?.id;
  return id ? types.find((r) => r.id === id) : undefined;
}

// What gives an input its value where that is no block, as its type says
export function portSource(port: Record<string, unknown>, types: readonly SpecTypeRow[]): InputSource | null {
  const t = port.type as { id?: string; cpp?: string } | undefined;
  const tag = typeRowOf(t, types)?.tag;
  return inputSource(t?.id ?? t?.cpp, tag === "params" || tag === "hardware" ? tag : null);
}

// A port as "+ Input" and the like add it: of the type the kind starts with
export function newPort(
  kind: SpecKind,
  list: PortList,
  name: string,
  services: readonly SpecServiceRow[],
): Record<string, unknown> {
  if (list === "calls" || list === "serves") {
    const row = services.find((s) => s.id === "std_srvs/srv/Trigger") ?? services[0];
    return { name, srv: row ? serviceRef(row) : { id: "std_srvs/srv/Trigger" } };
  }
  const first = (defaultSpecForKind(kind)[list] as { type?: unknown }[] | undefined)?.[0];
  const port: Record<string, unknown> = { name, type: first?.type ?? { id: "fw/float64" } };
  if (list === "resources") port.access = "read";
  if (list === "inputs") {
    if (kind.startsWith("bt_")) port.role = "latest";
    else if (kind === "algorithm" || kind === "device") port.role = "trigger";
    else if (kind === "fs_plugin") port.queue = { ...FIRST_QUEUE }; // it has to have one
  }
  return port;
}
// A service as a spec names it: a .srv by its ID, one of the project's own by its C++
export function serviceRef(row: SpecServiceRow): { id: string } | { cpp: string } {
  return row.id ? { id: row.id } : { cpp: row.cpp ?? "" };
}

export function switchSpecKind(
  current: Record<string, unknown>,
  newKind: SpecKind,
  schema: SpecSchema,
): Record<string, unknown> {
  const next = defaultSpecForKind(newKind);
  const ctx: SpecContext = { schema, kind: newKind, spec: current, derived: null };
  // Not what only the old kind's file says, nor what it began with
  const notKept = ["fw_spec", "kind", "file", "id", "namespace", "form", "handlers", "view", "on_error", "function"];
  const began = defaultSpecForKind(current.kind as SpecKind) ?? {};
  const from: Record<string, unknown> = { ...current, period: periodOf(current) };
  for (const [k, v] of Object.entries(from)) {
    if (notKept.includes(k) || v === undefined || v === "" || !kindApplies(schema, k, newKind)) continue;
    if (JSON.stringify(v) === JSON.stringify(began[k])) continue;
    if (k === "fields") {
      next.fields = fieldsForKind(newKind, v as Record<string, unknown>[]);
    } else if (k === "period" || k === "options") {
      next[k] = fitItem(ctx, k, v as Record<string, unknown>);
    } else if (k in PORT_LISTS) {
      // An empty list is no choice of the user's: the kind's first ports stay
      if (Array.isArray(v) && v.length > 0) {
        const object = PORT_LISTS[k as PortList];
        next[k] = v.map((p) => {
          const port = fitItem(ctx, object, p as Record<string, unknown>);
          return k === "inputs" && newKind === "fs_plugin" ? { queue: { ...FIRST_QUEUE }, ...port } : port;
        });
      }
    } else {
      next[k] = v;
    }
  }
  if (newKind === "ros_service_in") return withErrorFunction(next, true);
  return next;
}

// ---- The functions fw writes for a spec: named after it ----

function viewFunction(spec: Record<string, unknown>): string {
  return `${snakeCase(String(spec.name ?? ""))}_view`;
}
function errorFunction(spec: Record<string, unknown>): string {
  return `on_${snakeCase(String(spec.name ?? ""))}_error`;
}
// How a type leaves its box: as a .msg (wire, through its TypeAdapter), as what a tap records of it (view), or not.
// It is one of them: a type with a wire is recorded as that.
export type Leaves = "wire" | "view" | null;

export function leavesAs(spec: Record<string, unknown>): Leaves {
  return spec.wire ? "wire" : spec.view ? "view" : null;
}
export function withLeaves(spec: Record<string, unknown>, as: Leaves, msg: unknown): Record<string, unknown> {
  const { view, wire: _wire, adapter: _adapter, ...next } = spec;
  if (as === "wire") return { ...next, wire: msg };
  const fn = (view as { fn?: string } | undefined)?.fn ?? viewFunction(spec);
  return as === "view" ? { ...next, view: { msg, fn } } : next;
}
export function withErrorFunction(spec: Record<string, unknown>, on: boolean): Record<string, unknown> {
  const { on_error: _on_error, ...next } = spec;
  return on ? { ...next, on_error: errorFunction(spec) } : next;
}
export function withName(spec: Record<string, unknown>, name: string): Record<string, unknown> {
  const next: Record<string, unknown> = { ...spec, name };
  const view = spec.view as { fn?: string } | undefined;
  if (view && view.fn === viewFunction(spec)) next.view = { ...view, fn: viewFunction(next) };
  if (spec.on_error && spec.on_error === errorFunction(spec)) next.on_error = errorFunction(next);
  return next;
}

export function cloneJson<T>(v: T): T {
  return JSON.parse(JSON.stringify(v)) as T;
}

// ---- The spec as fw gets it ----

function isEmptyRecord(v: unknown): boolean {
  return (
    typeof v === "object" && v !== null && !Array.isArray(v) && Object.keys(v as Record<string, unknown>).length === 0
  );
}

// An empty list says something of its own: a struct with no field, and handlers without the open and close that fw adds
const EMPTY_MEANS = new Set(["fields", "values", "request", "response", "handlers"]);

export function cleanupSpecForSend(spec: Record<string, unknown>, schema: SpecSchema): Record<string, unknown> {
  const filtered = filterSpecBySchema(stripOriginKeys(spec), schema);
  const out: Record<string, unknown> = {};
  for (const [k, given] of Object.entries(filtered)) {
    const v = k === "groups" ? groupsInUse(spec) : given;
    if (v === undefined || v === null || v === false || v === "") continue;
    if (Array.isArray(v) && v.length === 0 && !EMPTY_MEANS.has(k)) continue;
    if (isEmptyRecord(v)) continue;
    out[k] = v;
  }
  out.name ??= "";
  out.fw_spec ??= SPEC_VERSION;
  return out;
}

// List manipulation helper for reordering pins / fields cleanly.
export function moveItem<T>(items: readonly T[], index: number, delta: -1 | 1): T[] {
  const target = index + delta;
  if (index < 0 || index >= items.length || target < 0 || target >= items.length) return [...items];
  const next = [...items];
  next.splice(target, 0, ...next.splice(index, 1));
  return next;
}

// Picks a fresh default name (e.g. in1, in2, out1, ...) not colliding with existing names.
export function nextPortName(prefix: string, existing: readonly string[]): string {
  const used = new Set(existing);
  if (!used.has(prefix)) return prefix;
  for (let i = 1; ; i++) {
    const candidate = `${prefix}${i}`;
    if (!used.has(candidate)) return candidate;
  }
}

// ---- Names ----

// PascalCase / camelCase -> snake_case (matches fw scaffold's header/config naming)
export function snakeCase(name: string): string {
  let out = "";
  for (let i = 0; i < name.length; i++) {
    const c = name[i]!,
      before = name[i - 1];
    if (c >= "A" && c <= "Z") {
      if (before !== undefined && before !== "_" && !(before >= "A" && before <= "Z")) out += "_";
      out += c.toLowerCase();
    } else {
      out += c;
    }
  }
  return out;
}

// Computes the type/service reference for backfilling a Symbol Editor pin after creating a type in the inline sub-view.
export function createdTypeRef(
  spec: Record<string, unknown>,
  packageName: string,
): { id?: string; cpp?: string } | null {
  const kind = String(spec.kind ?? "");
  const name = String(spec.name ?? "").trim();
  if (!name) return null;
  const ns = (typeof spec.namespace === "string" && spec.namespace.trim()) || packageName;
  if (kind === "type" || kind === "enum") {
    const id = typeof spec.id === "string" && spec.id.trim() ? spec.id.trim() : ns ? `${ns}/${name}` : name;
    return { id };
  }
  if (kind === "params" || kind === "hardware") {
    return { id: ns ? `${ns}::${name}` : name };
  }
  if (kind === "msg") {
    return { id: packageName ? `${packageName}/msg/${name}` : name };
  }
  if (kind === "service") {
    // Project service structs are referenced by C++ spelling `{ cpp: "pkg::ServiceName" }` (scaffold.cpp)
    return { cpp: ns ? `${ns}::${name}` : name };
  }
  return null;
}
