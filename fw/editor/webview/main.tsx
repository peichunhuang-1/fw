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
  useStore,
  useUpdateNodeInternals,
} from "@xyflow/react";
import type { Connection, Edge, InternalNode, Node, NodeChange, NodeProps, OnBeforeDelete } from "@xyflow/react";
import { createContext, useCallback, useContext, useEffect, useMemo, useRef, useState } from "react";
import type { CSSProperties, DragEvent, ReactNode } from "react";
import { createRoot } from "react-dom/client";
import { edgesInFocus, focusOf } from "../src/edge_focus";
import type { EdgeFocus } from "../src/edge_focus";
import { HARDWARE_HANDLE, WORLD_ID } from "../src/protocol";
import { bindable, bindProblem, hardwareProblem, missingAdapter } from "../src/sim_bind";
import type { FromWebview, GraphBlock, GraphGroup, GraphPort, GraphResource, GraphUri, GraphView, GraphWorld, PaletteItem, Problem, RunView, Target, TapKind, ThreadBudget, ToWebview, WorldLive } from "../src/protocol";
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
import { autoLayout, elkLayout } from "./elk_layout";
import { OrthoEdgeView } from "./ortho_edge";
import { keptRoute, routeAll } from "./ortho_route";
import type { Point, Rect as RouteRect, Wire } from "./ortho_route";
import { GlassControls } from "./glass_lens";
import { foldedInto, foldGroups, groupOnly, groupPins, isLoopId, loopGroup, LOOP_ID, placePins, unfoldIds, unfoldMoves } from "./group_view";
import type { Pin } from "./group_view";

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
type LoopNode = Node<{ block: GraphBlock }, "loop">;  // a group folded into one node (§4.3 groups)
type WorldNode = Node<{ world: GraphWorld }, "world">;  // the simulated world, under the sim target (plan isaac-sim D9)
type AnyNode = BlockNode | ResourceNode | UriNode | LoopNode | WorldNode;
type BoxFrame = { box: string; threads: number | null; empty: boolean; target: boolean };
type BoxNode = Node<BoxFrame, "box">;
// A control-loop group's outline (§4.3 groups): around its blocks, inside their box's frame
// pins: in the group's tab, the ports its folded node shows, on the outline's sides
type GroupFrame = { group: GraphGroup; box: string | null; target: boolean; pins: { inputs: Pin[]; outputs: Pin[] } | null };
const PIN_STEP = 22;
const PIN_H = 18;  // a pin's height: .group-pin
// In a group's tab the outline's sides carry pins: room for their lines to turn into the blocks' ports
const PIN_ROOM = 56;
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

// at: the block.port it stands for, when that is not node.port (a folded group's)
function PortCell({ node, port, side, tree = false, at }: { node: string; port: GraphPort | undefined; side: "in" | "out"; tree?: boolean; at?: string }) {
  const where = at ?? `${node}.${port?.name}`;
  const marks = useContext(ProblemContext).ports.get(where);
  const setOverPort = useContext(OverPortContext);
  if (!port) return <span className="port" />;
  const handle = side === "in"
    ? <Handle type="target" position={Position.Left} id={port.name} />
    : <Handle type="source" position={Position.Right} id={port.name} />;
  return (
    <span
      className={`port port-${side} port-${port.role}${port.unknown ? " port-unknown" : ""}${markClass(marks)}`}
      title={[portTitle(port, tree), ...(marks?.messages ?? [])].join("\n")}
      data-port={where}
      data-vscode-context={at ? portContext(at.slice(0, at.indexOf(".")), { ...port, name: at.slice(at.indexOf(".") + 1) }) : portContext(node, port)}
      onMouseEnter={() => setOverPort({ kind: "port", node, port: port.name, side })}
      onMouseLeave={() => setOverPort(null)}
    >
      {side === "in" && handle}
      {port.name}
      {side === "out" && handle}
    </span>
  );
}

// Where a block exists, on the block itself (plan isaac-sim D9): a click goes Both -> Real only -> Sim only -> Both and
// writes its targets:. Only in a graph with sim:, and not on a block only in the world (it has no kind to run as on the
// robot).
const TARGET_STATES: { targets: Target[] | null; label: string; title: string }[] = [
  { targets: null, label: "real+sim", title: "In both targets" },
  { targets: ["real"], label: "real", title: "Only on the robot (targets: [real])" },
  { targets: ["sim"], label: "sim", title: "Only in the world (targets: [sim])" },
];
function targetState(targets: Target[] | null): number {
  if (targets === null || (targets.includes("real") && targets.includes("sim"))) return 0;
  return targets.includes("real") ? 1 : targets.includes("sim") ? 2 : 0;
}
function TargetsToggle({ block }: { block: GraphBlock }) {
  // A click before the file came back goes on from the one sent, so that two quick clicks are two steps
  const [sent, setSent] = useState<{ from: string; state: number } | null>(null);
  const fileState = targetState(block.targets);
  const fromFile = JSON.stringify(block.targets);
  const now = sent !== null && sent.from === fromFile ? sent.state : fileState;
  const next = (now + 1) % TARGET_STATES.length;
  useEffect(() => {  // an edit refused leaves the file as it was: the chip shows the file again
    if (sent === null) return;
    const t = setTimeout(() => setSent(null), 1500);
    return () => clearTimeout(t);
  }, [sent]);
  // A block only in the world has no kind to run as on the robot: it stays in sim, and the chip says why
  if (!block.type)
    return <span className="targets-toggle targets-fixed" data-targets="sim" title="Only in the world: it is the world's own sensor, with no code to run on the robot">sim</span>;
  return (
    <button className={`targets-toggle nodrag targets-${now}`} data-targets={TARGET_STATES[now].label}
            title={`${TARGET_STATES[now].title}. Click: ${TARGET_STATES[next].title.toLowerCase()}`}
            onClick={(e) => {
              e.stopPropagation();
              setSent({ from: fromFile, state: next });
              host.postMessage({ type: "setTargets", node: block.id, targets: TARGET_STATES[next].targets });
            }}
            onDoubleClick={(e) => e.stopPropagation()}>
      {TARGET_STATES[now].label}
    </button>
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
  const target = useContext(TargetContext);
  const graph = useContext(GraphContext);
  // Under the other target it is not there: shown faint. Under sim, a block bound to the world is swapped for a bridge.
  const elsewhere = block.targets !== null && !block.targets.includes(target);
  const bound = target === "sim" && Object.keys(block.sim).length > 0;
  return (
    <div
      className={`block${block.kind ? ` block-kind-${block.kind}` : ""}${block.actuator ? " block-actuator" : ""}${block.missing ? " block-missing" : ""}${tree ? " block-tree" : ""}${root ? ` block-live block-live-${root.status}` : ""}${elsewhere ? " block-elsewhere" : ""}${bound ? " block-bound" : ""}${markClass(marks)}`}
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
          {bound && <span className="sim-mark" title="Under the sim target this block is a bridge to the world: its hardware is not opened">sim</span>}
        </div>
        <div className="block-type"><span className="block-type-text">{block.type || (Object.keys(block.sim).length > 0 ? "only in the world" : "?")}{block.missing && " · not in manifest"}
          {elsewhere && ` · not under ${target}`}</span>
          {graph?.world && (block.type || Object.keys(block.sim).length > 0) && <TargetsToggle block={block} />}</div>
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

// A group folded into one node: its period, how its cycles go while its box runs, and its blocks' ports that are free
// or reach outside it. Double-click: its own tab, with its blocks.
function LoopBlock({ id, data: { block } }: NodeProps<LoopNode>) {
  const update = useUpdateNodeInternals();
  const ports = [...block.inputs, ...block.outputs].map((p) => p.name).join();
  useEffect(() => update(id), [ports, id, update]);
  const graph = useContext(GraphContext);
  const group = graph?.groups.find((g) => g.id === loopGroup(id));
  const problems = useContext(ProblemContext);
  const all = (group?.blocks ?? []).flatMap((b) => { const m = problems.blocks.get(b); return m ? [m] : []; });
  const marks = all.length === 0 ? undefined : { errors: all.reduce((n, m) => n + m.errors, 0), warnings: all.reduce((n, m) => n + m.warnings, 0), messages: all.flatMap((m) => m.messages) };
  const live = useContext(LiveContext).get(block.box);
  const now = live?.now.stats.groups?.find((x) => x.name === loopGroup(id));
  const before = live?.before?.stats.groups?.find((x) => x.name === loopGroup(id));
  const warn = now !== undefined && before !== undefined && (now.late_starts > before.late_starts || now.overruns > before.overruns);
  const rows = Math.max(block.inputs.length, block.outputs.length);
  return (
    <div className={`block block-loop${warn ? " group-warn" : ""}${markClass(marks)}`} data-group={loopGroup(id)}
         title={`A control-loop group of ${group?.blocks.join(", ") ?? ""}: double-click to open it`}
         data-vscode-context={JSON.stringify({ webviewSection: "group", group: loopGroup(id), preventDefaultContextMenuItems: true })}
         onDoubleClick={() => host.postMessage({ type: "openGroup", group: loopGroup(id) })}>
      <Badge marks={marks} />
      <div className="block-head">
        <div className="block-title"><span className="block-name">{block.label}</span></div>
        <div className="block-type">group · {block.type} · {group?.blocks.length ?? 0} blocks</div>
        {now && now.start_delay.count > 0 && (
          <div className="group-live" title="How late its cycles start (p95), and cycles that took longer than the period">
            late {formatNs(now.start_delay.p95_ns)} · {now.overruns} over
          </div>
        )}
      </div>
      {Array.from({ length: rows }, (_, i) => (
        <div className="port-row" key={i}>
          <PortCell node={id} port={block.inputs[i]} side="in" at={block.inputs[i]?.name} />
          <PortCell node={id} port={block.outputs[i]} side="out" at={block.outputs[i]?.name} />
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

// The world a graph with sim: runs in: the robot's sensors and actuators. A block's output is bound to a sensor by a
// line into it, a device's written input to an actuator by a line out of it (plan isaac-sim D9).
function World({ id, data: { world } }: NodeProps<WorldNode>) {
  const target = useContext(TargetContext);
  if (world.none) return <NoRobot world={world} />;
  if (target === "real") return <RobotHardware world={world} />;
  return <WorldSim id={id} world={world} />;
}

// The robots root is not mounted in this container: said on the robot node, with what to do (plan isaac-sim D10)
function Unmounted({ world }: { world: GraphWorld }) {
  if (!world.unmounted) return null;
  return (
    <div id="robots-unmounted" className="world-unmounted tool-error"
         title="Each robot is a folder of the robots root, mounted read-only in the dev container; no folder is mounted by default">
      not mounted: {world.unmounted} is not in this container, so the robot's robot.yaml cannot be read{" "}
      <button id="set-robots-root" className="tool world-robot" onClick={() => host.postMessage({ type: "setRobotsRoot" })}>Set robots root…</button>
    </div>
  );
}

// The robot of the graph and where robots come from (plan isaac-sim D10): Add robot… (Change robot… once there is one),
// and the robots root, the host folder mounted at /robots, which a Rebuild Container changes
function RobotTools({ world }: { world: GraphWorld }) {
  return (
    <div className="world-tools">
      <button id="add-robot" className="tool world-robot" title="The robot this graph runs on: of the running world, the robots root, or a robot.yaml"
              onClick={() => host.postMessage({ type: "addRobot" })}>{world.none ? "Add robot…" : "Change robot…"}</button>
      <button id="robots-root" className="tool world-robot" data-root={world.rootHost ?? ""}
              title="The host folder of the robot repositories, mounted read-only at /robots in the dev container: click to change it (then Rebuild Container)"
              onClick={() => host.postMessage({ type: "setRobotsRoot" })}>robots root: {world.rootHost ?? "not set"}</button>
    </div>
  );
}

// The robot's hardware (plan isaac-sim D10): one port, the whole of it, for a FW_HARDWARE input; its entries listed
function HardwareRows({ world }: { world: GraphWorld }) {
  return (
    <>
      <Unmounted world={world} />
      <div className="port-row world-hardware" data-hardware={world.robotName ?? ""}
           title={world.robotName ? `robot://${world.robotName}/hardware: drag it to a block's FW_HARDWARE input` : "add the robot to robots: to use its hardware"}>
        <span className="port port-in">hardware</span>
        <span className="port port-out">{world.unmounted ? "not mounted" : world.hardware ? `${world.hardware.length} entr${world.hardware.length === 1 ? "y" : "ies"}` : ""}
          <Handle type="source" position={Position.Right} id={HARDWARE_HANDLE} /></span>
      </div>
      {(world.hardware ?? []).map((h) => (
        <div className="world-hardware-entry" key={h.name} data-hardware-entry={h.name} title={h.doc || h.name}>
          {h.name} <span className="world-kind">{h.value}{h.unit && h.unit !== "1" ? ` ${h.unit}` : ""}</span>
        </div>
      ))}
    </>
  );
}

// Under the real target: the robot, with its hardware only (its sensors and actuators are the hardware itself)
function RobotHardware({ world }: { world: GraphWorld }) {
  const update = useUpdateNodeInternals();
  useEffect(() => update(WORLD_ID), [world.hardware?.length, world.unmounted, update]);
  return (
    <div className="block world world-real" data-world={world.robot}>
      <div className="block-head">
        <div className="block-title"><span className="block-name">{world.robotName ?? "robot"}</span></div>
        <div className="block-type" title={world.robot}>{world.name ?? "?"}{world.robot ? ` · ${world.robot}` : " · named only"}</div>
        <RobotTools world={world} />
      </div>
      <HardwareRows world={world} />
    </div>
  );
}

// No robot chosen yet: the node says so, with Add robot…; the sim target has no world to run in until then
function NoRobot({ world }: { world: GraphWorld }) {
  return (
    <div className="block world world-none" data-world="">
      <div className="block-head">
        <div className="block-title"><span className="block-name">robot</span></div>
        <div className="block-type">no robot yet: the sim target needs one</div>
        <RobotTools world={world} />
      </div>
    </div>
  );
}

function WorldSim({ id, world }: { id: string; world: GraphWorld }) {
  const update = useUpdateNodeInternals();
  const names = (world.resources ?? []).map((r) => r.name).join() + `|${world.hardware?.length ?? 0}|${world.unmounted ?? ""}`;
  useEffect(() => update(id), [names, id, update]);
  const setOverPort = useContext(OverPortContext);
  const { live, failure, looking } = useContext(WorldLiveContext);
  const topic = (name: string) => live?.topics.find((t) => t.resource === name);
  const sameKind = (live?.instances ?? []).filter((i) => world.name !== null && i.robot === world.name);
  return (
    <div className={`block world${live ? (live.ok ? " world-ok" : " world-bad") : ""}`} data-world={world.robot}>
      <div className="block-head">
        <div className="block-title"><span className="block-name">{world.robotName ?? "world"}</span> <span className="sim-mark">sim</span></div>
        <div className="block-type" title={world.robot}>{world.name ?? (world.robot || "no robot")}{world.instance ? ` · ${world.instance}` : ""} · {world.mode}</div>
        <RobotTools world={world} />
        <div id="world-live" className="world-live">
          {failure ? <span className="tool-error">{failure}</span>
            : !live ? <span>{looking ? "looking for the running world…" : "the running world: not looked at yet"}</span>
            : !live.found ? <span title={live.where}>no world running ({live.where})</span>
            : <>
                <span title={live.where}>world {live.name || "?"} · {live.mode} · {live.clocks === 0 ? "/clock not moving" : `${Math.round(live.rate)}/s · ×${live.rtf.toFixed(2)}`}</span>
                {live.problem ? <div className="tool-error" id="world-problem">{live.problem}</div>
                  : <div id="world-drives">drives {live.instance}</div>}
              </>}
          <button id="probe-world" className="tool world-robot" disabled={looking} title="Look at the running world again (fw sim world)"
                  onClick={() => host.postMessage({ type: "probeWorld" })}>{looking ? "…" : "Look again"}</button>
        </div>
        {(sameKind.length > 1 || world.instance !== null) && (
          <div className="world-instance">
            <span className="details-key">instance</span>{" "}
            <select id="world-instance" value={world.instance ?? ""} title="Which of the world's robots of this kind the graph drives (sim: instance:)"
                    onChange={(e) => host.postMessage({ type: "setInstance", instance: e.target.value || null })}>
              <option value="">the only one</option>
              {[...new Set([...(world.instance ? [world.instance] : []), ...sameKind.map((i) => i.ns)])].map((ns) => <option key={ns} value={ns}>{ns}</option>)}
            </select>
          </div>
        )}
      </div>
      <HardwareRows world={world} />
      {world.resources === null && <div className="world-note">What the robot offers shows once fw check has read its robot.yaml</div>}
      {(world.resources ?? []).map((r) => (
        <div className={`port-row world-row world-${r.actuator ? "actuator" : "sensor"}`} key={r.name} data-resource={r.name}
             title={`${r.name}: ${r.actuator ? "an actuator, written by a device's input" : "a sensor, sent by a block's output"} (${r.kind}, ${r.type})`}
             onMouseEnter={() => setOverPort(null)}>
          <span className="port port-in">
            {r.actuator
              ? <Handle type="source" position={Position.Left} id={r.name} />
              : <Handle type="target" position={Position.Left} id={r.name} />}
            {r.actuator ? "← " : ""}{r.name}
            {topic(r.name) && <span className={`world-topic ${topic(r.name)!.peers > 0 ? "world-up" : "world-down"}`}
              title={`${topic(r.name)!.topic}: ${topic(r.name)!.peers > 0 ? (r.actuator ? "the world subscribes" : "the world publishes") : (r.actuator ? "the world does not subscribe" : "the world does not publish")}`}>
              {topic(r.name)!.peers > 0 ? " ●" : " ○"}</span>}
          </span>
          <span className="world-kind">{r.kind}</span>
        </div>
      ))}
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
// Where the pins of a side go, down from the outline's top: each at its port's height, as the canvas measured it
const PIN_TOP = GROUP_TITLE + 8 + PIN_H / 2;
const PIN_ROOM_BELOW = 16;  // below the last pin (the +), so that the lines into the lowest ports have room to turn
function pinTops(lookup: Map<string, InternalNode>, frameTop: number, pins: Pin[], side: "in" | "out"): number[] {
  const wanted = pins.map((p) => {
    const dot = p.port.name.indexOf(".");
    const n = lookup.get(p.port.name.slice(0, dot));
    const h = n?.internals.handleBounds?.[side === "in" ? "target" : "source"]?.find((x) => x.id === p.port.name.slice(dot + 1));
    return n && h ? Math.round(n.internals.positionAbsolute.y + h.y + h.height / 2 - frameTop) : null;
  });
  return placePins(wanted, PIN_TOP, PIN_STEP);
}
// How tall the outline must be for its pins, the + of each side included; the outline's top is where groupRects puts it
function pinNeed(lookup: Map<string, InternalNode>, members: string[], pins: { inputs: Pin[]; outputs: Pin[] } | null): number {
  if (!pins) return 0;
  const ys = members.flatMap((m) => { const n = lookup.get(m); return n ? [n.internals.positionAbsolute.y] : []; });
  if (ys.length === 0) return 0;
  const top = Math.min(...ys) - GROUP_MARGIN - GROUP_TITLE;
  const last = (side: "in" | "out") => Math.max(PIN_TOP, ...pinTops(lookup, top, side === "in" ? pins.inputs : pins.outputs, side).map((t) => t + PIN_STEP));
  return Math.max(last("in"), last("out")) + PIN_H / 2 + PIN_ROOM_BELOW;
}

// A side of the outline in a group's tab: a pin for each port its node shows, and one more to wire a port to.
// Inputs come in on the left, outputs go out on the right.
function PinSide({ id, pins, side }: { id: string; pins: Pin[]; side: "in" | "out" }) {
  // Each pin at the height of its port, as the canvas measured it: when the blocks move, by hand or by Auto layout, the
  // pins slide along the side with them, and change places when their ports do
  const heights = useStore(useCallback((s) => {
    const frame = s.nodeLookup.get(id);
    return frame ? pinTops(s.nodeLookup, frame.internals.positionAbsolute.y, pins, side).join() : "";
  }, [id, pins, side]));
  const tops = heights === "" ? placePins(pins.map(() => null), PIN_TOP, PIN_STEP) : heights.split(",").map(Number);
  const add = Math.max(PIN_TOP, ...tops.map((t) => t + PIN_STEP));
  const update = useUpdateNodeInternals();
  const key = pins.map((p) => p.port.name).join() + "|" + tops.join();
  useEffect(() => update(id), [key, id, update]);
  const handle = (name: string) => side === "in"
    ? <Handle type="source" position={Position.Right} id={`in:${name}`} />
    : <Handle type="target" position={Position.Left} id={`out:${name}`} />;
  return (
    <>
      {pins.map((p, i) => (
        <div key={p.port.name} className={`group-pin group-pin-${side}${p.locked ? " group-pin-locked" : ""}`} style={{ top: tops[i] - PIN_H / 2 }}
             data-pin={p.port.name} title={p.locked ? `${p.port.name}: a line joins it to outside the group` : `${p.port.name}: shown on the group's node; delete its line to hide it`}>
          <span className="group-pin-name">{p.port.name}</span>
          {handle(p.port.name)}
        </div>
      ))}
      <div className={`group-pin group-pin-${side} group-pin-add`} style={{ top: add - PIN_H / 2 }} data-pin-add={side}
           title={side === "in" ? "Wire a block's input here to show it on the group's node" : "Wire a block's output here to show it on the group's node"}>
        <span className="group-pin-name">+</span>
        {handle("+")}
      </div>
    </>
  );
}

function Group({ id, data }: NodeProps<GroupNode>) {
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
      {data.pins && <PinSide id={id} pins={data.pins.inputs} side="in" />}
      {data.pins && <PinSide id={id} pins={data.pins.outputs} side="out" />}
    </div>
  );
}

// A pin's line, from the outline's side to its port: deleting it hides the port, but not one joined to outside
const PIN_EDGE = "pin:";
const isPinEdge = (id: string) => id.startsWith(PIN_EDGE);
function toPinEdges(group: string, pins: { inputs: Pin[]; outputs: Pin[] }): Edge[] {
  const at = (name: string) => [name.slice(0, name.indexOf(".")), name.slice(name.indexOf(".") + 1)];
  const edge = (p: Pin, out: boolean): Edge => {
    const [block, port] = at(p.port.name);
    return {
      id: PIN_EDGE + p.port.name, type: "ortho", className: `edge-pin${p.locked ? " edge-pin-locked" : ""}`, deletable: !p.locked,
      ...(out ? { source: block, sourceHandle: port, target: GROUP_ID + group, targetHandle: `out:${p.port.name}` }
        : { source: GROUP_ID + group, sourceHandle: `in:${p.port.name}`, target: block, targetHandle: port }),
      data: { port: p.port.name },
    };
  };
  return [...pins.inputs.map((p) => edge(p, false)), ...pins.outputs.map((p) => edge(p, true))];
}

function GroupDetails({ group }: { group: GraphGroup }) {
  // In the graph's tab its blocks are folded into its node: its box is the node's
  const box = useContext(GraphContext)?.blocks.find((b) => b.id === group.blocks[0] || b.id === LOOP_ID + group.id)?.box ?? "";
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
      <div className="stat-note">Blocks: {group.blocks.join(", ")}. Drag a block onto the group's node to add it; double-click the node for its blocks, where a block's details take it out.</div>
      {!live && <div className="block-type">Numbers show while its box runs</div>}
      {live && (
        <div id="details-live" className="details-live">
          <div className="stat-row">{live.cycles} cycles, {live.skipped} periods missed, {live.aborted} cut short</div>
          {live.start_delay.count > 0 && <div className="stat-note">late start: p95 {formatNs(live.start_delay.p95_ns)}, max {formatNs(live.start_delay.max_ns)} ({live.late_starts} past jitter_warn)</div>}
          {live.cycle_time.count > 0 && <div className="stat-note">cycle: mean {formatNs(live.cycle_time.mean_ns)}, max {formatNs(live.cycle_time.max_ns)} ({live.overruns} over the period)</div>}
          {!!live.longest_gap_ns && <div className="stat-note" title="From one cycle's start to the next, pauses that skipped periods included; an actuator's WATCHDOG on a member stops it when this exceeds its time">longest gap between cycles: {formatNs(live.longest_gap_ns)}</div>}
        </div>
      )}
      <button id="remove-group" className="tool" title="Its blocks stay" onClick={() => host.postMessage({ type: "remove", nodes: [], edges: [], boxes: [], groups: [group.id] })}>Remove group</button>
    </div>
  );
}

const nodeTypes = { block: Block, loop: LoopBlock, resource: Resource, uri: Uri, box: Box, group: Group, world: World };
const edgeTypes = { ortho: OrthoEdgeView };

// The robot's node is in every graph, its robot chosen or not. group: in a group's tab it is not drawn: what joins its
// blocks to it goes out through the pins.
function toNodes(graph: GraphView, target: Target, group: string | null): AnyNode[] {
  return [
    ...graph.uris.map((u): UriNode => ({ id: u.id, type: "uri", position: { x: u.x, y: u.y }, data: { uri: u } })),
    ...graph.resources.map((r): ResourceNode => ({ id: r.id, type: "resource", position: { x: r.x, y: r.y }, data: { resource: r } })),
    ...graph.blocks.map((b): BlockNode | LoopNode => (b.kind === "loop"
      ? { id: b.id, type: "loop", position: { x: b.x, y: b.y }, data: { block: b } }
      : { id: b.id, type: "block", position: { x: b.x, y: b.y }, data: { block: b } })),
    // last: the graph's own nodes come first in the page
    ...(group === null
      ? [{ id: WORLD_ID, type: "world", position: { x: graph.world.x, y: graph.world.y }, data: { world: graph.world }, deletable: false } as WorldNode] : []),
  ];
}

function boxOfNode(graph: GraphView, id: string): string | null {
  return graph.blocks.find((b) => b.id === id)?.box ?? graph.resources.find((r) => r.id === id)?.box ?? null;
}

type Rect = { x: number; y: number; width: number; height: number };

// The frame of a box is what is in it, with a margin and its title; the file and the layout hold no place for it. A box
// with nothing in it sits below the others.
// side: how far a group's outline is from its blocks at the left and the right. lines: by box, the lines from one of its
// nodes to another: the frame holds them too, so that a line going round its blocks is not drawn on the frame.
function boxRects(graph: GraphView, nodes: AnyNode[], leaveOut: Set<string> = new Set(), side = GROUP_MARGIN, pinHeight = 0,
                  lines: Map<string, Point[][]> = new Map()): Map<string, Rect | null> {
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
    out.set(box, { x: left - MARGIN, y: top - MARGIN - TITLE, width: right - left + 2 * MARGIN, height: bottom - top + 2 * MARGIN + TITLE });
  }
  return out;
}

function toFrames(graph: GraphView, nodes: AnyNode[], budget: ThreadBudget | null, target: string | null, selected: Set<string>, side = GROUP_MARGIN, pinHeight = 0,
                  lines: Map<string, Point[][]> = new Map()): BoxNode[] {
  const rects = boxRects(graph, nodes, new Set(), side, pinHeight, lines);
  // An empty box goes below what is placed, the robot node too: in a new graph both would be at the corner
  const world = nodes.find((n) => n.type === "world");
  const placed = [...[...rects.values()].filter((r): r is Rect => r !== null),
    ...(world ? [{ x: world.position.x, y: world.position.y, width: world.measured?.width ?? 190, height: world.measured?.height ?? 120 }] : [])];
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
// pinHeight: in a group's tab, how tall its pins make it (pinNeed): the outline holds them, with room below the last
function groupRects(graph: GraphView, nodes: AnyNode[], leaveOut: Set<string> = new Set(), side = GROUP_MARGIN, pinHeight = 0): Map<string, Rect | null> {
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

function toGroupFrames(graph: GraphView, nodes: AnyNode[], target: string | null, selected: Set<string>, pins: { inputs: Pin[]; outputs: Pin[] } | null = null, pinHeight = 0): GroupNode[] {
  const frames: GroupNode[] = [];
  for (const [id, r] of groupRects(graph, nodes, new Set(), pins ? PIN_ROOM : GROUP_MARGIN, pinHeight)) {
    if (!r) continue;
    const group = graph.groups.find((g) => g.id === id)!;
    frames.push({
      id: GROUP_ID + id,
      type: "group",
      position: { x: r.x, y: r.y },
      width: r.width,
      height: r.height,
      zIndex: -1,
      dragHandle: ".group-head",  // as a box's: its title carries its blocks
      connectable: false,
      selected: selected.has(GROUP_ID + id),
      data: { group, box: graph.blocks.find((b) => b.id === group.blocks[0])?.box ?? null, target: target === id, pins },
    });
  }
  return frames;
}

// What a drag changes of the groups, as with boxes: the blocks dropped on a group's node go in it; dropped anywhere
// else they only move. A block leaves its group from its details, in the group's tab.
function groupMoves(graph: GraphView, nodes: AnyNode[], at: { x: number; y: number }, dragged: string[]): { nodes: string[]; group: string } | null {
  const under = nodes.find((n) => n.type === "loop" && !dragged.includes(n.id) && at.x >= n.position.x && at.x <= n.position.x + (n.measured?.width ?? 180)
    && at.y >= n.position.y && at.y <= n.position.y + (n.measured?.height ?? 80));
  if (!under) return null;
  const group = loopGroup(under.id);
  const going = dragged.filter((id) => !isLoopId(id) && graph.blocks.some((b) => b.id === id) && !graph.groups.some((g) => g.id === group && g.blocks.includes(id)));
  return going.length > 0 ? { nodes: going, group } : null;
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

// Under the sim target, each binding of a block's port to the world (its sim:) as a line to the world node: from an
// output into its sensor, from an actuator to the written input. A folded group's block is bound through its node's pin.
export const SIM_EDGE = "sim:";
function toBindingEdges(full: GraphView, graph: GraphView, target: Target): Edge[] {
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
        id: `${SIM_EDGE}${b.id}.${port}`, type: "ortho", className: "edge-sim",
        ...(input ? { source: WORLD_ID, sourceHandle: res, target: node.id, targetHandle: handle }
                  : { source: node.id, sourceHandle: handle, target: WORLD_ID, targetHandle: res }),
        data: { bind: { node: b.id, port } },
      });
    }
  }
  return out;
}

function sameRoutes(a: Record<string, Point[]>, b: Record<string, Point[]>): boolean {
  const ka = Object.keys(a);
  if (ka.length !== Object.keys(b).length) return false;
  return ka.every((k) => {
    const p = a[k], q = b[k];
    return q !== undefined && p.length === q.length && p.every((pt, i) => pt.x === q[i].x && pt.y === q[i].y);
  });
}

// The edges with the lines worked out for them (routeAll); one with none keeps the layout's
function withRoutes(edges: Edge[], auto: Record<string, Point[]>): Edge[] {
  return edges.map((e) => {
    const line = auto[e.id];
    return line ? { ...e, data: { ...e.data, route: line.map((p): [number, number] => [p.x, p.y]) } } : e;
  });
}

// Where React Flow puts an edge's end at a handle: the middle of its outer side
function handleEnd(n: InternalNode | undefined, type: "source" | "target", handle: string | null | undefined): Point | null {
  const all = n?.internals.handleBounds?.[type];
  if (!n || !all || all.length === 0) return null;
  const h = handle ? all.find((x) => x.id === handle) : all[0];
  if (!h) return null;
  const p = n.internals.positionAbsolute;
  const dx = h.position === Position.Right ? h.width : h.position === Position.Left ? 0 : h.width / 2;
  return { x: p.x + h.x + dx, y: p.y + h.y + h.height / 2 };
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
  if (c.source === WORLD_ID && c.sourceHandle === HARDWARE_HANDLE)  // the robot's hardware (plan isaac-sim D10)
    return c.targetHandle ? hardwareProblem(graph, c.target, c.targetHandle, true) : null;
  if (c.source !== WORLD_ID && c.target !== WORLD_ID && c.targetHandle) {
    const p = hardwareProblem(graph, c.target, c.targetHandle, false);
    if (p) return p;
  }
  if (c.source === WORLD_ID || c.target === WORLD_ID) {
    if (c.source === c.target) return "the world is not bound to itself";
    const [node, port, res] = c.source === WORLD_ID ? [c.target, c.targetHandle, c.sourceHandle] : [c.source, c.sourceHandle, c.targetHandle];
    return port && res ? bindProblem(graph, node, port, res) : null;
  }
  const from = outType(graph, c.source, c.sourceHandle ?? null);
  const to = graph.blocks.find((x) => x.id === c.target)?.inputs.find((p) => p.name === c.targetHandle);
  if (!from?.type || !to?.type || from.generic || to.generic || from.type === to.type) return null;
  const fromName = c.sourceHandle ? `${c.source}.${c.sourceHandle}` : c.source;
  return `${fromName} is ${from.type}, ${c.target}.${c.targetHandle} is ${to.type}`;
}

// A refused wire, held for a while under the canvas; a binding refused for a missing TypeAdapter offers to write it
type Held = { text: string; adapter: { portType: string; msg: string } | null };
function heldOf(graph: GraphView, c: { source: string; sourceHandle: string | null; target: string; targetHandle: string | null }): Held | null {
  const text = wireProblem(graph, c);
  if (text === null) return null;
  const world = (c.source === WORLD_ID || c.target === WORLD_ID) && c.sourceHandle !== HARDWARE_HANDLE;
  const [node, port, res] = c.source === WORLD_ID ? [c.target, c.targetHandle, c.sourceHandle] : [c.source, c.sourceHandle, c.targetHandle];
  return { text, adapter: world && port && res ? missingAdapter(graph, node, port, res) : null };
}

function endpointText(node: string, handle: string | null | undefined): string {
  if (isLoopId(node) && handle) return handle;  // a folded group's port is its block's
  return handle ? `${node}.${handle}` : node;
}

const GraphContext = createContext<GraphView | null>(null);
const TargetContext = createContext<Target>("real");
type WorldLiveState = { live: WorldLive | null; failure: string | null; looking: boolean };
const WorldLiveContext = createContext<WorldLiveState>({ live: null, failure: null, looking: false });  // what the canvas shows: the robot, or the simulated world
const SelectionContext = createContext<string[]>([]);  // the selected blocks
const FIT = { maxZoom: 1 };
const FIT_GROUP = { maxZoom: 1, padding: 0.25 };  // a group's tab: its pins' names are outside its outline

// Live while the wire is over a port it does not fit
function WireHint({ held, done }: { held: Held | null; done: () => void }) {
  const graph = useContext(GraphContext);
  const c = useConnection();
  let text = held?.text ?? null;
  const adapter = c.inProgress ? null : held?.adapter ?? null;
  if (c.inProgress && graph && c.toHandle) {
    // Dragged from an input, the wire runs the other way
    const [src, dst] = c.fromHandle?.type === "source" ? [c.fromHandle, c.toHandle] : [c.toHandle, c.fromHandle];
    text = dst && src ? wireProblem(graph, { source: src.nodeId, sourceHandle: src.id, target: dst.nodeId, targetHandle: dst.id }) : null;
  } else if (c.inProgress) {
    text = null;
  }
  if (!text) return null;
  return (
    <Panel position="bottom-center">
      <div className="wire-hint" id="wire-hint">
        {text}
        {adapter && (
          <button id="write-adapter" className="tool" title={`fw scaffold ${adapter.portType} --kind adapter --to ${adapter.msg}`}
                  onClick={() => { host.postMessage({ type: "writeAdapter", portType: adapter.portType, msg: adapter.msg }); done(); }}>
            Write a TypeAdapter…
          </button>
        )}
      </div>
    </Panel>
  );
}

// What the whole of a problem points at, for its row in the list
function problemItems(p: Problem): { nodes: string[]; edges: string[] } {
  return {
    nodes: [...p.blocks, ...p.resources, ...p.boxes.map((b) => BOX_ID + b), ...p.ports.map((x) => x.slice(0, x.indexOf(".")))],
    edges: p.edges.map((e) => `${e.from} -> ${e.to}`),
  };
}

// The toolbar has two kinds of thing. Its buttons do something (Run, Build, ...); a notice tells that something is so
// (crashes, unsaved params, problems) and opens its list. A notice is round, coloured by how bad it is and has an icon,
// so that it does not read as a button; it is there while what it tells is so, and only then. The icon is the style's
// (::before), so that the notice's text is what it says.
type NoticeLevel = "error" | "warning" | "info";
function Notice({ id, level, title, onClick, children }: { id: string; level: NoticeLevel; title?: string; onClick: () => void; children: ReactNode }) {
  return (
    <button id={id} className={`notice notice-${level}`} title={title} onClick={onClick}>
      {children}
    </button>
  );
}

function ProblemList({ problems, go, open, toggle }: { problems: Problem[]; go: (p: Problem) => void; open: boolean; toggle: () => void }) {
  const shown = problems.filter((p) => p.severity !== "info");
  if (shown.length === 0) return null;
  const errors = shown.filter((p) => p.severity === "error").length;
  const warnings = shown.length - errors;
  const parts = [errors > 0 && `${errors} error${errors === 1 ? "" : "s"}`, warnings > 0 && `${warnings} warning${warnings === 1 ? "" : "s"}`].filter(Boolean);
  return (
    <>
      <Notice id="problems-button" level={errors > 0 ? "error" : "warning"} onClick={toggle}>{parts.join(", ")}</Notice>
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
      <Notice id="crashes-button" level="error" onClick={toggle}>{crashes.length} crash{crashes.length === 1 ? "" : "es"}</Notice>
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

// What the last Commit or Discard did, under the notices: it is not a notice (nothing stays so), and not a button. Done
// with nothing more to say, it goes by itself; an error, a refusal or a note stays until its \u00D7.
const OUTCOME_MS = 4000;
const outcomeStays = (r: ParamsResult) => r.error !== null || r.refused.length > 0 || r.notes.length > 0;
function ParamsOutcome({ result, forget }: { result: ParamsResult | null; forget: () => void }) {
  useEffect(() => {
    if (!result || outcomeStays(result)) return;
    const t = setTimeout(forget, OUTCOME_MS);
    return () => clearTimeout(t);
  }, [result]);
  if (!result) return null;
  const verb = result.op === "commit" ? "written" : "discarded";
  const stays = outcomeStays(result);
  return (
    <div id="params-result" className={`params-result${stays ? "" : " params-result-going"}`}>
      <div className="params-result-head">
        {result.error
          ? <span className="params-result-error">{result.error}</span>
          : <span className="params-done">{result.done} change{result.done === 1 ? "" : "s"} {verb}</span>}
        {stays && <button id="params-result-close" className="params-result-close" title="Close" onClick={forget}>{"\u00D7"}</button>}
      </div>
      {result.refused.map((r) => <div key={r} className="problem problem-error params-refused">{r}</div>)}
      {result.notes.map((n) => <div key={n} className="problem problem-warning params-note">{n}</div>)}
    </div>
  );
}

// Nothing is ticked by itself: a commit changes a file, a discard changes what runs
function ParamsPanel({ state, open, toggle }: { state: ParamsState; open: boolean; toggle: () => void }) {
  const { groups, failure } = state;
  const [ticked, setTicked] = useState<ReadonlySet<string>>(new Set());
  useEffect(() => {
    const there = new Set(groups.map(unitKey));
    setTicked((before) => ([...before].every((k) => there.has(k)) ? before : new Set([...before].filter((k) => there.has(k)))));
  }, [groups]);
  if (groups.length === 0 && !failure) return null;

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
      <Notice id="params-button" level={warn ? "warning" : "info"} title="Changes that apply now and are not in the YAML files" onClick={toggle}>
        {failure ? "Unsaved params?" : `${keys} unsaved param${keys === 1 ? "" : "s"}`}
      </Notice>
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

// A resource's options (§4.4), each with Change…: the host asks for it as the option needs. A fw::File (plugin:) has its
// own, a typed resource the sharing and storing ones; max_retained_tiles only shows once policy is versioned.
const RESOURCE_OPTIONS = ["policy", "max_retained_tiles", "store", "create_if_missing", "backup_on_open", "keep"];
const FILE_OPTIONS = ["create_if_missing", "backup_on_open", "keep", "after_crash"];
const OPTION_EMPTY: Record<string, string> = { policy: "writer_pref", create_if_missing: "false", backup_on_open: "false", after_crash: "use_as_is" };
function ResourceOptions({ resource }: { resource: GraphResource }) {
  const options = resource.options ?? {};
  const keys = (resource.type === "fw/File" ? FILE_OPTIONS : RESOURCE_OPTIONS)
    .filter((k) => k !== "max_retained_tiles" || options.policy === "versioned" || options[k] !== undefined);
  return (
    <div id="details-options" className="details-live">
      {keys.map((k) => (
        <div className="stat-row" key={k}>
          <span className="details-key">{k}</span>{" "}
          {options[k] ?? <span className="stat-note">{OPTION_EMPTY[k] ?? "not written"}</span>}{" "}
          <button className="tool details-change" data-resource-option={k}
                  onClick={() => host.postMessage({ type: "setResourceOption", resource: resource.id, key: k })}>Change…</button>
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
      <ResourceOptions resource={resource} />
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

// An actuator (§4.7): its watchdogs and its emergency input; while it runs, its stops
function ActuatorDetails({ block }: { block: GraphBlock }) {
  const e = useContext(LiveContext).get(block.box)?.now.stats.actuators?.find((x) => x.block === block.id);
  const emergency = block.handlers.filter((h) => h.emergency).flatMap((h) => h.triggers);
  const stops = e ? Object.entries(e.safe_stops).filter(([, n]) => n > 0).map(([why, n]) => `${why} ${n}`) : [];
  return (
    <div id="details-actuator" className="details-live">
      <div className="stat-row"><span className="details-key">actuator</span> SAFE_STOP sends its devices the stop values</div>
      <div className="stat-row">
        <span className="details-key">watchdog</span>{" "}
        {block.watchdogs.length === 0 ? "none" : block.watchdogs.map((w) => `${w.port} ${w.time === "0" ? "off" : w.time}`).join(", ")}
      </div>
      {emergency.length > 0 && <div className="stat-row"><span className="details-key">emergency</span> {emergency.join(", ")}</div>}
      {e && (
        <>
          {e.latched && <div className="stat-row" id="details-actuator-state">latched by an emergency stop: commands wait for the next activate</div>}
          <div className="stat-note">safe stops: {stops.length === 0 ? "none" : stops.join(", ")} · watchdog trips {e.watchdog_trips} · not handled {e.latched_commands}</div>
        </>
      )}
    </div>
  );
}

// A device (§4.7): whether it is opened here; while it runs, what it wrote and read
function DeviceDetails({ block }: { block: GraphBlock }) {
  const d = useContext(LiveContext).get(block.box)?.now.stats.devices?.find((x) => x.block === block.id);
  return (
    <div id="details-device" className="details-live">
      {block.actuate !== null && <div className="stat-row"><span className="details-key">actuate</span> {String(block.actuate)}</div>}
      {d && (
        <>
          <div className="stat-row" id="details-device-state">
            {d.drives ? "opened" : "not opened here (a replay or a job): what it is sent is counted, not written"}
          </div>
          <div className="stat-note">
            writes {d.writes}{d.write_errors > 0 ? ` (${d.write_errors} failed)` : ""} · reads {d.reads}
            {d.read_errors > 0 ? ` (${d.read_errors} failed)` : ""}{d.suppressed > 0 ? ` · not written ${d.suppressed}` : ""}
          </div>
        </>
      )}
    </div>
  );
}

// Its control-loop group, and the way out of it: dragging it out of the outline only widens the outline
function BlockGroup({ block }: { block: GraphBlock }) {
  const group = useContext(GraphContext)?.groups.find((g) => g.blocks.includes(block.id));
  if (!group) return null;
  return (
    <div className="stat-row">
      <span className="details-key">group</span> {group.id}{" "}
      <button id="leave-group" className="tool details-change" title="It stays where it is, out of the group"
              onClick={() => host.postMessage({ type: "groupMembers", nodes: [block.id], group: null })}>Take out</button>
    </div>
  );
}

// A ROS boundary block's names in the graph (§4.7): a topic per port, or its service; one not written yet is red, and
// Set… or Change… asks for it, as the right-click's ROS topics… does
function RosNames({ block }: { block: GraphBlock }) {
  return (
    <div id="details-ros" className="details-live">
      {block.ros!.map((n) => {
        const label = n.map === "topics" ? n.key : `service ${n.key}`;
        return (
          <div className="stat-row" key={`${n.map}.${n.key}`}>
            <span className="details-key">{label}</span>{" "}
            {n.value ?? <span className="tool-error">not set</span>}{" "}
            <button className="tool details-change" data-ros-name={`${n.map}.${n.key}`}
                    onClick={() => host.postMessage({ type: "bindRos", node: block.id, name: n })}>{n.value === null ? "Set…" : "Change…"}</button>
          </div>
        );
      })}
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
      {(block.ros?.length ?? 0) > 0 && <RosNames block={block} />}
      {block.actuator && <ActuatorDetails block={block} />}
      {block.kind === "device" && <DeviceDetails block={block} />}
      <BlockGroup block={block} />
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
  // Run says which target it runs: the one of Real | Sim, here and in the title bar. What comes and goes is at the left.
  const target = useContext(TargetContext);
  return (
    <>
      <span id="run-state" className={`run-state run-${run.state}`}>{STATE_TEXT[run.state]}</span>
      {run.external && <span id="run-external" className="run-note" title="Started with ros2 launch, not fw launch: stop it the way it was started">not started here</span>}
      {run.state === "running" && (
        <button id="open-live" className="tool" title="Watch this run in the fw viewer: its trees and taps as they come"
                onClick={() => host.postMessage({ type: "openLive" })}>Live</button>
      )}
      <TargetSwitch />
      {run.canStop
        ? <button id="stop" className="tool run-button" onClick={() => host.postMessage({ type: "stop" })}>Stop</button>
        : <button id="run" className="tool run-button" disabled={!run.canRun} data-target={target}
                  title={target === "sim" ? "fw launch --target sim: the robot's hardware is the simulated world's"
                    : "fw launch: on the robot, with its own hardware"}
                  onClick={() => host.postMessage({ type: "run" })}>{`Run · ${target}`}</button>}
    </>
  );
}

// Real | Sim: the target the canvas shows and Run runs (the title bar's switch too). Sim with no robot yet has no world.
function TargetSwitch() {
  const target = useContext(TargetContext);
  const none = useContext(GraphContext)?.world.none ?? true;
  const one = (t: Target, label: string, title: string) => (
    <button id={`target-switch-${t}`} className={`target-switch-one${target === t ? " target-on" : ""}`} aria-pressed={target === t} title={title}
            onClick={() => target !== t && host.postMessage({ type: "setTarget", target: t })}>{label}</button>
  );
  return (
    <span id="target-switch" className="target-switch" data-target={target}>
      {one("real", "Real", "On the robot, with its own hardware")}
      {one("sim", "Sim", none ? "In the simulated world: add the graph's robot first (the robot node's Add robot…)" : "In the simulated world, the robot's hardware the world's")}
    </span>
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

// focus: a group's tab, which shows its blocks; else the graph's, with each group folded into one node (§4.3 groups)
function Canvas({ graph: full, focus, exposed, routes: allRoutes, problems, budget, fitNonce, run, live, params, forgetParamsResult, target }: { params: ParamsState; forgetParamsResult: () => void; graph: GraphView; focus: string | null; exposed: Record<string, string[]>; routes: Routes; problems: Problem[]; budget: ThreadBudget | null; fitNonce: number; run: RunView | null; live: Live; target: Target }) {
  const graph = useMemo(() => (focus === null ? foldGroups(full, exposed) : groupOnly(full, focus)!), [full, focus, exposed]);
  // In a group's tab, the ports its node shows: on the outline's sides, a line to each from its port
  const pins = useMemo(() => (focus === null ? null : groupPins(full, focus, exposed)), [full, focus, exposed]);
  const pinEdges = useMemo(() => (focus === null || !pins ? [] : toPinEdges(focus, pins)), [focus, pins]);
  const bindEdges = useMemo(() => (focus === null ? toBindingEdges(full, graph, target) : []), [full, graph, target, focus]);
  // The last layout's lines: each stands while its two ends are where they were (keptRoute), a folded group's too
  const routes = allRoutes;
  const index = useMemo(() => indexProblems(problems), [problems]);
  // As a string, so that the edges are only touched when one starts dropping, not with each second's numbers
  const droppingKey = graph.edges.filter((e) => { const l = edgeLive(graph, e, live); return l !== null && dropsOf(l) > 0; }).map((e) => e.id).join("\n");
  const dropping = useMemo(() => new Set(droppingKey ? droppingKey.split("\n") : []), [droppingKey]);
  const [nodes, setNodes, onNodesChange] = useNodesState<AnyNode>(toNodes(graph, target, focus));
  const [edges, setEdges, onEdgesChange] = useEdgesState<Edge>([...toEdges(graph, index, dropping, routes), ...pinEdges, ...bindEdges]);
  const nodePress = useNodePress();
  const [held, setHeld] = useState<Held | null>(null);
  const [selectedBoxes, setSelectedBoxes] = useState<Set<string>>(new Set());
  const [dropBox, setDropBox] = useState<string | null>(null);
  const [selectedGroups, setSelectedGroups] = useState<Set<string>>(new Set());
  const [dropGroup, setDropGroup] = useState<string | null>(null);
  const [overEdge, setOverEdge] = useState<string | null>(null);
  const [hintAt, setHintAt] = useState<{ x: number; y: number }>({ x: 0, y: 0 });  // the mouse, for the edge's hint
  const [openList, setOpenList] = useState<"problems" | "crashes" | "params" | null>(null);  // one at a time: they take the same place
  // A list whose notice went (the last param written, the crashes cleared, the problems fixed) closes: else it would open
  // by itself when its notice comes again
  const noParams = params.groups.length === 0 && !params.failure;
  const noCrashes = !run || run.crashes.length === 0;
  const noProblems = !problems.some((p) => p.severity !== "info");
  useEffect(() => {
    if ((openList === "params" && noParams) || (openList === "crashes" && noCrashes) || (openList === "problems" && noProblems)) setOpenList(null);
  }, [openList, noParams, noCrashes, noProblems]);
  const [overNode, setOverNode] = useState<string | null>(null);
  const [overPort, setOverPort] = useState<EdgeFocus | null>(null);
  const [connecting, setConnecting] = useState(false);
  const [layoutError, setLayoutError] = useState<string | null>(null);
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
  const standing = useStore(useCallback((s) => {
    let k = "";
    for (const n of s.nodeLookup.values()) {
      if (n.dragging) return null;
      if (n.type === "box" || n.type === "group") continue;
      const p = n.internals.positionAbsolute, hb = n.internals.handleBounds;
      const hs = [...(hb?.source ?? []), ...(hb?.target ?? [])].map((h) => Math.round(h.y)).join(".");
      k += `${n.id}@${Math.round(p.x)},${Math.round(p.y)},${n.measured.width},${n.measured.height},${hs};`;
    }
    return k;
  }, []));
  const edgesRef = useRef<Edge[]>([]);
  const refit = useRef(false);
  const graphRef = useRef(graph);
  graphRef.current = graph;
  const lastFit = useRef(fitNonce);
  if (lastFit.current !== fitNonce) {
    lastFit.current = fitNonce;
    refit.current = true;
  }
  const lastTarget = useRef(target);  // the world node comes and goes with the target: all of it in view again
  if (lastTarget.current !== target) {
    lastTarget.current = target;
    refit.current = true;
  }
  const hasWorld = !graph.world.none;  // the robot node (plan isaac-sim D10): when its robot comes, all of it in view
  const lastWorld = useRef(hasWorld);
  if (lastWorld.current !== hasWorld) {
    lastWorld.current = hasWorld;
    refit.current = true;
  }

  useEffect(() => {
    setNodes((previous) => keepState(previous, toNodes(graph, target, focus)));
    setEdges((previous) => {
      const selected = new Set(previous.filter((e) => e.selected).map((e) => e.id));
      return withRoutes([...toEdges(graph, index, dropping, routes), ...pinEdges, ...bindEdges], autoRef.current).map((e) => (selected.has(e.id) ? { ...e, selected: true } : e));
    });
    if (refit.current) {
      refit.current = false;
      requestAnimationFrame(() => void flow.fitView(focus === null ? FIT : FIT_GROUP));
    }
  }, [graph, routes, index, dropping, pinEdges, bindEdges, target, setNodes, setEdges, flow]);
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
          ? [{ x: i.internals.positionAbsolute.x, y: i.internals.positionAbsolute.y, width: i.measured.width, height: i.measured.height }] : [];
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
    const timer = setTimeout(() => setHeld(null), held.adapter ? 20_000 : 5000);  // an offer stays long enough to take
    return () => clearTimeout(timer);
  }, [held]);

  const isValidConnection = useCallback((c: Edge | Connection) => wireProblem(graphRef.current, c) === null, []);

  // The document changes, and the nodes and edges follow it; the canvas never removes anything by itself
  const onBeforeDelete: OnBeforeDelete<ShownNode, Edge> = async ({ nodes: gone, edges: all }) => {
    // A pin's line taken away: the port is no longer shown on the group's node
    const pinGone = all.filter((e) => isPinEdge(e.id));
    for (const e of pinGone) if (focus !== null) host.postMessage({ type: "expose", group: focus, port: (e.data as { port: string }).port, on: false });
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
      nodes: unfoldIds(full, [...nodeIds].filter((n) => !isFrameId(n))),  // a group's node takes its blocks, and with them the group
      edges: goneEdges.flatMap((e) => (nodeIds.has(e.source) || nodeIds.has(e.target) ? [] : [e.data as { from: string; to: string }])),
      boxes: [...nodeIds].filter(isBoxId).map((n) => n.slice(BOX_ID.length)),
      groups: [...nodeIds].filter(isGroupId).map((n) => n.slice(GROUP_ID.length)),  // an outline's blocks stay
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

  const pinHeight = useStore(useCallback((s) => pinNeed(s.nodeLookup, graph.blocks.map((b) => b.id), pins), [graph, pins]));
  // The lines inside each box, once worked out round its nodes
  // A line at a node being dragged is worked out again once it stands: till then it is not held
  const draggedKey = nodes.filter((n) => n.dragging).map((n) => n.id).join("\n");
  const boxLines = useMemo(() => {
    const out = new Map<string, Point[][]>();
    const dragged = new Set(draggedKey.split("\n"));
    const boxOf = (id: string) => graph.blocks.find((b) => b.id === id)?.box ?? graph.resources.find((r) => r.id === id)?.box ?? null;
    for (const e of graph.edges) {
      const box = boxOf(e.source);
      if (box === null || box !== boxOf(e.target) || !auto[e.id] || dragged.has(e.source) || dragged.has(e.target)) continue;
      out.set(box, [...(out.get(box) ?? []), auto[e.id]]);
    }
    return out;
  }, [graph, auto, draggedKey]);
  const frames = useMemo(() => toFrames(graph, nodes, budget, dropBox, selectedBoxes, focus === null ? GROUP_MARGIN : PIN_ROOM, pinHeight, boxLines), [graph, nodes, budget, dropBox, selectedBoxes, focus, pinHeight, boxLines]);
  const groupFrames = useMemo(() => toGroupFrames(graph, nodes, dropGroup, selectedGroups, pins, pinHeight), [graph, nodes, dropGroup, selectedGroups, pins, pinHeight]);
  const shown = useMemo<ShownNode[]>(() => [...frames, ...groupFrames,
    ...nodes.map((n) => (dropGroup !== null && n.id === LOOP_ID + dropGroup ? { ...n, className: "loop-target" } : n))], [frames, groupFrames, nodes, dropGroup]);

  // The frames are worked out, not kept: what happens to one is what happens to the nodes in it
  const onShownChange = (changes: NodeChange<ShownNode>[]) => {
    for (const c of changes) {  // a group's outline, dragged by its title, moves its blocks (§4.3 groups)
      if (c.type === "position" && c.position && isGroupId(c.id)) {
        const frame = groupFrames.find((f) => f.id === c.id);
        const dx = frame ? c.position.x - frame.position.x : 0;
        const dy = frame ? c.position.y - frame.position.y : 0;
        if (!frame || (dx === 0 && dy === 0)) continue;
        const moving = new Set(changes.flatMap((x) => (x.type === "position" && !isFrameId(x.id) ? [x.id] : [])));
        const members = new Set(frame.data.group.blocks);
        setNodes((old) => old.map((n) => (members.has(n.id) && !moving.has(n.id) ? { ...n, position: { x: n.position.x + dx, y: n.position.y + dy } } : n)));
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
    // A group's node carries its blocks
    return { box, ids: unfoldIds(full, ids).filter((id) => full.blocks.some((b) => b.id === id) || full.resources.some((r) => r.id === id)) };
  };

  // A problem's place: what it names, selected and in view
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
    const prune = (keep: Set<string>) => (old: Set<string>) => ([...old].every((id) => keep.has(id)) ? old : new Set([...old].filter((id) => keep.has(id))));
    setSelectedBoxes(prune(boxes));
    setSelectedGroups(prune(groups));
  }, [graph]);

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
    return b !== undefined && (b.kind === "tree" || b.kind === "loop" || !!b.source);
  });
  const onlyBlock = only !== null && only.id === detailsFor && only.type === "block" ? (only as BlockNode).data.block : null;
  const onlyResource = only !== null && only.id === detailsFor && only.type === "resource" ? (only as ResourceNode).data.resource : null;
  const onlyLoop = only !== null && only.id === detailsFor && only.type === "loop" ? graph.groups.find((g) => g.id === loopGroup(only.id)) ?? null : null;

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
            const port = isGroupId(c.source) ? `${c.target}.${c.targetHandle}` : `${c.source}.${c.sourceHandle}`;
            return host.postMessage({ type: "expose", group: focus, port, on: true });
          }
          // From the robot's hardware (plan isaac-sim D10): robot://<robot>/hardware -> block.port
          if (c.source === WORLD_ID && c.sourceHandle === HARDWARE_HANDLE) {
            const name = graphRef.current.world?.robotName;
            if (!name || !c.target || !c.targetHandle) return;
            return host.postMessage({ type: "connect", from: `robot://${name}/hardware`, to: endpointText(c.target, c.targetHandle) });
          }
          // To or from the world: the port is bound to the resource (its sim:)
          if (c.source === WORLD_ID || c.target === WORLD_ID) {
            const [node, handle, resource] = c.source === WORLD_ID ? [c.target, c.targetHandle, c.sourceHandle] : [c.source, c.sourceHandle, c.targetHandle];
            if (!handle || !resource) return;
            const [block, port] = isLoopId(node) ? [handle.slice(0, handle.indexOf(".")), handle.slice(handle.indexOf(".") + 1)] : [node, handle];
            return host.postMessage({ type: "bind", node: block, port, resource });
          }
          host.postMessage({ type: "connect", from: endpointText(c.source, c.sourceHandle), to: endpointText(c.target, c.targetHandle) });
        }}
        onConnectStart={() => {
          setHeld(null);
          setConnecting(true);
        }}
        onConnectEnd={(event, state) => {
          setConnecting(false);
          // A sensor of the world dropped where there is nothing: a block only in the world, bound to it
          if (!state.toNode && state.fromNode?.id === WORLD_ID && state.fromHandle?.type === "target" && state.fromHandle.id && "clientX" in event) {
            const at = flow.screenToFlowPosition({ x: event.clientX, y: event.clientY });
            return host.postMessage({ type: "newSimBlock", resource: state.fromHandle.id, at: { ...at, box: boxAt(graphRef.current, nodesRef.current, at) } });
          }
          if (state.isValid !== false || !state.toHandle || !state.fromHandle) return;
          const [src, dst] = state.fromHandle.type === "source" ? [state.fromHandle, state.toHandle] : [state.toHandle, state.fromHandle];
          setHeld(heldOf(graphRef.current, { source: src.nodeId, sourceHandle: src.id ?? null, target: dst.nodeId, targetHandle: dst.id ?? null }));
        }}
        onNodeDrag={(event, _, dragged) => {
          const t = dropTarget(event as unknown as MouseEvent, dragged);
          const elsewhere = t.box !== null && t.ids.some((id) => boxOfNode(full, id) !== t.box);
          setDropBox(elsewhere ? t.box : null);
          const at = "clientX" in event ? flow.screenToFlowPosition({ x: event.clientX, y: event.clientY }) : null;
          const g = at && !elsewhere && !t.ids.some(isFrameId) ? groupMoves(full, nodesRef.current, at, dragged.map((n) => n.id)) : null;
          setDropGroup(g?.group ?? null);
        }}
        onNodeDragStop={(event, _, dragged) => {
          setDropBox(null);
          const t = dropTarget(event as unknown as MouseEvent, dragged);
          // A frame carries what is in it; what is dragged itself, and is not a frame, is where it says
          const boxes = new Set(dragged.filter((n) => isBoxId(n.id)).map((n) => (n as BoxNode).data.box));
          const grouped = new Set(dragged.flatMap((n) => (isGroupId(n.id) ? (n as GroupNode).data.group.blocks : [])));
          const positions = nodesRef.current.filter((n) => dragged.some((d) => d.id === n.id) || grouped.has(n.id) || (n.type !== "uri" && boxes.has(boxOfNode(graph, n.id) ?? "")));
          host.postMessage({ type: "moved", nodes: unfoldMoves(full, graph, positions.map((n) => ({ id: n.id, x: n.position.x, y: n.position.y }))) });
          setDropGroup(null);
          const going = t.box === null ? [] : t.ids.filter((id) => boxOfNode(full, id) !== t.box);
          if (going.length > 0) return host.postMessage({ type: "moveToBox", nodes: going, box: t.box! });
          // In its box: dropped in another group's outline it goes to it, elsewhere it only moves (§4.3 groups)
          if (boxes.size > 0 || grouped.size > 0 || !("clientX" in event)) return;
          const e = event as unknown as MouseEvent;
          const g = groupMoves(full, nodesRef.current, flow.screenToFlowPosition({ x: e.clientX, y: e.clientY }), dragged.map((n) => n.id));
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
          {run && <div className="toolbar-row" id="toolbar-run"><RunButtons run={run} /></div>}
          <div className="toolbar-row" id="toolbar-edit">
          <button id="build" className="tool" title="Build this project's package (colcon build): its output is in Output, fw build"
                  onClick={() => host.postMessage({ type: "build" })}>Build</button>
          {focus === null && <button id="new-box" className="tool" onClick={() => host.postMessage({ type: "newBox" })}>New box</button>}
          {focus === null && <button id="new-group" className="tool" disabled={selectedBlocks.length === 0}
                  title={selectedBlocks.length === 0 ? "Select the devices and blocks of a control loop first" : "A control-loop group of the selected blocks: one after the other, once per period, on its own thread"}
                  onClick={() => host.postMessage({ type: "newGroup", nodes: selectedBlocks })}>New group</button>}
          <button id="auto-layout" className="tool" title={focus === null ? "Place every node again, ignoring where it is now" : "Place this group's blocks again; the group stays where it is in the graph"} onClick={() => {
            setLayoutError(null);
            // A group's tab lays its outline out with its pins as ports on its sides, so that the blocks go where their lines run
            const laying = focus === null || !pins ? autoLayout(graphRef.current, (id) => flow.getInternalNode(id), { margin: MARGIN, title: TITLE },
                  bindEdges.map((e) => ({ id: e.id, source: e.source, sourceHandle: e.sourceHandle ?? null, target: e.target, targetHandle: e.targetHandle ?? null })))
              : elkLayout([{ id: GROUP_ID + focus, members: graphRef.current.blocks.map((b) => b.id), padding: { top: GROUP_MARGIN + GROUP_TITLE + 12, side: PIN_ROOM + 12 },
                  ports: [...pins.inputs.map((p) => ({ handle: `in:${p.port.name}`, type: "source" as const, side: "WEST" as const })),
                    ...pins.outputs.map((p) => ({ handle: `out:${p.port.name}`, type: "target" as const, side: "EAST" as const }))] }],
                [...graphRef.current.edges, ...pinEdges].map((e) => ({ id: e.id, source: e.source, sourceHandle: "sourcePort" in e ? e.sourcePort : e.sourceHandle ?? null,
                  target: e.target, targetHandle: "targetPort" in e ? e.targetPort : e.targetHandle ?? null })),
                (id) => flow.getInternalNode(id));
            void laying.then((laid) => {
              refit.current = true;
              if (focus === null) return host.postMessage({ type: "autoLayout", nodes: unfoldMoves(full, graphRef.current, laid.nodes), routes: laid.routes });
              // A group's tab places only its blocks, from the corner they had: its node in the graph does not move
              const corner = (ps: { x: number; y: number }[]) => ({ x: Math.min(...ps.map((p) => p.x)), y: Math.min(...ps.map((p) => p.y)) });
              const was = corner(graphRef.current.blocks), now = corner(laid.nodes);
              const dx = was.x - now.x, dy = was.y - now.y;
              const routes = Object.fromEntries(Object.entries(laid.routes).filter(([id]) => !isPinEdge(id)).map(([id, line]) => [id, line.map(([x, y]) => [x + dx, y + dy] as [number, number])]));
              host.postMessage({ type: "autoLayout", nodes: laid.nodes.map((n) => ({ ...n, x: n.x + dx, y: n.y + dy })), routes, only: true });
            }, (e: unknown) => setLayoutError(`Auto layout failed: ${String(e)}`));
          }}>Auto layout</button>
          </div>
          <div className="toolbar-row toolbar-notices" id="toolbar-status">
          {run && <CrashList crashes={run.crashes} open={openList === "crashes"} toggle={() => setOpenList(openList === "crashes" ? null : "crashes")} />}
          <ParamsPanel state={params} open={openList === "params"} toggle={() => {
            forgetParamsResult();  // what the panel said about the last change ends with it
            if (openList !== "params") host.postMessage({ type: "refreshParams" });  // a file can have changed unseen: a conflict
            setOpenList(openList === "params" ? null : "params");
          }} />
          <ProblemList problems={problems} go={go} open={openList === "problems"} toggle={() => setOpenList(openList === "problems" ? null : "problems")} />
          <BudgetView budget={budget} />
          </div>
          <ParamsOutcome result={params.result} forget={forgetParamsResult} />
          {layoutError && <div className="banner banner-error" id="layout-error">{layoutError}</div>}
          </div>
          {onlyBlock && <Details block={onlyBlock} />}
          {onlyBlock && target === "sim" && <SimBinding block={onlyBlock} />}
          {onlyResource && <ResourceDetails resource={onlyResource} />}
          {(onlyGroup ?? onlyLoop) && <GroupDetails group={(onlyGroup ?? onlyLoop)!} />}
        </Panel>
        <WireHint held={held} done={() => setHeld(null)} />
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

// A device's or driver's ports and the world's resource each is bound to (its sim:)
function SimBinding({ block }: { block: GraphBlock }) {
  const graph = useContext(GraphContext);
  if (!graph?.world || !block.simPorts || block.simPorts.length === 0) return null;
  return (
    <div id="details-sim" className="details">
      <div className="details-name">Sim binding</div>
      {block.simPorts.map((p) => {
        const now = block.sim[p.port] ?? "";
        const fit = bindable(graph, block, p.port).map((r) => r.name);
        const choices = now && !fit.includes(now) ? [now, ...fit] : fit;
        return (
          <div className="stat-row" key={p.port}>
            <span className="details-key">{p.port}</span>{" "}
            <select data-sim-port={p.port} value={now} title={p.dir === "output" ? "the sensor it sends" : "the actuator it writes"}
                    onChange={(e) => host.postMessage({ type: "bind", node: block.id, port: p.port, resource: e.target.value || null })}>
              <option value="">— not bound</option>
              {choices.map((c) => <option key={c} value={c}>{c}</option>)}
            </select>
            {choices.length === 0 && <span className="stat-note"> nothing in the robot fits: {p.wire || `${p.type} has no .msg form`}</span>}
          </div>
        );
      })}
    </div>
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

const FOCUS = document.body.dataset.group ?? null;  // a group's own tab (§4.3 groups)

function App() {
  const [graph, setGraph] = useState<GraphView | null>(null);
  const [routes, setRoutes] = useState<Routes>({});
  const [exposed, setExposed] = useState<Record<string, string[]>>({});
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
  const [target, setTarget] = useState<Target>("real");
  const [worldLive, setWorldLive] = useState<WorldLiveState>({ live: null, failure: null, looking: false });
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
          setExposed(data.exposed);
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
      } else if (data.type === "target") {
        setTarget(data.target);
      } else if (data.type === "worldLive") {
        setWorldLive({ live: data.live, failure: data.failure, looking: data.looking });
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
        {FOCUS === null && <Palette items={palette.items} />}
        <div className="canvas">
          {graph && FOCUS !== null && !groupOnly(graph, FOCUS) && <div className="banner" id="group-gone">The group {FOCUS} has no blocks any more</div>}
          {graph && (FOCUS === null || groupOnly(graph, FOCUS)) && (
            <ReactFlowProvider>
              <TapContext.Provider value={tapControl}>
              <FileTapContext.Provider value={fileTaps}>
              <RenameContext.Provider value={renaming}>
              <WorldLiveContext.Provider value={worldLive}>
                <Canvas graph={graph} focus={FOCUS} exposed={exposed} routes={routes} problems={problems.problems} budget={problems.budget} fitNonce={fitNonce} run={run} live={live} params={params} forgetParamsResult={() => setParams((before) => ({ ...before, result: null }))} target={target} />
              </WorldLiveContext.Provider>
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
