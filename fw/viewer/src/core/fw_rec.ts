// The recordings as fw rec finds and manages them: every place they can be (the project's out/runs,
// FW_RUNTIME_DIR's, ~/.local/share/fw/<package>'s), and mv, rm, note and recover. Used when fw is there: the window's
// PATH, or the project's setup script (fw.setupScript, as the graph editor reads it); without it the view reads the
// project's out/ alone (sessions.ts). No vscode here: the unit tests run it.
import { spawn } from "node:child_process";
import * as fs from "node:fs";
import * as path from "node:path";

const TIMEOUT_MS = 30_000;

export interface RecSession {
  session: string;
  dir: string;
  location: string; // the runtime folder it is in
  location_kind: "project" | "env" | "installed" | "given";
  start: string; // ISO, local
  graph: string;
  boxes: Record<string, number>;
  length_s: number;
  size: number;
  git: string;
  state: "done" | "recording" | "interrupted";
  changed: boolean;
  note: string; // the first line of its notes
}

export interface RecList {
  sessions: RecSession[];
  unsessioned: { path: string; location: string; time: string; size: number }[];
  locations: { path: string; kind: RecSession["location_kind"]; runs: string }[];
}

export type Fw = { fw: string; env: NodeJS.ProcessEnv };

// The fw on a PATH, or null
export function fwOnPath(env: NodeJS.ProcessEnv): string | null {
  for (const dir of (env.PATH ?? "").split(path.delimiter)) {
    if (!dir) continue;
    const f = path.join(dir, "fw");
    try {
      fs.accessSync(f, fs.constants.X_OK);
      if (fs.statSync(f).isFile()) return f;
    } catch {
      // not here
    }
  }
  return null;
}

// The window's environment with the setup script on top, when it is there
function sourced(script: string): Promise<NodeJS.ProcessEnv | null> {
  return new Promise((resolve) => {
    const child = spawn("bash", ["-c", 'source "$0" >&2 && exec env -0', script], {
      timeout: TIMEOUT_MS,
      killSignal: "SIGKILL",
    });
    let out = "";
    child.stdout.setEncoding("utf8").on("data", (d) => (out += d));
    child.stderr.resume();
    child.on("error", () => resolve(null));
    child.on("close", (code) => {
      if (code !== 0) return resolve(null);
      const env: NodeJS.ProcessEnv = {};
      for (const entry of out.split("\0")) {
        const eq = entry.indexOf("=");
        if (eq > 0) env[entry.slice(0, eq)] = entry.slice(eq + 1);
      }
      resolve(env);
    });
  });
}

// fw and its environment: the window's PATH first, then the setup scripts given (the workspace folders')
export async function findFw(scripts: string[], base: NodeJS.ProcessEnv = process.env): Promise<Fw | null> {
  const direct = fwOnPath(base);
  if (direct) return { fw: direct, env: base };
  for (const script of scripts) {
    if (!fs.existsSync(script)) continue;
    const env = await sourced(script);
    const fw = env ? fwOnPath(env) : null;
    if (fw && env) return { fw, env };
  }
  return null;
}

function runFw(fw: Fw, args: string[], cwd: string): Promise<{ code: number; stdout: string; stderr: string }> {
  return new Promise((resolve) => {
    const child = spawn(fw.fw, args, { cwd, env: fw.env, timeout: TIMEOUT_MS, killSignal: "SIGKILL" });
    let stdout = "";
    let stderr = "";
    child.stdout.setEncoding("utf8").on("data", (d) => (stdout += d));
    child.stderr.setEncoding("utf8").on("data", (d) => (stderr += d));
    child.on("error", (e) => resolve({ code: -1, stdout, stderr: e.message }));
    child.on("close", (code) => resolve({ code: code ?? -1, stdout, stderr }));
  });
}

// fw rec list --json of a project; a string: why not
export async function recList(fw: Fw, root: string): Promise<RecList | string> {
  const r = await runFw(fw, ["rec", "list", "--json", "--root", root], root);
  if (r.code !== 0) return r.stderr.trim() || `fw rec list ended with ${r.code}`;
  try {
    const doc = JSON.parse(r.stdout) as Partial<RecList>;
    if (!Array.isArray(doc.sessions)) return "fw rec list gave no sessions";
    return { sessions: doc.sessions, unsessioned: doc.unsessioned ?? [], locations: doc.locations ?? [] };
  } catch {
    return "fw rec list gave no JSON";
  }
}

// One action on a session, in its own place: mv <new>, rm, note <text>, recover
export async function recAction(
  fw: Fw,
  s: RecSession,
  root: string,
  op: "mv" | "rm" | "note" | "recover",
  arg?: string,
): Promise<string | null> {
  const args = [
    "rec",
    op,
    s.session,
    ...(arg !== undefined ? [arg] : []),
    ...(op === "rm" ? ["--yes"] : []),
    "--runtime-dir",
    s.location,
    "--root",
    root,
  ];
  const r = await runFw(fw, args, root);
  return r.code === 0 ? null : r.stderr.trim() || r.stdout.trim() || `fw rec ${op} ended with ${r.code}`;
}

// A place's recordings, for the view: the project's of each workspace folder, then the others that have any
export interface Place {
  location: string;
  kind: RecSession["location_kind"];
  folder: string | null; // the workspace folder whose project it is
  root: string; // the project fw rec ran in (for its actions)
  sessions: RecSession[];
  unsessioned: RecList["unsessioned"];
}

export function placesOf(lists: { folder: string; list: RecList }[]): Place[] {
  const by = new Map<string, Place>();
  for (const { folder, list } of lists) {
    for (const l of list.locations) {
      if (!by.has(l.path))
        by.set(l.path, {
          location: l.path,
          kind: l.kind,
          folder: l.kind === "project" ? folder : null,
          root: folder,
          sessions: [],
          unsessioned: [],
        });
    }
    for (const s of list.sessions) {
      const p = by.get(s.location);
      if (p && !p.sessions.some((x) => x.dir === s.dir)) p.sessions.push(s);
    }
    for (const f of list.unsessioned) {
      const p = by.get(f.location);
      if (p && !p.unsessioned.some((x) => x.path === f.path)) p.unsessioned.push(f);
    }
  }
  const order = { project: 0, given: 1, env: 2, installed: 3 };
  return [...by.values()]
    .filter((p) => p.kind === "project" || p.sessions.length > 0 || p.unsessioned.length > 0)
    .sort((a, b) => order[a.kind] - order[b.kind]);
}

// What a place is called in the view: its folder, FW_RUNTIME_DIR, or the package's runtime folder
export function placeLabel(p: Place, home: string): string {
  if (p.kind === "project") return p.folder ? path.basename(p.folder) : p.location;
  if (p.kind === "env") return "FW_RUNTIME_DIR";
  const rel = home && p.location.startsWith(home + path.sep) ? "~" + p.location.slice(home.length) : p.location;
  return rel;
}
