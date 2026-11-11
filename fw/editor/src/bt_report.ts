// What fw bt --json says (src/bt_xml.cpp report_json), and the import's folders (§4.13 K13, S6e E4 E5). No vscode: the
// tests use it.
import * as fs from "node:fs";
import * as path from "node:path";

export interface Note {
  file: string;
  line: number;
  message: string;
}

// fw bt --json (src/bt_xml.cpp report_json)
export interface BtReport {
  ok: boolean;
  errors: Note[];
  warnings: Note[];
  dropped: Note[];
  written: string[];  // import: relative to graphs/; export: the XML file
  scaffold: string[];
  candidates: { tree: string; keys: string[] }[];
  exist: string[];  // import: tree files in the way, not overwritten; none from an fw before M8 S6e
}

export function readBtReport(stdout: string): BtReport | string {
  let doc: Partial<BtReport> & { fw_bt?: unknown };
  try {
    doc = JSON.parse(stdout);
  } catch {
    return "fw bt gave no result";
  }
  if (doc.fw_bt !== 1 || !Array.isArray(doc.errors))
    return `this editor reads fw bt format 1, fw gave ${JSON.stringify(doc.fw_bt)}; update the extension or fw`;
  return {
    ok: doc.ok === true,
    errors: doc.errors,
    warnings: doc.warnings ?? [],
    dropped: doc.dropped ?? [],
    written: doc.written ?? [],
    scaffold: doc.scaffold ?? [],
    candidates: doc.candidates ?? [],
    exist: doc.exist ?? [],
  };
}

// For the Output channel: one line each, the place first when it has one
export function reportLines(r: BtReport): string[] {
  const place = (n: Note) => (n.file ? `${n.file}${n.line > 0 ? `:${n.line}` : ""}: ` : "");
  return [
    ...r.errors.map((n) => `error: ${place(n)}${n.message}`),
    ...r.warnings.map((n) => `warning: ${place(n)}${n.message}`),
    ...r.dropped.map((n) => `not carried over: ${place(n)}${n.message}`),
    ...r.scaffold.map((c) => `no block of this name is built; to write one: ${c}`),
    ...r.candidates.map((c) => `${c.tree}: read and never written, candidates for its inputs: ${c.keys.join(", ")}`),
  ];
}

// graphs/ and every folder under it, as the import's QuickPick lists them; folders starting with a dot are left out
export function graphsFolders(graphsDir: string): string[] {
  const out = ["graphs"];
  const walk = (dir: string, rel: string) => {
    let entries: fs.Dirent[];
    try {
      entries = fs.readdirSync(dir, { withFileTypes: true });
    } catch {
      return;
    }
    for (const e of entries.filter((x) => x.isDirectory() && !x.name.startsWith(".")).sort((a, b) => a.name.localeCompare(b.name))) {
      out.push(`${rel}/${e.name}`);
      walk(path.join(dir, e.name), `${rel}/${e.name}`);
    }
  };
  walk(graphsDir, "graphs");
  return out;
}
