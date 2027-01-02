// A file that may be open in VS Code, where it has text that the disk does not
import * as fs from "node:fs";
import * as path from "node:path";
import * as vscode from "vscode";
import { minimalChange } from "./edit_command";

const openDocument = (file: string) =>
  vscode.workspace.textDocuments.find((d) => d.uri.scheme === "file" && d.uri.fsPath === file && !d.isClosed);

// null: there is no such file
export function textOf(file: string): string | null {
  const open = openDocument(file);
  if (open) return open.getText();
  try {
    return fs.readFileSync(file, "utf8");
  } catch {
    return null;
  }
}

// Where it is open it changes there, as one step that can be undone, and is saved unless it had changes that were not:
// those are the user's to save. Why it was not written, or null.
export async function writeText(file: string, text: string): Promise<string | null> {
  const open = openDocument(file);
  if (!open) {
    try {
      fs.mkdirSync(path.dirname(file), { recursive: true });
      fs.writeFileSync(file, text);
      return null;
    } catch (e) {
      return (e as Error).message;
    }
  }
  const unsaved = open.isDirty;
  const change = minimalChange(open.getText(), text);
  if (!change) return null;
  const edit = new vscode.WorkspaceEdit();
  edit.replace(open.uri, new vscode.Range(open.positionAt(change.start), open.positionAt(change.end)), change.text);
  if (!(await vscode.workspace.applyEdit(edit))) return "VS Code did not make the change";
  return unsaved || (await open.save()) ? null : "VS Code did not save it";
}
