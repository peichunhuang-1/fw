// From the graph to the canvas: its nodes, the boxes' and groups' frames, the edges and their lines, and what a
// line being drawn may connect
import type { Edge, InternalNode } from "@xyflow/react";
import { Position } from "@xyflow/react";
import type { GraphPort, GraphView, Target, ThreadBudget } from "../../shared/protocol";
import { HARDWARE_HANDLE, WORLD_ID } from "../../shared/protocol";
import type { Layout } from "../elk_layout";
import { elkLayout } from "../elk_layout";
import type { Pin } from "../group_view";
import { foldedInto, isLoopId, loopGroup } from "../group_view";
import type { Point } from "../ortho_route";
import { bindProblem, hardwareProblem, missingAdapter } from "../sim_bind";
import type { ProblemIndex } from "./contexts";
import { edgeKey, markClass } from "./contexts";
import type {
  AnyNode,
  BlockNode,
  BoxNode,
  GroupNode,
  LoopNode,
  ResourceNode,
  Routes,
  UriNode,
  WorldNode,
} from "./model";
import { BOX_ID, EMPTY_BOX, GROUP_ID, GROUP_MARGIN, GROUP_TITLE, isGroupId, MARGIN, PIN_ROOM, TITLE } from "./model";

// A pin's line, from the outline's side to its port: deleting it hides the port, but not one joined to outside
const PIN_EDGE = "pin:";
export const isPinEdge = (id: string) => id.startsWith(PIN_EDGE);
export function toPinEdges(group: string, pins: { inputs: Pin[]; outputs: Pin[] }): Edge[] {
  const at = (name: string) => [name.slice(0, name.indexOf(".")), name.slice(name.indexOf(".") + 1)];
  const edge = (p: Pin, out: boolean): Edge => {
    const [block, port] = at(p.port.name);
    return {
      id: PIN_EDGE + p.port.name,
      type: "ortho",
      className: `edge-pin${p.locked ? " edge-pin-locked" : ""}`,
      deletable: !p.locked,
      ...(out
        ? { source: block, sourceHandle: port, target: GROUP_ID + group, targetHandle: `out:${p.port.name}` }
        : { source: GROUP_ID + group, sourceHandle: `in:${p.port.name}`, target: block, targetHandle: port }),
      data: { port: p.port.name },
    };
  };
  return [...pins.inputs.map((p) => edge(p, false)), ...pins.outputs.map((p) => edge(p, true))];
}

// Auto layout in a group's tab: its blocks, from the corner they had, so that its node in the graph does not move. The
// outline is a node with the pins as ports on its sides, so that the blocks go where their lines run. The pins go in as
// the file has their ports: groupPins gives them by where the blocks are now, and a layout from that is another each time.
export async function groupLayout(
  graph: GraphView,
  group: string,
  pins: { inputs: Pin[]; outputs: Pin[] },
  internal: (id: string) => InternalNode | undefined,
): Promise<Layout> {
  const file = graph.blocks.flatMap((b) => [...b.inputs, ...b.outputs].map((p) => `${b.id}.${p.name}`));
  const inFile = (ps: Pin[]) => [...ps].sort((p, q) => file.indexOf(p.port.name) - file.indexOf(q.port.name));
  const [inputs, outputs] = [inFile(pins.inputs), inFile(pins.outputs)];
  const outline = {
    id: GROUP_ID + group,
    members: graph.blocks.map((b) => b.id),
    padding: { top: GROUP_MARGIN + GROUP_TITLE + 12, side: PIN_ROOM + 12 },
    ports: [
      ...inputs.map((p) => ({ handle: `in:${p.port.name}`, type: "source" as const, side: "WEST" as const })),
      ...outputs.map((p) => ({ handle: `out:${p.port.name}`, type: "target" as const, side: "EAST" as const })),
    ],
  };
  const lines = [
    ...graph.edges.map((e) => ({ ...e, sourceHandle: e.sourcePort, targetHandle: e.targetPort })),
    ...toPinEdges(group, { inputs, outputs }).map((e) => ({
      ...e,
      sourceHandle: e.sourceHandle ?? null,
      targetHandle: e.targetHandle ?? null,
    })),
  ];
  const laid = await elkLayout([outline], lines, internal);
  const corner = (ps: { x: number; y: number }[]) => [Math.min(...ps.map((p) => p.x)), Math.min(...ps.map((p) => p.y))];
  const [was, now] = [corner(graph.blocks), corner(laid.nodes)];
  const [dx, dy] = [was[0] - now[0], was[1] - now[1]];
  return {
    nodes: laid.nodes.map((n) => ({ ...n, x: n.x + dx, y: n.y + dy })),
    routes: Object.fromEntries(
      Object.entries(laid.routes)
        .filter(([id]) => !isPinEdge(id))
        .map(([id, line]) => [id, line.map(([x, y]): [number, number] => [x + dx, y + dy])]),
    ),
  };
}

// The robot's node is in every graph, its robot chosen or not. group: in a group's tab it is not drawn: what joins its
// blocks to it goes out through the pins. A sub-graph file has none: the graph that places it drives the robot.
export function toNodes(graph: GraphView, group: string | null): AnyNode[] {
  return [
    ...graph.uris.map((u): UriNode => ({ id: u.id, type: "uri", position: { x: u.x, y: u.y }, data: { uri: u } })),
    ...graph.resources.map((r): ResourceNode => ({
      id: r.id,
      type: "resource",
      position: { x: r.x, y: r.y },
      data: { resource: r },
    })),
    ...graph.blocks.map((b): BlockNode | LoopNode =>
      b.kind === "loop"
        ? { id: b.id, type: "loop", position: { x: b.x, y: b.y }, data: { block: b } }
        : { id: b.id, type: "block", position: { x: b.x, y: b.y }, data: { block: b } },
    ),
    // last: the graph's own nodes come first in the page
    ...(group === null && !graph.subgraph
      ? [
          {
            id: WORLD_ID,
            type: "world",
            position: { x: graph.world.x, y: graph.world.y },
            data: { world: graph.world },
            deletable: false,
          } as WorldNode,
        ]
      : []),
  ];
}

export function boxOfNode(graph: GraphView, id: string): string | null {
  return graph.blocks.find((b) => b.id === id)?.box ?? graph.resources.find((r) => r.id === id)?.box ?? null;
}

type Rect = { x: number; y: number; width: number; height: number };

// A frame is another object with every change of a node. Without measured, ReactFlow forgets where it found the frame's
// ends (the pins) and measures them again; a new object that comes between the measuring and the render that shows it
// leaves the frame without ends for good, and no line is drawn to it. When the pins move, PinSide has them measured.
const sizeOf = ({ width, height }: Rect) => ({ width, height, measured: { width, height } });

// The frame of a box is what is in it, with a margin and its title; the file and the layout hold no place for it. A box
// with nothing in it sits below the others.
// side: how far a group's outline is from its blocks at the left and the right. lines: by box, the lines from one of its
// nodes to another: the frame holds them too, so that a line going round its blocks is not drawn on the frame.
function boxRects(
  graph: GraphView,
  nodes: AnyNode[],
  leaveOut: Set<string> = new Set(),
  side = GROUP_MARGIN,
  pinHeight = 0,
  lines: Map<string, Point[][]> = new Map(),
): Map<string, Rect | null> {
  const out = new Map<string, Rect | null>();
  for (const box of graph.boxes) {
    const members = nodes.filter((n) => n.type !== "uri" && boxOfNode(graph, n.id) === box && !leaveOut.has(n.id));
    if (members.length === 0) {
      out.set(box, null);
      continue;
    }
    let left = Math.min(...members.map((n) => n.position.x));
    let top = Math.min(...members.map((n) => n.position.y));
    let right = Math.max(...members.map((n) => n.position.x + (n.measured?.width ?? 180)));
    let bottom = Math.max(...members.map((n) => n.position.y + (n.measured?.height ?? 80)));
    // The outlines of its groups are inside it too, their titles included
    for (const [id, r] of groupRects(graph, nodes, leaveOut, side, pinHeight)) {
      const g = graph.groups.find((x) => x.id === id);
      if (!r || !g || !g.blocks.some((b) => boxOfNode(graph, b) === box)) continue;
      left = Math.min(left, r.x);
      top = Math.min(top, r.y);
      right = Math.max(right, r.x + r.width);
      bottom = Math.max(bottom, r.y + r.height);
    }
    for (const p of (lines.get(box) ?? []).flat()) {
      left = Math.min(left, p.x);
      top = Math.min(top, p.y);
      right = Math.max(right, p.x);
      bottom = Math.max(bottom, p.y);
    }
    out.set(box, {
      x: left - MARGIN,
      y: top - MARGIN - TITLE,
      width: right - left + 2 * MARGIN,
      height: bottom - top + 2 * MARGIN + TITLE,
    });
  }
  return out;
}

export function toFrames(
  graph: GraphView,
  nodes: AnyNode[],
  budget: ThreadBudget | null,
  target: string | null,
  selected: Set<string>,
  side = GROUP_MARGIN,
  pinHeight = 0,
  lines: Map<string, Point[][]> = new Map(),
): BoxNode[] {
  const rects = boxRects(graph, nodes, new Set(), side, pinHeight, lines);
  // An empty box goes below what is placed, the robot node too: in a new graph both would be at the corner
  const world = nodes.find((n) => n.type === "world");
  const placed = [
    ...[...rects.values()].filter((r): r is Rect => r !== null),
    ...(world
      ? [
          {
            x: world.position.x,
            y: world.position.y,
            width: world.measured?.width ?? 190,
            height: world.measured?.height ?? 120,
          },
        ]
      : []),
  ];
  const emptyY = placed.length > 0 ? Math.max(...placed.map((r) => r.y + r.height)) + MARGIN * 2 : 0;
  let emptyX = placed.length > 0 ? Math.min(...placed.map((r) => r.x)) : 0;
  const frames: BoxNode[] = [];
  for (const [box, rect] of rects) {
    const r = rect ?? { x: emptyX, y: emptyY, ...EMPTY_BOX };
    if (!rect) emptyX += EMPTY_BOX.width + MARGIN;
    const id = BOX_ID + box;
    frames.push({
      id,
      type: "box",
      position: { x: r.x, y: r.y },
      ...sizeOf(r),
      zIndex: -1,
      dragHandle: ".box-head",
      connectable: false,
      selected: selected.has(id),
      data: {
        box,
        threads: budget?.boxes.find((b) => b.name === box)?.threads ?? null,
        empty: !rect,
        target: target === box,
      },
    });
  }
  return frames;
}

export function boxAt(
  graph: GraphView,
  nodes: AnyNode[],
  at: { x: number; y: number },
  leaveOut: Set<string> = new Set(),
): string | null {
  const rects = boxRects(graph, nodes, leaveOut);
  const frames = toFrames(graph, nodes, null, null, new Set());
  for (const box of graph.boxes) {
    // What is being dragged does not count, or its own frame would always be under the mouse; a box left empty
    // by that has no frame to speak of
    const r = rects.get(box);
    const empty = frames.find((f) => f.data.box === box && f.data.empty);
    const shape = r ?? (empty ? { ...empty.position, width: empty.width!, height: empty.height! } : null);
    if (shape && at.x >= shape.x && at.x <= shape.x + shape.width && at.y >= shape.y && at.y <= shape.y + shape.height)
      return box;
  }
  return null;
}

// A group's outline is its blocks, with a margin and its title, as a box's frame is
// pinHeight: in a group's tab, how tall its pins make it (pinNeed): the outline holds them, with room below the last
function groupRects(
  graph: GraphView,
  nodes: AnyNode[],
  leaveOut: Set<string> = new Set(),
  side = GROUP_MARGIN,
  pinHeight = 0,
): Map<string, Rect | null> {
  const out = new Map<string, Rect | null>();
  for (const g of graph.groups) {
    const members = nodes.filter((n) => g.blocks.includes(n.id) && !leaveOut.has(n.id));
    if (members.length === 0) {
      out.set(g.id, null);
      continue;
    }
    const left = Math.min(...members.map((n) => n.position.x));
    const top = Math.min(...members.map((n) => n.position.y));
    const right = Math.max(...members.map((n) => n.position.x + (n.measured?.width ?? 180)));
    const bottom = Math.max(...members.map((n) => n.position.y + (n.measured?.height ?? 80)));
    const height = Math.max(bottom - top + 2 * GROUP_MARGIN + GROUP_TITLE, pinHeight);
    out.set(g.id, { x: left - side, y: top - GROUP_MARGIN - GROUP_TITLE, width: right - left + 2 * side, height });
  }
  return out;
}

export function toGroupFrames(
  graph: GraphView,
  nodes: AnyNode[],
  target: string | null,
  selected: Set<string>,
  pins: { inputs: Pin[]; outputs: Pin[] } | null = null,
  pinHeight = 0,
): GroupNode[] {
  const frames: GroupNode[] = [];
  for (const [id, r] of groupRects(graph, nodes, new Set(), pins ? PIN_ROOM : GROUP_MARGIN, pinHeight)) {
    if (!r) continue;
    const group = graph.groups.find((g) => g.id === id)!;
    frames.push({
      id: GROUP_ID + id,
      type: "group",
      position: { x: r.x, y: r.y },
      ...sizeOf(r),
      zIndex: -1,
      dragHandle: ".group-head", // as a box's: its title carries its blocks
      connectable: false,
      selected: selected.has(GROUP_ID + id),
      data: {
        group,
        box: graph.blocks.find((b) => b.id === group.blocks[0])?.box ?? null,
        target: target === id,
        pins,
      },
    });
  }
  return frames;
}

// What a drag changes of the groups, as with boxes: the blocks dropped on a group's node go in it; dropped anywhere
// else they only move. A block leaves its group from its details, in the group's tab.
export function groupMoves(
  graph: GraphView,
  nodes: AnyNode[],
  at: { x: number; y: number },
  dragged: string[],
): { nodes: string[]; group: string } | null {
  const under = nodes.find(
    (n) =>
      n.type === "loop" &&
      !dragged.includes(n.id) &&
      at.x >= n.position.x &&
      at.x <= n.position.x + (n.measured?.width ?? 180) &&
      at.y >= n.position.y &&
      at.y <= n.position.y + (n.measured?.height ?? 80),
  );
  if (!under) return null;
  const group = loopGroup(under.id);
  const going = dragged.filter(
    (id) =>
      !isLoopId(id) &&
      graph.blocks.some((b) => b.id === id) &&
      !graph.groups.some((g) => g.id === group && g.blocks.includes(id)),
  );
  return going.length > 0 ? { nodes: going, group } : null;
}

// lane: which of the lines out of its node it is, so that those that go round do not lie on each other
export function toEdges(graph: GraphView, problems: ProblemIndex, dropping: Set<string>, routes: Routes): Edge[] {
  const lanes = new Map<string, number>();
  return graph.edges.map((e) => ({
    type: "ortho",
    className: [
      e.crossesBoxes ? "edge-cross" : "",
      markClass(problems.edges.get(edgeKey(e.from, e.to))).trim(),
      dropping.has(e.id) ? "edge-dropping" : "",
    ]
      .filter(Boolean)
      .join(" "),
    id: e.id,
    source: e.source,
    sourceHandle: e.sourcePort,
    target: e.target,
    targetHandle: e.targetPort,
    data: {
      from: e.from,
      to: e.to,
      route: routes[e.id],
      lane: lanes.set(e.source, (lanes.get(e.source) ?? -1) + 1).get(e.source)!,
    },
  }));
}

// Under the sim target, each binding of a block's port to the world (its sim:) as a line to the world node: from an
// output into its sensor, from an actuator to the written input. A folded group's block is bound through its node's pin.
export const SIM_EDGE = "sim:";
export function toBindingEdges(full: GraphView, graph: GraphView, target: Target): Edge[] {
  const world = graph.world;
  if (target !== "sim" || !world.resources) return [];
  const owner = foldedInto(full);
  const out: Edge[] = [];
  for (const b of full.blocks) {
    const shownAs = graph.blocks.some((x) => x.id === b.id) ? b.id : owner.get(b.id);
    const node = shownAs === undefined ? undefined : graph.blocks.find((x) => x.id === shownAs);
    if (!node) continue;
    for (const [port, res] of Object.entries(b.sim)) {
      const r = world.resources.find((x) => x.name === res);
      const handle = node.id === b.id ? port : `${b.id}.${port}`;
      const input = node.inputs.some((p) => p.name === handle);
      if (!r || (!input && !node.outputs.some((p) => p.name === handle))) continue;
      out.push({
        id: `${SIM_EDGE}${b.id}.${port}`,
        type: "ortho",
        className: "edge-sim",
        ...(input
          ? { source: WORLD_ID, sourceHandle: res, target: node.id, targetHandle: handle }
          : { source: node.id, sourceHandle: handle, target: WORLD_ID, targetHandle: res }),
        data: { bind: { node: b.id, port } },
      });
    }
  }
  return out;
}

export function sameRoutes(a: Record<string, Point[]>, b: Record<string, Point[]>): boolean {
  const ka = Object.keys(a);
  if (ka.length !== Object.keys(b).length) return false;
  return ka.every((k) => {
    const p = a[k],
      q = b[k];
    return q !== undefined && p.length === q.length && p.every((pt, i) => pt.x === q[i].x && pt.y === q[i].y);
  });
}

// The edges with the lines worked out for them (routeAll); one with none keeps the layout's
export function withRoutes(edges: Edge[], auto: Record<string, Point[]>): Edge[] {
  return edges.map((e) => {
    const line = auto[e.id];
    return line ? { ...e, data: { ...e.data, route: line.map((p): [number, number] => [p.x, p.y]) } } : e;
  });
}

// Where React Flow puts an edge's end at a handle: the middle of its outer side
export function handleEnd(
  n: InternalNode | undefined,
  type: "source" | "target",
  handle: string | null | undefined,
): Point | null {
  const all = n?.internals.handleBounds?.[type];
  if (!n || !all || all.length === 0) return null;
  const h = handle ? all.find((x) => x.id === handle) : all[0];
  if (!h) return null;
  const p = n.internals.positionAbsolute;
  const dx = h.position === Position.Right ? h.width : h.position === Position.Left ? 0 : h.width / 2;
  return { x: p.x + h.x + dx, y: p.y + h.y + h.height / 2 };
}

// A new graph keeps what the canvas knows about the nodes it already has
export function keepState(previous: AnyNode[], next: AnyNode[]): AnyNode[] {
  const before = new Map(previous.map((n) => [n.id, n]));
  return next.map((n) => {
    const old = before.get(n.id);
    if (!old) return n;
    return {
      ...n,
      selected: old.selected,
      measured: old.measured,
      dragging: old.dragging,
      position: old.dragging ? old.position : n.position,
    } as AnyNode;
  });
}

// A folded group's node is not a block: its pin is its block's port, named block.port, which full has
function inner(
  full: GraphView,
  node: string,
  handle: string | null,
): [GraphView["blocks"][number] | undefined, string | null] {
  if (!isLoopId(node) || !handle?.includes(".")) return [undefined, handle];
  const dot = handle.indexOf(".");
  return [full.blocks.find((x) => x.id === handle.slice(0, dot)), handle.slice(dot + 1)];
}

function outType(full: GraphView, graph: GraphView, node: string, handle: string | null): GraphPort | null {
  if (isLoopId(node)) {
    const [b, port] = inner(full, node, handle);
    return b?.outputs.find((p) => p.name === port) ?? null;
  }
  const b = graph.blocks.find((x) => x.id === node);
  if (b) return b.outputs.find((p) => p.name === handle) ?? null;
  const r = graph.resources.find((x) => x.id === node);
  if (r && handle === null)
    return { name: r.id, role: "output", type: r.type || null, trigger: null, generic: false, unknown: false };
  return null;
}

// Only that the two types differ (a block only in the world's message fits an input that decodes from it); every
// other rule is fw check's. graph: what the canvas shows, whose ports the line joins; full: the graph's blocks,
// those a group folds too. A binding to the world names its block's port, and a folded group's node is not its
// blocks, so the world's rules read full.
export function wireProblem(
  full: GraphView,
  graph: GraphView,
  c: { source: string | null; sourceHandle?: string | null; target: string | null; targetHandle?: string | null },
): string | null {
  if (!c.source || !c.target) return null;
  // To the outline's side in a group's tab: no line, the port is shown on the group's node, where its lines are drawn
  if (isGroupId(c.source) || isGroupId(c.target)) return null;
  if (c.source === WORLD_ID && c.sourceHandle === HARDWARE_HANDLE)
    // the robot's hardware
    return c.targetHandle ? hardwareProblem(full, c.target, c.targetHandle, true) : null;
  if (c.source !== WORLD_ID && c.target !== WORLD_ID && c.targetHandle) {
    const p = hardwareProblem(full, c.target, c.targetHandle, false);
    if (p) return p;
  }
  if (c.source === WORLD_ID || c.target === WORLD_ID) {
    if (c.source === c.target) return "the world is not bound to itself";
    const [node, port, res] =
      c.source === WORLD_ID ? [c.target, c.targetHandle, c.sourceHandle] : [c.source, c.sourceHandle, c.targetHandle];
    return port && res ? bindProblem(full, node, port, res) : null;
  }
  const from = outType(full, graph, c.source, c.sourceHandle ?? null);
  const [into, port] = isLoopId(c.target)
    ? inner(full, c.target, c.targetHandle ?? null)
    : [graph.blocks.find((x) => x.id === c.target), c.targetHandle ?? null];
  const to = into?.inputs.find((p) => p.name === port);
  if (!from?.type || !to?.type || from.generic || to.generic || from.type === to.type) return null;
  if (from.decodes?.includes(to.type)) return null; // the world's message, decoded into the input's type (fw check's sim)
  return `${endpointText(c.source, c.sourceHandle)} is ${from.type}, ${endpointText(c.target, c.targetHandle)} is ${to.type}`;
}

// A refused wire, held for a while under the canvas; a binding refused for a missing TypeAdapter offers to write it
export type Held = { text: string; adapter: { portType: string; msg: string } | null };
export function heldOf(
  full: GraphView,
  graph: GraphView,
  c: { source: string; sourceHandle: string | null; target: string; targetHandle: string | null },
): Held | null {
  const text = wireProblem(full, graph, c);
  if (text === null) return null;
  const world = (c.source === WORLD_ID || c.target === WORLD_ID) && c.sourceHandle !== HARDWARE_HANDLE;
  const [node, port, res] =
    c.source === WORLD_ID ? [c.target, c.targetHandle, c.sourceHandle] : [c.source, c.sourceHandle, c.targetHandle];
  return { text, adapter: world && port && res ? missingAdapter(full, node, port, res) : null };
}

export function endpointText(node: string, handle: string | null | undefined): string {
  if (isLoopId(node) && handle) return handle; // a folded group's port is its block's
  return handle ? `${node}.${handle}` : node;
}
