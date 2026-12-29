// Extract to Subgraph…: blocks of one box become a *.subgraph.yaml, and the graph places it once in
// their stead. Every connection that crossed the selection's edge goes through a port of the sub-graph: data (and
// config:// / robot://<r>/hardware URIs) into an input, out of an output, a resource of the box into a resources port,
// a call out into a calls port and a call in into a serves port. Edges among the chosen blocks, and the groups made
// only of them, move into the file. The graph's taps of the chosen blocks stay the graph's: they name the instance
// (its port, or the block inside it), and the file gets none: what a graph records is its own, not the sub-graph's.
// No VS Code imports, so unit tests run in Node.
import type { Scalar, YAMLMap } from "yaml";
import { Document, isScalar, parse as parseYaml, parseDocument } from "yaml";
import { beforeFirst } from "../../shared/text";
import type { PortRole } from "../shared/protocol";
import { addBlock, addEdge, blockComments, declaredNames, remove, retargetTaps } from "./graph_edits";

// What a block's port is, as the canvas knows it from the manifest: null when it cannot be told (an input, then)
export type PortRoleOf = (block: string, port: string) => PortRole | null;

export interface ExtractPorts {
  inputs: Record<string, string[]>; // port -> inner block.port
  outputs: Record<string, string>;
  resources: Record<string, string[]>;
  calls: Record<string, string>;
  serves: Record<string, string>;
}
export type Extracted = { graph: string; subgraph: string; ports: ExtractPorts } | { error: string };

// Keys a block inside a sub-graph may not have: the parent writes them on the instance (fw/subgraph_file.hpp)
const PARENT_KEYS = ["hardware", "sim", "robot", "targets"];
const NAME = /^[a-z_][a-z0-9_]*$/;

function isMap(v: unknown): v is Record<string, unknown> {
  return typeof v === "object" && v !== null && !Array.isArray(v);
}

function edgePairs(edges: unknown): { from: string; to: string }[] {
  const out: { from: string; to: string }[] = [];
  for (const e of Array.isArray(edges) ? edges : []) {
    if (typeof e === "string") {
      const arrow = e.indexOf("->");
      if (arrow < 0) continue;
      const rhs = e.slice(arrow + 2).trim();
      const to = rhs.startsWith("[") && rhs.endsWith("]") ? rhs.slice(1, -1).split(",") : [rhs];
      for (const t of to) out.push({ from: e.slice(0, arrow).trim(), to: t.trim() });
    } else if (isMap(e) && typeof e.from === "string") {
      for (const t of Array.isArray(e.to) ? e.to : [e.to]) if (typeof t === "string") out.push({ from: e.from, to: t });
    }
  }
  return out;
}

const nodeOf = (end: string) => (end.includes("://") ? end : beforeFirst(end, "."));
const portOf = (end: string) => (end.includes("://") || !end.includes(".") ? "" : end.slice(end.indexOf(".") + 1));

export function extractSubgraph(
  text: string,
  names: readonly string[],
  instance: string,
  ref: string,
  roleOf: PortRoleOf,
  description = "",
): Extracted {
  if (names.length === 0) return { error: "choose the blocks to extract" };
  if (!NAME.test(instance))
    return { error: `'${instance}' cannot be an instance's name: lower-case letters, digits and _` };
  let root: unknown;
  try {
    root = parseYaml(text);
  } catch (e) {
    return { error: `the graph does not parse: ${e instanceof Error ? e.message : String(e)}` };
  }
  if (!isMap(root) || !isMap(root.boxes)) return { error: "the graph has no boxes" };
  const chosen = new Set(names);
  // Where each one is: all in one box, and blocks rather than resources
  let box: string | null = null;
  const blocks: Record<string, Record<string, unknown>> = {};
  const boxResources = new Set<string>();
  for (const [b, spec] of Object.entries(root.boxes)) {
    if (!isMap(spec)) continue;
    for (const [name, entry] of Object.entries(isMap(spec.blocks) ? spec.blocks : {})) {
      if (!chosen.has(name)) continue;
      if (box !== null && box !== b)
        return { error: `the blocks are in different boxes ('${box}' and '${b}'): a sub-graph runs in one` };
      box = b;
      if (!isMap(entry)) return { error: `'${name}' is not written as a block` };
      if ("ros" in entry)
        return {
          error: `'${name}' is a ROS boundary: its topic and service names are the graph's, so it stays in the graph; extract the blocks around it`,
        };
      const parentKeys = PARENT_KEYS.filter((k) => k in entry);
      if (parentKeys.length > 0)
        return {
          error: `'${name}' has ${parentKeys.join(", ")}: a block in a sub-graph cannot; the instance writes them, so take them off first`,
        };
      blocks[name] = entry;
    }
    if (box === b) for (const r of Object.keys(isMap(spec.resources) ? spec.resources : {})) boxResources.add(r);
  }
  for (const n of names) if (!(n in blocks)) return { error: `'${n}' is not a block of this graph` };
  for (const r of Object.keys(isMap(root.resources) ? root.resources : {})) boxResources.add(r);

  // Groups: one made only of chosen blocks moves; one with some of them would be split, which is the user's to decide
  const groups: Record<string, unknown> = {};
  for (const [g, spec] of Object.entries(isMap(root.groups) ? root.groups : {})) {
    const members =
      isMap(spec) && Array.isArray(spec.blocks) ? spec.blocks.filter((x): x is string => typeof x === "string") : [];
    const inside = members.filter((m) => chosen.has(m));
    if (inside.length === 0) continue;
    if (inside.length < members.length)
      return {
        error: `group '${g}' has blocks inside and outside the selection: choose all of ${members.join(", ")}, or none`,
      };
    groups[g] = spec;
  }

  // Ports, and the parent's edges to the instance
  const ports: ExtractPorts = { inputs: {}, outputs: {}, resources: {}, calls: {}, serves: {} };
  const taken = new Set<string>();
  const byInner = new Map<string, string>(); // kind + inner end (or resource) -> port
  const portFor = (kind: keyof ExtractPorts, key: string, block: string, port: string): string => {
    const known = byInner.get(`${kind}\0${key}`);
    if (known) return known;
    let name =
      NAME.test(port) && !taken.has(port) ? port : `${block}_${port}`.replace(/[^a-z0-9_]/gi, "_").toLowerCase();
    for (let i = 2; taken.has(name); i++) name = `${block}_${port}_${i}`;
    taken.add(name);
    byInner.set(`${kind}\0${key}`, name);
    return name;
  };
  const inner: string[] = [];
  const parentEdges: { from: string; to: string }[] = [];
  for (const e of edgePairs(root.edges)) {
    const fromIn = chosen.has(nodeOf(e.from));
    const toIn = chosen.has(nodeOf(e.to));
    if (fromIn && toIn) {
      inner.push(`${e.from} -> ${e.to}`);
    } else if (toIn) {
      const b = nodeOf(e.to);
      const p = portOf(e.to);
      const role = roleOf(b, p);
      if (role === "resource" || (!e.from.includes("://") && !e.from.includes(".") && boxResources.has(e.from))) {
        const name = portFor("resources", e.from, e.from, e.from);
        (ports.resources[name] ??= []).push(e.to);
        if (ports.resources[name].length === 1) parentEdges.push({ from: e.from, to: `${instance}.${name}` });
      } else if (role === "serve") {
        const name = portFor("serves", e.to, b, p);
        ports.serves[name] = e.to;
        parentEdges.push({ from: e.from, to: `${instance}.${name}` });
      } else {
        const name = portFor("inputs", e.to, b, p);
        ports.inputs[name] = [e.to];
        parentEdges.push({ from: e.from, to: `${instance}.${name}` });
      }
    } else if (fromIn) {
      const b = nodeOf(e.from);
      const p = portOf(e.from);
      const kind = roleOf(b, p) === "call" ? "calls" : "outputs";
      const name = portFor(kind, e.from, b, p);
      ports[kind][name] = e.from;
      parentEdges.push({ from: `${instance}.${name}`, to: e.to });
    }
  }

  // The file
  const portsOut: Record<string, unknown> = {};
  const flowMap = (m: Record<string, string | string[]>, key: "to" | "from") =>
    Object.fromEntries(
      Object.entries(m).map(([k, v]) => [k, { [key]: Array.isArray(v) && v.length === 1 ? v[0] : v }]),
    );
  if (Object.keys(ports.inputs).length) portsOut.inputs = flowMap(ports.inputs, "to");
  if (Object.keys(ports.outputs).length) portsOut.outputs = flowMap(ports.outputs, "from");
  if (Object.keys(ports.resources).length) portsOut.resources = flowMap(ports.resources, "to");
  if (Object.keys(ports.calls).length) portsOut.calls = flowMap(ports.calls, "from");
  if (Object.keys(ports.serves).length) portsOut.serves = flowMap(ports.serves, "to");
  const content: Record<string, unknown> = { version: 1 };
  if (description) content.description = description;
  // A block's comments go with it: one that has any is copied as written, with them (the others as before); the lines
  // right above it come out of the graph and go above it in the file
  const comments = blockComments(text, names);
  const commented = (n: string) => comments.get(n)?.commented === true;
  const source = names.some(commented) ? parseDocument(text) : null;
  content.blocks = Object.fromEntries(
    names.map((n) => [n, commented(n) ? source!.getIn(["boxes", box, "blocks", n], true) : blocks[n]]),
  );
  if (Object.keys(groups).length) content.groups = groups;
  if (inner.length) content.edges = inner;
  if (Object.keys(portsOut).length) content.ports = portsOut;
  const doc = new Document(content);
  for (const item of (doc.get("blocks", true) as YAMLMap).items) {
    const above = isScalar(item.key) ? comments.get(String((item.key as Scalar).value))?.above : undefined;
    if (above?.length) (item.key as Scalar).commentBefore = above.map((l) => l.replace(/^#/, "")).join("\n");
  }
  // One line per block, group and port, as a graph file writes them
  const flowAt = (path: string[], depth: number) => {
    const node = doc.getIn(path, true) as { items?: { value?: { flow?: boolean } }[] } | undefined;
    for (const item of node?.items ?? []) {
      if (depth === 0 && item.value && typeof item.value === "object") item.value.flow = true;
      else if (depth === 1 && item.value && typeof item.value === "object")
        for (const sub of (item.value as { items?: { value?: { flow?: boolean } }[] }).items ?? [])
          if (sub.value && typeof sub.value === "object") sub.value.flow = true;
    }
  };
  flowAt(["blocks"], 0);
  flowAt(["groups"], 0);
  flowAt(["ports"], 1);
  const subgraph = doc.toString({ lineWidth: 0 });

  // The graph's taps of the chosen blocks name the instance now (they were dropped without a word): an
  // output that became a port of the sub-graph by that port, any other by the block inside it, <instance>/<block>...
  const outputPort = new Map(Object.entries(ports.outputs).map(([port, end]) => [end, port]));
  const retargeted = retargetTaps(text, (field, name) => {
    // A block's output b.p; anything else starts with its block (or a nested instance): b, b/key, j/b.p, j/probe
    const block = field === "output" && !name.includes("/") ? nodeOf(name) : beforeFirst(name, "/");
    if (!chosen.has(block)) return null;
    const port = field === "output" ? outputPort.get(name) : undefined;
    return port !== undefined ? `${instance}.${port}` : `${instance}/${name}`;
  });
  if ("error" in retargeted) return retargeted;

  // The graph: the blocks go (their edges and groups with them), the instance comes, and its edges
  let graph = remove(retargeted.text, { nodes: [...names], edges: [] });
  if ("error" in graph) return graph;
  if (declaredNames(graph.text).has(instance)) return { error: `'${instance}' is already in this graph` };
  graph = addBlock(graph.text, box, instance, "subgraph", ref);
  if ("error" in graph) return graph;
  for (const e of parentEdges) {
    const next = addEdge(graph.text, e.from, e.to);
    if ("error" in next) return next;
    graph = next;
  }
  return { graph: graph.text, subgraph, ports };
}
