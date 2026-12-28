// Changes to a tree file from the canvas. As with graph files (graph_edits.ts), the syntax tree only finds
// the place and the change is made to those lines of text. A node written in flow style ({ Sequence: { ... } }) that
// gets a child added or taken away is first written out over several lines; its children keep their text.
import type { Pair, YAMLMap, YAMLSeq } from "yaml";
import { isMap, isScalar, isSeq, parseDocument, stringify } from "yaml";

export type EditResult = { text: string } | { error: string };
export type TreePath = number[]; // child indices from the root: [] is the root

type R = [number, number, number];
const range = (n: unknown) => (n as { range: R }).range;
const keyOf = (p: Pair) => (isScalar(p.key) ? String(p.key.value) : "");
const pairOf = (map: unknown, key: string) => (isMap(map) ? map.items.find((p) => keyOf(p) === key) : undefined);
const lineStart = (text: string, at: number) => text.lastIndexOf("\n", at - 1) + 1;
const columnOf = (text: string, at: number) => at - lineStart(text, at);
function nextLine(text: string, at: number): number {
  const nl = text.indexOf("\n", at);
  return nl < 0 ? text.length : nl + 1;
}
const eolOf = (text: string) => (text.includes("\r\n") ? "\r\n" : "\n");
const isNull = (v: unknown) => v === null || v === undefined || (isScalar(v) && v.value === null);
const isFlow = (v: unknown) => (isMap(v) || isSeq(v)) && !!v.flow;
const NAME = /^[A-Za-z][A-Za-z0-9_]*$/;

// Where a node's own text ends: a block collection's range also takes in the comments after it
function contentEnd(n: unknown): number {
  if ((isMap(n) || isSeq(n)) && !n.flow && n.items.length > 0) {
    const last = n.items[n.items.length - 1] as Pair | unknown;
    if (isMap(n)) {
      const p = last as Pair;
      return isNull(p.value) && !(p.value && range(p.value)) ? range(p.key)[1] : contentEnd(p.value ?? p.key);
    }
    return contentEnd(last);
  }
  if (isNull(n) && !(n && (n as { range?: R }).range)) return -1;
  return range(n)[1];
}
function pairEnd(text: string, p: Pair): number {
  const end = p.value && (p.value as { range?: R }).range ? contentEnd(p.value) : -1;
  return end > range(p.key)[1] ? end : text.indexOf(":", range(p.key)[1]) + 1;
}

function apply(text: string, start: number, end: number, insert: string): string {
  return text.slice(0, start) + insert + text.slice(end);
}

// ---- Finding a node ----

// A node is a map with one pair, { <kind>: <body> }
interface At {
  item: YAMLMap;
  head: Pair; // the item's one pair
  kind: string;
  body: unknown;
  // Where the node is written: the root: pair, a parent's children list, or a parent's child: pair
  place: { pair: Pair } | { seq: YAMLSeq; index: number };
}

function nodeAt(item: unknown, place: At["place"]): At | null {
  const head = isMap(item) && item.items.length === 1 ? item.items[0] : undefined;
  if (!isMap(item) || !head) return null;
  return { item, head, kind: keyOf(head), body: head.value, place };
}

function childList(at: At): { seq: YAMLSeq } | { child: Pair } | null {
  const children = pairOf(at.body, "children");
  if (children && isSeq(children.value)) return { seq: children.value };
  const child = pairOf(at.body, "child");
  if (child) return { child };
  return null;
}

function find(root: YAMLMap, path: TreePath): At | null {
  const rootPair = pairOf(root, "root");
  if (!rootPair) return null;
  let at = nodeAt(rootPair.value, { pair: rootPair });
  for (const i of path) {
    if (!at) return null;
    const list = childList(at);
    if (!list) return null;
    if ("seq" in list) at = i < list.seq.items.length ? nodeAt(list.seq.items[i], { seq: list.seq, index: i }) : null;
    else at = i === 0 ? nodeAt(list.child.value, { pair: list.child }) : null;
  }
  return at;
}

function parse(text: string): { root: YAMLMap } | { error: string } {
  const doc = parseDocument(text);
  const [error] = doc.errors;
  if (error) return { error: `this text is not valid YAML yet: ${error.message}` };
  if (!isMap(doc.contents)) return { error: "the top of a tree file is a map (version, inputs, root, ...)" };
  return { root: doc.contents };
}

// ---- Text of a node, from column 0 ----

function dedent(text: string, column: number): string {
  return text
    .split("\n")
    .map((l, i) => (i === 0 ? l : l.slice(Math.min(column, l.length - l.trimStart().length))))
    .join("\n");
}
const indentRest = (text: string, by: number) =>
  text
    .split("\n")
    .map((l, i) => (i === 0 || l === "" ? l : " ".repeat(by) + l))
    .join("\n");
const indentAll = (text: string, by: number) =>
  text
    .split("\n")
    .map((l) => (l === "" ? l : " ".repeat(by) + l))
    .join("\n");

function sourceOf(text: string, n: unknown): string {
  const [start] = range(n);
  return dedent(text.slice(start, contentEnd(n)).replace(/\r\n/g, "\n"), columnOf(text, start));
}
function pairSource(text: string, p: Pair): string {
  const start = range(p.key)[0];
  return dedent(text.slice(start, pairEnd(text, p)).replace(/\r\n/g, "\n"), columnOf(text, start));
}

// The node over several lines: its own settings and its children each keep their text, except the children on `path`,
// which are written out the same way (path empty: this is the node a child goes into or comes out of)
function blockText(text: string, at: At, path: TreePath): string {
  const lines: string[] = [];
  const body = isMap(at.body) ? at.body : null;
  for (const p of body?.items ?? []) {
    const key = keyOf(p);
    if (key === "children" && isSeq(p.value)) {
      const items = p.value.items.map((c, i) => {
        const child = nodeAt(c, { seq: p.value as YAMLSeq, index: i });
        const t = child && path.length > 0 && path[0] === i ? blockText(text, child, path.slice(1)) : sourceOf(text, c);
        return "- " + indentRest(t, 2);
      });
      lines.push(items.length ? "children:\n" + indentAll(items.join("\n"), 2) : "children:");
    } else if (key === "child" && path.length > 0) {
      const child = nodeAt(p.value, { pair: p });
      lines.push("child:\n" + indentAll(child ? blockText(text, child, path.slice(1)) : sourceOf(text, p.value), 2));
    } else {
      lines.push(pairSource(text, p));
    }
  }
  return lines.length ? `${at.kind}:\n` + indentAll(lines.join("\n"), 2) : `${at.kind}:`;
}

// Puts `node` (from column 0) where `at` is written, in place of it
function replaceNode(text: string, at: At, node: string): string {
  const eol = eolOf(text);
  const [start] = range(at.item);
  const end = contentEnd(at.item);
  const out = (t: string) => t.replace(/\n/g, eol);
  if ("seq" in at.place || !at.item.flow) return apply(text, start, end, out(indentRest(node, columnOf(text, start))));
  // A flow node after its key (root: { ... }, child: { ... }) goes on the lines under it
  const key = at.place.pair.key;
  const colon = text.indexOf(":", range(key)[1]) + 1;
  return apply(text, colon, end, out("\n" + indentAll(node, columnOf(text, range(key)[0]) + 2)));
}

// Writes the nodes on the way to `path` over several lines where they are in flow style, so that a child can be added
// to or taken from the node at `path` line by line
function unflow(text: string, path: TreePath): EditResult {
  const parsed = parse(text);
  if ("error" in parsed) return parsed;
  for (let depth = 0; depth <= path.length; depth++) {
    const at = find(parsed.root, path.slice(0, depth));
    if (!at) return { error: "that node is no longer in the file" };
    const target = depth === path.length;
    const children = pairOf(at.body, "children");
    const flowBody = isFlow(at.body) || (target && isMap(at.body) && at.body.items.length === 0);
    if (
      at.item.flow ||
      flowBody ||
      (children && isFlow(children.value)) ||
      (!target && pairOf(at.body, "child") && isFlow(pairOf(at.body, "child")!.value))
    ) {
      return { text: replaceNode(text, at, blockText(text, at, path.slice(depth))) };
    }
  }
  return { text };
}

// ---- Adding, removing, moving ----

function addLines(text: string, after: number, lines: string): string {
  const eol = eolOf(text);
  const at = nextLine(text, after);
  const endsLine = at > 0 && text[at - 1] === "\n";
  return apply(text, at, at, (endsLine || at === 0 ? "" : eol) + lines.replace(/\n/g, eol) + eol);
}

// Inserts the node text (from column 0) as child `index` of the node at `parent` (block style by now)
function insertBlock(
  text: string,
  parent: TreePath,
  index: number,
  node: string,
  cls: "control" | "decorator",
): EditResult {
  const parsed = parse(text);
  if ("error" in parsed) return parsed;
  const at = find(parsed.root, parent);
  if (!at) return { error: "that node is no longer in the file" };
  const kindCol = columnOf(text, range(at.item)[0]);
  const firstOfBody = isMap(at.body) ? at.body.items[0] : undefined;
  const bodyEnd = isMap(at.body) && firstOfBody ? contentEnd(at.body) : pairEnd(text, at.head);
  const bodyCol = firstOfBody ? columnOf(text, range(firstOfBody.key)[0]) : kindCol + 2;
  const item = (col: number) => " ".repeat(col) + "- " + indentRest(node, col + 2);
  if (cls === "decorator") {
    if (pairOf(at.body, "child")) return { error: `${at.kind} is a decorator and already has its child` };
    // On the line under it: a node is a map, which cannot follow child: on the same line in block style
    return { text: addLines(text, bodyEnd, " ".repeat(bodyCol) + "child:\n" + indentAll(node, bodyCol + 2)) };
  }
  const children = pairOf(at.body, "children");
  if (!children) return { text: addLines(text, bodyEnd, " ".repeat(bodyCol) + "children:\n" + item(bodyCol + 2)) };
  if (!isSeq(children.value) || children.value.items.length === 0)
    return { text: addLines(text, pairEnd(text, children), item(columnOf(text, range(children.key)[0]) + 2)) };
  const seq = children.value;
  const first = range(seq.items[0])[0];
  const dashCol = columnOf(text, text.lastIndexOf("-", first));
  if (index >= seq.items.length) return { text: addLines(text, contentEnd(seq), item(dashCol)) };
  const before = lineStart(text, range(seq.items[index])[0]);
  return { text: apply(text, before, before, (item(dashCol) + "\n").replace(/\n/g, eolOf(text))) };
}

function classOf(kind: string, classes: ReadonlyMap<string, string>): string {
  return classes.get(kind) ?? "leaf";
}

// A node of `kind` from the palette goes in as child `index` of `parent`, or as the root when parent is null and the
// file has none. Its name is written: the kind, numbered past the names taken.
export function insertNode(
  text: string,
  parent: TreePath | null,
  index: number,
  node: string,
  classes: ReadonlyMap<string, string>,
): EditResult {
  const parsed = parse(text);
  if ("error" in parsed) return parsed;
  if (parent === null) {
    const rootPair = pairOf(parsed.root, "root");
    if (rootPair && !isNull(rootPair.value))
      return { error: "the tree has its root; drop the node into a control or decorator node" };
    if (rootPair) return { text: addLines(text, pairEnd(text, rootPair), indentAll(node, 2)) };
    return { text: addLines(text, contentEnd(parsed.root), "root:\n" + indentAll(node, 2)) };
  }
  const at = find(parsed.root, parent);
  if (!at) return { error: "that node is no longer in the file" };
  const cls = classOf(at.kind, classes);
  if (cls !== "control" && cls !== "decorator") return { error: `${at.kind} is a ${cls}: it has no children` };
  const flat = unflow(text, parent);
  if ("error" in flat) return flat;
  return insertBlock(flat.text, parent, index, node, cls);
}

function removeBlock(text: string, path: TreePath): EditResult {
  const parsed = parse(text);
  if ("error" in parsed) return parsed;
  const at = find(parsed.root, path);
  if (!at) return { error: "that node is no longer in the file" };
  if ("pair" in at.place) {
    const key = at.place.pair.key;
    return { text: apply(text, lineStart(text, range(key)[0]), nextLine(text, pairEnd(text, at.place.pair)), "") };
  }
  const start = lineStart(text, range(at.item)[0]);
  return { text: apply(text, start, nextLine(text, contentEnd(at.item)), "") };
}

// Removes the nodes with their children. Of a node and its descendant, the node is enough.
export function removeNodes(text: string, paths: TreePath[]): EditResult {
  const inside = (a: TreePath, b: TreePath) => a.length > b.length && b.every((v, i) => a[i] === v);
  const kept = paths.filter((p) => !paths.some((q) => inside(p, q)));
  // Later ones first, so that the earlier paths still hold
  kept.sort((a, b) => {
    for (let i = 0; i < Math.min(a.length, b.length); i++) if (a[i] !== b[i]) return b[i]! - a[i]!;
    return b.length - a.length;
  });
  for (const p of kept) {
    const flat = p.length ? unflow(text, p.slice(0, -1)) : { text };
    if ("error" in flat) return flat;
    const r = removeBlock(flat.text, p);
    if ("error" in r) return r;
    text = r.text;
  }
  return { text };
}

// The node's own text, for moving it (from column 0)
function nodeSource(text: string, path: TreePath): string | null {
  const parsed = parse(text);
  if ("error" in parsed) return null;
  const at = find(parsed.root, path);
  return at ? sourceOf(text, at.item) : null;
}

// Moves the node at `from` to be child `index` of `parent`; both paths as the file is now
export function moveNode(
  text: string,
  from: TreePath,
  parent: TreePath,
  index: number,
  classes: ReadonlyMap<string, string>,
): EditResult {
  if (from.length === 0) return { error: "the root stays the root" };
  if (parent.length >= from.length && from.every((v, i) => parent[i] === v))
    return { error: "a node cannot go inside itself" };
  const node = nodeSource(text, from);
  if (node === null) return { error: "that node is no longer in the file" };
  const fromParent = from.slice(0, -1);
  const fromIndex = from[from.length - 1]!; // from is not empty
  const same = fromParent.length === parent.length && fromParent.every((v, i) => parent[i] === v);
  if (same && (index === fromIndex || index === fromIndex + 1)) return { text };
  const removed = removeNodes(text, [from]);
  if ("error" in removed) return removed;
  // Where the parent and the place are once the node is gone
  const target = [...parent];
  const level = fromParent.length;
  const there = target[level];
  if (there !== undefined && fromParent.every((v, i) => target[i] === v) && there > fromIndex)
    target[level] = there - 1;
  const at = same && index > fromIndex ? index - 1 : index;
  return insertNode(removed.text, target, at, node, classes);
}

// ---- Settings of a node ----

// Text typed to be the value of a key in { ... }, as YAML reads it there: a comma, a bracket or a comment ends it.
// null: it is not one value
function readInFlow(typed: string): unknown {
  const { contents, errors } = parseDocument(`{ v: ${typed} }`);
  return errors.length === 0 && isMap(contents) && contents.items.length === 1 ? contents.items[0]!.value : null;
}

// A value as the user typed it: written as it is when YAML reads it back as that same plain value, quoted otherwise
// ({goal} would be a map; "{goal}" is a key)
export function valueText(typed: string): string {
  const t = typed.trim();
  const v = readInFlow(t);
  return isScalar(v) && t !== "" && stringify(v.value).trim() === t ? t : JSON.stringify(t);
}

// What is wrong with a value typed as YAML that is to stand in { ... }; null: nothing
export function flowValueProblem(typed: string): string | null {
  return readInFlow(typed) !== null
    ? null
    : 'not one YAML value: text with : , # [ ] { } or a quote in it goes in quotes, e.g. "a: b"';
}

// Sets (value: text as typed) or removes (value: null) one of the node's settings: a parameter, a port's value, name
export function setNodeKey(text: string, path: TreePath, key: string, value: string | null): EditResult {
  if (["children", "child"].includes(key)) return { error: `${key} is changed by moving nodes` };
  if (key === "name" && value !== null && !NAME.test(value.trim()))
    return { error: `'${value}' is not a node name: letters, digits and _, starting with a letter` };
  const parsed = parse(text);
  if ("error" in parsed) return parsed;
  const at = find(parsed.root, path);
  if (!at) return { error: "that node is no longer in the file" };
  return setInBody(text, at.body, at.head, key, value === null ? null : valueText(value));
}

// Sets (v: the text to write) or removes (v: null) a key of `body`, the value of `owner` (a node's settings, a header
// entry's fields): in place, on a line of its own, or in the flow map written again
function setInBody(text: string, body: unknown, owner: Pair, key: string, v: string | null): EditResult {
  const eol = eolOf(text);
  const pair = pairOf(body, key);
  if (pair && v !== null) {
    if (
      pair.value &&
      (pair.value as { range?: R }).range &&
      !isNull(pair.value) &&
      (isScalar(pair.value) || isFlow(pair.value))
    )
      return { text: apply(text, range(pair.value)[0], contentEnd(pair.value), v) };
    const colon = text.indexOf(":", range(pair.key)[1]) + 1;
    return { text: apply(text, colon, pairEnd(text, pair), " " + v) };
  }
  if (!pair && v === null) return { text };
  if (isFlow(body) || (isMap(body) && body.items.length === 0)) {
    // { a: 1, b: 2 }: written again from its pairs' text
    const pairs = (body as YAMLMap).items
      .filter((p) => keyOf(p) !== key)
      .map((p) => pairSource(text, p).replace(/\n\s*/g, " "));
    if (v !== null) pairs.push(`${key}: ${v}`);
    return { text: apply(text, range(body)[0], contentEnd(body), pairs.length ? `{ ${pairs.join(", ")} }` : "{}") };
  }
  if (isMap(body)) {
    if (v === null) {
      const start = lineStart(text, range(pair!.key)[0]);
      return { text: apply(text, start, nextLine(text, pairEnd(text, pair!)), "") };
    }
    const col = columnOf(text, range(body.items[0]!.key)[0]); // an empty map was written again above
    return { text: addLines(text, contentEnd(body), " ".repeat(col) + `${key}: ${v}`) };
  }
  // No settings at all (Kind: or Kind: null)
  if (v === null) return { text };
  const colon = text.indexOf(":", range(owner.key)[1]) + 1;
  return { text: apply(text, colon, pairEnd(text, owner), ` { ${key}: ${v} }`.replace(/\n/g, eol)) };
}

// The text of a new node from the palette (its name is written)
export function newNodeText(kind: string, name: string, extra: [string, string][] = []): string {
  const settings = [["name", name], ...extra].map(([k, v]) => `${k}: ${v}`).join(", ");
  return `${kind}: { ${settings} }`;
}

// The kind's name, numbered past the names taken (MoveTo, MoveTo_2, ...)
export function freeName(kind: string, taken: ReadonlySet<string>): string {
  if (!taken.has(kind)) return kind;
  for (let i = 2; ; i++) if (!taken.has(`${kind}_${i}`)) return `${kind}_${i}`;
}

// ---- Keys and the header (the data view) ----

export type Section = "inputs" | "outputs" | "blackboard" | "resources";
export type PortRef = { path: TreePath; port: string };
// A built-in node's parameters that name keys, by kind: their form (key: the bare name) and whether they must be there
export type KeyParams = ReadonlyMap<string, ReadonlyMap<string, { form: string; required: boolean }>>;

// Connects a node's port (or a built-in node's key parameter) to a key or resource: "{key}", or the bare name for a
// parameter of form key (entry, output_key)
export function connectPort(text: string, path: TreePath, port: string, key: string, form: string | null): EditResult {
  if (!NAME.test(key)) return { error: `'${key}' is not a key name: letters, digits and _, starting with a letter` };
  return setNodeKey(text, path, port, form === "key" ? key : `{${key}}`);
}

// Every setting of every node, with the node's path
function eachSetting(root: YAMLMap, visit: (path: TreePath, kind: string, pair: Pair) => void) {
  const walk = (at: At | null, path: TreePath) => {
    if (!at) return;
    for (const p of isMap(at.body) ? at.body.items : []) {
      const k = keyOf(p);
      if (!["name", "child", "children", "tree"].includes(k)) visit(path, at.kind, p);
    }
    const list = childList(at);
    if (!list) return;
    if ("seq" in list) list.seq.items.forEach((c, i) => walk(nodeAt(c, { seq: list.seq, index: i }), [...path, i]));
    else walk(nodeAt(list.child.value, { pair: list.child }), [...path, 0]);
  };
  const rootPair = pairOf(root, "root");
  if (rootPair) walk(nodeAt(rootPair.value, { pair: rootPair }), []);
}

const scalarString = (v: unknown) => (isScalar(v) && v.value !== null ? String(v.value) : null);
const samePath = (a: TreePath, b: TreePath) => a.length === b.length && a.every((v, i) => b[i] === v);
const skipped = (skip: readonly PortRef[], path: TreePath, port: string) =>
  skip.some((r) => r.port === port && samePath(r.path, path));

// The settings naming the key: "{key}" anywhere, the bare name in a built-in parameter of form key. skip: ports that
// name a resource, not a key (a resource is written "{map}" too)
function keyRefs(root: YAMLMap, name: string, params: KeyParams, skip: readonly PortRef[]) {
  const out: { path: TreePath; kind: string; pair: Pair; bare: boolean; builtin: { required: boolean } | null }[] = [];
  eachSetting(root, (path, kind, pair) => {
    const port = keyOf(pair);
    if (skipped(skip, path, port)) return;
    const v = scalarString(pair.value);
    const param = params.get(kind)?.get(port);
    const bare = param?.form === "key";
    if (v === (bare ? name : `{${name}}`))
      out.push({ path, kind, pair, bare, builtin: param ? { required: param.required } : null });
  });
  return out;
}

function entryOf(root: YAMLMap, section: Section, name: string): { section: Pair; entry: Pair } | null {
  const s = pairOf(root, section);
  const e = s && isMap(s.value) ? s.value.items.find((p) => keyOf(p) === name) : undefined;
  return s && e ? { section: s, entry: e } : null;
}

// Renames a key in this file: its declaration, every "{from}" and the bare name in entry / variable / output_key
export function renameKey(
  text: string,
  from: string,
  to: string,
  params: KeyParams,
  skip: readonly PortRef[] = [],
): EditResult {
  if (!NAME.test(to)) return { error: `'${to}' is not a key name: letters, digits and _, starting with a letter` };
  if (to === "status")
    return { error: "status is the behavior block's built-in output (the root's result); choose another name" };
  const parsed = parse(text);
  if ("error" in parsed) return parsed;
  const changes: [number, number, string][] = [];
  for (const section of ["inputs", "outputs", "blackboard"] as const) {
    const e = entryOf(parsed.root, section, from);
    if (e) changes.push([range(e.entry.key)[0], range(e.entry.key)[1], to]);
  }
  for (const r of keyRefs(parsed.root, from, params, skip))
    changes.push([range(r.pair.value)[0], contentEnd(r.pair.value), r.bare ? to : JSON.stringify(`{${to}}`)]);
  changes.sort((a, b) => b[0] - a[0]);
  for (const [s, e, t] of changes) text = apply(text, s, e, t);
  return { text };
}

// Removes an entry of a header section; the last one leaves the section an empty map, which fw check reads
function removeEntry(text: string, section: Section, name: string): EditResult {
  const parsed = parse(text);
  if ("error" in parsed) return parsed;
  const e = entryOf(parsed.root, section, name);
  if (!e) return { text };
  const map = e.section.value as YAMLMap;
  if (map.items.length === 1 || map.flow) {
    const pairs = map.items.filter((p) => p !== e.entry).map((p) => pairSource(text, p).replace(/\n\s*/g, " "));
    const colon = text.indexOf(":", range(e.section.key)[1]) + 1;
    return { text: apply(text, colon, pairEnd(text, e.section), pairs.length ? ` { ${pairs.join(", ")} }` : " {}") };
  }
  return { text: apply(text, lineStart(text, range(e.entry.key)[0]), nextLine(text, pairEnd(text, e.entry)), "") };
}

// Removes a key: its declaration and what connects to it; refused while a built-in node needs it
export function removeKey(text: string, name: string, params: KeyParams, skip: readonly PortRef[] = []): EditResult {
  const parsed = parse(text);
  if ("error" in parsed) return parsed;
  const refs = keyRefs(parsed.root, name, params, skip);
  const needed = refs.filter((r) => r.builtin?.required);
  if (needed.length > 0) {
    const where = needed
      .map((r) => `${r.kind}.${keyOf(r.pair)} (line ${lineOf(text, range(r.pair.key)[0])})`)
      .join(", ");
    return {
      error: `key '${name}' is what ${where} names; connect ${needed.length > 1 ? "them" : "it"} to another key first`,
    };
  }
  for (const r of refs) {
    const out = setNodeKey(text, r.path, keyOf(r.pair), null);
    if ("error" in out) return out;
    text = out.text;
  }
  for (const section of ["inputs", "outputs", "blackboard"] as const) {
    const out = removeEntry(text, section, name);
    if ("error" in out) return out;
    text = out.text;
  }
  return { text };
}

// Removes a resource of the tree and the ports that name it
export function removeResource(text: string, name: string, ports: readonly PortRef[]): EditResult {
  for (const r of ports) {
    const out = setNodeKey(text, r.path, r.port, null);
    if ("error" in out) return out;
    text = out.text;
  }
  return removeEntry(text, "resources", name);
}

function lineOf(text: string, at: number): number {
  return text.slice(0, at).split("\n").length;
}

// Adds an entry to a header section (fields: its flow map's text, { type: ... }); a new section goes before root:
export function addEntry(text: string, section: Section, name: string, fields: string): EditResult {
  if (!NAME.test(name)) return { error: `'${name}' is not a name: letters, digits and _, starting with a letter` };
  const parsed = parse(text);
  if ("error" in parsed) return parsed;
  if (entryOf(parsed.root, section, name)) return { error: `${section} has '${name}' already` };
  const line = `${name}: ${fields}`;
  const s = pairOf(parsed.root, section);
  if (!s) {
    const rootPair = pairOf(parsed.root, "root");
    const block = `${section}:\n  ${line}\n`.replace(/\n/g, eolOf(text));
    if (!rootPair) return { text: addLines(text, contentEnd(parsed.root), `${section}:\n  ${line}`) };
    const at = lineStart(text, range(rootPair.key)[0]);
    return { text: apply(text, at, at, block) };
  }
  const map = s.value;
  const first = isMap(map) && !map.flow ? map.items[0] : undefined;
  if (isMap(map) && first) {
    const col = columnOf(text, range(first.key)[0]);
    return { text: addLines(text, contentEnd(map), " ".repeat(col) + line) };
  }
  // Empty or in flow style: written out over lines
  const pairs = isMap(map) ? map.items.map((p) => pairSource(text, p).replace(/\n\s*/g, " ")) : [];
  const col = columnOf(text, range(s.key)[0]) + 2;
  const colon = text.indexOf(":", range(s.key)[1]) + 1;
  const lines = [...pairs, line].map((l) => "\n" + " ".repeat(col) + l).join("");
  return { text: apply(text, colon, pairEnd(text, s), lines.replace(/\n/g, eolOf(text))) };
}

// Sets or removes (null) a field of a header entry (a blackboard key's type or init), the value as typed
export function setEntryField(
  text: string,
  section: Section,
  name: string,
  field: string,
  value: string | null,
): EditResult {
  const parsed = parse(text);
  if ("error" in parsed) return parsed;
  const e = entryOf(parsed.root, section, name);
  if (!e) return { error: `${section} has no '${name}'` };
  return setInBody(text, e.entry.value, e.entry, field, value === null ? null : valueText(value));
}

// Sets or removes (null) a field of a header entry, the text written as it is (a queue's { depth: 4, policy: ... })
export function setEntryText(
  text: string,
  section: Section,
  name: string,
  field: string,
  v: string | null,
): EditResult {
  const parsed = parse(text);
  if ("error" in parsed) return parsed;
  const e = entryOf(parsed.root, section, name);
  if (!e) return { error: `${section} has no '${name}'` };
  return setInBody(text, e.entry.value, e.entry, field, v);
}

// A key moved from one header section to another, its fields written anew; from null: an implicit key, to null:
// the key stays only as what names it. What names it is not changed: the key's name stays.
export function moveEntry(
  text: string,
  name: string,
  from: Section | null,
  to: Section | null,
  fields: string,
): EditResult {
  if (from === to) return { text };
  const removed = from === null ? { text } : removeEntry(text, from, name);
  if ("error" in removed || to === null) return removed;
  return addEntry(removed.text, to, name, fields);
}

// Sets or removes (null) a field of the tree's tick: or sync:, the text written as it is. A setting left with no
// field goes; a new one goes before root:. field null: the setting goes, with all its fields.
export function setTreeSetting(
  text: string,
  setting: "tick" | "sync",
  field: string | null,
  v: string | null,
): EditResult {
  if (field === null && v !== null) return { error: "a setting is written field by field" };
  const parsed = parse(text);
  if ("error" in parsed) return parsed;
  const pair = pairOf(parsed.root, setting);
  if (!pair) {
    if (v === null) return { text };
    const line = `${setting}: { ${field!}: ${v} }`;
    const rootPair = pairOf(parsed.root, "root");
    if (!rootPair) return { text: addLines(text, contentEnd(parsed.root), line) };
    const at = lineStart(text, range(rootPair.key)[0]);
    return { text: apply(text, at, at, line + eolOf(text)) };
  }
  const others = isMap(pair.value) && field !== null ? pair.value.items.filter((p) => keyOf(p) !== field) : [];
  if (v === null && others.length === 0)
    return { text: apply(text, lineStart(text, range(pair.key)[0]), nextLine(text, pairEnd(text, pair)), "") };
  if (!isMap(pair.value)) {
    const colon = text.indexOf(":", range(pair.key)[1]) + 1;
    return v === null ? { text } : { text: apply(text, colon, pairEnd(text, pair), ` { ${field!}: ${v} }`) };
  }
  return setInBody(text, pair.value, pair, field!, v);
}

// Once no input is sync, sync: goes too (fw check: sync applies to a tree with sync inputs)
export function dropStaleSync(text: string): EditResult {
  const parsed = parse(text);
  if ("error" in parsed) return parsed;
  if (!pairOf(parsed.root, "sync")) return { text };
  const inputs = pairOf(parsed.root, "inputs")?.value;
  const anySync = isMap(inputs) && inputs.items.some((e) => scalarString(pairOf(e.value, "mode")?.value) === "sync");
  return anySync ? { text } : setTreeSetting(text, "sync", null, null);
}

// Edits one after another, each on the text the one before left; the first refusal stops them
export function chain(text: string, steps: ((text: string) => EditResult)[]): EditResult {
  for (const step of steps) {
    const r = step(text);
    if ("error" in r) return r;
    text = r.text;
  }
  return { text };
}
