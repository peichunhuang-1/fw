// The canvas: the graph's nodes, frames and edges, what is dragged, connected and deleted on it, and its
// panels
import type { Connection, Edge, NodeChange, OnBeforeDelete } from "@xyflow/react";
import { Background, Panel, ReactFlow, useEdgesState, useNodesState, useReactFlow, useStore } from "@xyflow/react";
import type { DragEvent } from "react";
import { useCallback, useEffect, useMemo, useRef, useState } from "react";
import { Icon } from "../../../shared/icons";
import type { Live } from "../../shared/live_stats";
import {
  dropsOf,
  edgeLive,
  edgeNote,
  edgeText as liveEdgeText,
  pinEdgeLive,
  pinEdgeNote,
  simEdgeLive,
} from "../../shared/live_stats";
import type { GraphView, PaletteItem, Problem, RunView, Target, ThreadBudget } from "../../shared/protocol";
import { HARDWARE_HANDLE, WORLD_ID } from "../../shared/protocol";
import { CLICK_SLOP, useClickWait } from "../click_wait";
import type { EdgeFocus } from "../edge_focus";
import { edgesInFocus, focusOf } from "../edge_focus";
import { keepLinesOnPress, useNodePress, withFocus } from "../edge_lift";
import { autoLayout, elkLayout } from "../elk_layout";
import { freeSpot, NEW_NODE } from "../free_spot";
import { GlassControls } from "../glass_lens";
import {
  foldedInto,
  foldGroups,
  groupOnly,
  groupPins,
  isLoopId,
  LOOP_ID,
  loopGroup,
  unfoldIds,
  unfoldMoves,
} from "../group_view";
import { OrthoEdgeView } from "../ortho_edge";
import type { Point, Rect as RouteRect, Wire } from "../ortho_route";
import { keptRoute, routeAll } from "../ortho_route";
import { hardwareFix } from "../sim_bind";
import {
  edgeKey,
  GraphContext,
  indexProblems,
  LiveContext,
  OverPortContext,
  ProblemContext,
  SelectionContext,
  TargetContext,
} from "./contexts";
import { Details, GroupDetails, HardwareMap, ResourceDetails, SimBinding, SubgraphProbes } from "./details";
import { host } from "./host";
import type { Held } from "./layout";
import {
  boxAt,
  boxOfNode,
  endpointText,
  groupMoves,
  handleEnd,
  heldOf,
  isPinEdge,
  keepState,
  sameRoutes,
  SIM_EDGE,
  toBindingEdges,
  toEdges,
  toFrames,
  toGroupFrames,
  toNodes,
  toPinEdges,
  wireProblem,
  withRoutes,
} from "./layout";
import type { AnyNode, BlockNode, BoxNode, GroupNode, ResourceNode, Routes, ShownNode } from "./model";
import {
  BOX_ID,
  GROUP_ID,
  GROUP_MARGIN,
  GROUP_TITLE,
  isBoxId,
  isFrameId,
  isGroupId,
  MARGIN,
  PALETTE_DATA,
  PIN_ROOM,
  TITLE,
} from "./model";
import { Block, Box, Group, LoopBlock, pinNeed, Resource, Uri } from "./nodes";
import type { ParamsState, ProblemFix } from "./panels";
import {
  BudgetView,
  CrashList,
  EdgeHint,
  ParamsOutcome,
  ParamsPanel,
  problemItems,
  ProblemList,
  RunButtons,
  WireHint,
} from "./panels";
import { World } from "./world";

// The middle of what the canvas shows, in its coordinates, and the box there: where New block's block goes once built.
// The canvas sets it; the palette, outside the canvas, asks it.
export let canvasMiddle: () => { x: number; y: number; box: string | null } | null = () => null;

const nodeTypes = { block: Block, loop: LoopBlock, resource: Resource, uri: Uri, box: Box, group: Group, world: World };
const edgeTypes = { ortho: OrthoEdgeView };
const FIT = { maxZoom: 1 };
const FIT_GROUP = { maxZoom: 1, padding: 0.25 }; // a group's tab: its pins' names are outside its outline

// focus: a group's tab, which shows its blocks; else the graph's, with each group folded into one node
export function Canvas({
  graph: full,
  focus,
  exposed,
  routes: allRoutes,
  problems,
  budget,
  fitNonce,
  run,
  live,
  params,
  forgetParamsResult,
  target,
}: {
  params: ParamsState;
  forgetParamsResult: () => void;
  graph: GraphView;
  focus: string | null;
  exposed: Record<string, string[]>;
  routes: Routes;
  problems: Problem[];
  budget: ThreadBudget | null;
  fitNonce: number;
  run: RunView | null;
  live: Live;
  target: Target;
}) {
  const graph = useMemo(
    () => (focus === null ? foldGroups(full, exposed, target) : groupOnly(full, focus)!),
    [full, focus, exposed, target],
  );
  // In a group's tab, the ports its node shows: on the outline's sides, a line to each from its port
  const pins = useMemo(
    () => (focus === null ? null : groupPins(full, focus, exposed, target)),
    [full, focus, exposed, target],
  );
  const pinEdges = useMemo(() => (focus === null || !pins ? [] : toPinEdges(focus, pins)), [focus, pins]);
  const bindEdges = useMemo(
    () => (focus === null ? toBindingEdges(full, graph, target) : []),
    [full, graph, target, focus],
  );
  // The last layout's lines: each stands while its two ends are where they were (keptRoute), a folded group's too
  const routes = allRoutes;
  const index = useMemo(() => indexProblems(problems), [problems]);
  // As a string, so that the edges are only touched when one starts dropping, not with each second's numbers.
  // Look up against full so edges folded onto a group's node (loop:<group>) resolve to their real inner blocks.
  const droppingKey = graph.edges
    .filter((e) => {
      const orig = full.edges.find((x) => x.id === e.id) ?? e;
      const l = edgeLive(full, orig, live);
      return l !== null && dropsOf(l) > 0;
    })
    .map((e) => e.id)
    .join("\n");
  const dropping = useMemo(() => new Set(droppingKey ? droppingKey.split("\n") : []), [droppingKey]);
  const [nodes, setNodes, onNodesChange] = useNodesState<AnyNode>(toNodes(graph, focus));
  const [edges, setEdges, onEdgesChange] = useEdgesState<Edge>([
    ...toEdges(graph, index, dropping, routes),
    ...pinEdges,
    ...bindEdges,
  ]);
  const nodePress = useNodePress();
  const [held, setHeld] = useState<Held | null>(null);
  const [selectedBoxes, setSelectedBoxes] = useState<Set<string>>(new Set());
  const [dropBox, setDropBox] = useState<string | null>(null);
  const [selectedGroups, setSelectedGroups] = useState<Set<string>>(new Set());
  const [dropGroup, setDropGroup] = useState<string | null>(null);
  const [overEdge, setOverEdge] = useState<string | null>(null);
  const [hintAt, setHintAt] = useState<{ x: number; y: number }>({ x: 0, y: 0 }); // the mouse, for the edge's hint
  const [openList, setOpenList] = useState<"problems" | "crashes" | "params" | null>(null); // one at a time: they take the same place
  // A list whose notice went (the last param written, the crashes cleared, the problems fixed) closes: else it would open
  // by itself when its notice comes again
  const noParams = params.groups.length === 0 && !params.failure;
  const noCrashes = !run || run.crashes.length === 0;
  const noProblems = !problems.some((p) => p.severity !== "info");
  useEffect(() => {
    if (
      (openList === "params" && noParams) ||
      (openList === "crashes" && noCrashes) ||
      (openList === "problems" && noProblems)
    )
      setOpenList(null);
  }, [openList, noParams, noCrashes, noProblems]);
  const [overNode, setOverNode] = useState<string | null>(null);
  const [overPort, setOverPort] = useState<EdgeFocus | null>(null);
  const [connecting, setConnecting] = useState(false);
  const [layoutError, setLayoutError] = useState<string | null>(null);
  // The details folded to their bar, with what is selected still selected: they stay folded until opened again.
  // Folded when the editor opens: a click selects without covering the canvas, and the bar names what is selected;
  // opened once, they stay open for what is selected next.
  const [detailsFolded, setDetailsFolded] = useState(true);
  const nodesRef = useRef(nodes);
  nodesRef.current = nodes;
  const flow = useReactFlow();
  // Every line round the nodes (routeAll), worked out again once the nodes stand still; while one is dragged, the lines
  // at it are drawn the simple way. A line of the last automatic layout stands while its ends do.
  const [auto, setAuto] = useState<Record<string, Point[]>>({});
  const autoRef = useRef(auto);
  autoRef.current = auto;
  // The frames of boxes and groups are not what lines go round, and they are drawn from the lines (boxLines): they do
  // not count, or each routing would size them, and their new size route again, without end
  const standing = useStore(
    useCallback((s) => {
      let k = "";
      for (const n of s.nodeLookup.values()) {
        if (n.dragging) return null;
        if (n.type === "box" || n.type === "group") continue;
        const p = n.internals.positionAbsolute,
          hb = n.internals.handleBounds;
        const hs = [...(hb?.source ?? []), ...(hb?.target ?? [])].map((h) => Math.round(h.y)).join(".");
        k += `${n.id}@${Math.round(p.x)},${Math.round(p.y)},${n.measured.width},${n.measured.height},${hs};`;
      }
      return k;
    }, []),
  );
  const edgesRef = useRef<Edge[]>([]);
  const refit = useRef(false);
  const graphRef = useRef(graph);
  graphRef.current = graph;
  const fullRef = useRef(full); // a binding names a folded group's block (wireProblem)
  fullRef.current = full;
  const lastFit = useRef(fitNonce);
  if (lastFit.current !== fitNonce) {
    lastFit.current = fitNonce;
    refit.current = true;
  }
  const lastTarget = useRef(target); // the world node comes and goes with the target: all of it in view again
  if (lastTarget.current !== target) {
    lastTarget.current = target;
    refit.current = true;
  }
  const hasWorld = !graph.world.none && !graph.subgraph; // the robot node: when its robot comes, all of it in view
  const lastWorld = useRef(hasWorld);
  if (lastWorld.current !== hasWorld) {
    lastWorld.current = hasWorld;
    refit.current = true;
  }

  useEffect(() => {
    setNodes((previous) => keepState(previous, toNodes(graph, focus)));
    setEdges((previous) => {
      const selected = new Set(previous.filter((e) => e.selected).map((e) => e.id));
      return withRoutes([...toEdges(graph, index, dropping, routes), ...pinEdges, ...bindEdges], autoRef.current).map(
        (e) => (selected.has(e.id) ? { ...e, selected: true } : e),
      );
    });
    if (refit.current) {
      refit.current = false;
      requestAnimationFrame(() => void flow.fitView(focus === null ? FIT : FIT_GROUP));
    }
  }, [graph, focus, routes, index, dropping, pinEdges, bindEdges, target, setNodes, setEdges, flow]);

  // The lines worked out round the nodes: only the edges change, so that the frames (and their pins) are not made again
  useEffect(() => setEdges((previous) => withRoutes(previous, auto)), [auto, setEdges]);

  edgesRef.current = edges;
  const wiring = edges.map((e) => `${e.id}|${e.source}|${e.sourceHandle}|${e.target}|${e.targetHandle}`).join("\n");
  useEffect(() => {
    if (standing === null) return;
    const frame = requestAnimationFrame(() => {
      const wires: Wire[] = [];
      for (const e of edgesRef.current) {
        if (e.type !== "ortho") continue;
        const s = handleEnd(flow.getInternalNode(e.source), "source", e.sourceHandle);
        const t = handleEnd(flow.getInternalNode(e.target), "target", e.targetHandle);
        if (s && t) wires.push({ id: e.id, s, t, kept: keptRoute(routes[e.id], s, t) });
      }
      // What lines go round: the nodes, not the frames of boxes and groups
      const rects: RouteRect[] = flow.getNodes().flatMap((n) => {
        const i = n.type === "box" || n.type === "group" ? undefined : flow.getInternalNode(n.id);
        return i?.measured.width && i.measured.height
          ? [
              {
                x: i.internals.positionAbsolute.x,
                y: i.internals.positionAbsolute.y,
                width: i.measured.width,
                height: i.measured.height,
              },
            ]
          : [];
      });
      // The same lines again change nothing: no new edges, frames or render
      const next = routeAll(wires, rects);
      setAuto((old) => (sameRoutes(old, next) ? old : next));
    });
    return () => cancelAnimationFrame(frame);
  }, [standing, wiring, routes, flow]);

  useEffect(() => {
    canvasMiddle = () => {
      const pane = document.querySelector(".react-flow")?.getBoundingClientRect();
      if (!pane || pane.width === 0) return null;
      const at = flow.screenToFlowPosition({ x: pane.left + pane.width / 2, y: pane.top + pane.height / 2 });
      return { x: at.x, y: at.y, box: boxAt(graphRef.current, nodesRef.current, at) };
    };
    return () => {
      canvasMiddle = () => null;
    };
  }, [flow]);

  useEffect(() => {
    if (!held) return;
    const timer = setTimeout(() => setHeld(null), held.adapter ? 20_000 : 5000); // an offer stays long enough to take
    return () => clearTimeout(timer);
  }, [held]);

  const isValidConnection = useCallback(
    (c: Edge | Connection) => wireProblem(fullRef.current, graphRef.current, c) === null,
    [],
  );

  // The document changes, and the nodes and edges follow it; the canvas never removes anything by itself
  const onBeforeDelete: OnBeforeDelete<ShownNode, Edge> = async ({ nodes: gone, edges: all }) => {
    // A pin's line taken away: the port is no longer shown on the group's node
    const pinGone = all.filter((e) => isPinEdge(e.id));
    for (const e of pinGone)
      if (focus !== null)
        host.postMessage({ type: "expose", group: focus, port: (e.data as { port: string }).port, on: false });
    // A binding's line taken away: the port is no longer bound to the world
    const nodeGone = new Set(gone.map((n) => n.id));
    for (const e of all.filter((x) => x.id.startsWith(SIM_EDGE))) {
      const { node, port } = (e.data as { bind: { node: string; port: string } }).bind;
      if (!nodeGone.has(node)) host.postMessage({ type: "bind", node, port, resource: null });
    }
    const goneEdges = all.filter((e) => !isPinEdge(e.id) && !e.id.startsWith(SIM_EDGE));
    if (gone.length === 0 && goneEdges.length === 0) return false;
    const nodeIds = new Set(gone.map((n) => n.id));
    host.postMessage({
      type: "remove",
      nodes: unfoldIds(
        full,
        [...nodeIds].filter((n) => !isFrameId(n)),
      ), // a group's node takes its blocks, and with them the group
      edges: goneEdges.flatMap((e) =>
        nodeIds.has(e.source) || nodeIds.has(e.target) ? [] : [e.data as { from: string; to: string }],
      ),
      boxes: [...nodeIds].filter(isBoxId).map((n) => n.slice(BOX_ID.length)),
      groups: [...nodeIds].filter(isGroupId).map((n) => n.slice(GROUP_ID.length)), // an outline's blocks stay
    });
    return false;
  };

  const onDrop = (e: DragEvent) => {
    const data = e.dataTransfer.getData(PALETTE_DATA);
    if (!data) return;
    e.preventDefault();
    const at = flow.screenToFlowPosition({ x: e.clientX, y: e.clientY });
    // The box is the one under the pointer; the node goes there, clear of the nodes already shown
    const taken = nodes.map((n) => ({
      ...n.position,
      width: n.measured?.width ?? NEW_NODE.width,
      height: n.measured?.height ?? NEW_NODE.height,
    }));
    const spot = freeSpot(at, NEW_NODE, taken);
    host.postMessage({
      type: "add",
      item: JSON.parse(data) as PaletteItem,
      box: boxAt(graph, nodes, at),
      x: spot.x,
      y: spot.y,
    });
  };

  const pinHeight = useStore(
    useCallback(
      (s) =>
        pinNeed(
          s.nodeLookup,
          graph.blocks.map((b) => b.id),
          pins,
        ),
      [graph, pins],
    ),
  );
  // The lines inside each box, once worked out round its nodes
  // A line at a node being dragged is worked out again once it stands: till then it is not held
  const draggedKey = nodes
    .filter((n) => n.dragging)
    .map((n) => n.id)
    .join("\n");
  const boxLines = useMemo(() => {
    const out = new Map<string, Point[][]>();
    const dragged = new Set(draggedKey.split("\n"));
    const boxOf = (id: string) =>
      graph.blocks.find((b) => b.id === id)?.box ?? graph.resources.find((r) => r.id === id)?.box ?? null;
    for (const e of graph.edges) {
      const box = boxOf(e.source);
      if (box === null || box !== boxOf(e.target) || !auto[e.id] || dragged.has(e.source) || dragged.has(e.target))
        continue;
      out.set(box, [...(out.get(box) ?? []), auto[e.id]]);
    }
    return out;
  }, [graph, auto, draggedKey]);
  const frames = useMemo(
    () =>
      toFrames(
        graph,
        nodes,
        budget,
        dropBox,
        selectedBoxes,
        focus === null ? GROUP_MARGIN : PIN_ROOM,
        pinHeight,
        boxLines,
      ),
    [graph, nodes, budget, dropBox, selectedBoxes, focus, pinHeight, boxLines],
  );
  const groupFrames = useMemo(
    () => toGroupFrames(graph, nodes, dropGroup, selectedGroups, pins, pinHeight),
    [graph, nodes, dropGroup, selectedGroups, pins, pinHeight],
  );
  const shown = useMemo<ShownNode[]>(
    () => [
      ...frames,
      ...groupFrames,
      ...nodes.map((n) =>
        dropGroup !== null && n.id === LOOP_ID + dropGroup ? { ...n, className: "loop-target" } : n,
      ),
    ],
    [frames, groupFrames, nodes, dropGroup],
  );

  // The frames are worked out, not kept: what happens to one is what happens to the nodes in it
  const onShownChange = (changes: NodeChange<ShownNode>[]) => {
    for (const c of changes) {
      // a group's outline, dragged by its title, moves its blocks
      if (c.type === "position" && c.position && isGroupId(c.id)) {
        const frame = groupFrames.find((f) => f.id === c.id);
        const dx = frame ? c.position.x - frame.position.x : 0;
        const dy = frame ? c.position.y - frame.position.y : 0;
        if (!frame || (dx === 0 && dy === 0)) continue;
        const moving = new Set(changes.flatMap((x) => (x.type === "position" && !isFrameId(x.id) ? [x.id] : [])));
        const members = new Set(frame.data.group.blocks);
        setNodes((old) =>
          old.map((n) =>
            members.has(n.id) && !moving.has(n.id)
              ? { ...n, position: { x: n.position.x + dx, y: n.position.y + dy } }
              : n,
          ),
        );
      }
      if (c.type === "select" && isGroupId(c.id))
        setSelectedGroups((old) => {
          if (old.has(c.id) === c.selected) return old;
          const next = new Set(old);
          if (c.selected) next.add(c.id);
          else next.delete(c.id);
          return next;
        });
    }
    const forFrames = changes.filter((c) => "id" in c && isBoxId(c.id));
    const rest = changes.filter((c) => !("id" in c && isFrameId(c.id))) as NodeChange<AnyNode>[];
    if (rest.length > 0) onNodesChange(rest);
    const moving = new Set(rest.flatMap((c) => (c.type === "position" ? [c.id] : [])));
    for (const c of forFrames) {
      if (c.type === "select") {
        setSelectedBoxes((old) => {
          if (old.has(c.id) === c.selected) return old;
          const next = new Set(old);
          if (c.selected) next.add(c.id);
          else next.delete(c.id);
          return next;
        });
      } else if (c.type === "position" && c.position) {
        const frame = frames.find((f) => f.id === c.id);
        if (!frame) continue;
        const dx = c.position.x - frame.position.x;
        const dy = c.position.y - frame.position.y;
        if (dx === 0 && dy === 0) continue;
        const box = frame.data.box;
        setNodes((old) =>
          old.map((n) =>
            n.type !== "uri" && !moving.has(n.id) && boxOfNode(graph, n.id) === box
              ? { ...n, position: { x: n.position.x + dx, y: n.position.y + dy } }
              : n,
          ),
        );
      }
    }
  };

  // Where the mouse is decides; a frame being dragged moves what is in it and nothing changes box
  const dropTarget = (event: MouseEvent | TouchEvent, dragged: ShownNode[]): { box: string | null; ids: string[] } => {
    const ids = dragged.map((n) => n.id);
    if (ids.some(isFrameId) || !("clientX" in event)) return { box: null, ids };
    const at = flow.screenToFlowPosition({ x: event.clientX, y: event.clientY });
    const box = boxAt(graph, nodesRef.current, at, new Set(ids));
    // A group's node carries its blocks
    return {
      box,
      ids: unfoldIds(full, ids).filter(
        (id) => full.blocks.some((b) => b.id === id) || full.resources.some((r) => r.id === id),
      ),
    };
  };

  // A problem's place: what it names, selected and in view
  // A problem one click fixes: a FW_HARDWARE field to the robot's entry near its name
  const fix = (p: Problem): ProblemFix | null => {
    const h = hardwareFix(full, p);
    return (
      h && {
        id: `${h.node}.${h.field}`,
        label: `Map ${h.field} to ${h.entry}`,
        title: `${h.node}: { hardware: { ${h.field}: ${h.entry} } }`,
        run: () => host.postMessage({ type: "mapHardware", node: h.node, field: h.field, entry: h.entry }),
      }
    );
  };
  const go = (p: Problem) => {
    const items = problemItems(p);
    const owner = focus === null ? foldedInto(full) : new Map<string, string>();
    const nodeSet = new Set(items.nodes.map((id) => owner.get(id) ?? id));
    const edgeSet = new Set(items.edges);
    const ends = graph.edges.filter((e) => edgeSet.has(e.id)).flatMap((e) => [e.source, e.target]);
    setNodes((old) => old.map((n) => ({ ...n, selected: nodeSet.has(n.id) })));
    setEdges((old) => old.map((e) => ({ ...e, selected: edgeSet.has(e.id) })));
    setSelectedBoxes(new Set([...nodeSet].filter(isBoxId)));
    const look = [...nodeSet, ...ends].map((id) => ({ id }));
    if (look.length > 0) requestAnimationFrame(() => void flow.fitView({ ...FIT, nodes: look, duration: 200 }));
  };

  // A box or group renamed or taken away while selected gets no deselect, as its frame is gone: it would keep the
  // details closed for good (one thing selected and no frame). What is selected is what is still there.
  useEffect(() => {
    const boxes = new Set(graph.boxes.map((b) => BOX_ID + b));
    const groups = new Set(graph.groups.map((g) => GROUP_ID + g.id));
    const prune = (keep: Set<string>) => (old: Set<string>) =>
      [...old].every((id) => keep.has(id)) ? old : new Set([...old].filter((id) => keep.has(id)));
    setSelectedBoxes(prune(boxes));
    setSelectedGroups(prune(groups));
  }, [graph]);

  const only = useMemo(() => {
    const on = nodes.filter((n) => n.selected);
    return on.length === 1 && selectedBoxes.size === 0 && selectedGroups.size === 0 ? on[0] : null;
  }, [nodes, selectedBoxes, selectedGroups]);
  const onlyGroup =
    selectedGroups.size === 1 && selectedBoxes.size === 0 && !nodes.some((n) => n.selected)
      ? (graph.groups.find((g) => GROUP_ID + g.id === [...selectedGroups][0]) ?? null)
      : null;
  const selectedBlocks = useMemo(() => nodes.filter((n) => n.selected && n.type === "block").map((n) => n.id), [nodes]);
  // The details wait out a double-click: the first click of one selects, and opening a file is not asking for details.
  // A block opens its tree or its source on one; a resource opens nothing, and waits for nothing.
  const detailsFor = useClickWait(only?.id ?? null, (id) => {
    const b = graph.blocks.find((x) => x.id === id);
    return b !== undefined && (b.kind === "tree" || b.kind === "loop" || !!b.source);
  });
  const onlyBlock =
    only !== null && only.id === detailsFor && only.type === "block" ? (only as BlockNode).data.block : null;
  const onlyResource =
    only !== null && only.id === detailsFor && only.type === "resource" ? (only as ResourceNode).data.resource : null;
  const onlyLoop =
    only !== null && only.id === detailsFor && only.type === "loop"
      ? (graph.groups.find((g) => g.id === loopGroup(only.id)) ?? null)
      : null;
  // A sub-graph's probes show when nothing is selected
  const probesShown =
    Boolean(graph.subgraph) &&
    Object.keys(graph.probes ?? {}).length > 0 &&
    !nodes.some((n) => n.selected) &&
    selectedBoxes.size === 0 &&
    selectedGroups.size === 0;

  // A clicked line, and what the mouse is on or else what is selected; see focusOf. A node with no edges brings
  // nothing forward and dims nothing.
  const lit = useMemo(() => {
    if (connecting) return new Set<string>();
    const over: EdgeFocus | null =
      overPort ?? (overEdge ? { kind: "edge", id: overEdge } : overNode ? { kind: "node", id: overNode } : null);
    const focus = focusOf(
      over,
      nodes.filter((n) => n.selected).map((n) => n.id),
      edges.filter((e) => e.selected).map((e) => e.id),
    );
    return edgesInFocus(graph.edges, focus);
  }, [graph, nodes, edges, overPort, overEdge, overNode, connecting]);
  const shownEdges = useMemo(() => withFocus(edges, lit), [edges, lit]);

  const edgeText = (() => {
    if (!overEdge) return null;
    const e = graph.edges.find((x) => x.id === overEdge);
    if (e) {
      const orig = full.edges.find((x) => x.id === e.id) ?? e;
      const numbers = edgeLive(full, orig, live);
      const note = numbers ? null : edgeNote(full, orig, target);
      const lines = [
        ...(numbers ? [liveEdgeText(numbers)] : note ? [note] : []),
        ...(e.crossesBoxes ? ["Crosses boxes: serialized"] : []),
        ...(index.edges.get(edgeKey(e.from, e.to))?.messages ?? []),
      ];
      return lines.length > 0 ? lines : null;
    }
    if (isPinEdge(overEdge)) {
      const pe = pinEdges.find((x) => x.id === overEdge);
      const ref = (pe?.data as { port?: string } | undefined)?.port;
      const dot = ref?.indexOf(".") ?? -1;
      if (pe && ref && dot > 0) {
        const block = ref.slice(0, dot),
          port = ref.slice(dot + 1);
        const side = isGroupId(pe.source) ? "in" : "out";
        const numbers = pinEdgeLive(full, block, port, side, live);
        if (numbers) return [liveEdgeText(numbers)];
        const note = pinEdgeNote(full, block, port, side, target);
        if (note) return [note];
      }
    }
    if (overEdge.startsWith(SIM_EDGE)) {
      const be = bindEdges.find((x) => x.id === overEdge);
      const bind = (be?.data as { bind?: { node: string; port: string } } | undefined)?.bind;
      if (be && bind) {
        const side = be.source === WORLD_ID ? "in" : "out";
        const numbers = simEdgeLive(full, bind.node, bind.port, side, live);
        if (numbers) return [liveEdgeText(numbers)];
      }
    }
    return null;
  })();

  return (
    <GraphContext.Provider value={graph}>
      <TargetContext.Provider value={target}>
        <SelectionContext.Provider value={selectedBlocks}>
          <ProblemContext.Provider value={index}>
            <OverPortContext.Provider value={setOverPort}>
              <LiveContext.Provider value={live}>
                <ReactFlow<ShownNode, Edge>
                  nodes={shown}
                  edges={shownEdges}
                  nodeTypes={nodeTypes}
                  edgeTypes={edgeTypes}
                  onNodesChange={onShownChange}
                  onNodeMouseEnter={(_, n) => setOverNode(isFrameId(n.id) ? null : n.id)}
                  onNodeMouseLeave={() => setOverNode(null)}
                  onEdgeMouseEnter={(event, e) => {
                    setHintAt({ x: event.clientX, y: event.clientY });
                    setOverEdge(e.id);
                  }}
                  onEdgeMouseMove={(event) => setHintAt({ x: event.clientX, y: event.clientY })}
                  onEdgeMouseLeave={() => setOverEdge(null)}
                  onEdgesChange={(changes) => onEdgesChange(keepLinesOnPress(changes, nodePress.current))}
                  onBeforeDelete={onBeforeDelete}
                  deleteKeyCode={["Backspace", "Delete"]}
                  isValidConnection={isValidConnection}
                  onConnect={(c) => {
                    // To the outline's side: the port is shown on the group's node
                    if (focus !== null && (isGroupId(c.source) || isGroupId(c.target))) {
                      const port = isGroupId(c.source)
                        ? `${c.target}.${c.targetHandle}`
                        : `${c.source}.${c.sourceHandle}`;
                      return host.postMessage({ type: "expose", group: focus, port, on: true });
                    }
                    // From the robot's hardware: robot://<robot>/hardware -> block.port
                    if (c.source === WORLD_ID && c.sourceHandle === HARDWARE_HANDLE) {
                      const name = graphRef.current.world?.robotName;
                      if (!name || !c.target || !c.targetHandle) return;
                      return host.postMessage({
                        type: "connect",
                        from: `robot://${name}/hardware`,
                        to: endpointText(c.target, c.targetHandle),
                      });
                    }
                    // To or from the world: the port is bound to the resource (its sim:)
                    if (c.source === WORLD_ID || c.target === WORLD_ID) {
                      const [node, handle, resource] =
                        c.source === WORLD_ID
                          ? [c.target, c.targetHandle, c.sourceHandle]
                          : [c.source, c.sourceHandle, c.targetHandle];
                      if (!handle || !resource) return;
                      const [block, port] = isLoopId(node)
                        ? [handle.slice(0, handle.indexOf(".")), handle.slice(handle.indexOf(".") + 1)]
                        : [node, handle];
                      return host.postMessage({ type: "bind", node: block, port, resource });
                    }
                    host.postMessage({
                      type: "connect",
                      from: endpointText(c.source, c.sourceHandle),
                      to: endpointText(c.target, c.targetHandle),
                    });
                  }}
                  onConnectStart={() => {
                    setHeld(null);
                    setConnecting(true);
                  }}
                  onConnectEnd={(event, state) => {
                    setConnecting(false);
                    // A sensor of the world dropped where there is nothing: a block only in the world, bound to it
                    if (
                      !state.toNode &&
                      state.fromNode?.id === WORLD_ID &&
                      state.fromHandle?.type === "target" &&
                      state.fromHandle.id &&
                      "clientX" in event
                    ) {
                      const at = flow.screenToFlowPosition({ x: event.clientX, y: event.clientY });
                      return host.postMessage({
                        type: "newSimBlock",
                        resource: state.fromHandle.id,
                        at: { ...at, box: boxAt(graphRef.current, nodesRef.current, at) },
                      });
                    }
                    if (state.isValid !== false || !state.toHandle || !state.fromHandle) return;
                    const [src, dst] =
                      state.fromHandle.type === "source"
                        ? [state.fromHandle, state.toHandle]
                        : [state.toHandle, state.fromHandle];
                    setHeld(
                      heldOf(fullRef.current, graphRef.current, {
                        source: src.nodeId,
                        sourceHandle: src.id ?? null,
                        target: dst.nodeId,
                        targetHandle: dst.id ?? null,
                      }),
                    );
                  }}
                  onNodeDrag={(event, _, dragged) => {
                    const t = dropTarget(event as unknown as MouseEvent, dragged);
                    const elsewhere = t.box !== null && t.ids.some((id) => boxOfNode(full, id) !== t.box);
                    setDropBox(elsewhere ? t.box : null);
                    const at =
                      "clientX" in event ? flow.screenToFlowPosition({ x: event.clientX, y: event.clientY }) : null;
                    const g =
                      at && !elsewhere && !t.ids.some(isFrameId)
                        ? groupMoves(
                            full,
                            nodesRef.current,
                            at,
                            dragged.map((n) => n.id),
                          )
                        : null;
                    setDropGroup(g?.group ?? null);
                  }}
                  onNodeDragStop={(event, _, dragged) => {
                    setDropBox(null);
                    const t = dropTarget(event as unknown as MouseEvent, dragged);
                    // A frame carries what is in it; what is dragged itself, and is not a frame, is where it says
                    const boxes = new Set(dragged.filter((n) => isBoxId(n.id)).map((n) => (n as BoxNode).data.box));
                    const grouped = new Set(
                      dragged.flatMap((n) => (isGroupId(n.id) ? (n as GroupNode).data.group.blocks : [])),
                    );
                    const positions = nodesRef.current.filter(
                      (n) =>
                        dragged.some((d) => d.id === n.id) ||
                        grouped.has(n.id) ||
                        (n.type !== "uri" && boxes.has(boxOfNode(graph, n.id) ?? "")),
                    );
                    host.postMessage({
                      type: "moved",
                      nodes: unfoldMoves(
                        full,
                        graph,
                        positions.map((n) => ({ id: n.id, x: n.position.x, y: n.position.y })),
                      ),
                    });
                    setDropGroup(null);
                    const going = t.box === null ? [] : t.ids.filter((id) => boxOfNode(full, id) !== t.box);
                    if (going.length > 0) return host.postMessage({ type: "moveToBox", nodes: going, box: t.box! });
                    // In its box: dropped in another group's outline it goes to it, elsewhere it only moves
                    if (boxes.size > 0 || grouped.size > 0 || !("clientX" in event)) return;
                    const e = event as unknown as MouseEvent;
                    const g = groupMoves(
                      full,
                      nodesRef.current,
                      flow.screenToFlowPosition({ x: e.clientX, y: e.clientY }),
                      dragged.map((n) => n.id),
                    );
                    if (g) host.postMessage({ type: "groupMembers", nodes: g.nodes, group: g.group });
                  }}
                  onDragOver={(e) => {
                    e.preventDefault();
                    e.dataTransfer.dropEffect = "copy";
                  }}
                  onDrop={onDrop}
                  // Only a click selects, and so opens the details. A hand moves a little during a click: within this it is still one.
                  selectNodesOnDrag={false}
                  nodeClickDistance={CLICK_SLOP}
                  nodeDragThreshold={CLICK_SLOP}
                  zoomOnDoubleClick={false}
                  fitView
                  fitViewOptions={focus === null ? FIT : FIT_GROUP}
                  minZoom={0.1}
                >
                  <Background />
                  <GlassControls fit={focus === null ? FIT : FIT_GROUP} />
                  <Panel position="top-right" className="side">
                    {/* Rows that do not wrap, each right-aligned, what changes width at the left end of its row. The buttons first:
              Run's row and the edit row. Under a line, the notices, which come and go, and the budget: so that a notice
              coming moves no button, and what tells is not read as what does. */}
                    <div className="toolbar">
                      {run && (
                        <div className="toolbar-row" id="toolbar-run">
                          <RunButtons run={run} />
                        </div>
                      )}
                      <div className="toolbar-row" id="toolbar-edit">
                        <button
                          id="build"
                          className="tool"
                          title="Build this project's package (colcon build): its output is in Output, fw build"
                          onClick={() => host.postMessage({ type: "build" })}
                        >
                          Build
                        </button>
                        {focus === null && (
                          <button id="new-box" className="tool" onClick={() => host.postMessage({ type: "newBox" })}>
                            New box
                          </button>
                        )}
                        {focus === null && (
                          <button
                            id="new-group"
                            className="tool"
                            disabled={selectedBlocks.length === 0}
                            title={
                              selectedBlocks.length === 0
                                ? "Select the devices and blocks of a control loop first"
                                : "A control-loop group of the selected blocks: one after the other, once per period, on its own thread"
                            }
                            onClick={() => host.postMessage({ type: "newGroup", nodes: selectedBlocks })}
                          >
                            New group
                          </button>
                        )}
                        <button
                          id="auto-layout"
                          className="tool"
                          title={
                            focus === null
                              ? "Place every node again, ignoring where it is now"
                              : "Place this group's blocks again; the group stays where it is in the graph"
                          }
                          onClick={() => {
                            setLayoutError(null);
                            // A group's tab lays its outline out with its pins as ports on its sides, so that the blocks go where their lines run
                            const laying =
                              focus === null || !pins
                                ? autoLayout(
                                    graphRef.current,
                                    (id) => flow.getInternalNode(id),
                                    { margin: MARGIN, title: TITLE },
                                    bindEdges.map((e) => ({
                                      id: e.id,
                                      source: e.source,
                                      sourceHandle: e.sourceHandle ?? null,
                                      target: e.target,
                                      targetHandle: e.targetHandle ?? null,
                                    })),
                                  )
                                : elkLayout(
                                    [
                                      {
                                        id: GROUP_ID + focus,
                                        members: graphRef.current.blocks.map((b) => b.id),
                                        padding: { top: GROUP_MARGIN + GROUP_TITLE + 12, side: PIN_ROOM + 12 },
                                        ports: [
                                          ...pins.inputs.map((p) => ({
                                            handle: `in:${p.port.name}`,
                                            type: "source" as const,
                                            side: "WEST" as const,
                                          })),
                                          ...pins.outputs.map((p) => ({
                                            handle: `out:${p.port.name}`,
                                            type: "target" as const,
                                            side: "EAST" as const,
                                          })),
                                        ],
                                      },
                                    ],
                                    [...graphRef.current.edges, ...pinEdges].map((e) => ({
                                      id: e.id,
                                      source: e.source,
                                      sourceHandle: "sourcePort" in e ? e.sourcePort : (e.sourceHandle ?? null),
                                      target: e.target,
                                      targetHandle: "targetPort" in e ? e.targetPort : (e.targetHandle ?? null),
                                    })),
                                    (id) => flow.getInternalNode(id),
                                  );
                            void laying.then(
                              (laid) => {
                                refit.current = true;
                                if (focus === null)
                                  return host.postMessage({
                                    type: "autoLayout",
                                    nodes: unfoldMoves(full, graphRef.current, laid.nodes),
                                    routes: laid.routes,
                                  });
                                // A group's tab places only its blocks, from the corner they had: its node in the graph does not move
                                const corner = (ps: { x: number; y: number }[]) => ({
                                  x: Math.min(...ps.map((p) => p.x)),
                                  y: Math.min(...ps.map((p) => p.y)),
                                });
                                const was = corner(graphRef.current.blocks),
                                  now = corner(laid.nodes);
                                const dx = was.x - now.x,
                                  dy = was.y - now.y;
                                const routes = Object.fromEntries(
                                  Object.entries(laid.routes)
                                    .filter(([id]) => !isPinEdge(id))
                                    .map(([id, line]) => [
                                      id,
                                      line.map(([x, y]) => [x + dx, y + dy] as [number, number]),
                                    ]),
                                );
                                host.postMessage({
                                  type: "autoLayout",
                                  nodes: laid.nodes.map((n) => ({ ...n, x: n.x + dx, y: n.y + dy })),
                                  routes,
                                  only: true,
                                });
                              },
                              (e: unknown) => setLayoutError(`Auto layout failed: ${String(e)}`),
                            );
                          }}
                        >
                          Auto layout
                        </button>
                      </div>
                      <div className="toolbar-row toolbar-notices" id="toolbar-status">
                        {run && (
                          <CrashList
                            crashes={run.crashes}
                            open={openList === "crashes"}
                            toggle={() => setOpenList(openList === "crashes" ? null : "crashes")}
                          />
                        )}
                        <ParamsPanel
                          state={params}
                          open={openList === "params"}
                          toggle={() => {
                            forgetParamsResult(); // what the panel said about the last change ends with it
                            if (openList !== "params") host.postMessage({ type: "refreshParams" }); // a file can have changed unseen: a conflict
                            setOpenList(openList === "params" ? null : "params");
                          }}
                        />
                        <ProblemList
                          problems={problems}
                          go={go}
                          fix={fix}
                          open={openList === "problems"}
                          toggle={() => setOpenList(openList === "problems" ? null : "problems")}
                        />
                        <BudgetView budget={budget} />
                      </div>
                      <ParamsOutcome result={params.result} forget={forgetParamsResult} />
                      {layoutError && (
                        <div className="banner banner-error" id="layout-error">
                          {layoutError}
                        </div>
                      )}
                    </div>
                    {(onlyBlock || onlyResource || onlyGroup || onlyLoop || probesShown) && (
                      <div className={`details-stack${detailsFolded ? " details-folded" : ""}`}>
                        <button
                          id="details-toggle"
                          className="details-toggle"
                          aria-expanded={!detailsFolded}
                          title={
                            detailsFolded ? "Show the details" : "Hide the details: what is selected stays selected"
                          }
                          onClick={() => setDetailsFolded(!detailsFolded)}
                        >
                          <Icon
                            name={detailsFolded ? "chevronRight" : "chevronDown"}
                            size={14}
                            className="details-toggle-mark"
                          />
                          <span className="details-toggle-label">{detailsFolded ? "Details" : "Hide details"}</span>
                          {detailsFolded && (
                            <span className="details-toggle-name">
                              {onlyBlock?.label ?? onlyResource?.id ?? (onlyGroup ?? onlyLoop)?.id ?? "Probes"}
                            </span>
                          )}
                        </button>
                        {!detailsFolded && (
                          <>
                            {onlyBlock && <Details block={onlyBlock} />}
                            {onlyBlock && <HardwareMap block={onlyBlock} />}
                            {onlyBlock && target === "sim" && <SimBinding block={onlyBlock} />}
                            {onlyResource && <ResourceDetails resource={onlyResource} />}
                            {(onlyGroup ?? onlyLoop) && <GroupDetails group={(onlyGroup ?? onlyLoop)!} />}
                            {probesShown && <SubgraphProbes />}
                          </>
                        )}
                      </div>
                    )}
                  </Panel>
                  <WireHint full={full} held={held} done={() => setHeld(null)} />
                  {edgeText && <EdgeHint at={hintAt} lines={edgeText} />}
                </ReactFlow>
              </LiveContext.Provider>
            </OverPortContext.Provider>
          </ProblemContext.Provider>
        </SelectionContext.Provider>
      </TargetContext.Provider>
    </GraphContext.Provider>
  );
}
