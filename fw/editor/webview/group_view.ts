// What a tab shows of the graph (§4.3 groups). The graph's tab draws each control-loop group as one node, its
// blocks folded into it; a group's own tab shows its blocks and the lines between them. The file stays as it is.
import type { GraphBlock, GraphEdge, GraphPort, GraphView, Target } from "../shared/protocol";

export const LOOP_ID = "loop:";  // a block's name has no colon
export const isLoopId = (id: string) => id.startsWith(LOOP_ID) && !id.includes("://");
export const loopGroup = (id: string) => id.slice(LOOP_ID.length);

// The node a member is folded into, by member
export function foldedInto(graph: GraphView): Map<string, string> {
  const owner = new Map<string, string>();
  for (const g of graph.groups) for (const b of g.blocks) if (graph.blocks.some((x) => x.id === b)) owner.set(b, LOOP_ID + g.id);
  return owner;
}

// What a group's node shows, as block.port: the ports chosen in its tab, and those it cannot hide (locked): the ones a
// line joins to outside it, and under the sim target what of its devices the world is bound to, which every device
// output and written input is (plan isaac-sim D4), so that it is bound, and its binding drawn, at the node; and in
// both targets each FW_HARDWARE input, which only the robot's hardware feeds (plan isaac-sim D10), from the robot node
// world: locked because the world binds it, with no line to outside; hardware: locked as a FW_HARDWARE input, the same
export interface Pin { port: GraphPort; locked: boolean; world?: boolean; hardware?: boolean }
const PORT_ROW = 34;  // about a port row's height on the canvas
export function groupPins(graph: GraphView, group: string, exposed: Record<string, string[]>, target: Target = "real"): { inputs: Pin[]; outputs: Pin[] } {
  const owner = foldedInto(graph);
  const chosen = new Set(exposed[group] ?? []);
  const members = graph.blocks.filter((b) => owner.get(b.id) === LOOP_ID + group);
  // Top to bottom as their ports are, so that the lines from the outline's side do not cross
  const pins = (out: boolean) => members.flatMap((b) => (out ? b.outputs : b.inputs).flatMap((p, i): (Pin & { y: number })[] => {
    const outside = graph.edges.some((e) => (out ? e.source === b.id && e.sourcePort === p.name : e.target === b.id && e.targetPort === p.name)
      && owner.get(out ? e.target : e.source) !== LOOP_ID + group);
    const world = !outside && target === "sim" && b.kind === "device"
      && (b.simPorts ?? []).some((s) => s.port === p.name && s.dir === (out ? "output" : "input"));
    // A FW_HARDWARE input (plan isaac-sim D10): the robot's hardware only feeds it, and the robot is outside every group
    const hardware = !out && !outside && (p.hardware?.length ?? 0) > 0;
    const locked = outside || world || hardware;
    return locked || chosen.has(`${b.id}.${p.name}`)
      ? [{ port: { ...p, name: `${b.id}.${p.name}` }, locked, ...(world ? { world } : {}), ...(hardware ? { hardware } : {}), y: b.y + i * PORT_ROW }] : [];
  })).sort((p, q) => p.y - q.y).map(({ port, locked, world, hardware }) => ({ port, locked, ...(world ? { world } : {}), ...(hardware ? { hardware } : {}) }));
  return { inputs: pins(false), outputs: pins(true) };
}

// The graph with each group folded into one node, showing its pins; what only joins its blocks to each other is in its
// own tab. It is where its blocks' corner is.
export function foldGroups(graph: GraphView, exposed: Record<string, string[]> = {}, target: Target = "real"): GraphView {
  const owner = foldedInto(graph);
  if (owner.size === 0) return graph;
  const folded: GraphBlock[] = [];
  for (const g of graph.groups) {
    const members = graph.blocks.filter((b) => owner.get(b.id) === LOOP_ID + g.id);
    if (members.length === 0) continue;
    const pins = groupPins(graph, g.id, exposed, target);
    const ports = (out: boolean) => (out ? pins.outputs : pins.inputs).map((p) => p.port);
    folded.push({
      id: LOOP_ID + g.id, label: g.id, box: members[0].box, kind: "loop", type: g.period ?? "no period", source: null, missing: false,
      inputs: ports(false), outputs: ports(true), handlers: [], threads: null, reentrant: false, onError: null, restartBackoff: null,
      canRestart: false, actuator: false, watchdogs: [], actuate: null, sim: {}, targets: null, simPorts: null,
      x: Math.min(...members.map((b) => b.x)), y: Math.min(...members.map((b) => b.y)),
    });
  }
  const edges: GraphEdge[] = [];
  for (const e of graph.edges) {
    const from = owner.get(e.source), to = owner.get(e.target);
    if (from !== undefined && from === to) continue;
    edges.push({
      ...e,
      ...(from !== undefined ? { source: from, sourcePort: `${e.source}.${e.sourcePort}` } : {}),
      ...(to !== undefined ? { target: to, targetPort: `${e.target}.${e.targetPort}` } : {}),
    });
  }
  return { ...graph, blocks: [...graph.blocks.filter((b) => !owner.has(b.id)), ...folded], edges };
}

// A group's tab: its blocks, the lines between them, and its box; null once the group or its blocks are gone
export function groupOnly(graph: GraphView, group: string): GraphView | null {
  const g = graph.groups.find((x) => x.id === group);
  const blocks = graph.blocks.filter((b) => g?.blocks.includes(b.id));
  if (!g || blocks.length === 0) return null;
  const ids = new Set(blocks.map((b) => b.id));
  return {
    boxes: [...new Set(blocks.map((b) => b.box))],
    blocks,
    resources: [],
    uris: [],
    edges: graph.edges.filter((e) => ids.has(e.source) && ids.has(e.target)),
    groups: [g],
    world: graph.world,  // its devices are bound to it
  };
}

// Where a folded node goes, its blocks go with it, each as far
export function unfoldMoves(graph: GraphView, folded: GraphView, moves: { id: string; x: number; y: number }[]): { id: string; x: number; y: number }[] {
  const owner = foldedInto(graph);
  return moves.flatMap((m) => {
    if (!isLoopId(m.id)) return [m];
    const was = folded.blocks.find((b) => b.id === m.id);
    if (!was) return [];
    return graph.blocks.filter((b) => owner.get(b.id) === m.id).map((b) => ({ id: b.id, x: b.x + m.x - was.x, y: b.y + m.y - was.y }));
  });
}

// What a folded node stands for: its blocks; anything else is itself
export function unfoldIds(graph: GraphView, ids: string[]): string[] {
  return ids.flatMap((id) => (isLoopId(id) ? graph.groups.find((g) => g.id === loopGroup(id))?.blocks ?? [] : [id]));
}

// Where the pins go down an outline's side: each at its port's height, so that its line runs straight; in the order of
// their ports, pushed down where they would be closer than step, and none above top. A pin whose port is not measured
// yet (null) goes after the others. Returns the centre of each, in the order given.
export function placePins(wanted: (number | null)[], top: number, step: number): number[] {
  const order = wanted.map((y, i) => ({ y, i })).sort((a, b) => (a.y ?? Infinity) - (b.y ?? Infinity) || a.i - b.i);
  const out: number[] = new Array(wanted.length);
  let next = top;
  for (const { y, i } of order) {
    out[i] = Math.max(next, y ?? next);
    next = out[i] + step;
  }
  return out;
}
