// The graph file as the canvas shows it. This is not a second parser: anything fw check would reject is shown as
// far as it makes sense or left out, and fw check says what is wrong.
import { parseDocument } from "yaml";
import { inputSource, prefixesFor } from "../shared/input_source";
import type {
  BoxSettings,
  GraphBlock,
  GraphEdge,
  GraphGroup,
  GraphPort,
  GraphResource,
  GraphUri,
  GraphView,
  GraphWorld,
  PortRole,
  Positions,
  RosName,
  SyncWay,
  Target,
} from "../shared/protocol";
import { HARDWARE_HANDLE, LOOP_ID, PORT_SCHEME, WORLD_ID } from "../shared/protocol";
import type { QueueOverride } from "../shared/queues";
import { inputQueue, POLICIES, WRITTEN_BY_FW } from "../shared/queues";
import { stampsOf, TOPIC_QOS } from "../shared/ros_topics";
import type { InputKey } from "../shared/settings";
import { durationText } from "../shared/settings";
import type { SubgraphInfo, SubgraphPortInfo } from "../shared/subgraph_info";
import type { TreeInfo } from "../shared/tree_info";
import type { HardwareInfo, RobotInfo, SimInfo } from "./check";
import type { Manifest, ManifestBlock, ManifestHandler, ManifestPort } from "./manifest";
import { FILE_RESOURCE, filePlugins, isMcapDriver, rosNeeds } from "./manifest";

const KINDS = ["algorithm", "driver", "device", "ros", "transport", "tree", "subgraph"];
const TREE_STATUS = "fw/BtStatus"; // what a behavior block's built-in status output carries
const COLUMN = 300;
const WORLD_COLUMN = 400; // the robot node is wider than a block, and a box's frame stands out from its blocks
const ROW_GAP = 40;
const BAND_GAP = 110; // enough for two frames' margins and a title
const NODE_HEAD = 56;
const PORT_ROW = 22;
const ORDER_SWEEPS = 4;

export type ParsedGraph = { graph: GraphView; error: null } | { graph: null; error: string };

function isMap(v: unknown): v is Record<string, unknown> {
  return typeof v === "object" && v !== null && !Array.isArray(v);
}

// The single values of these keys, as the file writes them
function valuesOf(m: unknown, keys: readonly string[]): Record<string, string> {
  return Object.fromEntries(
    keys.flatMap((k) => {
      const v = isMap(m) ? m[k] : undefined;
      return v === undefined || v === null || typeof v === "object" ? [] : [[k, String(v)]];
    }),
  );
}

// Both ways of writing an edge, as graph_file.cpp reads them, and what the second one says besides its ends
interface EdgeText {
  from: string;
  to: string[];
  link?: unknown;
  queue?: unknown;
}
function edgeEnds(e: unknown): EdgeText | null {
  if (typeof e === "string") {
    const arrow = e.indexOf("->");
    if (arrow < 0) return null;
    const rhs = e.slice(arrow + 2).trim();
    const to = rhs.startsWith("[") && rhs.endsWith("]") ? rhs.slice(1, -1).split(",") : [rhs];
    return { from: e.slice(0, arrow).trim(), to: to.map((t) => t.trim()) };
  }
  if (!isMap(e) || typeof e.from !== "string") return null;
  const to = Array.isArray(e.to) ? e.to : [e.to];
  return { from: e.from, to: to.filter((t): t is string => typeof t === "string"), link: e.link, queue: e.queue };
}

function endpoint(text: string): { node: string; port: string | null } | null {
  if (text.includes("://")) return { node: text, port: null };
  const dot = text.indexOf(".");
  if (dot < 0) return text ? { node: text, port: null } : null; // a resource, if the file has one by that name
  return dot > 0 && dot < text.length - 1 ? { node: text.slice(0, dot), port: text.slice(dot + 1) } : null;
}

export function portsOf(block: ManifestBlock | undefined): { inputs: GraphPort[]; outputs: GraphPort[] } {
  if (!block) return { inputs: [], outputs: [] };
  const port = (
    name: string,
    role: PortRole,
    type: string,
    generic = false,
    trigger: GraphPort["trigger"] = null,
  ): GraphPort => ({ name, role, type, trigger, generic, unknown: false });
  const call = (c: { request: string; response: string }) => `${c.request} -> ${c.response}`;
  return {
    inputs: [
      ...block.inputs.map((p) => port(p.name, "input", p.type, p.generic === true, p.trigger ?? null)),
      ...block.serves.map((s) => port(s.name, "serve", call(s))),
      ...block.resources.map((r) => port(r.name, "resource", r.type)),
    ],
    outputs: [
      ...block.outputs.map((p) => port(p.name, "output", p.type, p.generic === true)),
      ...block.calls.map((c) => port(c.name, "call", call(c))),
    ],
  };
}

// A behavior block's ports, from its tree file's interface as fw check read it: a type it could not tell
// ("") is not known, and the built-in status comes last, as the box has it
export function treePortsOf(info: TreeInfo | undefined): { inputs: GraphPort[]; outputs: GraphPort[] } {
  if (!info) return { inputs: [], outputs: [] };
  const port = (name: string, role: PortRole, type: string, trigger: GraphPort["trigger"] = null): GraphPort => ({
    name,
    role,
    type: type || null,
    trigger,
    generic: false,
    unknown: false,
  });
  return {
    inputs: [
      ...info.inputs.map((p) => port(p.name, "input", p.type, p.mode ?? null)),
      ...info.resources.map((r) => port(r.name, "resource", r.type)),
    ],
    outputs: [...info.outputs.map((p) => port(p.name, "output", p.type)), port("status", "output", TREE_STATUS)],
  };
}

const BLOCK_KEYS = [
  ...["threads", "period", "actuate", "op"],
  ...["on_error", "restart_backoff", "max_restarts", "restart_window"],
];
const INPUT_KEYS: InputKey[] = ["max_wait", "input_timeout", "watchdog", "init"];
const BOX_KEYS = [
  ...["workers", "stop_timeout", "eos_timeout", "connect_timeout", "stats_window", "detection_min_samples"],
  ...["tap_record", "tap_queue", "on_crash", "restart_backoff", "max_restarts", "restart_window"],
];

// A manifest has the handlers of sync inputs as data handlers
function syncWayOf(h: ManifestHandler, inputs: readonly ManifestPort[]): SyncWay | null {
  if (typeof h.sync_timeout_ns === "number") return { timeoutNs: h.sync_timeout_ns };
  const pairs = inputs.some((p) => p.trigger === "sync" && h.triggers.includes(p.name));
  return h.kind === "data" && pairs ? { exact: h.sync_exact === true, slopNs: h.sync_slop_ns ?? null } : null;
}

// What the block's code says where the graph can say something else (shared/settings.ts)
function declaredOf(m: ManifestBlock | undefined): GraphBlock["declared"] {
  if (!m) return undefined;
  const threads = m.options?.threads;
  // A device that reads has its reading first, which its PERIOD times; an algorithm's is its own
  const reads = m.kind === "device" && m.handlers?.[0]?.kind === "period" ? m.handlers[0] : undefined;
  return {
    ...(threads !== undefined ? { threads: String(threads) } : {}),
    ...(reads ? { period: reads.period ? durationText(reads.period.period_ns) : null } : {}),
  };
}

function boxSettingsOf(spec: unknown): BoxSettings {
  const p = isMap(spec) && isMap(spec.priority) ? spec.priority : {};
  const int = (v: unknown) => (typeof v === "number" && Number.isInteger(v) ? v : null);
  return {
    written: valuesOf(spec, BOX_KEYS),
    priority: {
      nice: int(p.nice),
      realtime: int(p.realtime),
      cpus: Array.isArray(p.cpus) ? p.cpus.map(String) : [],
      lockMemory: p.lock_memory === true,
    },
  };
}

// A queue: as the file writes it, a depth or { depth, policy }: an input's, or that of a connection into a URI
function queueOf(q: unknown): QueueOverride | undefined {
  const depth = isMap(q) ? q.depth : q;
  const policy = isMap(q) ? POLICIES.find((p) => p.value === q.policy)?.value : undefined;
  return typeof depth === "number" ? { depth, ...(policy ? { policy } : {}) } : undefined;
}
function queuesOf(b: unknown): Map<string, QueueOverride> {
  const out = new Map<string, QueueOverride>();
  for (const [port, q] of Object.entries(isMap(b) && isMap(b.queue) ? b.queue : {})) {
    const queue = queueOf(q);
    if (queue) out.set(port, queue);
  }
  return out;
}

// A block's sim: as the file writes it: port -> resource
function simOf(b: unknown): Record<string, string> {
  const m = isMap(b) && isMap(b.sim) ? b.sim : {};
  return Object.fromEntries(Object.entries(m).flatMap(([k, v]) => (typeof v === "string" ? [[k, v]] : [])));
}

function targetsOf(b: unknown): Target[] | null {
  if (!isMap(b) || !Array.isArray(b.targets)) return null;
  return b.targets.filter((t): t is Target => t === "real" || t === "sim");
}

// The graph's robot (robots:) and what fw check read of it. Every graph has one, for both targets:
// without robots:, it is a robot not chosen yet (none), and the sim target has nothing to run in. sim: holds the world's
// settings.
function worldOf(root: Record<string, unknown>, sim: SimInfo | null, robots: RobotInfo[]): GraphWorld {
  const s = isMap(root.sim) ? root.sim : null;
  const str = (v: unknown) => (typeof v === "string" && v !== "" ? v : null);
  const entries = isMap(root.robots) ? Object.entries(root.robots) : [];
  const [rname, r] = entries[0] ?? [null, null];
  const rmap = isMap(r) ? r : {};
  const info = robots.find((x) => x.name === rname) ?? (rname === null ? robots[0] : undefined);
  return {
    id: WORLD_ID,
    robot: str(rmap.path) ?? "",
    name: str(rmap.kind) ?? sim?.name ?? info?.kind ?? null,
    instance: str(rmap.instance),
    mode: str(s?.mode) ?? "realtime",
    stepTimeout: s?.step_timeout === undefined || s?.step_timeout === null ? null : String(s.step_timeout),
    resources: sim?.resources ?? null,
    robotName: rname ?? info?.name ?? null,
    inRobots: rname !== null,
    none: rname === null,
    hardware: info?.hardware ?? null,
    shared: info?.shared ?? null,
    x: 0,
    y: 0,
  };
}

// robot://<robot>/hardware: the robot node's hardware port
function robotHardwareUri(text: string): string | null {
  const m = /^robot:\/\/([^/#:]+)\/hardware$/.exec(text);
  return m?.[1] ?? null;
}

// A placed sub-graph's ports, from its file's ports:: drawn on its folded node as a block's. A top-level
// instance (configPin) also has its built-in config pin first: it takes a config overrides file
function subgraphPortsOf(
  info: SubgraphInfo | undefined,
  configPin = false,
): { inputs: GraphPort[]; outputs: GraphPort[] } {
  const config: GraphPort[] = configPin
    ? [{ name: "config", role: "input", type: null, trigger: null, generic: false, unknown: false, config: true }]
    : [];
  if (!info) return { inputs: config, outputs: [] };
  const port = (p: SubgraphPortInfo, role: PortRole): GraphPort => ({
    name: p.name,
    role,
    type: p.type,
    trigger: null,
    generic: p.generic === true,
    unknown: false,
  });
  return {
    inputs: [
      ...config,
      ...info.inputs.map((p) => port(p, "input")),
      ...info.serves.map((p) => port(p, "serve")),
      ...info.resources.map((p) => port(p, "resource")),
    ],
    outputs: [...info.outputs.map((p) => port(p, "output")), ...info.calls.map((p) => port(p, "call"))],
  };
}

// trees: the tree files fw check read; a behavior block whose file is not among them has no ports yet
// sim: what fw check read of the world (its robot.yaml) and of the ports a binding may name
// hardware: how the robot fills each FW_HARDWARE input, field by field, as fw check read it
// subgraphs: the sub-graph files the instances place, as the extension read them (subgraph_files.ts)
export function parseGraph(
  text: string,
  manifest: Manifest | null = null,
  layout: Positions = {},
  trees: TreeInfo[] = [],
  sim: SimInfo | null = null,
  robots: RobotInfo[] = [],
  hardware: HardwareInfo[] = [],
  subgraphs: SubgraphInfo[] = [],
  subgraphPorts = false,
): ParsedGraph {
  const doc = parseDocument(text);
  const [error] = doc.errors;
  if (error) return { graph: null, error: error.message };
  let root: unknown;
  try {
    root = doc.toJS();
  } catch (e) {
    return { graph: null, error: String(e) };
  }
  if (!isMap(root)) root = {};
  const { boxes, edges: edgeList, resources: topResources, groups: groupMap } = root as Record<string, unknown>;

  const blocks = new Map<string, GraphBlock>();
  const queues = new Map<string, Map<string, QueueOverride>>(); // by block: its queue:
  const specs = new Map<string, Record<string, unknown>>(); // by block: what the file says of it
  const boxSettings: Record<string, BoxSettings> = {};
  const resources = new Map<string, GraphResource>();
  const readResources = (box: string | null, list: unknown) => {
    for (const [name, r] of Object.entries(isMap(list) ? list : {})) {
      if (resources.has(name)) continue;
      const file = isMap(r) && typeof r.plugin === "string";
      const type = file ? FILE_RESOURCE : isMap(r) && typeof r.type === "string" ? r.type : "";
      const options = isMap(r)
        ? Object.fromEntries(
            Object.entries(r).flatMap(([k, v]) =>
              k === "type" || k === "plugin" || v === null || typeof v === "object" ? [] : [[k, String(v)]],
            ),
          )
        : {};
      const plugin = file ? { plugin: String(r.plugin) } : {};
      resources.set(name, { id: name, box, type, version: !file, options, ...plugin, x: 0, y: 0 });
    }
  };
  const boxNames = Object.keys(isMap(boxes) ? boxes : {});
  for (const [box, spec] of Object.entries(isMap(boxes) ? boxes : {})) {
    boxSettings[box] = boxSettingsOf(spec);
    if (!isMap(spec)) continue;
    readResources(box, spec.resources);
    if (!isMap(spec.blocks)) continue;
    for (const [name, b] of Object.entries(spec.blocks)) {
      if (blocks.has(name)) continue;
      const kind = isMap(b) ? KINDS.find((k) => typeof b[k] === "string") : undefined;
      const type = kind && isMap(b) ? String(b[kind]) : "";
      const tree = kind === "tree" ? trees.find((t) => t.path === type) : undefined;
      const sub = kind === "subgraph" ? subgraphs.find((s) => s.ref === type) : undefined;
      const inManifest = kind === "tree" || kind === "subgraph" ? undefined : manifest?.blocks.get(type);
      const bindings = simOf(b);
      // A block only in the world names no kind: its ports are its bindings, with the world's types
      const simOnly =
        kind === undefined && Object.keys(bindings).length > 0
          ? {
              inputs: [],
              outputs: Object.entries(bindings).map(([port, res]): GraphPort => {
                const world = sim?.resources.find((r) => r.name === res)?.type ?? null;
                const decodes = world
                  ? [...(manifest?.wires ?? [])]
                      .filter(([, w]) => w === world)
                      .map(([t]) => t)
                      .filter((t) => t !== world)
                  : [];
                return {
                  name: port,
                  role: "output",
                  type: world,
                  trigger: null,
                  generic: false,
                  unknown: false,
                  ...(decodes.length > 0 ? { decodes } : {}),
                };
              }),
            }
          : null;
      queues.set(name, queuesOf(b));
      specs.set(name, isMap(b) ? b : {});
      blocks.set(name, {
        id: name,
        label: name,
        box,
        kind: kind ?? "",
        type,
        source: inManifest?.source ? { ...inManifest.source, package: inManifest.package } : null,
        // Transports and trees are not blocks a package registers, and with no manifest nothing can be said
        // A sub-graph: when its file is not there (or cannot be read)
        missing:
          kind === "subgraph"
            ? sub === undefined || sub.problem !== null
            : manifest !== null && kind !== undefined && kind !== "transport" && kind !== "tree" && !inManifest,
        ...(simOnly ??
          (kind === "tree"
            ? treePortsOf(tree)
            : kind === "subgraph"
              ? subgraphPortsOf(sub, !subgraphPorts)
              : portsOf(inManifest))),
        ...(sub
          ? {
              subgraph: {
                package: sub.package,
                description: sub.description,
                blocks: sub.blocks,
                problem: sub.problem,
              },
            }
          : {}),
        handlers: (inManifest?.handlers ?? []).map((h) => ({
          name: h.name,
          kind: h.kind,
          triggers: h.triggers,
          uses: h.uses,
          emits: h.emits,
          calls: h.calls,
          resources: h.resources,
          emergency: h.emergency === true,
          sync: syncWayOf(h, inManifest?.inputs ?? []),
        })),
        written: valuesOf(b, BLOCK_KEYS),
        declared: declaredOf(inManifest),
        reentrant: inManifest?.options?.reentrant === true,
        canRestart:
          (kind === "algorithm" || kind === "driver" || kind === "device" || kind === "tree") &&
          inManifest?.options?.restart_process !== true,
        actuator: kind === "algorithm" && (inManifest?.handlers ?? []).some((h) => h.kind === "safe_stop"),
        sim: bindings,
        hardware:
          isMap(b) && isMap(b.hardware)
            ? Object.fromEntries(
                Object.entries(b.hardware).flatMap(([k, v]) => (typeof v === "string" ? [[k, v]] : [])),
              )
            : {},
        targets: targetsOf(b),
        simPorts: sim?.ports[name] ?? null,
        ros: kind === "ros" || kind === "driver" ? rosNamesOf(manifest, type, b) : [],
        x: 0,
        y: 0,
      });
    }
  }
  readResources(null, topResources);

  const world = worldOf(root as Record<string, unknown>, sim, robots);
  // FW_HARDWARE inputs: their fields, from the manifest's structures, and how the robot fills each
  // as fw check read it
  for (const b of blocks.values())
    for (const p of b.inputs) {
      const name = manifest?.blocks.get(b.type)?.inputs.find((x) => x.name === p.name)?.params;
      const schema = name ? manifest?.params.get(name) : undefined;
      if (!schema?.hardware) continue;
      const read = hardware.find((h) => h.block === b.id && h.port === p.name);
      p.hardware = schema.fields.map((f) => {
        const r = read?.fields.find((x) => x.field === f.key);
        return {
          key: f.key,
          unit: f.unit ?? "",
          ...(r
            ? {
                filled: {
                  entry: r.entry,
                  mapped: r.mapped,
                  value: r.value,
                  problem: r.problem,
                  closest: r.closest,
                  fits: r.fits,
                },
              }
            : {}),
        };
      });
    }
  // The robot's hardware is drawn from the robot node, not as a URI of its own
  // (a sub-graph has no robot node: a robot:// there is drawn as the URI it is, which fw check refuses)
  const robotPort = (text: string) =>
    !subgraphPorts && world !== null && world.robotName !== null && robotHardwareUri(text) === world.robotName;
  const uris = new Map<string, GraphUri>();
  const edges: GraphEdge[] = [];
  const edgeQueues = new Map<string, QueueOverride>(); // by edge: its queue:
  const seen = new Set<string>();
  // An edge to a block that is not in the file has nothing to attach to; fw check reports it
  const knownSource = (e: { node: string; port: string | null }) =>
    e.node.includes("://") ||
    (e.port !== null && blocks.has(e.node)) ||
    (resources.has(e.node) && (e.port === null || (e.port === "version" && resources.get(e.node)!.version)));
  const knownTarget = (e: { node: string; port: string | null }) =>
    e.node.includes("://") || (e.port !== null && blocks.has(e.node));
  // A sub-graph file's own ports, drawn as its boundary: each a port:// node, joined to the inner ports it
  // names by edges that are not in edges: (the session keeps them out of edits: they are the file's ports:)
  const isInput = (end: string) => {
    const e = endpoint(end);
    return !!e && (blocks.get(e.node)?.inputs.some((p) => p.name === e.port) ?? false);
  };
  const portEdges = subgraphPorts ? portRail((root as Record<string, unknown>).ports, isInput) : [];
  for (const e of [...(Array.isArray(edgeList) ? edgeList : []), ...portEdges]) {
    const ends = edgeEnds(e);
    if (!ends) continue;
    const from = endpoint(ends.from);
    for (const t of ends.to) {
      const to = endpoint(t);
      const id = ends.from + " -> " + t;
      if (!from || !to || !knownSource(from) || !knownTarget(to) || seen.has(id)) continue;
      seen.add(id);
      if (robotPort(from.node)) {
        const toBlock = blocks.get(to.node);
        if (!toBlock || to.port === null) continue;
        addPort(toBlock.inputs, to.port, "input", manifest !== null && !toBlock.missing);
        edges.push({
          id,
          from: ends.from,
          to: t,
          source: WORLD_ID,
          sourcePort: HARDWARE_HANDLE,
          target: to.node,
          targetPort: to.port,
          crossesBoxes: false,
        });
        continue;
      }
      for (const u of [from, to])
        if (u.node.includes("://") && !uris.has(u.node))
          uris.set(u.node, { id: u.node, incoming: false, outgoing: false, x: 0, y: 0 });
      const fromBlock = blocks.get(from.node);
      // Whether something says what ports the block has: the manifest, or for a tree what fw check read of its file
      const knows = (b: GraphBlock) =>
        b.kind === "tree"
          ? trees.some((t) => t.path === b.type)
          : manifest !== null && b.kind !== "transport" && !b.missing;
      if (fromBlock && from.port !== null) addPort(fromBlock.outputs, from.port, "output", knows(fromBlock));
      if (uris.has(from.node)) uris.get(from.node)!.outgoing = true;
      const toBlock = blocks.get(to.node);
      if (toBlock && to.port !== null) addPort(toBlock.inputs, to.port, "input", knows(toBlock));
      if (uris.has(to.node)) uris.get(to.node)!.incoming = true;
      // A resource has one handle for the resource itself, and its version port by name
      const boxOf = (n: string) => blocks.get(n)?.box ?? resources.get(n)?.box ?? null;
      const [a, b] = [boxOf(from.node), boxOf(to.node)];
      edges.push({
        id,
        from: ends.from,
        to: t,
        source: from.node,
        sourcePort: from.port,
        target: to.node,
        targetPort: to.port,
        crossesBoxes: a !== null && b !== null && a !== b,
        ...(ends.link === "ros" || ends.link === "shm" ? { link: ends.link } : {}),
      });
      const queue = queueOf(ends.queue);
      if (queue) edgeQueues.set(id, queue);
    }
  }

  // What the manifest says of a block's inputs, with the graph: the queue of each that waits in one, what gives those
  // that no block feeds, and the plugins that could feed one that nothing is connected to
  const registered = (b: GraphBlock) =>
    b.kind !== "tree" && b.kind !== "subgraph" ? manifest?.blocks.get(b.type) : undefined;
  const plugins = filePlugins(manifest?.blocks.values() ?? []);
  const streamOf = (e: GraphEdge, type: string | null): number | null => {
    const from = blocks.get(e.source);
    if (from?.kind === "subgraph")
      return subgraphs.find((s) => s.ref === from.type)?.outputs.find((o) => o.name === e.sourcePort)?.stream ?? null;
    if (from) return registered(from)?.outputs.find((o) => o.name === e.sourcePort)?.stream ?? null;
    const plugin = [...(manifest?.blocks.values() ?? [])].find(
      (b) => b.kind === "fs_plugin" && e.source.startsWith(`${b.prefix}://`) && b.outputs.some((o) => o.type === type),
    );
    return plugin?.outputs.find((o) => o.type === type)?.stream ?? null;
  };
  for (const b of blocks.values()) {
    const m = registered(b);
    for (const p of b.inputs) {
      if (p.role !== "input") continue;
      const said = INPUT_KEYS.flatMap((k) => {
        const v = valuesOf(specs.get(b.id)?.[k], [p.name])[p.name];
        return v === undefined ? [] : [[k, v]];
      });
      if (said.length > 0) p.written = Object.fromEntries(said);
      const declared = m?.inputs.find((x) => x.name === p.name);
      if (!m || !declared) continue;
      const wait = declared.max_wait_ns ?? m.options?.max_wait_ns ?? null;
      p.declared = {
        watchdog: typeof declared.watchdog_ns === "number" ? durationText(declared.watchdog_ns) : null,
        maxWait: typeof wait === "number" ? durationText(wait) : wait,
      };
      const into = edges.find((e) => e.target === b.id && e.targetPort === p.name);
      const hardware = declared.params ? manifest?.params.get(declared.params)?.hardware : undefined;
      const source = inputSource(p.type, declared.params ? (hardware ? "hardware" : "params") : null);
      if (source) p.source = source;
      else if (p.trigger === "latest" && !into) {
        const files = prefixesFor(p.type, plugins);
        if (files.length > 0) p.files = files;
      }
      // A ROS output publishes what it is given, and has no queue
      if (b.kind !== "ros" && (p.trigger === "trigger" || p.trigger === "sync")) {
        const stream = into ? streamOf(into, p.type) : null;
        p.queue = inputQueue(p.trigger, {
          graph: queues.get(b.id)?.get(p.name),
          block: declared.queue,
          stream: into && stream ? { depth: stream, of: into.from } : null,
          port: into?.source.startsWith(PORT_SCHEME) ? into.source : null,
        });
      }
    }
  }

  // What waits to be written into a URI: out://'s own queue, or that of the plugin's write port
  const writers = [...(manifest?.blocks.values() ?? [])].filter((b) => b.kind === "fs_plugin");
  for (const e of edges) {
    if (!e.to.includes("://") || e.targetPort !== null) continue;
    const prefix = e.to.slice(0, e.to.indexOf("://"));
    const type = blocks.get(e.source)?.outputs.find((o) => o.name === e.sourcePort)?.type ?? null;
    const port = writers.find((b) => b.prefix === prefix)?.inputs.find((i) => i.type === type);
    const graph = edgeQueues.get(e.id);
    if (graph || port || prefix === "out")
      e.queue = inputQueue("trigger", { graph, block: port?.queue, fw: WRITTEN_BY_FW[prefix] });
  }

  // Groups: what fw check would refuse is shown as far as it makes sense; it says what is wrong
  const groups: GraphGroup[] = [];
  const asText = (v: unknown) => (typeof v === "string" || typeof v === "number" ? String(v) : null);
  const int = (v: unknown) => (typeof v === "number" && Number.isInteger(v) ? v : null);
  const grouped = new Set<string>();
  for (const [id, g] of Object.entries(isMap(groupMap) ? groupMap : {})) {
    if (!isMap(g)) continue;
    const members = (Array.isArray(g.blocks) ? g.blocks : []).filter(
      (b): b is string => typeof b === "string" && blocks.has(b) && !grouped.has(b),
    );
    members.forEach((b) => grouped.add(b));
    const at = layout[LOOP_ID + id];
    groups.push({
      id,
      period: asText(g.period),
      blocks: members,
      jitterWarn: asText(g.jitter_warn),
      rtPriority: int(g.rt_priority),
      cpu: int(g.cpu),
      ...(at ? { at: { ...at } } : {}),
    });
  }

  const player = [...blocks.values()].find((b) => {
    const m = registered(b);
    return m !== undefined && isMcapDriver(m);
  });
  const simTime = {
    on: (root as Record<string, unknown>).use_sim_time === true,
    fixed: player ? `${player.id} plays a recording: the graph's clock is the recording's` : null,
  };

  const top = valuesOf(root, ["mode", "cores", "ros_distro", "description"]);
  const graph: GraphView = {
    boxes: boxNames,
    blocks: [...blocks.values()],
    resources: [...resources.values()],
    uris: [...uris.values()],
    edges,
    groups,
    world,
    ...(subgraphPorts
      ? { subgraph: true, description: top.description ?? null }
      : {
          simTime,
          mode: top.mode ?? "service",
          cores: top.cores ?? null,
          rosDistro: top.ros_distro ?? null,
          boxSettings,
        }),
  };
  placeNodes(graph, layout);
  placeWorld(graph, layout);
  return { graph, error: null };
}

export function positionsOf(graph: GraphView): Positions {
  const out: Positions = {};
  for (const n of [...graph.blocks, ...graph.resources, ...graph.uris, graph.world]) out[n.id] = { x: n.x, y: n.y };
  for (const g of graph.groups) if (g.at) out[LOOP_ID + g.id] = { ...g.at };
  return out;
}

// The world node: where the layout file has it, else a column left of everything, at the top: nothing is under it, however
// tall it gets, and its hardware goes out to the right. No robot yet: below
// everything, at the left, out of the way of what flows left to right (and the graph no wider for it).
function placeWorld(graph: GraphView, layout: Positions) {
  const w = graph.world;
  const at = layout[w.id];
  if (at) {
    w.x = at.x;
    w.y = at.y;
    return;
  }
  const all = [...graph.blocks, ...graph.resources, ...graph.uris];
  if (w.none) {
    const ports = (n: object) =>
      "inputs" in n && "outputs" in n ? Math.max((n.inputs as unknown[]).length, (n.outputs as unknown[]).length) : 0;
    w.x = all.length > 0 ? Math.min(...all.map((n) => n.x)) : 0;
    w.y = all.length > 0 ? Math.max(...all.map((n) => n.y + NODE_HEAD + PORT_ROW * ports(n))) + BAND_GAP : 0;
    return;
  }
  w.x = all.length > 0 ? Math.min(...all.map((n) => n.x)) - WORLD_COLUMN : 0;
  w.y = all.length > 0 ? Math.min(...all.map((n) => n.y)) : 0;
}

// What a ROS boundary block or an mcap driver is bound to in the graph: what its code leaves to it, with what the file
// gives; of a boundary's topics their options too
function rosNamesOf(manifest: Manifest | null, type: string, b: unknown): RosName[] {
  const m = manifest?.blocks.get(type);
  if (!m) return [];
  const needs = rosNeeds(m);
  const spec = isMap(b) ? b : {};
  const text = (v: unknown) => (v === null || v === undefined || typeof v === "object" ? null : String(v));
  const topics = isMap(spec.topics) ? spec.topics : {};
  const service = spec.service;
  // A topic written in full ({ topic: /x, stamp: ... }) shows its topic
  const topicOf = (v: unknown) => (isMap(v) ? text(v.topic) : text(v));
  const dir = m.kind === "ros_input" ? "in" : m.kind === "ros_output" ? "out" : null;
  const out: RosName[] = dir
    ? (dir === "in" ? m.outputs : m.inputs).map(({ name, type }) => {
        const has = topics[name];
        const own = m.ros?.defaults?.[name];
        const at = isMap(has) ? has : {};
        const qos = isMap(at.qos) ? at.qos : {};
        if (m.ros?.tf_output) return { map: "topics", key: name, value: null, tf: { static: at.static === true } };
        return {
          map: "topics",
          key: name,
          value: topicOf(has),
          topic: {
            dir,
            stamps: stampsOf(dir, manifest?.stamped?.get(type) ?? null),
            written: {
              stamp: text(at.stamp),
              reliability: text(qos.reliability),
              depth: Number.isInteger(qos.depth) ? Number(qos.depth) : null,
              durability: text(qos.durability),
            },
            without: {
              topic: own?.topic || null,
              reliability: own?.qos?.reliability ?? TOPIC_QOS.reliability,
              depth: own?.qos?.depth ?? TOPIC_QOS.depth,
              durability: own?.qos?.durability ?? TOPIC_QOS.durability,
            },
          },
        };
      })
    : needs.topics.map((port) => ({ map: "topics", key: port, value: topicOf(topics[port]) }));
  if (needs.file) {
    const files = (Array.isArray(spec.file) ? spec.file : [spec.file]).map(text).filter((f) => f !== null);
    out.unshift({ map: "file", key: "file", value: files.length > 0 ? files.join(", ") : null });
  }
  if (needs.service)
    out.push({ map: "service", key: "name", value: isMap(service) ? text(service.name) : text(service) });
  if (needs.service === "in")
    for (const key of ["timeout", "max_inflight"])
      out.push({ map: "service", key, value: isMap(service) ? text(service[key]) : null });
  return out;
}

function addPort(ports: GraphPort[], name: string, role: PortRole, manifestKnowsBlock: boolean) {
  if (!ports.some((p) => p.name === name))
    ports.push({ name, role, type: null, trigger: null, generic: false, unknown: manifestKnowsBlock });
}

// Left to right by the longest path from a source for what the layout file does not place; below what it does. Edges
// closing a cycle do not count. Each box has a band across the columns of its own, so that boxes do not overlap: first
// the URIs, which are in no box, then the boxes in file order, then what is in none. Inside a column, file order,
// unless another order crosses fewer edges.
function placeNodes(graph: GraphView, layout: Positions) {
  const nodes = [...graph.uris.map((u) => u.id), ...graph.resources.map((r) => r.id), ...graph.blocks.map((b) => b.id)];
  const next = new Map<string, string[]>(nodes.map((n) => [n, []]));
  for (const e of graph.edges) next.get(e.source)?.push(e.target); // the robot node (its hardware port) is placed on its own

  const state = new Map<string, "open" | "done">();
  const order: string[] = []; // reverse post-order: every forward edge goes from earlier to later
  const closing = new Set<string>();
  const visit = (n: string) => {
    state.set(n, "open");
    for (const m of next.get(n)!) {
      if (state.get(m) === "open") closing.add(n + "\0" + m);
      else if (!state.has(m)) visit(m);
    }
    state.set(n, "done");
    order.push(n);
  };
  const targets = new Set(graph.edges.map((e) => e.target));
  for (const n of nodes) if (!targets.has(n) && !state.has(n)) visit(n);
  for (const n of nodes) if (!state.has(n)) visit(n);
  order.reverse();

  const column = new Map<string, number>(nodes.map((n) => [n, 0]));
  for (const n of order)
    for (const m of next.get(n)!)
      if (!closing.has(n + "\0" + m)) column.set(m, Math.max(column.get(m)!, column.get(n)! + 1));

  const height = new Map<string, number>();
  for (const b of graph.blocks) height.set(b.id, NODE_HEAD + PORT_ROW * Math.max(b.inputs.length, b.outputs.length));
  for (const r of graph.resources) height.set(r.id, NODE_HEAD + (r.version ? PORT_ROW : 0));
  const heightOf = (id: string) => height.get(id) ?? NODE_HEAD;

  type Placed = { id: string; x: number; y: number };
  const bands: Placed[][] = [
    [...graph.uris],
    ...graph.boxes.map((box) => [
      ...graph.resources.filter((r) => r.box === box),
      ...graph.blocks.filter((b) => b.box === box),
    ]),
    graph.resources.filter((r) => r.box === null || !graph.boxes.includes(r.box)),
  ];
  const bottomOf = (n: Placed) => n.y + heightOf(n.id);
  const fixed: Placed[] = [];
  for (const n of bands.flat()) {
    const at = layout[n.id];
    if (!at) continue;
    n.x = at.x;
    n.y = at.y;
    fixed.push(n);
  }
  // A band with nodes in place grows from them; one with none starts below everything so far. A new node also goes
  // below any node already in its column, of its own band or another's: bands with nodes in place can lie side by
  // side, and it was put on a node of the other one (controller over io's tf)
  const place = () => {
    let bottom: number | null = fixed.length > 0 ? Math.max(...fixed.map(bottomOf)) : null;
    const taken: Placed[] = [...fixed];
    const clearOf = (n: Placed) => {
      for (let moved = true; moved;) {
        moved = false;
        for (const m of taken)
          if (Math.abs(m.x - n.x) < COLUMN && m.y < bottomOf(n) + ROW_GAP && n.y < bottomOf(m) + ROW_GAP) {
            n.y = bottomOf(m) + ROW_GAP;
            moved = true;
          }
      }
    };
    for (const band of bands) {
      const here = band.filter((n) => layout[n.id]);
      const rest = band.filter((n) => !layout[n.id]);
      if (rest.length === 0) continue;
      const top = here.length > 0 ? Math.min(...here.map((n) => n.y)) : bottom === null ? 0 : bottom + BAND_GAP;
      const used = new Map<number, number>();
      for (const n of here) {
        const c = Math.round(n.x / COLUMN);
        used.set(c, Math.max(used.get(c) ?? top, bottomOf(n) + ROW_GAP));
      }
      for (const n of rest) {
        const c = column.get(n.id)!;
        n.x = c * COLUMN;
        n.y = used.get(c) ?? top;
        clearOf(n);
        taken.push(n);
        used.set(c, bottomOf(n) + ROW_GAP);
        bottom = Math.max(bottom ?? bottomOf(n), bottomOf(n));
      }
    }
  };
  place();
  if (bands.some((band) => band.some((n) => !layout[n.id]))) {
    // Not the robot node's lines (robot://<robot>/hardware): that node is placed on its own, so has no column here
    const forward = graph.edges.filter(
      (e) => next.has(e.source) && next.has(e.target) && !closing.has(e.source + "\0" + e.target),
    );
    orderColumns(graph, bands, forward, column, (n) => !layout[n.id], place);
  }
}

// Where an edge's end is, below the top of its node
function portOffset(graph: GraphView, node: string, port: string | null, side: "in" | "out"): number {
  const block = graph.blocks.find((b) => b.id === node);
  const row = block
    ? (side === "in" ? block.inputs : block.outputs).findIndex((p) => p.name === port)
    : port === "version"
      ? 0
      : -1;
  return row < 0 ? NODE_HEAD / 2 : NODE_HEAD + (row + 0.5) * PORT_ROW;
}

// Sorts each column by where the nodes' neighbors are, one column after the other, left to right and back, and keeps
// the best order seen. An order only wins by crossing fewer edges, so a graph that is fine stays in file order.
function orderColumns(
  graph: GraphView,
  bands: { id: string; y: number }[][],
  edges: GraphEdge[],
  column: Map<string, number>,
  movable: (n: { id: string }) => boolean,
  place: () => void,
) {
  const yOf = new Map(bands.flat().map((n) => [n.id, n]));
  const ends = edges.map((e) => ({
    edge: e,
    from: column.get(e.source)!,
    to: column.get(e.target)!,
    out: portOffset(graph, e.source, e.sourcePort, "out"),
    in: portOffset(graph, e.target, e.targetPort, "in"),
  }));
  const startY = (e: (typeof ends)[number]) => yOf.get(e.edge.source)!.y + e.out;
  const endY = (e: (typeof ends)[number]) => yOf.get(e.edge.target)!.y + e.in;

  // An edge over several columns counts as the straight line between its ends
  const lastColumn = Math.max(0, ...column.values());
  const crossings = () => {
    let total = 0;
    for (let gap = 0; gap < lastColumn; gap++) {
      const here = ends
        .filter((e) => e.from <= gap && e.to > gap)
        .map((e) => {
          const at = (c: number) => startY(e) + ((endY(e) - startY(e)) * (c - e.from)) / (e.to - e.from);
          return [at(gap), at(gap + 1)] as const;
        });
      for (let i = 0; i < here.length; i++)
        for (let j = i + 1; j < here.length; j++) {
          const [p0, p1] = here[i]!,
            [q0, q1] = here[j]!;
          if ((p0 - q0) * (p1 - q1) < 0) total++;
        }
    }
    return total;
  };

  const sortColumn = (c: number, towards: "left" | "right") => {
    for (const band of bands) {
      const slots = band.flatMap((n, i) => (column.get(n.id) === c && movable(n) ? [i] : []));
      const members = slots.map((i) => band[i]!);
      const key = new Map(
        members.map((n) => {
          const wanted =
            towards === "left"
              ? ends.filter((e) => e.edge.target === n.id).map((e) => startY(e) - e.in)
              : ends.filter((e) => e.edge.source === n.id).map((e) => endY(e) - e.out);
          return [n.id, wanted.length > 0 ? wanted.reduce((a, b) => a + b) / wanted.length : n.y];
        }),
      );
      const sorted = members.sort((a, b) => key.get(a.id)! - key.get(b.id)!);
      slots.forEach((slot, i) => {
        band[slot] = sorted[i]!; // as many as slots
      });
    }
    place();
  };

  let best = bands.map((band) => [...band]);
  let fewest = crossings();
  for (let sweep = 0; sweep < ORDER_SWEEPS && fewest > 0; sweep++) {
    for (const towards of ["left", "right"] as const) {
      for (let i = 0; i <= lastColumn; i++) sortColumn(towards === "left" ? i : lastColumn - i, towards);
      const now = crossings();
      if (now < fewest) {
        fewest = now;
        best = bands.map((band) => [...band]);
      }
    }
  }
  best.forEach((band, i) => {
    bands[i] = band;
  });
  place();
}

// The sides of a sub-graph's ports, and which way their data goes: into the sub-graph (to inner ports) or out of it
const PORT_SIDES = {
  inputs: "to",
  resources: "to",
  serves: "to",
  outputs: "from",
  calls: "from",
  sim: "bind",
} as const;

// A sub-graph's ports: as edges between port://<name> and the inner block.port(s) each names
// isInput: of the inner ports a sim: binds, which the world writes to
function portRail(ports: unknown, isInput: (end: string) => boolean): string[] {
  const out: string[] = [];
  if (!isMap(ports)) return out;
  for (const [side, key] of Object.entries(PORT_SIDES)) {
    const entries = ports[side];
    for (const [name, spec] of Object.entries(isMap(entries) ? entries : {})) {
      const v = isMap(spec) ? spec[key] : spec;
      const ends =
        typeof v === "string" ? [v] : Array.isArray(v) ? v.filter((x): x is string => typeof x === "string") : [];
      for (const end of ends)
        out.push(
          key === "to" || (key === "bind" && isInput(end))
            ? `${PORT_SCHEME}${name} -> ${end}`
            : `${end} -> ${PORT_SCHEME}${name}`,
        );
    }
  }
  return out;
}
