// Shared type, unit, duration, and build-needs helpers (no VS Code imports)

// One row of fw types --json
export type TypeRow = {
  id: string;
  source: string;
  group: string;
  wire: string | null; // null: it cannot cross boxes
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
  if (doc.fw_types !== 1 || !Array.isArray(doc.types))
    return "fw types speaks another format than 1: update the editor or fw";
  return doc.types;
}

// What the picker shows of a type: its group says where it comes from, and what is in the box only says so
export function typeLabel(t: TypeRow): { label: string; description: string } {
  const where = t.wire === null ? "in this box only" : t.wire === t.id ? "" : t.wire;
  return { label: t.id, description: [t.cpp ?? "", where].filter(Boolean).join(" · ") };
}

// A type ID typed by hand: ':' only as '::' (the ID of parameters is their C++ name), and nothing YAML reads as more
export function typeIdProblem(v: string): string | null {
  return /^[A-Za-z_](?:[\w/.<>-]|::)*$/.test(v) ? null : "a type ID: letters, digits, _ and /, and ':' only as '::'";
}

export type GraphKind = "algorithm" | "driver" | "device";
export type LeafKind = "bt_action" | "bt_stateful" | "bt_condition"; // a BT leaf: it runs in tree files only

export type Choice<T extends string> = { value: T; label: string; description?: string };

// How interactive prompts are asked (used by tree_header.ts): undefined is a cancel
export interface Asker {
  pick<T extends string>(title: string, choices: Choice<T>[]): Promise<T | undefined>;
  ask(prompt: string, placeHolder: string, problem: (value: string) => string | null): Promise<string | undefined>;
  pickType(title: string, now?: string | null): Promise<string | undefined>; // now: the one it has
}

// A whole number above 0 and its unit (used for periods/durations)
export function periodProblem(v: string): string | null {
  const m = /^(\d+)(ns|us|ms|s)$/.exec(v.trim());
  return m && Number(m[1]) > 0 ? null : "a whole number above 0 and ns, us, ms or s, as 100ms";
}

// What the written file still needs before it builds: TODO_ names to fill in, and the CMake / package.xml lines
export function buildNeeds(text: string): { todo: boolean; cmake: string | null } {
  const cmake = /^\/\/ (CMakeLists\.txt needs .*)$/m.exec(text)?.[1] ?? null;
  return { todo: /\bTODO_/.test(text), cmake };
}

// What fw scaffold added to CMakeLists.txt and package.xml for the file's packages, as it printed it
export function scaffoldAdded(stdout: string): string[] {
  return [...stdout.matchAll(/^fw scaffold: ((?:CMakeLists\.txt|package\.xml): added .+)$/gm)].map((m) => m[1]!);
}

// <name> of package.xml
export function packageName(xml: string): string | null {
  return /<name>\s*([^<\s]+)\s*<\/name>/.exec(xml)?.[1] ?? null;
}
