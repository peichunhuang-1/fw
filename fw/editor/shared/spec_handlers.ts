// The Handlers table of the block editor (no React, no VS Code imports). Its rows are fw's (derived.handlers) with the
// spec's own over them. The spec holds only the handlers that were changed or added, so a new port, the period and the
// tree still bring theirs by themselves. The rows of fw's last answer are kept while a check fails: the table does not
// empty under the user's hands.
import type { SpecDerived, SpecHandlerItem, SpecProblem, SpecUseItem } from "./spec_protocol";

type Spec = Record<string, unknown>;
type Port = { name?: string; role?: string; optional?: boolean; [k: string]: unknown };
export type CellMark = "uses" | "optional" | "emits";

export interface HandlerRow {
  key: string;
  handler: SpecHandlerItem;
  method: string; // the spec's name for it, or the one fw gives it
  always: boolean; // a port, the period or the tree brings it: it goes with that
  single: boolean; // a function or operator(): its ports say what is optional, and it has no name of its own
  own: number; // its place in the spec's handlers; -1: it is as fw writes it
  signature: string;
  cells: Record<string, string[]>; // by port: trigger, uses, optional, emits: what can be chosen there
}

export interface HandlerTable {
  rows: HandlerRow[];
  canAdd: string[];
}

function portsOf(spec: Spec, key: string): Port[] {
  return Array.isArray(spec[key]) ? (spec[key] as Port[]) : [];
}
function hasPort(spec: Spec, key: string, name: unknown): boolean {
  return portsOf(spec, key).some((p) => p.name === name);
}
export function roleOf(input: Port, kind: unknown): string {
  return input.role || (String(kind).startsWith("bt_") ? "latest" : "trigger");
}
export function triggerNames(spec: Spec): string[] {
  return portsOf(spec, "inputs")
    .filter((p) => p.name && roleOf(p, spec.kind) === "trigger")
    .map((p) => String(p.name));
}
function ownHandlers(spec: Spec): SpecHandlerItem[] | null {
  return Array.isArray(spec.handlers) ? (spec.handlers as SpecHandlerItem[]) : null;
}

// What starts a handler: a block has one of each. A port's handler goes by its port, any other by its kind.
export function handlerKey(h: SpecHandlerItem): string {
  const port = h.kind === "data" ? h.triggers?.[0] : h.kind === "reply" ? h.call : h.kind === "serve" ? h.serve : "";
  return port ? `${h.kind}:${port}` : h.kind;
}

function rowOf(handler: SpecHandlerItem, own: number): HandlerRow {
  const method = handler.method ?? `on_${handler.kind}`;
  return {
    key: handlerKey(handler),
    handler,
    method,
    always: false,
    single: method === "operator()",
    own,
    signature: "",
    cells: {},
  };
}

// fw's answer as a table; null while it has none. addable: every kind of handler, for an fw that does not say which.
export function handlerTable(
  derived: SpecDerived | null,
  checked: Spec | null,
  addable: string[],
): HandlerTable | null {
  if (!derived?.matrix) return null;
  const given = derived.handlers ?? (ownHandlers(checked ?? {}) ?? []).map((h) => ({ ...h, always: false }));
  return {
    rows: given.map(({ always, ...handler }) => {
      const row = rowOf(handler, -1);
      return {
        ...row,
        always,
        single: row.single || derived.form?.value === "function",
        signature: derived.signatures?.[row.method] ?? "",
        cells: derived.matrix?.[row.method] ?? {},
      };
    }),
    canAdd: derived.can_add ?? addable,
  };
}

// Whether what brings a handler is still there: fw's rows are as old as its last answer
function isBrought(spec: Spec, h: SpecHandlerItem): boolean {
  switch (h.kind) {
    case "data":
      return triggerNames(spec).includes(h.triggers?.[0] ?? "") && emergencyInput(spec) !== h.triggers?.[0];
    case "sync":
      return portsOf(spec, "inputs").some((p) => p.role === "sync");
    case "reply":
      return hasPort(spec, "calls", h.call);
    case "serve":
      return hasPort(spec, "serves", h.serve);
    case "period": // with no period it stands for a block that nothing starts
      return h.period === undefined || periodOf(spec) !== undefined;
    default:
      return true;
  }
}

// A function's, and operator()'s, inputs say themselves which it may run without
function withOptional(spec: Spec, row: HandlerRow): HandlerRow {
  const may = (port: string) => portsOf(spec, "inputs").some((p) => p.name === port && p.optional);
  const uses = row.handler.uses?.map(({ port }) => (may(port) ? { port, optional: true } : { port }));
  return uses ? { ...row, handler: { ...row.handler, uses } } : row;
}

// The rows to show: fw's order, then the spec's own that fw has not answered for yet
export function handlerRows(spec: Spec, table: HandlerTable | null): HandlerRow[] {
  const own = ownHandlers(spec);
  const left = new Map((own ?? []).map((h, i) => [handlerKey(h), i]));
  const out: HandlerRow[] = [];
  for (const row of table?.rows ?? []) {
    const at = left.get(row.key);
    left.delete(row.key);
    if (own && at !== undefined) {
      const handler = own[at]!; // left holds indices of own
      out.push({ ...row, handler, own: at, method: handler.method ?? row.method, single: false });
    } else if (row.always ? isBrought(spec, row.handler) : !own) {
      out.push(row.single ? withOptional(spec, row) : row);
    }
  }
  for (const at of left.values()) if (own) out.push(rowOf(own[at]!, at));
  return out;
}

// ---- Changes: each gives the changed spec ----

// A row as the spec's own: without the name fw gave it, which follows its port's, and a sync group is the inputs' roles
function asOwn({ method: _method, ...handler }: SpecHandlerItem): SpecHandlerItem {
  const own = JSON.parse(JSON.stringify(handler)) as SpecHandlerItem;
  if (own.kind === "sync" || own.kind === "sync_timeout") delete own.triggers;
  return own;
}

// The spec's handlers to change. fw adds the ones nothing brings (a device's open and close) only to a spec that gives
// none, so the first change writes them in.
function toChange(spec: Spec, table: HandlerTable | null): SpecHandlerItem[] {
  const own = ownHandlers(spec);
  if (own) return JSON.parse(JSON.stringify(own)) as SpecHandlerItem[];
  return (table?.rows ?? []).filter((r) => !r.always).map((r) => asOwn(r.handler));
}

export function changeHandler(
  spec: Spec,
  table: HandlerTable | null,
  row: HandlerRow,
  change: (h: SpecHandlerItem) => SpecHandlerItem,
): Spec {
  const handlers = toChange(spec, table);
  const at = handlers.findIndex((h) => handlerKey(h) === row.key);
  const found = handlers[at];
  if (found) handlers[at] = change(found);
  else handlers.push(change(asOwn(row.handler)));
  const next: Spec = { ...spec, handlers };
  if (row.handler.kind === "period") delete next.period; // it is in the handler now
  if (row.single) next.inputs = portsOf(spec, "inputs").map(({ optional: _optional, ...p }) => p); // in its uses now
  return fitHandlers(next);
}

export function toggleCell(
  spec: Spec,
  table: HandlerTable | null,
  row: HandlerRow,
  port: string,
  mark: CellMark,
): Spec {
  if (row.single && mark === "optional") {
    const inputs = portsOf(spec, "inputs").map(({ optional, ...p }) =>
      (p.name === port ? !optional : optional) ? { ...p, optional: true } : p,
    );
    return { ...spec, inputs };
  }
  return changeHandler(spec, table, row, (h) => {
    if (mark === "emits") {
      const emits = h.emits ?? [];
      return { ...h, emits: emits.includes(port) ? emits.filter((e) => e !== port) : [...emits, port] };
    }
    const uses = h.uses ?? [];
    const was = uses.find((u) => u.port === port);
    const now: SpecUseItem = mark === "optional" && !was?.optional ? { port, optional: true } : { port };
    if (!was) return { ...h, uses: [...uses, now] };
    if (mark === "uses") return { ...h, uses: uses.filter((u) => u !== was) };
    return { ...h, uses: uses.map((u) => (u === was ? now : u)) };
  });
}

// A block that has become more than one function: what its inputs said it may run without, each handler says itself.
// null: there is nothing to move. It is a class by choice then, as after any change of a handler: one function is a
// choice too once a single port starts it again.
export function optionalToUses(spec: Spec, table: HandlerTable): Spec | null {
  const may = portsOf(spec, "inputs").flatMap((p) => (p.optional ? [String(p.name)] : []));
  if (may.length === 0 || table.rows.length === 0 || table.rows.some((r) => r.single)) return null;
  const inputs = portsOf(spec, "inputs").map(({ optional: _optional, ...p }) => p);
  let next: Spec = { ...spec, form: "class", inputs };
  for (const row of handlerRows(spec, table)) {
    if (!row.handler.uses?.some((u) => may.includes(u.port))) continue;
    next = changeHandler(next, table, row, (h) => ({
      ...h,
      uses: h.uses?.map((u) => (may.includes(u.port) ? { port: u.port, optional: true } : u)),
    }));
  }
  return next;
}

const SYNC_TIMEOUT_NS = 100_000_000;

export function addHandler(spec: Spec, table: HandlerTable | null, kind: string): Spec {
  const handler: SpecHandlerItem = { kind };
  if (kind === "sync_timeout") handler.timeout = SYNC_TIMEOUT_NS;
  if (kind === "emergency") handler.triggers = triggerNames(spec).slice(-1);
  return fitHandlers({ ...spec, handlers: [...toChange(spec, table), handler] });
}

// The list stays when it is empty: given and empty, fw adds no open and close
export function removeHandler(spec: Spec, table: HandlerTable | null, row: HandlerRow): Spec {
  return { ...spec, handlers: toChange(spec, table).filter((h) => handlerKey(h) !== row.key) };
}

function emergencyInput(spec: Spec): string | undefined {
  return ownHandlers(spec)?.find((h) => h.kind === "emergency")?.triggers?.[0];
}

// The spec's handlers after its ports have changed: those whose port is gone, or no longer starts a handler, go with it,
// and none uses or sends what is not there
export function fitHandlers(spec: Spec): Spec {
  const own = ownHandlers(spec);
  if (!own) return spec;
  const names = (key: string, roles?: string[]) =>
    portsOf(spec, key)
      .filter((p) => !roles || roles.includes(roleOf(p, spec.kind)))
      .map((p) => p.name);
  const used = new Set([...names("inputs", ["latest", "inout"]), ...names("resources"), ...names("calls")]);
  const sent = new Set([...names("outputs"), ...names("inputs", ["inout"])]);
  const handlers = own
    .filter((h) => (h.kind === "period" ? true : h.kind === "emergency" ? startsOne(spec, h) : isBrought(spec, h)))
    .filter((h) => h.kind !== "sync_timeout" || names("inputs", ["sync"]).length > 0)
    .map((h) => {
      const { uses, emits, ...rest } = h;
      const next: SpecHandlerItem = rest;
      if (h.kind === "sync" || h.kind === "sync_timeout") delete next.triggers;
      const nextUses = (uses ?? []).filter((u) => used.has(u.port));
      const nextEmits = (emits ?? []).filter((e) => sent.has(e));
      if (nextUses.length > 0) next.uses = nextUses;
      if (nextEmits.length > 0) next.emits = nextEmits;
      return next;
    });
  return { ...spec, handlers };
}
function startsOne(spec: Spec, h: SpecHandlerItem): boolean {
  return triggerNames(spec).includes(h.triggers?.[0] ?? "");
}

// ---- A port's name ----

function renamedIn(h: SpecHandlerItem, from: string, to: string): SpecHandlerItem {
  const name = (p: string) => (p === from ? to : p);
  const out: SpecHandlerItem = { ...h };
  if (h.triggers) out.triggers = h.triggers.map(name);
  if (h.uses) out.uses = h.uses.map((u) => ({ ...u, port: name(u.port) }));
  if (h.emits) out.emits = h.emits.map(name);
  if (h.call) out.call = name(h.call);
  if (h.serve) out.serve = name(h.serve);
  return out;
}

// The spec's handlers follow a port's new name: port names are unique within a block, and the caller keeps them so
export function renameInHandlers(spec: Spec, from: string, to: string): Spec {
  const own = ownHandlers(spec);
  return own ? { ...spec, handlers: own.map((h) => renamedIn(h, from, to)) } : spec;
}
// So do fw's rows, until it answers for the new name
export function renameInTable(table: HandlerTable, from: string, to: string): HandlerTable {
  const rows = table.rows.map((r) => {
    const handler = renamedIn(r.handler, from, to);
    const cells = Object.fromEntries(Object.entries(r.cells).map(([p, marks]) => [p === from ? to : p, marks]));
    return { ...r, handler, key: handlerKey(handler), cells };
  });
  return { ...table, rows };
}

// ---- The block's period: in the spec's period, or in its period handler once that is the spec's own ----

export function periodOf(spec: Spec): Spec | undefined {
  const own = ownHandlers(spec)?.find((h) => h.kind === "period");
  if (own) return { period: own.period, ...(own.catchup ? { catchup: true } : {}) };
  return spec.period && typeof spec.period === "object" ? (spec.period as Spec) : undefined;
}

export function withPeriod(spec: Spec, period: Spec | undefined): Spec {
  const own = ownHandlers(spec);
  if (!own?.some((h) => h.kind === "period")) {
    const { period: _period, ...rest } = spec;
    return period ? { ...rest, period } : rest;
  }
  const handlers = own.flatMap(({ period: _period, catchup: _catchup, ...h }) =>
    h.kind !== "period" ? [{ ...h }] : period ? [{ ...h, ...period }] : [],
  );
  return { ...spec, handlers };
}

// ---- Its form ----

// One function again: what its one handler said moves back to the block and its inputs
export function asFunction(spec: Spec, table: HandlerTable | null): Spec {
  const period = periodOf(spec);
  const optional = new Set(
    handlerRows(spec, table).flatMap((r) => (r.handler.uses ?? []).filter((u) => u.optional).map((u) => u.port)),
  );
  const { form: _form, handlers: _handlers, period: _period, ...next } = spec;
  if (Array.isArray(spec.inputs)) {
    next.inputs = portsOf(spec, "inputs").map((p) => (optional.has(String(p.name)) ? { ...p, optional: true } : p));
  }
  return period ? { ...next, period } : next;
}

// ---- What fw says of a handler, by its place in the spec's handlers ----

export function handlerPath(row: HandlerRow): string | null {
  return row.own >= 0 ? `/handlers/${row.own}` : null;
}
export function handlerKeyAt(spec: Spec, index: number): string | null {
  const h = ownHandlers(spec)?.[index];
  return h ? handlerKey(h) : null;
}

export interface TablePort {
  name: string;
  path: string; // of the port in the spec
}

// The ports fw has something against, that no handler is ticked for yet and one could be
export function unusedPorts(
  ports: readonly TablePort[],
  rows: readonly HandlerRow[],
  problems: readonly SpecProblem[],
): (TablePort & { mark: "uses" | "emits" })[] {
  return ports.flatMap((p) => {
    if (!problems.some((x) => x.path === p.path)) return [];
    // The handler of a call's reply is started by it, and does not call it
    const inUse = rows.some(({ handler: h }) => h.uses?.some((u) => u.port === p.name) || h.emits?.includes(p.name));
    if (inUse) return [];
    const mark = (["uses", "emits"] as const).find((m) => rows.some((r) => r.cells[p.name]?.includes(m)));
    return mark ? [{ ...p, mark }] : [];
  });
}
export function startsWith(h: SpecHandlerItem, port: string): boolean {
  return Boolean(h.triggers?.includes(port)) || h.call === port || h.serve === port;
}
