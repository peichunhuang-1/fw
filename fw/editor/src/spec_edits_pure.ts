// Pure BE5 / D5 helpers for applying `fw spec apply --edits` and `fw scaffold --spec --edits` plans.
// Zero VS Code imports so pure Node unit tests can test UTF-8 byte -> UTF-16 column conversion,
// document version guards, and project-root path boundary checks directly.
import * as path from "node:path";
import type { SpecApplyResult } from "../shared/spec_protocol";
import { isUnderProjectRoot, normalizeProjectRel } from "./spec_client";

// Convert a 1-based UTF-8 byte column (D5, emitted by C++ `fw spec apply`) on `lineText` into a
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

// Security (BE5): every relative path in `plan.edits` and `plan.creates` MUST stay strictly under `root`.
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

// BE5: verify that every open document whose version was snapshotted before calling `fw` still has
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

// Snapshot open documents under `root` for BE5 version tracking and dirty-state preservation.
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
