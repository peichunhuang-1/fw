// Atomic cross-file VS Code WorkspaceEdit applier for BE5 (`fw spec apply --edits` and `fw scaffold --spec --edits`).
// Security: validates every target path strictly under `<projectRoot> + path.sep` before building the edit.
import * as fs from "node:fs";
import * as vscode from "vscode";
import type { SpecApplyResult, SpecTextEdit } from "../shared/spec_protocol";
import { layoutPath } from "./layout";
import { normalizeProjectRel } from "./spec_client";
import {
  renameLayoutText,
  resolveSafeProjectPath,
  snapshotProjectDocs,
  utf8ColToUtf16,
  validatePlanPaths,
  verifyDocumentVersions,
} from "./spec_edits_pure";
import type { ProjectDocSnapshot } from "./spec_edits_pure";

export { utf8ColToUtf16, validatePlanPaths, verifyDocumentVersions, snapshotProjectDocs, renameLayoutText };
export type { ProjectDocSnapshot };

export type ApplyWorkspaceOutcome =
  | { ok: true; created: string[]; edited: string[] }
  | { ok: false; stale: boolean; error: string };

export function snapshotOpenProjectDocs(root: string): ProjectDocSnapshot {
  return snapshotProjectDocs(root, vscode.workspace.textDocuments);
}

function currentProjectDocVersions(root: string): Map<string, number> {
  const versions = new Map<string, number>();
  for (const doc of vscode.workspace.textDocuments) {
    if (doc.uri.scheme !== "file") continue;
    const rel = normalizeProjectRel(root, doc.uri.fsPath);
    if (rel) versions.set(rel, doc.version);
  }
  return versions;
}

// Convert 1-based line + 1-based UTF-8 byte column to a clamped VS Code Position (0-based line, UTF-16 char).
function toVscodePosition(doc: vscode.TextDocument, line1: number, col1: number): vscode.Position {
  if (doc.lineCount === 0) return new vscode.Position(0, 0);
  const line0 = Math.max(0, Math.min(doc.lineCount - 1, line1 - 1));
  const lineText = doc.lineAt(line0).text;
  const char0 = utf8ColToUtf16(lineText, col1);
  return new vscode.Position(line0, char0);
}

// Apply a `SpecApplyResult` atomically via ONE `vscode.WorkspaceEdit` (single Undo across all files).
// Verifies open document versions (BE5), validates all paths under `root`, and flushes cleanly-applied files
// that were not already dirty so build tools (`colcon build`) immediately observe them on disk.
export async function applySpecPlan(
  root: string,
  plan: SpecApplyResult,
  expectedVersions: ReadonlyMap<string, number>,
  dirtyBefore?: ReadonlySet<string>,
): Promise<ApplyWorkspaceOutcome> {
  const pathErr = validatePlanPaths(root, plan);
  if (pathErr) return { ok: false, stale: false, error: pathErr };

  if (plan.level === "refused") {
    const msg = plan.problems.find((p) => p.severity === "error")?.message ?? "edit was refused by fw";
    return { ok: false, stale: false, error: msg };
  }
  const errProb = plan.problems.find((p) => p.severity === "error");
  if (errProb) {
    return { ok: false, stale: false, error: errProb.message };
  }

  // Group edits by relative path
  const editsByFile = new Map<string, SpecTextEdit[]>();
  for (const ed of plan.edits) {
    const list = editsByFile.get(ed.file) ?? [];
    list.push(ed);
    editsByFile.set(ed.file, list);
  }

  // BE8: compute synchronized *.graph.layout.json updates for port renames (edges & exposed pins)
  const layoutUpdates = new Map<string, string>();
  if (plan.renames.ports.length > 0 && plan.renames.instances) {
    const openByRel = new Map<string, vscode.TextDocument>();
    for (const doc of vscode.workspace.textDocuments) {
      if (doc.uri.scheme !== "file") continue;
      const rel = normalizeProjectRel(root, doc.uri.fsPath);
      if (rel) openByRel.set(rel, doc);
    }
    const prefix = plan.renames.prefix ?? "";
    for (const [graphRel, instList] of Object.entries(plan.renames.instances)) {
      const layoutRel = layoutPath(graphRel);
      const absLayout = resolveSafeProjectPath(root, layoutRel);
      if (!absLayout) continue;
      let currentText: string | null = null;
      const openDoc = openByRel.get(layoutRel);
      if (openDoc) {
        currentText = openDoc.getText();
      } else {
        try {
          currentText = fs.readFileSync(absLayout, "utf8");
        } catch {
          currentText = null;
        }
      }
      if (currentText === null) continue;
      const nextText = renameLayoutText(currentText, new Set(instList), plan.renames.ports, prefix);
      if (nextText !== null && nextText !== currentText) {
        layoutUpdates.set(layoutRel, nextText);
      }
    }
  }

  const affected = new Set<string>([
    ...editsByFile.keys(),
    ...layoutUpdates.keys(),
    ...plan.creates.map((c) => c.file),
  ]);

  if (affected.size === 0) {
    return { ok: true, created: [], edited: [] };
  }

  // Check versions BEFORE opening unopened docs
  const beforeVerErr = verifyDocumentVersions(affected, expectedVersions, currentProjectDocVersions(root));
  if (beforeVerErr) return { ok: false, stale: true, error: beforeVerErr };

  // Open target documents for all edited files (including synced layouts) so we can apply ONE atomic WorkspaceEdit
  const openedDocs = new Map<string, vscode.TextDocument>();
  for (const rel of new Set([...editsByFile.keys(), ...layoutUpdates.keys()])) {
    const abs = resolveSafeProjectPath(root, rel);
    if (!abs) return { ok: false, stale: false, error: `refused to edit path outside project root: ${rel}` };
    try {
      const doc = await vscode.workspace.openTextDocument(vscode.Uri.file(abs));
      openedDocs.set(rel, doc);
    } catch (err) {
      return { ok: false, stale: false, error: `cannot open ${rel}: ${(err as Error).message}` };
    }
  }

  // Re-check versions of affected originally-open docs right before building & applying WorkspaceEdit
  const affectedExpected = [...affected].filter((rel) => expectedVersions.has(rel));
  const afterVerErr = verifyDocumentVersions(affectedExpected, expectedVersions, currentProjectDocVersions(root));
  if (afterVerErr) return { ok: false, stale: true, error: afterVerErr };

  const wsEdit = new vscode.WorkspaceEdit();
  const created: string[] = [];
  const edited: string[] = [];

  for (const cr of plan.creates) {
    const abs = resolveSafeProjectPath(root, cr.file);
    if (!abs) return { ok: false, stale: false, error: `refused to create path outside project root: ${cr.file}` };
    wsEdit.createFile(vscode.Uri.file(abs), {
      contents: Buffer.from(cr.text, "utf8"),
      ignoreIfExists: false,
    });
    created.push(cr.file);
  }

  for (const [rel, list] of editsByFile.entries()) {
    const doc = openedDocs.get(rel)!;
    for (const ed of list) {
      const start = toVscodePosition(doc, ed.start.line, ed.start.col);
      const end = toVscodePosition(doc, ed.end.line, ed.end.col);
      wsEdit.replace(doc.uri, new vscode.Range(start, end), ed.text);
    }
    edited.push(rel);
  }

  for (const [layoutRel, nextText] of layoutUpdates.entries()) {
    const doc = openedDocs.get(layoutRel)!;
    const fullEnd = doc.positionAt(doc.getText().length);
    wsEdit.replace(doc.uri, new vscode.Range(new vscode.Position(0, 0), fullEnd), nextText);
    if (!edited.includes(layoutRel)) edited.push(layoutRel);
  }

  const applied = await vscode.workspace.applyEdit(wsEdit);
  if (!applied) {
    return { ok: false, stale: false, error: "VS Code refused to apply the workspace edit" };
  }

  // Flush edited files that were NOT dirty beforehand so external tools (`colcon build`, `fw`) see them immediately,
  // while keeping VS Code's single-step undo stack intact and preserving user-dirty buffers.
  // Save companion `*.graph.layout.json` BEFORE `*.graph.yaml` so an open CanvasSession reloads the renamed routes
  // before its `onDidSaveTextDocument(graph)` prunes stale routes and races with `doc.save()`.
  const saveOrder = [...edited].sort((a, b) => {
    const aLayout = a.endsWith(".graph.layout.json") ? 0 : 1;
    const bLayout = b.endsWith(".graph.layout.json") ? 0 : 1;
    return aLayout - bLayout;
  });
  for (const rel of saveOrder) {
    if (dirtyBefore?.has(rel)) continue;
    const doc = openedDocs.get(rel);
    if (doc && doc.isDirty) {
      await doc.save();
    }
  }

  return { ok: true, created, edited };
}
