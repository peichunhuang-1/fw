// What the unsaved parameter changes panel shows. Separate from VS Code so that a test can run it. The pending
// layer belongs to the whole project; a group is committed or discarded whole.

// One line of fw_agent's diff
export interface PendingLine {
  file: string; // under config/
  key: string;
  value: string;
  now: string | null; // in the YAML file now; null: not there
  scope: string;
  group: string;
  persist: boolean;
  applied: boolean; // false: an algorithm's proposal, in effect only once committed
  conflict: boolean; // the file changed since this was made
}

export interface ParamsUnit {
  file: string;
  scope: string;
  group: string;
}

export interface PendingGroup extends ParamsUnit {
  lines: { key: string; now: string | null; value: string; conflict: boolean; proposal: boolean }[];
  persist: boolean; // false: PERSIST(never), applies and is never written
  conflict: boolean;
  elsewhere: boolean; // this graph does not read the file
}

// How the last commit or discard went
export interface ParamsResult {
  op: "commit" | "discard";
  done: number; // changes written or dropped
  refused: string[]; // groups not committed, and why
  notes: string[]; // e.g. comments lost with a list put on one line
  error: string | null;
}

export function unitKey(u: ParamsUnit): string {
  return JSON.stringify([u.file, u.scope, u.group]);
}

// The files under config/ that URIs read: config://sub/cam.yaml#/left is sub/cam.yaml
export function configFilesOf(uris: string[]): Set<string> {
  const files = new Set<string>();
  for (const uri of uris) {
    if (!uri.startsWith("config://")) continue;
    files.add(uri.slice("config://".length).split("#")[0]!.split(":")[0]!); // split gives one piece at least
  }
  return files;
}

// This graph's first, then in the order of file, scope and group
export function pendingGroups(lines: PendingLine[], read: Set<string>): PendingGroup[] {
  const groups = new Map<string, PendingGroup>();
  for (const l of lines) {
    const key = unitKey(l);
    let g = groups.get(key);
    if (!g) {
      g = {
        file: l.file,
        scope: l.scope,
        group: l.group,
        lines: [],
        persist: l.persist,
        conflict: false,
        elsewhere: !read.has(l.file),
      };
      groups.set(key, g);
    }
    g.lines.push({ key: l.key, now: l.now, value: l.value, conflict: l.conflict, proposal: !l.applied });
    g.conflict ||= l.conflict;
  }
  const order = (a: string, b: string) => (a < b ? -1 : a > b ? 1 : 0);
  return [...groups.values()].sort(
    (a, b) =>
      Number(a.elsewhere) - Number(b.elsewhere) ||
      order(a.file, b.file) ||
      order(a.scope, b.scope) ||
      order(a.group, b.group),
  );
}
