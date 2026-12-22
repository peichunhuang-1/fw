// The type wiki card: what `fw docs show <id> --json --expand` says of a type, as Markdown for the
// editor's preview, and the type list `fw docs list --types --json` gives for picking one. No VS Code imports, so unit
// tests run in Node. Not a second doc engine: fw reads the headers, this only lays out what it said.

interface DocField {
  name: string;
  cpp_type: string;
  default: string | null;
  description: string;
  unit: string | null;
  range: [string, string] | null;
  key: string | null;
}
interface DocEnumValue {
  name: string;
  value: string;
  description: string;
}
interface DocEnum {
  name: string;
  cpp: string;
  underlying_type: string;
  strong: boolean;
  description: string;
  values: DocEnumValue[];
}
export interface DocType {
  id: string;
  name: string;
  package: string;
  group: string;
  kind: string;
  cpp: string;
  header: string | null;
  cmake_target: string | null;
  ros_package: string | null;
  wire: string | null;
  view: string | null;
  stamped: boolean;
  cross_box: boolean;
  cow: boolean;
  tile: boolean;
  description: string;
  fields: DocField[];
  nested_enums: DocEnum[];
  nested_types: DocType[];
  methods: { name: string; signature: string; return_type: string; description: string }[];
  enum_values: DocEnumValue[];
  used_by: string[];
}

export type TypeSummary = { id: string; kind: string; package: string; wire: string | null; description: string };

const arr = <T>(v: unknown): T[] => (Array.isArray(v) ? (v as T[]) : []);
// A table cell: one line, no column breaks
const cell = (s: string | null | undefined) => (s ?? "").replace(/\|/g, "\\|").replace(/\s*\n\s*/g, " ");
const code = (s: string) => "`" + s.replace(/`/g, "'") + "`";

// fw docs list --types --json: the types every package on this machine has, the project's own included
export function readTypeList(stdout: string): TypeSummary[] | string {
  let doc: { fw_docs?: unknown; types?: unknown };
  try {
    doc = JSON.parse(stdout);
  } catch {
    return "fw docs list gave no result";
  }
  if (doc.fw_docs !== 1)
    return `this editor reads fw docs format 1, fw gave ${JSON.stringify(doc.fw_docs)}; update the extension or fw`;
  return arr<Partial<DocType>>(doc.types)
    .filter((t) => typeof t.id === "string")
    .map((t) => ({
      id: t.id!,
      kind: t.kind ?? "",
      package: t.package ?? "",
      wire: t.wire ?? null,
      description: t.description ?? "",
    }));
}

function fieldsTable(fields: DocField[]): string[] {
  if (fields.length === 0) return [];
  const extra = fields.some((f) => f.unit || f.range || f.key);
  const out = [
    extra ? "| Field | Type | Default | Unit | Range | Description |" : "| Field | Type | Default | Description |",
    extra ? "|---|---|---|---|---|---|" : "|---|---|---|---|",
  ];
  for (const f of fields) {
    const name = code(f.key && f.key !== f.name ? `${f.name} (${f.key})` : f.name);
    const def = f.default === null ? "—" : code(f.default || '""');
    const cols = [name, code(f.cpp_type), def];
    if (extra) cols.push(cell(f.unit) || "—", f.range ? `${cell(f.range[0])} … ${cell(f.range[1])}` : "—");
    cols.push(cell(f.description));
    out.push(`| ${cols.join(" | ")} |`);
  }
  return out;
}

function valuesTable(values: DocEnumValue[]): string[] {
  if (values.length === 0) return [];
  return [
    "| Value | Number | Description |",
    "|---|---|---|",
    ...values.map((v) => `| ${code(v.name)} | ${cell(v.value) || "—"} | ${cell(v.description)} |`),
  ];
}

function typeSection(t: DocType, depth: number): string[] {
  const h = "#".repeat(Math.min(depth, 6));
  const out = [`${h} ${code(t.id || t.cpp || t.name)}`, ""];
  if (t.description) out.push(t.description, "");
  const facts: [string, string][] = [
    ["Kind", t.kind],
    ["C++", code(t.cpp)],
  ];
  if (t.package) facts.push(["Package", code(t.package)]);
  if (t.header) facts.push(["Header", code(`#include "${t.header}"`)]);
  if (t.cmake_target) facts.push(["CMake", code(t.cmake_target)]);
  if (t.wire) facts.push(["ROS wire", code(t.wire)]);
  facts.push(["Cross-box", t.cross_box ? "yes" : "in-process only"]);
  if (t.view) facts.push(["View", code(t.view)]);
  const traits = [t.stamped ? "stamped" : "", t.cow ? "copy-on-write" : "", t.tile ? "tiled" : ""].filter(Boolean);
  if (traits.length) facts.push(["Traits", traits.join(", ")]);
  if (depth <= 1) out.push("| | |", "|---|---|", ...facts.map(([k, v]) => `| **${k}** | ${v} |`), "");
  const fields = fieldsTable(arr<DocField>(t.fields));
  if (fields.length) out.push(`${h}# Fields`, "", ...fields, "");
  const values = valuesTable(arr<DocEnumValue>(t.enum_values));
  if (values.length) out.push(`${h}# Values`, "", ...values, "");
  for (const en of arr<DocEnum>(t.nested_enums)) {
    out.push(`${h}# enum ${code(en.name)}${en.underlying_type ? ` : ${code(en.underlying_type)}` : ""}`, "");
    if (en.description) out.push(en.description, "");
    out.push(...valuesTable(arr<DocEnumValue>(en.values)), "");
  }
  const methods = arr<DocType["methods"][number]>(t.methods);
  if (methods.length) {
    out.push(`${h}# Methods`, "");
    for (const m of methods)
      out.push(`- ${code(m.signature || m.name)}${m.description ? ` — ${cell(m.description)}` : ""}`);
    out.push("");
  }
  for (const n of arr<DocType>(t.nested_types)) out.push(...typeSection(n, depth + 1));
  return out;
}

// fw docs show <id> --json [--expand]: the card, or why there is none
export function typeDocMarkdown(stdout: string): { markdown: string; id: string } | { error: string } {
  let doc: { fw_docs?: unknown; error?: unknown; type?: DocType; compact?: unknown; expanded?: unknown };
  try {
    doc = JSON.parse(stdout);
  } catch {
    return { error: "fw docs show gave no result" };
  }
  if (doc.fw_docs !== 1)
    return {
      error: `this editor reads fw docs format 1, fw gave ${JSON.stringify(doc.fw_docs)}; update the extension or fw`,
    };
  if (typeof doc.error === "string") return { error: doc.error };
  const t = doc.type;
  if (!t || typeof t.id !== "string") return { error: "fw docs show gave no type" };
  const out = typeSection(t, 1);
  const definition =
    typeof doc.expanded === "string" ? doc.expanded : typeof doc.compact === "string" ? doc.compact : "";
  if (definition.trim()) out.push("## Definition", "", "```", definition.replace(/\n+$/, ""), "```", "");
  const usedBy = arr<string>(t.used_by);
  if (usedBy.length) out.push("## Used by", "", ...usedBy.map((u) => `- ${code(u)}`), "");
  return { markdown: out.join("\n").replace(/\n{3,}/g, "\n\n"), id: t.id };
}
