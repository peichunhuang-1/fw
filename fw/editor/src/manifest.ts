// fw manifest: what blocks exist on this machine, for the palette and the ports on the canvas
import * as fs from "node:fs";
import * as path from "node:path";
import type { FilePlugin } from "../shared/input_source";
import type { PaletteItem } from "../shared/protocol";
import type { Queue } from "../shared/queues";
import type { TopicQos } from "../shared/ros_topics";
import { lastLine, runFw } from "./fw_process";
import type { ParamsSchema } from "./params_template";

type MaxWait = number | "unbounded" | null;
type NullableQos = { [K in keyof TopicQos]?: TopicQos[K] | null };
export interface ManifestPort {
  name: string;
  type: string;
  trigger?: "trigger" | "latest" | "sync";
  generic?: boolean;
  params?: string | null;
  inout?: boolean; // a BT algorithm's fw::InOut<T>
  watchdog_ns?: number | null; // an actuator's WATCHDOG
  max_wait_ns?: MaxWait; // its MAX_WAIT
  queue?: Queue | null; // an input's QUEUE
  stream?: number | null; // an output's STREAM(n)
}
interface ManifestCall {
  name: string;
  request: string;
  response: string;
}
export interface ManifestHandler {
  name: string;
  kind: string;
  triggers: string[];
  uses: { port: string; optional: boolean }[];
  emits: string[];
  calls: string[];
  resources: string[];
  emergency?: boolean; // an actuator's ON_EMERGENCY
  sync_timeout_ns?: number | null; // SYNC_TIMEOUT, for the group of its triggers
  sync_exact?: boolean; // ON_SYNC: how its group pairs
  sync_slop_ns?: number | null;
  period?: { period_ns: number; catchup: boolean } | null;
}
export interface ManifestBlock {
  name: string;
  kind: string;
  bt_kind?: string; // none, or action / stateful / condition: a BT algorithm, which only goes in a tree
  package?: string;
  inputs: ManifestPort[];
  source?: { file: string; line: number } | null;
  outputs: ManifestPort[];
  calls: ManifestCall[];
  serves: ManifestCall[];
  resources: { name: string; type: string; file?: boolean }[];
  handlers?: ManifestHandler[];
  options?: { reentrant?: boolean; threads?: number; restart_process?: boolean; max_wait_ns?: MaxWait };
  prefix?: string | null; // a filesystem plugin's
  // A ROS boundary block's own bindings
  ros?: { defaults?: Record<string, { topic?: string; qos?: NullableQos }>; tf_output?: boolean } | null;
}

// An mcap driver is a driver whose parameters are the play settings
export const isMcapDriver = (b: ManifestBlock) =>
  b.kind === "driver" && b.inputs.some((p) => p.name === "params" && p.params === "fw::ros::McapPlay");

// What a block must be given in the graph before fw check takes it. A ROS boundary block: a topic for each port its type
// gives none, or its service (one that serves external clients also needs a timeout: the framework chooses none). An
// mcap driver: a recording (file), and the topic of each output.
export type RosNeeds = { topics: string[]; service: "in" | "out" | null; file?: true };
export function rosNeeds(b: ManifestBlock | undefined): RosNeeds {
  if (!b) return { topics: [], service: null };
  if (isMcapDriver(b)) return { topics: b.outputs.map((p) => p.name), service: null, file: true };
  if (b.kind === "ros_service_in" || b.kind === "ros_service_out")
    return { topics: [], service: b.kind === "ros_service_in" ? "in" : "out" };
  if ((b.kind !== "ros_input" && b.kind !== "ros_output") || b.ros?.tf_output) return { topics: [], service: null };
  const ports = b.kind === "ros_input" ? b.outputs : b.inputs;
  return { topics: ports.map((p) => p.name).filter((p) => !b.ros?.defaults?.[p]?.topic), service: null };
}
// A built-in tree node (fw manifest's bt_builtins)
export interface BtBuiltin {
  kind: string;
  class: "control" | "decorator" | "leaf" | "subtree";
  children: { min: number; max: number }; // max -1: no limit
  params: { name: string; form: string; required: boolean; default: string }[];
}

export interface Manifest {
  blocks: Map<string, ManifestBlock>;
  palette: PaletteItem[]; // the graph's: BT algorithms only go in trees
  btBuiltins: BtBuiltin[];
  btBlocks: ManifestBlock[]; // BT algorithms, with their package
  params: Map<string, ParamsSchema>; // the parameter structures of the ports, nested ones too, by name
  // Each type's .msg form (none: in-process), from the packages' types: a block only in the world gives its message
  // to an input whose type decodes from it, as fw check's sim target does
  wires?: Map<string, string>;
  stamped?: Map<string, boolean>; // of each of those types: it has a header at the top
  enums?: Map<string, string[]>; // the FW_ENUM types, each with its names as they are declared
  validators?: Map<string, string>; // the functions a file resource can name (validate:), each with its package
}

// The filesystem plugins, by what they read files into
export const filePlugins = (blocks: Iterable<ManifestBlock>): FilePlugin[] =>
  [...blocks].flatMap((b) =>
    b.kind === "fs_plugin" && b.prefix ? [{ prefix: b.prefix, types: b.outputs.map((o) => o.type) }] : [],
  );

const isBtBlock = (b: ManifestBlock) => b.bt_kind !== undefined && b.bt_kind !== "none";

// The key a block of this kind is written with in a graph file; the others do not go in `blocks:`
const GRAPH_KEY: Record<string, string> = {
  algorithm: "algorithm",
  driver: "driver",
  device: "device",
  ros_input: "ros",
  ros_output: "ros",
  ros_service_in: "ros",
  ros_service_out: "ros",
};

export const FILE_RESOURCE = "fw/File";
export type RosBinding = {
  topics: [string, string][];
  service: { name: string; timeout: string | null } | null;
  files?: string[]; // bags:// URIs
};

export function readManifest(stdout: string): Manifest | string {
  let doc: {
    fw_manifest?: unknown;
    packages?: {
      package: string;
      blocks: ManifestBlock[];
      params?: ParamsSchema[];
      types?: { name: string; wire: string | null; stamped?: boolean; enum?: string[] | null }[];
      libraries?: { validators?: string[] }[];
    }[];
    builtin?: ManifestBlock[];
    bt_builtins?: BtBuiltin[];
  };
  try {
    doc = JSON.parse(stdout);
  } catch {
    return "fw manifest gave no result";
  }
  if ((doc.fw_manifest !== 1 && doc.fw_manifest !== 2) || !Array.isArray(doc.packages) || !Array.isArray(doc.builtin))
    return `this editor reads fw manifest format 1 or 2, fw gave ${JSON.stringify(doc.fw_manifest)}; update the extension or fw`;

  const blocks = new Map<string, ManifestBlock>();
  const palette: PaletteItem[] = [];
  const btBlocks: ManifestBlock[] = [];
  const resourceTypes = new Map<string, string>(); // a resource type is known from the blocks that use it
  const read = (group: string, list: ManifestBlock[]) => {
    for (const b of list) {
      blocks.set(b.name, { ...b, package: group });
      if (isBtBlock(b)) btBlocks.push({ ...b, package: group });
      const key = GRAPH_KEY[b.kind];
      if (key && !isBtBlock(b)) palette.push({ group, section: key, key, name: b.name });
      for (const r of b.resources) if (!resourceTypes.has(r.type)) resourceTypes.set(r.type, group);
    }
  };
  const params = new Map<string, ParamsSchema>();
  const wires = new Map<string, string>();
  const stamped = new Map<string, boolean>();
  const enums = new Map<string, string[]>();
  const validators = new Map<string, string>();
  for (const p of doc.packages) {
    read(p.package, p.blocks);
    for (const s of Array.isArray(p.params) ? p.params : []) if (!params.has(s.type)) params.set(s.type, s);
    for (const t of Array.isArray(p.types) ? p.types : []) {
      if (t.wire && !wires.has(t.name)) wires.set(t.name, t.wire);
      if (typeof t.stamped === "boolean" && !stamped.has(t.name)) stamped.set(t.name, t.stamped);
      if (Array.isArray(t.enum) && !enums.has(t.name)) enums.set(t.name, t.enum);
    }
    for (const l of Array.isArray(p.libraries) ? p.libraries : [])
      for (const v of l.validators ?? []) if (!validators.has(v)) validators.set(v, p.package);
  }
  read("built-in", doc.builtin);
  for (const [type, group] of resourceTypes) palette.push({ group, section: "resource", key: "resource", name: type });
  return {
    blocks,
    palette,
    btBuiltins: Array.isArray(doc.bt_builtins) ? doc.bt_builtins : [],
    btBlocks,
    params,
    wires,
    stamped,
    enums,
    validators,
  };
}

export type ManifestOutcome = { manifest: Manifest; failure: null } | { manifest: null; failure: string };

export async function runManifest(cwd: string, env: NodeJS.ProcessEnv, signal: AbortSignal): Promise<ManifestOutcome> {
  const run = await runFw(["manifest"], { cwd, env, signal });
  const fail = (failure: string): ManifestOutcome => ({ manifest: null, failure });
  switch (run.kind) {
    case "timeout":
      return fail("fw manifest did not finish in time");
    case "not_found":
      return fail("fw is not on the PATH after sourcing the setup script");
    case "failed":
      return fail(`could not run fw manifest: ${run.message}`);
  }
  if (run.signal || run.code !== 0) return fail(`fw manifest failed: ${lastLine(run.stderr)}`);
  const read = readManifest(run.stdout);
  return typeof read === "string" ? fail(read) : { manifest: read, failure: null };
}

// The prefixes of AMENT_PREFIX_PATH other than the project's own install folder (which manifestStamp reads by its own
// layouts): /opt/fw, /opt/ros/<distro> and other overlays, where apt-get install / remove adds or takes a package
export function amentPrefixes(env: NodeJS.ProcessEnv | undefined, install = ""): string[] {
  const own = install ? path.resolve(install) : "";
  const out: string[] = [];
  for (const p of (env?.AMENT_PREFIX_PATH ?? "").split(":")) {
    if (!p) continue;
    const abs = path.resolve(p);
    if (own && (abs === own || abs.startsWith(own + path.sep))) continue;
    if (!out.includes(abs)) out.push(abs);
  }
  return out;
}

// What a build leaves, by where colcon puts it: install/share/<pkg>/ when merged, install/<pkg>/share/<pkg>/ when not;
// and, for each of `prefixes` (amentPrefixes), <prefix>/share/<pkg>/: an installed package.
// Read by asking every so often: VS Code's recursive file watcher did not fire on Linux in a container.
export function manifestStamp(install: string, prefixes: readonly string[] = []): string {
  const entries = (dir: string) => {
    try {
      return fs.readdirSync(dir);
    } catch {
      return [];
    }
  };
  const shares = [
    path.join(install, "share"),
    ...entries(install).map((p) => path.join(install, p, "share")),
    ...prefixes.map((p) => path.join(p, "share")),
  ];
  const stamps: string[] = [];
  for (const share of shares) {
    for (const pkg of entries(share)) {
      const file = path.join(share, pkg, "fw_manifest.json");
      try {
        const stat = fs.statSync(file);
        stamps.push(`${file}:${stat.mtimeMs}:${stat.size}`);
      } catch {
        // Not a package with blocks
      }
    }
  }
  return stamps.sort().join("\n");
}
