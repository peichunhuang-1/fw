// Pure helpers for applying `fw spec apply --edits` and `fw scaffold --spec --edits` plans.
// Zero VS Code imports so pure Node unit tests can test UTF-8 byte -> UTF-16 column conversion,
// document version guards, and project-root path boundary checks directly.
import * as path from "node:path";
import type { SpecApplyResult, SpecRenamePair } from "../shared/spec_protocol";
import type { Routes } from "./layout";
import { readLayoutExposed, readLayoutRoutes, readLayoutSim, readLayoutText, writeLayoutText } from "./layout";
import { isUnderProjectRoot, normalizeProjectRel } from "./spec_client";

// Convert a 1-based UTF-8 byte column (emitted by C++ `fw spec apply`) on `lineText` into a
// 0-based UTF-16 code unit column for VS Code `Position`. Clamped safely to [0, lineText.length].
export function utf8ColToUtf16(lineText: string, col1Based: number): number {
  const targetByte = Math.max(0, Math.floor(col1Based) - 1);
  if (targetByte === 0 || lineText.length === 0) return 0;
  const buf = Buffer.from(lineText, "utf8");
  if (targetByte >= buf.length) return lineText.length;
  // Walk UTF-8 code points up to targetByte so we never split a multi-byte sequence
  let bytePos = 0;
  let utf16Pos = 0;
  for (const ch of lineText) {
    const chBytes = Buffer.byteLength(ch, "utf8");
    if (bytePos + chBytes > targetByte) break;
    bytePos += chBytes;
    utf16Pos += ch.length; // 1 for BMP (incl. CJK), 2 for astral/surrogate pair
  }
  return utf16Pos;
}

// Security: every relative path in `plan.edits` and `plan.creates` MUST stay strictly under `root`.
export function validatePlanPaths(root: string, plan: SpecApplyResult): string | null {
  for (const cr of plan.creates) {
    if (!isUnderProjectRoot(root, cr.file)) {
      return `refused to create path outside project root: ${cr.file}`;
    }
  }
  for (const ed of plan.edits) {
    if (!isUnderProjectRoot(root, ed.file)) {
      return `refused to edit path outside project root: ${ed.file}`;
    }
  }
  return null;
}

// Verify that every open document whose version was snapshotted before calling `fw` still has
// the exact same version before we apply the `WorkspaceEdit`. Also check newly-affected open docs.
export function verifyDocumentVersions(
  affectedFiles: Iterable<string>,
  expected: ReadonlyMap<string, number>,
  current: ReadonlyMap<string, number>,
): string | null {
  for (const rel of affectedFiles) {
    const exp = expected.get(rel);
    const cur = current.get(rel);
    if (exp !== undefined && cur !== exp) {
      return `${rel} changed while computing edits (version ${exp} -> ${cur ?? "closed"})`;
    }
    if (exp === undefined && cur !== undefined) {
      return `${rel} was opened while computing edits`;
    }
  }
  return null;
}

// Snapshot open documents under `root` for version tracking and dirty-state preservation.
export interface OpenDocLike {
  uri: { scheme: string; fsPath: string };
  version: number;
  isDirty: boolean;
  getText(): string;
}

export interface ProjectDocSnapshot {
  unsaved: Record<string, string>;
  versions: Map<string, number>;
  dirtyBefore: Set<string>;
}

const TRACKED_SOURCE_DIRS = [
  "drivers/",
  "algorithms/",
  "devices/",
  "types/",
  "params/",
  "filesystem/plugins/",
  "msg/",
  "graphs/",
  "systems/",
  "config/",
];

export function snapshotProjectDocs(root: string, docs: readonly OpenDocLike[]): ProjectDocSnapshot {
  const unsaved: Record<string, string> = {};
  const versions = new Map<string, number>();
  const dirtyBefore = new Set<string>();
  for (const doc of docs) {
    if (doc.uri.scheme !== "file") continue;
    const rel = normalizeProjectRel(root, doc.uri.fsPath);
    if (!rel) continue;
    versions.set(rel, doc.version);
    if (!doc.isDirty) continue;
    dirtyBefore.add(rel);
    if (rel === "CMakeLists.txt" || rel === "package.xml") {
      unsaved[rel] = doc.getText();
      continue;
    }
    if (!TRACKED_SOURCE_DIRS.some((d) => rel.startsWith(d))) continue;
    if (!/\.(cpp|cc|hpp|h|hh|hxx|msg|yaml|yml)$/.test(rel)) continue;
    unsaved[rel] = doc.getText();
  }
  return { unsaved, versions, dirtyBefore };
}

export function resolveSafeProjectPath(root: string, rel: string): string | null {
  if (!isUnderProjectRoot(root, rel)) return null;
  return path.resolve(root, rel);
}

// Rewrite a single layout endpoint (`blk.port` or `scheme://path[#frag]:port`) using fw's rename map.
function rewriteLayoutEndpoint(
  endpoint: string,
  instances: ReadonlySet<string>,
  renameMap: ReadonlyMap<string, string>,
  pluginPrefix: string,
): string {
  const sep = endpoint.indexOf("://");
  if (sep >= 0) {
    if (!pluginPrefix) return endpoint;
    const scheme = endpoint.slice(0, sep);
    if (scheme !== pluginPrefix) return endpoint;
    const rest = endpoint.slice(sep + 3);
    const colon = rest.lastIndexOf(":");
    if (colon < 0 || rest.slice(0, colon).includes(":")) return endpoint;
    const port = rest.slice(colon + 1);
    const next = renameMap.get(port);
    return next ? `${endpoint.slice(0, sep + 3 + colon + 1)}${next}` : endpoint;
  }
  const dot = endpoint.indexOf(".");
  if (dot <= 0 || dot + 1 >= endpoint.length || endpoint.indexOf(".", dot + 1) >= 0) return endpoint;
  const blk = endpoint.slice(0, dot);
  const port = endpoint.slice(dot + 1);
  if (!instances.has(blk)) return endpoint;
  const next = renameMap.get(port);
  return next ? `${blk}.${next}` : endpoint;
}

// Update `edges` route keys (`a.port -> b.port`) and group `exposed` pins (`blk.port`) in a
// `*.graph.layout.json` file using the exact matching instances and rename map from `fw spec apply`.
// Returns updated JSON text, or null if no entries changed or the layout text is not a valid v1 layout.
export function renameLayoutText(
  layoutText: string,
  instances: ReadonlySet<string>,
  portRenames: readonly SpecRenamePair[],
  pluginPrefix = "",
): string | null {
  if (portRenames.length === 0 || (instances.size === 0 && !pluginPrefix)) return null;
  let parsed: unknown;
  try {
    parsed = JSON.parse(layoutText);
  } catch {
    return null;
  }
  if (!parsed || typeof parsed !== "object" || (parsed as { version?: unknown }).version !== 1) return null;

  const renameMap = new Map<string, string>();
  for (const rn of portRenames) {
    if (rn.from && rn.to && rn.from !== rn.to) renameMap.set(rn.from, rn.to);
  }
  if (renameMap.size === 0) return null;

  const nodes = readLayoutText(layoutText);
  const sim = readLayoutSim(layoutText);
  const exposed = readLayoutExposed(layoutText);
  let changed = false;

  const renamed = (routes: Routes): Routes => {
    const next: Routes = {};
    for (const [edgeKey, pts] of Object.entries(routes)) {
      const arrow = edgeKey.indexOf(" -> ");
      if (arrow < 0) {
        next[edgeKey] = pts;
        continue;
      }
      const lhs = edgeKey.slice(0, arrow);
      const rhs = edgeKey.slice(arrow + 4);
      const nextLhs = rewriteLayoutEndpoint(lhs, instances, renameMap, pluginPrefix);
      const nextRhs = rewriteLayoutEndpoint(rhs, instances, renameMap, pluginPrefix);
      const nextKey = `${nextLhs} -> ${nextRhs}`;
      if (nextKey !== edgeKey) changed = true;
      next[nextKey] = pts;
    }
    return next;
  };
  const nextRoutes = renamed(readLayoutRoutes(layoutText));
  const nextSim = sim && { nodes: sim.nodes, edges: renamed(sim.edges) };

  const nextExposed: typeof exposed = {};
  for (const [group, pins] of Object.entries(exposed)) {
    nextExposed[group] = pins.map((pin) => {
      const nextPin = rewriteLayoutEndpoint(pin, instances, renameMap, "");
      if (nextPin !== pin) changed = true;
      return nextPin;
    });
  }

  if (!changed) return null;
  return writeLayoutText(nodes, nextRoutes, nextExposed, nextSim);
}
