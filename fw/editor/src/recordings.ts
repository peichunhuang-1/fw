// The recordings an mcap driver can play: where they are, and what is in them (fw rec topics)
import * as fs from "node:fs";
import * as path from "node:path";

const MCAP = ".mcap";
const BAGS = "bags://";

export interface Recording {
  file: string; // absolute
  size: number;
  time: number; // when it was written, ms
}

function mcapFiles(dir: string): Recording[] {
  const out: Recording[] = [];
  const walk = (at: string) => {
    let entries: fs.Dirent[];
    try {
      entries = fs.readdirSync(at, { withFileTypes: true });
    } catch {
      return;
    }
    for (const e of entries) {
      const file = path.join(at, e.name);
      if (e.isDirectory()) walk(file);
      else if (e.name.endsWith(MCAP)) {
        const s = fs.statSync(file, { throwIfNoEntry: false });
        if (s?.isFile()) out.push({ file, size: s.size, time: s.mtimeMs });
      }
    }
  };
  walk(dir);
  return out.sort((a, b) => b.time - a.time || (a.file < b.file ? -1 : 1));
}

// Whether b is a copy of a, as copyToBags makes one
const sameRecording = (a: Recording, b: Recording) =>
  a.size === b.size && path.basename(a.file) === path.basename(b.file);

// The project's, newest first: those a graph can name (bags/), and what its runs recorded and is not there yet
export function listRecordings(root: string): { bags: Recording[]; runs: Recording[] } {
  const bags = mcapFiles(path.join(root, "bags"));
  const runs = mcapFiles(path.join(root, "out", "runs"));
  return { bags, runs: runs.filter((r) => !bags.some((b) => sameRecording(r, b))) };
}

// How a graph names a file: only one in the project's bags/ can be; null for any other
export function bagUri(root: string, file: string): string | null {
  const rel = path.relative(path.join(root, "bags"), file);
  return rel === "" || rel.startsWith("..") ? null : BAGS + rel.split(path.sep).join("/");
}
export const bagFile = (root: string, uri: string): string => path.join(root, "bags", uri.slice(BAGS.length));

// Puts a copy in bags/ under its own name, or the first free one after it; a copy already there is used as it is.
// The name is taken when the copy is whole: one that is stopped leaves nothing a graph could name.
export async function copyToBags(root: string, file: string): Promise<string> {
  const { size } = await fs.promises.stat(file);
  const dir = path.join(root, "bags");
  const stem = path.basename(file, MCAP);
  await fs.promises.mkdir(dir, { recursive: true });
  for (let i = 1; ; i++) {
    const to = path.join(dir, `${stem}${i === 1 ? "" : `_${i}`}${MCAP}`);
    const there = fs.statSync(to, { throwIfNoEntry: false });
    if (there?.isFile() && there.size === size) return to;
    if (there) continue;
    const part = `${to}.part`;
    try {
      await fs.promises.copyFile(file, part, fs.constants.COPYFILE_FICLONE);
      await fs.promises.rename(part, to);
    } catch (e) {
      await fs.promises.rm(part, { force: true });
      throw e;
    }
    return to;
  }
}

export interface RecordedTopic {
  topic: string;
  type: string; // pkg/msg/Name
  messages: number;
  envelope: boolean; // fw's cross-box envelopes: what type is in them shows only as they are played
  unplayable: string | null; // why an mcap driver cannot play it
}

// What fw rec topics --json printed, over all its files; null when it is not that
export function readTopics(stdout: string): RecordedTopic[] | null {
  let files: { topics?: RecordedTopic[] }[];
  try {
    files = JSON.parse(stdout) as typeof files;
  } catch {
    return null;
  }
  return Array.isArray(files) ? files.flatMap((f) => f.topics ?? []) : null;
}

// Those an output can play, given the message its type crosses as, as fw checks it when the graph starts
export function playable(topics: RecordedTopic[], wire: string): RecordedTopic[] {
  const fits = topics.filter((t) => t.unplayable === null && (t.envelope || t.type === wire));
  return [...fits.filter((t) => !t.envelope), ...fits.filter((t) => t.envelope)];
}

export function sizeText(bytes: number): string {
  const units = ["B", "KB", "MB", "GB", "TB"];
  let n = bytes;
  let i = 0;
  for (; n >= 1024 && i < units.length - 1; i++) n /= 1024;
  return `${i ? n.toFixed(1) : n} ${units[i]}`;
}
