import * as vscode from "vscode";
import { GraphEditor, VIEW_TYPE } from "./graph_editor";
import { NewProject } from "./new_project";

export function activate(context: vscode.ExtensionContext): GraphEditor | undefined {
  const editor = new GraphEditor(context);
  editor.newProject = new NewProject(context.extension.packageJSON.version);
  const activeSession = () => {
    const tab = vscode.window.tabGroups.activeTabGroup.activeTab?.input;
    return tab instanceof vscode.TabInputCustom ? editor.session(tab.uri) : undefined;
  };
  context.subscriptions.push(
    vscode.window.registerCustomEditorProvider(VIEW_TYPE, editor, {
      supportsMultipleEditorsPerDocument: true,
    }),
    // Problems lands on the canvas, which has no lines; this is where the line of a problem can be read
    vscode.commands.registerCommand("fw.openAsText", (uri?: vscode.Uri) => {
      const tab = vscode.window.tabGroups.activeTabGroup.activeTab?.input;
      const target = uri ?? (tab instanceof vscode.TabInputCustom ? tab.uri : undefined);
      if (target) return vscode.commands.executeCommand("vscode.openWith", target, "default", vscode.ViewColumn.Beside);
    }),
    // From the webview's context menu, with what the port's data-vscode-context holds
    vscode.commands.registerCommand("fw.connectUri", (context: { node: string; port: string; side: "in" | "out" }) => {
      const tab = vscode.window.tabGroups.activeTabGroup.activeTab?.input;
      if (tab instanceof vscode.TabInputCustom) return editor.session(tab.uri)?.connectUri(context.node, context.port, context.side);
    }),
    vscode.commands.registerCommand("fw.replaceBlock", (context: { node: string }) => activeSession()?.replaceNode(context.node)),
    vscode.commands.registerCommand("fw.scaffoldBlock", (context: { node: string }) => activeSession()?.scaffoldNode(context.node)),
    vscode.commands.registerCommand("fw.exportLaunch", () => activeSession()?.exportLaunch()),
    vscode.commands.registerCommand("fw.newGraph", () => editor.newGraph()),
    vscode.commands.registerCommand("fw.newProject", () => editor.newProject?.run()),
  );
  return context.extensionMode === vscode.ExtensionMode.Test ? editor : undefined;
}
