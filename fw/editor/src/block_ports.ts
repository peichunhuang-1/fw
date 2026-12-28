// A block's connections and what follows from them: what can replace it, and what a source file for it declares
import type { GraphBlock, GraphPort, GraphView } from "../shared/protocol";
import { SPEC_VERSION } from "../shared/spec_protocol";
import type { TreeInfo } from "../shared/tree_info";
import { portsOf, treePortsOf } from "./graph_model";
import type { Manifest } from "./manifest";

export interface WiredPort {
  name: string;
  side: "in" | "out";
  types: string[]; // what it must carry as far as is known: its own type, or else what its edges' other ends have
  resource: boolean; // connected from a resource: a resource port, not an input
  device: boolean; // an output connected to a device: what the device writes
  // From a block only in the world: the types its message decodes into, which fit as well as its own (fw check's sim)
  decodes?: Record<string, string[]>;
}

const concrete = (p: GraphPort | undefined): string[] => (p?.type && !p.generic ? [p.type] : []);

export function wiredPorts(graph: GraphView, id: string): WiredPort[] {
  const block = graph.blocks.find((b) => b.id === id);
  const out = new Map<string, WiredPort & { own: string[] }>();
  const entry = (name: string, side: "in" | "out", own: string[]) => {
    const key = `${side}\0${name}`;
    const found = out.get(key);
    if (found) return found;
    const fresh: WiredPort & { own: string[] } = { name, side, types: [], resource: false, device: false, own };
    out.set(key, fresh);
    return fresh;
  };
  const add = (w: { types: string[] }, types: string[]) => {
    for (const t of types) if (!w.types.includes(t)) w.types.push(t);
  };
  for (const e of graph.edges) {
    if (e.target === id && e.targetPort !== null) {
      const w = entry(e.targetPort, "in", concrete(block?.inputs.find((p) => p.name === e.targetPort)));
      const from = graph.blocks.find((b) => b.id === e.source);
      const res = graph.resources.find((r) => r.id === e.source);
      const fromPort = from?.outputs.find((p) => p.name === e.sourcePort);
      if (from) add(w, concrete(fromPort));
      if (fromPort?.type && fromPort.decodes) w.decodes = { ...w.decodes, [fromPort.type]: fromPort.decodes };
      if (res && e.sourcePort === null) {
        w.resource = true;
        if (res.type) add(w, [res.type]);
      }
    }
    if (e.source === id && e.sourcePort !== null) {
      const w = entry(e.sourcePort, "out", concrete(block?.outputs.find((p) => p.name === e.sourcePort)));
      const to = graph.blocks.find((b) => b.id === e.target);
      add(w, concrete(to?.inputs.find((p) => p.name === e.targetPort)));
      if (to?.kind === "device") w.device = true;
    }
  }
  return [...out.values()].map(({ own, ...w }) => (own.length > 0 ? { ...w, types: own } : w));
}

export interface ReplaceCandidate {
  name: string;
  key: string; // what goes in the file
  group: string;
  why: string | null; // why it does not fit; null: it does
}

// A tree file that could take its place: its interface as fw check --tree read it, or why there is none
export interface TreeCandidate {
  path: string; // relative to graphs/
  info: TreeInfo | null;
  failure: string | null; // when info is null
}

// Every port with an edge must be there, of the same type or generic. Ports with no edge, and keys of the block's line,
// are fw check's to report. A tree's port whose type fw check could not tell takes anything, as a generic one.
export function replaceCandidates(
  graph: GraphView,
  manifest: Manifest,
  id: string,
  trees: TreeCandidate[] = [],
): ReplaceCandidate[] {
  const current = graph.blocks.find((b) => b.id === id);
  const wired = wiredPorts(graph, id);
  const misfit = (ports: { inputs: GraphPort[]; outputs: GraphPort[] }): string | null => {
    const { inputs, outputs } = ports;
    for (const w of wired) {
      const port = (w.side === "in" ? inputs : outputs).find((p) => p.name === w.name);
      if (!port) return `it has no ${w.side === "in" ? "input" : "output"} '${w.name}'`;
      if (port.generic || port.type === null) continue;
      const other = w.types.find((t) => t !== port.type && !w.decodes?.[t]?.includes(port.type!));
      if (other) return `'${w.name}' is ${port.type} on it, and carries ${other} here`;
    }
    return null;
  };
  const same = (key: string, name: string) => current?.kind === key && current.type === name;
  const all = [
    ...manifest.palette
      .filter((item) => item.key !== "resource" && item.key !== "tree" && !same(item.key, item.name))
      .map((item) => ({
        name: item.name,
        key: item.key,
        group: item.group,
        why: misfit(portsOf(manifest.blocks.get(item.name))),
      })),
    ...trees
      .filter((t) => !same("tree", t.path))
      .map((t) => ({
        name: t.path,
        key: "tree",
        group: "tree",
        why: t.info ? misfit(treePortsOf(t.info)) : `fw check could not read it: ${t.failure ?? "no result"}`,
      })),
  ];
  return [...all.filter((c) => c.why === null), ...all.filter((c) => c.why !== null)];
}

// Prefills a fw_spec 1.3 object for a missing block from its wired connections in the graph.
// Only includes a type it can be sure of (not a call's "request -> response"). An algorithm's output wired to a device gets
// `device: true`, which forces class + SAFE_STOP.
export function scaffoldSpec(graph: GraphView, block: GraphBlock): Record<string, unknown> {
  const inputs: Record<string, unknown>[] = [];
  const outputs: Record<string, unknown>[] = [];
  const resources: Record<string, unknown>[] = [];
  let params: { id: string } | undefined;

  for (const w of wiredPorts(graph, block.id)) {
    const only = w.types.length === 1 ? w.types[0] : undefined;
    const typeObj = only !== undefined && !only.includes(" -> ") ? { id: only } : undefined;
    if (w.resource) {
      resources.push({ name: w.name, ...(typeObj ? { type: typeObj } : {}), access: "read" });
    } else if (w.side === "in") {
      if (block.kind === "driver" && w.name === "params" && typeObj) {
        params = typeObj;
      } else {
        inputs.push({ name: w.name, ...(typeObj ? { type: typeObj } : {}) });
      }
    } else {
      const writesDevice = block.kind === "algorithm" && w.device;
      outputs.push({ name: w.name, ...(typeObj ? { type: typeObj } : {}), ...(writesDevice ? { device: true } : {}) });
    }
  }

  const spec: Record<string, unknown> = {
    fw_spec: SPEC_VERSION,
    kind: block.kind,
    name: block.type,
  };
  if (params) spec.params = params;
  if (inputs.length > 0) spec.inputs = inputs;
  if (outputs.length > 0) spec.outputs = outputs;
  if (resources.length > 0) spec.resources = resources;
  return spec;
}
