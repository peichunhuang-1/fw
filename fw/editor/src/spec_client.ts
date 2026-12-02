// Subprocess client for `fw spec ...`, `fw scaffold --spec`, and `fw types` (block editor plan 2a.2).
// Security: spawns `fw` directly with fixed subcommand arrays (no shell); passes spec & unsaved files via stdin JSON;
// validates every relative path against `<projectRoot> + path.sep` to prevent directory traversal or prefix bypass.
import * as path from "node:path";
import { fwRunProblem, lastLine, runFw } from "./fw_process";
import type { FwRun } from "./fw_process";
import { checkSpecVersion } from "../shared/spec_protocol";
import type {
  SpecApplyResult,
  SpecCheckResult,
  SpecEditLevel,
  SpecListResult,
  SpecRenamePair,
  SpecScaffoldResult,
  SpecSchema,
  SpecShowResult,
  SpecTypesResult,
  VersionCheck,
} from "../shared/spec_protocol";

export type FwRunner = (
  args: string[],
  options: { cwd: string; env: NodeJS.ProcessEnv; signal: AbortSignal; stdin?: string; timeoutMs?: number },
) => Promise<FwRun>;

export type Outcome<T> = { ok: true; data: T } | { ok: false; error: string };

export interface SchemaData {
  schema: SpecSchema;
  version: Extract<VersionCheck, { ok: true }>;
}

const PROJECT_SOURCE_DIRS = [
  "drivers/",
  "algorithms/",
  "devices/",
  "types/",
  "params/",
  "filesystem/plugins/",
  "msg/",
];

// Validates that `rel` is a safe relative path strictly inside `root` (with trailing path separator check to prevent
// sibling prefix bypasses like `/ws/pkg-other` vs `/ws/pkg`).
export function isUnderProjectRoot(root: string, rel: string): boolean {
  if (!root || !rel || rel.includes("\0")) return false;
  if (path.isAbsolute(rel)) return false;
  const resolvedRoot = path.resolve(root);
  const resolved = path.resolve(resolvedRoot, rel);
  const prefix = resolvedRoot.endsWith(path.sep) ? resolvedRoot : resolvedRoot + path.sep;
  return resolved.startsWith(prefix);
}

// Converts an absolute path inside `root` into a normalized POSIX relative path, or null if outside `root`.
export function normalizeProjectRel(root: string, absPath: string): string | null {
  if (!root || !absPath || absPath.includes("\0")) return null;
  const resolvedRoot = path.resolve(root);
  const resolved = path.resolve(absPath);
  const prefix = resolvedRoot.endsWith(path.sep) ? resolvedRoot : resolvedRoot + path.sep;
  if (!resolved.startsWith(prefix)) return null;
  return path.relative(resolvedRoot, resolved).split(path.sep).join("/");
}

// Collects dirty project source and build files (headers, C++, .msg, CMakeLists.txt, package.xml) for `--stdin-files`.
export function collectUnsavedProjectFiles(
  root: string,
  docs: readonly { uri: { scheme: string; fsPath: string }; isDirty: boolean; getText(): string }[],
): Record<string, string> {
  const files: Record<string, string> = {};
  for (const doc of docs) {
    if (!doc.isDirty || doc.uri.scheme !== "file") continue;
    const rel = normalizeProjectRel(root, doc.uri.fsPath);
    if (!rel) continue;
    if (rel === "CMakeLists.txt" || rel === "package.xml") {
      files[rel] = doc.getText();
      continue;
    }
    if (!PROJECT_SOURCE_DIRS.some((d) => rel.startsWith(d))) continue;
    if (!/\.(cpp|cc|hpp|h|hh|hxx|msg)$/.test(rel)) continue;
    files[rel] = doc.getText();
  }
  return files;
}

// ---- Pure JSON parsers (unit-testable without spawning processes) ----

export function parseSchemaOutput(stdout: string): Outcome<SchemaData> {
  let doc: unknown;
  try {
    doc = JSON.parse(stdout);
  } catch {
    return { ok: false, error: "fw spec schema returned invalid JSON" };
  }
  if (!doc || typeof doc !== "object") return { ok: false, error: "fw spec schema returned a non-object" };
  const s = doc as Partial<SpecSchema>;
  if (typeof s["x-fw-version"] !== "string" || !Array.isArray(s["x-fw-kinds"]) || !s.$defs || typeof s.$defs !== "object") {
    return { ok: false, error: "fw spec schema output is missing required fields (x-fw-version, x-fw-kinds, $defs)" };
  }
  const version = checkSpecVersion(s["x-fw-version"]);
  if (!version.ok) return { ok: false, error: version.message };
  return { ok: true, data: { schema: s as SpecSchema, version } };
}

export function parseCheckOutput(stdout: string): Outcome<SpecCheckResult> {
  let doc: unknown;
  try {
    doc = JSON.parse(stdout);
  } catch {
    return { ok: false, error: "fw spec check returned invalid JSON" };
  }
  const c = doc as Partial<SpecCheckResult>;
  if (!c || typeof c !== "object" || c.fw_spec_check !== 1 || !Array.isArray(c.problems)) {
    return { ok: false, error: `unexpected fw spec check format: ${JSON.stringify(c?.fw_spec_check)}` };
  }
  const derived = c.derived
    ? {
        ...c.derived,
        writes: Array.isArray(c.derived.writes) ? c.derived.writes : [],
        files: c.derived.files && typeof c.derived.files === "object" ? c.derived.files : {},
        build: Array.isArray(c.derived.build) ? c.derived.build : [],
      }
    : null;
  const level: SpecEditLevel | undefined =
    c.level === "auto" || c.level === "listed" || c.level === "refused" ? c.level : undefined;
  return {
    ok: true,
    data: {
      fw_spec_check: 1,
      problems: c.problems,
      spec: c.spec ?? null,
      derived,
      ...(level ? { level } : {}),
      ...(Array.isArray(c.todo) ? { todo: c.todo } : {}),
    },
  };
}

export function parseApplyOutput(stdout: string): Outcome<SpecApplyResult> {
  let doc: unknown;
  try {
    doc = JSON.parse(stdout);
  } catch {
    return { ok: false, error: "fw spec apply returned invalid JSON" };
  }
  const r = doc as Partial<SpecApplyResult>;
  if (
    !r ||
    typeof r !== "object" ||
    r.fw_spec_apply !== 1 ||
    (r.level !== "auto" && r.level !== "listed" && r.level !== "refused") ||
    !Array.isArray(r.edits) ||
    !Array.isArray(r.creates)
  ) {
    return { ok: false, error: `unexpected fw spec apply format: ${JSON.stringify(r?.fw_spec_apply)}` };
  }
  const rawInstances = r.renames?.instances;
  let instances: Record<string, string[]> | undefined;
  if (rawInstances && typeof rawInstances === "object" && !Array.isArray(rawInstances)) {
    const clean: Record<string, string[]> = {};
    for (const [k, v] of Object.entries(rawInstances)) {
      if (Array.isArray(v)) clean[k] = v.filter((x): x is string => typeof x === "string");
    }
    if (Object.keys(clean).length > 0) instances = clean;
  }
  const prefix = typeof r.renames?.prefix === "string" && r.renames.prefix.length > 0 ? r.renames.prefix : undefined;
  return {
    ok: true,
    data: {
      fw_spec_apply: 1,
      level: r.level,
      edits: r.edits,
      creates: r.creates,
      renames: {
        ports: Array.isArray(r.renames?.ports) ? r.renames.ports : [],
        fields: Array.isArray(r.renames?.fields) ? r.renames.fields : [],
        ...(instances ? { instances } : {}),
        ...(prefix ? { prefix } : {}),
      },
      todo: Array.isArray(r.todo) ? r.todo : [],
      added: Array.isArray(r.added) ? r.added : [],
      unmodified_notes: Array.isArray(r.unmodified_notes) ? r.unmodified_notes : [],
      problems: Array.isArray(r.problems) ? r.problems : [],
    },
  };
}

export function parseListOutput(stdout: string): Outcome<SpecListResult> {
  let doc: unknown;
  try {
    doc = JSON.parse(stdout);
  } catch {
    return { ok: false, error: "fw spec list returned invalid JSON" };
  }
  const r = doc as Partial<SpecListResult>;
  if (!r || typeof r !== "object" || r.fw_spec_list !== 1 || !Array.isArray(r.items)) {
    return { ok: false, error: `unexpected fw spec list format: ${JSON.stringify(r?.fw_spec_list)}` };
  }
  return { ok: true, data: { fw_spec_list: 1, items: r.items } };
}

export function parseShowOutput(stdout: string): Outcome<SpecShowResult> {
  let doc: unknown;
  try {
    doc = JSON.parse(stdout);
  } catch {
    return { ok: false, error: "fw spec show returned invalid JSON" };
  }
  const r = doc as Partial<SpecShowResult>;
  if (!r || typeof r !== "object" || r.fw_spec_show !== 1 || !Array.isArray(r.items) || typeof r.file !== "string") {
    return { ok: false, error: `unexpected fw spec show format: ${JSON.stringify(r?.fw_spec_show)}` };
  }
  return { ok: true, data: { fw_spec_show: 1, file: r.file, items: r.items } };
}

export function parseScaffoldOutput(stdout: string): Outcome<SpecScaffoldResult> {
  let doc: unknown;
  try {
    doc = JSON.parse(stdout);
  } catch {
    return { ok: false, error: "fw scaffold --spec --json returned invalid JSON" };
  }
  const r = doc as Partial<SpecScaffoldResult>;
  if (!r || typeof r !== "object" || !Array.isArray(r.wrote) || !Array.isArray(r.added) || !Array.isArray(r.left)) {
    return { ok: false, error: "unexpected fw scaffold --spec --json output" };
  }
  return { ok: true, data: { wrote: r.wrote, added: r.added, left: r.left } };
}

export function parseTypesOutput(stdout: string): Outcome<SpecTypesResult> {
  let doc: unknown;
  try {
    doc = JSON.parse(stdout);
  } catch {
    return { ok: false, error: "fw types returned invalid JSON" };
  }
  const r = doc as Partial<SpecTypesResult>;
  if (!r || typeof r !== "object" || r.fw_types !== 1 || !Array.isArray(r.types)) {
    return { ok: false, error: `unexpected fw types format: ${JSON.stringify(r?.fw_types)}` };
  }
  return {
    ok: true,
    data: {
      fw_types: 1,
      types: r.types,
      services: Array.isArray(r.services) ? r.services : [],
      errors: Array.isArray(r.errors) ? r.errors : [],
    },
  };
}

function validateUnsaved(root: string, files?: Record<string, string>): Outcome<Record<string, string>> {
  const safe: Record<string, string> = {};
  if (!files) return { ok: true, data: safe };
  for (const [rel, text] of Object.entries(files)) {
    if (!isUnderProjectRoot(root, rel)) {
      return { ok: false, error: `unsaved file path '${rel}' escapes the project root` };
    }
    safe[rel] = text;
  }
  return { ok: true, data: safe };
}

export class SpecClient {
  private schemaCache = new Map<string, Promise<Outcome<SchemaData>>>();
  private typesCache = new Map<string, SpecTypesResult>();
  private typesInFlight = new Map<string, Promise<Outcome<SpecTypesResult>>>();

  constructor(private runner: FwRunner = runFw) {}

  clearCache(): void {
    this.schemaCache.clear();
    this.typesCache.clear();
    this.typesInFlight.clear();
  }

  invalidateTypes(): void {
    this.typesCache.clear();
    this.typesInFlight.clear();
  }

  private cacheKey(root: string, env: NodeJS.ProcessEnv): string {
    return `${env.PATH ?? ""}\0${root}`;
  }

  cachedTypes(root: string, env: NodeJS.ProcessEnv): SpecTypesResult | null {
    return this.typesCache.get(this.cacheKey(root, env)) ?? null;
  }

  warm(root: string, env: NodeJS.ProcessEnv, signal?: AbortSignal): void {
    void this.schema(root, env, signal);
    const key = this.cacheKey(root, env);
    if (!this.typesCache.has(key) && !this.typesInFlight.has(key)) {
      void this.types(root, env, undefined, signal ?? new AbortController().signal);
    }
  }

  schema(root: string, env: NodeJS.ProcessEnv, signal?: AbortSignal): Promise<Outcome<SchemaData>> {
    const key = this.cacheKey(root, env);
    const hit = this.schemaCache.get(key);
    if (hit) return hit;
    const p = this.loadSchema(root, env, signal ?? new AbortController().signal).then((res) => {
      if (!res.ok) this.schemaCache.delete(key);
      return res;
    });
    this.schemaCache.set(key, p);
    return p;
  }

  private async loadSchema(root: string, env: NodeJS.ProcessEnv, signal: AbortSignal): Promise<Outcome<SchemaData>> {
    const args = ["spec", "schema", "--json"];
    const run = await this.runner(args, { cwd: root, env, signal });
    const bad = fwRunProblem(args, run);
    if (bad) return { ok: false, error: bad };
    if (run.kind !== "ended") return { ok: false, error: "fw spec schema did not finish" };
    return parseSchemaOutput(run.stdout);
  }

  async check(
    root: string,
    env: NodeJS.ProcessEnv,
    spec: Record<string, unknown>,
    unsavedFiles: Record<string, string> | undefined,
    signal: AbortSignal,
    edit?: { target: string; renames?: SpecRenamePair[] },
  ): Promise<Outcome<SpecCheckResult>> {
    if (edit) {
      const hash = edit.target.indexOf("#");
      const relFile = hash >= 0 ? edit.target.slice(0, hash) : edit.target;
      if (!isUnderProjectRoot(root, relFile)) {
        return { ok: false, error: `target path '${relFile}' escapes the project root` };
      }
    }
    const validated = validateUnsaved(root, unsavedFiles);
    if (!validated.ok) return validated;
    const hasFiles = Object.keys(validated.data).length > 0;
    const hasRenames = Boolean(edit?.renames && edit.renames.length > 0);
    const useStdinEnvelope = hasFiles || hasRenames;
    const args = [
      "spec",
      "check",
      "--json",
      ...(edit ? ["--edit", edit.target] : []),
      ...(useStdinEnvelope ? ["--stdin-files"] : []),
      "--root",
      root,
    ];
    const stdin = useStdinEnvelope
      ? JSON.stringify({ spec, files: validated.data, ...(hasRenames ? { renames: edit!.renames } : {}) })
      : JSON.stringify(spec);
    const run = await this.runner(args, { cwd: root, env, signal, stdin });
    if (run.kind !== "ended") return { ok: false, error: fwRunProblem(args, run) ?? "fw spec check failed" };
    if (run.signal || (run.code !== 0 && run.code !== 1)) {
      return { ok: false, error: fwRunProblem(args, run) ?? lastLine(run.stderr) };
    }
    return parseCheckOutput(run.stdout);
  }

  async apply(
    root: string,
    env: NodeJS.ProcessEnv,
    target: string,
    spec: Record<string, unknown>,
    renames: SpecRenamePair[],
    unsavedFiles: Record<string, string> | undefined,
    signal: AbortSignal,
  ): Promise<Outcome<SpecApplyResult>> {
    const hash = target.indexOf("#");
    const relFile = hash >= 0 ? target.slice(0, hash) : target;
    if (!isUnderProjectRoot(root, relFile)) {
      return { ok: false, error: `target path '${relFile}' escapes the project root` };
    }
    const validated = validateUnsaved(root, unsavedFiles);
    if (!validated.ok) return validated;
    const args = ["spec", "apply", target, "--edits", "--json", "--stdin-files", "--root", root];
    const stdin = JSON.stringify({ spec, files: validated.data, renames });
    const run = await this.runner(args, { cwd: root, env, signal, stdin });
    if (run.kind !== "ended") return { ok: false, error: fwRunProblem(args, run) ?? "fw spec apply failed" };
    if (run.signal || (run.code !== 0 && run.code !== 1)) {
      return { ok: false, error: fwRunProblem(args, run) ?? lastLine(run.stderr) };
    }
    return parseApplyOutput(run.stdout);
  }

  async scaffoldEdits(
    root: string,
    env: NodeJS.ProcessEnv,
    spec: Record<string, unknown>,
    unsavedFiles: Record<string, string> | undefined,
    signal: AbortSignal,
  ): Promise<Outcome<SpecApplyResult>> {
    const validated = validateUnsaved(root, unsavedFiles);
    if (!validated.ok) return validated;
    const args = ["scaffold", "--spec", "-", "--edits", "--json", "--stdin-files", "--root", root];
    const stdin = JSON.stringify({ spec, files: validated.data });
    const run = await this.runner(args, { cwd: root, env, signal, stdin });
    if (run.kind !== "ended") return { ok: false, error: fwRunProblem(args, run) ?? "fw scaffold failed" };
    if (run.signal || (run.code !== 0 && run.code !== 1)) {
      return { ok: false, error: fwRunProblem(args, run) ?? lastLine(run.stderr) };
    }
    return parseApplyOutput(run.stdout);
  }

  async list(
    root: string,
    env: NodeJS.ProcessEnv,
    unsavedFiles: Record<string, string> | undefined,
    signal: AbortSignal,
  ): Promise<Outcome<SpecListResult>> {
    const validated = validateUnsaved(root, unsavedFiles);
    if (!validated.ok) return validated;
    const hasFiles = Object.keys(validated.data).length > 0;
    const args = ["spec", "list", "--json", ...(hasFiles ? ["--stdin-files"] : []), "--root", root];
    const stdin = hasFiles ? JSON.stringify({ files: validated.data }) : "";
    const run = await this.runner(args, { cwd: root, env, signal, stdin });
    const bad = fwRunProblem(args, run);
    if (bad) return { ok: false, error: bad };
    if (run.kind !== "ended") return { ok: false, error: "fw spec list did not finish" };
    return parseListOutput(run.stdout);
  }

  async show(
    root: string,
    env: NodeJS.ProcessEnv,
    target: string,
    unsavedFiles: Record<string, string> | undefined,
    signal: AbortSignal,
  ): Promise<Outcome<SpecShowResult>> {
    const hash = target.indexOf("#");
    const relFile = hash >= 0 ? target.slice(0, hash) : target;
    if (!isUnderProjectRoot(root, relFile)) {
      return { ok: false, error: `target path '${relFile}' escapes the project root` };
    }
    const validated = validateUnsaved(root, unsavedFiles);
    if (!validated.ok) return validated;
    const hasFiles = Object.keys(validated.data).length > 0;
    const args = ["spec", "show", target, "--json", ...(hasFiles ? ["--stdin-files"] : []), "--root", root];
    const stdin = hasFiles ? JSON.stringify({ files: validated.data }) : "";
    const run = await this.runner(args, { cwd: root, env, signal, stdin });
    const bad = fwRunProblem(args, run);
    if (bad) return { ok: false, error: bad };
    if (run.kind !== "ended") return { ok: false, error: "fw spec show did not finish" };
    return parseShowOutput(run.stdout);
  }

  async scaffold(
    root: string,
    env: NodeJS.ProcessEnv,
    spec: Record<string, unknown>,
    signal: AbortSignal,
  ): Promise<Outcome<SpecScaffoldResult>> {
    const args = ["scaffold", "--spec", "-", "--json", "--root", root];
    const run = await this.runner(args, { cwd: root, env, signal, stdin: JSON.stringify(spec) });
    const bad = fwRunProblem(args, run);
    if (bad) return { ok: false, error: bad };
    if (run.kind !== "ended") return { ok: false, error: "fw scaffold did not finish" };
    return parseScaffoldOutput(run.stdout);
  }

  async types(
    root: string,
    env: NodeJS.ProcessEnv,
    unsavedFiles: Record<string, string> | undefined,
    signal: AbortSignal,
  ): Promise<Outcome<SpecTypesResult>> {
    const validated = validateUnsaved(root, unsavedFiles);
    if (!validated.ok) return validated;
    const hasFiles = Object.keys(validated.data).length > 0;
    const key = this.cacheKey(root, env);
    if (!hasFiles) {
      const inflight = this.typesInFlight.get(key);
      if (inflight) return inflight;
    }
    const runFetch = async (): Promise<Outcome<SpecTypesResult>> => {
      const args = ["types", "--json", ...(hasFiles ? ["--stdin-files"] : []), "--root", root];
      const stdin = hasFiles ? JSON.stringify({ files: validated.data }) : "";
      const run = await this.runner(args, { cwd: root, env, signal, stdin });
      const bad = fwRunProblem(args, run);
      if (bad) return { ok: false, error: bad };
      if (run.kind !== "ended") return { ok: false, error: "fw types did not finish" };
      const parsed = parseTypesOutput(run.stdout);
      if (parsed.ok && !hasFiles) {
        this.typesCache.set(key, parsed.data);
      }
      return parsed;
    };
    const p = runFetch();
    if (!hasFiles) {
      this.typesInFlight.set(key, p);
      void p.finally(() => {
        if (this.typesInFlight.get(key) === p) this.typesInFlight.delete(key);
      });
    }
    return p;
  }
}
