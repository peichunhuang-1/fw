// The tree editor's page: a control view (the tree, top to bottom) and a data view in one tab, sharing the
// selection; the text document holds the undo history for both
import type { Connection, Edge, InternalNode, Node, NodeProps } from "@xyflow/react";
import {
  Background,
  Handle,
  Panel,
  Position,
  ReactFlow,
  ReactFlowProvider,
  useNodesState,
  useReactFlow,
  useUpdateNodeInternals,
} from "@xyflow/react";
import type { DragEvent } from "react";
import { createContext, useCallback, useContext, useEffect, useMemo, useRef, useState } from "react";
import { createRoot } from "react-dom/client";
import { Icon } from "../../shared/icons";
import { PageGuard, tellPageErrors } from "../../shared/page_guard";
import { literalValues } from "../shared/literal_values";
import type { TapState, TapSwitch } from "../shared/live_stats";
import { formatNs, formatRate } from "../shared/live_stats";
import type { Problem } from "../shared/protocol";
import { POLICIES } from "../shared/queues";
import {
  cardRows,
  connectProblem,
  inHandle,
  KEY_IN,
  KEY_OUT,
  outHandle,
  resHandle,
  RESOURCE_IN,
  ROLES,
  roleText,
} from "../shared/tree_data";
import { INPUT_MODES, queued } from "../shared/tree_inputs";
import type { KeyLive, NodeLive, TreeLive } from "../shared/tree_live";
import { stampText } from "../shared/tree_live";
import type {
  BindingOption,
  BindTarget,
  BuiltinView,
  DataCard,
  DataKey,
  DataPort,
  DataResource,
  DataView as DataModel,
  FromTreeWebview,
  KeyOrigin,
  PortField,
  ReplayBar,
  ReplayOp,
  ToTreeWebview,
  TreeNodeView,
  TreePaletteItem,
  TreeSettings,
  TreeView,
} from "../shared/tree_protocol";
import { CLICK_SLOP, useClickWait } from "./click_wait";
import { DetailsFold } from "./details_fold";
import { edgesInFocus, focusOf } from "./edge_focus";
import { keepLinesOnPress, useNodePress, withFocus } from "./edge_lift";
import { EdgeHint, lineHint, useEdgePick } from "./edge_pick";
import { elkLayout } from "./elk_layout";
import { GlassControls } from "./glass_lens";
import { OrthoEdgeView } from "./ortho_edge";
import { ProblemWhy } from "./problem_why";
import { answerProbe } from "./test_probe";
import type { Slot, TreeLayout } from "./tree_layout";
import { cardLines, layoutTree, nearestSlot } from "./tree_layout";
import "@xyflow/react/dist/style.css";
import "./style.css";
import "./tree.css";

type Routes = Record<string, [number, number][]>;
const dataEdgeTypes = { ortho: OrthoEdgeView };

declare function acquireVsCodeApi(): {
  postMessage(message: FromTreeWebview): void;
  getState(): unknown;
  setState(state: unknown): void;
};
const host = acquireVsCodeApi();

document.addEventListener("securitypolicyviolation", (e) =>
  host.postMessage({ type: "csp", directive: e.effectiveDirective, blocked: e.blockedURI }),
);

const PALETTE_DATA = "application/x-fw-tree-palette";

type CardNode = Node<{ node: TreeNodeView }, "card">;
type SlotNode = Node<{ slot: Slot; lit: boolean }, "slot">;
type AnyNode = CardNode | SlotNode;
const SLOT_ID = "slot:";

// Problems by card id. A problem names its nodes with the SubTree path before them (nav/approach/x); one from parsing
// names none, and goes to the node written last at or before its line.
const ProblemContext = createContext<Map<string, Problem[]>>(new Map());

function problemCards(p: Problem, tree: TreeView): string[] {
  const names = (p.nodes ?? []).map((n) => n.split("/").pop()!);
  const byName = tree.nodes.filter((n) => n.name !== null && names.includes(n.name));
  if (byName.length > 0) return byName.map((n) => n.id);
  if (names.length > 0 || p.line <= 0) return [];
  let at: TreeNodeView | undefined;
  for (const n of tree.nodes) if (n.line <= p.line && (!at || n.line >= at.line)) at = n;
  return at ? [at.id] : [];
}

function indexProblems(problems: Problem[], tree: TreeView): Map<string, Problem[]> {
  const out = new Map<string, Problem[]>();
  for (const p of problems) for (const id of problemCards(p, tree)) out.set(id, [...(out.get(id) ?? []), p]);
  return out;
}

// The key nodes of the data view a problem names
const problemKeys = (p: Problem) => (p.keys ?? []).map((k) => `key:${k.split("/").pop()}`);

// A row of the problem list was chosen: what it names is selected and brought into view. seq tells one choice from the
// next, so choosing the same row again looks again
type Focus = { ids: string[]; seq: number };

function useFocus<N extends Node>(focus: Focus | null, setNodes: (f: (old: N[]) => N[]) => void) {
  const flow = useReactFlow();
  const seen = useRef(focus?.seq); // a view opened after the choice does not look again
  useEffect(() => {
    if (!focus || focus.seq === seen.current) return;
    seen.current = focus.seq;
    const ids = new Set(focus.ids);
    setNodes((old) => old.map((n) => (n.selected === ids.has(n.id) ? n : { ...n, selected: ids.has(n.id) })));
    if (ids.size > 0)
      requestAnimationFrame(
        () => void flow.fitView({ nodes: [...ids].map((id) => ({ id })), maxZoom: 1, duration: 200 }),
      );
  }, [focus, setNodes, flow]);
}

function ProblemList({ problems, go }: { problems: Problem[]; go: (p: Problem) => void }) {
  const [open, setOpen] = useState(false);
  const shown = problems.filter((p) => p.severity !== "info");
  if (shown.length === 0) return null;
  const errors = shown.filter((p) => p.severity === "error").length;
  const warnings = shown.length - errors;
  const parts = [
    errors > 0 && `${errors} error${errors === 1 ? "" : "s"}`,
    warnings > 0 && `${warnings} warning${warnings === 1 ? "" : "s"}`,
  ].filter(Boolean);
  return (
    <span className="tree-problems">
      <button
        id="tree-problems"
        className={`notice ${errors > 0 ? "notice-error" : "notice-warning"}`}
        onClick={() => setOpen(!open)}
      >
        <Icon name={errors > 0 ? "alertCircle" : "alertTriangle"} size={13} />
        <span>{parts.join(", ")}</span>
      </button>
      {open && (
        <div id="tree-problems-list" className="problem-list">
          {shown.map((p, i) => (
            <div key={i} className={`problem problem-${p.severity}`} onClick={() => go(p)}>
              {p.message}
              <ProblemWhy problem={p} />
            </div>
          ))}
        </div>
      )}
    </span>
  );
}

// ---- What runs ----

// The bound instance's numbers; null when nothing that runs is shown
const LiveContext = createContext<TreeLive | null>(null);
// A replay is shown: nothing is edited
const ReadOnlyContext = createContext(false);
const EnumsContext = createContext<Record<string, string[]>>({}); // each FW_ENUM type's names

function nodeLive(live: TreeLive | null, node: TreeNodeView | undefined): NodeLive | null {
  return live && node?.name ? (live.nodes[node.name] ?? null) : null;
}

// The card's colour by its status, faded when the snapshot's tick did not reach it
const liveClass = (n: NodeLive | null) => (n ? ` live live-${n.status}${n.current ? "" : " live-faded"}` : "");

function LiveDot({ n }: { n: NodeLive | null }) {
  if (!n?.last) return null;
  return (
    <span
      className={`live-dot live-dot-${n.last}`}
      data-last={n.last}
      title={`last returned ${n.last.toUpperCase()}`}
    />
  );
}

function Card({ data: { node } }: NodeProps<CardNode>) {
  const problems = useContext(ProblemContext).get(node.id) ?? [];
  const worst = problems.some((p) => p.severity === "error")
    ? "error"
    : problems.some((p) => p.severity === "warning")
      ? "warning"
      : null;
  const n = nodeLive(useContext(LiveContext), node);
  return (
    <div
      className={`tree-card tree-${node.cls}${worst ? ` mark-${worst} tree-marked` : ""}${liveClass(n)}`}
      data-node={node.id}
      data-status={n?.status}
      title={problems.map((p) => p.message).join("\n") || undefined}
    >
      <Handle type="target" position={Position.Top} isConnectable={false} />
      <LiveDot n={n} />
      <div className="tree-head">
        <span className="tree-kind">{node.kind}</span>
        <span className="tree-name">{node.name ?? "…"}</span>
        {worst && <span className="badge">{problems.length}</span>}
      </div>
      {cardLines(node).map((l, i) => (
        <div key={i} className="tree-line">
          {l}
        </div>
      ))}
      <Handle type="source" position={Position.Bottom} isConnectable={false} />
    </div>
  );
}

function SlotMark({ data: { lit } }: NodeProps<SlotNode>) {
  return <div className={`tree-slot${lit ? " tree-slot-lit" : ""}`} />;
}

const nodeTypes = { card: Card, slot: SlotMark };

function toNodes(
  tree: TreeView,
  layout: TreeLayout,
  selected: ReadonlySet<string>,
  slotsOn: boolean,
  lit: Slot | null,
): AnyNode[] {
  const cards: AnyNode[] = tree.nodes.map((n) => {
    const b = layout.boxes.get(n.id)!;
    return {
      id: n.id,
      type: "card",
      position: { x: b.x, y: b.y },
      data: { node: n },
      selected: selected.has(n.id),
      connectable: false,
    };
  });
  if (!slotsOn) return cards;
  return [
    ...cards,
    ...layout.slots.map((s, i) => ({
      id: `${SLOT_ID}${i}`,
      type: "slot" as const,
      position: { x: s.x - 4, y: s.y },
      data: { slot: s, lit: s === lit },
      draggable: false,
      selectable: false,
      connectable: false,
      style: { height: s.height },
    })),
  ];
}

function toEdges(tree: TreeView): Edge[] {
  return tree.nodes
    .filter((n) => n.parent !== null)
    .map((n) => ({
      id: `${n.parent}->${n.id}`,
      source: n.parent!,
      target: n.id,
      type: "smoothstep",
      selectable: false,
      focusable: false,
    }));
}

// The cards from the layout, keeping what React Flow holds: the selection, the size it measured, and where a card
// being dragged is. Without its size a node is hidden until it is measured again, and a node whose element did not
// change size may never be: a palette drag that moves the drop mark would leave only the marks showing.
function merge(previous: AnyNode[], next: AnyNode[]): AnyNode[] {
  const old = new Map(previous.map((n) => [n.id, n]));
  return next.map((n) => {
    const o = old.get(n.id);
    if (!o) return n;
    return {
      ...n,
      selected: o.selected,
      measured: o.measured,
      ...(o.dragging ? { position: o.position, dragging: true } : {}),
    } as AnyNode;
  });
}

const pathOf = (id: string) => (id === "" ? [] : id.split(".").map(Number));

function ControlView({
  tree,
  problems,
  selected,
  setSelected,
  focus,
}: {
  tree: TreeView;
  problems: Problem[];
  selected: ReadonlySet<string>;
  setSelected: (s: Set<string>) => void;
  focus: Focus | null;
}) {
  const flow = useReactFlow();
  const readOnly = useContext(ReadOnlyContext);
  const layout = useMemo(() => layoutTree(tree), [tree]);
  const [dragging, setDragging] = useState<string | null>(null); // a node's id, or "palette"
  const [lit, setLit] = useState<Slot | null>(null);
  // The selection starts from the page's (shared with the data view) and is React Flow's from then on
  const initial = useRef(selected);
  const [nodes, setNodes, onNodesChange] = useNodesState<AnyNode>([]);
  useEffect(
    () =>
      setNodes((previous) =>
        previous.length === 0
          ? toNodes(tree, layout, initial.current, dragging !== null, lit)
          : merge(previous, toNodes(tree, layout, new Set(), dragging !== null, lit)),
      ),
    [tree, layout, dragging, lit, setNodes],
  );
  useFocus(focus, setNodes);
  const edges = useMemo(() => toEdges(tree), [tree]);
  const index = useMemo(() => indexProblems(problems, tree), [problems, tree]);
  const fitted = useRef(false);
  useEffect(() => {
    if (fitted.current || tree.nodes.length === 0) return;
    fitted.current = true;
    requestAnimationFrame(() => void flow.fitView({ maxZoom: 1 }));
  }, [tree, flow]);
  // Bound to something that runs, the key table and the numbers take room from the canvas: the tree is fitted to what is left
  const bound = useContext(LiveContext) !== null;
  useEffect(() => {
    if (fitted.current) requestAnimationFrame(() => void flow.fitView({ maxZoom: 1 }));
  }, [bound, flow]);
  const at = (e: { clientX: number; clientY: number }) => flow.screenToFlowPosition({ x: e.clientX, y: e.clientY });
  const onDragOver = (e: DragEvent) => {
    if (readOnly || !e.dataTransfer.types.includes(PALETTE_DATA)) return;
    e.preventDefault();
    e.dataTransfer.dropEffect = "copy";
    setDragging("palette");
    setLit(nearestSlot(layout, at(e), null));
  };
  const onDrop = (e: DragEvent) => {
    const raw = e.dataTransfer.getData(PALETTE_DATA);
    setDragging(null);
    setLit(null);
    if (!raw) return;
    e.preventDefault();
    const item = JSON.parse(raw) as TreePaletteItem;
    const slot = nearestSlot(layout, at(e), null);
    if (!slot) return;
    host.postMessage({ type: "add", kind: item.kind, parent: slot.parent, index: slot.index });
  };
  // Delete removes the selected nodes with their children
  useEffect(() => {
    const onKey = (e: KeyboardEvent) => {
      if (readOnly || (e.key !== "Delete" && e.key !== "Backspace")) return;
      const t = e.target as HTMLElement | null;
      if (t && (t.tagName === "INPUT" || t.tagName === "TEXTAREA")) return;
      if (selected.size === 0) return;
      host.postMessage({ type: "remove", paths: [...selected].map(pathOf) });
    };
    document.addEventListener("keydown", onKey);
    return () => document.removeEventListener("keydown", onKey);
  }, [selected, readOnly]);
  return (
    <ProblemContext.Provider value={index}>
      <ReactFlow<AnyNode, Edge>
        nodes={nodes}
        edges={edges}
        nodeTypes={nodeTypes}
        onNodesChange={onNodesChange}
        nodesConnectable={false}
        deleteKeyCode={null}
        onSelectionChange={({ nodes: chosen }) => {
          const ids = new Set(chosen.filter((n) => n.type === "card").map((n) => n.id));
          if (ids.size !== selected.size || [...ids].some((id) => !selected.has(id))) setSelected(ids);
        }}
        onNodeDoubleClick={(_, n) => n.type === "card" && host.postMessage({ type: "open", path: pathOf(n.id) })}
        onNodeDragStart={(_, n) => n.type === "card" && setDragging(n.id)}
        onNodeDrag={(e, n) => {
          if (n?.type !== "card") return;
          setLit(nearestSlot(layout, at(e as unknown as MouseEvent), pathOf(n.id)));
        }}
        onNodeDragStop={(e, n) => {
          setDragging(null);
          setLit(null);
          if (!n) return; // the text changed meanwhile, and the node is gone
          const slot = n.type === "card" ? nearestSlot(layout, at(e as unknown as MouseEvent), pathOf(n.id)) : null;
          // Back to its place until the text says otherwise
          setNodes((previous) =>
            merge(
              previous.map((p) => ({ ...p, dragging: false })) as AnyNode[],
              toNodes(tree, layout, new Set(), false, null),
            ),
          );
          if (slot && slot.parent)
            host.postMessage({ type: "move", from: pathOf(n.id), parent: slot.parent, index: slot.index });
        }}
        onDragOver={onDragOver}
        onDragLeave={() => {
          if (dragging === "palette") {
            setDragging(null);
            setLit(null);
          }
        }}
        onDrop={onDrop}
        minZoom={0.2}
        // Only a click selects; a hand moves a little during one, and within this it is no drag
        selectNodesOnDrag={false}
        nodeClickDistance={CLICK_SLOP}
        // Read-only: no drag ever starts. Not nodesDraggable={false}, which loses the double-click that opens a SubTree
        nodeDragThreshold={readOnly ? Number.MAX_SAFE_INTEGER : CLICK_SLOP}
        proOptions={{ hideAttribution: true }}
      >
        <Background />
        <GlassControls />
        {!tree.hasRoot && (
          <Panel position="top-center">
            <div className="tree-empty" id="tree-empty">
              Drag a node from the palette to create the root
            </div>
          </Panel>
        )}
      </ReactFlow>
    </ProblemContext.Provider>
  );
}

// ---- The data view ----

type DCardNode = Node<{ card: DataCard; node: TreeNodeView | undefined }, "dcard">;
type DKeyNode = Node<{ key: DataKey }, "dkey">;
type DResourceNode = Node<{ resource: DataResource }, "dresource">;
type DataNode = DCardNode | DKeyNode | DResourceNode;

// Problems naming keys, by the key's node id
const KeyProblemContext = createContext<Map<string, Problem[]>>(new Map());

function marksOf(problems: Problem[]) {
  return problems.some((p) => p.severity === "error")
    ? "error"
    : problems.some((p) => p.severity === "warning")
      ? "warning"
      : null;
}

function portLabel(p: DataPort): string {
  if (p.key !== null || p.dir !== "in") return p.name;
  return p.literal !== null ? `${p.name} = ${p.literal}` : p.name;
}

function DCard({ id, data: { card, node } }: NodeProps<DCardNode>) {
  // Handles are only found by measuring; ports can change with the card's size staying the same
  const update = useUpdateNodeInternals();
  const ports = card.ports.map((p) => `${p.dir}:${p.name}`).join();
  useEffect(() => update(id), [ports, id, update]);
  const problems = useContext(ProblemContext).get(card.id) ?? [];
  const worst = marksOf(problems);
  const { left, right, bottom } = cardRows(card);
  const rows = Math.max(left.length, right.length);
  const n = nodeLive(useContext(LiveContext), node);
  return (
    <div
      className={`tree-card data-card tree-${node?.cls ?? "leaf"}${worst ? ` mark-${worst} tree-marked` : ""}${liveClass(n)}`}
      data-node={card.id}
      data-status={n?.status}
      title={problems.map((p) => p.message).join("\n") || undefined}
    >
      <LiveDot n={n} />
      <div className="tree-head">
        <span className="tree-kind">{card.kind}</span>
        <span className="tree-name">{node?.name ?? "…"}</span>
        {worst && <span className="badge">{problems.length}</span>}
      </div>
      {Array.from({ length: rows }, (_, i) => (
        <div key={i} className="data-row">
          <span className="data-port data-port-in" data-port={left[i]?.name}>
            {left[i] && (
              <Handle type="target" position={Position.Left} id={inHandle(left[i].name)} className="data-handle" />
            )}
            {left[i] && <span title={left[i].type ?? undefined}>{portLabel(left[i])}</span>}
          </span>
          <span className="data-port data-port-out" data-port={right[i]?.name}>
            {right[i] && <span title={right[i].type ?? undefined}>{right[i].name}</span>}
            {right[i] && (
              <Handle type="source" position={Position.Right} id={outHandle(right[i].name)} className="data-handle" />
            )}
          </span>
        </div>
      ))}
      {bottom.map((p) => (
        <div key={p.name} className="data-row data-row-resource">
          <span className="data-port data-port-out" data-port={p.name} title={p.type ?? undefined}>
            ◇ {p.name}
          </span>
          <Handle
            type="source"
            position={Position.Right}
            id={resHandle(p.name)}
            className="data-handle data-handle-resource"
          />
        </div>
      ))}
    </div>
  );
}

// A key's value as a line: cut short, all of it on hover
function valueText(k: KeyLive): string {
  if (k.recorded === false) return "(not recorded)";
  if (!k.hasValue) return "(no value)";
  return k.value === "" ? "(in-process type)" : k.value;
}

function DKey({ id, data: { key } }: NodeProps<DKeyNode>) {
  const problems = useContext(KeyProblemContext).get(id) ?? [];
  const worst = marksOf(problems);
  const k = useContext(LiveContext)?.keys[key.name];
  return (
    <div
      className={`data-key data-key-${key.origin}${worst ? ` mark-${worst} tree-marked` : ""}`}
      data-key={key.name}
      title={problems.map((p) => p.message).join("\n") || undefined}
    >
      <Handle type="target" position={Position.Left} id={KEY_IN} className="data-handle" />
      <div className="data-key-name">
        {key.origin === "inputs" ? (
          <span className="data-key-dir">▶ </span>
        ) : key.origin === "outputs" ? (
          <span className="data-key-dir">◀ </span>
        ) : (
          ""
        )}
        {key.name}
      </div>
      <div className="data-key-type" title={key.type ?? undefined}>
        {key.type ?? "type not known"}
        {key.inferred ? " (inferred)" : ""}
      </div>
      {worst && <span className="badge">{problems.length}</span>}
      <Handle type="source" position={Position.Right} id={KEY_OUT} className="data-handle" />
      {k && (
        <div
          className="data-key-live"
          data-key-live={key.name}
          title={`${valueText(k)}\nwrites ${k.writes}, stamp ${stampText(k.stamp)}`}
        >
          {k.recorded === undefined
            ? `${valueText(k)} · ${k.writes}× · ${stampText(k.stamp)}`
            : k.hasValue
              ? `${valueText(k)} · ${stampText(k.stamp)}`
              : valueText(k)}
        </div>
      )}
    </div>
  );
}

function DResource({ data: { resource } }: NodeProps<DResourceNode>) {
  return (
    <div className="data-resource" data-resource={resource.name}>
      <Handle type="target" position={Position.Left} id={RESOURCE_IN} className="data-handle" />
      <div className="data-key-name">◇ {resource.name}</div>
      <div className="data-key-type">{resource.type}</div>
    </div>
  );
}

const dataNodeTypes = { dcard: DCard, dkey: DKey, dresource: DResource };

function toDataNodes(tree: TreeView, selected: ReadonlySet<string>): DataNode[] {
  const d = tree.data;
  const byId = new Map(tree.nodes.map((n) => [n.id, n]));
  return [
    ...d.cards.map((c): DCardNode => ({
      id: c.id,
      type: "dcard",
      position: { x: c.x, y: c.y },
      data: { card: c, node: byId.get(c.id) },
      selected: selected.has(c.id),
    })),
    ...d.keys.map((k): DKeyNode => ({
      id: k.id,
      type: "dkey",
      position: { x: k.x, y: k.y },
      data: { key: k },
      selected: selected.has(k.id),
    })),
    ...d.resources.map((r): DResourceNode => ({
      id: r.id,
      type: "dresource",
      position: { x: r.x, y: r.y },
      data: { resource: r },
      selected: selected.has(r.id),
    })),
  ];
}

// In right angles, as on the graph (ortho_edge.tsx): the last automatic layout's line while its ends stand
function toDataEdges(d: DataModel, routes: Routes): Edge[] {
  const lanes = new Map<string, number>();
  return d.edges.map((e) => ({
    id: e.id,
    type: "ortho",
    source: e.source,
    sourceHandle: e.sourceHandle,
    target: e.target,
    targetHandle: e.targetHandle,
    className: e.implied ? "data-edge-implied" : undefined,
    data: {
      card: e.card,
      port: e.port,
      implied: e.implied,
      route: routes[e.id],
      lane: lanes.set(e.source, (lanes.get(e.source) ?? -1) + 1).get(e.source)!,
    },
  }));
}

// By the card's name, not its kind: several of a kind can read the same key
function portName(tree: TreeView, card: string, port: string): string {
  const node = tree.nodes.find((n) => n.id === card);
  return `${node?.name ?? node?.kind ?? card}.${port}`;
}

function lineName(tree: TreeView, id: string): string {
  const e = tree.data.edges.find((x) => x.id === id);
  if (!e) return id;
  const port = portName(tree, e.card, e.port);
  const other = (e.source === e.card ? e.target : e.source).replace(/^(key|resource):/, "");
  return e.source === e.card ? `${port} → ${other}` : `${other} → ${port}`;
}

// The data view placed again: cards, keys and resources in file order, unless another order crosses fewer lines
function layoutDataView(d: DataModel, internal: (id: string) => InternalNode | undefined) {
  const items = [...d.cards.map((c) => c.id), ...d.keys.map((k) => k.id), ...d.resources.map((r) => r.id)];
  return elkLayout(items, d.edges, internal);
}

function keepDataState(previous: DataNode[], next: DataNode[]): DataNode[] {
  const old = new Map(previous.map((n) => [n.id, n]));
  return next.map((n) => {
    const o = old.get(n.id);
    if (!o) return n;
    return {
      ...n,
      selected: o.selected,
      measured: o.measured,
      ...(o.dragging ? { position: o.position, dragging: true } : {}),
    } as DataNode;
  });
}

// A connection as the file writes it: which card's port, and the key or resource it names
type Wire = { card: string; port: string; name: string; resource: boolean };
function wireOf(c: {
  source: string | null;
  sourceHandle?: string | null;
  target: string | null;
  targetHandle?: string | null;
}): Wire | null {
  const { source, target, sourceHandle, targetHandle } = c;
  if (!source || !target) return null;
  if (target.startsWith("key:") && sourceHandle?.startsWith("out:") && !source.includes(":"))
    return { card: source, port: sourceHandle.slice(4), name: target.slice(4), resource: false };
  if (source.startsWith("key:") && targetHandle?.startsWith("in:") && !target.includes(":"))
    return { card: target, port: targetHandle.slice(3), name: source.slice(4), resource: false };
  if (target.startsWith("resource:") && sourceHandle?.startsWith("res:") && !source.includes(":"))
    return { card: source, port: sourceHandle.slice(4), name: target.slice(9), resource: true };
  return null;
}

// A card's output to another card's input: the two through a key, the one the output writes or a new one of its name
type Through = { from: { card: string; port: string }; to: { card: string; port: string } };
function throughOf(c: {
  source: string | null;
  sourceHandle?: string | null;
  target: string | null;
  targetHandle?: string | null;
}): Through | null {
  const { source, target, sourceHandle, targetHandle } = c;
  if (!source || !target || source === target || source.includes(":") || target.includes(":")) return null;
  if (!sourceHandle?.startsWith("out:") || !targetHandle?.startsWith("in:")) return null;
  return { from: { card: source, port: sourceHandle.slice(4) }, to: { card: target, port: targetHandle.slice(3) } };
}

function wireProblem(d: DataModel, c: Connection | Edge): string | null {
  const t = throughOf(c);
  if (t) {
    const out = d.cards.find((x) => x.id === t.from.card)?.ports.find((p) => p.name === t.from.port);
    const inp = d.cards.find((x) => x.id === t.to.card)?.ports.find((p) => p.name === t.to.port);
    if (out?.key) return connectProblem(d, t.to.card, t.to.port, out.key);
    return out?.type && inp?.type && out.type !== inp.type
      ? `${t.from.port} is ${out.type}, ${t.to.port} is ${inp.type}`
      : null;
  }
  const w = wireOf(c);
  if (!w) return "a port connects to a key (or a resource port to a resource), not to another port";
  return connectProblem(d, w.card, w.port, w.name);
}

// layoutNonce: the toolbar's Auto layout, pressed once more; failed: why it could not lay out
function DataView({
  tree,
  routes,
  layoutNonce,
  failed,
  problems,
  selected,
  setSelected,
  focus,
}: {
  tree: TreeView;
  routes: Routes;
  layoutNonce: number;
  failed: (why: string | null) => void;
  problems: Problem[];
  selected: ReadonlySet<string>;
  setSelected: (s: Set<string>) => void;
  focus: Focus | null;
}) {
  const flow = useReactFlow();
  const readOnly = useContext(ReadOnlyContext);
  const initial = useRef(selected);
  const [nodes, setNodes, onNodesChange] = useNodesState<DataNode>([]);
  const [edges, setEdges] = useState<Edge[]>([]);
  const [refused, setRefused] = useState<string | null>(null); // why the line just drawn is not one
  const dataRef = useRef(tree.data);
  dataRef.current = tree.data;
  useEffect(
    () =>
      setNodes((previous) =>
        previous.length === 0
          ? toDataNodes(tree, initial.current)
          : keepDataState(previous, toDataNodes(tree, new Set())),
      ),
    [tree, setNodes],
  );
  useFocus(focus, setNodes);
  useEffect(
    () =>
      setEdges((previous) => {
        const chosen = new Set(previous.filter((e) => e.selected).map((e) => e.id));
        return toDataEdges(tree.data, routes).map((e) => ({ ...e, selected: chosen.has(e.id) }));
      }),
    [tree, routes],
  );
  const lastLayout = useRef(layoutNonce);
  useEffect(() => {
    if (lastLayout.current === layoutNonce) return;
    lastLayout.current = layoutNonce;
    failed(null);
    void layoutDataView(dataRef.current, (id) => flow.getInternalNode(id)).then(
      (laid) => {
        host.postMessage({ type: "autoLayout", nodes: laid.nodes, routes: laid.routes });
        requestAnimationFrame(() => void flow.fitView({ maxZoom: 1, duration: 200 }));
      },
      (e: unknown) => failed(`Auto layout failed: ${String(e)}`),
    );
  }, [layoutNonce, flow, failed]);
  const cardIndex = useMemo(() => indexProblems(problems, tree), [problems, tree]);
  const keyIndex = useMemo(() => {
    const out = new Map<string, Problem[]>();
    for (const p of problems) for (const id of problemKeys(p)) out.set(id, [...(out.get(id) ?? []), p]);
    return out;
  }, [problems]);
  const fitted = useRef(false);
  useEffect(() => {
    if (fitted.current) return;
    fitted.current = true;
    requestAnimationFrame(() => void flow.fitView({ maxZoom: 1 }));
  }, [flow]);
  // A clicked line, and what the mouse is on or else what is selected (a box of them too), comes forward lit, as on the graph. A line
  // that runs back, to what is not to the right of where it starts (an inout's write, a key moved by hand), would go
  // under the cards it passes: it is drawn above them.
  const [overNode, setOverNode] = useState<string | null>(null);
  const { over: overLine, mouse, events: lineEvents } = useEdgePick(edges);
  const [connecting, setConnecting] = useState(false);
  const nodePress = useNodePress();
  const lit = useMemo(() => {
    if (connecting) return new Set<string>();
    const focus = focusOf(
      overLine ? { kind: "edge", id: overLine.id } : overNode ? { kind: "node", id: overNode } : null,
      nodes.filter((n) => n.selected).map((n) => n.id),
      edges.filter((e) => e.selected).map((e) => e.id),
    );
    return edgesInFocus(edges, focus);
  }, [nodes, edges, overLine, overNode, connecting]);
  const raised = useMemo(() => {
    const x = new Map(nodes.map((n) => [n.id, n.position.x]));
    return new Set(
      edges.filter((e) => (x.get(e.target) ?? Infinity) <= (x.get(e.source) ?? -Infinity)).map((e) => e.id),
    );
  }, [nodes, edges]);
  const shownEdges = useMemo(() => withFocus(edges, lit, raised), [edges, lit, raised]);
  const hint = overLine && !connecting ? lineHint(overLine, lineName(tree, overLine.id)) : [];
  const isValidConnection = useCallback((c: Connection | Edge) => wireProblem(dataRef.current, c) === null, []);
  // Delete: the selected wires come off their ports; keys, resources and cards go
  useEffect(() => {
    const onKey = (e: KeyboardEvent) => {
      if (readOnly || (e.key !== "Delete" && e.key !== "Backspace")) return;
      const t = e.target as HTMLElement | null;
      if (t && (t.tagName === "INPUT" || t.tagName === "TEXTAREA")) return;
      const pathOfCard = (id: string) => pathOf(id);
      for (const edge of edges.filter((x) => x.selected)) {
        const d = edge.data as { card: string; port: string; implied: boolean };
        if (!d.implied) host.postMessage({ type: "disconnect", path: pathOfCard(d.card), port: d.port });
      }
      const ids = [...selected];
      for (const id of ids.filter((x) => x.startsWith("key:")))
        host.postMessage({ type: "removeKey", name: id.slice(4) });
      for (const id of ids.filter((x) => x.startsWith("resource:")))
        host.postMessage({ type: "removeResource", name: id.slice(9) });
      const cards = ids.filter((x) => !x.includes(":"));
      if (cards.length > 0) host.postMessage({ type: "remove", paths: cards.map(pathOfCard) });
    };
    document.addEventListener("keydown", onKey);
    return () => document.removeEventListener("keydown", onKey);
  }, [selected, edges, readOnly]);
  return (
    <ProblemContext.Provider value={cardIndex}>
      <KeyProblemContext.Provider value={keyIndex}>
        <ReactFlow<DataNode, Edge>
          id="data-flow"
          nodes={nodes}
          edges={shownEdges}
          nodeTypes={dataNodeTypes}
          edgeTypes={dataEdgeTypes}
          onNodesChange={onNodesChange}
          onNodeMouseEnter={(_, n) => setOverNode(n.id)}
          onNodeMouseLeave={() => setOverNode(null)}
          {...lineEvents}
          onEdgesChange={(changes) =>
            setEdges((previous) =>
              previous.map((e) => {
                const c = keepLinesOnPress(changes, nodePress.current).find(
                  (x) => x.type === "select" && x.id === e.id,
                );
                return c && c.type === "select" ? { ...e, selected: c.selected } : e;
              }),
            )
          }
          deleteKeyCode={null}
          nodesConnectable={!readOnly}
          isValidConnection={isValidConnection}
          onConnectStart={() => {
            setRefused(null);
            setConnecting(true);
          }}
          onConnect={(c) => {
            const t = throughOf(c);
            if (t)
              return host.postMessage({
                type: "connectThrough",
                from: { path: pathOf(t.from.card), port: t.from.port },
                to: { path: pathOf(t.to.card), port: t.to.port },
              });
            const w = wireOf(c);
            if (w) host.postMessage({ type: "connect", path: pathOf(w.card), port: w.port, key: w.name });
          }}
          onConnectEnd={(event, state) => {
            setConnecting(false);
            if (state.isValid) return;
            const from = state.fromHandle;
            if (state.toHandle && from) {
              const [src, dst] = from.type === "source" ? [from, state.toHandle] : [state.toHandle, from];
              setRefused(
                wireProblem(dataRef.current, {
                  source: src.nodeId,
                  sourceHandle: src.id ?? null,
                  target: dst.nodeId,
                  targetHandle: dst.id ?? null,
                }),
              );
              return;
            }
            // Let go over empty space, from a card's port: a new key of its name
            if (state.toNode || !from || from.nodeId.includes(":") || !from.id) return;
            const port = from.id.slice(from.id.indexOf(":") + 1);
            const e = "changedTouches" in event ? event.changedTouches[0] : event;
            if (!e) return;
            const at = flow.screenToFlowPosition({ x: e.clientX, y: e.clientY });
            host.postMessage({ type: "newKey", path: pathOf(from.nodeId), port, at: { x: at.x, y: at.y } });
          }}
          onSelectionChange={({ nodes: chosen }) => {
            const ids = new Set(chosen.map((n) => n.id));
            if (ids.size !== selected.size || [...ids].some((id) => !selected.has(id))) setSelected(ids);
          }}
          onNodeDoubleClick={(_, n) => n.type === "dcard" && host.postMessage({ type: "open", path: pathOf(n.id) })}
          onNodeDragStop={(_, __, dragged) =>
            host.postMessage({
              type: "moved",
              nodes: dragged.map((n) => ({ id: n.id, x: n.position.x, y: n.position.y })),
            })
          }
          minZoom={0.2}
          selectNodesOnDrag={false}
          nodeClickDistance={CLICK_SLOP}
          // Read-only: no drag ever starts. Not nodesDraggable={false}, which loses the double-click that opens a SubTree
          nodeDragThreshold={readOnly ? Number.MAX_SAFE_INTEGER : CLICK_SLOP}
          proOptions={{ hideAttribution: true }}
        >
          <Background />
          <GlassControls />
          {refused && (
            <Panel position="bottom-center" className="hint-panel">
              <div className="wire-hint" id="wire-hint">
                {refused}
              </div>
            </Panel>
          )}
          {hint.length > 0 && <EdgeHint from={mouse.current} lines={hint} />}
        </ReactFlow>
      </KeyProblemContext.Provider>
    </ProblemContext.Provider>
  );
}

// Key taps asked for and not yet in the statistics (as on the graph): the switch shows what was asked meanwhile
const TapContext = createContext<{
  asked: ReadonlyMap<string, TapState>;
  press: (slot: string, which: TapSwitch, next: TapState) => void;
}>({ asked: new Map(), press: () => {} });
// The key taps written in the bound graph's taps: (every run has them); null: none can be written here
const FileKeyTapContext = createContext<{ slot: string; record: boolean; publish: boolean }[] | null>(null);

// A key's tap in the graph's taps: (- { key: <block>/<key> }), written in the graph bound, also when the tree is installed
function KeyFileTap({ slot }: { slot: string }) {
  const taps = useContext(FileKeyTapContext);
  if (taps === null) return null;
  const t = taps.find((x) => x.slot === slot);
  const one = (which: TapSwitch) => (
    <label className="tap-switch" title="Written in the graph's taps: every run has it">
      <input
        type="checkbox"
        data-file-tap={`${slot}/${which}`}
        checked={t?.[which] ?? false}
        onChange={(e) => host.postMessage({ type: "fileKeyTap", slot, which, on: e.target.checked })}
      />
      {which}
    </label>
  );
  return (
    <div className="stat-row" id="key-file-tap">
      <span className="details-key">in graph</span>{" "}
      <span className="tap-switches">
        {one("record")}
        {one("publish")}
      </span>
    </div>
  );
}

// A key's tap switches: only what runs changes; to keep it, it is written in the graph's taps:
function KeyTap({ k }: { k: KeyLive }) {
  const live = useContext(LiveContext)!;
  const { asked, press } = useContext(TapContext);
  const state = asked.get(k.slot) ?? k.tap;
  const why = (which: TapSwitch) => live.refused.find((r) => r.slot === k.slot && r.which === which)?.why;
  const one = (which: TapSwitch) => (
    <label className="tap-switch" title={why(which) ?? "Only while it runs: to keep it, turn it on in graph below"}>
      <input
        type="checkbox"
        data-tap={`${k.slot}/${which}`}
        checked={state[which]}
        disabled={why(which) !== undefined}
        onChange={(e) => press(k.slot, which, { ...state, [which]: e.target.checked })}
      />
      {which}
    </label>
  );
  const reasons = [...new Set([why("record"), why("publish")].filter((w): w is string => w !== undefined))];
  return (
    <div className="stat-row" id="key-tap">
      <span className="details-key">tap</span>{" "}
      <span className="tap-switches">
        {one("record")}
        {one("publish")}
      </span>
      {reasons.map((r) => (
        <div className="tap-refused" key={r}>
          {r}
        </div>
      ))}
    </div>
  );
}

function KeyNumbers({ name }: { name: string }) {
  const live = useContext(LiveContext);
  const k = live?.keys[name];
  if (!live || !k) return null;
  if (live.replay)
    return (
      <div className="details-live" id="key-live">
        <div className="tree-line key-value" id="key-value">
          {valueText(k)}
        </div>
        <div className="stat-note">
          {k.type}
          {k.hasValue ? ` · recorded at ${stampText(k.stamp)}` : ""} · tap {k.slot}
        </div>
      </div>
    );
  const tappable = live.state === "active" || live.state === "inactive";
  return (
    <div className="details-live" id="key-live">
      <div className="tree-line key-value" id="key-value">
        {valueText(k)}
      </div>
      <div className="stat-note">
        {k.type} · writes {k.writes} · stamp {stampText(k.stamp)}
        {k.slot !== name ? ` · runs as ${k.slot}` : ""}
      </div>
      {tappable && <KeyTap k={k} />}
      <KeyFileTap slot={k.slot} />
    </div>
  );
}

// A node's numbers, as the graph's details give a block's
function NodeNumbers({ node }: { node: TreeNodeView }) {
  const live = useContext(LiveContext);
  const n = nodeLive(live, node);
  if (!n) return null;
  if (live?.replay)
    return (
      <div className="details-live" id="node-live">
        <div className="stat-row">
          <span className="details-key">{n.status}</span> last {n.last ?? "—"} · last ticked{" "}
          {n.lastTick ? `tick ${n.lastTick}` : "—"}
        </div>
        <div className="stat-note">counts and times: — (not recorded)</div>
      </div>
    );
  const notes = (
    [
      ["missing input", n.missingInput],
      ["bad status", n.badStatus],
      ["exceptions", n.exceptions],
    ] as [string, number][]
  )
    .filter(([, v]) => v > 0)
    .map(([w, v]) => `${w} ${v}`)
    .join(", ");
  return (
    <div className="details-live" id="node-live">
      <div className="stat-row">
        <div className="stat-row-top">
          <span className="stat-row-label">
            <span className="details-key">{n.status}</span> ticks
          </span>
          <span className="stat">
            {formatRate(n.rate)} · {n.ticks}
          </span>
        </div>
      </div>
      <div className="stat-note">
        success {n.success}, failure {n.failure}, running {n.running}, skipped {n.skipped}
      </div>
      {notes && <div className="stat-note">{notes}</div>}
      {node.cls === "leaf" && n.ticks > 0 && (
        <div className="stat-note">
          mean {formatNs(n.meanNs)}, max {formatNs(n.maxNs)}
        </div>
      )}
    </div>
  );
}

// The tree's new input or output, by questions; on the toolbar and the key table
function AddPorts() {
  const readOnly = useContext(ReadOnlyContext);
  if (readOnly) return null;
  return (
    <span className="add-ports">
      <button
        className="tool add-input"
        title="A new input of this tree: its key, type and mode"
        onClick={() => host.postMessage({ type: "addPort", section: "inputs" })}
      >
        + input
      </button>
      <button
        className="tool add-output"
        title="A new output of this tree: its key and type"
        onClick={() => host.postMessage({ type: "addPort", section: "outputs" })}
      >
        + output
      </button>
      <button
        className="tool add-blackboard"
        title="A key of this tree's own (blackboard:): a variable kept between ticks, with its type and init"
        onClick={() => host.postMessage({ type: "addPort", section: "blackboard" })}
      >
        + blackboard
      </button>
    </span>
  );
}

// The control view's key table: this file's keys and what they hold now
function KeyTable({ keys }: { keys: DataKey[] }) {
  const live = useContext(LiveContext);
  const [open, setOpen] = useState(() => (host.getState() as { keyTable?: boolean } | null)?.keyTable ?? true);
  if (!live) return null;
  const toggle = () => {
    setOpen(!open);
    host.setState({ ...((host.getState() as object | null) ?? {}), keyTable: !open });
  };
  return (
    <div className="key-table" id="key-table">
      <div className="key-table-head">
        <button className="tool tool-sm" id="key-table-toggle" onClick={toggle}>
          <Icon name={open ? "chevronDown" : "chevronRight"} size={12} />
          <span>Keys</span>
        </button>
        {open && <AddPorts />}
      </div>
      {open && (
        <table>
          <thead>
            <tr>
              <th>Key</th>
              <th>Value</th>
              <th className="key-table-num">Writes</th>
            </tr>
          </thead>
          <tbody>
            {keys.map((key) => {
              const k = live.keys[key.name];
              return (
                <tr key={key.id} data-key-row={key.name}>
                  <td>{key.name}</td>
                  <td className="key-table-value" title={k ? valueText(k) : undefined}>
                    {k ? valueText(k) : "—"}
                  </td>
                  <td className="key-table-num">{live.replay ? "—" : (k?.writes ?? "—")}</td>
                </tr>
              );
            })}
          </tbody>
        </table>
      )}
    </div>
  );
}

// A declared key's type, chosen from fw's types; that of a key nothing declares is that of the ports on it
function KeyType({ dataKey: key }: { dataKey: DataKey }) {
  const readOnly = useContext(ReadOnlyContext);
  const implicit = key.origin === "implicit";
  return (
    <div className="tree-field">
      <span className="tree-field-label">type</span>
      <button
        id="field-key-type"
        type="button"
        className={`tree-field-input tree-field-pick${key.type === null && !implicit ? " tool-error" : ""}`}
        disabled={readOnly || implicit}
        onClick={() => host.postMessage({ type: "keyType", name: key.name })}
      >
        {key.type ?? (implicit ? "not known" : "not set")}
        {!implicit && <Icon name="chevronDown" size={12} />}
      </button>
      {implicit && (
        <span className="tree-field-label">that of the ports connected to it; declared, it has its own</span>
      )}
    </div>
  );
}

function KeyDetails({ dataKey: key, tree }: { dataKey: DataKey; tree: TreeView }) {
  const users = tree.data.edges.filter((e) => e.source === key.id || e.target === key.id);
  const setPort = (field: PortField) => (v: string | null) =>
    host.postMessage({ type: "setPort", name: key.name, field, value: v });
  const mode = key.mode ?? "latest";
  const hasInit = key.origin === "blackboard" || (key.origin === "inputs" && mode === "latest");
  return (
    <div className="details tree-details" id="key-details">
      <div className="tree-details-kind">
        key <span className="tree-details-class">{key.origin}</span>
      </div>
      <Field
        id="field-key-name"
        label="name"
        value={key.name}
        onSet={(v) => v && host.postMessage({ type: "renameKey", from: key.name, to: v.trim() })}
      />
      <Choose
        id="field-key-role"
        label="role"
        value={key.origin}
        options={ROLES}
        onSet={(v) => host.postMessage({ type: "changeRole", name: key.name, to: v as KeyOrigin })}
      />
      <KeyType dataKey={key} />
      {key.origin === "inputs" && (
        <>
          <Choose
            id="field-key-mode"
            label="mode"
            value={mode}
            options={INPUT_MODES.map((m) => [m.value, m.label])}
            note={INPUT_MODES.find((m) => m.value === mode)?.description}
            onSet={setPort("mode")}
          />
          {queued(mode) && (
            <>
              <Field
                id="field-key-depth"
                label="queue depth"
                value={key.queue?.depth ?? ""}
                placeholder="required"
                onSet={setPort("depth")}
              />
              <Choose
                id="field-key-policy"
                label="when the queue is full"
                value={key.queue?.policy ?? "drop_oldest"}
                options={POLICIES.map((p) => [p.value, p.label])}
                onSet={setPort("policy")}
              />
            </>
          )}
        </>
      )}
      {hasInit && (
        <Literal
          id="field-key-init"
          label="init"
          type={key.type}
          value={key.init ?? ""}
          placeholder="none"
          menu="none"
          onSet={(v) => host.postMessage({ type: "setInit", name: key.name, value: v })}
        />
      )}
      <KeyNumbers name={key.name} />
      <div className="tree-ports">
        <div className="palette-section">written by</div>
        {users
          .filter((e) => e.target === key.id)
          .map((e) => (
            <div key={e.id} className="tree-line">
              {portName(tree, e.card, e.port)}
            </div>
          ))}
        <div className="palette-section">read by</div>
        {users
          .filter((e) => e.source === key.id)
          .map((e) => (
            <div key={e.id} className="tree-line">
              {portName(tree, e.card, e.port)}
            </div>
          ))}
      </div>
    </div>
  );
}

// With nothing selected: the tree's own tick: and sync:, the latter while there are sync inputs or it is written
function TreeSettingsPanel({
  settings,
  keys,
  lit,
}: {
  settings: TreeSettings;
  keys: DataKey[];
  lit: { which: "tick" | "sync"; seq: number } | null;
}) {
  const readOnly = useContext(ReadOnlyContext);
  const syncInputs = keys.filter((k) => k.origin === "inputs" && k.mode === "sync").length;
  const set = (field: "tick" | "slop" | "exact") => (v: string | null) =>
    host.postMessage({ type: "setTree", field, value: v });
  const exact = settings.syncExact === "true";
  // Only as a problem is pressed: moving the focus after an edit would blur a field that still shows the text of before it
  useEffect(() => {
    if (!lit) return;
    const field = document.getElementById(
      lit.which === "tick" ? "field-tick-period" : exact ? "field-sync-exact" : "field-sync-slop",
    );
    field?.focus();
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [lit]);
  return (
    <div className="details tree-details" id="tree-settings">
      <div className="tree-details-kind">
        tree <span className="tree-details-class">tick and sync</span>
      </div>
      <div
        className={lit?.which === "tick" ? "tree-setting-lit" : undefined}
        data-lit={lit?.which === "tick" ? lit.seq : undefined}
      >
        <Field
          id="field-tick-period"
          label="tick period (optional)"
          value={settings.tickPeriod ?? ""}
          placeholder="none: ticks come from the inputs"
          onSet={set("tick")}
        />
      </div>
      {(syncInputs > 0 || settings.syncLine > 0) && (
        <div
          className={lit?.which === "sync" ? "tree-setting-lit" : undefined}
          data-lit={lit?.which === "sync" ? lit.seq : undefined}
        >
          <Field
            id="field-sync-slop"
            label="sync slop"
            value={settings.syncSlop ?? ""}
            placeholder={exact ? "exact stamps" : "required, e.g. 10ms"}
            onSet={set("slop")}
          />
          <label className="tree-field tree-field-check">
            <input
              type="checkbox"
              id="field-sync-exact"
              checked={exact}
              disabled={readOnly}
              onChange={(e) => set("exact")(e.target.checked ? "true" : null)}
            />
            <span className="tree-field-label">exact stamps only</span>
          </label>
          {syncInputs > 0 && settings.syncLine === 0 && (
            <div className="tree-line" id="sync-needed">
              the tree has sync inputs: it needs a slop or exact stamps
            </div>
          )}
          {syncInputs === 0 && <div className="tree-line">no input is sync: sync applies to none</div>}
        </div>
      )}
    </div>
  );
}

// What a problem of the tree's own settings is about: fw check names no node or key for those
function settingOf(p: Problem): "tick" | "sync" | null {
  if ((p.nodes ?? []).length > 0 || (p.keys ?? []).length > 0) return null;
  if (/the tree has sync inputs|sync: applies to|\bsync (needs|sets|slop|exact)\b/.test(p.message)) return "sync";
  if (/\btick (needs|period)\b/.test(p.message)) return "tick";
  return null;
}

function ResourceDetails({ resource }: { resource: DataResource }) {
  return (
    <div className="details tree-details" id="resource-details">
      <div className="tree-details-kind">
        resource <span className="tree-details-class">{resource.type}</span>
      </div>
      <div className="tree-line">{resource.name}</div>
    </div>
  );
}

function PaletteEntry({ item }: { item: TreePaletteItem }) {
  return (
    <div
      className="palette-item"
      draggable
      data-item={item.kind}
      title={`Drag into the tree: ${item.section} ${item.kind}`}
      onDragStart={(e) => {
        e.dataTransfer.setData(PALETTE_DATA, JSON.stringify(item));
        e.dataTransfer.effectAllowed = "copy";
      }}
    >
      {item.kind}
    </div>
  );
}

function Palette({ items }: { items: TreePaletteItem[] }) {
  const [query, setQuery] = useState("");
  const q = query.trim().toLowerCase();
  const groups = useMemo(() => {
    const out = new Map<string, Map<string, TreePaletteItem[]>>();
    for (const item of items) {
      if (
        q &&
        !item.kind.toLowerCase().includes(q) &&
        !item.section.toLowerCase().includes(q) &&
        !item.group.toLowerCase().includes(q)
      ) {
        continue;
      }
      const sections = out.get(item.group) ?? new Map<string, TreePaletteItem[]>();
      out.set(item.group, sections);
      sections.set(item.section, [...(sections.get(item.section) ?? []), item]);
    }
    return [...out];
  }, [items, q]);
  return (
    <div className="palette" id="palette">
      <button
        id="new-block"
        className="tool palette-new"
        title="Create a new BT algorithm source file"
        onClick={() => host.postMessage({ type: "newBlock" })}
      >
        <Icon name="plus" size={14} />
        <span>New block…</span>
      </button>
      <div className="palette-search-wrap">
        <Icon name="search" size={14} className="palette-search-icon" />
        <input
          type="text"
          className="palette-search"
          id="palette-search"
          aria-label="Search nodes"
          placeholder="Search"
          value={query}
          onChange={(e) => setQuery(e.target.value)}
          onKeyDown={(e) => {
            if (e.key === "Escape" && query) {
              setQuery("");
              e.stopPropagation();
            }
          }}
        />
        {query && (
          <button
            type="button"
            className="palette-search-clear"
            aria-label="Clear search"
            title="Clear search"
            onClick={() => setQuery("")}
          >
            <Icon name="x" size={12} />
          </button>
        )}
      </div>
      {groups.length === 0 && q ? (
        <div className="palette-empty">No matching nodes</div>
      ) : (
        groups.map(([group, sections]) => (
          <details key={group} open>
            <summary>{group}</summary>
            {[...sections].map(([section, list]) => (
              <div key={section}>
                <div className="palette-section">{section}</div>
                {list.map((item) => (
                  <PaletteEntry key={item.kind} item={item} />
                ))}
              </div>
            ))}
          </details>
        ))
      )}
    </div>
  );
}

// A setting typed in: sent when the field is left or Enter pressed, and only when it changed. Empty removes it.
function Field({
  id,
  label,
  value,
  placeholder,
  focus = false,
  onSet,
}: {
  id: string;
  label: string;
  value: string;
  placeholder?: string;
  focus?: boolean; // the focus goes to it as it appears
  onSet: (v: string | null) => void;
}) {
  const readOnly = useContext(ReadOnlyContext);
  const [text, setText] = useState(value);
  useEffect(() => setText(value), [value]);
  // What the field holds now (read from it: a value set from outside reaches no onChange)
  const send = (now: string) => {
    if (now.trim() === value.trim()) return;
    onSet(now.trim() === "" ? null : now);
  };
  return (
    <label className="tree-field">
      <span className="tree-field-label">{label}</span>
      <input
        className="tree-field-input"
        id={id}
        value={text}
        placeholder={placeholder}
        readOnly={readOnly}
        autoFocus={focus}
        onChange={(e) => setText(e.target.value)}
        onBlur={(e) => send(e.currentTarget.value)}
        onKeyDown={(e) => {
          if (e.key === "Enter") send(e.currentTarget.value);
          if (e.key === "Escape") setText(value);
        }}
      />
    </label>
  );
}

// A choice made in the panel: sent as it is made
function Choose({
  id,
  label,
  value,
  options,
  note,
  onSet,
}: {
  id: string;
  label: string;
  value: string;
  options: [string, string][];
  note?: string; // what the one chosen means: a line of its own, as the menu would cut it
  onSet: (v: string) => void;
}) {
  const readOnly = useContext(ReadOnlyContext);
  return (
    <label className="tree-field">
      <span className="tree-field-label">{label}</span>
      <select
        className="tree-field-input"
        id={id}
        value={value}
        disabled={readOnly}
        onChange={(e) => e.target.value !== value && onSet(e.target.value)}
      >
        {options.map(([v, text]) => (
          <option key={v} value={v}>
            {text}
          </option>
        ))}
      </select>
      {note && <span className="tree-field-label">{note}</span>}
    </label>
  );
}

// A literal of a type: chosen where it can only be one of a few, else typed. Empty: none is written (menu: what its row
// for that says); what the file says and the type does not have stays shown
function Literal({
  id,
  label,
  type,
  value,
  placeholder,
  menu,
  focus,
  onSet,
}: {
  id: string;
  label: string;
  type: string | null;
  value: string;
  placeholder: string;
  menu: string;
  focus?: boolean;
  onSet: (v: string | null) => void;
}) {
  const values = literalValues(type, useContext(EnumsContext));
  if (values === null)
    return <Field id={id} label={label} value={value} placeholder={placeholder} focus={focus} onSet={onSet} />;
  const now = unquote(value);
  const options: [string, string][] = [["", menu], ...values.map((v): [string, string] => [v, v])];
  if (now !== "" && !values.includes(now)) options.push([now, `${now}: not a value of ${type}`]);
  return <Choose id={id} label={label} value={now} options={options} onSet={(v) => onSet(v || null)} />;
}

// What a port is connected to: one of the tree's keys (a resource port: of its resources), a new one or, for an input, a
// constant, typed under the menu. What does not fit stays in the menu, greyed, with why. What the file says and the tree
// does not have is shown too, as an entry of its own.
const NOTHING = "";
const CONSTANT = "=";
const NEW = "+";
function PortChoice({ node, port: p, data }: { node: TreeNodeView; port: DataPort; data: DataModel }) {
  const readOnly = useContext(ReadOnlyContext);
  const [typing, setTyping] = useState(false); // a constant is chosen and not typed yet
  useEffect(() => setTyping(false), [p.key, p.literal]);
  const resource = p.dir === "resource";
  const takesConstant = p.dir === "in" && (p.form === null || p.form === "value");
  const inFile = p.key ?? (p.literal === null ? NOTHING : takesConstant ? CONSTANT : p.literal);
  const value = typing ? CONSTANT : inFile;
  const groups: [string, { name: string; type: string | null }[]][] = resource
    ? [["resources", data.resources]]
    : ROLES.map(([origin]) => [roleText(origin), data.keys.filter((k) => k.origin === origin)]);
  const known =
    value === NOTHING || value === CONSTANT || groups.some(([, names]) => names.some((k) => k.name === value));
  const at = { path: node.path, port: p.name };
  const choose = (v: string) => {
    setTyping(v === CONSTANT);
    if (v === NEW) host.postMessage({ type: "newKey", ...at, at: null });
    else if (v === NOTHING) host.postMessage({ type: "disconnect", ...at });
    else if (v !== CONSTANT) host.postMessage({ type: "connect", ...at, key: v });
  };
  return (
    <>
      <label className="tree-field">
        <span className="tree-field-label">{p.type ? `${p.name}: ${p.type}` : p.name}</span>
        <select
          id={`field-port-${p.name}`}
          className={`tree-field-input${known && !(p.required && value === NOTHING) ? "" : " tool-error"}`}
          value={value}
          disabled={readOnly}
          onChange={(e) => e.target.value !== value && choose(e.target.value)}
        >
          {(!p.required || value === NOTHING) && (
            <option value={NOTHING}>
              {resource && data.resources.some((r) => r.name === p.name) ? `${p.name}, by its name` : "(not connected)"}
            </option>
          )}
          {takesConstant && <option value={CONSTANT}>a constant</option>}
          <option value={NEW}>{resource ? "new resource…" : "new key…"}</option>
          {!known && <option value={value}>{`${value}: not a ${resource ? "resource" : "key"} of this tree`}</option>}
          {groups.map(
            ([label, names]) =>
              names.length > 0 && (
                <optgroup key={label} label={label}>
                  {names.map((k) => {
                    const why = connectProblem(data, node.id, p.name, k.name);
                    return (
                      <option
                        key={k.name}
                        value={k.name}
                        disabled={why !== null && k.name !== value}
                        title={why ?? undefined}
                      >
                        {k.type ? `${k.name}: ${k.type}` : k.name}
                      </option>
                    );
                  })}
                </optgroup>
              ),
          )}
        </select>
      </label>
      {value === CONSTANT && (
        <Literal
          id={`field-const-${p.name}`}
          label={`${p.name}'s constant`}
          type={p.type}
          value={unquote(p.literal ?? "")}
          placeholder={p.type ?? "a value"}
          menu="(choose one)"
          focus={typing}
          onSet={(v) => host.postMessage({ type: "set", path: node.path, key: p.name, value: v })}
        />
      )}
    </>
  );
}

const PORT_GROUPS: [DataPort["dir"], string][] = [
  ["in", "inputs"],
  ["out", "outputs"],
  ["inout", "read and written"],
  ["resource", "resources"],
];

const unquote = (t: string): string => {
  if (t.length < 2 || !t.startsWith('"') || !t.endsWith('"')) return t;
  try {
    const parsed = JSON.parse(t) as unknown;
    return typeof parsed === "string" ? parsed : t;
  } catch {
    return t;
  }
};

// A built-in node's setting that names no key: true or false by a menu, where its default takes the setting out of the
// file; the rest typed
function Setting({
  param: p,
  written,
  onSet,
}: {
  param: BuiltinView["params"][number];
  written: string | null;
  onSet: (v: string | null) => void;
}) {
  const text = unquote(written ?? "");
  const id = `field-${p.name}`;
  if (p.form !== "flag")
    return (
      <Field
        id={id}
        label={p.required ? p.name : `${p.name} (default ${p.default})`}
        value={text}
        placeholder={p.form}
        onSet={onSet}
      />
    );
  const now = text || p.default;
  return (
    <Choose
      id={id}
      label={p.name}
      value={now}
      options={[...new Set(["true", "false", now])].map((v) => [v, v === p.default ? `${v} (default)` : v])}
      onSet={(v) => onSet(v === p.default ? null : v)}
    />
  );
}

function Details({ node, tree, builtins }: { node: TreeNodeView; tree: TreeView; builtins: Map<string, BuiltinView> }) {
  const set = (key: string, value: string | null) => host.postMessage({ type: "set", path: node.path, key, value });
  const written = new Map(node.settings.map((s) => [s.key, s.text]));
  const b = builtins.get(node.kind);
  const ports = tree.data.cards.find((c) => c.id === node.id)?.ports ?? [];
  const own = ports.filter((p) => p.form === null); // a leaf's or SubTree's, not a built-in node's parameters
  const choice = (p: DataPort) => <PortChoice key={p.name} node={node} port={p} data={tree.data} />;
  return (
    <div className="details tree-details" id="tree-details">
      <div className="tree-details-kind">
        {node.kind} <span className="tree-details-class">{node.cls}</span>
      </div>
      <Field
        id="field-name"
        label="name"
        value={node.nameWritten ? (node.name ?? "") : ""}
        placeholder={node.name ?? ""}
        onSet={(v) => set("name", v)}
      />
      <NodeNumbers node={node} />
      {b?.params.map((p) => {
        const port = ports.find((x) => x.name === p.name);
        return port ? (
          choice(port)
        ) : (
          <Setting key={p.name} param={p} written={written.get(p.name) ?? null} onSet={(v) => set(p.name, v)} />
        );
      })}
      {own.length > 0 && (
        <div className="tree-ports">
          {PORT_GROUPS.map(([dir, head]) => {
            const these = own.filter((p) => p.dir === dir);
            return (
              these.length > 0 && (
                <div key={dir}>
                  <div className="palette-section">{head}</div>
                  {these.map(choice)}
                </div>
              )
            );
          })}
        </div>
      )}
      {!b &&
        node.ports.length === 0 &&
        node.settings.map((s) => (
          <div key={s.key} className="tree-line">
            {s.key}: {s.text}
          </div>
        ))}
    </div>
  );
}

const SPEEDS = [0.25, 0.5, 1, 2, 4, 8];

// A replay's controls: the viewer's one cursor, which every view of that replay follows
function ReplayControls({ bar, node }: { bar: ReplayBar; node: string | null }) {
  const op = (o: ReplayOp) => host.postMessage({ type: "replayOp", op: o });
  const [speed, setSpeed] = useState(bar.speed);
  useEffect(() => setSpeed(bar.speed), [bar.speed]);
  const rootOff = bar.rootOff ?? undefined;
  const changeOff = node === null ? "Select one node to go to its changes" : undefined;
  return (
    <div className="replay-bar" id="replay-bar">
      <span className="replay-label" title="Replay session followed by this tab">
        {bar.label}
      </span>
      <div className="replay-transport">
        <button
          className="tool"
          data-act="root-prev"
          disabled={!!rootOff}
          title={rootOff ?? "Previous root completion"}
          onClick={() => op({ op: "root", dir: -1 })}
        >
          <Icon name="skipBack" size={13} />
          <span>Root</span>
        </button>
        <button
          className="tool"
          data-act="change-prev"
          disabled={!!changeOff}
          title={changeOff ?? "Previous change on selected node"}
          onClick={() => node !== null && op({ op: "change", dir: -1, node })}
        >
          <Icon name="chevronLeft" size={13} />
          <span>Change</span>
        </button>
        <button className="tool" data-act="prev" title="Previous tick" onClick={() => op({ op: "step", dir: -1 })}>
          <Icon name="chevronLeft" size={13} />
          <span>Tick</span>
        </button>
        <button
          className={`tool${bar.playing ? " tool-on" : ""}`}
          data-act="play"
          title="Play / pause"
          aria-label={bar.playing ? "Pause" : "Play"}
          onClick={() => op(bar.playing ? { op: "pause" } : { op: "play", speed })}
        >
          <Icon name={bar.playing ? "pause" : "play"} size={13} />
        </button>
        <button className="tool" data-act="next" title="Next tick" onClick={() => op({ op: "step", dir: 1 })}>
          <span>Tick</span>
          <Icon name="chevronRight" size={13} />
        </button>
        <button
          className="tool"
          data-act="change-next"
          disabled={!!changeOff}
          title={changeOff ?? "Next change on selected node"}
          onClick={() => node !== null && op({ op: "change", dir: 1, node })}
        >
          <span>Change</span>
          <Icon name="chevronRight" size={13} />
        </button>
        <button
          className="tool"
          data-act="root-next"
          disabled={!!rootOff}
          title={rootOff ?? "Next root completion"}
          onClick={() => op({ op: "root", dir: 1 })}
        >
          <span>Root</span>
          <Icon name="skipForward" size={13} />
        </button>
      </div>
      <select
        id="replay-speed"
        className="replay-speed"
        value={speed}
        title="Playback speed"
        onChange={(e) => {
          const v = Number(e.target.value);
          setSpeed(v);
          if (bar.playing) op({ op: "play", speed: v });
        }}
      >
        {SPEEDS.map((v) => (
          <option key={v} value={v}>
            {v}×
          </option>
        ))}
      </select>
      <span className="replay-time" id="replay-time">
        {bar.time}
      </span>
    </div>
  );
}

function App() {
  const [tree, setTree] = useState<TreeView | null>(null);
  const [routes, setRoutes] = useState<Routes>({});
  const [layoutNonce, setLayoutNonce] = useState(0);
  const [layoutError, setLayoutError] = useState<string | null>(null);
  const [parseError, setParseError] = useState<string | null>(null);
  const [status, setStatus] = useState<string | null>(null);
  const [problems, setProblems] = useState<Problem[]>([]);
  const [palette, setPalette] = useState<{
    items: TreePaletteItem[];
    builtins: BuiltinView[];
    enums: Record<string, string[]>;
    failure: string | null;
  }>({ items: [], builtins: [], enums: {}, failure: null });
  const [editError, setEditError] = useState<string | null>(null);
  const [view, setView] = useState<"control" | "data">("control");
  const [focus, setFocus] = useState<Focus | null>(null);
  const [settingLit, setSettingLit] = useState<{ which: "tick" | "sync"; seq: number } | null>(null);
  const [detailsFolded, setDetailsFolded] = useState(true);
  const [selected, setSelectedState] = useState<ReadonlySet<string>>(new Set());
  const setSelected = useCallback((s: Set<string>) => {
    setSelectedState(s);
    if (s.size > 0) setSettingLit(null); // the tree's settings make room, and come back without a field lit
  }, []);
  const [binding, setBinding] = useState<{ options: BindingOption[]; current: number | null }>({
    options: [],
    current: null,
  });
  const [live, setLive] = useState<TreeLive | null>(null);
  const [replay, setReplay] = useState<{ bar: ReplayBar | null; readOnly: boolean }>({ bar: null, readOnly: false });
  const [asked, setAsked] = useState<ReadonlyMap<string, TapState>>(new Map());
  const [fileKeyTaps, setFileKeyTaps] = useState<{ slot: string; record: boolean; publish: boolean }[] | null>(null);
  // What was asked shows until the statistics say the same; with nothing running there is nothing to wait for
  useEffect(
    () =>
      setAsked((old) => {
        if (old.size === 0) return old;
        const keys = live ? Object.values(live.keys) : [];
        const next = new Map(
          [...old].filter(([slot, want]) => {
            const k = keys.find((x) => x.slot === slot);
            return k !== undefined && (k.tap.record !== want.record || k.tap.publish !== want.publish);
          }),
        );
        return next.size === old.size ? old : next;
      }),
    [live],
  );
  const tapControl = useMemo(
    () => ({
      asked,
      press: (slot: string, which: TapSwitch, next: TapState) => {
        setAsked((old) => new Map(old).set(slot, next));
        host.postMessage({ type: "tap", slot, which, ...next });
      },
    }),
    [asked],
  );
  useEffect(() => {
    const probing = document.body.hasAttribute("data-probe");
    const onMessage = ({ data }: MessageEvent<ToTreeWebview>) => {
      if (data.type === "tree") {
        if (data.tree) {
          setTree(data.tree);
          setRoutes(data.routes);
        }
        setParseError(data.parseError);
      } else if (data.type === "status") setStatus(data.message);
      else if (data.type === "problems") setProblems(data.problems);
      else if (data.type === "palette")
        setPalette({ items: data.items, builtins: data.builtins, enums: data.enums, failure: data.failure });
      else if (data.type === "editResult") setEditError(data.error);
      else if (data.type === "binding") setBinding({ options: data.options, current: data.current });
      else if (data.type === "live") setLive(data.live);
      else if (data.type === "fileKeyTaps") setFileKeyTaps(data.taps);
      else if (data.type === "replay") setReplay({ bar: data.bar, readOnly: data.readOnly });
      else if (data.type === "tapDone" && !data.ok)
        setAsked((old) => {
          const next = new Map(old);
          next.delete(data.slot);
          return next;
        });
      else if (data.type === "probe" && probing)
        void answerProbe(data.probe).then((value) => host.postMessage({ type: "answer", id: data.id, value }));
    };
    window.addEventListener("message", onMessage);
    host.postMessage({ type: "ready" });
    return () => window.removeEventListener("message", onMessage);
  }, []);
  // A selection the text no longer has goes
  useEffect(() => {
    if (!tree) return;
    const ids = new Set([
      ...tree.nodes.map((n) => n.id),
      ...tree.data.keys.map((k) => k.id),
      ...tree.data.resources.map((r) => r.id),
    ]);
    if ([...selected].some((id) => !ids.has(id))) setSelectedState(new Set([...selected].filter((id) => ids.has(id))));
  }, [tree, selected]);
  const builtins = useMemo(() => new Map(palette.builtins.map((b) => [b.kind, b])), [palette.builtins]);
  // The details wait out a double-click: the first click of one selects, and opening a file is not asking for details
  // A SubTree opens its file on a double-click and a leaf its source; the rest, keys and resources open nothing
  const shown = useClickWait(selected.size === 1 ? [...selected][0]! : null, (id) => {
    const n = tree?.nodes.find((x) => x.id === id);
    return n !== undefined && (n.cls === "subtree" || n.source);
  });
  const one = shown !== null ? tree?.nodes.find((n) => n.id === shown) : undefined;
  const oneKey = shown !== null ? tree?.data.keys.find((k) => k.id === shown) : undefined;
  const oneResource = shown !== null ? tree?.data.resources.find((r) => r.id === shown) : undefined;
  // Bound to a run, the control view has the key table over it: with the settings too, the two would cover much of the
  // tree. The settings are the file's, and are there again once the tab follows nothing.
  const settingsShown = selected.size === 0 && !(view === "control" && live);
  // Keys are nodes only in the data view
  const go = (p: Problem) => {
    if (!tree) return;
    const setting = settingOf(p);
    if (setting) {
      // The tree's settings show with nothing selected, and there is nothing else to look at
      setSelected(new Set());
      setSettingLit((old) => ({ which: setting, seq: (old?.seq ?? 0) + 1 }));
      setDetailsFolded(false);
      return;
    }
    setFocus((old) => ({
      ids: [...problemCards(p, tree), ...(view === "data" ? problemKeys(p) : [])],
      seq: (old?.seq ?? 0) + 1,
    }));
  };
  return (
    <div className="page">
      {parseError && (
        <div className="banner banner-error" id="parse-error">
          Parse error — showing last valid tree: {parseError}
        </div>
      )}
      {status && (
        <div className="banner" id="check-status">
          {status}
        </div>
      )}
      {palette.failure && (
        <div className="banner" id="manifest-status">
          {palette.failure}
        </div>
      )}
      {editError && (
        <div className="banner banner-error" id="edit-error">
          {editError}
        </div>
      )}
      {layoutError && (
        <div className="banner banner-error" id="layout-error">
          {layoutError}
        </div>
      )}
      {live?.stale && (
        <div className="banner" id="live-stale">
          Running tree differs from this file — metrics matched by name
        </div>
      )}
      {replay.bar?.mismatch && (
        <div className="banner" id="replay-mismatch">
          {replay.bar.mismatch.message}
          {replay.bar.mismatch.canOpen && (
            <button
              className="tool"
              id="open-recorded"
              onClick={() => host.postMessage({ type: "replayOp", op: { op: "openRecorded" } })}
            >
              Open the recorded version
            </button>
          )}
        </div>
      )}
      {live?.replay && !live.replay.known && (
        <div className="banner" id="replay-gap">
          {live.replay.gapAfter
            ? `Data missing after tick ${live.replay.gapAfter}: the state is unknown until the next checkpoint`
            : "The state is not known here: no checkpoint yet"}
        </div>
      )}
      <div className="tree-toolbar">
        <div className="tree-view-seg">
          <button
            id="view-control"
            className={`tool${view === "control" ? " tool-on" : ""}`}
            onClick={() => setView("control")}
          >
            Control
          </button>
          <button id="view-data" className={`tool${view === "data" ? " tool-on" : ""}`} onClick={() => setView("data")}>
            Data
          </button>
        </div>
        {view === "data" && !replay.readOnly && (
          <button
            id="data-auto-layout"
            className="tool"
            title="Place every card, key and resource of the data view again, ignoring where it is now"
            onClick={() => setLayoutNonce((n) => n + 1)}
          >
            Auto layout
          </button>
        )}
        <ReadOnlyContext.Provider value={replay.readOnly}>
          <AddPorts />
        </ReadOnlyContext.Provider>
        <ProblemList problems={problems} go={go} />
        <select
          id="tree-binding"
          className="tree-binding"
          title="The instance of an open graph whose run this tab shows"
          value={binding.current ?? -1}
          onChange={(e) => {
            const o = binding.options[Number(e.target.value)];
            const to: BindTarget | null = o
              ? { graph: o.graph, instance: o.instance, ...(o.replay ? { replay: o.replay, block: o.block } : {}) }
              : null;
            host.postMessage({ type: "bind", to });
          }}
        >
          <option value={-1}>
            {binding.options.length === 0 ? "No open graph runs this tree" : "Not bound to an instance"}
          </option>
          {binding.options.map((o, i) => (
            <option
              key={`${o.graph}\0${o.replay ?? ""}\0${o.block ?? ""}\0${o.instance}`}
              value={i}
              disabled={!!o.disabled}
              title={o.disabled}
            >
              {o.label}
              {o.disabled ? " (cannot be shown)" : ""}
            </option>
          ))}
        </select>
      </div>
      {replay.bar && (
        <ReplayControls
          bar={replay.bar}
          node={selected.size === 1 && ![...selected][0]!.includes(":") ? [...selected][0]! : null}
        />
      )}
      <ReadOnlyContext.Provider value={replay.readOnly}>
        <EnumsContext.Provider value={palette.enums}>
          <LiveContext.Provider value={live}>
            <TapContext.Provider value={tapControl}>
              <FileKeyTapContext.Provider value={fileKeyTaps}>
                <div className="workspace">
                  {view === "control" && !replay.readOnly && <Palette items={palette.items} />}
                  <div className={`canvas${live?.replay && !live.replay.known ? " replay-unknown" : ""}`}>
                    {view === "control" && tree && (
                      <ReactFlowProvider>
                        <ControlView
                          tree={tree}
                          problems={problems}
                          selected={selected}
                          setSelected={setSelected}
                          focus={focus}
                        />
                      </ReactFlowProvider>
                    )}
                    {view === "data" && tree && (
                      <div className="data-view" id="data-view">
                        <ReactFlowProvider>
                          <DataView
                            tree={tree}
                            routes={routes}
                            layoutNonce={layoutNonce}
                            failed={setLayoutError}
                            problems={problems}
                            selected={selected}
                            setSelected={setSelected}
                            focus={focus}
                          />
                        </ReactFlowProvider>
                      </div>
                    )}
                    {/* Over the canvas, as tall as what they hold: the canvas keeps its width, and no column is left empty under them */}
                    <div className="tree-side" id="tree-side">
                      {tree && (one || oneKey || oneResource || settingsShown) && (
                        <DetailsFold
                          name={one ? (one.name ?? one.kind) : (oneKey?.name ?? oneResource?.name ?? "tick and sync")}
                          folded={detailsFolded}
                          fold={(folded) => {
                            setDetailsFolded(folded);
                            setSettingLit(null);
                          }}
                        >
                          {one && <Details key={one.id} node={one} tree={tree} builtins={builtins} />}
                          {oneKey && <KeyDetails dataKey={oneKey} tree={tree} />}
                          {oneResource && <ResourceDetails resource={oneResource} />}
                          {settingsShown && (
                            <TreeSettingsPanel settings={tree.settings} keys={tree.data.keys} lit={settingLit} />
                          )}
                        </DetailsFold>
                      )}
                      {view === "control" && tree && <KeyTable keys={tree.data.keys} />}
                    </div>
                  </div>
                </div>
              </FileKeyTapContext.Provider>
            </TapContext.Provider>
          </LiveContext.Provider>
        </EnumsContext.Provider>
      </ReadOnlyContext.Provider>
    </div>
  );
}

const tellError = (message: string, stack: string) => host.postMessage({ type: "pageError", message, stack });
tellPageErrors(tellError);
// The tests' questions while the page says it could not be drawn: App, which answers them, is gone then
if (document.body.hasAttribute("data-probe"))
  window.addEventListener("message", ({ data }: MessageEvent<ToTreeWebview>) => {
    if (data.type === "probe" && document.getElementById("page-error"))
      void answerProbe(data.probe).then((value) => host.postMessage({ type: "answer", id: data.id, value }));
  });
createRoot(document.getElementById("root")!).render(
  <PageGuard tell={tellError} safe="The file is not changed" log="fw">
    <App />
  </PageGuard>,
);
