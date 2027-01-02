// A struct's fields: the type of one taken apart for its menus (what it is of, and whether it is one, a list or an array
// of it), what follows from a change of it, their values as text, and the groups of a FW_PARAMS (no React, no VS Code
// imports)
import type { RobotHardwareCandidate, SpecKind, SpecSchema, SpecTypeRow } from "./spec_protocol";
import { schemaFieldsFor } from "./spec_schema";

type Field = Record<string, unknown>;

export type FieldShape = "one" | "list" | "array" | "bounded";

export interface FieldTypeParts {
  base: string; // float64, string, a type ID; in a .msg <package>/<Name> or <Name>
  limit?: number; // a .msg's string<=limit
  shape: FieldShape;
  size?: number; // of an array, or at most (bounded)
}

export function parseFieldType(text: string): FieldTypeParts | null {
  const m = /^([A-Za-z_][\w/:]*)(?:<=(\d+))?(?:\[(<=)?(\d*)\])?$/.exec(text.trim());
  if (!m) return null;
  const [all, base, limit, bounded, size] = m;
  const shape = !all.endsWith("]") ? "one" : bounded ? "bounded" : size ? "array" : "list";
  if (shape === "bounded" && !size) return null;
  return { base: base!, ...(limit ? { limit: Number(limit) } : {}), shape, ...(size ? { size: Number(size) } : {}) };
}

export function formatFieldType({ base, limit, shape, size }: FieldTypeParts): string {
  const n = size && size > 0 ? size : 1;
  const tail = shape === "list" ? "[]" : shape === "array" ? `[${n}]` : shape === "bounded" ? `[<=${n}]` : "";
  return `${base}${limit ? `<=${limit}` : ""}${tail}`;
}

const NUMBERS = [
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
] as const;
const PLAIN = [...NUMBERS, "bool", "string"];
const ROSIDL = [...NUMBERS, "bool", "byte", "char", "string", "wstring"];

export function isNumber(base: string): boolean {
  return (NUMBERS as readonly string[]).includes(base);
}

export interface FieldTypeGroup {
  label: string;
  bases: { base: string; row?: SpecTypeRow }[];
}

// The bases a field of this kind of struct can have. A .msg names a message its own way, and one of its own package by
// its name alone.
export function fieldTypeGroups(kind: SpecKind, types: readonly SpecTypeRow[], packageName: string): FieldTypeGroup[] {
  const plain = { label: "Values", bases: (kind === "msg" ? ROSIDL : PLAIN).map((base) => ({ base })) };
  const taken = types.filter((t) =>
    kind === "params"
      ? t.tag === "params"
      : kind === "msg"
        ? t.source === "ros"
        : kind === "hardware"
          ? false
          : t.source !== "fw",
  );
  const groups = new Map<string, FieldTypeGroup["bases"]>();
  for (const row of taken) {
    const base = kind === "msg" ? messageBase(row.id, packageName) : row.id;
    const list = groups.get(row.group) ?? [];
    list.push({ base, row });
    groups.set(row.group, list);
  }
  return [plain, ...[...groups].map(([label, bases]) => ({ label, bases }))];
}
function messageBase(id: string, packageName: string): string {
  const [pkg, , name] = id.split("/");
  if (name === undefined) return id; // not <pkg>/msg/<Name>
  return pkg === packageName ? name : `${pkg}/${name}`;
}

export function fieldShapes(kind: SpecKind, base: string): FieldShape[] {
  if (kind === "msg") return ["one", "list", "array", "bounded"];
  if (kind === "hardware") return isNumber(base) ? ["one", "list", "array"] : ["one"];
  if (kind === "params") return PLAIN.includes(base) ? ["one", "list", "array"] : ["one"];
  return ["one", "list", "array"];
}

// ---- Values as text ----

export function isCppExpr(v: unknown): v is { cpp: string } {
  return (
    typeof v === "object" && v !== null && !Array.isArray(v) && typeof (v as Record<string, unknown>).cpp === "string"
  );
}

const NUMBER = /^-?(0|[1-9]\d*)(\.\d+)?([eE][+-]?\d+)?$/;

// A value as it is typed: a string field's text as it is; else a number, true or false, or a JSON array
export function parseFieldValue(raw: string, type?: unknown): unknown {
  if (type === "string") return raw || undefined;
  const text = raw.trim();
  if (!text) return undefined;
  if (text === "true" || text === "false") return text === "true";
  if (NUMBER.test(text)) return Number(text);
  if (text.startsWith("[") && text.endsWith("]")) {
    try {
      return JSON.parse(text);
    } catch {
      // not whole yet: it is text until it is
    }
  }
  return raw;
}

export function formatFieldValue(value: unknown): string {
  if (value === undefined || value === null) return "";
  if (isCppExpr(value)) return value.cpp;
  return Array.isArray(value) ? JSON.stringify(value) : String(value);
}

// ---- Fields ----

export function newField(kind: SpecKind, name: string): Field {
  if (kind === "params") return { name, type: "float64", default: 0 };
  if (kind === "hardware") return { name, type: "float64", unit: "m" };
  return { name, type: "float64" };
}

// A type as a file has it is {id, cpp}
function typeText(field: Field): string {
  const type = field.type as { id?: string } | string | undefined;
  return typeof type === "string" ? type : (type?.id ?? "");
}
function partsOf(field: Field): FieldTypeParts | null {
  return parseFieldType(typeText(field));
}
export function fieldIsNumber(field: Field): boolean {
  return isNumber(partsOf(field)?.base ?? "");
}

// Whether a literal can be a value of the type; C++ is for the build to say
function fits(value: unknown, { base, shape }: FieldTypeParts): boolean {
  if (typeof value === "object" && value !== null && !Array.isArray(value)) return true;
  if (shape !== "one") return Array.isArray(value);
  if (isNumber(base)) return typeof value === "number";
  return base === "bool" ? typeof value === "boolean" : base === "string" && typeof value === "string";
}

// A field after its type has changed: what only a number has, and a value the new type cannot have, go with the old one
export function fitField(kind: SpecKind, field: Field): Field {
  const parts = partsOf(field);
  if (!parts) return field;
  const out = { ...field };
  const number = isNumber(parts.base);
  if (!number) for (const key of ["min", "max", "unit"]) delete out[key];
  if (number && kind === "hardware") out.unit ??= "1";
  for (const key of ["default", "init"]) {
    if (out[key] === undefined || fits(out[key], parts)) continue;
    if (key === "default" && parts.shape === "one" && (number || parts.base === "bool")) out[key] = number ? 0 : false;
    else delete out[key];
  }
  return out;
}

// The fields of a struct that has become one of another kind: each keeps what a field of that kind can have. Its first
// value is a FW_PARAMS' default, and a type's init.
export function fieldsForKind(schema: SpecSchema, kind: SpecKind, fields: readonly Field[]): Field[] {
  const keys = schemaFieldsFor(schema, "field", kind).flatMap(({ name }) => (/^(name|type)$/.test(name) ? [] : [name]));
  return fields.map((f) => {
    const parts = partsOf(f);
    const known = parts && (kind === "msg" ? ROSIDL : PLAIN).includes(parts.base);
    const kept = (kind === "type" && f.type) || (known && fieldShapes(kind, parts.base).includes(parts.shape));
    const first = kept ? (f.default ?? f.init) : undefined;
    const has: Field = { ...f, default: first, init: first };
    const out: Field = { name: f.name, type: !kept ? "float64" : kind === "type" ? f.type : typeText(f) };
    for (const key of keys) if (has[key] !== undefined) out[key] = has[key];
    return fitField(kind, out);
  });
}

// ---- The groups of a FW_PARAMS: its fields name them, and groups has what is said of each ----

function listOf(spec: Field, key: string): Field[] {
  return Array.isArray(spec[key]) ? (spec[key] as Field[]) : [];
}
export function groupsOf(spec: Field): Field[] {
  const said = listOf(spec, "groups");
  const named = listOf(spec, "fields").map((f) => f.group);
  const only = [...new Set(named)].filter((n) => typeof n === "string" && n && !said.some((g) => g.name === n));
  return [...said, ...only.map((name) => ({ name }))];
}
// fw writes a group with its fields: one that no field is in yet is not there for it
export function groupsInUse(spec: Field): Field[] {
  const used = new Set(listOf(spec, "fields").map((f) => f.group));
  return listOf(spec, "groups").filter((g) => used.has(g.name));
}
export function changeGroup(spec: Field, name: string, change: (g: Field) => Field): Field {
  return { ...spec, groups: groupsOf(spec).map((g) => (g.name === name ? change(g) : g)) };
}
// A group's new name, or its end (to: undefined), in its fields too
export function renameGroup(spec: Field, from: string, to: string | undefined): Field {
  return {
    ...spec,
    groups: groupsOf(spec).flatMap((g) => (g.name !== from ? [g] : to ? [{ ...g, name: to }] : [])),
    fields: listOf(spec, "fields").map((f) => {
      if (f.group !== from) return f;
      const { group: _group, ...rest } = f;
      return to ? { ...rest, group: to } : rest;
    }),
  };
}

// ---- robot.yaml's hardware values as fields ----

// null: FW_HARDWARE has no list of bools or strings
export function hardwareFieldFromRobotEntry(entry: RobotHardwareCandidate): Field | null {
  const raw = entry.value.trim();
  const unit = entry.unit?.trim() || "";
  if (entry.isList || (raw.startsWith("[") && raw.endsWith("]"))) {
    const items = raw
      .replace(/^\[|\]$/g, "")
      .split(",")
      .map((x) => x.trim())
      .filter(Boolean);
    return unit || items.every((x) => NUMBER.test(x))
      ? { name: entry.key, type: "float64[]", unit: unit || "1" }
      : null;
  }
  if (unit || NUMBER.test(raw)) return { name: entry.key, type: "float64", unit: unit || "1" };
  return { name: entry.key, type: raw === "true" || raw === "false" ? "bool" : "string" };
}
