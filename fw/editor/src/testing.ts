import * as vscode from "vscode";

// VS Code's test mode, and a window that runs the extension from its sources (F5, test/restart): the pages answer a
// test's questions there, and activate gives the editor out
export const inTestReach = (context: vscode.ExtensionContext) =>
  context.extensionMode !== vscode.ExtensionMode.Production;
