// The change of the kind of a spec that is in no file yet (no React, no VS Code imports). What the user has given goes
// along as the new kind can have it. What that cannot have stays beside the spec, under a key that fw does not get
// (filterSpecBySchema), and is in it again once its kind can have it.
import { FIRST_QUEUE } from "./queues";
import { fieldsForKind } from "./spec_fields";
import { fitHandlers, periodOf, withPeriod } from "./spec_handlers";
import type { PortList } from "./spec_model";
import { defaultSpecForKind, PORT_LISTS, withErrorFunction, withName } from "./spec_model";
import type { SpecKind, SpecSchema } from "./spec_protocol";
import type { SpecContext } from "./spec_schema";
import { fitItem, kindApplies } from "./spec_schema";

type Spec = Record<string, unknown>;

const BEFORE = "__fwBefore";
interface Before {
  given: Spec; // all that the user has given, whatever the kind it was for
  made: Spec; // the spec as the last change of kind left it
  own: Record<string, Spec>; // by kind: what only a spec of that kind says
}
// What one kind says is not another's: its handlers, its functions, where its file is
const OWN = ["file", "id", "namespace", "form", "handlers", "view", "on_error", "function"];

function without(spec: Spec, keys: readonly string[]): Spec {
  return Object.fromEntries(Object.entries(spec).filter(([key]) => !keys.includes(key)));
}
function isObject(v: unknown): v is Spec {
  return typeof v === "object" && v !== null && !Array.isArray(v);
}
function isNamed(v: unknown): v is Spec[] {
  return Array.isArray(v) && v.every((x) => isObject(x) && typeof x.name === "string");
}
function byName(list: unknown, name: unknown): Spec | undefined {
  return isNamed(list) ? list.find((x) => x.name === name) : undefined;
}

// What a spec says, in one way for every kind: its period also where a handler has it, and a member's first value
// (default in a FW_PARAMS, init in a type)
function said(spec: Spec): Spec {
  const out = { ...without(spec, ["fw_spec", "kind", BEFORE, ...OWN]), period: periodOf(spec) } as Spec;
  if (isNamed(spec.fields))
    out.fields = spec.fields.map(({ init, ...f }) => (init === undefined ? f : { ...f, default: init }));
  return out;
}

// What was given, with what has changed since a change of kind: made, and now as it is
function since(given: unknown, made: unknown, now: unknown): unknown {
  if (JSON.stringify(made) === JSON.stringify(now)) return given;
  if (isNamed(now) && isNamed(made))
    return now.map((x) => {
      const was = byName(given, x.name);
      return was ? since(was, byName(made, x.name), x) : x;
    });
  if (!isObject(now) || !isObject(made)) return now;
  const was = isObject(given) ? given : {};
  const keys = [...new Set([...Object.keys(was), ...Object.keys(now)])];
  return Object.fromEntries(
    keys.flatMap((key) => {
      const value = since(was[key], made[key], now[key]);
      return value === undefined ? [] : [[key, value]];
    }),
  );
}

// A spec of the kind: what it begins with, and of what was given all that it can have
function asKind(given: Spec, kind: SpecKind, schema: SpecSchema): Spec {
  const out = defaultSpecForKind(kind);
  const ctx: SpecContext = { schema, kind, spec: given, derived: null };
  for (const [key, v] of Object.entries(given)) {
    if (v === "" || !kindApplies(schema, key, kind)) continue;
    if (key === "fields") out.fields = fieldsForKind(schema, kind, v as Spec[]);
    else if (key === "period" || key === "options") out[key] = fitItem(ctx, key, v as Spec);
    else if (!(key in PORT_LISTS)) out[key] = v;
    else if ((v as Spec[]).length > 0)
      // An empty list is no choice of the user's: the kind's first ports stay
      out[key] = (v as Spec[]).map((port) => {
        const fit = fitItem(ctx, PORT_LISTS[key as PortList], port);
        return key === "inputs" && kind === "fs_plugin" ? { queue: { ...FIRST_QUEUE }, ...fit } : fit;
      });
  }
  return out;
}

// With what it said of its own when it was of this kind last
function withOwn(spec: Spec, own: Spec | undefined): Spec {
  if (!own) return spec.kind === "ros_service_in" ? withErrorFunction(spec, true) : spec;
  // Under the name it had then, which the functions fw writes follow
  const { period, ...back } = withName({ ...without(spec, OWN), ...own }, String(spec.name));
  return fitHandlers(withPeriod(back, period as Spec | undefined));
}

export function switchSpecKind(spec: Spec, kind: SpecKind, schema: SpecSchema): Spec {
  const first: Before = { given: {}, made: defaultSpecForKind(spec.kind as SpecKind) ?? {}, own: {} };
  const before = (spec[BEFORE] as Before | undefined) ?? first;
  const given = since(before.given, said(before.made), said(spec)) as Spec;
  const ownNow = Object.fromEntries(Object.entries(spec).filter(([key]) => key === "name" || OWN.includes(key)));
  const own = { ...before.own, [String(spec.kind)]: ownNow };
  const made = withOwn(asKind(given, kind, schema), own[kind]);
  return { ...made, [BEFORE]: { given, made, own } satisfies Before };
}

// Once it is in a file it is of its kind: what another could have is no part of it
export function forgetKinds(spec: Spec): Spec {
  return spec[BEFORE] ? without(spec, [BEFORE]) : spec;
}

// ---- What the kind cannot have, in words ----

// A list by its names, a type by its ID; "" for what has no short form
function inWords(v: unknown): string {
  if (isNamed(v)) return v.map((x) => x.name).join(", ");
  if (Array.isArray(v)) return v.join(", ");
  const text = isObject(v) ? (v.id ?? v.cpp) : v;
  return typeof text === "string" ? text : "";
}

// Of a port or a member: what it is without, and what is another now
function partsLeft(item: Spec, now: Spec): string[] {
  return Object.entries(item).flatMap(([key, v]) => {
    const is = now[key];
    const word = key === "default" ? "first value" : key;
    if (is === undefined) return v === "trigger" ? [] : [word]; // the role of an input that says none
    return inWords(v) === inWords(is) ? [] : [`${word} ${inWords(v)} (now ${inWords(is)})`];
  });
}

// What was given that the spec's kind cannot have, a line for each thing, with the names of what had it
export function leftByKind(spec: Spec): string[] {
  const before = spec[BEFORE] as Before | undefined;
  if (!before) return [];
  const made = said(before.made);
  const whole: string[] = [];
  const parts = new Map<string, string[]>();
  const part = (what: string, of: string) => parts.set(what, [...(parts.get(what) ?? []), of]);
  for (const [key, v] of Object.entries(before.given)) {
    const now = made[key];
    if (now === undefined) {
      if (!Array.isArray(v) || v.length > 0) whole.push([key, inWords(v)].filter(Boolean).join(": "));
    } else if (isNamed(v)) {
      for (const x of v) for (const what of partsLeft(x, byName(now, x.name) ?? {})) part(what, String(x.name));
    } else if (isObject(v) && isObject(now)) {
      for (const k of Object.keys(v)) if (!(k in now)) part(key, k);
    }
  }
  for (const [kind, { handlers }] of Object.entries(before.own))
    if (kind !== spec.kind && Array.isArray(handlers) && handlers.length > 0) whole.push(`${kind}'s handlers`);
  return [...whole, ...[...parts].map(([what, of]) => `${what}: ${of.join(", ")}`)];
}
