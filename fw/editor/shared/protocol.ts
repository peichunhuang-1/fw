// What the extension host and the page in the webview say to each other
import type { ConfigView } from "./config_form";
import type { InputSource } from "./input_source";
import type { LiveSample, TapRefused, TapSwitch } from "./live_stats";
import type { ParamsResult, ParamsUnit, PendingGroup } from "./pending_view";
import type { InputQueue, QueuePolicy } from "./queues";
import type { Reliability, RosTopic, TopicChange } from "./ros_topics";
import type { BlockKey, BoxKey, InputKey } from "./settings";

export type TapKind = "output" | "resource" | "trace" | "key";

// Where the nodes are on the canvas, by node id (the layout file's nodes)
export type Positions = Record<string, { x: number; y: number }>;

// A box whose connection ended without goodbye: that is all the agent can see of it
export interface CrashRecord {
  box: string;
  pid: number;
  graph: string; // absolute; empty when the box did not say
  time: number; // seconds since the epoch, when the agent saw it
}

// A tap as the graph file's taps: writes it: ref is what follows its kind, e.g. imu.imu, grid, mission, mission/cmd
// probe: a sub-graph instance's set of taps, by name (<instance>/<probe>)
export type FileTapKind = "output" | "resource" | "trace" | "key" | "probe";
export interface FileTap {
  kind: FileTapKind;
  ref: string;
  record: boolean;
  publish: boolean;
  period: string | null; // a resource's: how often it is sampled
  checkpoint: string | null; // a trace's: how often it writes its whole state
}

export type PortRole = "input" | "output" | "call" | "serve" | "resource";

export interface GraphPort {
  name: string;
  role: PortRole;
  type: string | null; // null: not known, so nothing can be said about it; a call or serve is "request -> response"
  trigger: "trigger" | "latest" | "sync" | "wake" | null; // wake: a tree's input that ticks it
  generic: boolean; // fits anything until the graph settles its T; fw check decides
  unknown: boolean; // an edge uses it, and the manifest says the block has no such port
  // A FW_HARDWARE input: its fields and units. It takes only the robot's hardware (robot://)
  hardware?: HardwareField[];
  // A sub-graph instance's built-in config pin: it takes a config overrides file
  config?: boolean;
  // An output of a block only in the world: the fw types its message decodes into (their .msg form is it). An input
  // of one of them takes it, as fw check's sim target gives the port the type of the inputs it feeds
  decodes?: string[];
  queue?: InputQueue; // of a trigger or sync input of a block that the graph can give one: what it has, and from where
  source?: InputSource; // what gives an input its value, where that is not a block
  files?: string[]; // the filesystem plugins' prefixes that can feed an input (maps://), while nothing is connected to it
  written?: Partial<Record<InputKey, string>>; // an input's settings in the file, by key
  declared?: { watchdog: string | null; maxWait: string | null }; // what its WATCHDOG and MAX_WAIT (or its block's) say
}

// A FW_HARDWARE input's field and, once fw check read the robot's hardware, how the robot fills it
//: the entry it reads (mapped: the block's hardware: names it), the value it gets in its unit,
// or why none, the nearest entry that would fill it when the robot has no such name, and every entry that would
export interface HardwareField {
  key: string;
  unit: string; // empty for a bool or a string
  filled?: {
    entry: string;
    mapped: boolean;
    value: string; // empty with problem
    problem: string; // empty with value
    closest: string;
    fits: { entry: string; value: string }[];
  };
}

// What the block's code declares, for the details panel
export interface GraphHandler {
  name: string;
  kind: string;
  triggers: string[];
  uses: { port: string; optional: boolean }[];
  emits: string[];
  calls: string[];
  resources: string[];
  emergency: boolean; // an actuator's ON_EMERGENCY
  sync: SyncWay | null; // what it does with the sync group of its triggers
}
// A sync handler pairs its group: by equal stamps, or the closest ones, at most slopNs apart where that is given. A
// sync_timeout handler takes what there is after timeoutNs.
export type SyncWay = { timeoutNs: number } | { exact: boolean; slopNs: number | null };

// A top-level sub-graph instance's config, as fw check read it: the overrides file on its
// config pin (null: the defaults), and each config file it reads with the keys the overrides set
export interface InstanceConfigView {
  overrides: string | null;
  files: { key: string; uri: string; defaultPath: string; readOnly: boolean; overridden: string[] }[];
}

export interface GraphBlock {
  id: string;
  label: string;
  box: string;
  kind: string; // algorithm, driver, device, ros, transport, tree, subgraph
  // A placed sub-graph (kind subgraph): where it comes from and what it holds
  // ports: its ports as what runs names them (the flattened inner block.port), as fw check last read them
  subgraph?: {
    package: string | null;
    description: string;
    blocks: number;
    problem: string | null;
    config?: InstanceConfigView;
    ports?: { inputs: Record<string, string[]>; outputs: Record<string, string> };
    probes?: Record<string, string[]>;
  }; // its probes: name -> the taps it turns on (flattened names)
  type: string; // the name after the kind, e.g. fw/Gate; a tree's file, relative to graphs/
  source?: { file: string; line: number; package?: string } | null;
  missing: boolean; // the manifest was read and does not have this block
  inputs: GraphPort[];
  outputs: GraphPort[];
  handlers: GraphHandler[];
  // Its settings in the file that are one value each, by key (threads, on_error, ...), and what its code says where the
  // file does not. period only of a device that reads; null: its code gives none
  written?: Readonly<Record<string, string>>;
  declared?: { threads?: string; period?: string | null };
  reentrant: boolean;
  canRestart: boolean; // an algorithm, driver, device or tree without RESTART_PROCESS: one the framework can rebuild in place
  actuator: boolean; // an algorithm with SAFE_STOP
  // The simulated world (sim-protocol.md): its sim: as the file writes it (port -> the robot's resource), its targets:
  // (null: both), and the ports a binding may name with their .msg form, as fw check read them (null: not known)
  sim: Record<string, string>;
  hardware?: Record<string, string>; // its hardware:: field -> the robot's entry
  targets: Target[] | null;
  simPorts: SimPort[] | null;
  // What a ROS boundary block or an mcap driver is bound to, as the file writes it (value null: not written yet): a
  // topic per port, or its service's name and timeout; an mcap driver's recording. Empty for any other block, and when
  // the manifest is not known.
  ros?: RosName[];
  x: number;
  y: number;
}

// One of them: map topics (key: the port), service (key: name, timeout or max_inflight) or file (key: file)
export interface RosName {
  map: "topics" | "service" | "file";
  key: string;
  value: string | null;
  topic?: RosTopic; // of a ROS input's or output's port: its options
  tf?: { static: boolean }; // of a TF output's port, which names no topic: on /tf, or on /tf_static
}

export interface GraphResource {
  id: string;
  box: string | null; // null: declared at the top of the graph
  type: string;
  version: boolean; // has a version port; a fw::File does not
  // Its options as the file writes them (policy, store, keep, ...), by key; type and plugin are not among them
  options?: Record<string, string>;
  plugin?: string; // of a fw::File: the file it opens
  x: number;
  y: number;
}

export type Target = "real" | "sim";

// A device's or driver's port that a sim: binding may name: an output binds a sensor, a written input an actuator
export interface SimPort {
  port: string;
  dir: "output" | "input";
  type: string;
  wire: string; // its .msg form; empty: in-process, which no binding takes
  cpp: string; // the C++ type, for the TypeAdapter a binding would need
}

// A sensor, actuator or ground-truth link of the robot, as its robot.yaml gives it
export interface WorldResource {
  name: string;
  kind: string;
  type: string;
  actuator: boolean;
}

// One of the robot's hardware parameters, as its robot.yaml writes it
export interface HardwareEntryView {
  name: string;
  value: string; // as text: 60, [0, 90], true, R-2
  unit: string; // empty for a bool or a string
  doc: string;
}

// The graph's robot against the shared one of its name, which the simulated world reads (fw robots diff)
export interface SharedRobotView {
  state: "shared" | "same" | "different" | "not_shared" | "unknown"; // shared: the graph has the shared one itself
  folder: string; // the shared one's
  differences: { path: string; project: string; shared: string }[]; // a value is empty where that side has none
  why: string; // why it could not be compared (unknown)
}

// The graph's robot on the canvas: its top-level robots: (or sim:), what it offers the sim
// target, and its hardware (a port for both targets)
export interface GraphWorld {
  id: string; // WORLD_ID
  robot: string; // the robot.yaml (or its folder) as the file writes it; empty: named only
  name: string | null; // its name:, once fw check read it; the kind robots: names
  instance: string | null;
  mode: string; // sim: mode, realtime when it is not written
  stepTimeout: string | null; // sim: step_timeout as the file writes it; null: not written, 2s (lockstep only)
  resources: WorldResource[] | null; // null: not read (fw check did not run, or the file did not read)
  robotName: string | null; // its name in the graph (robots: <name>; robot://<name>/hardware); null: sim: only, before fw check
  inRobots: boolean; // written in robots: (else in sim: alone)
  none: boolean; // no robot chosen yet: neither robots: nor sim: robot:
  hardware: HardwareEntryView[] | null; // null: not known (named only, or fw check has not read it)
  unmounted?: string | null; // the robots root, when the robot is under it and it is not mounted in this container
  shared?: SharedRobotView | null; // null: a robot named only, or fw check has not read it
  x: number;
  y: number;
}
export const WORLD_ID = "@world";
export const HARDWARE_HANDLE = "@hardware"; // the robot node's hardware port (robot://<robot>/hardware)

// The world as fw sim world found it, running (sim-protocol.md): what it is, whether the graph may run in it, its clock,
// and the topics the graph binds there
export interface WorldLive {
  found: boolean; // a world answered on /fw_sim/world
  where: string; // the ROS_DOMAIN_ID and RMW it looked with
  name: string;
  mode: string;
  instances: { ns: string; robot: string; resources: WorldResource[]; robotDir: string }[]; // what the world built of each; robotDir: /robots/<name>, or ""
  instance: string; // the one the graph would drive
  problem: string; // why the graph may not run in it; empty: it may
  clocks: number;
  rate: number;
  rtf: number;
  topics: { resource: string; topic: string; actuator: boolean; peers: number }[];
  ok: boolean;
} // no block, resource or URI has an @ in its name

export interface GraphUri {
  id: string; // the URI as written
  config?: ConfigView; // config://: what the file says of the structure that reads it
  incoming: boolean;
  outgoing: boolean;
  x: number;
  y: number;
}

export interface GraphEdge {
  id: string;
  from: string; // the two ends as the file writes them
  to: string;
  source: string;
  sourcePort: string | null; // null: a URI or a resource, which has one handle for it
  target: string;
  targetPort: string | null;
  crossesBoxes: boolean; // both ends are in boxes, not the same one: the data is serialized
  link?: "ros" | "shm"; // written on it; otherwise the run's profile decides
  qos?: EdgeQos; // a connection between boxes, once fw check resolved it
  queue?: InputQueue; // into a URI: what waits to be written there
}

// A connection between boxes as fw check resolved it: its QoS, the graph's override of it, and how far an override may
// go. An output's STREAM(n) needs reliable with depth n or more, a job is always reliable, and into a latest input
// the depth is 1 and best_effort is only warned about
export interface EdgeQos {
  reliability: Reliability;
  depth: number;
  latest: boolean;
  override: { reliability: Reliability | null; depth: number | null } | null;
  stream: number | null;
  job: boolean;
  toBox: string;
}

// fw check's result, as it gives it
export interface Problem {
  severity: "error" | "warning" | "info";
  code: string;
  cause?: string; // what the code means, and the smallest change that fixes it: as fw explain has them
  suggestion?: string;
  message: string;
  line: number;
  column: number;
  blocks: string[];
  ports: string[]; // block.port
  edges: { from: string; to: string }[];
  boxes: string[];
  resources: string[];
  // Behavior blocks: the file it is placed in (empty: the graph; a tree file, relative to graphs/), and where
  // in the tree
  file?: string;
  tree?: string;
  nodes?: string[];
  keys?: string[];
  // The targets under which it was found; none when no target was checked
  targets?: string[];
}

// What only the other target finds: shown on its side of the Real | Sim switch, not in the problems
export interface Elsewhere {
  target: Target;
  errors: number;
  warnings: number;
}

export interface ThreadBudget {
  cores: number; // 0: not known
  cores_declared: boolean;
  total: number;
  boxes: { name: string; workers: number; threads: number }[];
}

// A box's settings in the file, by key, and its process's priority
export interface BoxSettings {
  written: Readonly<Record<string, string>>;
  priority: { nice: number | null; realtime: number | null; cpus: string[]; lockMemory: boolean };
}

export interface GraphView {
  boxes: string[];
  boxSettings?: Record<string, BoxSettings>; // by box. Not of a sub-graph: its blocks run in the box that places it
  blocks: GraphBlock[];
  resources: GraphResource[];
  uris: GraphUri[];
  edges: GraphEdge[];
  groups: GraphGroup[];
  world: GraphWorld; // its robot, for both targets; none: not chosen yet
  // A sub-graph file: it drives no robot of its own, so no robot node; the graph that places it does
  subgraph?: boolean;
  // Its use_sim_time; fixed: why it has to stay on. Not of a sub-graph: its time is that of the graph that places it
  simTime?: { on: boolean; fixed: string | null };
  mode?: string; // service (what it is without) or job, as the file writes it. Not of a sub-graph either
  cores?: string | null; // of the machine the thread budget is checked for; null: this one's
  rosDistro?: string | null;
  description?: string | null; // a sub-graph's: what its file says it does
  // A sub-graph's probes as its file writes them (a sub-graph's view only): name -> block.port or block (a trace)
  probes?: Record<string, string[]>;
  // Why this file is shown only (an installed package's sub-graph); absent: it can be edited
  readOnly?: string;
}

// A control-loop group, as the file writes it; blocks: those of the file, in its order
export interface GraphGroup {
  id: string;
  period: string | null;
  blocks: string[];
  jitterWarn: string | null;
  rtPriority: number | null;
  cpu: number | null;
  at?: { x: number; y: number }; // where its folded node is, once the layout file says; else its blocks' corner
}

// A sub-graph file's own port, as the node that stands for it is named
export const PORT_SCHEME = "port://";

// A group's folded node, by its group: also its name in the layout file. A block's name has no colon.
export const LOOP_ID = "loop:";

export interface PaletteItem {
  group: string; // a package, built-in, or tree
  section: string; // algorithm, driver, ros, resource, tree
  key: string; // what goes in the file: algorithm, driver, ros, resource, or tree
  name: string; // a tree's file, relative to graphs/
}

// What the Run and Stop buttons show
// A box of the run that ended with an error, while others may run on (src/launch_log.ts)
export interface BoxFailure {
  box: string;
  started: boolean; // false: it did not get as far as running
  code: number;
  reason: string | null; // null: its output has no error line
}

export interface RunView {
  state: "idle" | "starting" | "running" | "stopping";
  canRun: boolean;
  canStop: boolean;
  external: boolean; // runs, and nothing tells how to stop it (started with ros2 launch)
  stale: boolean; // what runs is not the text being edited
  exit: string | null; // how the last run ended, when that was not asked for
  boxFailures: BoxFailure[]; // of the last run started here, until the next
  failure: string | null; // why the last Run or Stop did nothing
  agentFailure: string | null;
  crashes: CrashRecord[]; // of this graph, oldest first
  recording: string | null; // the session folder the running boxes record to
  records: boolean; // a running box writes into it; else it is empty, and removed when the run ends
}

// What both pages are sent, a graph's and a tree file's (the extension's CanvasSession sends these)
export type CanvasToPage =
  // Why fw check has nothing to say right now; null when it ran
  | { type: "status"; message: string | null; build?: boolean } // build: the project is not built yet, Build would help
  // Why the last change from the canvas was not made; null when it was
  | { type: "editResult"; error: string | null }
  | { type: "probe"; id: number; probe: Probe }; // tests only

export type ToWebview =
  | CanvasToPage
  // Text that does not parse keeps the last graph on screen, with the reason in parseError
  // routes: the edges' lines from the last automatic layout, by edge id, ends included
  | {
      type: "graph";
      graph: GraphView | null;
      parseError: string | null;
      routes: Record<string, [number, number][]>;
      exposed: Record<string, string[]>;
    }
  // What fw check said last; nothing when it did not run
  | { type: "problems"; problems: Problem[]; budget: ThreadBudget | null; elsewhere?: Elsewhere | null }
  // What can be dragged in, and why there is nothing if fw manifest did not run
  | { type: "palette"; items: PaletteItem[]; failure: string | null; hint?: string | null } // hint: why it has no blocks
  | { type: "run"; run: RunView }
  // A box's statistics of the last second, and a box that is gone
  | { type: "live"; sample: LiveSample }
  | { type: "liveGone"; pid: number }
  // Switches refused until the box next starts; failed: the tap just asked for did not happen
  | { type: "taps"; refused: TapRefused[]; failed: string | null }
  // The taps the file writes, which the next run starts with, and the boxes that set tap_record: true
  | { type: "fileTaps"; taps: FileTap[]; recording: string[] }
  // The project's unsaved parameter changes; failure: the agent could not read them
  | { type: "params"; groups: PendingGroup[]; failure: string | null }
  | { type: "paramsResult"; result: ParamsResult }
  // A node just placed from the palette: its name is edited where it is, Enter keeps the one it was given
  | { type: "renameNow"; node: string }
  // Which target the canvas shows, and runs (sim-protocol.md)
  | { type: "target"; target: Target }
  // The running world (null: not looked at yet); failure: fw sim world did not run; looking: it runs now
  | { type: "worldLive"; live: WorldLive | null; failure: string | null; looking: boolean };

export type FromWebview =
  | { type: "ready" }
  | { type: "csp"; directive: string; blocked: string }
  | { type: "pageError"; message: string; stack: string } // drawing failed, or a handler threw (fw/shared/page_guard.tsx)
  | { type: "add"; item: PaletteItem; box: string | null; x: number; y: number }
  | { type: "connect"; from: string; to: string }
  | { type: "remove"; nodes: string[]; edges: { from: string; to: string }[]; boxes: string[]; groups?: string[] }
  | { type: "openNode"; node: string }
  | { type: "configPin"; node: string } // a sub-graph instance's config pin: open its overrides, or create them
  | { type: "newBox" }
  | { type: "build" } // fw build of this project's package
  | { type: "openLive" } // the fw viewer's live window of this graph, while it runs
  // at: the middle of the canvas when it was pressed, where the block goes once built
  | { type: "newBlock"; at?: { x: number; y: number; box: string | null } | null }
  | { type: "renameBox"; from: string; to: string }
  // A box's settings; null: taken out. on_crash: restart asks how long to wait first, from the backoff the file has now
  | { type: "setBox"; box: string; key: BoxKey; value: string | null }
  | { type: "setOnCrash"; box: string; value: "report" | "restart"; backoff: string | null }
  // Its process's priority: what is left out stays, null (or no cpus) is taken out
  | {
      type: "setPriority";
      box: string;
      change: { nice?: number | null; realtime?: number | null; cpus?: string[]; lock_memory?: boolean };
    }
  | { type: "moveToBox"; nodes: string[]; box: string }
  // Control-loop groups: a new one of these blocks; blocks dragged into a group (null: out of theirs);
  // one of its settings (null: taken out)
  | { type: "newGroup"; nodes: string[] }
  | { type: "groupMembers"; nodes: string[]; group: string | null }
  | { type: "openGroup"; group: string } // its own tab, with its blocks
  | { type: "expose"; group: string; port: string; on: boolean } // block.port, on the group's folded node or not
  | { type: "setGroup"; group: string; key: "period" | "jitter_warn" | "rt_priority" | "cpu" }
  | { type: "renameGroup"; from: string; to: string }
  | { type: "renameRobot"; to: string }
  | { type: "renamePort"; from: string; to: string } // a port of the sub-graph file
  | { type: "rename"; from: string; to: string }
  | { type: "moved"; nodes: { id: string; x: number; y: number }[] }
  // Every node placed again, and the edges' lines as the layout drew them
  | {
      type: "autoLayout";
      nodes: { id: string; x: number; y: number }[];
      routes: Record<string, [number, number][]>;
      only?: boolean;
    } // only: these nodes, the rest stay (a group's tab)
  | { type: "run" }
  | { type: "stop" }
  | { type: "revealRecording" } // the running session's folder, in the system's file manager
  // The simulated world: the target shown and run; a port bound to one of the robot's resources
  // (null: unbound); the robot.yaml picked; a block only in the world, made from a resource
  | { type: "setTarget"; target: Target }
  | { type: "bind"; node: string; port: string; resource: string | null }
  // A FW_HARDWARE field filled from another of the robot's entries: the block's hardware:
  // field -> entry; null: from the entry of its own name (taken out)
  | { type: "mapHardware"; node: string; field: string; entry: string | null }
  | { type: "setTargets"; node: string; targets: Target[] | null } // null: both
  | { type: "addRobot" } // Add robot… / Change robot…
  | { type: "migrateRobotsRoot" }
  | { type: "syncRobot"; to: "shared" | "project" } // the graph's robot copied over the shared one, or the other way
  | { type: "newHardware" } // New struct… on the robot node: a FW_HARDWARE struct from its entries
  | { type: "probeWorld" } // look at the running world again
  | { type: "setInstance"; instance: string | null } // null: the world's only robot of the graph's kind
  | { type: "setSimMode"; mode: "realtime" | "lockstep" } // sim: mode; realtime takes it out
  | { type: "setStepTimeout" } // asks for sim: step_timeout (empty: the default)
  | { type: "newSimBlock"; resource: string; at: { x: number; y: number; box: string | null } }
  | { type: "newSimOutput"; block: string; resource: string } // another output of a block only in the world
  | { type: "writeAdapter"; portType: string; msg: string } // fw scaffold --kind adapter: the type crosses as the msg
  | { type: "clearCrashes" }
  | { type: "refreshParams" }
  // A field of a parameter file (shared/config_form.ts), as typed; null: out of the file. In what runs, while it reads
  // the file, else in the file
  | { type: "setConfig"; uri: string; key: string; value: string | null }
  | { type: "commitParams"; units: ParamsUnit[] }
  | { type: "discardParams"; units: ParamsUnit[] }
  // target as the statistics' taps name it: block.port, a resource, block._trace, block._key/<key>
  | { type: "tap"; pid: number; kind: TapKind; target: string; which: TapSwitch; record: boolean; publish: boolean }
  // A switch of a tap in the file's taps: (ref as the file writes it: imu.imu, grid, mission)
  | { type: "setFileTap"; kind: Exclude<FileTapKind, "key">; ref: string; which: TapSwitch; on: boolean }
  // How often a resource's tap samples it, or a tree's writes its whole state; null: taken out
  | {
      type: "setTapOption";
      kind: "resource" | "trace";
      ref: string;
      key: "period" | "checkpoint";
      value: string | null;
    }
  // A sub-graph's probes: entries added to one (asked which, or a new one); an entry or a whole probe (entry null)
  // taken out; a probe renamed (the name asked for)
  | { type: "probeAdd"; entries: string[] }
  | { type: "probeDrop"; probe: string; entry: string | null }
  | { type: "probeRename"; probe: string }
  // restart asks how long to wait first; backoff: what the file has now, to start from
  | { type: "setOnError"; node: string; value: "report" | "restart" | "stop_box"; backoff: string | null }
  // A block's settings that are one value each, and an input's; null: taken out
  | { type: "setBlock"; node: string; key: BlockKey; value: string | null }
  | { type: "setInput"; node: string; port: string; key: InputKey; value: string | null }
  // A connection's qos: in the graph: a field left out stays as written, null takes it out (with both, the QoS its
  // ports give)
  | { type: "setEdgeQos"; from: string; to: string; reliability?: Reliability | null; depth?: number | null }
  // How a connection between boxes travels (null: as the run's profile says), and every other that shares its
  // subscription: the same output into the same box. The queue of one into a URI, as setQueue
  | { type: "setEdgeLink"; from: string; to: string; link: "shm" | "ros" | null }
  | {
      type: "setEdgeQueue";
      from: string;
      to: string;
      queue: { depth: number; policy?: QueuePolicy | null } | null;
    }
  // An input's queue: in the graph: no policy leaves it as written, null is the block's own; queue null takes it out
  | { type: "setQueue"; node: string; port: string; queue: { depth: number; policy?: QueuePolicy | null } | null }
  | { type: "setSimTime"; on: boolean }
  | { type: "setGraph"; key: "mode" | "cores" | "ros_distro"; value: string | null } // null: taken out
  | { type: "setDescription"; value: string | null } // what the sub-graph file says it does
  // What a ROS boundary block or an mcap driver is bound to: the one named, or with none what is not written yet
  | { type: "bindRos"; node: string; name: RosName | null }
  // The options of a ROS boundary's topic, and those of its service; null: taken out
  | { type: "setTopicOptions"; node: string; port: string; change: TopicChange }
  | { type: "setServiceOption"; node: string; key: "timeout" | "max_inflight"; value: string | null }
  // A resource's option from its details: asked for by the host, as the option needs
  | { type: "setResourceOption"; resource: string; key: string }
  | { type: "restoreBackup"; resource: string } // of its data:// file: which one is asked for by the host
  | { type: "answer"; id: number; value: unknown }; // tests only

/** Of a connection: a point of the page it runs through, and the connection that is on top there */
export type LinePoint = { x: number; y: number; on: string | null };
export type Probe =
  | { action: "count"; selector: string }
  | { action: "text"; selector: string }
  | { action: "texts"; selector: string }
  | { action: "style"; selector: string; property: string }
  | { action: "attr"; selector: string; name: string }
  | { action: "attrs"; selector: string; name: string } // of each one found
  | { action: "value"; selector: string } // what a field holds
  | { action: "rect"; selector: string } // where it is on the page
  | { action: "hover"; selector: string }
  | { action: "unhover"; selector: string }
  | { action: "width"; selector: string }
  | { action: "onCanvas"; selector: string } // all of it inside the canvas's area
  | { action: "click"; selector: string }
  | { action: "clickAt"; selector: string } // as a hand: on whatever is on top at its middle; says what that was
  | { action: "mouse"; x: number; y: number; click?: boolean } // as a hand, on whatever is on top at a point of the page
  | { action: "lines" } // of each connection, by its id, points along it on the page (LinePoint)
  | { action: "dblclick"; selector: string }
  | { action: "drag"; from: string; to: string } // the mouse, from one element's middle to another's
  | { action: "dragBy"; from: string; dx: number; dy: number }
  | { action: "paletteDrop"; item: string; dx: number; dy: number } // from the palette to this far into the canvas
  | { action: "paletteDropOn"; item: string; on: string } // from the palette to an element's middle
  | { action: "key"; key: string }
  | { action: "type"; selector: string; text: string; end: "Enter" | "Escape" | "blur" }
  | { action: "select"; selector: string; value: string }
  | { action: "breakPolicy" };
