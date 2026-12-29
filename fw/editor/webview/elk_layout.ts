// Auto layout (and the tree's data view): ELK's layered layout, left to right, a group (a box) as a node with
// what is in it inside, every port where the page drew it, and the edges' lines in right angles round the nodes. It
// works from what the canvas measured, so it runs in the page and not in the extension host.
import type { InternalNode } from "@xyflow/react";
import { Position } from "@xyflow/react";
import ELK from "elkjs/lib/elk.bundled.js";
import type { ElkExtendedEdge, ElkNode, ElkPort } from "elkjs/lib/elk-api";
import type { GraphView } from "../shared/protocol";
import { WORLD_ID } from "../shared/protocol";

// What is laid out, in the order the file has it: a node by its id, or a group of them with the room its frame takes
// A group with an id is a node edges can end on too: ports, each on its side, in the order that crosses fewest lines
// (a group's outline in its tab, with its pins)
export type LayoutPort = { handle: string; type: "source" | "target"; side: "WEST" | "EAST" };
// column: a node with the first column to itself, never between the boxes (the robot)
export type LayoutItem =
  | string
  | { column: string }
  | { members: string[]; padding: { top: number; side: number }; id?: string; ports?: LayoutPort[] };
export type LayoutEdge = {
  id: string;
  source: string;
  sourceHandle: string | null;
  target: string;
  targetHandle: string | null;
};
export type Layout = { nodes: { id: string; x: number; y: number }[]; routes: Record<string, [number, number][]> };

const DEFAULT_SIZE = { width: 180, height: 80 }; // a node the canvas has not measured yet

const COLUMN_GROWS = 60; // the rows the robot node gets while a world runs

// The spacing, on the graph and again on each group: ELK takes a group's own, not the graph's
const SPACING = {
  "elk.spacing.nodeNode": "40",
  "elk.layered.spacing.nodeNodeBetweenLayers": "90",
  "elk.spacing.edgeNode": "16",
  "elk.layered.spacing.edgeNodeBetweenLayers": "20",
  "elk.spacing.edgeEdge": "10",
  "elk.layered.spacing.edgeEdgeBetweenLayers": "10",
};
const OPTIONS = {
  "elk.algorithm": "layered",
  "elk.direction": "RIGHT",
  "elk.edgeRouting": "ORTHOGONAL",
  "elk.hierarchyHandling": "INCLUDE_CHILDREN",
  "elk.json.shapeCoords": "ROOT",
  "elk.json.edgeCoords": "ROOT",
  // File order, unless another order crosses fewer edges, as the layout before
  "elk.layered.considerModelOrder.strategy": "NODES_AND_EDGES",
  "elk.layered.nodePlacement.strategy": "NETWORK_SIMPLEX",
  ...SPACING,
  "elk.padding": "[top=20,left=20,bottom=20,right=20]",
};

let elk: InstanceType<typeof ELK> | null = null;

// The graph: the URIs, the boxes, then what is in none, and the robot's node when it is drawn. frame: the margin round a
// box's frame and the height of its title, so that ELK leaves room for them; an empty box's frame sits below the others,
// as before. more: lines the graph's edges do not have (the bindings to the world, under the sim target).
export function autoLayout(
  graph: GraphView,
  internal: (id: string) => InternalNode | undefined,
  frame: { margin: number; title: number },
  more: LayoutEdge[] = [],
): Promise<Layout> {
  const padding = { top: frame.margin + frame.title + 12, side: frame.margin + 12 };
  const outside = (box: string | null) => box === null || !graph.boxes.includes(box);
  const items: LayoutItem[] = [
    ...graph.uris.map((u) => u.id),
    ...graph.boxes.map((box) => ({
      members: [...graph.resources, ...graph.blocks].filter((n) => n.box === box).map((n) => n.id),
      padding,
    })),
    ...graph.resources.filter((r) => outside(r.box)).map((r) => r.id),
    ...graph.blocks.filter((b) => outside(b.box)).map((b) => b.id),
    ...(graph.world && internal(WORLD_ID) ? [graph.world.none ? WORLD_ID : { column: WORLD_ID }] : []),
  ];
  const edges = [
    ...graph.edges.map((e) => ({
      id: e.id,
      source: e.source,
      sourceHandle: e.sourcePort,
      target: e.target,
      targetHandle: e.targetPort,
    })),
    ...more,
  ];
  return elkLayout(items, edges, internal);
}

export async function elkLayout(
  items: LayoutItem[],
  links: LayoutEdge[],
  internal: (id: string) => InternalNode | undefined,
): Promise<Layout> {
  elk ??= new ELK();
  // ELK's ids are its own: a name in the graph can be anything
  const nodeOf = new Map<string, string>(); // ELK id -> node
  const portIds = new Map<string, string>(); // node, side, handle -> ELK id
  const beyond = new Map<string, number>(); // ELK port id -> how far past the node's side React Flow puts the end
  const portKey = (node: string, type: "source" | "target", handle: string | null) =>
    `${node}\0${type}\0${handle ?? ""}`;

  const leaf = (id: string): ElkNode => {
    const elkId = `n${nodeOf.size}`;
    nodeOf.set(elkId, id);
    const n = internal(id);
    const width = n?.measured.width ?? DEFAULT_SIZE.width;
    const height = n?.measured.height ?? DEFAULT_SIZE.height;
    const ports: ElkPort[] = [];
    for (const type of ["source", "target"] as const) {
      const bounds = n?.internals.handleBounds?.[type] ?? [];
      bounds.forEach((h, i) => {
        const portId = `${elkId}p${ports.length}`;
        // Where React Flow puts an edge's end is the middle of the handle's outer side, which sticks out of the node;
        // ELK keeps a port on the side, so the line is drawn out to the end afterwards
        // By where the handle is drawn, not by what it is: the robot's actuators send from the left
        const east = h.position === Position.Right;
        const side = east ? width : 0;
        beyond.set(portId, (east ? h.x + h.width : h.x) - side);
        ports.push({
          id: portId,
          x: side,
          y: h.y + h.height / 2,
          width: 0,
          height: 0,
          layoutOptions: { "elk.port.side": east ? "EAST" : "WEST" },
        });
        // An edge that names no handle has the first one, as React Flow draws it
        if (h.id) portIds.set(portKey(id, type, h.id), portId);
        if (i === 0) portIds.set(portKey(id, type, null), portId);
      });
    }
    return { id: elkId, width, height, ports, layoutOptions: { "elk.portConstraints": "FIXED_POS" } };
  };

  const children: ElkNode[] = [];
  const compound = new Set<string>(); // groups edges can end on
  const first = new Set<string>(); // ELK ids of the first column
  items.forEach((item, i) => {
    if (typeof item === "string") children.push(leaf(item));
    else if ("column" in item) {
      const node = leaf(item.column);
      node.height! += COLUMN_GROWS;
      first.add(node.id);
      children.push(node);
    } else if (item.members.length > 0) {
      const { top, side } = item.padding;
      const ports: ElkPort[] = (item.ports ?? []).map((p, k) => {
        const portId = `g${i}q${k}`;
        if (item.id !== undefined) portIds.set(portKey(item.id, p.type, p.handle), portId);
        return { id: portId, width: 0, height: 0, layoutOptions: { "elk.port.side": p.side } };
      });
      if (item.id !== undefined) compound.add(item.id);
      children.push({
        id: `g${i}`,
        children: item.members.map(leaf),
        ports,
        layoutOptions: {
          ...SPACING,
          "elk.padding": `[top=${top},left=${side},bottom=${side},right=${side}]`,
          ...(ports.length > 0 ? { "elk.portConstraints": "FIXED_SIDE" } : {}),
        },
      });
    }
  });

  const inColumns = (c: ElkNode) => {
    c.layoutOptions = { ...c.layoutOptions, "elk.partitioning.partition": first.has(c.id) ? "0" : "1" };
    c.children?.forEach(inColumns);
  };
  if (first.size > 0) children.forEach(inColumns);

  const known = new Set([...nodeOf.values(), ...compound]);
  const elkIdOf = new Map([...nodeOf].map(([e, n]) => [n, e]));
  const edgeOf = new Map<string, string>();
  const edges: ElkExtendedEdge[] = [];
  for (const e of links) {
    if (!known.has(e.source) || !known.has(e.target)) continue;
    const id = `e${edges.length}`;
    edgeOf.set(id, e.id);
    edges.push({
      id,
      sources: [portIds.get(portKey(e.source, "source", e.sourceHandle)) ?? elkIdOf.get(e.source)!],
      targets: [portIds.get(portKey(e.target, "target", e.targetHandle)) ?? elkIdOf.get(e.target)!],
    });
  }

  const out = await elk.layout({
    id: "root",
    layoutOptions: first.size > 0 ? { ...OPTIONS, "elk.partitioning.activate": "true" } : OPTIONS,
    children,
    edges,
  });
  const nodes: Layout["nodes"] = [];
  const walk = (n: ElkNode) => {
    const id = nodeOf.get(n.id);
    if (id !== undefined) nodes.push({ id, x: n.x ?? 0, y: n.y ?? 0 });
    for (const c of n.children ?? []) walk(c);
  };
  walk(out);
  // The top left node at the origin, as the layout before put it: ELK's own margins and a box's room are left out
  const dx = nodes.length > 0 ? Math.min(...nodes.map((n) => n.x)) : 0;
  const dy = nodes.length > 0 ? Math.min(...nodes.map((n) => n.y)) : 0;
  for (const n of nodes) {
    n.x -= dx;
    n.y -= dy;
  }
  const routes: Layout["routes"] = {};
  for (const e of out.edges ?? []) {
    const id = edgeOf.get(e.id);
    const sections = e.sections ?? [];
    if (id === undefined || sections.length === 0) continue;
    // A line between levels (out of a box, into another) comes in sections, each after the one before it
    const byId = new Map(sections.map((x) => [x.id, x]));
    const first = sections.find((x) => !(x.incomingSections ?? []).some((i) => byId.has(i))) ?? sections[0];
    const points: { x: number; y: number }[] = [];
    const seen = new Set<string>();
    for (let x: typeof first | undefined = first; x && !seen.has(x.id); x = byId.get(x.outgoingSections?.[0] ?? "")) {
      seen.add(x.id);
      points.push(...(points.length === 0 ? [x.startPoint] : []), ...(x.bendPoints ?? []), x.endPoint);
    }
    if (seen.size !== sections.length || points.length < 2) continue;
    const shift = (node: string | undefined) => (node === undefined ? 0 : (beyond.get(node) ?? 0));
    const last = points.length - 1,
      head = points[0]!,
      tail = points[last]!; // two points at least
    points[0] = { x: head.x + shift(e.sources[0]), y: head.y };
    points[last] = { x: tail.x + shift(e.targets[0]), y: tail.y };
    routes[id] = points.map((p) => [p.x - dx, p.y - dy]);
  }
  return { nodes, routes };
}
