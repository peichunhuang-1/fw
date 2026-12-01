import * as vscode from "vscode";
import { BtXml } from "./bt_xml";
import { GraphEditor, VIEW_TYPE } from "./graph_editor";
import { LibraryView } from "./library_view";
import type { LibraryEntry, LibraryNode } from "./library_view";
import { NewProject } from "./new_project";
import { SpecEditorManager } from "./spec_editor";
import { TreeEditor } from "./tree_editor";
import { TREE_VIEW_TYPE } from "../shared/tree_protocol";

export function activate(context: vscode.ExtensionContext): GraphEditor | undefined {
  const editor = new GraphEditor(context);
  editor.newProject = new NewProject(context.extension.packageJSON.version);
  editor.trees = new TreeEditor(context, editor);
  editor.btXml = new BtXml(editor);
  const specEditor = new SpecEditorManager(context, editor);
  editor.specEditor = specEditor;
  editor.onLibraryAdd = (group, root) => {
    if (group === "blocks") {
      specEditor.openNewBlock(root);
    } else {
      void vscode.window.showInformationMessage(`Type Editor (${group}) is coming in the next step.`);
    }
  };
  const library = new LibraryView(editor);
  editor.library = library;
  const activeSession = () => {
    const tab = vscode.window.tabGroups.activeTabGroup.activeTab?.input;
    if (tab instanceof vscode.TabInputCustom) return editor.session(tab.uri);
    return tab instanceof vscode.TabInputWebview ? editor.graphSessions.find((s) => s.hasActivePanel) : undefined;  // a group's tab
  };
  context.subscriptions.push(
    specEditor,
    library,
    vscode.window.registerTreeDataProvider("fw.library", library),
    vscode.window.registerCustomEditorProvider(VIEW_TYPE, editor, {
      supportsMultipleEditorsPerDocument: true,
    }),
    vscode.window.registerCustomEditorProvider(TREE_VIEW_TYPE, editor.trees, {
      supportsMultipleEditorsPerDocument: true,
    }),
    vscode.commands.registerCommand("fw.library.refresh", () => library.refresh()),
    vscode.commands.registerCommand("fw.library.add", (node?: LibraryNode) => library.addToGroup(node)),
    vscode.commands.registerCommand("fw.library.openItem", (item?: LibraryEntry) => {
      if (item) return library.openItem(item);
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
    vscode.commands.registerCommand("fw.bindRos", (context: { node: string }) => activeSession()?.bindRos(context.node)),
    vscode.commands.registerCommand("fw.scaffoldBlock", (context: { node: string }) => activeSession()?.scaffoldNode(context.node)),
    // The selected blocks when the one right-clicked is among them, else that one (§4.3 groups)
    vscode.commands.registerCommand("fw.newGroup", (context: { nodes: string[] }) => activeSession()?.newGroup(context.nodes)),
    vscode.commands.registerCommand("fw.exportLaunch", () => activeSession()?.exportLaunch()),
    // The Real | Sim switch in the graph tab's title bar (plan isaac-sim D9)
    vscode.commands.registerCommand("fw.targetSim", () => activeSession()?.chooseTarget("sim")),
    vscode.commands.registerCommand("fw.targetReal", () => activeSession()?.chooseTarget("real")),
    // The robot's repository (plan isaac-sim D10): from the robots root, and that root itself
    vscode.commands.registerCommand("fw.addRobot", () => activeSession()?.addRobot()),
    vscode.commands.registerCommand("fw.setRobotsRoot", () => activeSession()?.setRobotsRoot()),
    vscode.commands.registerCommand("fw.importBtXml", () => editor.btXml?.importXml()),
    vscode.commands.registerCommand("fw.exportBtXml", (uri?: vscode.Uri) => editor.btXml?.exportXml(uri instanceof vscode.Uri ? uri : undefined)),
    vscode.commands.registerCommand("fw.newGraph", () => editor.newGraph()),
    vscode.commands.registerCommand("fw.newProject", () => editor.newProject?.run()),
  );
  return context.extensionMode === vscode.ExtensionMode.Test ? editor : undefined;
}
