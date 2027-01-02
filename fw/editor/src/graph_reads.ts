// What the canvas reads of a graph file's text itself, beside the graph it draws (graph_model.ts): the names taken, what
// a boundary is bound to, the taps, a sub-graph's ports and probes. The file is changed by fw (edit_command.ts).
import type { Pair, YAMLMap } from "yaml";
import { isMap, isScalar, isSeq, parseDocument } from "yaml";
import type { FileTap, FileTapKind } from "../shared/protocol";

// The file's top; null: it does not read, or has nothing
function rootOf(text: string): YAMLMap | null {
  const doc = parseDocument(text);
  return doc.errors.length === 0 && isMap(doc.contents) ? doc.contents : null;
}

const keyOf = (p: Pair) => (isScalar(p.key) ? String(p.key.value) : "");
const pairOf = (map: unknown, key: string) => (isMap(map) ? map.items.find((p) => keyOf(p) === key) : undefined);
const scalarString = (v: unknown) => (isScalar(v) && v.value !== null ? String(v.value) : null);

// What the names in the file are, wherever they are declared
interface Declared {
  pair: Pair;
  section: string;
}
function declared(root: YAMLMap | null): Declared[] {
  const out: Declared[] = [];
  const take = (section: Pair | undefined, name: string) => {
    if (section && isMap(section.value)) for (const pair of section.value.items) out.push({ pair, section: name });
  };
  const boxes = pairOf(root, "boxes")?.value;
  if (isMap(boxes)) {
    for (const box of boxes.items) {
      take(pairOf(box.value, "blocks"), "blocks");
      take(pairOf(box.value, "resources"), "resources");
    }
  }
  take(pairOf(root, "resources"), "resources");
  return out;
}

export function declaredNames(text: string): Set<string> {
  return new Set(declared(rootOf(text)).map((d) => keyOf(d.pair)));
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

// What a ROS boundary block or an mcap driver is bound to in the file: its topics by port, its service, its recordings
// (URIs). null: no such block.
export type RosBound = {
  topics: Map<string, string>;
  service: { name: string | null; timeout: string | null } | null;
  files: string[];
};
export function rosBoundOf(text: string, name: string): RosBound | null {
  const d = declared(rootOf(text)).find((x) => x.section === "blocks" && keyOf(x.pair) === name);
  if (!d) return null;
  const topics = new Map<string, string>();
  const t = pairOf(d.pair.value, "topics")?.value;
  // A topic written in full ({ topic: /x, stamp: ... }) is bound to its topic
  if (isMap(t))
    for (const pair of t.items) {
      const v = isMap(pair.value) ? scalarString(pairOf(pair.value, "topic")?.value) : scalarString(pair.value);
      if (v) topics.set(keyOf(pair), v);
    }
  const s = pairOf(d.pair.value, "service")?.value;
  const service = isMap(s)
    ? { name: scalarString(pairOf(s, "name")?.value), timeout: scalarString(pairOf(s, "timeout")?.value) }
    : scalarString(s) !== null
      ? { name: scalarString(s), timeout: null }
      : null;
  const f = pairOf(d.pair.value, "file")?.value;
  const files = (isSeq(f) ? f.items : [f]).map(scalarString).filter((x) => x !== null);
  return { topics, service, files };
}

const TAP_KINDS: FileTapKind[] = ["output", "resource", "trace", "key", "probe"];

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
    checkpoint: scalarString(pairOf(item, "checkpoint")?.value),
  };
}

// The taps the file writes, and the boxes that set tap_record: true
export function tapsOf(text: string): { taps: FileTap[]; recording: string[] } {
  const root = rootOf(text);
  const taps = pairOf(root, "taps")?.value;
  const boxes = pairOf(root, "boxes")?.value;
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
  const boxes = pairOf(rootOf(text), "boxes")?.value;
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

export function boxNames(text: string): string[] {
  const boxes = pairOf(rootOf(text), "boxes")?.value;
  return isMap(boxes) ? boxes.items.map(keyOf) : [];
}

// Whether the graph's clock is /clock
export function simTimeOf(text: string): boolean {
  const on = pairOf(rootOf(text), "use_sim_time")?.value;
  return isScalar(on) && on.value === true;
}

// The side a port of the sub-graph is on; null when there is none of that name
const SIDES = ["inputs", "resources", "serves", "outputs", "calls", "sim"];
export function subgraphPortSide(text: string, name: string): string | null {
  const ports = pairOf(rootOf(text), "ports")?.value;
  return SIDES.find((s) => pairOf(pairOf(ports, s)?.value, name)) ?? null;
}

export const PROBE_NAME = /^[A-Za-z_][A-Za-z0-9_]*$/;

// A sub-graph's probes (sets of taps its author offers) as written: name -> its entries
export function probesOf(text: string): Record<string, string[]> {
  const probes = pairOf(rootOf(text), "probes")?.value;
  const out: Record<string, string[]> = {};
  if (isMap(probes))
    for (const probe of probes.items)
      out[keyOf(probe)] = isSeq(probe.value) ? probe.value.items.filter(isScalar).map((i) => String(i.value)) : [];
  return out;
}
