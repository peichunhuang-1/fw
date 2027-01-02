// The canvas's nodes: a block, a group folded into one, a resource, a URI, a box's frame and a group's, with their
// ports, marks and names
import type { InternalNode, NodeProps } from "@xyflow/react";
import { Handle, Position, useStore, useUpdateNodeInternals } from "@xyflow/react";
import { useCallback, useContext, useEffect, useRef, useState } from "react";
import { Icon } from "../../../shared/icons";
import type { Pin } from "../../shared/group_view";
import { loopGroup, placePins } from "../../shared/group_view";
import { formatNs, healthOf } from "../../shared/live_stats";
import type { GraphBlock, GraphPort, Target } from "../../shared/protocol";
import { PORT_SCHEME } from "../../shared/protocol";
import { treeRootLive } from "../../shared/tree_live";
import type { Marks } from "./contexts";
import {
  GraphContext,
  LiveContext,
  markClass,
  OpenDetailsContext,
  OverPortContext,
  ProblemContext,
  RenameContext,
  SelectionContext,
  TargetContext,
} from "./contexts";
import { host } from "./host";
import type { BlockNode, BoxNode, GroupNode, LoopNode, ResourceNode, UriNode } from "./model";
import { GROUP_MARGIN, GROUP_TITLE, PIN_H, PIN_STEP } from "./model";

function Badge({ marks }: { marks: Marks | undefined }) {
  if (!marks) return null;
  return (
    <div className="badge" title={marks.messages.join("\n")}>
      {marks.errors + marks.warnings}
    </div>
  );
}

// Shown only while its box runs
function HealthDot({ node, instance = false }: { node: string; instance?: boolean }) {
  const h = healthOf(useContext(LiveContext), node, instance);
  if (!h) return null;
  return (
    <div
      className={`health health-${h.health}`}
      data-health={h.health}
      title={h.message ? `${h.health}: ${h.message}` : h.health}
    />
  );
}

export function Name({
  id,
  label,
  className,
  rename,
}: {
  id: string;
  label: string;
  className: string;
  rename?: (from: string, to: string) => void;
}) {
  const [editing, setEditing] = useState(false);
  const ended = useRef(false);
  const asked = useContext(RenameContext);
  useEffect(() => {
    if (asked.node !== id || rename) return; // a box's name is not asked this way
    ended.current = false;
    setEditing(true);
    asked.taken();
  }, [asked, id, rename]);
  // autoFocus is not enough: a node just dropped is hidden until React Flow has measured it, and a hidden field takes no
  // focus, so what is typed next would go nowhere. Asked again each frame until the field has it.
  const field = useRef<HTMLInputElement>(null);
  useEffect(() => {
    if (!editing) return;
    let frame = 0,
      tries = 0;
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
    return (
      <div
        className={className}
        title="Double-click to rename"
        onDoubleClick={(e) => {
          e.stopPropagation();
          ended.current = false;
          setEditing(true);
        }}
      >
        {label}
      </div>
    );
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

const ROLE_WORDS: Record<GraphPort["role"], string> = {
  input: "input",
  output: "output",
  call: "calls",
  serve: "serves",
  resource: "resource",
};

function portTitle(p: GraphPort, tree = false): string {
  if (p.unknown)
    return `${p.name}: an edge uses this port, and ${tree ? "the tree file says this tree has" : "the manifest says this block has"} none`;
  return `${p.name} (${ROLE_WORDS[p.role]})${p.type ? `: ${p.type}` : ""}${p.trigger ? `; policy: ${p.trigger}` : ""}`;
}

// Only ports that carry data can come from or go to a URI; a sub-graph instance's config pin has its own menu
function portContext(node: string, p: GraphPort): string | undefined {
  if (p.config) return JSON.stringify({ webviewSection: "configPin", node, preventDefaultContextMenuItems: true });
  if (p.role !== "input" && p.role !== "output") return undefined;
  // type: what Show Type Doc reads; none while generic, or not known
  return JSON.stringify({
    webviewSection: "port",
    node,
    port: p.name,
    side: p.role === "input" ? "in" : "out",
    type: p.generic || !p.type ? undefined : p.type,
    preventDefaultContextMenuItems: true,
  });
}

const CONFIG_PIN_TITLE =
  "config: this instance's config overrides file (config://<file>.yaml). Its keys are the config " +
  "files the sub-graph reads; what it sets replaces their defaults, the rest stays. Double-click to open it, or to " +
  "create it when nothing is connected.";

// at: the block.port it stands for, when that is not node.port (a folded group's)
function PortCell({
  node,
  port,
  side,
  tree = false,
  at,
}: {
  node: string;
  port: GraphPort | undefined;
  side: "in" | "out";
  tree?: boolean;
  at?: string;
}) {
  const where = at ?? `${node}.${port?.name}`;
  const marks = useContext(ProblemContext).ports.get(where);
  const setOverPort = useContext(OverPortContext);
  if (!port) return <span className="port" />;
  const handle =
    side === "in" ? (
      <Handle type="target" position={Position.Left} id={port.name} />
    ) : (
      <Handle type="source" position={Position.Right} id={port.name} />
    );
  return (
    <span
      className={`port port-${side} port-${port.role}${port.config ? " port-config" : ""}${port.unknown ? " port-unknown" : ""}${markClass(marks)}`}
      title={[port.config ? CONFIG_PIN_TITLE : portTitle(port, tree), ...(marks?.messages ?? [])].join("\n")}
      onDoubleClick={
        port.config
          ? (e) => {
              e.stopPropagation();
              host.postMessage({ type: "configPin", node });
            }
          : undefined
      }
      data-port={where}
      data-vscode-context={
        at
          ? portContext(at.slice(0, at.indexOf(".")), { ...port, name: at.slice(at.indexOf(".") + 1) })
          : portContext(node, port)
      }
      onMouseEnter={() => setOverPort({ kind: "port", node, port: port.name, side })}
      onMouseLeave={() => setOverPort(null)}
    >
      {side === "in" && handle}
      {port.name}
      {side === "out" && handle}
    </span>
  );
}

// Where a block exists, on the block itself: a click goes Both -> Real only -> Sim only -> Both and
// writes its targets:. Not in a sub-graph, which runs in the graph that places it, and not on a block only in the world
// (it has no kind to run as on the robot).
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
  const shown = TARGET_STATES[now]!,
    then = TARGET_STATES[next]!; // targetState and the steps stay in the list
  useEffect(() => {
    // an edit refused leaves the file as it was: the chip shows the file again
    if (sent === null) return;
    const t = setTimeout(() => setSent(null), 1500);
    return () => clearTimeout(t);
  }, [sent]);
  // A block only in the world has no kind to run as on the robot: it stays in sim, and the chip says why
  if (!block.type)
    return (
      <span
        className="targets-toggle targets-fixed"
        data-targets="sim"
        title="Only in the world: it is the world's own sensor, with no code to run on the robot"
      >
        sim
      </span>
    );
  return (
    <button
      className={`targets-toggle nodrag targets-${now}`}
      data-targets={shown.label}
      title={`${shown.title}. Click: ${then.title.toLowerCase()}`}
      onClick={(e) => {
        e.stopPropagation();
        setSent({ from: fromFile, state: next });
        host.postMessage({ type: "setTargets", node: block.id, targets: then.targets });
      }}
      onDoubleClick={(e) => e.stopPropagation()}
    >
      {shown.label}
    </button>
  );
}

// A placed sub-graph's folded node: where it comes from and how many blocks it holds
function subgraphLabel(block: GraphBlock): string {
  const s = block.subgraph;
  if (!s || s.problem) return `${block.type} · not found`;
  const name = block.type
    .split("/")
    .pop()!
    .replace(/\.subgraph\.yaml$/, "");
  return [s.package ?? "", name, `${s.blocks} block${s.blocks === 1 ? "" : "s"}`].filter(Boolean).join(" · ");
}
function subgraphTitle(block: GraphBlock): string {
  const s = block.subgraph;
  if (!s || s.problem) return s?.problem ?? `${block.type}: the sub-graph file is not there`;
  return `${block.type}${s.description ? `\n${s.description}` : ""}\nDouble-click to open the sub-graph`;
}

export function Block({ id, selected, data: { block } }: NodeProps<BlockNode>) {
  const rows = Math.max(block.inputs.length, block.outputs.length);
  // Handles are only found by measuring; ports can change with the node's size staying the same
  const update = useUpdateNodeInternals();
  const ports = [...block.inputs, ...block.outputs].map((p) => p.name).join();
  useEffect(() => update(id), [ports, id, update]);
  const marks = useContext(ProblemContext).blocks.get(block.id);
  const live = useContext(LiveContext);
  const selection = useContext(SelectionContext); // New group… from the context menu takes them all
  const tree = block.kind === "tree";
  const root = tree ? treeRootLive(live, block.id, block.box) : null;
  const target = useContext(TargetContext);
  const graph = useContext(GraphContext);
  // Under the other target it is not there: shown faint. Under sim, a block bound to the world is swapped for a bridge.
  const elsewhere = block.targets !== null && !block.targets.includes(target);
  const bound = target === "sim" && Object.keys(block.sim).length > 0;
  const plays = (block.ros ?? []).some((n) => n.map === "file"); // an mcap driver
  return (
    <div
      className={`block${block.kind ? ` block-kind-${block.kind}` : ""}${block.actuator ? " block-actuator" : ""}${block.missing ? " block-missing" : ""}${tree ? " block-tree" : ""}${root ? ` block-live block-live-${root.status}` : ""}${elsewhere ? " block-elsewhere" : ""}${bound ? " block-bound" : ""}${markClass(marks)}`}
      data-root={root?.status}
      title={
        block.kind === "subgraph"
          ? subgraphTitle(block)
          : block.missing
            ? `${block.type} is not in the manifest: is it built?`
            : tree
              ? "Double-click to open the tree"
              : block.kind === "ros"
                ? "Double-click: bind the topics its code added, or open source. Right-click: ROS topics…"
                : plays
                  ? "Double-click: choose the recording and topics it lacks, or open source. Right-click: Recording…"
                  : block.source
                    ? "Double-click to open source"
                    : undefined
      }
      data-vscode-context={JSON.stringify({
        webviewSection: "block",
        node: block.id,
        missing: block.missing,
        ros: block.kind === "ros",
        plays,
        editable: !block.missing && block.kind !== "tree" && Boolean(block.type),
        nodes: selected && selection.includes(block.id) ? selection : [block.id],
        subgraphView: Boolean(graph?.subgraph),
        preventDefaultContextMenuItems: true,
      })}
      onDoubleClick={() => host.postMessage({ type: "openNode", node: block.id })}
    >
      <Badge marks={marks} />
      <HealthDot node={block.id} instance={block.kind === "subgraph"} />
      <div className="block-head">
        <div className="block-title">
          {tree && <TreeIcon />}
          <Name id={block.id} label={block.label} className="block-name" />
          {root?.last && (
            <span
              className={`root-dot root-dot-${root.last}`}
              data-last={root.last}
              title={`last result: ${root.last}`}
            />
          )}
          {bound && (
            <span
              className="sim-mark"
              title="Under the sim target this block is a bridge to the world: its hardware is not opened"
            >
              sim
            </span>
          )}
        </div>
        <div className="block-type">
          <span className="block-type-text">
            {block.kind === "subgraph"
              ? subgraphLabel(block)
              : block.type || (Object.keys(block.sim).length > 0 ? "only in the world" : "?")}
            {block.missing && block.kind !== "subgraph" && " · not in manifest"}
            {elsewhere && ` · not under ${target}`}
          </span>
          {graph?.world && !graph.subgraph && (block.type || Object.keys(block.sim).length > 0) && (
            <TargetsToggle block={block} />
          )}
        </div>
        {root?.running && (
          <div className="block-running" id={`running-${block.id}`}>
            {root.running}
          </div>
        )}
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
export function LoopBlock({ id, data: { block } }: NodeProps<LoopNode>) {
  const update = useUpdateNodeInternals();
  const ports = [...block.inputs, ...block.outputs].map((p) => p.name).join();
  useEffect(() => update(id), [ports, id, update]);
  const graph = useContext(GraphContext);
  const group = graph?.groups.find((g) => g.id === loopGroup(id));
  const problems = useContext(ProblemContext);
  const all = (group?.blocks ?? []).flatMap((b) => {
    const m = problems.blocks.get(b);
    return m ? [m] : [];
  });
  const marks =
    all.length === 0
      ? undefined
      : {
          errors: all.reduce((n, m) => n + m.errors, 0),
          warnings: all.reduce((n, m) => n + m.warnings, 0),
          messages: all.flatMap((m) => m.messages),
        };
  const live = useContext(LiveContext).get(block.box);
  const now = live?.now.stats.groups.find((x) => x.name === loopGroup(id));
  const before = live?.before?.stats.groups.find((x) => x.name === loopGroup(id));
  const warn =
    now !== undefined &&
    before !== undefined &&
    (now.late_starts > before.late_starts || now.overruns > before.overruns);
  const rows = Math.max(block.inputs.length, block.outputs.length);
  return (
    <div
      className={`block block-loop${warn ? " group-warn" : ""}${markClass(marks)}`}
      data-group={loopGroup(id)}
      title={`A control-loop group of ${group?.blocks.join(", ") ?? ""}: double-click to open it`}
      data-vscode-context={JSON.stringify({
        webviewSection: "group",
        group: loopGroup(id),
        preventDefaultContextMenuItems: true,
      })}
      onDoubleClick={() => host.postMessage({ type: "openGroup", group: loopGroup(id) })}
    >
      <Badge marks={marks} />
      <div className="block-head">
        <div className="block-title">
          <Name id={loopGroup(id)} label={block.label} className="block-name" rename={renameGroup} />
        </div>
        <div className="block-type">
          group · {block.type} · {group?.blocks.length ?? 0} blocks
        </div>
        {now && now.start_delay.count > 0 && (
          <div
            className="group-live"
            title="How late its cycles start (p95), and cycles that took longer than the period"
          >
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

export function Resource({ id, data: { resource } }: NodeProps<ResourceNode>) {
  const update = useUpdateNodeInternals(); // its version end comes and goes with the setting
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

export function Uri({ id, data: { uri } }: NodeProps<UriNode>) {
  // A URI's ends come and go as it is connected: an end drawn but never measured has no line to it
  const update = useUpdateNodeInternals();
  useEffect(() => update(id), [uri.incoming, uri.outgoing, id, update]);
  const graph = useContext(GraphContext);
  const port =
    graph?.subgraph && !graph.readOnly && uri.id.startsWith(PORT_SCHEME) ? uri.id.slice(PORT_SCHEME.length) : null;
  return (
    <div
      className={`uri${uri.id.startsWith("config://") ? " uri-config" : ""}`}
      title={uri.id.startsWith("config://") ? "Double-click to open config file" : undefined}
      onDoubleClick={() => host.postMessage({ type: "openNode", node: uri.id })}
    >
      <HealthDot node={uri.id} />
      {uri.incoming && <Handle type="target" position={Position.Left} isConnectable={false} />}
      {port === null ? (
        uri.id
      ) : (
        <>
          {PORT_SCHEME}
          <Name
            id={port}
            label={port}
            className="port-name"
            rename={(from, to) => host.postMessage({ type: "renamePort", from, to })}
          />
        </>
      )}
      {uri.outgoing && <Handle type="source" position={Position.Right} isConnectable={false} />}
    </div>
  );
}

export function Box({ data }: NodeProps<BoxNode>) {
  const marks = useContext(ProblemContext).boxes.get(data.box);
  const threads = data.threads === null ? "" : `${data.threads} thread${data.threads === 1 ? "" : "s"}`;
  const openDetails = useContext(OpenDetailsContext);
  const settings = useContext(GraphContext)?.boxSettings !== undefined; // a sub-graph's blocks are in no box of its own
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
        {state && (
          <span className={`box-state box-state-${state}`} title="Its lifecycle state">
            {state}
          </span>
        )}
        {settings && (
          <span
            className="box-threads"
            title="Its threads: workers + THREADS - 1 of its blocks. Click for the box's settings, double-click to open them"
            onDoubleClick={(e) => {
              e.stopPropagation();
              openDetails();
            }}
          >
            {threads || "settings"}
          </span>
        )}
        <Badge marks={marks} />
      </div>
      {data.empty && <div className="box-empty">Empty: drop blocks here</div>}
    </div>
  );
}

// The group's period, and while its box runs how late its cycles start and how many ran over; marked while that grows
// Where the pins of a side go, down from the outline's top: each at its port's height, as the canvas measured it
const PIN_TOP = GROUP_TITLE + 8 + PIN_H / 2;
const PIN_ROOM_BELOW = 16; // below the last pin (the +), so that the lines into the lowest ports have room to turn
function pinTops(lookup: Map<string, InternalNode>, frameTop: number, pins: Pin[], side: "in" | "out"): number[] {
  const wanted = pins.map((p) => {
    const dot = p.port.name.indexOf(".");
    const n = lookup.get(p.port.name.slice(0, dot));
    const h = n?.internals.handleBounds?.[side === "in" ? "target" : "source"]?.find(
      (x) => x.id === p.port.name.slice(dot + 1),
    );
    return n && h ? Math.round(n.internals.positionAbsolute.y + h.y + h.height / 2 - frameTop) : null;
  });
  return placePins(wanted, PIN_TOP, PIN_STEP);
}
// How tall the outline must be for its pins, the + of each side included; the outline's top is where groupRects puts it
export function pinNeed(
  lookup: Map<string, InternalNode>,
  members: string[],
  pins: { inputs: Pin[]; outputs: Pin[] } | null,
): number {
  if (!pins) return 0;
  const ys = members.flatMap((m) => {
    const n = lookup.get(m);
    return n ? [n.internals.positionAbsolute.y] : [];
  });
  if (ys.length === 0) return 0;
  const top = Math.min(...ys) - GROUP_MARGIN - GROUP_TITLE;
  const last = (side: "in" | "out") =>
    Math.max(
      PIN_TOP,
      ...pinTops(lookup, top, side === "in" ? pins.inputs : pins.outputs, side).map((t) => t + PIN_STEP),
    );
  return Math.max(last("in"), last("out")) + PIN_H / 2 + PIN_ROOM_BELOW;
}

// A side of the outline in a group's tab: a pin for each port its node shows, and one more to wire a port to.
// Inputs come in on the left, outputs go out on the right.
function PinSide({ id, pins, side }: { id: string; pins: Pin[]; side: "in" | "out" }) {
  // Each pin at the height of its port, as the canvas measured it: when the blocks move, by hand or by Auto layout, the
  // pins slide along the side with them, and change places when their ports do
  const heights = useStore(
    useCallback(
      (s) => {
        const frame = s.nodeLookup.get(id);
        return frame ? pinTops(s.nodeLookup, frame.internals.positionAbsolute.y, pins, side).join() : "";
      },
      [id, pins, side],
    ),
  );
  const tops =
    heights === ""
      ? placePins(
          pins.map(() => null),
          PIN_TOP,
          PIN_STEP,
        )
      : heights.split(",").map(Number);
  const add = Math.max(PIN_TOP, ...tops.map((t) => t + PIN_STEP));
  const update = useUpdateNodeInternals();
  const key = pins.map((p) => p.port.name).join() + "|" + tops.join();
  useEffect(() => update(id), [key, id, update]);
  const handle = (name: string) =>
    side === "in" ? (
      <Handle type="source" position={Position.Right} id={`in:${name}`} />
    ) : (
      <Handle type="target" position={Position.Left} id={`out:${name}`} />
    );
  return (
    <>
      {pins.map((p, i) => (
        <div
          key={p.port.name}
          className={`group-pin group-pin-${side}${p.locked ? " group-pin-locked" : ""}`}
          style={{ top: (tops[i] ?? PIN_TOP) - PIN_H / 2 }}
          data-pin={p.port.name}
          title={
            p.world
              ? `${p.port.name}: under Sim the world binds it (a device's port), from the group's node`
              : p.hardware
                ? `${p.port.name}: the robot's hardware feeds it (FW_HARDWARE): a line to the group's node from the robot node's hardware port`
                : p.locked
                  ? `${p.port.name}: a line joins it to outside the group`
                  : `${p.port.name}: shown on the group's node; delete its line to hide it`
          }
        >
          <span className="group-pin-name">{p.port.name}</span>
          {handle(p.port.name)}
        </div>
      ))}
      <div
        className={`group-pin group-pin-${side} group-pin-add`}
        style={{ top: add - PIN_H / 2 }}
        data-pin-add={side}
        title={
          side === "in"
            ? "Wire a block's input here to show it on the group's node"
            : "Wire a block's output here to show it on the group's node"
        }
      >
        <span className="group-pin-name">+</span>
        {handle("+")}
      </div>
    </>
  );
}

const renameGroup = (from: string, to: string) => host.postMessage({ type: "renameGroup", from, to });

export function Group({ id, data }: NodeProps<GroupNode>) {
  const g = data.group;
  const live = useContext(LiveContext).get(data.box ?? "");
  const now = live?.now.stats.groups.find((x) => x.name === g.id);
  const before = live?.before?.stats.groups.find((x) => x.name === g.id);
  const warn =
    now !== undefined &&
    before !== undefined &&
    (now.late_starts > before.late_starts || now.overruns > before.overruns);
  return (
    <div
      className={`group-frame${data.target ? " group-target" : ""}${warn ? " group-warn" : ""}`}
      data-group={g.id}
      data-vscode-context={JSON.stringify({
        webviewSection: "group",
        group: g.id,
        preventDefaultContextMenuItems: true,
      })}
    >
      <div
        className="group-head"
        title="A control-loop group: its blocks run one after the other, once per period, on its own thread"
      >
        <Name id={g.id} label={g.id} className="group-name" rename={renameGroup} />
        <span className="group-period">{g.period ?? "no period"}</span>
        {now && now.start_delay.count > 0 && (
          <span
            className="group-live"
            title="How late its cycles start (p95), and cycles that took longer than the period"
          >
            late {formatNs(now.start_delay.p95_ns)} · {now.overruns} over
          </span>
        )}
      </div>
      {data.pins && <PinSide id={id} pins={data.pins.inputs} side="in" />}
      {data.pins && <PinSide id={id} pins={data.pins.outputs} side="out" />}
    </div>
  );
}

// Two switches, as a tap has: what runs changes, the file does not (write it in taps: to keep it)
// A behavior block's mark: a root with two children
function TreeIcon() {
  return <Icon name="tree" size={14} className="tree-icon" aria-label="behavior tree" />;
}
