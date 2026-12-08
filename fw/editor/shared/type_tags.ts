// What kind of type a row of fw types is, for the Symbol Editor to colour it (no VS Code imports). Only the editor tells
// them apart: a port takes a FW_HARDWARE, a FW_PARAMS, a message and a registered type alike, and fw types lists them
// alike. A row of this project's package names the header that declares it, and its macro there says which of
// FW_HARDWARE / FW_PARAMS it is; one of another package is a FW_PARAMS (or FW_HARDWARE) when its ID is its C++ name.
import type { SpecTypeRow, TypeTag } from "./spec_protocol";

export const TYPE_TAG_LABEL: Record<TypeTag, { short: string; title: string }> = {
  hardware: { short: "HW", title: "FW_HARDWARE: the robot's hardware values (robot://)" },
  params: { short: "PARAM", title: "FW_PARAMS: parameters read from a config file" },
  message: { short: "MSG", title: "A message: it can cross boxes" },
  type: { short: "TYPE", title: "A registered type: in this box only" },
  enum: { short: "ENUM", title: "FW_ENUM" },
  value: { short: "VAL", title: "A built-in value type" },
};

// FW_HARDWARE(cpp, ...) and FW_PARAMS(cpp, ...) at a line's start, as fw types reads them
export function declaredParams(text: string): Map<string, "hardware" | "params"> {
  const out = new Map<string, "hardware" | "params">();
  for (const m of text.matchAll(/^FW_(HARDWARE|PARAMS)\(\s*([^,)\s]+)/gm)) {
    if (!out.has(m[2])) out.set(m[2], m[1] === "HARDWARE" ? "hardware" : "params");
  }
  return out;
}

// declared: what the project's headers declare, by C++ name (declaredParams of each)
export function typeTag(row: SpecTypeRow, declared: ReadonlyMap<string, "hardware" | "params">): TypeTag {
  const known = declared.get(row.cpp ?? row.id) ?? declared.get(row.id);
  if (known) return known;
  if (row.enum && row.enum.length > 0) return "enum";
  if (row.wire) return "message";
  if (row.source === "fw") return "value";
  if (row.source === "ros" || row.id.includes("/msg/")) return "message";
  if (row.id.includes("::") && !row.id.includes("/")) return "params";
  return "type";
}

// found: the headers of ownHeaders that were there to read
export function tagTypes(rows: readonly SpecTypeRow[], declared: ReadonlyMap<string, "hardware" | "params">,
                         found: ReadonlySet<string> = new Set()): SpecTypeRow[] {
  return rows.map((r) => ({ ...r, tag: typeTag(r, declared), ...(r.header && found.has(r.header) ? { file: r.header } : {}) }));
}

// The header files of this project that rows name (relative, no ".."): those are the ones to read for declaredParams.
// Another package's public header is relative too; the caller reads only those that are under the project.
export function ownHeaders(rows: readonly SpecTypeRow[]): string[] {
  const out = new Set<string>();
  for (const r of rows) {
    const h = r.header;
    if (!h || h.startsWith("/") || /^[A-Za-z]:/.test(h) || h.split(/[\\/]/).includes("..")) continue;
    if (/\.(h|hh|hpp|hxx)$/.test(h)) out.add(h);
  }
  return [...out];
}
