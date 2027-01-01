// The extension in the VS Code that runs the tests
import * as vscode from "vscode";
import type { GraphEditor } from "../src/graph_editor";

// What it would ask in a dialog, which VS Code refuses in a test, is answered: a closed tab's content is not kept
export async function extensionUnderTest(): Promise<GraphEditor> {
  const extension = vscode.extensions.all.find((e) => e.packageJSON.name === "fw-graph-editor")!;
  const editor = (await extension.activate()) as GraphEditor;
  editor.specEditor!.discards = async () => true;
  return editor;
}
