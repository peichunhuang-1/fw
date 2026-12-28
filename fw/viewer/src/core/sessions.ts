// A project's recordings: the sessions under out/runs/ and the files outside them, from the files
// alone, as fw rec list finds them (fw/src/rec.cpp sessions()); the viewer never runs fw
import * as fs from "node:fs/promises";
import * as path from "node:path";
import { type FileSummary, readSummary } from "./mcap";

export interface RecordingFile extends FileSummary {
  // complete: has its summary; unfinished: a .partial, still being written or cut off (only fw rec show can tell:
  // Node has no flock, and the viewer does not guess from the time it was last written)
  state: "complete" | "unfinished";
}

export interface Session {
  id: string;
  dir: string;
  start: number; // epoch ms: from its name, else the folder's mtime
  graph: string;
  files: RecordingFile[]; // the recordings with fw_run, by path
  size: number; // every file in the folder
  notes: string; // the first line of notes.md
}

export interface Recordings {
  sessions: Session[]; // newest first
  unsessioned: RecordingFile[]; // elsewhere under out/, or in runs/ without fw_run
}

const isMcap = (n: string) => n.endsWith(".mcap") || n.endsWith(".mcap.partial");

async function entries(dir: string) {
  try {
    return await fs.readdir(dir, { withFileTypes: true });
  } catch {
    return [];
  }
}

export async function fileOf(p: string): Promise<RecordingFile> {
  let s: FileSummary;
  try {
    s = await readSummary(p);
  } catch (e) {
    let size = 0;
    try {
      size = (await fs.stat(p)).size;
    } catch {
      // gone meanwhile
    }
    s = { path: p, size, summary: false, attachments: [], error: (e as Error).message };
  }
  return { ...s, state: p.endsWith(".partial") ? "unfinished" : "complete" };
}

function sessionTime(id: string): number | undefined {
  const m = /^(\d{4})(\d{2})(\d{2})-(\d{2})(\d{2})(\d{2})/.exec(id);
  if (!m) return undefined;
  const [y = 0, mo = 1, d, h, mi, s] = m.slice(1).map(Number); // none of the groups is optional
  return new Date(y, mo - 1, d, h, mi, s).getTime();
}

function graphName(file: string): string {
  let n = path.basename(file);
  for (;;) {
    const e = path.extname(n);
    if (e !== ".yaml" && e !== ".yml" && e !== ".graph") return n;
    n = n.slice(0, -e.length);
  }
}

function firstLine(notes: string): string {
  for (let l of notes.split("\n")) {
    if (l.startsWith("- ")) l = l.length > 19 ? l.slice(19) : l.slice(2); // - YYYY-mm-dd HH:MM <text>
    if (l) return l;
  }
  return "";
}

async function folderSize(dir: string): Promise<number> {
  let n = 0;
  for (const e of await entries(dir)) {
    const p = path.join(dir, e.name);
    if (e.isDirectory()) n += await folderSize(p);
    else if (e.isFile()) n += (await fs.stat(p).catch(() => ({ size: 0 }))).size;
  }
  return n;
}

// A session folder's recordings, by name (what a session opens to)
export async function sessionRecordings(dir: string): Promise<RecordingFile[]> {
  const out: RecordingFile[] = [];
  for (const e of await entries(dir)) if (e.isFile() && isMcap(e.name)) out.push(await fileOf(path.join(dir, e.name)));
  return out.sort((a, b) => (a.path < b.path ? -1 : a.path > b.path ? 1 : 0));
}

export async function listRecordings(root: string): Promise<Recordings> {
  const runs = path.join(root, "out", "runs");
  const sessions: Session[] = [];
  const unsessioned: RecordingFile[] = [];
  for (const e of await entries(runs)) {
    const p = path.join(runs, e.name);
    if (!e.isDirectory()) {
      if (isMcap(e.name)) unsessioned.push(await fileOf(p));
      continue;
    }
    const inside = await entries(p);
    if (inside.length === 0) continue; // a launch that recorded nothing
    const s: Session = { id: e.name, dir: p, start: 0, graph: "", files: [], size: await folderSize(p), notes: "" };
    let graphFile = "";
    for (const x of inside) {
      if (!x.isFile() || !isMcap(x.name)) continue;
      const f = await fileOf(path.join(p, x.name));
      if (!f.run) {
        unsessioned.push(f);
        continue;
      }
      graphFile ||= f.attachments.find((a) => a.startsWith("graph/"))?.slice(6) ?? "";
      s.files.push(f);
    }
    s.files.sort((a, b) => (a.path < b.path ? -1 : a.path > b.path ? 1 : 0));
    s.start = sessionTime(s.id) ?? (await fs.stat(p)).mtimeMs;
    const u = s.id.indexOf("_");
    s.graph = graphFile ? graphName(graphFile) : u >= 0 ? s.id.slice(u + 1) : "";
    // What fw rec mv kept of its first name, before the recordings and the name
    const kept = await fs.readFile(path.join(p, "session.yaml"), "utf8").catch(() => "");
    const keptGraph = /^graph: (.+)$/m.exec(kept)?.[1];
    const keptStart = /^start: (\d+)$/m.exec(kept)?.[1];
    if (keptGraph) s.graph = keptGraph;
    if (keptStart) s.start = Number(keptStart) * 1000;
    s.notes = firstLine(await fs.readFile(path.join(p, "notes.md"), "utf8").catch(() => ""));
    sessions.push(s);
  }
  sessions.sort((a, b) => (a.start !== b.start ? b.start - a.start : a.id < b.id ? 1 : -1));
  // out/ outside runs/
  const walk = async (dir: string, depth: number) => {
    for (const e of await entries(dir)) {
      const p = path.join(dir, e.name);
      if (p === runs) continue;
      if (e.isDirectory() && depth < 8) await walk(p, depth + 1);
      else if (e.isFile() && isMcap(e.name)) unsessioned.push(await fileOf(p));
    }
  };
  await walk(path.join(root, "out"), 0);
  return { sessions, unsessioned };
}
