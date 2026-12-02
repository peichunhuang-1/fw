// Source CodeLens provider above FW_REGISTER_* / FW_PARAMS / FW_HARDWARE / FW_ENUM and msg/*.msg (block editor plan 2b.5).
// Placement uses lightweight macro-line matching; all semantic parsing is done by `fw spec show` (BE1).
import * as fs from "node:fs";
import * as path from "node:path";
import * as vscode from "vscode";
import { findRegistrationMacros } from "../shared/spec_edit_model";
import { projectRoot } from "./graph_run";
import { normalizeProjectRel } from "./spec_client";

export interface OpenSpecEditorArgs {
  root: string;
  target: string;
}

export class SpecCodeLensProvider implements vscode.CodeLensProvider {
  provideCodeLenses(document: vscode.TextDocument): vscode.CodeLens[] {
    if (document.uri.scheme !== "file") return [];
    const fsPath = document.uri.fsPath;
    const root = projectRoot(fsPath);
    if (!root || !fs.existsSync(path.join(root, "package.xml"))) return [];
    const rel = normalizeProjectRel(root, fsPath);
    if (!rel) return [];

    if (rel.startsWith("msg/") && rel.endsWith(".msg")) {
      const msgName = path.basename(rel, ".msg");
      const args: OpenSpecEditorArgs = { root, target: `${rel}#${msgName}` };
      return [
        new vscode.CodeLens(new vscode.Range(0, 0, 0, 0), {
          title: "$(edit) Edit in fw Block Editor",
          command: "fw.openSpecEditor",
          arguments: [args],
        }),
      ];
    }

    if (!/\.(cpp|cc|cxx|hpp|h|hh|hxx)$/i.test(rel)) return [];
    const hits = findRegistrationMacros(document.getText());
    if (hits.length === 0) return [];

    const multi = hits.length > 1;
    return hits.map((hit) => {
      const range = new vscode.Range(hit.line, 0, hit.line, 0);
      const args: OpenSpecEditorArgs = { root, target: `${rel}#${hit.name}` };
      return new vscode.CodeLens(range, {
        title: multi ? `$(edit) Edit ${hit.name} in fw Block Editor` : "$(edit) Edit in fw Block Editor",
        command: "fw.openSpecEditor",
        arguments: [args],
      });
    });
  }
}
