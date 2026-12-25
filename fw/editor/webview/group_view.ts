// What a tab shows of the graph. The graph's tab draws each control-loop group as one node, its
// blocks folded into it; a group's own tab shows its blocks and the lines between them. The file stays as it is.
import type { GraphBlock, GraphEdge, GraphPort, GraphView, Target } from "../shared/protocol";
import { LOOP_ID } from "../shared/protocol";

export { LOOP_ID };
export const isLoopId = (id: string) => id.startsWith(LOOP_ID) && !id.includes("://");
export const loopGroup = (id: string) => id.slice(LOOP_ID.length);

// The node a member is folded into, by member
export function foldedInto(graph: GraphView): Map<string, string> {
  const owner = new Map<string, string>();
  for (const g of graph.groups)
    for (const b of g.blocks) if (graph.blocks.some((x) => x.id === b)) owner.set(b, LOOP_ID + g.id);
  return owner;
}

// What a group's node shows, as block.port: the ports chosen in its tab, and those it cannot hide (locked): the ones a
// line joins to outside it, and under the sim target what of its devices the world is bound to, which every device
// output and written input is, so that it is bound, and its binding drawn, at the node; and in
// both targets each FW_HARDWARE input, which only the robot's hardware feeds, from the robot node
// world: locked because the world binds it, with no line to outside; hardware: locked as a FW_HARDWARE input, the same
export interface Pin {
  port: GraphPort;
  locked: boolean;
  world?: boolean;
  hardware?: boolean;
}
const PORT_ROW = 34; // about a port row's height on the canvas
export function groupPins(
  graph: GraphView,
  group: string,
  exposed: Record<string, string[]>,
  target: Target = "real",
): { inputs: Pin[]; outputs: Pin[] } {
  const owner = foldedInto(graph);
  const chosen = new Set(exposed[group] ?? []);
  const members = graph.blocks.filter((b) => owner.get(b.id) === LOOP_ID + group);
  // Top to bottom as their ports are, so that the lines from the outline's side do not cross
  const pins = (out: boolean) =>
    members
      .flatMap((b) =>
        (out ? b.outputs : b.inputs).flatMap((p, i): (Pin & { y: number })[] => {
          const outside = graph.edges.some(
            (e) =>
              (out ? e.source === b.id && e.sourcePort === p.name : e.target === b.id && e.targetPort === p.name) &&
              owner.get(out ? e.target : e.source) !== LOOP_ID + group,
          );
          const world =
            !outside &&
            target === "sim" &&
            b.kind === "device" &&
            (b.simPorts ?? []).some((s) => s.port === p.name && s.dir === (out ? "output" : "input"));
          // A FW_HARDWARE input: the robot's hardware only feeds it, and the robot is outside every group
          const hardware = !out && !outside && (p.hardware?.length ?? 0) > 0;
          const locked = outside || world || hardware;
          return locked || chosen.has(`${b.id}.${p.name}`)
            ? [
                {
                  port: { ...p, name: `${b.id}.${p.name}` },
                  locked,
                  ...(world ? { world } : {}),
                  ...(hardware ? { hardware } : {}),
                  y: b.y + i * PORT_ROW,
                },
              ]
            : [];
        }),
      )
      .sort((p, q) => p.y - q.y)
      .map(({ port, locked, world, hardware }) => ({
        port,
        locked,
        ...(world ? { world } : {}),
        ...(hardware ? { hardware } : {}),
      }));
  return { inputs: pins(false), outputs: pins(true) };
}

// About a node's size on the canvas, to tell whether two overlap
const NODE_WIDTH = 240;
const NODE_HEAD = 56;
type Rect = { x: number; y: number; w: number; h: number };
const overlaps = (a: Rect, b: Rect) => a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;
const blockRect = (b: { x: number; y: number; inputs?: unknown[]; outputs?: unknown[] }): Rect => ({
  x: b.x,
  y: b.y,
  w: NODE_WIDTH,
  h: NODE_HEAD + PORT_ROW * Math.max(b.inputs?.length ?? 0, b.outputs?.length ?? 0, 1),
});

function foldedAt(members: GraphBlock[], inputs: number, outputs: number, others: Rect[]): { x: number; y: number } {
  const h = NODE_HEAD + PORT_ROW * Math.max(inputs, outputs, 1);
  const corner = { x: Math.min(...members.map((b) => b.x)), y: Math.min(...members.map((b) => b.y)) };
  const free = (at: { x: number; y: number }) => !others.some((o) => overlaps({ ...at, w: NODE_WIDTH, h }, o));
  if (free(corner)) return corner;
  const places = [...members].sort((a, b) => a.y - b.y || a.x - b.x).map((b) => ({ x: b.x, y: b.y }));
  return places.find(free) ?? corner;
}

// The graph with each group folded into one node, showing its pins; what only joins its blocks to each other is in its
// own tab. It is where the layout file has it; not there yet, where its blocks' corner is, unless a node that is not one of them is there (the corner of the
// members' box can be another block's place); then where one of its
// blocks is, the first that leaves every other node clear.
export function foldGroups(
  graph: GraphView,
  exposed: Record<string, string[]> = {},
  target: Target = "real",
): GraphView {
  const owner = foldedInto(graph);
  if (owner.size === 0) return graph;
  const others: Rect[] = [
    ...graph.blocks.filter((b) => !owner.has(b.id)).map(blockRect),
    ...graph.resources.map((r) => blockRect(r)),
    ...graph.uris.map((u) => blockRect(u)),
  ];
  const folded: GraphBlock[] = [];
  for (const g of graph.groups) {
    const members = graph.blocks.filter((b) => owner.get(b.id) === LOOP_ID + g.id);
    if (members.length === 0) continue;
    const pins = groupPins(graph, g.id, exposed, target);
    const ports = (out: boolean) => (out ? pins.outputs : pins.inputs).map((p) => p.port);
    folded.push({
      id: LOOP_ID + g.id,
      label: g.id,
      box: members[0].box,
      kind: "loop",
      type: g.period ?? "no period",
      source: null,
      missing: false,
      inputs: ports(false),
      outputs: ports(true),
      handlers: [],
      threads: null,
      reentrant: false,
      onError: null,
      restartBackoff: null,
      canRestart: false,
      actuator: false,
      watchdogs: [],
      actuate: null,
      sim: {},
      targets: null,
      simPorts: null,
      ...(g.at ?? foldedAt(members, pins.inputs.length, pins.outputs.length, others)),
    });
    others.push(blockRect(folded[folded.length - 1]));
  }
  const edges: GraphEdge[] = [];
  for (const e of graph.edges) {
    const from = owner.get(e.source),
      to = owner.get(e.target);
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
    world: graph.world, // its devices are bound to it
  };
}

// Where a folded node goes, its blocks go with it, their corner to where it is: the same place asked for twice gives the
// same places twice. By whole numbers, as the layout file keeps them: rounded there, they stay as they are to each other.
export function unfoldMoves(
  graph: GraphView,
  folded: GraphView,
  moves: { id: string; x: number; y: number }[],
): { id: string; x: number; y: number }[] {
  const owner = foldedInto(graph);
  return moves.flatMap((m) => {
    if (!isLoopId(m.id)) return [m];
    if (!folded.blocks.some((b) => b.id === m.id)) return [];
    const members = graph.blocks.filter((b) => owner.get(b.id) === m.id);
    const dx = Math.round(m.x - Math.min(...members.map((b) => b.x)));
    const dy = Math.round(m.y - Math.min(...members.map((b) => b.y)));
    return [m, ...members.map((b) => ({ id: b.id, x: b.x + dx, y: b.y + dy }))];
  });
}

// How far all of these nodes went from where they are shown, when they went as one; null: they did not move, or apart
export function movedAsOne(
  shown: { id: string; position: { x: number; y: number } }[],
  now: { id: string; x: number; y: number }[],
): { dx: number; dy: number } | null {
  const was = new Map(shown.map((n) => [n.id, n.position]));
  if (now.length === 0 || now.some((n) => !was.has(n.id))) return null;
  const by = now.map((n) => [n.x - was.get(n.id)!.x, n.y - was.get(n.id)!.y]);
  const [dx, dy] = by[0];
  if ((dx === 0 && dy === 0) || by.some(([x, y]) => Math.abs(x - dx) > 0.5 || Math.abs(y - dy) > 0.5)) return null;
  return { dx, dy };
}

// What a folded node stands for: its blocks; anything else is itself
export function unfoldIds(graph: GraphView, ids: string[]): string[] {
  return ids.flatMap((id) => (isLoopId(id) ? (graph.groups.find((g) => g.id === loopGroup(id))?.blocks ?? []) : [id]));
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
