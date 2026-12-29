// fw's schema (fw spec schema --json), as the editor's panels read it: the keys of each object, and what fw takes where
// (x-fw-kinds, x-fw-when, x-fw-values, x-fw-types). The editor offers that and nothing else, and has no rule of its own:
// fw spec check judges. No React, no VS Code imports.
import type {
  SchemaProperty,
  SchemaValue,
  SchemaWhen,
  SpecDerived,
  SpecKind,
  SpecSchema,
  SpecServiceRow,
  SpecTypeRow,
} from "./spec_protocol";

type Item = Record<string, unknown>;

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

export interface SchemaChoice {
  value: string;
  description: string;
}

export interface SchemaFieldDescriptor {
  name: string;
  prop: SchemaProperty;
  required: boolean;
  widget: SchemaWidget;
  clause: string;
  description: string;
  refName?: string;
  choices?: SchemaChoice[]; // of an enum: those that can be chosen there
  takes?: string[]; // the types it takes, as x-fw-types says them; none: any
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

function forKind(note: SchemaProperty | SchemaValue | undefined, kind: string): boolean {
  const kinds = note?.["x-fw-kinds"];
  return !Array.isArray(kinds) || kinds.includes(kind);
}

export function kindApplies(schema: SpecSchema, propName: string, kind: string): boolean {
  const prop = schema.$defs?.spec?.properties?.[propName];
  return prop ? forKind(prop, kind) : false;
}

export function schemaFieldsFor(schema: SpecSchema, objectName: string, kind?: string): SchemaFieldDescriptor[] {
  const obj = schema.$defs?.[objectName];
  if (!obj?.properties) return [];
  const req = new Set(obj.required ?? []);
  const out: SchemaFieldDescriptor[] = [];
  for (const [name, prop] of Object.entries(obj.properties)) {
    if (objectName === "spec" && name === "derived") continue;
    if (kind && !forKind(prop, kind)) continue;
    out.push({
      name,
      prop,
      required: req.has(name),
      widget: inferSchemaWidget(prop),
      clause: prop["x-fw-clause"] ?? "",
      description: prop.description ?? "",
      refName: refTarget(prop.$ref) ?? refTarget(prop.items?.$ref) ?? undefined,
    });
  }
  return out;
}

// What a value of an enum means, in a few words
export function valueNote(schema: SpecSchema, object: string, key: string, value: string): string {
  return schema.$defs?.[object]?.properties?.[key]?.["x-fw-values"]?.[value]?.description ?? "";
}
export function kindNote(schema: SpecSchema, kind: string): string {
  return valueNote(schema, "spec", "kind", kind);
}

export function handlerKinds(schema: SpecSchema, kind: string): string[] {
  const prop = schema.$defs?.handler?.properties?.kind;
  return (prop?.enum ?? []).filter((v) => forKind(prop?.["x-fw-values"]?.[v], kind));
}

// ---- What applies to an item ----

export interface SpecContext {
  schema: SpecSchema;
  kind: string;
  spec: Item;
  derived: SpecDerived | null; // of fw's last answer that had one
}

function valuesAt(from: unknown, path: readonly string[]): unknown[] {
  const [key, ...rest] = path;
  if (key === undefined) return [from];
  if (key === "*") return Array.isArray(from) ? from.flatMap((x) => valuesAt(x, rest)) : [];
  return from && typeof from === "object" ? valuesAt((from as Item)[key], rest) : [undefined];
}

// Whether an x-fw-when holds. A condition on a key that the kind does not have asks nothing of it. itemOnly: what
// depends on the rest of the spec counts as holding.
function holds(ctx: SpecContext, object: string, item: Item, when: SchemaWhen | undefined, itemOnly = false): boolean {
  return Object.entries(when ?? {}).every(([path, want]) => {
    const keys = path.split("/").filter(Boolean);
    const ofSpec = path.startsWith("/");
    const first = keys[0];
    const prop = first === undefined ? undefined : ctx.schema.$defs[object]?.properties?.[first];
    if (ofSpec ? itemOnly : !forKind(prop, ctx.kind)) return true;
    const found = valuesAt(ofSpec ? { ...ctx.spec, derived: ctx.derived } : item, keys);
    return Array.isArray(want) ? found.some((v) => want.includes(v)) : !found.some((v) => want.not.includes(v));
  });
}

function choicesOf(ctx: SpecContext, object: string, item: Item, prop: SchemaProperty): SchemaChoice[] {
  const notes = prop["x-fw-values"] ?? {};
  return (prop.enum ?? [])
    .filter((v) => forKind(notes[v], ctx.kind) && holds(ctx, object, item, notes[v]?.["x-fw-when"]))
    .map((value) => ({ value, description: notes[value]?.description ?? "" }));
}

// The keys of an item to show: those that apply to it, and any that has a value (fw says what is wrong with it), each
// with the choices and the types it takes
export function itemFields(ctx: SpecContext, object: string, item: Item): SchemaFieldDescriptor[] {
  return schemaFieldsFor(ctx.schema, object, ctx.kind)
    .filter((f) => item[f.name] !== undefined || holds(ctx, object, item, f.prop["x-fw-when"]))
    .map((f) => {
      const choices = f.prop.enum && choicesOf(ctx, object, item, f.prop);
      const now = item[f.name];
      if (choices && typeof now === "string" && now && !choices.some((c) => c.value === now))
        choices.push({ value: now, description: "" });
      const types = f.prop["x-fw-types"];
      return { ...f, choices, takes: types?.[ctx.kind] ?? types?.["*"] };
    });
}

// An item after one of its keys has changed: a choice that can no longer be made gives way to the first that can, and
// the keys that do not apply any more go. What depends on the rest of the spec is left for fw to say.
export function fitItem(ctx: SpecContext, object: string, item: Item): Item {
  const out = { ...item };
  const props = Object.entries(ctx.schema.$defs[object]?.properties ?? {}).filter(([k]) => out[k] !== undefined);
  for (const [name, prop] of props) {
    if (!forKind(prop, ctx.kind)) delete out[name];
    else if (prop.enum) {
      const choices = choicesOf(ctx, object, out, prop);
      const [fallback] = choices;
      if (fallback && !choices.some((c) => c.value === out[name])) out[name] = fallback.value;
    }
  }
  for (const [name, prop] of props) if (!holds(ctx, object, out, prop["x-fw-when"], true)) delete out[name];
  return out;
}

// A copy with the key set, or without it when there is no value
export function withKey<T extends Item>(item: T, key: string, value: unknown): T {
  const next = { ...item, [key]: value };
  if (value === undefined) delete next[key];
  return next;
}

// ---- The types a key takes: x-fw-types' message, wire, params, or IDs ----

export function typesTaken(types: readonly SpecTypeRow[], takes: readonly string[] | undefined): SpecTypeRow[] {
  if (!takes) return [...types];
  return types.filter(
    (t) =>
      takes.includes(t.id) ||
      (takes.includes("message") && t.source === "ros") ||
      (takes.includes("wire") && Boolean(t.wire)) ||
      (takes.includes("params") && t.tag === "params"),
  );
}

// The kinds of type that can be made for a key: the first is what it is most often. None: fw does not write a .srv.
export function kindsToMake(takes: readonly string[] | undefined): SpecKind[] {
  if (!takes) return ["type", "enum", "params", "hardware", "msg"];
  if (takes.includes("wire")) return ["msg", "type"];
  if (takes.includes("params")) return ["params"];
  return takes.includes("service") ? ["service"] : [];
}

// fw includes a type's header to use it: one that a package declares in a .cpp has none
export const canInclude = (t: SpecTypeRow): boolean => t.source !== "package" || Boolean(t.header);

// The project's own first: those are what a menu is most often opened for
export function ownFirst<T extends { group: string }>(rows: readonly T[], packageName: string): T[] {
  const own = (r: T) => r.group === packageName || r.group === `${packageName} (not built)`;
  return [...rows.filter(own), ...rows.filter((r) => !own(r))];
}

// srv: a .srv, which has an ID; service: the project's own too
export function servicesTaken(
  services: readonly SpecServiceRow[],
  takes: readonly string[] | undefined,
): SpecServiceRow[] {
  return takes?.includes("srv") ? services.filter((s) => s.id) : [...services];
}
