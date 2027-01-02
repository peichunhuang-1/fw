// Changes to a graph file from the canvas. The syntax tree only finds the place; the change is made to those lines of
// text, because printing the tree again would touch every line that is aligned by hand.
import type { Pair, Scalar, YAMLMap, YAMLSeq } from "yaml";
import { isMap, isScalar, isSeq, parseDocument } from "yaml";
import { beforeFirst } from "../../shared/text";
import type { FileTap, FileTapKind, Target } from "../shared/protocol";
import type { QueuePolicy } from "../shared/queues";
import type { TopicChange } from "../shared/ros_topics";
import type { RosBinding } from "./manifest";
import type { Located, Splice } from "./yaml_spans";
import { appendTo, apply, contentEnd, cut, itemSpan, lineStart, movedEntry, nextLine, startOf } from "./yaml_spans";

export type EditResult = { text: string } | { error: string };

export function emptyGraphText(rosDistro: string): string {
  return `version: 1\nros_distro: ${scalarText(rosDistro, false)}\nboxes:\n  main:\n    blocks: {}\nedges: []\n`;
}

const NAME = /^[A-Za-z_][A-Za-z0-9_]*$/;
const BOX_NAME = /^[A-Za-z][A-Za-z0-9_]*$/; // a segment of a ROS name

const eolOf = (text: string) => (text.includes("\r\n") ? "\r\n" : "\n");

function parse(text: string) {
  const doc = parseDocument(text);
  const [error] = doc.errors;
  if (error) return { error: `this text is not valid YAML yet: ${error.message}` };
  if (doc.contents !== null && !isMap(doc.contents)) return { error: "the top of a graph file is a map" };
  return { root: doc.contents as YAMLMap | null };
}

const keyOf = (p: Pair) => (isScalar(p.key) ? String(p.key.value) : "");
const pairOf = (map: unknown, key: string) => (isMap(map) ? map.items.find((p) => keyOf(p) === key) : undefined);
const isEmptyValue = (v: unknown) =>
  v === null ||
  v === undefined ||
  (isScalar(v) && v.value === null) ||
  ((isMap(v) || isSeq(v)) && v.items.length === 0);
const colonAfter = (text: string, key: unknown) => text.indexOf(":", (key as Located).range[1]);

// ---- Adding ----

// `path` holds maps that may not exist yet; `entry` is the text that goes in the last one.
type Entry = { path: string[]; line: string }; // for a sequence the line starts with "- "

function nestedLines(e: Entry, column: number, eol: string): string {
  // The entry itself may run over several lines, which keep their indentation relative to the first
  const lines = [...e.path, e.line].flatMap((part, i, all) =>
    (i < all.length - 1 ? part + ":" : part).split("\n").map((l) => (l === "" ? "" : " ".repeat(column + i * 2) + l)),
  );
  return lines.join(eol);
}

function nestedFlow(e: Entry): string {
  const inner = e.line.startsWith("- ") ? `[${e.line.slice(2)}]` : `{ ${e.line} }`;
  return e.path.reduceRight((acc, part) => `{ ${part}: ${acc} }`, inner);
}

function insertLine(text: string, after: number, line: string): Splice {
  const eol = eolOf(text);
  const at = nextLine(text, after);
  const endsLine = at > 0 && text[at - 1] === "\n";
  return [at, at, (endsLine || at === 0 ? "" : eol) + line + eol];
}

function insertInto(text: string, coll: YAMLMap | YAMLSeq, e: Entry): Splice[] {
  if (coll.flow) {
    const item =
      e.path.length === 0
        ? e.line.replace(/^- /, "")
        : `${e.path[0]}: ${nestedFlow({ path: e.path.slice(1), line: e.line })}`;
    return appendTo(text, coll, item);
  }
  const at = contentEnd(coll);
  const column = startOf(coll) - lineStart(text, startOf(coll));
  return [insertLine(text, at, nestedLines(e, column, eolOf(text)))];
}

function fill(text: string, parent: YAMLMap, pair: Pair, e: Entry): Splice {
  const colon = colonAfter(text, pair.key);
  const v = pair.value as Located | null;
  if (parent.flow) return [colon + 1, v ? v.range[1] : colon + 1, " " + nestedFlow(e)];
  const column = startOf(pair.key) - lineStart(text, startOf(pair.key)) + 2;
  const lines = nestedLines(e, column, eolOf(text));
  // An empty {} or [] gives way to the block; a key with no value keeps whatever comment it has on its line
  if (v && !isScalar(v)) return [colon + 1, v.range[1], eolOf(text) + lines];
  if (isScalar(v) && v.source) return [colon + 1, v.range[1], eolOf(text) + lines]; // ~ or null
  return insertLine(text, colon, lines);
}

function place(text: string, root: YAMLMap | null, path: string[], line: string): Splice[] | string {
  if (!root || root.items.length === 0) {
    const eol = eolOf(text);
    const end = text.length;
    const sep = end === 0 || text.endsWith("\n") ? "" : eol;
    return [[end, end, sep + nestedLines({ path, line }, 0, eol) + eol]];
  }
  let map = root;
  for (const [i, key] of path.entries()) {
    const pair = pairOf(map, key);
    const rest: Entry = { path: path.slice(i + 1), line };
    if (!pair) return insertInto(text, map, { path: path.slice(i), line });
    if (isEmptyValue(pair.value)) return [fill(text, map, pair, rest)];
    if (isSeq(pair.value) && rest.path.length === 0) return insertInto(text, pair.value, rest);
    if (!isMap(pair.value)) return `'${path.slice(0, i + 1).join(".")}' is not the kind of value the canvas can add to`;
    if (rest.path.length === 0) return insertInto(text, pair.value, rest);
    map = pair.value;
  }
  return insertInto(text, map, { path: [], line });
}

function placed(text: string, root: YAMLMap | null, path: string[], line: string): EditResult {
  const s = place(text, root, path, line);
  return typeof s === "string" ? { error: s } : { text: apply(text, s) };
}

// What the names in the file are, wherever they are declared
interface Declared {
  pair: Pair;
  owner: YAMLMap;
  ownerKey: unknown;
  section: string;
  box: string | null;
}
function declared(root: YAMLMap | null): Declared[] {
  const out: Declared[] = [];
  const take = (section: Pair | undefined, name: string, box: string | null) => {
    if (section && isMap(section.value))
      for (const pair of section.value.items)
        out.push({ pair, owner: section.value, ownerKey: section.key, section: name, box });
  };
  const boxes = pairOf(root, "boxes")?.value;
  if (isMap(boxes)) {
    for (const box of boxes.items) {
      take(pairOf(box.value, "blocks"), "blocks", keyOf(box));
      take(pairOf(box.value, "resources"), "resources", keyOf(box));
    }
  }
  take(pairOf(root, "resources"), "resources", null);
  return out;
}

export function declaredNames(text: string): Set<string> {
  const p = parse(text);
  return new Set("error" in p ? [] : declared(p.root!).map((d) => keyOf(d.pair)));
}

// not_1, image_pub_2: the type's last part, with the first number nothing else has
export function freshName(type: string, taken: Set<string>): string {
  const last = type.split("/").pop() ?? "";
  const snake = last
    .replace(/([a-z0-9])([A-Z])/g, "$1_$2")
    .toLowerCase()
    .replace(/[^a-z0-9_]/g, "_");
  const base = /^[a-z_]/.test(snake) ? snake : `b_${snake}`;
  for (let i = 1; ; i++) if (!taken.has(`${base}_${i}`)) return `${base}_${i}`;
}

function boxToUse(root: YAMLMap | null, box: string | null): string | { error: string } {
  const boxes = pairOf(root, "boxes")?.value;
  if (box === null) {
    const first = isMap(boxes) ? boxes.items[0] : undefined;
    if (first) return keyOf(first);
    return "main";
  }
  return pairOf(boxes, box) ? box : { error: `there is no box '${box}' in this file` };
}

function boxForNew(root: YAMLMap | null, box: string): string | { error: string } {
  if (!BOX_NAME.test(box))
    return { error: `'${box}' cannot be a box's name: letters, digits and _, starting with a letter` };
  return pairOf(pairOf(root, "boxes")?.value, box) ? { error: `there is a box '${box}' already` } : box;
}

// newBox: `box` does not exist yet, and comes with the block
// `bind`: a ROS boundary block's topics or service, or an mcap driver's recording and topics, written on the same line
export function addBlock(
  text: string,
  box: string | null,
  name: string,
  kind: string,
  type: string,
  newBox = false,
  bind: RosBinding | null = null,
): EditResult {
  const p = parse(text);
  if ("error" in p) return { error: p.error! };
  if (declared(p.root!).some((d) => keyOf(d.pair) === name)) return { error: `'${name}' is already in this graph` };
  const inBox = newBox ? boxForNew(p.root!, box!) : boxToUse(p.root!, box);
  if (typeof inBox !== "string") return inBox;
  let more = "";
  if (bind?.files?.length) more += `, file: ${filesText(bind.files, true)}`;
  if (bind?.topics.length)
    more += `, topics: { ${bind.topics.map(([port, topic]) => `${port}: ${scalarText(topic, true)}`).join(", ")} }`;
  if (bind?.service)
    more += `, service: { name: ${scalarText(bind.service.name, true)}${bind.service.timeout ? `, timeout: ${bind.service.timeout}` : ""} }`;
  return placed(text, p.root!, ["boxes", inBox, "blocks"], `${name}: { ${kind}: ${scalarText(type, true)}${more} }`);
}

// One file as it is, several as a list
const filesText = (files: string[], inFlow: boolean): string =>
  files.length === 1 ? scalarText(files[0]!, inFlow) : `[${files.map((f) => scalarText(f, true)).join(", ")}]`;

// What a ROS boundary block or an mcap driver is bound to in the file: its topics by port, its service, its recordings
// (URIs). null: no such block.
export type RosBound = {
  topics: Map<string, string>;
  service: { name: string | null; timeout: string | null } | null;
  files: string[];
};
export function rosBoundOf(text: string, name: string): RosBound | null {
  const p = parse(text);
  if ("error" in p) return null;
  const d = declared(p.root!).find((x) => x.section === "blocks" && keyOf(x.pair) === name);
  if (!d) return null;
  const str = (v: unknown) => (isScalar(v) && v.value !== null ? String(v.value) : null);
  const topics = new Map<string, string>();
  const t = pairOf(d.pair.value, "topics")?.value;
  // A topic written in full ({ topic: /x, stamp: ... }) is bound to its topic
  if (isMap(t))
    for (const pair of t.items) {
      const v = isMap(pair.value) ? str(pairOf(pair.value, "topic")?.value) : str(pair.value);
      if (v) topics.set(keyOf(pair), v);
    }
  const s = pairOf(d.pair.value, "service")?.value;
  const service = isMap(s)
    ? { name: str(pairOf(s, "name")?.value), timeout: str(pairOf(s, "timeout")?.value) }
    : str(s) !== null
      ? { name: str(s), timeout: null }
      : null;
  const f = pairOf(d.pair.value, "file")?.value;
  const files = (isSeq(f) ? f.items : [f]).map(str).filter((x) => x !== null);
  return { topics, service, files };
}

// An mcap driver's recordings: in place of those it has, or added. Only those lines change.
export function setPlayedFiles(text: string, name: string, files: string[]): EditResult {
  const p = parse(text);
  if ("error" in p) return { error: p.error! };
  const d = declared(p.root!).find((x) => x.section === "blocks" && keyOf(x.pair) === name);
  if (!d || d.box === null) return { error: `there is no block '${name}' in a box of this file` };
  if (!isMap(d.pair.value)) return { error: `'${name}' is not written as a map: add its file in the text` };
  const written = filesText(files, d.pair.value.flow === true);
  const at = pairOf(d.pair.value, "file");
  if (!at) return placed(text, p.root!, ["boxes", d.box, "blocks", name], `file: ${written}`);
  // What is there goes whole, a list of a file a line too: the new one is on the key's own line
  const start = colonAfter(text, at.key) + 1;
  return { text: apply(text, [[start, at.value ? Math.max(start, contentEnd(at.value)) : start, " " + written]]) };
}

// use_sim_time: true, without which a graph with an mcap driver is refused: the clock is the recording's. After
// ros_distro: (or version:), as the guide writes it. Off is the default, so it is taken out rather than written.
export function setSimTime(text: string, on = true): EditResult {
  const p = parse(text);
  if ("error" in p) return { error: p.error! };
  const at = pairOf(p.root, "use_sim_time");
  if (!on)
    return at
      ? {
          text: apply(
            text,
            dropItems(text, p.root!, null, (i) => i === at),
          ),
        }
      : { text };
  if (at && isScalar(at.value) && at.value.value !== null) {
    if (at.value.value === true) return { text };
    const [start, end] = (at.value as unknown as Located).range;
    return { text: apply(text, [[start, end, "true"]]) };
  }
  if (at) return { error: "use_sim_time: is not true or false: change it in the text" };
  const head = p.root?.flow ? undefined : (pairOf(p.root, "ros_distro") ?? pairOf(p.root, "version"));
  if (!head) return placed(text, p.root, [], "use_sim_time: true");
  const pad = " ".repeat(startOf(head.key) - lineStart(text, startOf(head.key)));
  return { text: apply(text, [insertLine(text, contentEnd(head.value ?? head.key), `${pad}use_sim_time: true`)]) };
}

// Sets `key` in the block's `topics`, `service` or `sim` map: in place if it is there, added if not. Only those lines change.
export function setRosKey(
  text: string,
  name: string,
  map: "topics" | "service" | "sim" | "hardware",
  key: string,
  value: string,
): EditResult {
  const p = parse(text);
  if ("error" in p) return { error: p.error! };
  const d = declared(p.root!).find((x) => x.section === "blocks" && keyOf(x.pair) === name);
  if (!d || d.box === null) return { error: `there is no block '${name}' in a box of this file` };
  if (!isMap(d.pair.value)) return { error: `'${name}' is not written as a map: add its ${map} in the text` };
  const inner = pairOf(d.pair.value, map);
  if (inner && !isEmptyValue(inner.value) && !isMap(inner.value))
    return { error: `${name}.${map} is not a map: change it in the text` };
  const at = inner && isMap(inner.value) ? pairOf(inner.value, key) : undefined;
  const flow = d.pair.value.flow || (isMap(inner?.value) && inner.value.flow === true);
  if (at && isScalar(at.value)) {
    const [start, end] = (at.value as unknown as Located).range;
    return { text: apply(text, [[start, end, scalarText(value, !!flow)]]) };
  }
  // A topic written in full ({ topic: /x, stamp: ... }): its topic changes, the rest stays
  if (at && map === "topics" && isMap(at.value)) {
    const topic = pairOf(at.value, "topic");
    const inFlow = !!flow || at.value.flow === true;
    if (topic && isScalar(topic.value)) {
      const [start, end] = (topic.value as unknown as Located).range;
      return { text: apply(text, [[start, end, scalarText(value, inFlow)]]) };
    }
    if (topic) return { error: `${name}.${map}.${key}.topic is not a single value: change it in the text` };
    return placed(text, p.root!, ["boxes", d.box, "blocks", name, map, key], `topic: ${scalarText(value, inFlow)}`);
  }
  if (at) return { error: `${name}.${map}.${key} is not a single value: change it in the text` };
  return placed(text, p.root!, ["boxes", d.box, "blocks", name, map], `${key}: ${scalarText(value, !!flow)}`);
}

// The options of a ROS boundary's topic. One written as its name alone becomes { topic: <name>, ... }; what has nothing
// left goes with its last option: qos:, a TF output's port (it names no topic) and topics:
export function setTopicOptions(text: string, name: string, port: string, change: TopicChange): EditResult {
  const { depth } = change;
  if (depth !== undefined && depth !== null && (!Number.isInteger(depth) || depth < 1))
    return { error: "a topic's depth is a whole number, 1 or more" };
  const p = parse(text);
  if ("error" in p) return { error: p.error! };
  const d = declared(p.root!).find((x) => x.section === "blocks" && keyOf(x.pair) === name);
  if (!d || d.box === null) return { error: `there is no block '${name}' in a box of this file` };
  if (!isMap(d.pair.value)) return { error: `'${name}' is not written as a map: add its topics in the text` };
  const at = pairOf(pairOf(d.pair.value, "topics")?.value, port)?.value;
  const path = ["boxes", d.box, "blocks", name, "topics", port];
  const block = path.slice(0, 4);
  const options = (["stamp", "static", "reliability", "depth", "durability"] as const).flatMap((key) => {
    const value = change[key];
    const where = key === "stamp" || key === "static" ? path : [...path, "qos"];
    return value === undefined ? [] : [{ where, key, value: value === null ? null : String(value) }];
  });
  let out: EditResult = { text };
  if (isScalar(at) && at.value !== null) {
    if (options.every((o) => o.value === null)) return { text };
    const [start, end] = (at as unknown as Located).range;
    out = { text: apply(text, [[start, end, `{ topic: ${scalarText(String(at.value), true)} }`]]) };
  }
  for (const { where, key, value } of options)
    if (!("error" in out))
      out = value === null ? dropField(out.text, where, key, block.length) : setField(out.text, where, key, value);
  return out;
}

// An option of a ROS service's: its timeout, or how many calls of it wait for their answer at once; null takes it out
export function setServiceOption(
  text: string,
  name: string,
  key: "timeout" | "max_inflight",
  value: string | null,
): EditResult {
  if (value !== null) return setRosKey(text, name, "service", key, value);
  return dropBlockMapKey(text, name, "service", key);
}

// A block's own key, set to a single value: in place if it is there, added if not. Only those lines change.
function setBlockKey(text: string, name: string, key: string, value: string): EditResult {
  const p = parse(text);
  if ("error" in p) return { error: p.error! };
  const d = declared(p.root!).find((x) => x.section === "blocks" && keyOf(x.pair) === name);
  if (!d || d.box === null) return { error: `there is no block '${name}' in a box of this file` };
  if (!isMap(d.pair.value)) return { error: `'${name}' is not written as a map: add its ${key} in the text` };
  const at = pairOf(d.pair.value, key);
  if (at && isScalar(at.value) && at.value.value !== null) {
    const [start, end] = (at.value as unknown as Located).range;
    return { text: apply(text, [[start, end, scalarText(value, !!d.pair.value.flow)]]) };
  }
  if (at) return { error: `${name}.${key} is not a single value: change it in the text` };
  return placed(text, p.root!, ["boxes", d.box, "blocks", name], `${key}: ${scalarText(value, !!d.pair.value.flow)}`);
}

function dropBlockKeys(text: string, name: string, keys: string[]): EditResult {
  const p = parse(text);
  if ("error" in p) return { error: p.error! };
  const d = declared(p.root!).find((x) => x.section === "blocks" && keyOf(x.pair) === name);
  if (!d || !isMap(d.pair.value)) return { text };
  return {
    text: apply(
      text,
      dropItems(text, d.pair.value, d.pair.key, (i) => keys.includes(keyOf(i as Pair))),
    ),
  };
}

// What a block does once it is in error. report is the default, so it is taken out rather than written.
// restart_backoff, max_restarts and restart_window go with anything but restart, as fw check refuses them there;
// restart needs its backoff, which the framework does not choose.
export type OnError = "report" | "restart" | "stop_box";
export function setOnError(text: string, name: string, value: OnError, backoff: string | null = null): EditResult {
  if (value === "restart" && !backoff)
    return { error: "on_error: restart needs restart_backoff (how long to wait before each restart)" };
  const restartKeys = ["restart_backoff", "max_restarts", "restart_window"];
  let out = dropBlockKeys(
    text,
    name,
    value === "report" ? ["on_error", ...restartKeys] : value === "stop_box" ? restartKeys : [],
  );
  if (!("error" in out) && value !== "report") out = setBlockKey(out.text, name, "on_error", value);
  if (!("error" in out) && value === "restart") out = setBlockKey(out.text, name, "restart_backoff", backoff!);
  return out;
}

// `value` is the inside of the braces: "type: sample/Counts", or "plugin: data://x.db"
export function addResource(text: string, box: string | null, name: string, value: string, newBox = false): EditResult {
  const p = parse(text);
  if ("error" in p) return { error: p.error! };
  if (declared(p.root!).some((d) => keyOf(d.pair) === name)) return { error: `'${name}' is already in this graph` };
  const inBox = newBox ? boxForNew(p.root!, box!) : boxToUse(p.root!, box);
  if (typeof inBox !== "string") return inBox;
  return placed(text, p.root!, ["boxes", inBox, "resources"], `${name}: { ${value} }`);
}

// A resource's option (policy, store, keep, ...): set in place, added, or taken out (value null). Only those lines
// change.
export function setResourceKey(text: string, name: string, key: string, value: string | null): EditResult {
  const p = parse(text);
  if ("error" in p) return { error: p.error! };
  const d = declared(p.root!).find((x) => x.section === "resources" && keyOf(x.pair) === name);
  if (!d) return { error: `there is no resource '${name}' in this file` };
  if (!isMap(d.pair.value)) return { error: `'${name}' is not written as a map: change its ${key} in the text` };
  const at = pairOf(d.pair.value, key);
  if (value === null)
    return at
      ? {
          text: apply(
            text,
            dropItems(text, d.pair.value, d.pair.key, (i) => i === at),
          ),
        }
      : { text };
  // A URI is written quoted, as the guide writes store: "data://..."
  const written = value.includes("://") ? JSON.stringify(value) : scalarText(value, !!d.pair.value.flow);
  if (at && isScalar(at.value) && at.value.value !== null) {
    const [start, end] = (at.value as unknown as Located).range;
    return { text: apply(text, [[start, end, written]]) };
  }
  if (at) return { error: `${name}.${key} is not a single value: change it in the text` };
  const path = d.box === null ? ["resources", name] : ["boxes", d.box, "resources", name];
  return placed(text, p.root!, path, `${key}: ${written}`);
}

// ---- The simulated world (sim-protocol.md) ----

// A port of a block bound to one of the robot's resources, in the block's sim: (resource null: unbound; sim: goes
// with its last binding). Only those lines change, but for a block only in the world: it names no kind, its bindings
// are its ports, and with its last one it goes, its lines and taps too (remove)
export function setSimBinding(text: string, name: string, port: string, resource: string | null): EditResult {
  if (resource === null) {
    const p = parse(text);
    if ("error" in p) return { error: p.error! };
    const d = declared(p.root!).find((x) => x.section === "blocks" && keyOf(x.pair) === name);
    const block = d && isMap(d.pair.value) ? d.pair.value : undefined;
    const sim = block ? pairOf(block, "sim") : undefined;
    const worldOnly = block !== undefined && ![...BLOCK_KINDS, "subgraph"].some((k) => pairOf(block, k));
    if (worldOnly && sim && isMap(sim.value) && sim.value.items.length === 1 && pairOf(sim.value, port))
      return remove(text, { nodes: [name], edges: [] });
  }
  return setBlockMapKey(text, name, "sim", port, resource);
}

// A FW_HARDWARE field filled from another of the robot's entries: the block's hardware: field ->
// entry. null takes the field out, so that it reads the entry of its own name, and hardware: with its last field.
export function setHardwareMap(text: string, name: string, field: string, entry: string | null): EditResult {
  return setBlockMapKey(text, name, "hardware", field, entry);
}

// An input's queue: in the graph, over the one its block gives it. A depth alone keeps the block's policy. policy: left
// out it stays as written, null takes it out. null takes the input out of queue:, and queue: with its last input.
export interface QueueChange {
  depth: number;
  policy?: QueuePolicy | null;
}
export function setQueue(text: string, name: string, port: string, queue: QueueChange | null): EditResult {
  if (queue === null) return dropBlockMapKey(text, name, "queue", port);
  if (!Number.isInteger(queue.depth) || queue.depth < 1)
    return { error: "a queue's depth is a whole number, 1 or more" };
  const p = parse(text);
  if ("error" in p) return { error: p.error! };
  const d = declared(p.root!).find((x) => x.section === "blocks" && keyOf(x.pair) === name);
  if (!d || d.box === null) return { error: `there is no block '${name}' in a box of this file` };
  if (!isMap(d.pair.value)) return { error: `'${name}' is not written as a map: add its queue in the text` };
  const all = pairOf(d.pair.value, "queue");
  if (all && !isEmptyValue(all.value) && !isMap(all.value))
    return { error: `${name}.queue is not a map: change it in the text` };
  const at = pairOf(all?.value, port);
  const depth = String(queue.depth);
  const path = ["boxes", d.box, "blocks", name, "queue"];
  if (isMap(at?.value) && at.value.items.length > 0) {
    let out: EditResult = { text };
    const fields = { depth, ...(queue.policy !== undefined ? { policy: queue.policy } : {}) };
    for (const [key, value] of Object.entries(fields))
      if (!("error" in out)) out = setField(out.text, [...path, port], key, value);
    return out;
  }
  const value = queue.policy ? `{ depth: ${depth}, policy: ${queue.policy} }` : depth;
  if (at && !isEmptyValue(at.value)) {
    const [start, end] = (at.value as unknown as Located).range;
    return { text: apply(text, [[start, end, value]]) };
  }
  return at
    ? { error: `${name}.queue.${port} has no value: change it in the text` }
    : placed(text, p.root!, path, `${port}: ${value}`);
}

// One key of the map at `path`, which is there: set in place or added; null takes it out
function setField(text: string, path: string[], key: string, value: string | null): EditResult {
  const p = parse(text);
  if ("error" in p) return { error: p.error! };
  let map: unknown = p.root;
  for (const k of path) map = pairOf(map, k)?.value;
  const at = pairOf(map, key);
  if (value === null)
    return {
      text: at
        ? apply(
            text,
            dropItems(text, map as YAMLMap, null, (i) => i === at),
          )
        : text,
    };
  if (!at) return placed(text, p.root!, path, `${key}: ${value}`);
  if (!isScalar(at.value)) return { error: `${path.slice(3).join(".")}.${key} is not a single value` };
  const [start, end] = (at.value as unknown as Located).range;
  return { text: apply(text, [[start, end, value]]) };
}

// One key of the map at `path` taken out, and with the last one of a map the map itself; those of the first `keep` of the
// path stay
function dropField(text: string, path: string[], key: string, keep: number): EditResult {
  const p = parse(text);
  if ("error" in p) return { error: p.error! };
  const pairs: { map: YAMLMap; pair: Pair }[] = [];
  let map: unknown = p.root;
  for (const k of [...path, key]) {
    const pair = pairOf(map, k);
    if (!pair) return { text };
    pairs.push({ map: map as YAMLMap, pair });
    map = pair.value;
  }
  let i = pairs.length - 1;
  while (i > keep && pairs[i]!.map.items.length === 1) i--;
  const { map: from, pair } = pairs[i]!;
  return {
    text: apply(
      text,
      dropItems(text, from, null, (x) => x === pair),
    ),
  };
}

// One key of a block's map (its sim: or hardware:): set in place or added; null takes it out, and the map with its last
function setBlockMapKey(
  text: string,
  name: string,
  map: "sim" | "hardware",
  key: string,
  value: string | null,
): EditResult {
  return value === null ? dropBlockMapKey(text, name, map, key) : setRosKey(text, name, map, key, value);
}
function dropBlockMapKey(
  text: string,
  name: string,
  map: "sim" | "hardware" | "queue" | "service",
  key: string,
): EditResult {
  const p = parse(text);
  if ("error" in p) return { error: p.error! };
  const d = declared(p.root!).find((x) => x.section === "blocks" && keyOf(x.pair) === name);
  const inner = d && isMap(d.pair.value) ? pairOf(d.pair.value, map) : undefined;
  if (!inner || !isMap(inner.value) || !pairOf(inner.value, key)) return { text };
  if (inner.value.items.length === 1) return dropBlockKeys(text, name, [map]);
  return {
    text: apply(
      text,
      dropItems(text, inner.value, inner.key, (i) => keyOf(i as Pair) === key),
    ),
  };
}

// Where a block exists: null in both targets (targets: taken out), else only in these
export function setTargets(text: string, name: string, targets: Target[] | null): EditResult {
  if (targets === null) return dropBlockKeys(text, name, ["targets"]);
  if (targets.length === 0) return { error: `${name} would be in no target: give it real, sim or both` };
  const p = parse(text);
  if ("error" in p) return { error: p.error! };
  const d = declared(p.root!).find((x) => x.section === "blocks" && keyOf(x.pair) === name);
  if (!d || d.box === null) return { error: `there is no block '${name}' in a box of this file` };
  if (!isMap(d.pair.value)) return { error: `'${name}' is not written as a map: add its targets in the text` };
  const list = `[${targets.join(", ")}]`;
  const at = pairOf(d.pair.value, "targets");
  if (at && at.value) {
    const [start, end] = (at.value as unknown as Located).range;
    return { text: apply(text, [[start, end, list]]) };
  }
  return placed(text, p.root!, ["boxes", d.box, "blocks", name], `targets: ${list}`);
}

// A block only in the world (targets: [sim]), with one output bound to a resource: ground truth, say
export function addSimBlock(
  text: string,
  box: string | null,
  name: string,
  port: string,
  resource: string,
): EditResult {
  const p = parse(text);
  if ("error" in p) return { error: p.error! };
  if (declared(p.root!).some((d) => keyOf(d.pair) === name)) return { error: `'${name}' is already in this graph` };
  const inBox = boxToUse(p.root!, box);
  if (typeof inBox !== "string") return inBox;
  return placed(
    text,
    p.root!,
    ["boxes", inBox, "blocks"],
    `${name}: { sim: { ${port}: ${scalarText(resource, true)} }, targets: [sim] }`,
  );
}

// The graph's robot: robots: <name>: { kind, path, instance }. A graph has one robot: with another there already it is
// refused. sim: with the world's mode, when the graph has none and the robot comes from the world.
export function setRobot(
  text: string,
  name: string,
  kind: string,
  robotPath: string | null,
  instance: string | null,
  simMode: string | null = null,
): EditResult {
  const p = parse(text);
  if ("error" in p) return { error: p.error! };
  const robots = pairOf(p.root, "robots");
  if (robots && !isEmptyValue(robots.value) && !isMap(robots.value))
    return { error: "robots: is not a map: change it in the text" };
  const others = isMap(robots?.value) ? robots.value.items.map((i) => keyOf(i as Pair)).filter((k) => k !== name) : [];
  if (others.length > 0)
    return { error: `the graph has the robot ${others[0]} already: multi-robot is not supported yet` };
  if (isMap(robots?.value) && pairOf(robots.value, name)) return { text }; // there already
  const fields = [
    `kind: ${scalarText(kind, true)}`,
    ...(robotPath ? [`path: ${scalarText(robotPath, true)}`] : []),
    ...(instance ? [`instance: ${scalarText(instance, true)}`] : []),
  ];
  const entry = `${name}: { ${fields.join(", ")} }`;
  // A new robots: goes near the top, after ros_distro: (or version:), as the guide writes a graph; else at the end
  const head = robots || p.root!.flow ? undefined : (pairOf(p.root, "ros_distro") ?? pairOf(p.root, "version"));
  let out: EditResult;
  if (head) {
    const column = startOf(head.key) - lineStart(text, startOf(head.key));
    const pad = " ".repeat(column);
    out = {
      text: apply(text, [
        insertLine(text, contentEnd(head.value ?? head.key), `${pad}robots:${eolOf(text)}${pad}  ${entry}`),
      ]),
    };
  } else out = placed(text, p.root, ["robots"], entry);
  if ("error" in out || simMode === null) return out;
  const q = parse(out.text);
  if ("error" in q || pairOf(q.root, "sim")) return out;
  return setSimKey(out.text, "mode", simMode); // after robots:
}

// The world's settings (sim-protocol.md): sim: mode or step_timeout, set in place, added, or taken out (value null).
// A new sim: goes after robots:, as the guide writes it (sim: { mode: lockstep }). A sim: left with nothing goes too
// when a block bound to the world still gives the graph its sim target; else it stays as sim: {}, which does.
export function setSimKey(text: string, key: "mode" | "step_timeout", value: string | null): EditResult {
  const p = parse(text);
  if ("error" in p) return { error: p.error! };
  const sim = pairOf(p.root, "sim");
  if (sim && !isEmptyValue(sim.value) && !isMap(sim.value))
    return { error: "sim: is not a map: change it in the text" };
  const map = isMap(sim?.value) ? sim!.value : null;
  const at = map ? pairOf(map, key) : undefined;
  if (value === null) {
    if (!at) return { text };
    const bound = declared(p.root!).some(
      (d) => d.section === "blocks" && !isEmptyValue(pairOf(d.pair.value, "sim")?.value),
    );
    if (map!.items.length > 1 || !bound || p.root!.items.length === 1)
      return {
        text: apply(
          text,
          dropItems(text, map!, sim!.key, (i) => i === at),
        ),
      };
    return {
      text: apply(
        text,
        dropItems(text, p.root!, null, (i) => i === sim),
      ),
    };
  }
  const flow = map?.flow === true;
  if (at && isScalar(at.value) && at.value.value !== null) {
    const [start, end] = (at.value as unknown as Located).range;
    return { text: apply(text, [[start, end, scalarText(value, flow)]]) };
  }
  if (at) return { error: `sim: ${key} is not a single value: change it in the text` };
  if (sim) return placed(text, p.root, ["sim"], `${key}: ${scalarText(value, flow)}`);
  const line = `sim: { ${key}: ${scalarText(value, true)} }`;
  const robots = pairOf(p.root, "robots");
  if (robots && !p.root!.flow) {
    const column = startOf(robots.key) - lineStart(text, startOf(robots.key));
    return { text: apply(text, [insertLine(text, contentEnd(robots.value ?? robots.key), " ".repeat(column) + line)]) };
  }
  return placed(text, p.root, [], line);
}

// The world's instance the graph drives (a world with several robots of its kind): in the robots: entry, its one
// place. null takes it out.
export function setInstance(text: string, instance: string | null): EditResult {
  const p = parse(text);
  if ("error" in p) return { error: p.error! };
  const robots = pairOf(p.root, "robots");
  const entry = isMap(robots?.value) ? (robots.value.items[0] as Pair | undefined) : undefined;
  if (!entry) return { error: "the graph has no robot yet: Add robot… first (its instance is in its robots: entry)" };
  if (!isMap(entry.value)) return { error: `robots: ${keyOf(entry)} is not a map: change it in the text` };
  const at = pairOf(entry.value, "instance");
  if (instance === null)
    return {
      text: at
        ? apply(
            text,
            dropItems(text, entry.value, entry.key, (i) => keyOf(i as Pair) === "instance"),
          )
        : text,
    };
  const flow = entry.value.flow === true;
  if (at && isScalar(at.value)) {
    const [start, end] = (at.value as unknown as Located).range;
    return { text: apply(text, [[start, end, scalarText(instance, flow)]]) };
  }
  return placed(text, p.root, ["robots", String(keyOf(entry))], `instance: ${scalarText(instance, flow)}`);
}

// Change robot…: the graph's one robot is another. Its name in the graph stays (the robot:// lines name it); its kind,
// folder and instance are the new one's. A graph with no robots: entry gets one (Add robot…).
export function replaceRobot(
  text: string,
  kind: string,
  robotPath: string | null,
  instance: string | null,
): EditResult {
  const p = parse(text);
  if ("error" in p) return { error: p.error! };
  const robots = pairOf(p.root, "robots");
  const entry = isMap(robots?.value) ? (robots.value.items[0] as Pair | undefined) : undefined;
  if (!entry) return setRobot(text, instance ?? kind, kind, robotPath, instance);
  if (!entry.value || !(entry.value as unknown as Located).range)
    return { error: `robots: ${keyOf(entry)} has no value to change: change it in the text` };
  const fields = [
    `kind: ${scalarText(kind, true)}`,
    ...(robotPath ? [`path: ${scalarText(robotPath, true)}`] : []),
    ...(instance ? [`instance: ${scalarText(instance, true)}`] : []),
  ];
  const [start, end] = (entry.value as unknown as Located).range;
  return { text: apply(text, [[start, end, `{ ${fields.join(", ")} }`]]) };
}

// Written so that YAML reads it back as the same text, in a list on lines of its own or between [ ]
function scalarText(s: string, inFlow: boolean): string {
  const plain = !/^[\s"'&*!|>%@`{[#?-]|: |\s#|\s$/.test(s) && !(inFlow && /[,[\]{}]/.test(s));
  return plain ? s : JSON.stringify(s);
}

export function addEdge(text: string, from: string, to: string): EditResult {
  const p = parse(text);
  if ("error" in p) return { error: p.error! };
  const edges = pairOf(p.root, "edges")?.value;
  if (
    isSeq(edges) &&
    edges.items.some((item) => readEdge(item)?.from === from && readEdge(item)?.to.some((t) => t.text === to))
  )
    return { text }; // already there
  const inFlow = isSeq(edges) && edges.flow === true;
  return placed(text, p.root!, ["edges"], `- ${scalarText(`${from} -> ${to}`, inFlow)}`);
}

// A connection's qos: in the graph. A field left out stays as written, null takes it out; with neither left the
// qos: goes, and the QoS is the one its ports give. An edge of that one target gets it in place ('a -> b' is written as
// { from, to, qos } for it); a target written with others, whose qos would be theirs too, moves to an edge of its own
// with the same link
export interface EdgeQosChange {
  reliability?: "reliable" | "best_effort" | null;
  depth?: number | null;
}
export function setEdgeQos(text: string, from: string, to: string, qos: EdgeQosChange): EditResult {
  if (qos.depth !== undefined && qos.depth !== null && (!Number.isInteger(qos.depth) || qos.depth < 1))
    return { error: "a connection's depth is a whole number, 1 or more" };
  const p = parse(text);
  if ("error" in p) return { error: p.error! };
  const pair = pairOf(p.root, "edges");
  const edges = pair?.value;
  const item = isSeq(edges)
    ? edges.items.find((i) => {
        const e = readEdge(i);
        return e?.from === from && e.to.some((t) => t.text === to);
      })
    : undefined;
  if (!item || !isSeq(edges)) return { error: `there is no edge ${from} -> ${to} in this file` };
  const e = readEdge(item)!;
  const written = isMap(item) ? pairOf(item, "qos")?.value : undefined;
  const reliability =
    qos.reliability === undefined ? scalarString(pairOf(written, "reliability")?.value) : qos.reliability;
  const depth = qos.depth === undefined ? scalarString(pairOf(written, "depth")?.value) : qos.depth;
  const fields = [
    ...(reliability !== null ? [`reliability: ${reliability}`] : []),
    ...(depth !== null ? [`depth: ${depth}`] : []),
  ];
  const value = fields.length > 0 ? `{ ${fields.join(", ")} }` : null;
  if (e.to.length > 1) {
    if (!value && !(isMap(item) && pairOf(item, "qos"))) return { text }; // nothing written to take out
    // Out of the others, into one of its own; the others keep their qos
    const link = isMap(item) ? scalarString(pairOf(item, "link")?.value) : null;
    const parts = [
      `from: ${scalarText(from, true)}`,
      `to: ${scalarText(to, true)}`,
      ...(value ? [`qos: ${value}`] : []),
      ...(link ? [`link: ${link}`] : []),
    ];
    const out = apply(
      text,
      dropFromEdges(text, p.root!, (f, t) => f === from && t === to),
    );
    const again = parse(out);
    if ("error" in again) return { error: again.error! };
    const inFlow = isSeq(pairOf(again.root, "edges")?.value) && (pairOf(again.root, "edges")!.value as YAMLSeq).flow;
    return placed(out, again.root!, ["edges"], inFlow ? `{ ${parts.join(", ")} }` : `- { ${parts.join(", ")} }`);
  }
  if (isScalar(item)) {
    if (!value) return { text }; // nothing written to take out
    const [start, end] = (item as unknown as Located).range;
    return {
      text: apply(text, [
        [start, end, `{ from: ${scalarText(from, true)}, to: ${scalarText(to, true)}, qos: ${value} }`],
      ]),
    };
  }
  const map = item as YAMLMap;
  const at = pairOf(map, "qos");
  if (!value)
    return at
      ? {
          text: apply(
            text,
            dropItems(text, map, null, (i) => keyOf(i as Pair) === "qos"),
          ),
        }
      : { text };
  if (at) {
    const v = at.value as Located | null;
    const colon = colonAfter(text, at.key);
    return { text: apply(text, [[colon + 1, v ? v.range[1] : colon + 1, ` ${value}`]]) };
  }
  return { text: apply(text, insertInto(text, map, { path: [], line: `qos: ${value}` })) };
}

// ---- Taps ----

const TAP_KINDS: FileTapKind[] = ["output", "resource", "trace", "key", "probe"];
const scalarString = (v: unknown) => (isScalar(v) && v.value !== null ? String(v.value) : null);

function tapItemOf(item: unknown): FileTap | null {
  if (!isMap(item)) return null;
  const kind = TAP_KINDS.find((k) => scalarString(pairOf(item, k)?.value) !== null);
  if (!kind) return null;
  const on = (k: string) => {
    const v = pairOf(item, k)?.value;
    return isScalar(v) && v.value === true;
  };
  return {
    kind,
    ref: scalarString(pairOf(item, kind)?.value)!,
    record: on("record"),
    publish: on("publish"),
    period: scalarString(pairOf(item, "period")?.value),
  };
}

// The taps the file writes, and the boxes that set tap_record: true
export function tapsOf(text: string): { taps: FileTap[]; recording: string[] } {
  const p = parse(text);
  if ("error" in p) return { taps: [], recording: [] };
  const taps = pairOf(p.root, "taps")?.value;
  const boxes = pairOf(p.root, "boxes")?.value;
  return {
    taps: isSeq(taps) ? taps.items.map(tapItemOf).filter((t): t is FileTap => t !== null) : [],
    recording: isMap(boxes)
      ? boxes.items
          .filter((b) => {
            const v = pairOf(b.value, "tap_record")?.value;
            return isScalar(v) && v.value === true;
          })
          .map(keyOf)
      : [],
  };
}

// The boxes that write into the launch's session folder: tap_record: true, or a block whose path names {session}
export function recordersOf(text: string): string[] {
  const p = parse(text);
  const boxes = "error" in p ? undefined : pairOf(p.root, "boxes")?.value;
  if (!isMap(boxes)) return [];
  return boxes.items
    .filter((b) => {
      const v = pairOf(b.value, "tap_record")?.value;
      return (
        (isScalar(v) && v.value === true) ||
        JSON.stringify(isMap(b.value) ? b.value.toJSON() : null).includes("{session}")
      );
    })
    .map(keyOf);
}

// The block a tap is on, or the resource. Inside a sub-graph instance (<instance>/<block>.<port>, <instance>/<block>),
// the instance: the parent graph declares it, in its box.
const tapNode = (kind: FileTapKind, ref: string) =>
  kind === "key" || kind === "probe" || ((kind === "output" || kind === "trace") && ref.includes("/"))
    ? beforeFirst(ref, "/")
    : kind === "output"
      ? nodeOf(ref)
      : ref;

// Turns one switch of a tap on or off in the file. A tap with neither on is taken out; recording sets tap_record: true
// on the box it is in, which recording needs. period: a new resource tap's, which it must have.
export function setTap(
  text: string,
  kind: FileTapKind,
  ref: string,
  which: "record" | "publish",
  on: boolean,
  period: string | null = null,
): EditResult {
  let p = parse(text);
  if ("error" in p) return { error: p.error! };
  const node = tapNode(kind, ref);
  const owner = declared(p.root!).find((d) => keyOf(d.pair) === node);
  if (!owner) return { error: `there is no '${node}' in this file` };
  if (on && which === "record" && owner.box !== null) {
    const box = pairOf(pairOf(p.root, "boxes")?.value, owner.box)!;
    const flag = pairOf(box.value, "tap_record");
    if (!(isScalar(flag?.value) && flag.value.value === true)) {
      let r: EditResult;
      if (flag && isScalar(flag.value) && flag.value.value !== null) {
        const [start, end] = (flag.value as unknown as Located).range;
        r = { text: apply(text, [[start, end, "true"]]) };
      } else if (flag) {
        return { error: `box '${owner.box}' has a tap_record that is not true or false: change it in the text` };
      } else {
        r = placed(text, p.root!, ["boxes", owner.box], "tap_record: true");
      }
      if ("error" in r) return r;
      text = r.text;
      p = parse(text);
      if ("error" in p) return { error: p.error! };
    }
  }
  const pair = pairOf(p.root, "taps");
  if (pair && !isEmptyValue(pair.value) && !isSeq(pair.value))
    return { error: "taps: is not a list: change it in the text" };
  const list = isSeq(pair?.value) ? pair.value : null;
  const item = list?.items.find((i) => {
    const t = tapItemOf(i);
    return t?.kind === kind && t.ref === ref;
  }) as YAMLMap | undefined;
  if (!item) {
    if (!on) return { text };
    const parts = [
      `${kind}: ${scalarText(ref, true)}`,
      ...(kind === "resource" ? [`period: ${scalarText(period ?? "1s", true)}`] : []),
      `${which}: true`,
    ];
    return placed(text, p.root!, ["taps"], `- { ${parts.join(", ")} }`);
  }
  const now = tapItemOf(item)!;
  const other = which === "record" ? now.publish : now.record;
  if (!on && !other)
    return {
      text: apply(
        text,
        dropItems(text, list!, pair!.key, (i) => i === item),
      ),
    };
  const at = pairOf(item, which);
  if (on) {
    if (at && isScalar(at.value)) {
      const [start, end] = (at.value as unknown as Located).range;
      return { text: apply(text, [[start, end, "true"]]) };
    }
    if (at) return { error: `the tap's ${which} is not true or false: change it in the text` };
    return { text: apply(text, insertInto(text, item, { path: [], line: `${which}: true` })) };
  }
  return {
    text: at
      ? apply(
          text,
          dropItems(text, item, null, (i) => i === at),
        )
      : text,
  };
}

// ---- Removing ----

interface EdgeTarget {
  text: string;
  node: unknown; // the scalar of a { from, to } edge; null when it is part of an 'a -> [b, c]'
}
interface EdgeRead {
  from: string;
  to: EdgeTarget[];
  list: boolean; // written with several targets, even if only one is there
}

function readEdge(item: unknown): EdgeRead | null {
  if (isScalar(item) && typeof item.value === "string") {
    const arrow = item.value.indexOf("->");
    if (arrow < 0) return null;
    const rhs = item.value.slice(arrow + 2).trim();
    const list = rhs.startsWith("[") && rhs.endsWith("]");
    const to = (list ? rhs.slice(1, -1).split(",") : [rhs]).map((t) => ({ text: t.trim(), node: null }));
    return { from: item.value.slice(0, arrow).trim(), to, list };
  }
  if (!isMap(item)) return null;
  const from = pairOf(item, "from")?.value;
  const to = pairOf(item, "to")?.value;
  if (!isScalar(from) || typeof from.value !== "string") return null;
  if (isScalar(to) && typeof to.value === "string")
    return { from: from.value, to: [{ text: to.value, node: to }], list: false };
  if (!isSeq(to)) return null;
  const targets = to.items.filter((t): t is Scalar<string> => isScalar(t) && typeof t.value === "string");
  return { from: from.value, to: targets.map((t) => ({ text: t.value, node: t })), list: true };
}

// A URI is one node; anything else is a block or resource, up to the first dot
export function nodeOf(endpoint: string): string {
  if (endpoint.includes("://")) return endpoint;
  const dot = endpoint.indexOf(".");
  return dot < 0 ? endpoint : endpoint.slice(0, dot);
}

// Takes items out of a collection, with what each owns of the text (yaml_spans.ts)
function dropItems(text: string, coll: YAMLMap | YAMLSeq, key: unknown, drop: (item: unknown) => boolean): Splice[] {
  return cut(text, coll, key, drop);
}

// Which targets of an edge are left, as changes to its text
function dropFromEdges(text: string, root: YAMLMap | null, goes: (from: string, to: string) => boolean): Splice[] {
  const pair = pairOf(root, "edges");
  if (!pair || !isSeq(pair.value)) return [];
  const edges = pair.value;
  const whole = new Set<unknown>();
  const out: Splice[] = [];
  for (const item of edges.items) {
    const e = readEdge(item);
    if (!e) continue;
    const stay = e.to.filter((t) => !goes(e.from, t.text));
    if (stay.length === e.to.length) continue;
    if (stay.length === 0) {
      whole.add(item);
    } else if (isScalar(item)) {
      const inner = `${e.from} -> [${stay.map((t) => t.text).join(", ")}]`;
      const r = (item as unknown as Located).range;
      out.push([r[0], r[1], item.type === "PLAIN" ? inner : JSON.stringify(inner)]);
    } else {
      const toPair = pairOf(item, "to")!;
      out.push(
        ...dropItems(text, toPair.value as YAMLSeq, toPair.key, (t) => isScalar(t) && goes(e.from, String(t.value))),
      );
    }
  }
  out.push(...dropItems(text, edges, pair.key, (i) => whole.has(i)));
  return out;
}

export interface Removal {
  nodes: string[]; // blocks, resources or URIs; their edges and taps go with them, and their place in a group
  edges: { from: string; to: string }[];
  boxes?: string[]; // with all that is in them
  groups?: string[]; // the groups only: their blocks stay
}

export function remove(text: string, what: Removal): EditResult {
  const p = parse(text);
  if ("error" in p) return { error: p.error! };
  const root = p.root!;
  const goingBoxes = new Set(what.boxes ?? []);
  const all = declared(root);
  const nodes = new Set([
    ...what.nodes,
    ...all.filter((d) => d.box !== null && goingBoxes.has(d.box)).map((d) => keyOf(d.pair)),
  ]);
  const edges = new Set(what.edges.map((e) => `${e.from}\0${e.to}`));
  const splices = dropFromEdges(
    text,
    root,
    (from, to) => edges.has(`${from}\0${to}`) || nodes.has(nodeOf(from)) || nodes.has(nodeOf(to)),
  );

  // Each map that loses names, once
  const maps = new Map<YAMLMap, Pair>();
  const boxes = pairOf(root, "boxes")?.value;
  const sections: Pair[] = [];
  if (isMap(boxes)) {
    for (const box of boxes.items) {
      if (goingBoxes.has(keyOf(box))) continue; // goes as a whole, below
      for (const section of ["blocks", "resources"]) {
        const found = pairOf(box.value, section);
        if (found) sections.push(found);
      }
    }
    if (goingBoxes.size > 0)
      splices.push(...dropItems(text, boxes, pairOf(root, "boxes")!.key, (b) => goingBoxes.has(keyOf(b as Pair))));
  }
  const top = pairOf(root, "resources");
  if (top) sections.push(top);
  for (const section of sections) if (isMap(section.value)) maps.set(section.value, section);
  for (const [map, section] of maps)
    splices.push(...dropItems(text, map, section.key, (i) => nodes.has(keyOf(i as Pair))));

  // Groups: the ones asked for go, and so does one whose every block goes; the others lose those blocks
  const groups = pairOf(root, "groups");
  if (groups && isMap(groups.value)) {
    const goingGroups = new Set(what.groups ?? []);
    const emptied = (g: Pair) => {
      const list = pairOf(g.value, "blocks")?.value;
      return isSeq(list) && list.items.length > 0 && list.items.every((i) => isScalar(i) && nodes.has(String(i.value)));
    };
    splices.push(
      ...dropItems(text, groups.value, groups.key, (g) => goingGroups.has(keyOf(g as Pair)) || emptied(g as Pair)),
    );
    for (const g of groups.value.items) {
      if (goingGroups.has(keyOf(g)) || emptied(g)) continue;
      const list = pairOf(g.value, "blocks");
      if (list && isSeq(list.value))
        splices.push(...dropItems(text, list.value, list.key, (i) => isScalar(i) && nodes.has(String(i.value))));
    }
  }
  const taps = pairOf(root, "taps");
  if (taps && isSeq(taps.value)) {
    splices.push(
      ...dropItems(text, taps.value, taps.key, (t) => {
        const output = pairOf(t, "output")?.value;
        const resource = pairOf(t, "resource")?.value;
        const trace = pairOf(t, "trace")?.value; // a tree's trace: the block
        const key = pairOf(t, "key")?.value; // a tree's key: block/key
        const probe = pairOf(t, "probe")?.value; // a sub-graph instance's probe: instance/name
        if (isScalar(probe) && nodes.has(beforeFirst(String(probe.value), "/"))) return true;
        if (
          isScalar(output) &&
          (nodes.has(nodeOf(String(output.value))) || nodes.has(beforeFirst(String(output.value), "/")))
        )
          return true;
        if (isScalar(trace) && nodes.has(beforeFirst(String(trace.value), "/"))) return true; // a block, or inside an instance
        if (isScalar(key) && nodes.has(beforeFirst(String(key.value), "/"))) return true;
        return isScalar(resource) && nodes.has(String(resource.value));
      }),
    );
  }
  return { text: apply(text, splices) };
}

// The taps' names rewritten in place: what `to` gives for a tap's output, trace, key or probe (null: left as it is).
// The rest of each tap (its switches, period, comments) stays as written.
export function retargetTaps(
  text: string,
  to: (field: "output" | "trace" | "key" | "probe", name: string) => string | null,
): EditResult {
  const p = parse(text);
  if ("error" in p) return { error: p.error! };
  const taps = pairOf(p.root, "taps")?.value;
  if (!isSeq(taps)) return { text };
  const splices: Splice[] = [];
  for (const t of taps.items) {
    if (!isMap(t)) continue;
    for (const field of ["output", "trace", "key", "probe"] as const) {
      const v = pairOf(t, field)?.value;
      if (!isScalar(v) || typeof v.value !== "string") continue;
      const now = to(field, v.value);
      if (now === null || now === v.value) continue;
      const [start, end] = (v as unknown as Located).range;
      splices.push([start, end, scalarText(now, t.flow === true || taps.flow === true)]);
    }
  }
  return { text: apply(text, splices) };
}

// ---- Boxes ----

export function boxNames(text: string): string[] {
  const p = parse(text);
  if ("error" in p) return [];
  const boxes = pairOf(p.root, "boxes")?.value;
  return isMap(boxes) ? boxes.items.map(keyOf) : [];
}

export function addBox(text: string, name: string): EditResult {
  const p = parse(text);
  if ("error" in p) return { error: p.error! };
  const inBox = boxForNew(p.root!, name);
  if (typeof inBox !== "string") return inBox;
  return placed(text, p.root!, ["boxes", name], "blocks: {}");
}

export function renameBox(text: string, from: string, to: string): EditResult {
  const p = parse(text);
  if ("error" in p) return { error: p.error! };
  const own = pairOf(pairOf(p.root, "boxes")?.value, from);
  if (!own) return { error: `there is no box '${from}' in this file` };
  if (from === to) return { text };
  const fresh = boxForNew(p.root!, to);
  if (typeof fresh !== "string") return fresh;
  const r = (own.key as Located).range;
  return { text: apply(text, [[r[0], r[1], to]]) };
}

// Anything on the way to the new place written between { } means the entry goes inside it: the first such collection
function flowOnTheWay(root: YAMLMap | null, path: string[]): YAMLMap | YAMLSeq | null {
  let map: unknown = root;
  for (const part of path) {
    if (!isMap(map)) return null;
    if (map.flow) return map;
    const pair = pairOf(map, part);
    if (!pair) return null;
    map = pair.value;
  }
  return (isMap(map) || isSeq(map)) && map.flow === true && map.items.length > 0 ? map : null;
}

function moveOne(text: string, name: string, box: string): EditResult {
  const p = parse(text);
  if ("error" in p) return { error: p.error! };
  const root = p.root!;
  const from = declared(root).find((d) => keyOf(d.pair) === name);
  if (!from) return { error: `there is no '${name}' in this file` };
  if (from.box === box) return { text };
  if (!pairOf(pairOf(root, "boxes")?.value, box)) return { error: `there is no box '${box}' in this file` };

  // What it owns goes with it, written as the place it goes to writes (yaml_spans.ts)
  const path = ["boxes", box, from.section];
  const span = itemSpan(text, from.owner, from.pair);
  const target = place(text, root, path, movedEntry(text, from.owner, span, flowOnTheWay(root, path)));
  if (typeof target === "string") return { error: target };
  // At the same offset the taking out comes first: it applies to the text as it is (see apply)
  return { text: apply(text, [...dropItems(text, from.owner, from.ownerKey, (i) => i === from.pair), ...target]) };
}

// What the blocks own of comments (yaml_spans.ts), for what writes them elsewhere: Extract to Subgraph…
export function blockComments(
  text: string,
  names: readonly string[],
): Map<string, { above: string[]; commented: boolean }> {
  const out = new Map<string, { above: string[]; commented: boolean }>();
  const p = parse(text);
  if ("error" in p) return out;
  for (const d of declared(p.root!)) {
    const name = keyOf(d.pair);
    if (d.section !== "blocks" || !names.includes(name)) continue;
    const span = itemSpan(text, d.owner, d.pair);
    out.set(name, { above: span.above, commented: span.commented });
  }
  return out;
}

export function moveToBox(text: string, names: string[], box: string): EditResult {
  let now = text;
  for (const name of names) {
    const r = moveOne(now, name, box);
    if ("error" in r) return r;
    now = r.text;
  }
  return { text: now };
}

// ---- Replacing ----

const BLOCK_KINDS = ["algorithm", "driver", "device", "ros", "transport", "tree"];

// The line's kind and type, nothing else: the name and the other keys stay, and fw check says which no longer fit
export function replaceBlock(text: string, name: string, kind: string, type: string): EditResult {
  const p = parse(text);
  if ("error" in p) return { error: p.error! };
  const own = declared(p.root!).find((d) => d.section === "blocks" && keyOf(d.pair) === name);
  if (!own) return { error: `there is no block '${name}' in this file` };
  const pair = BLOCK_KINDS.map((k) => pairOf(own.pair.value, k)).find((x) => x !== undefined);
  if (!pair || !isScalar(pair.value)) return { error: `'${name}' does not say what kind of block it is` };
  const key = (pair.key as Located).range;
  const value = (pair.value as unknown as Located).range;
  return {
    text: apply(text, [
      [key[0], key[1], kind],
      [value[0], value[1], scalarText(type, (own.pair.value as YAMLMap).flow === true)],
    ]),
  };
}

// ---- Renaming ----

export function rename(text: string, from: string, to: string): EditResult {
  if (!NAME.test(to)) return { error: `'${to}' cannot be a name: letters, digits and _, not starting with a digit` };
  const p = parse(text);
  if ("error" in p) return { error: p.error! };
  const root = p.root!;
  const all = declared(root);
  const own = all.filter((d) => keyOf(d.pair) === from);
  if (own.length === 0) return { error: `there is no '${from}' in this file` };
  if (from === to) return { text };
  if (all.some((d) => keyOf(d.pair) === to)) return { error: `'${to}' is already in this graph` };

  const splices: Splice[] = own.map((d) => {
    const r = (d.pair.key as Located).range;
    return [r[0], r[1], to];
  });
  // The name as a whole, at the start of an endpoint: not x.name, not config://name.yaml, not name_2
  const esc = from.replace(/[.*+?^${}()|[\]\\]/g, "\\$&");
  const inEndpoint = new RegExp(`(?<![\\w/:.#-])${esc}(?![\\w/:#-])`, "g");
  const inScalar = (n: unknown) => {
    if (!isScalar(n) || typeof n.value !== "string") return;
    const r = (n as unknown as Located).range;
    const source = text.slice(r[0], r[1]);
    const changed = source.replace(inEndpoint, to);
    if (changed !== source) splices.push([r[0], r[1], changed]);
  };

  const edges = pairOf(root, "edges")?.value;
  if (isSeq(edges)) {
    for (const e of edges.items) {
      if (isScalar(e)) {
        inScalar(e);
      } else if (isMap(e)) {
        inScalar(pairOf(e, "from")?.value);
        const t = pairOf(e, "to")?.value;
        if (isSeq(t)) t.items.forEach(inScalar);
        else inScalar(t);
      }
    }
  }
  const taps = pairOf(root, "taps")?.value;
  if (isSeq(taps)) {
    // A tree's trace names its block, a tree's key is block/key: the name before the slash is the block's. Inside a
    // sub-graph instance an output or trace is <instance>/<block>...: the name before the slash is the instance's.
    const inTreeTap = (v: unknown, keyed: boolean) => {
      if (!isScalar(v) || typeof v.value !== "string") return;
      if (keyed ? !v.value.startsWith(from + "/") : v.value !== from) return;
      const r = (v as unknown as Located).range;
      const at = r[0] + text.slice(r[0], r[1]).indexOf(from);
      splices.push([at, at + from.length, to]);
    };
    for (const t of taps.items) {
      inScalar(pairOf(t, "output")?.value);
      inScalar(pairOf(t, "resource")?.value);
      inTreeTap(pairOf(t, "trace")?.value, false);
      inTreeTap(pairOf(t, "trace")?.value, true);
      inTreeTap(pairOf(t, "output")?.value, true);
      inTreeTap(pairOf(t, "key")?.value, true);
      inTreeTap(pairOf(t, "probe")?.value, true);
    }
  }
  const groups = pairOf(root, "groups")?.value; // a group lists its blocks by name
  if (isMap(groups))
    for (const g of groups.items) {
      const list = pairOf(g.value, "blocks")?.value;
      if (isSeq(list)) list.items.forEach(inScalar);
    }
  return { text: apply(text, splices) };
}

// ---- Groups ----

export interface GroupSettings {
  period: string;
  jitterWarn?: string | null; // as written: 10%
  rtPriority?: number | null;
  cpu?: number | null;
}

export function groupNames(text: string): string[] {
  const p = parse(text);
  if ("error" in p) return [];
  const groups = pairOf(p.root, "groups")?.value;
  return isMap(groups) ? groups.items.map(keyOf) : [];
}

// One line, so the file shows the group at a glance: arm_loop: { period: 2ms, blocks: [enc, pid, motor] }
export function addGroup(text: string, name: string, blocks: string[], s: GroupSettings): EditResult {
  if (!BOX_NAME.test(name))
    return { error: `'${name}' cannot be a group's name: letters, digits and _, starting with a letter` };
  const p = parse(text);
  if ("error" in p) return { error: p.error! };
  if (groupNames(text).includes(name)) return { error: `there is a group '${name}' already` };
  const fields = [`period: ${s.period}`, `blocks: [${blocks.join(", ")}]`];
  if (s.jitterWarn) fields.push(`jitter_warn: ${s.jitterWarn}`);
  if (s.rtPriority != null) fields.push(`rt_priority: ${s.rtPriority}`);
  if (s.cpu != null) fields.push(`cpu: ${s.cpu}`);
  return placed(text, p.root!, ["groups"], `${name}: { ${fields.join(", ")} }`);
}

function groupPair(root: YAMLMap | null, name: string): Pair | undefined {
  return pairOf(pairOf(root, "groups")?.value, name);
}

// Its blocks, written again as one list; the rest of its lines stay
export function setGroupBlocks(text: string, name: string, blocks: string[]): EditResult {
  const p = parse(text);
  if ("error" in p) return { error: p.error! };
  const g = groupPair(p.root!, name);
  if (!g || !isMap(g.value)) return { error: `there is no group '${name}' written as a map in this file` };
  if (blocks.length === 0) return remove(text, { nodes: [], edges: [], groups: [name] });
  const list = `[${blocks.join(", ")}]`;
  const at = pairOf(g.value, "blocks");
  if (!at) return setGroupKey(text, name, "blocks", list);
  const colon = colonAfter(text, at.key);
  const end = at.value ? contentEnd(at.value) : colon + 1;
  return { text: apply(text, [[colon + 1, end, " " + list]]) };
}

// A single value of a group: in place if it is there, added if not; null takes it out
export function setGroupKey(text: string, name: string, key: string, value: string | null): EditResult {
  const p = parse(text);
  if ("error" in p) return { error: p.error! };
  const g = groupPair(p.root!, name);
  if (!g || !isMap(g.value)) return { error: `there is no group '${name}' written as a map in this file` };
  const at = pairOf(g.value, key);
  if (value === null)
    return at
      ? {
          text: apply(
            text,
            dropItems(text, g.value, g.key, (i) => i === at),
          ),
        }
      : { text };
  if (at && at.value && (isScalar(at.value) || key === "blocks")) {
    const colon = colonAfter(text, at.key);
    return { text: apply(text, [[colon + 1, contentEnd(at.value), " " + value]]) };
  }
  if (at) return { error: `${name}.${key} is not a single value: change it in the text` };
  return placed(text, p.root!, ["groups", name], `${key}: ${value}`);
}

// A single value of a box (workers): in place if it is there, added if not; null takes it out
export function setBoxKey(text: string, name: string, key: string, value: string | null): EditResult {
  const p = parse(text);
  if ("error" in p) return { error: p.error! };
  const b = pairOf(pairOf(p.root, "boxes")?.value, name);
  if (!b || !isMap(b.value)) return { error: `there is no box '${name}' written as a map in this file` };
  const at = pairOf(b.value, key);
  if (value === null)
    return at
      ? {
          text: apply(
            text,
            dropItems(text, b.value, b.key, (i) => i === at),
          ),
        }
      : { text };
  if (at && at.value && isScalar(at.value)) {
    const colon = colonAfter(text, at.key);
    return { text: apply(text, [[colon + 1, contentEnd(at.value), " " + value]]) };
  }
  if (at) return { error: `${name}.${key} is not a single value: change it in the text` };
  return placed(text, p.root!, ["boxes", name], `${key}: ${value}`);
}

// The smallest single change from one text to the other, so undo and the rest of the file stay as they were
export function minimalChange(before: string, after: string): { start: number; end: number; text: string } | null {
  if (before === after) return null;
  let start = 0;
  const shorter = Math.min(before.length, after.length);
  while (start < shorter && before[start] === after[start]) start++;
  let tail = 0;
  while (tail < shorter - start && before[before.length - 1 - tail] === after[after.length - 1 - tail]) tail++;
  return { start, end: before.length - tail, text: after.slice(start, after.length - tail) };
}

// ---- A sub-graph file's ports ----

// Which key of a port names its inner ends: data goes in to them, or out from them
const PORT_KEY: Record<string, "to" | "from"> = {
  inputs: "to",
  resources: "to",
  serves: "to",
  outputs: "from",
  calls: "from",
};

// The value that lists a port's inner ends (a scalar or a list), and the key it is under
// (end: PORT_KEY's value for the side)
function portEnds(item: Pair, end: "to" | "from"): { value: unknown; key: unknown } {
  const spec = item.value;
  if (isMap(spec)) {
    const pair = pairOf(spec, end);
    return { value: pair?.value, key: pair?.key };
  }
  return { value: spec, key: item.key };
}

// Expose an inner block.port as a port of the sub-graph (side: inputs, outputs, resources, calls or serves). A name
// taken by an input, resource or serve of the same side gets one more inner end: one input can feed several blocks.
export function addSubgraphPort(text: string, side: string, name: string, end: string): EditResult {
  const key = PORT_KEY[side];
  if (!key) return { error: `a sub-graph has no '${side}' ports` };
  if (!NAME.test(name))
    return { error: `'${name}' cannot be a port's name: letters, digits and _, not starting with a digit` };
  const p = parse(text);
  if ("error" in p) return { error: p.error! };
  const ports = pairOf(p.root, "ports")?.value;
  for (const s of Object.keys(PORT_KEY)) {
    const item = pairOf(pairOf(ports, s)?.value, name);
    if (!item) continue;
    if (s !== side || key !== "to") return { error: `the sub-graph has a port '${name}' already (${s})` };
    const { value } = portEnds(item, key);
    if (isScalar(value)) {
      if (String(value.value) === end) return { text };
      const r = (value as unknown as Located).range;
      return { text: apply(text, [[r[0], r[1], `[${text.slice(r[0], r[1])}, ${scalarText(end, true)}]`]]) };
    }
    if (isSeq(value)) {
      if (value.items.some((i) => isScalar(i) && String(i.value) === end)) return { text };
      return {
        text: apply(text, insertInto(text, value, { path: [], line: `- ${scalarText(end, value.flow === true)}` })),
      };
    }
    return { error: `port '${name}' is not written as the canvas can add to` };
  }
  return placed(text, p.root!, ["ports", side], `${name}: { ${key}: ${scalarText(end, true)} }`);
}

// Takes inner ends out of the sub-graph's ports, and a port whose every end goes with them
export function dropSubgraphPortEnds(
  text: string,
  drop: (side: string, name: string, end: string) => boolean,
): EditResult {
  const p = parse(text);
  if ("error" in p) return { error: p.error! };
  const ports = pairOf(p.root, "ports")?.value;
  const splices: Splice[] = [];
  for (const [side, end] of Object.entries(PORT_KEY)) {
    const sidePair = pairOf(ports, side);
    if (!sidePair || !isMap(sidePair.value)) continue;
    const whole = new Set<unknown>();
    for (const item of sidePair.value.items) {
      const name = keyOf(item);
      const { value, key } = portEnds(item, end);
      const goes = (i: unknown) => isScalar(i) && drop(side, name, String(i.value));
      if (isScalar(value)) {
        if (goes(value)) whole.add(item);
      } else if (isSeq(value)) {
        const kept = value.items.filter((i) => !goes(i));
        if (kept.length === 0) whole.add(item);
        else if (kept.length < value.items.length) splices.push(...dropItems(text, value, key, goes));
      }
    }
    splices.push(...dropItems(text, sidePair.value, sidePair.key, (i) => whole.has(i)));
  }
  // A sim port binds one inner port (bind: block.port): it goes with it
  const sim = pairOf(ports, "sim");
  if (sim && isMap(sim.value))
    splices.push(
      ...dropItems(text, sim.value, sim.key, (i) => {
        const bind = simBind(i as Pair);
        return isScalar(bind) && drop("sim", keyOf(i as Pair), String(bind.value));
      }),
    );
  return { text: splices.length ? apply(text, splices) : text };
}

// A sim port's inner port: { bind: block.port }
function simBind(item: Pair): unknown {
  return isMap(item.value) ? pairOf(item.value, "bind")?.value : undefined;
}

// The ports' inner ends that name a block renamed from `from` to `to`
export function renameSubgraphPortEnds(text: string, from: string, to: string): EditResult {
  const p = parse(text);
  if ("error" in p) return { error: p.error! };
  const ports = pairOf(p.root, "ports")?.value;
  const splices: Splice[] = [];
  const fix = (i: unknown, inFlow: boolean) => {
    if (!isScalar(i)) return;
    const end = String(i.value);
    if (nodeOf(end) !== from) return;
    const r = (i as unknown as Located).range;
    splices.push([r[0], r[1], scalarText(to + end.slice(from.length), inFlow)]);
  };
  for (const [side, end] of Object.entries(PORT_KEY)) {
    const sidePair = pairOf(ports, side);
    if (!sidePair || !isMap(sidePair.value)) continue;
    for (const item of sidePair.value.items) {
      const { value } = portEnds(item, end);
      if (isSeq(value)) for (const i of value.items) fix(i, value.flow === true);
      else fix(value, true);
    }
  }
  const sim = pairOf(ports, "sim");
  if (sim && isMap(sim.value)) for (const item of sim.value.items) fix(simBind(item), true);
  // A probe's entries: block.port, or a behavior block's trace (block)
  const probes = pairOf(p.root, "probes")?.value;
  if (isMap(probes))
    for (const probe of probes.items)
      if (isSeq(probe.value))
        for (const i of probe.value.items) {
          if (!isScalar(i) || beforeFirst(String(i.value), ".") !== from) continue;
          const r = (i as unknown as Located).range;
          splices.push([r[0], r[1], scalarText(to + String(i.value).slice(from.length), probe.value.flow === true)]);
        }
  return { text: splices.length ? apply(text, splices) : text };
}

// The side a port of the sub-graph is on; null when there is none of that name
export function subgraphPortSide(text: string, name: string): string | null {
  const p = parse(text);
  if ("error" in p) return null;
  const ports = pairOf(p.root, "ports")?.value;
  return Object.keys(PORT_KEY).find((s) => pairOf(pairOf(ports, s)?.value, name)) ?? null;
}

// ---- A sub-graph's probes (probes: { <name>: [block.port, block] }): sets of taps its author offers ----

export const PROBE_NAME = /^[A-Za-z_][A-Za-z0-9_]*$/;

// The probes as written: name -> its entries
export function probesOf(text: string): Record<string, string[]> {
  const p = parse(text);
  if ("error" in p) return {};
  const probes = pairOf(p.root, "probes")?.value;
  const out: Record<string, string[]> = {};
  if (isMap(probes))
    for (const probe of probes.items)
      out[keyOf(probe)] = isSeq(probe.value) ? probe.value.items.filter(isScalar).map((i) => String(i.value)) : [];
  return out;
}

// Adds entries to a probe, the probe and probes: too when they are not there; an entry it has stays once
export function addProbeEntries(text: string, probe: string, entries: string[]): EditResult {
  if (!PROBE_NAME.test(probe))
    return { error: `'${probe}' cannot be a probe's name: letters, digits and _, not starting with a digit` };
  for (const e of entries) {
    const p = parse(text);
    if ("error" in p) return { error: p.error! };
    const probes = pairOf(p.root, "probes");
    if (probes && !isEmptyValue(probes.value) && !isMap(probes.value))
      return { error: "probes: is not a map: change it in the text" };
    const item = isMap(probes?.value) ? pairOf(probes.value, probe) : undefined;
    let r: EditResult;
    if (!item) {
      r = placed(text, p.root!, ["probes"], `${probe}: [${scalarText(e, true)}]`);
    } else if (isSeq(item.value)) {
      if (item.value.items.some((i) => isScalar(i) && String(i.value) === e)) continue;
      r = {
        text: apply(
          text,
          insertInto(text, item.value, { path: [], line: `- ${scalarText(e, item.value.flow === true)}` }),
        ),
      };
    } else {
      return { error: `probe '${probe}' is not a list: change it in the text` };
    }
    if ("error" in r) return r;
    text = r.text;
  }
  return { text };
}

// Takes entries out of the probes; a probe left with none goes, and the probes: with none says {}. A probe named:
// that probe's only, else every probe's.
export function dropProbeEntries(
  text: string,
  goes: (entry: string) => boolean,
  only: string | null = null,
): EditResult {
  const p = parse(text);
  if ("error" in p) return { error: p.error! };
  const pair = pairOf(p.root, "probes");
  if (!pair || !isMap(pair.value)) return { text };
  const splices: Splice[] = [];
  const whole = new Set<unknown>();
  for (const probe of pair.value.items) {
    if (only !== null && keyOf(probe) !== only) continue;
    if (!isSeq(probe.value)) continue;
    const drop = (i: unknown) => isScalar(i) && goes(String(i.value));
    const kept = probe.value.items.filter((i) => !drop(i));
    if (kept.length === probe.value.items.length) continue;
    if (kept.length === 0) whole.add(probe);
    else splices.push(...dropItems(text, probe.value, probe.key, drop));
  }
  splices.push(...dropItems(text, pair.value, pair.key, (i) => whole.has(i)));
  return { text: splices.length ? apply(text, splices) : text };
}

export function removeProbe(text: string, name: string): EditResult {
  const p = parse(text);
  if ("error" in p) return { error: p.error! };
  const pair = pairOf(p.root, "probes");
  if (!pair || !isMap(pair.value) || !pairOf(pair.value, name)) return { error: `there is no probe '${name}'` };
  return {
    text: apply(
      text,
      dropItems(text, pair.value, pair.key, (i) => keyOf(i as Pair) === name),
    ),
  };
}

export function renameProbe(text: string, from: string, to: string): EditResult {
  if (!PROBE_NAME.test(to))
    return { error: `'${to}' cannot be a probe's name: letters, digits and _, not starting with a digit` };
  const p = parse(text);
  if ("error" in p) return { error: p.error! };
  const probes = pairOf(p.root, "probes")?.value;
  const item = isMap(probes) ? pairOf(probes, from) : undefined;
  if (!item) return { error: `there is no probe '${from}'` };
  if (from === to) return { text };
  if (pairOf(probes, to)) return { error: `there is a probe '${to}' already` };
  const r = (item.key as unknown as Located).range;
  return { text: apply(text, [[r[0], r[1], to]]) };
}
