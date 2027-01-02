// The Handlers table of the block editor (no React, no VS Code imports). Its rows are fw's (derived.handlers) with the
// spec's own over them. The spec holds only the handlers that were changed or added, so a new port, the period and the
// tree still bring theirs by themselves. The rows of fw's last answer are kept while a check fails: the table does not
// empty under the user's hands.
import { computeExplicitRenames } from "./spec_edit_model";
import type { SpecDerived, SpecHandlerItem, SpecProblem, SpecUseItem } from "./spec_protocol";
import { fitGroups, groupsWithoutTimeout, isSyncKind, syncGroups, syncInputs, withGroups } from "./spec_sync";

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

// Whether the spec has the handlers of its sync groups itself
function ownsGroups(spec: Spec): boolean {
  return Boolean(ownHandlers(spec)?.some((h) => h.kind === "sync"));
}

// What starts a handler: a block has one of each. A port's handler goes by its port, a sync group's by its inputs, any
// other by its kind.
export function handlerKey(h: SpecHandlerItem): string {
  const on =
    h.kind === "data"
      ? h.triggers?.[0]
      : isSyncKind(h.kind)
        ? h.triggers?.join(",")
        : h.kind === "reply"
          ? h.call
          : h.kind === "serve"
            ? h.serve
            : "";
  return on ? `${h.kind}:${on}` : h.kind;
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
      return syncInputs(spec).length > 0;
    case "reply":
      return hasPort(spec, "calls", h.call);
    case "serve":
      return hasPort(spec, "serves", h.serve);
    case "read":
      return portsOf(spec, "outputs").length > 0;
    case "period": // with no period it is the function that nothing starts yet: a class has no such handler
      return periodOf(spec) !== undefined || (h.period === undefined && !mustBeClass(spec));
    default:
      return true;
  }
}
// A class by choice, or because it writes a device
function mustBeClass(spec: Spec): boolean {
  return spec.form === "class" || portsOf(spec, "outputs").some((p) => p.device);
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
  // The spec's own handler of a row; a sync group's may have got and lost inputs since fw answered
  const ownKey = (row: HandlerRow): string | undefined => {
    if (left.has(row.key) || !isSyncKind(row.handler.kind)) return row.key;
    return [...left].find(([key, i]) => {
      const { kind, triggers } = own![i]!; // left holds indices of own
      const shares = triggers?.some((name) => row.handler.triggers?.includes(name));
      return kind === row.handler.kind && shares && !table?.rows.some((r) => r.key === key);
    })?.[0];
  };
  const out: HandlerRow[] = [];
  for (const row of table?.rows ?? []) {
    const key = ownKey(row) ?? row.key;
    const at = left.get(key);
    left.delete(key);
    if (own && at !== undefined) {
      const handler = own[at]!;
      const cells = key === row.key ? row.cells : withoutTriggers(row.cells);
      out.push({ ...row, key, handler, cells, own: at, method: handler.method ?? row.method, single: false });
    } else if (row.always ? isBrought(spec, row.handler) && !(row.handler.kind === "sync" && ownsGroups(spec)) : !own) {
      out.push(row.single ? withOptional(spec, row) : row);
    }
  }
  for (const at of left.values()) if (own) out.push(rowOf(own[at]!, at));
  return out;
}

// What can be chosen in a row whose triggers are others now
function withoutTriggers(cells: HandlerRow["cells"]): HandlerRow["cells"] {
  return Object.fromEntries(Object.entries(cells).map(([port, can]) => [port, can.filter((m) => m !== "trigger")]));
}

// Whether a port, the period or the tree brings a handler. With no row then, fw found an error before it got to them.
export function bringsHandler(spec: Spec): boolean {
  const has = (key: string) => portsOf(spec, key).length > 0;
  return (
    String(spec.kind).startsWith("bt_") ||
    portsOf(spec, "inputs").some((p) => ["trigger", "sync"].includes(roleOf(p, spec.kind))) ||
    periodOf(spec) !== undefined ||
    has("calls") ||
    has("serves") ||
    (spec.kind === "device" && has("outputs"))
  );
}

// ---- Changes: each gives the changed spec ----

// A row as the spec's own: without the name fw gave it, which follows its port's
function asOwn({ method: _method, ...handler }: SpecHandlerItem): SpecHandlerItem {
  return JSON.parse(JSON.stringify(handler)) as SpecHandlerItem;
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

// A handler to add, by the key it will have. group: the sync group it waits for, where there are several
export interface HandlerChoice {
  key: string;
  kind: string;
  group?: string[];
}
// canAdd as fw gives it, by kind: a sync_timeout is for one group
export function handlersToAdd(spec: Spec, canAdd: readonly string[]): HandlerChoice[] {
  const several = syncGroups(spec).length > 1;
  return canAdd.flatMap((kind) =>
    kind !== "sync_timeout"
      ? [{ key: kind, kind }]
      : groupsWithoutTimeout(spec).map((group) => ({
          key: handlerKey({ kind, triggers: group }),
          kind,
          ...(several ? { group } : {}),
        })),
  );
}

export function addHandler(spec: Spec, table: HandlerTable | null, key: string): Spec {
  const [kind = "", on] = key.split(":");
  const handler: SpecHandlerItem = { kind };
  if (kind === "sync_timeout") {
    handler.triggers = on?.split(",") ?? syncInputs(spec);
    handler.timeout = SYNC_TIMEOUT_NS;
  }
  if (kind === "emergency") handler.triggers = triggerNames(spec).slice(-1);
  return fitHandlers({ ...spec, handlers: [...toChange(spec, table), handler] });
}

// The sync input in another group, by its place in syncGroups; null: in a new one, whose handler uses and sends
// everything, as fw's own do. The spec has the handler of each group from here on.
export function toSyncGroup(spec: Spec, table: HandlerTable | null, port: string, to: number | null): Spec {
  const { used, sent } = portsToTake(spec);
  const all = { uses: used.map((p) => ({ port: p })), emits: sent };
  const fws = () =>
    handlerRows(spec, table).find((r) => r.handler.kind === "sync") ??
    rowOf({ kind: "sync", triggers: syncInputs(spec), ...all }, -1);
  const own = ownsGroups(spec) ? spec : changeHandler(spec, table, fws(), (h) => h);
  const handlers = [...(ownHandlers(own) ?? [])];
  const sync = handlers.filter((h) => h.kind === "sync");
  const groups = new Map(sync.map((h) => [h, (h.triggers ?? []).filter((name) => name !== port)] as const));
  const into = to === null ? undefined : sync[to];
  if (into) groups.get(into)?.push(port);
  else {
    const made: SpecHandlerItem = { kind: "sync", ...all };
    handlers.push(made);
    groups.set(made, [port]);
  }
  return fitHandlers({ ...own, handlers: withGroups(handlers, syncInputs(own), groups) });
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
  const { used, sent } = portsToTake(spec);
  const handlers = fitGroups(own, spec)
    .filter((h) => (h.kind === "period" ? true : h.kind === "emergency" ? startsOne(spec, h) : isBrought(spec, h)))
    .map((h) => {
      const { uses, emits, ...rest } = h;
      const next: SpecHandlerItem = rest;
      const nextUses = (uses ?? []).filter((u) => used.includes(u.port));
      const nextEmits = (emits ?? []).filter((e) => sent.includes(e));
      if (nextUses.length > 0) next.uses = nextUses;
      if (nextEmits.length > 0) next.emits = nextEmits;
      return next;
    });
  return { ...spec, handlers };
}
function startsOne(spec: Spec, h: SpecHandlerItem): boolean {
  return triggerNames(spec).includes(h.triggers?.[0] ?? "");
}
// The ports a handler can use, and those it can send
function portsToTake(spec: Spec): { used: string[]; sent: string[] } {
  const names = (key: string, roles?: string[]) =>
    portsOf(spec, key)
      .filter((p) => !roles || roles.includes(roleOf(p, spec.kind)))
      .map((p) => String(p.name));
  return {
    used: [...names("inputs", ["latest", "inout"]), ...names("resources"), ...names("calls")],
    sent: [...names("outputs"), ...names("inputs", ["inout"])],
  };
}

// ---- A port's name ----

function withPortNames(h: SpecHandlerItem, name: (port: string) => string): SpecHandlerItem {
  const out: SpecHandlerItem = { ...h };
  if (h.triggers) out.triggers = h.triggers.map(name);
  if (h.uses) out.uses = h.uses.map((u) => ({ ...u, port: name(u.port) }));
  if (h.emits) out.emits = h.emits.map(name);
  if (h.call) out.call = name(h.call);
  if (h.serve) out.serve = name(h.serve);
  return out;
}

function renamedIn(h: SpecHandlerItem, from: string, to: string): SpecHandlerItem {
  return withPortNames(h, (p) => (p === from ? to : p));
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

// What these handlers say, said by the block and its inputs: its period, and what it may run without
function saidByBlock(spec: Spec, handlers: readonly SpecHandlerItem[]): Spec {
  const period = periodOf(spec);
  const optional = handlers.flatMap((h) => (h.uses ?? []).filter((u) => u.optional).map((u) => u.port));
  const { period: _period, ...next } = spec;
  if (Array.isArray(spec.inputs)) {
    next.inputs = portsOf(spec, "inputs").map((p) =>
      optional.includes(String(p.name)) ? { ...p, optional: true } : p,
    );
  }
  return period ? { ...next, period } : next;
}

// One function again
export function asFunction(spec: Spec, table: HandlerTable | null): Spec {
  const rows = handlerRows(spec, table).map((r) => r.handler);
  const { form: _form, handlers: _handlers, ...next } = saidByBlock(spec, rows);
  return next;
}

// ---- operator(): what fw writes for an algorithm's class that one thing starts, when the spec gives it no handler ----

// The handler of the one thing that starts the block, by its key; null where fw writes no operator() (its rule:
// choose_call_operator in tools/fw/scaffold_block.cpp)
function loneStart(spec: Spec): string | null {
  if (spec.kind !== "algorithm" || portsOf(spec, "calls").length > 0 || portsOf(spec, "serves").length > 0) return null;
  if (ownHandlers(spec)?.some((h) => h.kind === "sync_timeout" || h.kind === "emergency")) return null;
  const starts = triggerNames(spec).map((port) => `data:${port}`);
  starts.push(...syncGroups(spec).map((triggers) => handlerKey({ kind: "sync", triggers })));
  if (periodOf(spec)) starts.push("period");
  return starts.length === 1 ? starts[0]! : null;
}
function loneHandler(spec: Spec): SpecHandlerItem | undefined {
  const key = loneStart(spec);
  // operator() has no MAX_WAIT of its own
  return key === null ? undefined : ownHandlers(spec)?.find((h) => handlerKey(h) === key && h.max_wait === undefined);
}
// fw's name for it while it has none (handler_method in tools/fw/spec.cpp)
function namedByFw(h: SpecHandlerItem): boolean {
  const name = h.kind === "data" ? `on_${h.triggers?.[0]}` : h.kind === "sync" ? "on_synced" : "on_period";
  return h.method === undefined || h.method === name;
}
// The ports it leaves out: operator() takes them all
function leftOut(spec: Spec, h: SpecHandlerItem): string[] {
  const { used, sent } = portsToTake(spec);
  return [
    ...used.filter((port) => !h.uses?.some((u) => u.port === port)),
    ...sent.filter((port) => !h.emits?.includes(port)),
  ];
}

// The spec after a change of the user's, its one handler fw's operator() again where that is what it comes to: another
// handler has just gone and this one was not named, its name has just been taken away, or it has every port again. A
// name the user gave stays, and so does a port left to another handler. Of a spec of another kind no handler has gone.
export function backToOperator(before: Spec, spec: Spec): Spec {
  const h = before.kind === spec.kind ? loneHandler(spec) : undefined;
  if (!h) return spec;
  const others = (ownHandlers(spec) ?? []).filter((x) => x !== h);
  const left = leftOut(spec, h);
  const cleared = !h.method && ownHandlers(before)?.some((x) => handlerKey(x) === handlerKey(h) && x.method);
  const alone = loneStart(before) === null && namedByFw(h) && !others.some((x) => left.some((port) => takes(x, port)));
  const whole = !h.method && left.length === 0;
  return cleared || alone || whole ? { ...saidByBlock(spec, [h]), handlers: others } : spec;
}
function takes(h: SpecHandlerItem, port: string): boolean {
  return Boolean(h.uses?.some((u) => u.port === port) || h.emits?.includes(port));
}

// What to do for operator(), beside the handler that could be it
export function operatorHint(spec: Spec, row: HandlerRow): string | null {
  const h = loneHandler(spec);
  if (!h || row.own < 0 || row.key !== handlerKey(h)) return null;
  return h.method
    ? "Only this starts the block: clear its name and it is operator(), which takes every port"
    : "Only this starts the block: with every port ticked it is operator()";
}

// ---- The handlers of a file ----

// Whether a port or the period brings it: fw writes an empty one of its own for it when the spec gives none. A sync
// input that comes back while the spec has a group of its own is in that one (fitGroups).
function comesWithPorts(spec: Spec, h: SpecHandlerItem): boolean {
  if (h.kind === "sync") return !ownsGroups(spec) && syncInputs(spec).some((name) => h.triggers?.includes(name));
  if (h.kind === "safe_stop") return portsOf(spec, "outputs").some((p) => p.device);
  return ["data", "sync", "period", "reply", "serve", "read"].includes(h.kind) && isBrought(spec, h);
}
function withMore(spec: Spec, more: readonly SpecHandlerItem[]): Spec {
  const period = periodOf(spec);
  const next: Spec = { ...spec, handlers: [...(ownHandlers(spec) ?? []), ...more] };
  if (!more.some((h) => h.kind === "period")) return fitHandlers(next);
  delete next.period; // it is in the handler now
  return fitHandlers(withPeriod(next, period));
}

// The changed spec of a file. What starts a handler may go and come back (a role, a port, the period): the file's own
// handler comes back with it, and not an empty one of fw's. And a class whose handlers' clauses declare what starts
// them has no operator(): the one start left has a handler that the spec gives.
export function withFileHandlers(spec: Spec, file: Spec): Spec {
  const files = ownHandlers(file);
  if (!ownHandlers(spec) || !files) return spec;
  const now = new Map(computeExplicitRenames(spec).map(({ from, to }) => [from, to]));
  const has = (x: Spec, key: string) => ownHandlers(x)?.some((h) => handlerKey(h) === key);
  const back = files
    .map((h) => withPortNames(h, (port) => now.get(port) ?? port))
    .filter((h) => !has(spec, handlerKey(h)) && comesWithPorts(spec, h));
  const next = back.length > 0 ? withMore(spec, back) : spec;
  const inClauses = files.some((h) => ["data", "sync", "emergency", "period"].includes(h.kind));
  const lone = inClauses ? loneStart(next) : null;
  if (lone === null || has(next, lone)) return next;
  const [kind = "", on] = lone.split(":");
  const { used, sent } = portsToTake(next);
  const uses = used.map((port) => ({ port }));
  return withMore(next, [{ kind, ...(on && { triggers: on.split(",") }), uses, emits: sent }]);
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
