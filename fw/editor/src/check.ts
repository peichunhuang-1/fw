// fw check --json in a child process, so that a block crashing while it loads stays there
import * as path from "node:path";
import type {
  Elsewhere,
  Problem,
  SharedRobotView,
  SimPort,
  Target,
  ThreadBudget,
  WorldResource,
} from "../shared/protocol";
import type { Reliability } from "../shared/ros_topics";
import type { TreeInfo } from "../shared/tree_info";
import { FW_TIMEOUT_MS, lastLine, runFw } from "./fw_process";

// line: from 1; 0 when it has no place in the file
export type CheckDiagnostic = Problem;

// The world of a graph with sim: as fw check read its robot.yaml, and the ports of its devices and drivers a binding
// may name (by block)
export interface SimInfo {
  robot: string; // absolute
  name: string;
  instance: string;
  mode: string;
  resources: WorldResource[];
  ports: Record<string, SimPort[]>;
}

// The graph's robots as fw check read them: name in the graph, kind, robot.yaml, instance, and
// the hardware of its robot.yaml (null: named only, or the file did not read); shared: whether it is the shared robot
export interface RobotInfo {
  name: string;
  kind: string;
  file: string;
  instance: string;
  hardware: { name: string; value: string; unit: string; doc: string }[] | null;
  shared?: SharedRobotView | null;
}

// A block's FW_HARDWARE input, field by field as fw check read its robot's hardware: the entry
// each field reads (mapped: the block's hardware: names it), the value it gets in the field's unit or why none, the
// nearest entry that would fill it when the robot has no such name, and every entry that would, with its value
export interface HardwareInfo {
  block: string;
  port: string;
  type: string;
  robot: string;
  fields: {
    field: string;
    unit: string;
    entry: string;
    mapped: boolean;
    value: string;
    problem: string;
    closest: string;
    fits: { entry: string; value: string }[];
  }[];
}

// A top-level sub-graph instance's config pin, as fw check read it: the overrides file
// connected to it (null: none, the defaults), and each config file the instance reads: its key in the overrides file,
// where its default is, whether that default is an installed package's (read-only), and the keys the overrides set
export interface InstanceConfig {
  name: string;
  overrides: string | null;
  files: { key: string; uri: string; default_path: string; read_only: boolean; overridden_keys: string[] }[];
}

// A sub-graph file fw read, and the sha256 of its text
export interface SubFile {
  file: string;
  sha256: string;
}

// A sub-graph instance's ports as what runs names them (fw check's flattened names, block.port): each input feeds one or
// more inner ports, each output is one. A nested instance's are written through the instance that places it.
export interface InstancePorts {
  name: string;
  inputs: Record<string, string[]>;
  outputs: Record<string, string>;
  probes: Record<string, string[]>; // its probes: name -> the taps it turns on
  trees?: Record<string, string>; // its own behavior blocks (flattened) -> the tree file each runs (pkg://... when installed)
}

// A cross-box connection's QoS as fw check resolved it (flattened names, block.port)
export interface CheckConnection {
  from: string;
  to: string;
  from_box: string;
  to_box: string;
  link: "ros" | "shm" | null;
  reliability: Reliability;
  depth: number;
  latest: boolean;
  override: { reliability: Reliability | null; depth: number | null } | null;
  stream: number | null;
  job: boolean;
}

export interface CheckResult {
  diagnostics: CheckDiagnostic[];
  budget: ThreadBudget | null; // none when the graph does not resolve
  trees: TreeInfo[]; // the tree files read that parse
  sim: SimInfo | null; // none without sim:, or when its robot.yaml did not read
  robots: RobotInfo[];
  hardware: HardwareInfo[]; // none without a robot whose hardware is read
  subgraphs: InstanceConfig[]; // the top-level instances' config
  // Every sub-graph file the graph places, in the order fw takes them for the graph's sha256 (the box's)
  subFiles: SubFile[];
  instancePorts: InstancePorts[]; // every instance, nested ones too
  connections: CheckConnection[]; // the cross-box connections, as resolved
  targetsChecked: string[]; // the targets fw checked; none when its checks did not run
  // The graph file read (fw gives its sha256): when it did not, sim, robots, hardware and subgraphs say nothing of the
  // graph, which the editor keeps from the last check that read it
  graphRead: boolean;
}
export type CheckOutcome =
  | (CheckResult & { failure: null })
  | {
      diagnostics: null;
      budget: null;
      trees: null;
      sim: null;
      robots: null;
      hardware: null;
      subgraphs: null;
      subFiles: null;
      instancePorts: null;
      connections: null;
      targetsChecked: null;
      graphRead: null;
      failure: string;
    };

export function readCheckOutput(stdout: string): CheckResult | string {
  let doc: {
    fw_check?: unknown;
    diagnostics?: CheckDiagnostic[];
    budget?: ThreadBudget | null;
    trees?: TreeInfo[];
    sim?: SimInfo | null;
    robots?: RobotInfo[];
    hardware?: HardwareInfo[];
    targets_checked?: string[];
    connections?: CheckConnection[];
    sha256?: string;
    sub_files?: SubFile[];
    subgraphs?: {
      name: string;
      inputs?: Record<string, string[]>;
      outputs?: Record<string, string>;
      probes?: Record<string, string[]>;
      trees?: Record<string, string>;
      config?: { overrides: string | null; files: InstanceConfig["files"] } | null;
    }[];
  };
  try {
    doc = JSON.parse(stdout);
  } catch {
    return "fw check gave no result";
  }
  if (doc.fw_check !== 1 || !Array.isArray(doc.diagnostics))
    return `this editor reads fw check format 1, fw gave ${JSON.stringify(doc.fw_check)}; update the extension or fw`;
  const sim = doc.sim && Array.isArray(doc.sim.resources) ? { ...doc.sim, ports: doc.sim.ports ?? {} } : null;
  return {
    diagnostics: doc.diagnostics,
    budget: doc.budget ?? null,
    trees: Array.isArray(doc.trees) ? doc.trees : [],
    sim,
    robots: Array.isArray(doc.robots) ? doc.robots : [],
    hardware: Array.isArray(doc.hardware) ? doc.hardware : [],
    subgraphs: (Array.isArray(doc.subgraphs) ? doc.subgraphs : []).flatMap((s) =>
      s.config
        ? [
            {
              name: s.name,
              overrides: s.config.overrides ?? null,
              files: Array.isArray(s.config.files) ? s.config.files : [],
            },
          ]
        : [],
    ),
    subFiles: Array.isArray(doc.sub_files) ? doc.sub_files : [],
    instancePorts: (Array.isArray(doc.subgraphs) ? doc.subgraphs : []).map((s) => ({
      name: s.name,
      inputs: s.inputs ?? {},
      outputs: s.outputs ?? {},
      probes: s.probes ?? {},
      trees: s.trees ?? {},
    })),
    connections: Array.isArray(doc.connections) ? doc.connections : [],
    targetsChecked: Array.isArray(doc.targets_checked) ? doc.targets_checked : [],
    graphRead: doc.sha256 !== "",
  };
}

// What the canvas and Problems show under a target: what it found, or both did, or what no target
// was checked for; what only the other target found is counted for its side of the Real | Sim switch. Under a target
// fw did not check (Sim with no world yet), everything shows: there is nothing to compare.
export function forTarget(
  diagnostics: Problem[],
  targetsChecked: string[],
  target: Target,
): { shown: Problem[]; elsewhere: Elsewhere | null } {
  if (!targetsChecked.includes(target)) return { shown: diagnostics, elsewhere: null };
  const other: Target = target === "real" ? "sim" : "real";
  const shown: Problem[] = [];
  let errors = 0;
  let warnings = 0;
  for (const d of diagnostics) {
    if (!d.targets || d.targets.length === 0 || d.targets.includes(target)) shown.push(d);
    else if (d.severity === "error") errors++;
    else if (d.severity === "warning") warnings++;
  }
  return { shown, elsewhere: errors + warnings > 0 ? { target: other, errors, warnings } : null };
}

export async function runCheck(
  file: string,
  text: string,
  env: NodeJS.ProcessEnv,
  signal: AbortSignal,
  timeoutMs = FW_TIMEOUT_MS,
): Promise<CheckOutcome> {
  return runCheckWith(["check", "--json", "--stdin", file], file, text, env, signal, timeoutMs);
}

// A graph with the unsaved text of tree files it may use (paths relative to graphs/): what fw reads of those
// files comes from here, not the disk
export async function runGraphCheckFiles(
  file: string,
  text: string,
  trees: Record<string, string>,
  env: NodeJS.ProcessEnv,
  signal: AbortSignal,
  timeoutMs = FW_TIMEOUT_MS,
): Promise<CheckOutcome> {
  return runCheckWith(
    ["check", "--json", "--stdin-files", file],
    file,
    JSON.stringify({ graph: text, files: trees }),
    env,
    signal,
    timeoutMs,
  );
}

// A tree file alone: parsed only, with the unsaved text of tree files (paths relative to graphs/)
export async function runTreeCheck(
  file: string,
  unsaved: Record<string, string>,
  env: NodeJS.ProcessEnv,
  signal: AbortSignal,
  timeoutMs = FW_TIMEOUT_MS,
): Promise<CheckOutcome> {
  return runCheckWith(
    ["check", "--json", "--stdin-files", "--tree", file],
    file,
    JSON.stringify({ files: unsaved }),
    env,
    signal,
    timeoutMs,
  );
}

async function runCheckWith(
  args: string[],
  file: string,
  stdin: string,
  env: NodeJS.ProcessEnv,
  signal: AbortSignal,
  timeoutMs: number,
): Promise<CheckOutcome> {
  const run = await runFw(args, { cwd: path.dirname(file), env, signal, stdin, timeoutMs });
  const fail = (failure: string): CheckOutcome => ({
    diagnostics: null,
    budget: null,
    trees: null,
    sim: null,
    robots: null,
    hardware: null,
    subgraphs: null,
    subFiles: null,
    instancePorts: null,
    connections: null,
    targetsChecked: null,
    graphRead: null,
    failure,
  });
  switch (run.kind) {
    case "timeout":
      return fail(`fw check did not finish within ${timeoutMs / 1000} s`);
    case "not_found":
      return fail("fw is not on the PATH after sourcing the setup script");
    case "failed":
      return fail(`could not run fw check: ${run.message}`);
  }
  if (run.signal)
    return fail(`fw check ended with ${run.signal} (a block crashing while it loads?): ${lastLine(run.stderr)}`);
  const read = readCheckOutput(run.stdout);
  if (typeof read !== "string") return { ...read, failure: null };
  return fail(`${read} (exit code ${run.code}): ${lastLine(run.stderr)}`);
}

// An instance's ports down to the blocks that run: through each nested instance an inner port names, in turn
export function runningPorts(
  instances: InstancePorts[],
  name: string,
): { inputs: Record<string, string[]>; outputs: Record<string, string> } | null {
  const byName = new Map(instances.map((i) => [i.name, i]));
  const top = byName.get(name);
  if (!top) return null;
  const split = (ref: string) => {
    const dot = ref.indexOf(".");
    return dot < 0 ? null : { node: ref.slice(0, dot), port: ref.slice(dot + 1) };
  };
  const source = (ref: string, depth = 0): string => {
    const at = split(ref);
    const inner = at ? byName.get(at.node)?.outputs[at.port] : undefined;
    return inner === undefined || depth > 64 ? ref : source(inner, depth + 1);
  };
  const targets = (ref: string, depth = 0): string[] => {
    const at = split(ref);
    const inner = at ? byName.get(at.node)?.inputs[at.port] : undefined;
    return inner === undefined || depth > 64 ? [ref] : inner.flatMap((r) => targets(r, depth + 1));
  };
  const inputs: Record<string, string[]> = {};
  for (const [port, ends] of Object.entries(top.inputs)) inputs[port] = ends.flatMap((r) => targets(r));
  const outputs: Record<string, string> = {};
  for (const [port, end] of Object.entries(top.outputs)) outputs[port] = source(end);
  return { inputs, outputs };
}
