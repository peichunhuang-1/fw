// Pure spec editor data model and helpers shared between webview UI and Node unit tests.
// Zero Node or VS Code imports; imports only ./spec_protocol so folder architecture rules stay intact.
import { stripOriginKeys } from "./spec_edit_model";
import type { RobotHardwareCandidate, SchemaProperty, SpecKind, SpecProblem, SpecSchema } from "./spec_protocol";
import { filterSpecBySchema, SPEC_VERSION } from "./spec_protocol";

export const TYPE_EDITOR_KINDS: readonly SpecKind[] = [
  "type",
  "params",
  "hardware",
  "enum",
  "msg",
  "service",
  "file_validator",
] as const;

const FIELD_SCALAR_TYPES: readonly string[] = [
  "float64",
  "float32",
  "int32",
  "int64",
  "int16",
  "int8",
  "uint32",
  "uint64",
  "uint16",
  "uint8",
  "bool",
  "string",
] as const;

const MSG_SCALAR_TYPES: readonly string[] = [
  "float64",
  "float32",
  "int32",
  "int64",
  "int16",
  "int8",
  "uint32",
  "uint64",
  "uint16",
  "uint8",
  "bool",
  "byte",
  "char",
  "string",
  "wstring",
] as const;

export interface FieldKindCapabilities {
  readonly scalars: readonly string[];
  readonly listPresets: readonly string[];
  readonly allowCpp: boolean;
  readonly placeholder: string;
  readonly typeSource: "none" | "params_only" | "all";
  readonly defaultFieldEntry: (name: string) => Record<string, unknown>;
}

const DEFAULT_FIELD_CAPABILITIES: FieldKindCapabilities = {
  scalars: FIELD_SCALAR_TYPES,
  listPresets: [],
  allowCpp: true,
  placeholder: "float64, float64[3], pkg/Type[]",
  typeSource: "all",
  defaultFieldEntry: (name) => ({ name, type: "float64" }),
};

// Single declarative table for struct field type/entry capabilities per SpecKind.
// Field column visibility itself is driven by `$defs.field.properties[*]["x-fw-kinds"]` from `fw spec schema --json`.
const FIELD_KIND_CAPABILITIES: Partial<Record<SpecKind, FieldKindCapabilities>> = {
  msg: {
    scalars: MSG_SCALAR_TYPES,
    listPresets: [],
    allowCpp: false,
    placeholder: "float64, string<=32, geometry_msgs/Point[]",
    typeSource: "none",
    defaultFieldEntry: (name) => ({ name, type: "float64" }),
  },
  params: {
    scalars: FIELD_SCALAR_TYPES,
    listPresets: ["float64[]", "float64[3]", "int32[]", "string[]", "bool[]"],
    allowCpp: false,
    placeholder: "float64, float64[], float64[3], MySubParams",
    typeSource: "params_only",
    defaultFieldEntry: (name) => ({ name, type: "float64", default: 0 }),
  },
  hardware: {
    scalars: FIELD_SCALAR_TYPES,
    listPresets: ["float64[]", "float64[3]"],
    allowCpp: false,
    placeholder: "float64, float64[3], string, bool",
    typeSource: "none",
    defaultFieldEntry: (name) => ({ name, type: "float64", unit: "m" }),
  },
};

export function fieldKindCapabilities(kind?: SpecKind): FieldKindCapabilities {
  return (kind ? FIELD_KIND_CAPABILITIES[kind] : undefined) ?? DEFAULT_FIELD_CAPABILITIES;
}

/** Non-scalar type IDs allowed in the quick field-type picker for a given struct kind. */
export function fieldTypeCandidatesForKind(
  types: readonly { id: string; source: string; wire: string | null; enum: string[] | null }[],
  kind?: SpecKind,
): { label: string; ids: string[] } | null {
  const source = fieldKindCapabilities(kind).typeSource;
  if (source === "none") return null;
  if (source === "params_only") {
    // FW_PARAMS fields accept scalars, lists of them, or another FW_PARAMS struct (C++ name with no '/').
    const ids = types
      .filter((t) => t.source === "package" && !t.id.includes("/") && !t.enum && !t.wire)
      .slice(0, 60)
      .map((t) => t.id);
    return ids.length > 0 ? { label: "Params Structs", ids } : null;
  }
  const ids = types
    .filter((t) => t.source !== "fw")
    .slice(0, 60)
    .map((t) => t.id);
  return ids.length > 0 ? { label: "Project / ROS Types", ids } : null;
}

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

export function isCppExpr(v: unknown): v is { cpp: string } {
  return (
    typeof v === "object" && v !== null && !Array.isArray(v) && typeof (v as Record<string, unknown>).cpp === "string"
  );
}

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

// ---- JSON Schema introspection (for the property panel) ----

export type SchemaWidget =
  | "string"
  | "integer"
  | "number"
  | "boolean"
  | "enum"
  | "strings"
  | "duration"
  | "value"
  | "type"
  | "field_type"
  | "field_value"
  | "queue"
  | "period"
  | "options"
  | "hints"
  | "view"
  | "object"
  | "array"
  | "json";

export interface SchemaFieldDescriptor {
  name: string;
  prop: SchemaProperty;
  required: boolean;
  widget: SchemaWidget;
  clause: string;
  description: string;
  enumValues?: string[];
  refName?: string;
}

function refTarget(ref?: string): string | null {
  if (!ref) return null;
  const prefix = "#/$defs/";
  return ref.startsWith(prefix) ? ref.slice(prefix.length) : null;
}

function inferSchemaWidget(prop: SchemaProperty): SchemaWidget {
  const ref = refTarget(prop.$ref);
  if (ref) {
    if (
      ref === "duration" ||
      ref === "value" ||
      ref === "type" ||
      ref === "field_type" ||
      ref === "field_value" ||
      ref === "queue" ||
      ref === "period" ||
      ref === "options" ||
      ref === "hints" ||
      ref === "view"
    ) {
      return ref;
    }
    return "object";
  }
  if (Array.isArray(prop.enum) && prop.enum.length > 0) return "enum";
  if (prop.type === "boolean") return "boolean";
  if (prop.type === "integer") return "integer";
  if (prop.type === "number") return "number";
  if (prop.type === "string") return "string";
  if (prop.type === "array") {
    if (prop.items?.type === "string") return "strings";
    return "array";
  }
  if (prop.type === "object") return "object";
  return "json";
}

export function kindApplies(schema: SpecSchema, propName: string, kind: string): boolean {
  const prop = schema.$defs?.spec?.properties?.[propName];
  if (!prop) return false;
  const kinds = prop["x-fw-kinds"];
  if (!Array.isArray(kinds)) return true;
  return kinds.includes(kind);
}

export function schemaFieldsFor(schema: SpecSchema, objectName: string, kind?: string): SchemaFieldDescriptor[] {
  const obj = schema.$defs?.[objectName];
  if (!obj?.properties) return [];
  const req = new Set(obj.required ?? []);
  const out: SchemaFieldDescriptor[] = [];
  for (const [name, prop] of Object.entries(obj.properties)) {
    if (objectName === "spec" && name === "derived") continue;
    if (kind && Array.isArray(prop["x-fw-kinds"]) && !prop["x-fw-kinds"].includes(kind)) {
      continue;
    }
    out.push({
      name,
      prop,
      required: req.has(name),
      widget: inferSchemaWidget(prop),
      clause: prop["x-fw-clause"] ?? "",
      description: prop.description ?? "",
      enumValues: prop.enum,
      refName: refTarget(prop.$ref) ?? refTarget(prop.items?.$ref) ?? undefined,
    });
  }
  return out;
}

// Finds optional schema fields introduced by a newer minor fw_spec that the editor does not explicitly render.
export function unknownOptionalSchemaFields(
  schema: SpecSchema,
  objectName: string,
  knownKeys: ReadonlySet<string>,
  kind?: string,
): SchemaFieldDescriptor[] {
  return schemaFieldsFor(schema, objectName, kind).filter((f) => !knownKeys.has(f.name));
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
  | { kind: "handler"; index: number }
  | { kind: "field"; index: number }
  | { kind: "request"; index: number }
  | { kind: "response"; index: number }
  | { kind: "group"; index: number }
  | { kind: "constant"; index: number };

export function selectionFromPointer(ptr: string): SpecSelection {
  const segs = decodeJsonPointer(ptr);
  const idx = segs.length >= 2 && /^\d+$/.test(segs[1]) ? Number(segs[1]) : -1;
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
      case "handlers":
        return { kind: "handler", index: idx };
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

// ---- Default initial specs & kind switching ----

export function defaultSpecForKind(kind: SpecKind, packageName = ""): Record<string, unknown> {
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
      return { ...base, name: "MyServiceIn", srv: { id: "std_srvs/srv/Trigger" }, on_error: "on_my_service_error" };
    case "ros_service_out":
      return { ...base, name: "MyServiceOut", srv: { id: "std_srvs/srv/Trigger" } };
    case "params":
      return {
        ...base,
        name: "MyParams",
        ...(packageName ? { namespace: packageName } : {}),
        fields: [{ name: "gain", type: "float64", default: 1.0 }],
      };
    case "hardware":
      return {
        ...base,
        name: "MyHardware",
        ...(packageName ? { namespace: packageName } : {}),
        fields: [{ name: "wheel_radius", type: "float64", unit: "m" }],
      };
    case "type":
      return {
        ...base,
        name: "MyType",
        ...(packageName ? { namespace: packageName } : {}),
        fields: [{ name: "value", type: "float64" }],
      };
    case "enum":
      return {
        ...base,
        name: "MyEnum",
        ...(packageName ? { namespace: packageName } : {}),
        values: ["Idle", "Active"],
      };
    case "msg":
      return { ...base, name: "MyMsg", fields: [{ name: "value", type: "float64" }] };
    case "service":
      return {
        ...base,
        name: "MyService",
        ...(packageName ? { namespace: packageName } : {}),
        request: [{ name: "value", type: "float64" }],
        response: [{ name: "ok", type: "bool" }],
      };
    case "file_validator":
      return { ...base, name: "my_format", function: "validate_my_format" };
  }
}

function sanitizeFieldsForKind(rawFields: unknown, targetKind: SpecKind): Record<string, unknown>[] | null {
  if (!Array.isArray(rawFields) || rawFields.length === 0) return null;
  if (targetKind === "msg") return null; // rosidl .msg uses its own type syntax; start fresh from defaults
  const allowed: Record<string, Set<string>> = {
    params: new Set(["name", "type", "default", "min", "max", "unit", "desc", "key", "group"]),
    hardware: new Set(["name", "type", "unit"]),
    type: new Set(["name", "type", "init"]),
    service: new Set(["name", "type", "init"]),
  };
  const keep = allowed[targetKind];
  if (!keep) return null;
  const allowCpp = fieldKindCapabilities(targetKind).allowCpp;
  return (rawFields as Record<string, unknown>[]).map((f) => {
    const out: Record<string, unknown> = {};
    for (const [fk, fv] of Object.entries(f)) {
      if (keep.has(fk) && fv !== undefined) out[fk] = fv;
    }
    if (!allowCpp && typeof out.type === "object" && out.type !== null && !Array.isArray(out.type)) {
      const id = (out.type as { id?: unknown }).id;
      out.type = typeof id === "string" && id.trim() ? id.trim() : "float64";
    }
    if (targetKind === "hardware" && !out.unit && typeof out.type === "string" && /^(float|int|uint)/.test(out.type)) {
      out.unit = "1";
    }
    return out;
  });
}

export function switchSpecKind(
  current: Record<string, unknown>,
  newKind: SpecKind,
  schema: SpecSchema,
  packageName = "",
): Record<string, unknown> {
  const defaults = defaultSpecForKind(newKind, packageName);
  const next: Record<string, unknown> = { ...defaults };
  const props = schema.$defs?.spec?.properties ?? {};
  // Keep user-entered compatible fields (except kind and stale handlers/form/file/id)
  for (const [k, v] of Object.entries(current)) {
    if (k === "kind" || k === "fw_spec" || k === "derived" || k === "handlers" || k === "file" || k === "id") continue;
    const def = props[k];
    if (!def) continue;
    const kinds = def["x-fw-kinds"];
    if (Array.isArray(kinds) && !kinds.includes(newKind)) continue;
    if (k === "inputs" || k === "outputs") {
      // Preserve non-empty ports, otherwise keep kind's starter ports (e.g. ros_input/ros_output)
      if (Array.isArray(v) && v.length > 0) next[k] = v;
    } else if (k === "fields") {
      const cleaned = sanitizeFieldsForKind(v, newKind);
      if (cleaned) next.fields = cleaned;
    } else if (v !== undefined && v !== "") {
      next[k] = v;
    }
  }
  next.fw_spec = SPEC_VERSION;
  next.kind = newKind;
  return next;
}

// ---- Handler Matrix helpers (zero semantic rules; purely mutates handler entries per derived.matrix) ----

export interface SpecUseItem {
  port: string;
  optional?: boolean;
}

export interface SpecHandlerItem {
  kind: string;
  method?: string;
  triggers?: string[];
  period?: unknown;
  catchup?: boolean;
  timeout?: unknown;
  uses?: SpecUseItem[];
  emits?: string[];
  max_wait?: unknown;
  call?: string;
  serve?: string;
  [k: string]: unknown;
}

export function cloneJson<T>(v: T): T {
  return JSON.parse(JSON.stringify(v)) as T;
}

export function materializeHandlers(
  spec: Record<string, unknown>,
  checkedSpec: Record<string, unknown> | null,
): SpecHandlerItem[] {
  if (Array.isArray(spec.handlers)) return cloneJson(spec.handlers as SpecHandlerItem[]);
  if (checkedSpec && Array.isArray(checkedSpec.handlers)) return cloneJson(checkedSpec.handlers as SpecHandlerItem[]);
  return [];
}

export function handlerUsesPort(h: SpecHandlerItem, port: string): { used: boolean; optional: boolean } {
  const uses = Array.isArray(h.uses) ? h.uses : [];
  const found = uses.find((u) => u.port === port);
  return { used: Boolean(found), optional: Boolean(found?.optional) };
}

export function handlerEmitsPort(h: SpecHandlerItem, port: string): boolean {
  return Array.isArray(h.emits) && h.emits.includes(port);
}

export function toggleHandlerMatrix(
  handlers: readonly SpecHandlerItem[],
  handlerIndex: number,
  portName: string,
  capability: "uses" | "optional" | "emits",
): SpecHandlerItem[] {
  const next = cloneJson(handlers) as SpecHandlerItem[];
  const h = next[handlerIndex];
  if (!h) return next;
  if (capability === "emits") {
    const emits = Array.isArray(h.emits) ? [...h.emits] : [];
    const idx = emits.indexOf(portName);
    if (idx >= 0) emits.splice(idx, 1);
    else emits.push(portName);
    if (emits.length > 0) h.emits = emits;
    else delete h.emits;
    return next;
  }
  const uses = Array.isArray(h.uses) ? [...h.uses] : [];
  const idx = uses.findIndex((u) => u.port === portName);
  if (capability === "uses") {
    if (idx >= 0) uses.splice(idx, 1);
    else uses.push({ port: portName });
  } else {
    // capability === "optional"
    if (idx >= 0) {
      if (uses[idx].optional) delete uses[idx].optional;
      else uses[idx] = { port: portName, optional: true };
    } else {
      uses.push({ port: portName, optional: true });
    }
  }
  if (uses.length > 0) h.uses = uses;
  else delete h.uses;
  return next;
}

// ---- Spec cleanup before sending to `fw spec check` / `fw scaffold --spec` ----

function isEmptyRecord(v: unknown): boolean {
  return (
    typeof v === "object" && v !== null && !Array.isArray(v) && Object.keys(v as Record<string, unknown>).length === 0
  );
}

export function cleanupSpecForSend(spec: Record<string, unknown>, schema: SpecSchema): Record<string, unknown> {
  const filtered = filterSpecBySchema(stripOriginKeys(spec), schema);
  const out: Record<string, unknown> = {};
  for (const [k, v] of Object.entries(filtered)) {
    if (v === undefined || v === null) continue;
    if (k === "file" && v === "") continue;
    if (k === "namespace" && v === "") continue;
    if (k === "id" && v === "") continue;
    if (k === "on_error" && v === "") continue;
    if (k === "prefix" && v === "") continue;
    if (k === "one_instance" && v === false) continue;
    if (k === "cow" && v === false) continue;
    if (k === "store" && v === false) continue;
    if (k === "adapter" && v === false) continue;
    if (k === "tile" && v === "") continue;
    if (Array.isArray(v) && v.length === 0 && k !== "fields" && k !== "values" && k !== "request" && k !== "response") {
      continue;
    }
    if (isEmptyRecord(v)) continue;
    out[k] = v;
  }
  if (!out.fw_spec) out.fw_spec = SPEC_VERSION;
  return out;
}

// List manipulation helper for reordering pins / fields cleanly.
export function moveItem<T>(items: readonly T[], index: number, delta: -1 | 1): T[] {
  const target = index + delta;
  if (index < 0 || index >= items.length || target < 0 || target >= items.length) return [...items];
  const next = [...items];
  const [item] = next.splice(index, 1);
  next.splice(target, 0, item);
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

// ---- 2a.4 Type Editor helpers ----

// PascalCase / camelCase -> snake_case (matches fw scaffold's header/config naming)
export function snakeCase(name: string): string {
  let out = "";
  for (let i = 0; i < name.length; i++) {
    const c = name[i];
    if (c >= "A" && c <= "Z") {
      if (i > 0 && name[i - 1] !== "_" && !(name[i - 1] >= "A" && name[i - 1] <= "Z")) out += "_";
      out += c.toLowerCase();
    } else {
      out += c;
    }
  }
  return out;
}

// Converts a robot.yaml hardware entry (including numeric lists like `[0.1, 0.2]`) into a FW_HARDWARE spec field.
export function hardwareFieldFromRobotEntry(entry: RobotHardwareCandidate): Record<string, unknown> {
  const raw = entry.value.trim();
  const unit = entry.unit?.trim() || "";
  const isList = entry.isList || (raw.startsWith("[") && raw.endsWith("]"));
  if (isList) {
    const inner = raw.startsWith("[") && raw.endsWith("]") ? raw.slice(1, -1).trim() : "";
    const parts = inner
      ? inner
          .split(",")
          .map((p) => p.trim())
          .filter(Boolean)
      : [];
    const allBool = parts.length > 0 && parts.every((p) => p === "true" || p === "false");
    const allNum = parts.length === 0 || parts.every((p) => /^-?(0|[1-9]\d*)(\.\d+)?([eE][+-]?\d+)?$/.test(p));
    if (allBool) return { name: entry.key, type: "bool[]" };
    if (allNum || unit) return { name: entry.key, type: "float64[]", unit: unit || "1" };
    return { name: entry.key, type: "string[]" };
  }
  if (unit) return { name: entry.key, type: "float64", unit };
  if (raw === "true" || raw === "false") return { name: entry.key, type: "bool" };
  if (/^-?(0|[1-9]\d*)(\.\d+)?([eE][+-]?\d+)?$/.test(raw)) return { name: entry.key, type: "float64", unit: "1" };
  return { name: entry.key, type: "string" };
}

// Parses a field_value string: scalar literal (bool/number/string) OR JSON array literal (`[1, 0, 0]`).
export function parseFieldValueInput(raw: string): unknown {
  const trimmed = raw.trim();
  if (!trimmed) return undefined;
  if (trimmed === "true") return true;
  if (trimmed === "false") return false;
  if (/^-?(0|[1-9]\d*)(\.\d+)?([eE][+-]?\d+)?$/.test(trimmed)) return Number(trimmed);
  if (trimmed.startsWith("[") && trimmed.endsWith("]")) {
    try {
      const parsed = JSON.parse(trimmed);
      if (Array.isArray(parsed)) return parsed;
    } catch {
      // fall through as raw string while editing
    }
  }
  return raw;
}

export function formatFieldValueInput(value: unknown): string {
  if (value === undefined || value === null) return "";
  if (isCppExpr(value)) return value.cpp;
  if (Array.isArray(value)) return JSON.stringify(value);
  return String(value);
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
