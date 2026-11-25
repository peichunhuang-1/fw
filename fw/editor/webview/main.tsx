import "@xyflow/react/dist/style.css";
import "./style.css";

import {
  Background,
  Handle,
  Panel,
  Position,
  ReactFlow,
  ReactFlowProvider,
  useConnection,
  useEdgesState,
  useNodesState,
  useReactFlow,
  useUpdateNodeInternals,
} from "@xyflow/react";
import type { Connection, Edge, Node, NodeChange, NodeProps, OnBeforeDelete } from "@xyflow/react";
import { createContext, useCallback, useContext, useEffect, useMemo, useRef, useState } from "react";
import type { CSSProperties, DragEvent } from "react";
import { createRoot } from "react-dom/client";
import { edgesInFocus, focusOf } from "../src/edge_focus";
import type { EdgeFocus } from "../src/edge_focus";
import type { FromWebview, GraphBlock, GraphGroup, GraphPort, GraphResource, GraphUri, GraphView, PaletteItem, Problem, RunView, TapKind, ThreadBudget, ToWebview } from "../src/protocol";
import { traceTapTarget, treeRootLive } from "../src/tree_live";
import { addSample, blockLive, dropsOf, edgeLive, edgeText as liveEdgeText, formatNs, formatRate, healthOf, NO_LIVE, removeBox, resourceLive, settleAsked, tapOf } from "../src/live_stats";
import type { CrashRecord } from "../src/agent_client";
import type { Live, TapRefused, TapState, TapSwitch } from "../src/live_stats";
import type { FileTap, FileTapKind } from "../src/graph_edits";
import { unitKey } from "../src/pending_view";
import type { ParamsResult, PendingGroup } from "../src/pending_view";
import { answerProbe } from "./test_probe";
import { CLICK_SLOP, useClickWait } from "./click_wait";
import { keepLinesOnPress, useNodePress, withFocus } from "./edge_lift";
import { autoLayout } from "./elk_layout";
import { OrthoEdgeView } from "./ortho_edge";
import { GlassControls } from "./glass_lens";

type Routes = Record<string, [number, number][]>;

declare function acquireVsCodeApi(): { postMessage(message: FromWebview): void };
const host = acquireVsCodeApi();
// The middle of what the canvas shows, in its coordinates, and the box there: where New block's block goes once built.
// The canvas sets it; the palette, outside the canvas, asks it.
let canvasMiddle: () => { x: number; y: number; box: string | null } | null = () => null;

document.addEventListener("securitypolicyviolation", (e) =>
  host.postMessage({ type: "csp", directive: e.effectiveDirective, blocked: e.blockedURI }));

const PALETTE_DATA = "application/x-fw-palette";

type BlockNode = Node<{ block: GraphBlock }, "block">;
type ResourceNode = Node<{ resource: GraphResource }, "resource">;
type UriNode = Node<{ uri: GraphUri }, "uri">;
type AnyNode = BlockNode | ResourceNode | UriNode;
type BoxFrame = { box: string; threads: number | null; empty: boolean; target: boolean };
type BoxNode = Node<BoxFrame, "box">;
// A control-loop group's outline (§4.3 groups): around its blocks, inside their box's frame
type GroupFrame = { group: GraphGroup; box: string | null; target: boolean };
type GroupNode = Node<GroupFrame, "group">;
type ShownNode = AnyNode | BoxNode | GroupNode;

const BOX_ID = "box:";  // nothing else has a colon in its id but URIs, which have ://
const isBoxId = (id: string) => id.startsWith(BOX_ID) && !id.includes("://");
const GROUP_ID = "group:";
const isGroupId = (id: string) => id.startsWith(GROUP_ID) && !id.includes("://");
const isFrameId = (id: string) => isBoxId(id) || isGroupId(id);
const GROUP_MARGIN = 10;
const GROUP_TITLE = 24;
const MARGIN = 18;
const TITLE = 30;
const EMPTY_BOX = { width: 220, height: 90 };

// ---- What fw check marks ----

type Marks = { errors: number; warnings: number; messages: string[] };
interface ProblemIndex {
  blocks: Map<string, Marks>;  // blocks and resources share names
  ports: Map<string, Marks>;
  edges: Map<string, Marks>;
  boxes: Map<string, Marks>;
}

const edgeKey = (from: string, to: string) => `${from}\0${to}`;

function indexProblems(problems: Problem[]): ProblemIndex {
  const index: ProblemIndex = { blocks: new Map(), ports: new Map(), edges: new Map(), boxes: new Map() };
  const mark = (map: Map<string, Marks>, key: string, p: Problem) => {
    const m = map.get(key) ?? { errors: 0, warnings: 0, messages: [] };
    map.set(key, m);
    if (p.severity === "error") m.errors++;
    else m.warnings++;
    m.messages.push(p.message);
  };
  for (const p of problems) {
    for (const b of new Set([...p.blocks, ...p.resources])) mark(index.blocks, b, p);
    for (const port of p.ports) mark(index.ports, port, p);
    for (const e of p.edges) mark(index.edges, edgeKey(e.from, e.to), p);
    for (const b of p.boxes) mark(index.boxes, b, p);
  }
  return index;
}

const NO_PROBLEMS = indexProblems([]);
const ProblemContext = createContext<ProblemIndex>(NO_PROBLEMS);
const OverPortContext = createContext<(port: EdgeFocus | null) => void>(() => {});
const LiveContext = createContext<Live>(NO_LIVE);
// The node whose name is to be edited now (one just placed), and that this was done
const RenameContext = createContext<{ node: string | null; taken: () => void }>({ node: null, taken: () => {} });

const markClass = (m: Marks | undefined) => (!m ? "" : m.errors > 0 ? " mark-error" : " mark-warning");

function Badge({ marks }: { marks: Marks | undefined }) {
  if (!marks) return null;
  return <div className="badge" title={marks.messages.join("\n")}>{marks.errors + marks.warnings}</div>;
}

// Shown only while its box runs
function HealthDot({ node }: { node: string }) {
  const h = healthOf(useContext(LiveContext), node);
  if (!h) return null;
  return <div className={`health health-${h.health}`} data-health={h.health} title={h.message ? `${h.health}: ${h.message}` : h.health} />;
}

function Name({ id, label, className, rename }: { id: string; label: string; className: string; rename?: (from: string, to: string) => void }) {
  const [editing, setEditing] = useState(false);
  const ended = useRef(false);
  const asked = useContext(RenameContext);
  useEffect(() => {
    if (asked.node !== id || rename) return;  // a box's name is not asked this way
    ended.current = false;
    setEditing(true);
    asked.taken();
  }, [asked, id, rename]);
  // autoFocus is not enough: a node just dropped is hidden until React Flow has measured it, and a hidden field takes no
  // focus, so what is typed next would go nowhere. Asked again each frame until the field has it.
  const field = useRef<HTMLInputElement>(null);
  useEffect(() => {
    if (!editing) return;
    let frame = 0, tries = 0;
    const focus = () => {
      const el = field.current;
      if (!el || document.activeElement === el) return;
      el.focus();
      if (document.activeElement !== el && ++tries < 120) frame = requestAnimationFrame(focus);
    };
    focus();
    return () => cancelAnimationFrame(frame);
  }, [editing]);
  if (!editing)
    return <div className={className} title="Double-click to rename" onDoubleClick={(e) => { e.stopPropagation(); ended.current = false; setEditing(true); }}>{label}</div>;
  // Enter ends it as much as leaving the field does; the field going away afterwards counts for nothing
  const end = (value: string | null) => {
    if (ended.current) return;
    ended.current = true;
    setEditing(false);
    const to = value?.trim();
    if (!to || to === label) return;
    if (rename) rename(id, to);
    else host.postMessage({ type: "rename", from: id, to });
  };
  return (
    <input
      ref={field}
      className="name-input nodrag nopan"
      defaultValue={label}
      autoFocus
      onFocus={(e) => e.target.select()}
      onBlur={(e) => end(e.target.value)}
      onKeyDown={(e) => {
        e.stopPropagation();
        if (e.key === "Enter") end(e.currentTarget.value);
        if (e.key === "Escape") end(null);
      }}
    />
  );
}

const ROLE_WORDS: Record<GraphPort["role"], string> = { input: "input", output: "output", call: "calls", serve: "serves", resource: "resource" };

function portTitle(p: GraphPort, tree = false): string {
  if (p.unknown) return `${p.name}: an edge uses this port, and ${tree ? "the tree file says this tree has" : "the manifest says this block has"} none`;
  return `${p.name} (${ROLE_WORDS[p.role]})${p.type ? `: ${p.type}` : ""}${p.trigger ? `; policy: ${p.trigger}` : ""}`;
}

// Only ports that carry data can come from or go to a URI
function portContext(node: string, p: GraphPort): string | undefined {
  if (p.role !== "input" && p.role !== "output") return undefined;
  return JSON.stringify({ webviewSection: "port", node, port: p.name, side: p.role === "input" ? "in" : "out", preventDefaultContextMenuItems: true });
}

function PortCell({ node, port, side, tree = false }: { node: string; port: GraphPort | undefined; side: "in" | "out"; tree?: boolean }) {
  const marks = useContext(ProblemContext).ports.get(`${node}.${port?.name}`);
  const setOverPort = useContext(OverPortContext);
  if (!port) return <span className="port" />;
  const handle = side === "in"
    ? <Handle type="target" position={Position.Left} id={port.name} />
    : <Handle type="source" position={Position.Right} id={port.name} />;
  return (
    <span
      className={`port port-${side} port-${port.role}${port.unknown ? " port-unknown" : ""}${markClass(marks)}`}
      title={[portTitle(port, tree), ...(marks?.messages ?? [])].join("\n")}
      data-port={`${node}.${port.name}`}
      data-vscode-context={portContext(node, port)}
      onMouseEnter={() => setOverPort({ kind: "port", node, port: port.name, side })}
      onMouseLeave={() => setOverPort(null)}
    >
      {side === "in" && handle}
      {port.name}
      {side === "out" && handle}
    </span>
  );
}

function Block({ id, selected, data: { block } }: NodeProps<BlockNode>) {
  const rows = Math.max(block.inputs.length, block.outputs.length);
  // Handles are only found by measuring; ports can change with the node's size staying the same
  const update = useUpdateNodeInternals();
  const ports = [...block.inputs, ...block.outputs].map((p) => p.name).join();
  useEffect(() => update(id), [ports, id, update]);
  const marks = useContext(ProblemContext).blocks.get(block.id);
  const live = useContext(LiveContext);
  const selection = useContext(SelectionContext);  // New group… from the context menu takes them all (§4.3 groups)
  const tree = block.kind === "tree";
  const root = tree ? treeRootLive(live, block.id, block.box) : null;  // S6e E3
  return (
    <div
      className={`block${block.kind ? ` block-kind-${block.kind}` : ""}${block.missing ? " block-missing" : ""}${tree ? " block-tree" : ""}${root ? ` block-live block-live-${root.status}` : ""}${markClass(marks)}`}
      data-root={root?.status}
      title={block.missing ? `${block.type} is not in the manifest: is it built?` : tree ? "Double-click to open the tree"
        : block.kind === "ros" ? "Double-click: bind the topics its code added, or open source. Right-click: ROS topics…"
        : block.source ? "Double-click to open source" : undefined}
      data-vscode-context={JSON.stringify({ webviewSection: "block", node: block.id, missing: block.missing, ros: block.kind === "ros",
        nodes: selected && selection.includes(block.id) ? selection : [block.id], preventDefaultContextMenuItems: true })}
      onDoubleClick={() => host.postMessage({ type: "openNode", node: block.id })}
    >
      <Badge marks={marks} />
      <HealthDot node={block.id} />
      <div className="block-head">
        <div className="block-title">
          {tree && <TreeIcon />}
          <Name id={block.id} label={block.label} className="block-name" />
          {root?.last && <span className={`root-dot root-dot-${root.last}`} data-last={root.last} title={`last result: ${root.last}`} />}
        </div>
        <div className="block-type">{block.type || "?"}{block.missing && " · not in manifest"}</div>
        {root?.running && <div className="block-running" id={`running-${block.id}`}>{root.running}</div>}
      </div>
      {Array.from({ length: rows }, (_, i) => (
        <div className="port-row" key={i}>
          <PortCell node={block.id} port={block.inputs[i]} side="in" tree={tree} />
          <PortCell node={block.id} port={block.outputs[i]} side="out" tree={tree} />
        </div>
      ))}
    </div>
  );
}

function Resource({ id, data: { resource } }: NodeProps<ResourceNode>) {
  const update = useUpdateNodeInternals();  // its version end comes and goes with the setting
  useEffect(() => update(id), [resource.version, id, update]);
  const marks = useContext(ProblemContext).blocks.get(resource.id);
  return (
    <div className={`block resource${markClass(marks)}`}>
      <Badge marks={marks} />
      <HealthDot node={resource.id} />
      <div className="block-head">
        <Name id={resource.id} label={resource.id} className="block-name" />
        <div className="block-type">{resource.type || "?"}</div>
        <Handle type="source" position={Position.Right} title={resource.type} />
      </div>
      {resource.version && (
        <div className="port-row">
          <span className="port" />
          <span className="port port-out" title="version: the version number, sent after each write">
            version
            <Handle type="source" position={Position.Right} id="version" />
          </span>
        </div>
      )}
    </div>
  );
}

function Uri({ id, data: { uri } }: NodeProps<UriNode>) {
  // A URI's ends come and go as it is connected: an end drawn but never measured has no line to it
  const update = useUpdateNodeInternals();
  useEffect(() => update(id), [uri.incoming, uri.outgoing, id, update]);
  return (
    <div className={`uri${uri.id.startsWith("config://") ? " uri-config" : ""}`} title={uri.id.startsWith("config://") ? "Double-click to open config file" : undefined}
      onDoubleClick={() => host.postMessage({ type: "openNode", node: uri.id })}>
      <HealthDot node={uri.id} />
      {uri.incoming && <Handle type="target" position={Position.Left} isConnectable={false} />}
      {uri.id}
      {uri.outgoing && <Handle type="source" position={Position.Right} isConnectable={false} />}
    </div>
  );
}

function Box({ data }: NodeProps<BoxNode>) {
  const marks = useContext(ProblemContext).boxes.get(data.box);
  const threads = data.threads === null ? "" : `${data.threads} thread${data.threads === 1 ? "" : "s"}`;
  const state = useContext(LiveContext).get(data.box)?.now.state;
  return (
    <div className={`box-frame${data.target ? " box-target" : ""}${markClass(marks)}`} data-box={data.box}>
      <div className="box-head">
        <Name
          id={data.box}
          label={data.box}
          className="box-name"
          rename={(from, to) => host.postMessage({ type: "renameBox", from, to })}
        />
        {state && <span className={`box-state box-state-${state}`} title="Its lifecycle state">{state}</span>}
        <span className="box-threads" title="workers + THREADS - 1 of its blocks">{threads}</span>
        <Badge marks={marks} />
      </div>
      {data.empty && <div className="box-empty">Empty: drop blocks here</div>}
    </div>
  );
}

// The group's period, and while its box runs how late its cycles start and how many ran over; marked while that grows
function Group({ data }: NodeProps<GroupNode>) {
  const g = data.group;
  const live = useContext(LiveContext).get(data.box ?? "");
  const now = live?.now.stats.groups?.find((x) => x.name === g.id);
  const before = live?.before?.stats.groups?.find((x) => x.name === g.id);
  const warn = now !== undefined && before !== undefined && (now.late_starts > before.late_starts || now.overruns > before.overruns);
  return (
    <div className={`group-frame${data.target ? " group-target" : ""}${warn ? " group-warn" : ""}`} data-group={g.id}
         data-vscode-context={JSON.stringify({ webviewSection: "group", group: g.id, preventDefaultContextMenuItems: true })}>
      <div className="group-head" title="A control-loop group: its blocks run one after the other, once per period, on its own thread">
        <span className="group-name">{g.id}</span>
        <span className="group-period">{g.period ?? "no period"}</span>
        {now && now.start_delay.count > 0 && (
          <span className="group-live" title="How late its cycles start (p95), and cycles that took longer than the period">
            late {formatNs(now.start_delay.p95_ns)} · {now.overruns} over
          </span>
        )}
      </div>
    </div>
  );
}

function GroupDetails({ group }: { group: GraphGroup }) {
  const box = useContext(GraphContext)?.blocks.find((b) => b.id === group.blocks[0])?.box ?? "";
  const live = useContext(LiveContext).get(box)?.now.stats.groups?.find((x) => x.name === group.id);
  const set = (key: "period" | "jitter_warn" | "rt_priority" | "cpu") => host.postMessage({ type: "setGroup", group: group.id, key });
  const row = (key: "period" | "jitter_warn" | "rt_priority" | "cpu", value: string | null, empty: string) => (
    <div className="stat-row">
      <span className="details-key">{key}</span> {value ?? empty}{" "}
      <button className="tool details-change" data-group-set={key} onClick={() => set(key)}>Change…</button>
    </div>
  );
  return (
    <div id="details" className="details">
      <div className="details-title">{group.id} <span className="block-type">group</span></div>
      {row("period", group.period, "none")}
      {row("jitter_warn", group.jitterWarn, "10%")}
      {row("rt_priority", group.rtPriority === null ? null : String(group.rtPriority), "normal scheduling")}
      {row("cpu", group.cpu === null ? null : String(group.cpu), "any")}
      <div className="stat-note">Blocks: {group.blocks.join(", ")}. Drag a block into the outline to add it, out of it to take it out.</div>
      {!live && <div className="block-type">Numbers show while its box runs</div>}
      {live && (
        <div id="details-live" className="details-live">
          <div className="stat-row">{live.cycles} cycles, {live.skipped} periods missed, {live.aborted} cut short</div>
          {live.start_delay.count > 0 && <div className="stat-note">late start: p95 {formatNs(live.start_delay.p95_ns)}, max {formatNs(live.start_delay.max_ns)} ({live.late_starts} past jitter_warn)</div>}
          {live.cycle_time.count > 0 && <div className="stat-note">cycle: mean {formatNs(live.cycle_time.mean_ns)}, max {formatNs(live.cycle_time.max_ns)} ({live.overruns} over the period)</div>}
        </div>
      )}
      <button id="remove-group" className="tool" title="Its blocks stay" onClick={() => host.postMessage({ type: "remove", nodes: [], edges: [], boxes: [], groups: [group.id] })}>Remove group</button>
    </div>
  );
}

const nodeTypes = { block: Block, resource: Resource, uri: Uri, box: Box, group: Group };
const edgeTypes = { ortho: OrthoEdgeView };

function toNodes(graph: GraphView): AnyNode[] {
  return [
    ...graph.uris.map((u): UriNode => ({ id: u.id, type: "uri", position: { x: u.x, y: u.y }, data: { uri: u } })),
    ...graph.resources.map((r): ResourceNode => ({ id: r.id, type: "resource", position: { x: r.x, y: r.y }, data: { resource: r } })),
    ...graph.blocks.map((b): BlockNode => ({ id: b.id, type: "block", position: { x: b.x, y: b.y }, data: { block: b } })),
  ];
}

function boxOfNode(graph: GraphView, id: string): string | null {
  return graph.blocks.find((b) => b.id === id)?.box ?? graph.resources.find((r) => r.id === id)?.box ?? null;
}

type Rect = { x: number; y: number; width: number; height: number };

// The frame of a box is what is in it, with a margin and its title; the file and the layout hold no place for it. A box
// with nothing in it sits below the others.
function boxRects(graph: GraphView, nodes: AnyNode[], leaveOut: Set<string> = new Set()): Map<string, Rect | null> {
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
    // The outlines of its groups are inside it too, their titles included (§4.3 groups)
    for (const [id, r] of groupRects(graph, nodes, leaveOut)) {
      const g = graph.groups.find((x) => x.id === id);
      if (!r || !g || !g.blocks.some((b) => boxOfNode(graph, b) === box)) continue;
      left = Math.min(left, r.x);
      top = Math.min(top, r.y);
      right = Math.max(right, r.x + r.width);
      bottom = Math.max(bottom, r.y + r.height);
    }
    out.set(box, { x: left - MARGIN, y: top - MARGIN - TITLE, width: right - left + 2 * MARGIN, height: bottom - top + 2 * MARGIN + TITLE });
  }
  return out;
}

function toFrames(graph: GraphView, nodes: AnyNode[], budget: ThreadBudget | null, target: string | null, selected: Set<string>): BoxNode[] {
  const rects = boxRects(graph, nodes);
  const placed = [...rects.values()].filter((r): r is Rect => r !== null);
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
      width: r.width,
      height: r.height,
      zIndex: -1,
      dragHandle: ".box-head",
      connectable: false,
      selected: selected.has(id),
      data: { box, threads: budget?.boxes.find((b) => b.name === box)?.threads ?? null, empty: !rect, target: target === box },
    });
  }
  return frames;
}

function boxAt(graph: GraphView, nodes: AnyNode[], at: { x: number; y: number }, leaveOut: Set<string> = new Set()): string | null {
  const rects = boxRects(graph, nodes, leaveOut);
  const frames = toFrames(graph, nodes, null, null, new Set());
  for (const box of graph.boxes) {
    // What is being dragged does not count, or its own frame would always be under the mouse; a box left empty
    // by that has no frame to speak of
    const r = rects.get(box);
    const empty = frames.find((f) => f.data.box === box && f.data.empty);
    const shape = r ?? (empty ? { ...empty.position, width: empty.width!, height: empty.height! } : null);
    if (shape && at.x >= shape.x && at.x <= shape.x + shape.width && at.y >= shape.y && at.y <= shape.y + shape.height) return box;
  }
  return null;
}

// A group's outline is its blocks, with a margin and its title, as a box's frame is (§4.3 groups)
function groupRects(graph: GraphView, nodes: AnyNode[], leaveOut: Set<string> = new Set()): Map<string, Rect | null> {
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
    out.set(g.id, { x: left - GROUP_MARGIN, y: top - GROUP_MARGIN - GROUP_TITLE, width: right - left + 2 * GROUP_MARGIN, height: bottom - top + 2 * GROUP_MARGIN + GROUP_TITLE });
  }
  return out;
}

function toGroupFrames(graph: GraphView, nodes: AnyNode[], target: string | null, selected: Set<string>): GroupNode[] {
  const frames: GroupNode[] = [];
  for (const [id, r] of groupRects(graph, nodes)) {
    if (!r) continue;
    const group = graph.groups.find((g) => g.id === id)!;
    frames.push({
      id: GROUP_ID + id,
      type: "group",
      position: { x: r.x, y: r.y },
      width: r.width,
      height: r.height,
      zIndex: -1,
      draggable: false,  // its blocks are what moves; dragging them in and out changes the group
      connectable: false,
      selected: selected.has(GROUP_ID + id),
      data: { group, box: graph.blocks.find((b) => b.id === group.blocks[0])?.box ?? null, target: target === id },
    });
  }
  return frames;
}

// The group under the mouse, its outline drawn without what is being dragged
function groupAt(graph: GraphView, nodes: AnyNode[], at: { x: number; y: number }, leaveOut: Set<string>): string | null {
  for (const [id, r] of groupRects(graph, nodes, leaveOut))
    if (r && at.x >= r.x && at.x <= r.x + r.width && at.y >= r.y && at.y <= r.y + r.height) return id;
  return null;
}

// What a drag changes of the groups: the blocks dropped in another group's outline join it, those dropped outside
// their own leave it. A group whose blocks all move together moves, and stays as it is.
function groupMoves(graph: GraphView, nodes: AnyNode[], at: { x: number; y: number }, dragged: string[]): { nodes: string[]; group: string | null } | null {
  const moving = new Set(dragged);
  const blocks = dragged.filter((id) => graph.blocks.some((b) => b.id === id));
  const whole = (g: GraphGroup) => g.blocks.every((b) => moving.has(b));
  const target = groupAt(graph, nodes, at, moving);
  const going = blocks.filter((id) => {
    const own = graph.groups.find((g) => g.blocks.includes(id));
    if (own && whole(own) && target === null) return false;
    return (own?.id ?? null) !== target;
  });
  return going.length > 0 ? { nodes: going, group: target } : null;
}

// lane: which of the lines out of its node it is, so that those that go round do not lie on each other
function toEdges(graph: GraphView, problems: ProblemIndex, dropping: Set<string>, routes: Routes): Edge[] {
  const lanes = new Map<string, number>();
  return graph.edges.map((e) => ({
    type: "ortho",
    className: [e.crossesBoxes ? "edge-cross" : "", markClass(problems.edges.get(edgeKey(e.from, e.to))).trim(), dropping.has(e.id) ? "edge-dropping" : ""].filter(Boolean).join(" "),
    id: e.id,
    source: e.source,
    sourceHandle: e.sourcePort,
    target: e.target,
    targetHandle: e.targetPort,
    data: { from: e.from, to: e.to, route: routes[e.id], lane: lanes.set(e.source, (lanes.get(e.source) ?? -1) + 1).get(e.source)! },
  }));
}

// A new graph keeps what the canvas knows about the nodes it already has
function keepState(previous: AnyNode[], next: AnyNode[]): AnyNode[] {
  const before = new Map(previous.map((n) => [n.id, n]));
  return next.map((n) => {
    const old = before.get(n.id);
    if (!old) return n;
    return { ...n, selected: old.selected, measured: old.measured, dragging: old.dragging, position: old.dragging ? old.position : n.position } as AnyNode;
  });
}

function outType(graph: GraphView, node: string, handle: string | null): GraphPort | null {
  const b = graph.blocks.find((x) => x.id === node);
  if (b) return b.outputs.find((p) => p.name === handle) ?? null;
  const r = graph.resources.find((x) => x.id === node);
  if (r && handle === null) return { name: r.id, role: "output", type: r.type || null, trigger: null, generic: false, unknown: false };
  return null;
}

// Only that the two types differ; every other rule is fw check's (§4.9)
function wireProblem(graph: GraphView, c: { source: string | null; sourceHandle?: string | null; target: string | null; targetHandle?: string | null }): string | null {
  if (!c.source || !c.target) return null;
  const from = outType(graph, c.source, c.sourceHandle ?? null);
  const to = graph.blocks.find((x) => x.id === c.target)?.inputs.find((p) => p.name === c.targetHandle);
  if (!from?.type || !to?.type || from.generic || to.generic || from.type === to.type) return null;
  const fromName = c.sourceHandle ? `${c.source}.${c.sourceHandle}` : c.source;
  return `${fromName} is ${from.type}, ${c.target}.${c.targetHandle} is ${to.type}`;
}

function endpointText(node: string, handle: string | null | undefined): string {
  return handle ? `${node}.${handle}` : node;
}

const GraphContext = createContext<GraphView | null>(null);
const SelectionContext = createContext<string[]>([]);  // the selected blocks
const FIT = { maxZoom: 1 };

// Live while the wire is over a port it does not fit
function WireHint({ held }: { held: string | null }) {
  const graph = useContext(GraphContext);
  const c = useConnection();
  let text = held;
  if (c.inProgress && graph && c.toHandle) {
    // Dragged from an input, the wire runs the other way
    const [src, dst] = c.fromHandle?.type === "source" ? [c.fromHandle, c.toHandle] : [c.toHandle, c.fromHandle];
    text = dst && src ? wireProblem(graph, { source: src.nodeId, sourceHandle: src.id, target: dst.nodeId, targetHandle: dst.id }) : null;
  } else if (c.inProgress) {
    text = null;
  }
  return text ? <Panel position="bottom-center"><div className="wire-hint" id="wire-hint">{text}</div></Panel> : null;
}

// What the whole of a problem points at, for its row in the list
function problemItems(p: Problem): { nodes: string[]; edges: string[] } {
  return {
    nodes: [...p.blocks, ...p.resources, ...p.boxes.map((b) => BOX_ID + b), ...p.ports.map((x) => x.slice(0, x.indexOf(".")))],
    edges: p.edges.map((e) => `${e.from} -> ${e.to}`),
  };
}

function ProblemList({ problems, go, open, toggle }: { problems: Problem[]; go: (p: Problem) => void; open: boolean; toggle: () => void }) {
  const shown = problems.filter((p) => p.severity !== "info");
  if (shown.length === 0) return null;
  const errors = shown.filter((p) => p.severity === "error").length;
  const warnings = shown.length - errors;
  const parts = [errors > 0 && `${errors} error${errors === 1 ? "" : "s"}`, warnings > 0 && `${warnings} warning${warnings === 1 ? "" : "s"}`].filter(Boolean);
  return (
    <>
      <button id="problems-button" className={`tool${errors > 0 ? " tool-error" : " tool-warning"}`} onClick={toggle}>{parts.join(", ")}</button>
      {open && (
        <div id="problems-list" className="problem-list">
          {shown.map((p, i) => (
            <div key={i} className={`problem problem-${p.severity}`} onClick={() => go(p)}>{p.message}</div>
          ))}
        </div>
      )}
    </>
  );
}

function CrashList({ crashes, open, toggle }: { crashes: CrashRecord[]; open: boolean; toggle: () => void }) {
  if (crashes.length === 0) return null;
  return (
    <>
      <button id="crashes-button" className="tool tool-warning" onClick={toggle}>{crashes.length} crash{crashes.length === 1 ? "" : "es"}</button>
      {open && (
        <div id="crashes-list" className="problem-list crash-list">
          {[...crashes].reverse().map((c) => (
            <div key={`${c.pid}/${c.time}`} className="crash"><span className="crash-box">{c.box}</span><span>pid {c.pid}</span><span>{new Date(c.time * 1000).toLocaleString()}</span></div>
          ))}
          <div className="crash-note">The connection ended without goodbye: why is in the terminal's output.</div>
          <div className="crash-actions"><button id="crashes-clear" className="tool" onClick={() => { host.postMessage({ type: "clearCrashes" }); toggle(); }}>Clear</button></div>
        </div>
      )}
    </>
  );
}

interface ParamsState {
  groups: PendingGroup[];
  failure: string | null;
  result: ParamsResult | null;
}
const NO_PARAMS: ParamsState = { groups: [], failure: null, result: null };

const groupName = (g: PendingGroup) => `${g.scope ? `#${g.scope} ` : ""}${g.group || "(default group)"}`;

function ParamsResultView({ result }: { result: ParamsResult }) {
  const verb = result.op === "commit" ? "written" : "discarded";
  return (
    <div id="params-result" className="params-result">
      {result.error
        ? <div className="problem problem-error">{result.error}</div>
        : <div className="params-done">{result.done} change{result.done === 1 ? "" : "s"} {verb}</div>}
      {result.refused.map((r) => <div key={r} className="problem problem-error params-refused">{r}</div>)}
      {result.notes.map((n) => <div key={n} className="problem problem-warning params-note">{n}</div>)}
    </div>
  );
}

// Nothing is ticked by itself: a commit changes a file, a discard changes what runs
function ParamsPanel({ state, open, toggle }: { state: ParamsState; open: boolean; toggle: () => void }) {
  const { groups, failure, result } = state;
  const [ticked, setTicked] = useState<ReadonlySet<string>>(new Set());
  useEffect(() => {
    const there = new Set(groups.map(unitKey));
    setTicked((before) => ([...before].every((k) => there.has(k)) ? before : new Set([...before].filter((k) => there.has(k)))));
  }, [groups]);
  if (groups.length === 0 && !failure && !result) return null;

  const tick = (keys: string[], on: boolean) => setTicked((before) => {
    const next = new Set(before);
    for (const k of keys) {
      if (on) next.add(k);
      else next.delete(k);
    }
    return next;
  });
  const keys = groups.reduce((n, g) => n + g.lines.length, 0);
  const chosen = groups.filter((g) => ticked.has(unitKey(g)));
  const saved = chosen.filter((g) => g.persist);
  const units = (of: PendingGroup[]) => of.map(({ file, scope, group }) => ({ file, scope, group }));
  const files = [...new Set(groups.map((g) => g.file))];
  const warn = failure || groups.some((g) => g.conflict);
  return (
    <>
      <button id="params-button" className={`tool${warn ? " tool-warning" : ""}`} title="Changes that apply now and are not in the YAML files" onClick={toggle}>
        {failure ? "Unsaved params?" : `${keys} unsaved param${keys === 1 ? "" : "s"}`}
      </button>
      {open && (
        <div id="params-list" className="problem-list params-list">
          {failure && <div id="params-failure" className="problem problem-error">{failure}</div>}
          {files.map((file) => {
            const own = groups.filter((g) => g.file === file);
            const ownKeys = own.map(unitKey);
            const some = ownKeys.some((k) => ticked.has(k));
            const all = ownKeys.every((k) => ticked.has(k));
            return (
              <div key={file} className="params-file" data-file={file}>
                <label className="params-file-name">
                  <input type="checkbox" checked={all} ref={(el) => { if (el) el.indeterminate = some && !all; }} onChange={(e) => tick(ownKeys, e.target.checked)} />
                  config/{file}
                  {own[0].elsewhere && <span className="params-tag params-elsewhere">not read by this graph</span>}
                </label>
                {own.map((g) => (
                  <div key={unitKey(g)} className="params-group" data-group={`${file}${g.scope}@${g.group}`}>
                    <label className="params-group-name">
                      <input type="checkbox" checked={ticked.has(unitKey(g))} onChange={(e) => tick([unitKey(g)], e.target.checked)} />
                      {groupName(g)}
                      {!g.persist && <span className="params-tag params-never" title="PERSIST(never): applies while it runs, never written to the file">not saved</span>}
                      {g.conflict && <span className="params-tag params-conflict" title="Discard it, or set it again">file changed</span>}
                    </label>
                    {g.lines.map((l) => (
                      <div key={l.key} className="params-line">
                        <span className="params-key">{l.key}</span>
                        {l.now === null ? <span className="params-absent">(not in the file)</span> : <span className="params-old">{l.now}</span>}
                        <span className="params-arrow">→</span>
                        <span className="params-new">{l.value}</span>
                        {l.proposal && <span className="params-tag params-proposal" title="Proposed by an algorithm: takes effect when committed">proposal</span>}
                      </div>
                    ))}
                  </div>
                ))}
              </div>
            );
          })}
          {result && <ParamsResultView result={result} />}
          {groups.length > 0 && (
            <div className="crash-actions">
              <button id="params-commit" className="tool" disabled={saved.length === 0} title={saved.length === 0 ? "Tick the groups to write first" : "Write the ticked groups to their files"} onClick={() => host.postMessage({ type: "commitParams", units: units(saved) })}>Commit</button>
              <button id="params-discard" className="tool" disabled={chosen.length === 0} title={chosen.length === 0 ? "Tick the groups to drop first" : "Drop the ticked groups: what runs goes back to the files' values"} onClick={() => host.postMessage({ type: "discardParams", units: units(chosen) })}>Discard</button>
            </div>
          )}
        </div>
      )}
    </>
  );
}

function BudgetView({ budget }: { budget: ThreadBudget | null }) {
  if (!budget) return null;
  const over = budget.cores > 0 && budget.total > budget.cores;
  const title = budget.cores_declared ? "Threads of all boxes / cores: in the graph" : "Threads of all boxes / cores of this machine: the graph has no cores:";
  return <span id="budget" className={`budget${over ? " budget-over" : ""}`} title={title}>{budget.total} / {budget.cores || "?"} cores{budget.cores_declared ? "" : " (this machine)"}</span>;
}

interface TapControl {
  asked: ReadonlyMap<string, TapState>;
  refused: TapRefused[];
  press: (pid: number, kind: TapKind, target: string, which: TapSwitch, next: TapState) => void;
}
const TapContext = createContext<TapControl>({ asked: new Map(), refused: [], press: () => {} });

// The taps the file writes (§4.10): set before a run, each run starts with them
interface FileTaps { taps: FileTap[]; recording: string[] }
const FileTapContext = createContext<FileTaps>({ taps: [], recording: [] });

function FileTapSwitches({ kind, refName, box }: { kind: Exclude<FileTapKind, "key">; refName: string; box: string | null }) {
  const { taps, recording } = useContext(FileTapContext);
  const tap = taps.find((t) => t.kind === kind && t.ref === refName);
  const title = (which: TapSwitch) =>
    which === "publish" ? `Written in taps:: every run publishes it on /fw/tap/...`
      : box === null || recording.includes(box) ? "Written in taps:: every run records it"
      : `Written in taps:, and sets tap_record: true on box ${box}, which recording needs`;
  const one = (which: TapSwitch) => (
    <label className="tap-switch" title={title(which)}>
      <input type="checkbox" data-file-tap={`${refName}/${which}`} checked={tap?.[which] ?? false}
        onChange={(e) => host.postMessage({ type: "setFileTap", kind, ref: refName, which, on: e.target.checked })} />
      {which}
    </label>
  );
  return (
    <>
      <span className="tap-switches">{one("record")}{one("publish")}</span>
      {tap?.period && <div className="stat-note">every {tap.period}</div>}
    </>
  );
}

// Before a run: the switches write taps:, as the file is what the run starts with
function BlockFileTaps({ block }: { block: GraphBlock }) {
  const all = useContext(LiveContext);
  const { taps } = useContext(FileTapContext);
  if (blockLive(all, block.id, block.box)) return null;
  const declared = block.outputs.filter((o) => !o.unknown && o.role === "output").map((o) => o.name);
  const written = taps.filter((t) => t.kind === "output" && t.ref.startsWith(`${block.id}.`)).map((t) => t.ref.slice(block.id.length + 1));
  const outputs = [...declared, ...written.filter((p) => !declared.includes(p))];
  if (outputs.length === 0 && block.kind !== "tree") return null;
  return (
    <div id="details-taps" className="details-live">
      <div className="block-type">Taps: written in the file, every run starts with them</div>
      {block.kind === "tree" && (
        <div className="stat-row" data-file-stat="trace">
          <span className="details-key">trace</span> <FileTapSwitches kind="trace" refName={block.id} box={block.box} />
        </div>
      )}
      {outputs.map((port) => (
        <div className="stat-row" data-file-stat={`out.${port}`} key={port}>
          <span className="details-key">out</span> {port} <FileTapSwitches kind="output" refName={`${block.id}.${port}`} box={block.box} />
        </div>
      ))}
    </div>
  );
}

// Two switches, as a tap has: what runs changes, the file does not (write it in taps: to keep it)
// A behavior block's mark (§4.13 S6e E3): a root with two children
function TreeIcon() {
  return (
    <svg className="tree-icon" width="12" height="12" viewBox="0 0 12 12" aria-label="behavior tree">
      <rect x="4" y="0.5" width="4" height="3" rx="0.5" />
      <rect x="0.5" y="8.5" width="4" height="3" rx="0.5" />
      <rect x="7.5" y="8.5" width="4" height="3" rx="0.5" />
      <path d="M6 3.5 V6 M2.5 8.5 V6 H9.5 V8.5" fill="none" />
    </svg>
  );
}

function TapSwitches({ pid, kind, target }: { pid: number; kind: TapKind; target: string }) {
  const live = useContext(LiveContext);
  const { asked, refused, press } = useContext(TapContext);
  const state = asked.get(target) ?? tapOf(live, target);
  const why = (which: TapSwitch) => refused.find((r) => r.target === target && r.which === which)?.why;
  const one = (which: TapSwitch) => (
    <label className="tap-switch" title={why(which) ?? `Only while it runs: to keep it, write it in taps:`}>
      <input
        type="checkbox"
        data-tap={`${target}/${which}`}
        checked={state[which]}
        disabled={why(which) !== undefined}
        onChange={(e) => press(pid, kind, target, which, { ...state, [which]: e.target.checked })}
      />
      {which}
    </label>
  );
  const reasons = [...new Set([why("record"), why("publish")].filter((w): w is string => w !== undefined))];
  return (
    <>
      <span className="tap-switches">{one("record")}{one("publish")}</span>
      {reasons.map((r) => <div className="tap-refused" key={r}>{r}</div>)}
    </>
  );
}

function BlockNumbers({ block }: { block: GraphBlock }) {
  const all = useContext(LiveContext);
  const live = blockLive(all, block.id, block.box);
  if (!live) return null;
  const tree = all.get(block.box)?.now.stats.trees?.some((t) => t.block === block.id) ?? false;  // a behavior block
  const tappable = live.state === "active" || live.state === "inactive";
  const declared = block.outputs.filter((o) => !o.unknown && o.role === "output").map((o) => o.name);
  const outputs = [...declared, ...live.outputs.map((o) => o.port).filter((p) => !declared.includes(p))];
  const row = (port: string) => live.outputs.find((o) => o.port === port);
  return (
    <div id="details-live" className="details-live">
      {live.health && (
        <div id="details-health" className={`details-health health-text-${live.health.health}`}>
          {live.health.health}{live.health.message ? `: ${live.health.message}` : ""}{live.health.restarts > 0 ? ` (restarted ${live.health.restarts})` : ""}
          {live.health.sources.map((s) => <div key={s} className="block-type">{s}</div>)}
        </div>
      )}
      {tree && tappable && (
        <div className="stat-row" data-stat="trace">
          <span className="details-key">trace</span> <TapSwitches pid={live.pid} kind="trace" target={traceTapTarget(block.id)} />
        </div>
      )}
      {live.inputs.map((p) => (
        <div className="stat-row" data-stat={`in.${p.port}`} key={p.port}>
          <span className="details-key">in</span> {p.port} <span className="stat">{formatRate(p.rate)} · {p.count}</span>
          {p.note && <div className="stat-note">{p.note}</div>}
        </div>
      ))}
      {outputs.map((port) => {
        const o = row(port);
        return (
          <div className="stat-row" data-stat={`out.${port}`} key={port}>
            <span className="details-key">out</span> {port} {o && <span className="stat">{formatRate(o.rate)} · {o.count}</span>}
            {o?.note && <div className="stat-note">{o.note}</div>}
            {tappable && <TapSwitches pid={live.pid} kind="output" target={`${block.id}.${port}`} />}
          </div>
        );
      })}
      {live.handlers.map((h) => (
        <div className="stat-row" data-stat={`handler.${h.name}`} key={h.name}>
          <span className="details-key">fn</span> {h.name} <span className="stat">{formatRate(h.rate)} · {h.calls}</span>
          <div className="stat-note">mean {formatNs(h.meanNs)}, max {formatNs(h.maxNs)}{h.exceptions > 0 ? `, exceptions ${h.exceptions}` : ""}</div>
        </div>
      ))}
      {live.calls.map((c) => (
        <div className="stat-row" data-stat={`call.${c.port}`} key={c.port}>
          <span className="details-key">call</span> {c.port} <span className="stat">{c.ok} / {c.sent} ok</span>
          {c.failed + c.timeouts + c.unavailable > 0 && <div className="stat-note">failed {c.failed}, timeouts {c.timeouts}, unavailable {c.unavailable}</div>}
        </div>
      ))}
    </div>
  );
}

function ResourceDetails({ resource }: { resource: GraphResource }) {
  const r = resourceLive(useContext(LiveContext), resource.id);
  return (
    <div id="details" className="details">
      <div className="details-title">{resource.id} <span className="block-type">{resource.type}</span></div>
      {!r && <div className="block-type">Numbers show while its box runs</div>}
      {!r && (
        <div id="details-taps" className="details-live">
          <div className="stat-row"><span className="details-key">tap</span> <FileTapSwitches kind="resource" refName={resource.id} box={resource.box} /></div>
        </div>
      )}
      {r && (
        <div id="details-live" className="details-live">
          <div className="stat-row">reads {r.reads}, writes {r.writes}</div>
          {r.wait.count > 0 && <div className="stat-note">lock wait: mean {formatNs(r.wait.mean_ns)}, max {formatNs(r.wait.max_ns)}</div>}
          {r.hold.count > 0 && <div className="stat-note">held: mean {formatNs(r.hold.mean_ns)}, max {formatNs(r.hold.max_ns)}</div>}
          <div className="stat-row"><span className="details-key">tap</span> <TapSwitches pid={r.pid} kind="resource" target={resource.id} /></div>
        </div>
      )}
    </div>
  );
}

// What the block does once it is in error (§5): written in the file as the choice is made. A value fw check does not
// know stays shown, so the choice does not hide what the file says.
const ON_ERROR: [string, string][] = [["report", "report (default)"], ["stop_box", "stop_box"], ["restart", "restart"]];
function OnErrorChoice({ block }: { block: GraphBlock }) {
  const value = block.onError ?? "report";
  const options = ON_ERROR.some(([v]) => v === value) ? ON_ERROR : [...ON_ERROR, [value, `${value} (not known)`] as [string, string]];
  const send = (v: string, backoff: string | null) =>
    host.postMessage({ type: "setOnError", node: block.id, value: v as "report" | "restart" | "stop_box", backoff });
  const restartWhy = block.kind === "ros" ? "A ROS boundary block has nothing to rebuild" : "This block declares RESTART_PROCESS: only its box's process can be restarted";
  return (
    <div className="details-on-error">
      <label title="What happens once this block is in error; degraded does not set it off">
        <span className="details-key">on_error</span>{" "}
        <select id="details-on-error" className="details-select" value={value}
                onChange={(e) => e.target.value !== value && send(e.target.value, block.restartBackoff)}>
          {options.map(([v, text]) => (
            <option key={v} value={v} disabled={v === "restart" && !block.canRestart && value !== "restart"}
                    title={v === "restart" && !block.canRestart ? restartWhy : undefined}>{text}</option>
          ))}
        </select>
      </label>
      {value === "restart" && (
        <button id="details-backoff" className="details-link" title="How long to wait before each restart (restart_backoff)"
                onClick={() => send("restart", block.restartBackoff)}>
          after {block.restartBackoff ?? "?"}
        </button>
      )}
    </div>
  );
}

// An effector (§4.7): its watchdogs, its emergency input and whether it drives here; while it runs, its stops
function EffectorDetails({ block }: { block: GraphBlock }) {
  const e = useContext(LiveContext).get(block.box)?.now.stats.effectors?.find((x) => x.block === block.id);
  const emergency = block.handlers.filter((h) => h.emergency).flatMap((h) => h.triggers);
  const stops = e ? Object.entries(e.safe_stops).filter(([, n]) => n > 0).map(([why, n]) => `${why} ${n}`) : [];
  return (
    <div id="details-effector" className="details-live">
      <div className="stat-row">
        <span className="details-key">watchdog</span>{" "}
        {block.watchdogs.length === 0 ? "none" : block.watchdogs.map((w) => `${w.port} ${w.time === "0" ? "off" : w.time}`).join(", ")}
      </div>
      {emergency.length > 0 && <div className="stat-row"><span className="details-key">emergency</span> {emergency.join(", ")}</div>}
      {block.actuate !== null && <div className="stat-row"><span className="details-key">actuate</span> {String(block.actuate)}</div>}
      {e && (
        <>
          <div className="stat-row" id="details-effector-state">
            {e.drives ? (e.latched ? "latched by an emergency stop: commands wait for the next activate" : "drives") : "does not drive here (a replay or a job)"}
          </div>
          <div className="stat-note">safe stops: {stops.length === 0 ? "none" : stops.join(", ")} · watchdog trips {e.watchdog_trips} · not handled {e.suppressed}</div>
        </>
      )}
    </div>
  );
}

function Details({ block }: { block: GraphBlock }) {
  const list = (label: string, items: string[]) => (items.length > 0 ? <div><span className="details-key">{label}</span> {items.join(", ")}</div> : null);
  return (
    <div id="details" className="details">
      <div className="details-title">{block.label} <span className="block-type">{block.type}</span></div>
      <div className="details-options">
        {block.threads !== null && <span>THREADS {block.threads}</span>}
        {block.reentrant && <span> · reentrant</span>}
      </div>
      {block.kind !== "transport" && <OnErrorChoice block={block} />}
      {block.kind === "effector" && <EffectorDetails block={block} />}
      <BlockNumbers block={block} />
      <BlockFileTaps block={block} />
      {block.handlers.length === 0 && block.kind === "tree" && <div className="block-type">A behavior tree: double-click to open it</div>}
      {block.handlers.length === 0 && block.kind !== "tree" && <div className="block-type">{block.kind === "driver" ? "A driver: it has no handlers, it sends from its own thread" : "No handlers known: is it in the manifest?"}</div>}
      {block.handlers.map((h) => (
        <div className="details-handler" key={h.name}>
          <div className="details-name">{h.name} <span className="block-type">{h.kind}</span></div>
          {list("triggers", h.triggers)}
          {list("USES", h.uses.map((u) => (u.optional ? `${u.port} (optional)` : u.port)))}
          {list("EMITS", h.emits)}
          {list("CALLS", h.calls)}
          {list("resources", h.resources)}
        </div>
      ))}
    </div>
  );
}

const STATE_TEXT: Record<RunView["state"], string> = { idle: "", starting: "Starting…", running: "Running", stopping: "Stopping…" };

function RunButtons({ run }: { run: RunView }) {
  return (
    <>
      <span id="run-state" className={`run-state run-${run.state}`}>{STATE_TEXT[run.state]}</span>
      {run.external && <span id="run-external" className="run-note" title="Started with ros2 launch, not fw launch: stop it the way it was started">not started here</span>}
      {run.state === "running" && (
        <button id="open-live" className="tool" title="Watch this run in the fw viewer: its trees and taps as they come"
                onClick={() => host.postMessage({ type: "openLive" })}>Live</button>
      )}
      {run.canStop
        ? <button id="stop" className="tool" onClick={() => host.postMessage({ type: "stop" })}>Stop</button>
        : <button id="run" className="tool" disabled={!run.canRun} onClick={() => host.postMessage({ type: "run" })}>Run</button>}
    </>
  );
}


// By the mouse, not in a corner of the canvas: there it went under the toolbar, which a run makes wider. It opens
// toward the middle of the window, so that it is never cut by the window's edge.
function EdgeHint({ at, lines }: { at: { x: number; y: number }; lines: string[] }) {
  const left = at.x > window.innerWidth / 2;
  const up = at.y > window.innerHeight / 2;
  const GAP = 14;
  const style: CSSProperties = {
    left: left ? undefined : at.x + GAP,
    right: left ? window.innerWidth - at.x + GAP : undefined,
    top: up ? undefined : at.y + GAP,
    bottom: up ? window.innerHeight - at.y + GAP : undefined,
  };
  return <div id="edge-hint" className="edge-hint" style={style}>{lines.map((l, i) => <div key={i}>{l}</div>)}</div>;
}

function Canvas({ graph, routes, problems, budget, fitNonce, run, live, params, forgetParamsResult }: { params: ParamsState; forgetParamsResult: () => void; graph: GraphView; routes: Routes; problems: Problem[]; budget: ThreadBudget | null; fitNonce: number; run: RunView | null; live: Live }) {
  const index = useMemo(() => indexProblems(problems), [problems]);
  // As a string, so that the edges are only touched when one starts dropping, not with each second's numbers
  const droppingKey = graph.edges.filter((e) => { const l = edgeLive(graph, e, live); return l !== null && dropsOf(l) > 0; }).map((e) => e.id).join("\n");
  const dropping = useMemo(() => new Set(droppingKey ? droppingKey.split("\n") : []), [droppingKey]);
  const [nodes, setNodes, onNodesChange] = useNodesState<AnyNode>(toNodes(graph));
  const [edges, setEdges, onEdgesChange] = useEdgesState<Edge>(toEdges(graph, index, dropping, routes));
  const nodePress = useNodePress();
  const [held, setHeld] = useState<string | null>(null);
  const [selectedBoxes, setSelectedBoxes] = useState<Set<string>>(new Set());
  const [dropBox, setDropBox] = useState<string | null>(null);
  const [selectedGroups, setSelectedGroups] = useState<Set<string>>(new Set());
  const [dropGroup, setDropGroup] = useState<string | null>(null);
  const [overEdge, setOverEdge] = useState<string | null>(null);
  const [hintAt, setHintAt] = useState<{ x: number; y: number }>({ x: 0, y: 0 });  // the mouse, for the edge's hint
  const [openList, setOpenList] = useState<"problems" | "crashes" | "params" | null>(null);  // one at a time: they take the same place
  const [overNode, setOverNode] = useState<string | null>(null);
  const [overPort, setOverPort] = useState<EdgeFocus | null>(null);
  const [connecting, setConnecting] = useState(false);
  const [layoutError, setLayoutError] = useState<string | null>(null);
  const nodesRef = useRef(nodes);
  nodesRef.current = nodes;
  const flow = useReactFlow();
  const refit = useRef(false);
  const graphRef = useRef(graph);
  graphRef.current = graph;
  const lastFit = useRef(fitNonce);
  if (lastFit.current !== fitNonce) {
    lastFit.current = fitNonce;
    refit.current = true;
  }

  useEffect(() => {
    setNodes((previous) => keepState(previous, toNodes(graph)));
    setEdges((previous) => {
      const selected = new Set(previous.filter((e) => e.selected).map((e) => e.id));
      return toEdges(graph, index, dropping, routes).map((e) => (selected.has(e.id) ? { ...e, selected: true } : e));
    });
    if (refit.current) {
      refit.current = false;
      requestAnimationFrame(() => void flow.fitView(FIT));
    }
  }, [graph, routes, index, dropping, setNodes, setEdges, flow]);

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
    const timer = setTimeout(() => setHeld(null), 5000);
    return () => clearTimeout(timer);
  }, [held]);

  const isValidConnection = useCallback((c: Edge | Connection) => wireProblem(graphRef.current, c) === null, []);

  // The document changes, and the nodes and edges follow it; the canvas never removes anything by itself
  const onBeforeDelete: OnBeforeDelete<ShownNode, Edge> = async ({ nodes: gone, edges: goneEdges }) => {
    const nodeIds = new Set(gone.map((n) => n.id));
    host.postMessage({
      type: "remove",
      nodes: [...nodeIds].filter((n) => !isFrameId(n)),
      edges: goneEdges.flatMap((e) => (nodeIds.has(e.source) || nodeIds.has(e.target) ? [] : [e.data as { from: string; to: string }])),
      boxes: [...nodeIds].filter(isBoxId).map((n) => n.slice(BOX_ID.length)),
      groups: [...nodeIds].filter(isGroupId).map((n) => n.slice(GROUP_ID.length)),  // their blocks stay
    });
    return false;
  };

  const onDrop = (e: DragEvent) => {
    const data = e.dataTransfer.getData(PALETTE_DATA);
    if (!data) return;
    e.preventDefault();
    const at = flow.screenToFlowPosition({ x: e.clientX, y: e.clientY });
    host.postMessage({ type: "add", item: JSON.parse(data) as PaletteItem, box: boxAt(graph, nodes, at), x: at.x, y: at.y });
  };

  const frames = useMemo(() => toFrames(graph, nodes, budget, dropBox, selectedBoxes), [graph, nodes, budget, dropBox, selectedBoxes]);
  const groupFrames = useMemo(() => toGroupFrames(graph, nodes, dropGroup, selectedGroups), [graph, nodes, dropGroup, selectedGroups]);
  const shown = useMemo<ShownNode[]>(() => [...frames, ...groupFrames, ...nodes], [frames, groupFrames, nodes]);

  // The frames are worked out, not kept: what happens to one is what happens to the nodes in it
  const onShownChange = (changes: NodeChange<ShownNode>[]) => {
    for (const c of changes)  // a group's outline is only selected; its blocks are what moves (§4.3 groups)
      if (c.type === "select" && isGroupId(c.id))
        setSelectedGroups((old) => {
          if (old.has(c.id) === c.selected) return old;
          const next = new Set(old);
          if (c.selected) next.add(c.id);
          else next.delete(c.id);
          return next;
        });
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
        setNodes((old) => old.map((n) => (n.type !== "uri" && !moving.has(n.id) && boxOfNode(graph, n.id) === box
          ? { ...n, position: { x: n.position.x + dx, y: n.position.y + dy } } : n)));
      }
    }
  };

  // Where the mouse is decides; a frame being dragged moves what is in it and nothing changes box
  const dropTarget = (event: MouseEvent | TouchEvent, dragged: ShownNode[]): { box: string | null; ids: string[] } => {
    const ids = dragged.map((n) => n.id);
    if (ids.some(isFrameId) || !("clientX" in event)) return { box: null, ids };
    const at = flow.screenToFlowPosition({ x: event.clientX, y: event.clientY });
    const box = boxAt(graph, nodesRef.current, at, new Set(ids));
    return { box, ids: ids.filter((id) => graph.blocks.some((b) => b.id === id) || graph.resources.some((r) => r.id === id)) };
  };

  // A problem's place: what it names, selected and in view
  const go = (p: Problem) => {
    const items = problemItems(p);
    const nodeSet = new Set(items.nodes);
    const edgeSet = new Set(items.edges);
    const ends = graph.edges.filter((e) => edgeSet.has(e.id)).flatMap((e) => [e.source, e.target]);
    setNodes((old) => old.map((n) => ({ ...n, selected: nodeSet.has(n.id) })));
    setEdges((old) => old.map((e) => ({ ...e, selected: edgeSet.has(e.id) })));
    setSelectedBoxes(new Set([...nodeSet].filter(isBoxId)));
    const look = [...nodeSet, ...ends].map((id) => ({ id }));
    if (look.length > 0) requestAnimationFrame(() => void flow.fitView({ ...FIT, nodes: look, duration: 200 }));
  };

  const only = useMemo(() => {
    const on = nodes.filter((n) => n.selected);
    return on.length === 1 && selectedBoxes.size === 0 && selectedGroups.size === 0 ? on[0] : null;
  }, [nodes, selectedBoxes, selectedGroups]);
  const onlyGroup = selectedGroups.size === 1 && selectedBoxes.size === 0 && !nodes.some((n) => n.selected)
    ? graph.groups.find((g) => GROUP_ID + g.id === [...selectedGroups][0]) ?? null : null;
  const selectedBlocks = useMemo(() => nodes.filter((n) => n.selected && n.type === "block").map((n) => n.id), [nodes]);
  // The details wait out a double-click: the first click of one selects, and opening a file is not asking for details.
  // A block opens its tree or its source on one; a resource opens nothing, and waits for nothing.
  const detailsFor = useClickWait(only?.id ?? null, (id) => {
    const b = graph.blocks.find((x) => x.id === id);
    return b !== undefined && (b.kind === "tree" || !!b.source);
  });
  const onlyBlock = only !== null && only.id === detailsFor && only.type === "block" ? (only as BlockNode).data.block : null;
  const onlyResource = only !== null && only.id === detailsFor && only.type === "resource" ? (only as ResourceNode).data.resource : null;

  // A clicked line, and what the mouse is on or else what is selected; see focusOf. A node with no edges brings
  // nothing forward and dims nothing.
  const lit = useMemo(() => {
    if (connecting) return new Set<string>();
    const over: EdgeFocus | null = overPort ?? (overEdge ? { kind: "edge", id: overEdge } : overNode ? { kind: "node", id: overNode } : null);
    const focus = focusOf(over, nodes.filter((n) => n.selected).map((n) => n.id), edges.filter((e) => e.selected).map((e) => e.id));
    return edgesInFocus(graph.edges, focus);
  }, [graph, nodes, edges, overPort, overEdge, overNode, connecting]);
  const shownEdges = useMemo(() => withFocus(edges, lit), [edges, lit]);

  const edgeText = (() => {
    const e = graph.edges.find((x) => x.id === overEdge);
    if (!e) return null;
    const numbers = edgeLive(graph, e, live);
    const lines = [...(numbers ? [liveEdgeText(numbers)] : []), ...(e.crossesBoxes ? ["Crosses boxes: serialized"] : []), ...(index.edges.get(edgeKey(e.from, e.to))?.messages ?? [])];
    return lines.length > 0 ? lines : null;
  })();

  return (
    <GraphContext.Provider value={graph}>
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
        onConnect={(c) => host.postMessage({
          type: "connect",
          from: endpointText(c.source, c.sourceHandle),
          to: endpointText(c.target, c.targetHandle),
        })}
        onConnectStart={() => {
          setHeld(null);
          setConnecting(true);
        }}
        onConnectEnd={(_, state) => {
          setConnecting(false);
          if (state.isValid !== false || !state.toHandle || !state.fromHandle) return;
          const [src, dst] = state.fromHandle.type === "source" ? [state.fromHandle, state.toHandle] : [state.toHandle, state.fromHandle];
          setHeld(wireProblem(graphRef.current, { source: src.nodeId, sourceHandle: src.id, target: dst.nodeId, targetHandle: dst.id }));
        }}
        onNodeDrag={(event, _, dragged) => {
          const t = dropTarget(event as unknown as MouseEvent, dragged);
          const elsewhere = t.box !== null && t.ids.some((id) => boxOfNode(graph, id) !== t.box);
          setDropBox(elsewhere ? t.box : null);
          const at = "clientX" in event ? flow.screenToFlowPosition({ x: event.clientX, y: event.clientY }) : null;
          const g = at && !elsewhere && !t.ids.some(isFrameId) ? groupMoves(graph, nodesRef.current, at, t.ids) : null;
          setDropGroup(g?.group ?? null);
        }}
        onNodeDragStop={(event, _, dragged) => {
          setDropBox(null);
          const t = dropTarget(event as unknown as MouseEvent, dragged);
          // A frame carries what is in it; what is dragged itself, and is not a frame, is where it says
          const boxes = new Set(dragged.filter((n) => isBoxId(n.id)).map((n) => (n as BoxNode).data.box));
          const positions = nodesRef.current.filter((n) => dragged.some((d) => d.id === n.id) || (n.type !== "uri" && boxes.has(boxOfNode(graph, n.id) ?? "")));
          host.postMessage({ type: "moved", nodes: positions.map((n) => ({ id: n.id, x: n.position.x, y: n.position.y })) });
          setDropGroup(null);
          const going = t.box === null ? [] : t.ids.filter((id) => boxOfNode(graph, id) !== t.box);
          if (going.length > 0) return host.postMessage({ type: "moveToBox", nodes: going, box: t.box! });
          // In its box: dropped in a group's outline it joins it, out of its own it leaves it (§4.3 groups)
          if (boxes.size > 0 || !("clientX" in event)) return;
          const e = event as unknown as MouseEvent;
          const g = groupMoves(graph, nodesRef.current, flow.screenToFlowPosition({ x: e.clientX, y: e.clientY }), t.ids);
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
        fitViewOptions={FIT}
        minZoom={0.1}
      >
        <Background />
        <GlassControls />
        <Panel position="top-right" className="side">
          <div className="toolbar">
          {run && <RunButtons run={run} />}
          {run && <CrashList crashes={run.crashes} open={openList === "crashes"} toggle={() => setOpenList(openList === "crashes" ? null : "crashes")} />}
          <ParamsPanel state={params} open={openList === "params"} toggle={() => {
            forgetParamsResult();  // what the panel said about the last change ends with it
            if (openList !== "params") host.postMessage({ type: "refreshParams" });  // a file can have changed unseen: a conflict
            setOpenList(openList === "params" ? null : "params");
          }} />
          <BudgetView budget={budget} />
          <ProblemList problems={problems} go={go} open={openList === "problems"} toggle={() => setOpenList(openList === "problems" ? null : "problems")} />
          <button id="build" className="tool" title="Build this project's package (colcon build): its output is in Output, fw build"
                  onClick={() => host.postMessage({ type: "build" })}>Build</button>
          <button id="new-box" className="tool" onClick={() => host.postMessage({ type: "newBox" })}>New box</button>
          <button id="new-group" className="tool" disabled={selectedBlocks.length === 0}
                  title={selectedBlocks.length === 0 ? "Select the samplers and blocks of a control loop first" : "A control-loop group of the selected blocks: one after the other, once per period, on its own thread"}
                  onClick={() => host.postMessage({ type: "newGroup", nodes: selectedBlocks })}>New group</button>
          <button id="auto-layout" className="tool" title="Place every node again, ignoring where it is now" onClick={() => {
            setLayoutError(null);
            void autoLayout(graphRef.current, (id) => flow.getInternalNode(id), { margin: MARGIN, title: TITLE }).then((laid) => {
              refit.current = true;
              host.postMessage({ type: "autoLayout", nodes: laid.nodes, routes: laid.routes });
            }, (e: unknown) => setLayoutError(`Auto layout failed: ${String(e)}`));
          }}>Auto layout</button>
          {layoutError && <div className="banner banner-error" id="layout-error">{layoutError}</div>}
          </div>
          {onlyBlock && <Details block={onlyBlock} />}
          {onlyResource && <ResourceDetails resource={onlyResource} />}
          {onlyGroup && <GroupDetails group={onlyGroup} />}
        </Panel>
        <WireHint held={held} />
        {edgeText && <EdgeHint at={hintAt} lines={edgeText} />}
      </ReactFlow>
    </LiveContext.Provider>
    </OverPortContext.Provider>
    </ProblemContext.Provider>
    </SelectionContext.Provider>
    </GraphContext.Provider>
  );
}

function PaletteEntry({ item }: { item: PaletteItem }) {
  return (
    <div
      className="palette-item"
      draggable
      data-item={item.name}
      title={`Drag onto the canvas: ${item.section} ${item.name}`}
      onDragStart={(e) => {
        e.dataTransfer.setData(PALETTE_DATA, JSON.stringify(item));
        e.dataTransfer.effectAllowed = "copy";
      }}
    >
      {item.name}
    </div>
  );
}

function Palette({ items }: { items: PaletteItem[] }) {
  const groups = useMemo(() => {
    const out = new Map<string, Map<string, PaletteItem[]>>();
    for (const item of items) {
      const sections = out.get(item.group) ?? new Map<string, PaletteItem[]>();
      out.set(item.group, sections);
      sections.set(item.section, [...(sections.get(item.section) ?? []), item]);
    }
    return [...out];
  }, [items]);
  return (
    <div className="palette" id="palette">
      <button id="new-block" className="tool palette-new" title="Write a new block's source file: it shows here once it is built" onClick={() => host.postMessage({ type: "newBlock", at: canvasMiddle() })}>New block…</button>
      {groups.map(([group, sections]) => (
        <details key={group} open>
          <summary>{group}</summary>
          {[...sections].map(([section, list]) => (
            <div key={section}>
              <div className="palette-section">{section}</div>
              {list.map((item) => <PaletteEntry key={item.name} item={item} />)}
            </div>
          ))}
        </details>
      ))}
    </div>
  );
}

function App() {
  const [graph, setGraph] = useState<GraphView | null>(null);
  const [routes, setRoutes] = useState<Routes>({});
  const [parseError, setParseError] = useState<string | null>(null);
  const [status, setStatus] = useState<string | null>(null);
  const [palette, setPalette] = useState<{ items: PaletteItem[]; failure: string | null }>({ items: [], failure: null });
  const [editError, setEditError] = useState<string | null>(null);
  const [problems, setProblems] = useState<{ problems: Problem[]; budget: ThreadBudget | null }>({ problems: [], budget: null });
  const [fitNonce, setFitNonce] = useState(0);
  const [run, setRun] = useState<RunView | null>(null);
  const [live, setLive] = useState<Live>(NO_LIVE);
  const [asked, setAsked] = useState<ReadonlyMap<string, TapState>>(new Map());
  const [refused, setRefused] = useState<TapRefused[]>([]);
  const [fileTaps, setFileTaps] = useState<FileTaps>({ taps: [], recording: [] });
  const [params, setParams] = useState<ParamsState>(NO_PARAMS);
  const [renameNow, setRenameNow] = useState<string | null>(null);
  const renaming = useMemo(() => ({ node: renameNow, taken: () => setRenameNow(null) }), [renameNow]);
  const manifestSeen = useRef(false);
  useEffect(() => setAsked((old) => settleAsked(old, live)), [live]);
  const tapControl = useMemo<TapControl>(() => ({
    asked,
    refused,
    press: (pid, kind, target, which, next) => {
      setAsked((old) => new Map(old).set(target, next));
      host.postMessage({ type: "tap", pid, kind, target, which, ...next });
    },
  }), [asked, refused]);
  useEffect(() => {
    const probing = document.body.hasAttribute("data-probe");
    const onMessage = ({ data }: MessageEvent<ToWebview>) => {
      if (data.type === "graph") {
        if (data.graph) {
          setGraph(data.graph);
          setRoutes(data.routes);
        }
        setParseError(data.parseError);
      } else if (data.type === "status") {
        setStatus(data.message);
      } else if (data.type === "problems") {
        setProblems({ problems: data.problems, budget: data.budget });
      } else if (data.type === "palette") {
        setPalette({ items: data.items, failure: data.failure });
        // The first manifest gives the blocks all their ports: taller, so what fit before may not any more
        if (data.items.length > 0 && !manifestSeen.current) {
          manifestSeen.current = true;
          setFitNonce((n) => n + 1);
        }
      } else if (data.type === "editResult") {
        setEditError(data.error);
      } else if (data.type === "run") {
        setRun(data.run);
      } else if (data.type === "live") {
        setLive((old) => addSample(old, data.sample));
      } else if (data.type === "params") {
        setParams((before) => ({ ...before, groups: data.groups, failure: data.failure }));
      } else if (data.type === "paramsResult") {
        setParams((before) => ({ ...before, result: data.result }));
      } else if (data.type === "renameNow") {
        setRenameNow(data.node);
      } else if (data.type === "liveGone") {
        setLive((old) => removeBox(old, data.pid));
      } else if (data.type === "fileTaps") {
        setFileTaps({ taps: data.taps, recording: data.recording });
      } else if (data.type === "taps") {
        setRefused(data.refused);
        if (data.failed !== null) {
          const failed = data.failed;
          setAsked((old) => {
            const next = new Map(old);
            next.delete(failed);
            return next;
          });
        }
      } else if (data.type === "probe" && probing) {
        void answerProbe(data.probe).then((value) => host.postMessage({ type: "answer", id: data.id, value }));
      }
    };
    window.addEventListener("message", onMessage);
    host.postMessage({ type: "ready" });
    return () => window.removeEventListener("message", onMessage);
  }, []);
  return (
    <div className="page">
      {parseError && <div className="banner banner-error" id="parse-error">This text is not a graph yet, so the last good one is shown: {parseError}</div>}
      {status && <div className="banner" id="check-status">{status}</div>}
      {palette.failure && <div className="banner" id="manifest-status">{palette.failure}</div>}
      {editError && <div className="banner banner-error" id="edit-error">{editError}</div>}
      {run?.agentFailure && <div className="banner" id="agent-status">{run.agentFailure}</div>}
      {run?.failure && <div className="banner banner-error" id="run-failure">{run.failure}</div>}
      {run?.exit && <div className="banner banner-error" id="run-exit">{run.exit}: see its terminal</div>}
      {run?.stale && <div className="banner" id="run-stale">What is running is not this text: restart the graph to run it</div>}
      <div className="workspace">
        <Palette items={palette.items} />
        <div className="canvas">
          {graph && (
            <ReactFlowProvider>
              <TapContext.Provider value={tapControl}>
              <FileTapContext.Provider value={fileTaps}>
              <RenameContext.Provider value={renaming}>
                <Canvas graph={graph} routes={routes} problems={problems.problems} budget={problems.budget} fitNonce={fitNonce} run={run} live={live} params={params} forgetParamsResult={() => setParams((before) => ({ ...before, result: null }))} />
              </RenameContext.Provider>
              </FileTapContext.Provider>
              </TapContext.Provider>
            </ReactFlowProvider>
          )}
        </div>
      </div>
    </div>
  );
}

createRoot(document.getElementById("root")!).render(<App />);
