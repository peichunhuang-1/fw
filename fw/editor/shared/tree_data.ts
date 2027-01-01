// The data view of a tree: the leaves and SubTrees, the built-in nodes that name keys, the keys and
// the tree's resources, and what connects them: a port that writes a key, a key read by a port. Keys come from the
// header (inputs, outputs, blackboard) and from every name connected; their types from the header, else from fw check.
import type { Pair, YAMLMap } from "yaml";
import { isMap, isScalar, parseDocument } from "yaml";
import type { Positions } from "./protocol";
import type {
  BuiltinView,
  DataCard,
  DataEdge,
  DataKey,
  DataPort,
  DataResource,
  DataView,
  KeyOrigin,
  QueueText,
  TreeNodeView,
  TreeSettings,
} from "./tree_protocol";

type R = [number, number, number];
const keyOf = (p: Pair) => (isScalar(p.key) ? String(p.key.value) : "");
const KEY_NAME = /^[A-Za-z][A-Za-z0-9_]*$/;
const KEY_REF = /^\{([A-Za-z][A-Za-z0-9_]*)\}$/;

const keyId = (name: string) => `key:${name}`;
const resourceId = (name: string) => `resource:${name}`;
export const inHandle = (port: string) => `in:${port}`;
export const outHandle = (port: string) => `out:${port}`;
export const resHandle = (port: string) => `res:${port}`;
export const KEY_IN = "w"; // a key's handle for what writes it
export const KEY_OUT = "r"; // and for what reads it
export const RESOURCE_IN = "u";

// What a value as written says: a key ("{goal}"), or a literal
function readValue(text: string | null): { key: string | null; literal: string | null } {
  if (text === null) return { key: null, literal: null };
  let v: unknown = text;
  try {
    const doc = parseDocument(text);
    if (doc.errors.length === 0 && isScalar(doc.contents)) v = doc.contents.value;
  } catch {
    // as written
  }
  const m = typeof v === "string" ? KEY_REF.exec(v) : null;
  return m ? { key: m[1]!, literal: null } : { key: null, literal: text }; // the group is not optional
}

// What a key is in its tree, as the page's menus and the questions say it
export const ROLES: [KeyOrigin, string][] = [
  ["implicit", "a key of this tree (implicit)"],
  ["blackboard", "blackboard"],
  ["inputs", "tree input"],
  ["outputs", "tree output"],
];
export const roleText = (origin: KeyOrigin) => ROLES.find(([o]) => o === origin)![1];

const unquoted = (text: string) => {
  try {
    const doc = parseDocument(text);
    if (doc.errors.length === 0 && isScalar(doc.contents)) return String(doc.contents.value);
  } catch {
    // as written
  }
  return text;
};

// ---- The header ----

export interface HeaderEntry {
  name: string;
  type: string | null;
  init: string | null;
  mode: string | null; // an input's, as written (none: latest)
  queue: QueueText | null;
  line: number;
}
export interface Header {
  inputs: HeaderEntry[];
  outputs: HeaderEntry[];
  blackboard: HeaderEntry[];
  resources: HeaderEntry[];
  settings: TreeSettings;
}

// The text of a map's field (as written), the field's value node
function fieldOf(map: unknown, k: string, text: string): string | null {
  const f = isMap(map) ? map.items.find((p) => keyOf(p) === k) : undefined;
  const r = (f?.value as { range?: R } | null)?.range;
  return r ? text.slice(r[0], r[1]).trim() : null;
}

export function readHeader(root: YAMLMap | null, text: string): Header {
  const lineAt = (at: number) => text.slice(0, at).split("\n").length;
  const top = (k: string) => root?.items.find((p) => keyOf(p) === k);
  const out: Header = {
    inputs: [],
    outputs: [],
    blackboard: [],
    resources: [],
    settings: { tickPeriod: null, tickLine: 0, syncSlop: null, syncExact: null, syncLine: 0 },
  };
  for (const section of ["inputs", "outputs", "blackboard", "resources"] as const) {
    const pair = top(section);
    if (!pair || !isMap(pair.value)) continue;
    for (const e of pair.value.items) {
      const name = keyOf(e);
      if (!name) continue;
      const field = (k: string) => fieldOf(e.value, k, text);
      const type = field("type");
      const mode = field("mode");
      // queue: a depth, or { depth, policy }
      const q = isMap(e.value) ? e.value.items.find((p) => keyOf(p) === "queue")?.value : undefined;
      const queue: QueueText | null =
        q === undefined || q === null
          ? null
          : isMap(q)
            ? { depth: fieldOf(q, "depth", text), policy: fieldOf(q, "policy", text) }
            : { depth: fieldOf(e.value, "queue", text), policy: null };
      out[section].push({
        name,
        type: type === null ? null : unquoted(type),
        init: field("init"),
        mode: mode === null ? null : unquoted(mode),
        queue,
        line: lineAt((e.key as { range: R }).range[0]),
      });
    }
  }
  const tick = top("tick");
  if (tick) {
    const period = fieldOf(tick.value, "period", text);
    out.settings.tickPeriod = period === null ? null : unquoted(period);
    out.settings.tickLine = lineAt((tick.key as { range: R }).range[0]);
  }
  const sync = top("sync");
  if (sync) {
    const slop = fieldOf(sync.value, "slop", text);
    out.settings.syncSlop = slop === null ? null : unquoted(slop);
    out.settings.syncExact = fieldOf(sync.value, "exact", text);
    out.settings.syncLine = lineAt((sync.key as { range: R }).range[0]);
  }
  return out;
}

// ---- Cards, keys, edges ----

const PARAM_FORMS = new Set(["key", "key_ref", "value"]);
// Of a built-in node's key parameters only output_key writes (SetBlackboard); entry, variable and value read
const writes = (param: string) => param === "output_key";

// The cards of the data view: leaves and SubTrees, and the built-in nodes with a key parameter
function cardPorts(n: TreeNodeView, builtins: ReadonlyMap<string, BuiltinView>): DataPort[] | null {
  if ((n.cls === "leaf" && !n.builtin) || n.cls === "subtree") {
    return n.ports.map((p) => {
      const v = readValue(p.value);
      return {
        name: p.name,
        dir: p.dir,
        type: p.type || null,
        key: v.key,
        literal: v.literal,
        form: null,
        required: false,
      };
    });
  }
  const b = builtins.get(n.kind);
  const params = (b?.params ?? []).filter((p) => PARAM_FORMS.has(p.form));
  if (params.length === 0) return null;
  const written = new Map(n.settings.map((s) => [s.key, s.text]));
  return params.map((p) => {
    const text = written.get(p.name) ?? null;
    let key: string | null = null;
    let literal: string | null = null;
    if (p.form === "key") {
      const bare = text === null ? null : unquoted(text);
      if (bare !== null && KEY_NAME.test(bare)) key = bare;
      else literal = text;
    } else {
      ({ key, literal } = readValue(text));
    }
    return {
      name: p.name,
      dir: writes(p.name) ? "out" : "in",
      type: null,
      key,
      literal,
      form: p.form as DataPort["form"],
      required: p.required,
    };
  });
}

export interface DataModel {
  cards: Omit<DataCard, "x" | "y">[];
  keys: DataKey[];
  resources: DataResource[];
  edges: DataEdge[];
}

export function dataModel(
  nodes: TreeNodeView[],
  header: Header,
  inferred: Record<string, string> | null,
  builtins: ReadonlyMap<string, BuiltinView>,
): DataModel {
  const keys = new Map<string, DataKey>();
  const declare = (e: HeaderEntry, origin: KeyOrigin) => {
    if (keys.has(e.name)) return; // declared twice: fw check says so
    const fromCheck = inferred?.[e.name] || null;
    keys.set(e.name, {
      id: keyId(e.name),
      name: e.name,
      origin,
      type: e.type ?? fromCheck,
      inferred: e.type === null && fromCheck !== null,
      init: e.init,
      line: e.line,
      ...(origin === "inputs" ? { mode: e.mode, queue: e.queue } : {}),
    });
  };
  for (const e of header.inputs) declare(e, "inputs");
  for (const e of header.outputs) declare(e, "outputs");
  for (const e of header.blackboard) declare(e, "blackboard");
  const resources: DataResource[] = header.resources.map((r) => ({
    id: resourceId(r.name),
    name: r.name,
    type: r.type ?? "",
    line: r.line,
  }));
  const resourceNames = new Set(resources.map((r) => r.name));
  const cards: Omit<DataCard, "x" | "y">[] = [];
  const edges: DataEdge[] = [];
  for (const n of nodes) {
    const ports = cardPorts(n, builtins);
    if (!ports) continue;
    cards.push({ id: n.id, kind: n.kind, ports });
    for (const p of ports) {
      if (p.dir === "resource") {
        const r = p.key ?? (p.literal === null && resourceNames.has(p.name) ? p.name : null);
        if (r !== null && resourceNames.has(r))
          edges.push({
            id: `${n.id}|${p.name}|res`,
            source: n.id,
            sourceHandle: resHandle(p.name),
            target: resourceId(r),
            targetHandle: RESOURCE_IN,
            card: n.id,
            port: p.name,
            implied: p.key === null,
          });
        continue;
      }
      if (p.key === null) continue;
      if (!keys.has(p.key)) {
        const t = inferred?.[p.key] || null;
        keys.set(p.key, {
          id: keyId(p.key),
          name: p.key,
          origin: "implicit",
          type: t,
          inferred: t !== null,
          init: null,
          line: 0,
        });
      }
      if (p.dir === "in" || p.dir === "inout")
        edges.push({
          id: `${n.id}|${p.name}|in`,
          source: keyId(p.key),
          sourceHandle: KEY_OUT,
          target: n.id,
          targetHandle: inHandle(p.name),
          card: n.id,
          port: p.name,
          implied: false,
        });
      if (p.dir === "out" || p.dir === "inout")
        edges.push({
          id: `${n.id}|${p.name}|out`,
          source: n.id,
          sourceHandle: outHandle(p.name),
          target: keyId(p.key),
          targetHandle: KEY_IN,
          card: n.id,
          port: p.name,
          implied: false,
        });
    }
  }
  // fw check knows these types once a graph runs the tree. Found as it does: of what writes the key, else what reads it
  const typed = cards.flatMap((c) => c.ports).filter((p) => p.dir !== "resource" && p.type !== null);
  for (const k of keys.values()) {
    if (k.origin !== "implicit" || k.type !== null) continue;
    const users = typed.filter((p) => p.key === k.name);
    const from = users.find((p) => p.dir !== "in") ?? users[0];
    if (from) Object.assign(k, { type: from.type, inferred: true });
  }
  return { cards, keys: [...keys.values()], resources, edges };
}

// ---- Layout ----

const DATA_COLUMN = 300;
const DATA_HEAD = 44;
const DATA_LINE = 20;
const DATA_ROW_GAP = 24;

// Rows of a card: inputs on the left, outputs on the right (an inout on both), resources under them
export function cardRows(c: { ports: DataPort[] }): {
  left: DataPort[];
  right: DataPort[];
  bottom: DataPort[];
  rows: number;
} {
  const left = c.ports.filter((p) => p.dir === "in" || p.dir === "inout");
  const right = c.ports.filter((p) => p.dir === "out" || p.dir === "inout");
  const bottom = c.ports.filter((p) => p.dir === "resource");
  return { left, right, bottom, rows: Math.max(left.length, right.length) + bottom.length };
}
const dataCardHeight = (c: { ports: DataPort[] }) => DATA_HEAD + DATA_LINE * cardRows(c).rows;
const DATA_KEY_HEIGHT = 44;

// The id a node has in the layout file: a card by its instance name (none while fw check has not named it), keys and
// resources by theirs
export function layoutIdOf(id: string, nameOf: (cardId: string) => string | null): string | null {
  return id.startsWith("key:") || id.startsWith("resource:") ? id : nameOf(id);
}

// Left to right by the longest path from what nothing writes (edges closing a cycle do not count); in a column, file
// order: cards in preorder, keys as declared and then as first connected, resources last. What the layout file
// places stays there; the rest goes below what is in its column.
export function layoutData(model: DataModel, layout: Positions, nameOf: (cardId: string) => string | null): DataView {
  const ids = [...model.keys.map((k) => k.id), ...model.cards.map((c) => c.id), ...model.resources.map((r) => r.id)];
  const order = [...model.cards.map((c) => c.id), ...model.keys.map((k) => k.id), ...model.resources.map((r) => r.id)];
  const next = new Map<string, string[]>(ids.map((n) => [n, []]));
  for (const e of model.edges) next.get(e.source)?.push(e.target);
  const state = new Map<string, "open" | "done">();
  const post: string[] = [];
  const closing = new Set<string>();
  const visit = (n: string) => {
    state.set(n, "open");
    for (const m of next.get(n) ?? []) {
      if (state.get(m) === "open") closing.add(n + "\0" + m);
      else if (!state.has(m)) visit(m);
    }
    state.set(n, "done");
    post.push(n);
  };
  const targets = new Set(model.edges.map((e) => e.target));
  for (const n of ids) if (!targets.has(n) && !state.has(n)) visit(n);
  for (const n of ids) if (!state.has(n)) visit(n);
  post.reverse();
  const column = new Map<string, number>(ids.map((n) => [n, 0]));
  for (const n of post)
    for (const m of next.get(n) ?? [])
      if (!closing.has(n + "\0" + m)) column.set(m, Math.max(column.get(m)!, column.get(n)! + 1));

  const height = new Map<string, number>(ids.map((n) => [n, DATA_KEY_HEIGHT]));
  for (const c of model.cards) height.set(c.id, dataCardHeight(c));
  const at = new Map<string, { x: number; y: number }>();
  const used = new Map<number, number>();
  for (const id of order) {
    const l = layoutIdOf(id, nameOf);
    const p = l === null ? undefined : layout[l];
    if (!p) continue;
    at.set(id, { x: p.x, y: p.y });
    const c = Math.round(p.x / DATA_COLUMN);
    used.set(c, Math.max(used.get(c) ?? 0, p.y + height.get(id)! + DATA_ROW_GAP));
  }
  for (const id of order) {
    if (at.has(id)) continue;
    const c = column.get(id)!;
    const y = used.get(c) ?? 0;
    at.set(id, { x: c * DATA_COLUMN, y });
    used.set(c, y + height.get(id)! + DATA_ROW_GAP);
  }
  return {
    cards: model.cards.map((c) => ({ ...c, ...at.get(c.id)! })),
    keys: model.keys.map((k) => ({ ...k, ...at.get(k.id)! })),
    resources: model.resources.map((r) => ({ ...r, ...at.get(r.id)! })),
    edges: model.edges,
  };
}

// ---- Choosing ----

// What is wrong with connecting the card's port to the key (a resource port: to the resource) of this name: the types,
// and SetBlackboard's value and output_key being of one type. Everything else is fw check's.
export function connectProblem(
  data: {
    keys: readonly DataKey[];
    resources: readonly DataResource[];
    cards: readonly Omit<DataCard, "x" | "y">[];
  },
  cardId: string,
  portName: string,
  name: string,
): string | null {
  const card = data.cards.find((c) => c.id === cardId);
  const port = card?.ports.find((p) => p.name === portName);
  if (!card || !port) return null;
  if (port.dir === "resource") {
    const resource = data.resources.find((r) => r.name === name);
    return resource ? typeProblem(port, resource, "resource") : null;
  }
  const key = data.keys.find((k) => k.name === name);
  if (!key) return null;
  const direct = typeProblem(port, key, "key");
  if (direct) return direct;
  if (card.kind === "SetBlackboard" && (port.name === "value" || port.name === "output_key")) {
    const other = card.ports.find((p) => p.name === (port.name === "value" ? "output_key" : "value"));
    const otherKey = other?.key ? data.keys.find((k) => k.name === other.key) : undefined;
    if (otherKey?.type && key.type && otherKey.type !== key.type)
      return `SetBlackboard copies value into output_key: key '${key.name}' is ${key.type}, '${otherKey.name}' is ${otherKey.type}`;
  }
  return null;
}

// Only that the two types differ, both known; every other rule is fw check's
function typeProblem(
  port: { name: string; type: string | null },
  to: { name: string; type: string | null },
  what: "key" | "resource",
): string | null {
  if (!port.type || !to.type || port.type === to.type) return null;
  return `${port.name} is ${port.type}, ${what} '${to.name}' is ${to.type}`;
}

// A key's name that is not taken: this one, or it numbered (status is the behavior block's output)
export function freeKeyName(name: string, keys: readonly { name: string }[]): string {
  const taken = new Set([...keys.map((k) => k.name), "status"]);
  if (!taken.has(name)) return name;
  for (let i = 2; ; i++) if (!taken.has(`${name}_${i}`)) return `${name}_${i}`;
}

// A new key for a port dragged to empty space: the port's name, or the key of that name when its type fits; past
// what is taken otherwise
export function newKeyFor(
  port: { name: string; type: string | null },
  keys: readonly DataKey[],
): { name: string; exists: boolean } {
  const fits = (k: DataKey) => typeProblem(port, k, "key") === null;
  const same = keys.find((k) => k.name === port.name);
  if (same && fits(same)) return { name: same.name, exists: true };
  return { name: freeKeyName(port.name, keys), exists: false };
}

function nameProblem(name: string): string | null {
  if (!KEY_NAME.test(name)) return `'${name}' is not a key name: letters, digits and _, starting with a letter`;
  if (name === "status")
    return "status is the behavior block's built-in output (the root's result); choose another name";
  return null;
}

// Another name for the key from
export function renameProblem(name: string, keys: readonly DataKey[], from: string): string | null {
  if (name !== from && keys.some((k) => k.name === name))
    return `there is a key '${name}' already: renaming to it would make the two one`;
  return nameProblem(name);
}

// A new key's for a port, or a resource's
export function newNameProblem(name: string, taken: readonly { name: string }[]): string | null {
  if (taken.some((k) => k.name === name)) return `there is a '${name}' already: the port's menu has it`;
  return nameProblem(name);
}

// A new input's, output's or blackboard key's: a new name, or that of a key nothing declares, which becomes it
export function declaredNameProblem(name: string, keys: readonly DataKey[]): string | null {
  const own = keys.find((k) => k.name === name);
  if (own && own.origin !== "implicit")
    return `there is a key '${name}' already (${roleText(own.origin)}): its Details, in the Data view, change its role`;
  return nameProblem(name);
}

// The keys that can become a new input (what nothing in the tree writes), an output (what something does) or a
// blackboard key (any): those nothing declares
export function declarable(
  data: { keys: readonly DataKey[]; edges: readonly DataEdge[] },
  section: "inputs" | "outputs" | "blackboard",
): DataKey[] {
  const written = new Set(data.edges.map((e) => e.target));
  return data.keys.filter(
    (k) => k.origin === "implicit" && (section === "blackboard" || written.has(k.id) === (section === "outputs")),
  );
}
