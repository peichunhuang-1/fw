// New block's questions (§6 M6 / M8 supplement B1, B4): what the block's ports are, as the graph or the tree needs them,
// and nothing of what it does inside. The same answers give the same fw scaffold arguments, and so the same file. No VS Code here.

// One row of fw types --json (A1)
export type TypeRow = {
  id: string;
  source: string;
  group: string;
  wire: string | null;     // null: it cannot cross boxes
  cpp: string | null;
  header: string | null;
  enum: string[] | null;
};

export function readTypes(stdout: string): TypeRow[] | string {
  let doc: { fw_types?: number; types?: TypeRow[] };
  try {
    doc = JSON.parse(stdout);
  } catch {
    return "fw types gave no result";
  }
  if (doc.fw_types !== 1 || !Array.isArray(doc.types)) return "fw types speaks another format than 1: update the editor or fw";
  return doc.types;
}

// What the picker shows of a type: its group says where it comes from, and what is in the box only says so
export function typeLabel(t: TypeRow): { label: string; description: string } {
  const where = t.wire === null ? "in this box only" : t.wire === t.id ? "" : t.wire;
  return { label: t.id, description: [t.cpp ?? "", where].filter(Boolean).join(" · ") };
}

// A type ID typed by hand: fw scaffold reads <port>=<type>:<role>, so a ':' is a C++ name's '::' only (the ID of
// parameters is their C++ name)
export function typeIdProblem(v: string): string | null {
  return /^(?:[^\s:]|::)+$/.test(v) ? null : "a type ID: no spaces, and ':' only as '::'";
}

export type GraphKind = "algorithm" | "driver" | "effector" | "sampler";
export type LeafKind = "bt_action" | "bt_stateful" | "bt_condition";  // a BT leaf: it runs in tree files only
export type BlockKind = GraphKind | LeafKind;
export const isLeafKind = (k: BlockKind): k is LeafKind => k.startsWith("bt_");
export type InputRole = "trigger" | "latest" | "sync";
export type Access = "read" | "write";
export type NewPort = { name: string; type: string };

export type Choice<T extends string> = { value: T; label: string; description?: string };

// How the questions are asked: undefined is a cancel, and cancelling any of them writes nothing
export interface Asker {
  pick<T extends string>(title: string, choices: Choice<T>[]): Promise<T | undefined>;
  ask(prompt: string, placeHolder: string, problem: (value: string) => string | null): Promise<string | undefined>;
  pickType(title: string): Promise<string | undefined>;
}

const IDENTIFIER = /^[A-Za-z_][A-Za-z0-9_]*$/;
const TREE_WORDS = ["name", "child", "children"];  // a tree file's own keys: no BT leaf's port is called so

// The same rule as fw scaffold's --period: a whole number above 0 and its unit
export function periodProblem(v: string): string | null {
  const m = /^(\d+)(ns|us|ms|s)$/.exec(v.trim());
  return m && Number(m[1]) > 0 ? null : "a whole number above 0 and ns, us, ms or s, as 100ms";
}

type Answers = {
  inputs: (NewPort & { role: InputRole; fixed?: boolean })[];  // fixed: its role is not asked (the parameters are latest)
  outputs: NewPort[];
  inouts: NewPort[];
  resources: (NewPort & { access: Access })[];
  period: string | null;
  asClass: boolean;
  emergency?: NewPort;                            // an effector's ON_EMERGENCY port (§4.7)
  watchdogs?: { port: string; period: string }[];  // an effector's WATCHDOG per command port
};

export function scaffoldArgsOf(kind: BlockKind, name: string, a: Answers): string[] {
  const args = ["scaffold", name, "--kind", kind];
  for (const i of a.inputs) args.push("--input", kind === "driver" ? `${i.name}=${i.type}` : `${i.name}=${i.type}:${i.role}`);
  for (const o of a.outputs) args.push("--output", `${o.name}=${o.type}`);
  for (const o of a.inouts) args.push("--inout", `${o.name}=${o.type}`);
  for (const r of a.resources) args.push("--resource", `${r.name}=${r.type}:${r.access}`);
  if (a.emergency) args.push("--emergency", `${a.emergency.name}=${a.emergency.type}`);
  for (const w of a.watchdogs ?? []) args.push("--watchdog", `${w.port}=${w.period.trim()}`);
  if (a.period !== null) args.push("--period", a.period.trim());
  if (a.asClass) args.push("--class");
  return args;
}

const ROLES: Choice<InputRole>[] = [
  { value: "trigger", label: "trigger", description: "runs it when a value comes" },
  { value: "latest", label: "latest", description: "the newest value, read when something else runs it" },
  { value: "sync", label: "sync", description: "runs it when the sync inputs have values of the same time" },
];

// The fw scaffold arguments of the answers, or null when a question was cancelled
export async function askNewBlock(kind: BlockKind, name: string, asker: Asker): Promise<string[] | null> {
  const a: Answers = { inputs: [], outputs: [], inouts: [], resources: [], period: null, asClass: false };
  const leaf = isLeafKind(kind);
  const taken = () => [...a.inputs, ...a.outputs, ...a.inouts, ...a.resources, ...(a.emergency ? [a.emergency] : [])].map((p) => p.name);
  const nameProblem = (v: string) => {
    const n = v.trim();
    if (!IDENTIFIER.test(n)) return "letters, digits and _, not starting with a digit";
    if (leaf && TREE_WORDS.includes(n)) return `'${n}' is a tree file's own key: a BT leaf's port is called otherwise`;
    return taken().includes(n) ? `'${n}' is taken: a block's ports have names of their own` : null;
  };
  const portName = (what: string, hint: string) => asker.ask(`The ${what}'s name`, hint, nameProblem);
  const valid = (n: string | undefined) => (n !== undefined && nameProblem(n) === null ? n.trim() : undefined);

  type Step = "input" | "output" | "inout" | "resource" | "params" | "emergency" | "done";
  const paramsStep = (): Choice<Step>[] => taken().includes("params") ? []
    : [{ value: "params", label: "Add parameters", description: "the params input: a config:// file's values, read when it runs" }];
  for (;;) {
    const resource: Choice<Step> = { value: "resource", label: "Add a resource", description: "shared state: a map, a file" };
    const steps: Choice<Step>[] = kind === "driver"
      ? [...(a.inputs.length === 0 ? [{ value: "params" as const, label: "Add parameters", description: "the params input: a config:// file's values" }] : []),
         { value: "output", label: "Add an output" }]
      : kind === "bt_condition"
      ? [{ value: "input", label: "Add an input", description: "a key it reads" }, resource]  // a condition writes nothing
      : leaf
      ? [{ value: "input", label: "Add an input", description: "a key it reads" },
         { value: "output", label: "Add an output", description: "a key it writes" },
         { value: "inout", label: "Add an inout", description: "a key it reads and changes in place" }, resource]
      : kind === "effector"  // inputs only (§4.7)
      ? [{ value: "input", label: "Add an input", description: "a command, or a value its commands read" },
         ...(a.emergency ? [] : [{ value: "emergency" as const, label: "Add an emergency input", description: "true stops it until it is activated again" }]),
         resource, ...paramsStep()]
      : kind === "sampler"  // its period starts it: its inputs are latest (§4.3 groups)
      ? [{ value: "output", label: "Add an output", description: "what it samples" },
         { value: "input", label: "Add an input", description: "a value it reads when it samples" }, resource, ...paramsStep()]
      : [{ value: "input", label: "Add an input" }, { value: "output", label: "Add an output" }, resource, ...paramsStep()];
    const ports = taken();
    steps.push({ value: "done", label: "Done", description: ports.length === 0 ? "no ports" : ports.join(", ") });
    const step = await asker.pick(`${name}: its ports`, steps);
    if (step === undefined) return null;
    // What the registration needs, said before a file is written: an effector's command, a sampler's output
    const missing = step !== "done" ? null
      : kind === "effector" && !a.inputs.some((i) => !i.fixed) ? "An effector needs a command: add an input"
      : kind === "sampler" && a.outputs.length === 0 ? "A sampler sends what it samples: add an output"
      : null;
    if (missing !== null) {
      if ((await asker.pick(missing, [{ value: "again" as const, label: "Add it" }])) === undefined) return null;
      continue;
    }
    if (step === "done") break;
    if (step === "params") {
      const type = await asker.pickType("The parameters' type (FW_PARAMS)");
      if (type === undefined) return null;
      a.inputs.push({ name: "params", type, role: "latest", fixed: true });
      continue;
    }
    const hint = { input: kind === "effector" ? "cmd" : "pose", output: kind === "sampler" ? "joints" : "cmd", inout: "path",
                   resource: kind === "effector" || kind === "sampler" ? "bus" : "map", emergency: "estop" }[step];
    const n = valid(await portName(step, hint));
    if (n === undefined) return null;
    const type = await asker.pickType(`The type of ${n}`);
    if (type === undefined) return null;
    // A BT leaf's inputs are latest: its tree ticks it, not its data
    if (step === "input") a.inputs.push({ name: n, type, role: leaf || kind === "sampler" ? "latest" : "trigger" });
    else if (step === "emergency") a.emergency = { name: n, type };
    else if (step === "output") a.outputs.push({ name: n, type });
    else if (step === "inout") a.inouts.push({ name: n, type });
    else a.resources.push({ name: n, type, access: "read" });
  }

  if (leaf) {
    // A condition only reads; a stateful action is a class of three handlers, so neither is asked
    if (kind !== "bt_condition" && !(await askAccess(a, asker))) return null;
    if (kind === "bt_stateful") return scaffoldArgsOf(kind, name, a);
    const form = await askForm(name, asker);
    if (form === undefined) return null;
    a.asClass = form === "class";
    return scaffoldArgsOf(kind, name, a);
  }

  if (kind === "algorithm") {
    // One input starts it; of several, each says. A sync input is paired with another, so one alone is asked again.
    if (a.inputs.length >= 2) {
      for (;;) {
        for (const i of a.inputs) {
          if (i.fixed) continue;
          const role = await asker.pick(`How ${i.name} is used`, ROLES);
          if (role === undefined) return null;
          i.role = role;
        }
        if (a.inputs.filter((i) => i.role === "sync").length !== 1) break;
        const again = await asker.pick("A sync input is paired with another by time stamp: one alone cannot be", [
          { value: "again", label: "Choose again" }]);
        if (again === undefined) return null;
      }
    }
    if (!(await askAccess(a, asker))) return null;
  }

  if (kind === "effector") {
    // Of several inputs, each says whether it is a command; each command may have a watchdog. Always a class (§4.7).
    if (a.inputs.filter((i) => !i.fixed).length >= 2) {
      for (;;) {
        for (const i of a.inputs) {
          if (i.fixed) continue;
          const role = await asker.pick(`How ${i.name} is used`, ROLES.filter((r) => r.value !== "sync").map((r) =>
            r.value === "trigger" ? { ...r, description: "a command: runs it when a value comes" } : r));
          if (role === undefined) return null;
          i.role = role;
        }
        if (a.inputs.some((i) => i.role === "trigger")) break;
        if ((await asker.pick("An effector needs a command: one input is trigger", [{ value: "again" as const, label: "Choose again" }])) === undefined)
          return null;
      }
    }
    a.watchdogs = [];
    for (const i of a.inputs.filter((x) => x.role === "trigger")) {
      const d = await asker.ask(`How long without a command on ${i.name} before it stops (empty: no watchdog)`, "200ms",
        (v) => (v.trim() === "" ? null : periodProblem(v)));
      if (d === undefined) return null;
      if (d.trim() !== "") a.watchdogs.push({ port: i.name, period: d.trim() });
    }
    if (!(await askAccess(a, asker))) return null;
    return scaffoldArgsOf(kind, name, a);
  }

  if (kind === "sampler") {
    if (!(await askAccess(a, asker))) return null;
    const period = await asker.ask("How often it samples outside a group (empty: none; the graph's period: or a group says)",
      "10ms", (v) => (v.trim() === "" ? null : periodProblem(v)));
    if (period === undefined) return null;
    if (period.trim() !== "") a.period = period.trim();
    const form = await askForm(name, asker);
    if (form === undefined) return null;
    a.asClass = form === "class";
    return scaffoldArgsOf(kind, name, a);
  }

  const triggers = a.inputs.filter((i) => i.role === "trigger").length;
  const synced = a.inputs.some((i) => i.role === "sync");
  if (kind === "driver" || (triggers === 0 && !synced)) {
    // Nothing else starts it: a period. A driver's loop has one of its own when none is given.
    const period = await asker.ask(kind === "driver" ? "How often its loop runs (empty: 100ms)" : "Nothing starts it but a timer: how often it runs",
      "100ms", (v) => (kind === "driver" && v.trim() === "" ? null : periodProblem(v)));
    if (period === undefined) return null;
    if (periodProblem(period) === null) a.period = period.trim();
    else if (kind === "algorithm" || period.trim() !== "") return null;
  }

  if (kind === "algorithm") {
    const sources = triggers + (synced ? 1 : 0) + (a.period !== null ? 1 : 0);
    if (sources > 1) {
      a.asClass = true;  // a function has one thing that runs it; a class gives each its own handler
    } else {
      const form = await askForm(name, asker);
      if (form === undefined) return null;
      a.asClass = form === "class";
    }
  }
  return scaffoldArgsOf(kind, name, a);
}

async function askAccess(a: Answers, asker: Asker): Promise<boolean> {
  for (const r of a.resources) {
    const access = await asker.pick(`How ${r.name} is used`, [
      { value: "read" as const, label: "read", description: "with others that read it" },
      { value: "write" as const, label: "write", description: "alone, changing it in place" }]);
    if (access === undefined) return false;
    r.access = access;
  }
  return true;
}

// A struct of the project by questions: parameters (params/, FW_PARAMS) or a type (types/, FW_REGISTER_TYPE). The same
// rules as fw scaffold's --field, said while it is typed.
export type StructKind = "params" | "type";
export type FieldType = "bool" | "int" | "double" | "string";
export function fieldDefaultProblem(type: FieldType, v: string): string | null {
  if (v === "") return null;
  if (type === "bool") return v === "true" || v === "false" ? null : "true or false";
  if (type === "int") return /^-?\d{1,9}$/.test(v) ? null : "a whole number of at most 9 digits";
  if (type === "double") return /^-?\d+(\.\d+)?$/.test(v) ? null : "a decimal number, as 0.5 or -3";
  return /[\x00-\x1f]/.test(v) ? "one line of text" : null;
}

export async function askNewStruct(kind: StructKind, name: string, asker: Pick<Asker, "pick" | "ask">): Promise<string[] | null> {
  const args = ["scaffold", name, "--kind", kind];
  const names: string[] = [];
  for (;;) {
    const step = await asker.pick(`${name}: its fields`, [
      { value: "field" as const, label: "Add a field", description: "a bool, an int, a double or a string; other types are written in the file" },
      { value: "done" as const, label: "Done", description: names.length === 0 ? "no fields" : names.join(", ") }]);
    if (step === undefined) return null;
    if (step === "done") return args;
    const n = (await asker.ask("The field's name", "gain", (v) => {
      const t = v.trim();
      if (!IDENTIFIER.test(t)) return "letters, digits and _, not starting with a digit";
      return names.includes(t) ? `'${t}' is taken` : null;
    }))?.trim();
    if (!n || !IDENTIFIER.test(n) || names.includes(n)) return null;
    const type = await asker.pick<FieldType>(`The type of ${n}`, [
      { value: "double", label: "double" }, { value: "int", label: "int" }, { value: "bool", label: "bool" }, { value: "string", label: "string" }]);
    if (type === undefined) return null;
    const hint = { double: "0.5", int: "10", bool: "false", string: "text" }[type];
    const value = await asker.ask(kind === "params" ? `The default of ${n} (empty: the config file must give it)` : `The default of ${n} (empty: none)`,
      hint, (v) => fieldDefaultProblem(type, type === "string" ? v : v.trim()));
    if (value === undefined) return null;
    const v = type === "string" ? value : value.trim();
    if (fieldDefaultProblem(type, v) !== null) return null;
    names.push(n);
    args.push("--field", v === "" ? `${n}:${type}` : `${n}:${type}=${v}`);
  }
}

const askForm = (name: string, asker: Asker) => asker.pick(`${name} as`, [
  { value: "function" as const, label: "a function", description: "no state between runs" },
  { value: "class" as const, label: "a class", description: "members keep state between runs" }]);

// What the written file still needs before it builds: TODO_ names to fill in, and the CMake / package.xml lines
export function buildNeeds(text: string): { todo: boolean; cmake: string | null } {
  const cmake = /^\/\/ (CMakeLists\.txt needs .*)$/m.exec(text)?.[1] ?? null;
  return { todo: /\bTODO_/.test(text), cmake };
}

// What fw scaffold added to CMakeLists.txt and package.xml for the file's packages, as it printed it
export function scaffoldAdded(stdout: string): string[] {
  return [...stdout.matchAll(/^fw scaffold: ((?:CMakeLists\.txt|package\.xml): added .+)$/gm)].map((m) => m[1]);
}

// <name> of package.xml
export function packageName(xml: string): string | null {
  return /<name>\s*([^<\s]+)\s*<\/name>/.exec(xml)?.[1] ?? null;
}
