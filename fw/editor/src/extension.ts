import * as vscode from "vscode";
import { TREE_VIEW_TYPE } from "../shared/tree_protocol";
import { BtXml } from "./bt_xml";
import { CppCompletion } from "./cpp_completion";
import { GraphEditor, VIEW_TYPE } from "./graph_editor";
import type { AssetEntry, LibraryEntry, LibraryNode } from "./library_view";
import { LibraryView } from "./library_view";
import { NewProject } from "./new_project";
import { exportPackage } from "./package_export";
import { checkEnvironment, generateDocs, openDocs, updateSkill } from "./project_commands";
import type { OpenSpecEditorArgs } from "./spec_codelens";
import { SpecCodeLensProvider } from "./spec_codelens";
import { SPEC_VIEW_TYPE, SpecEditorManager } from "./spec_editor";
import { inTestReach } from "./testing";
import { TreeEditor } from "./tree_editor";
import { showTypeDoc, TYPE_DOC_SCHEME, TypeDocProvider } from "./type_doc";

export function activate(context: vscode.ExtensionContext): GraphEditor | undefined {
  const editor = new GraphEditor(context);
  editor.newProject = new NewProject(context.extension.packageJSON.version);
  editor.trees = new TreeEditor(context, editor);
  editor.btXml = new BtXml(editor);
  editor.cppCompletion = new CppCompletion(context.workspaceState);
  const specEditor = new SpecEditorManager(context, editor);
  editor.specEditor = specEditor;
  editor.onLibraryAdd = (group, root) => {
    specEditor.openForLibraryGroup(group, root);
  };
  editor.onLibraryOpen = (item) => {
    void specEditor.openForLibraryEntry(item);
  };
  const library = new LibraryView(editor);
  editor.library = library;
  const codeLensProvider = new SpecCodeLensProvider();
  const activeSession = () => {
    const tab = vscode.window.tabGroups.activeTabGroup.activeTab?.input;
    if (tab instanceof vscode.TabInputCustom) return editor.session(tab.uri);
    return tab instanceof vscode.TabInputWebview ? editor.graphSessions.find((s) => s.hasActivePanel) : undefined; // a group's tab
  };
  context.subscriptions.push(
    specEditor,
    library,
    editor.cppCompletion,
    vscode.window.registerTreeDataProvider("fw.library", library),
    vscode.window.registerCustomEditorProvider(VIEW_TYPE, editor, {
      supportsMultipleEditorsPerDocument: true,
    }),
    vscode.window.registerCustomEditorProvider(TREE_VIEW_TYPE, editor.trees, {
      supportsMultipleEditorsPerDocument: true,
    }),
    vscode.window.registerWebviewPanelSerializer(SPEC_VIEW_TYPE, specEditor),
    vscode.languages.registerCodeLensProvider(
      [
        { scheme: "file", language: "cpp" },
        { scheme: "file", language: "c" },
        { scheme: "file", pattern: "**/*.{cpp,cc,cxx,hpp,h,hh,hxx,msg}" },
      ],
      codeLensProvider,
    ),
    vscode.commands.registerCommand("fw.library.refresh", () => library.refresh()),
    vscode.commands.registerCommand("fw.library.add", (node?: LibraryNode) => library.addToGroup(node)),
    vscode.commands.registerCommand("fw.library.openItem", (item?: LibraryEntry) => {
      if (item) return library.openItem(item);
    }),
    vscode.commands.registerCommand("fw.library.copyToProject", (node?: LibraryNode) => {
      if (node?.nodeKind === "asset") return library.copyToProject(node.asset);
    }),
    vscode.commands.registerCommand("fw.library.openAsset", (asset?: AssetEntry) => {
      if (asset) return library.openAsset(asset);
    }),
    vscode.commands.registerCommand("fw.library.openSource", (node?: LibraryNode | LibraryEntry) => {
      if (!node) return;
      const item = "nodeKind" in node ? (node.nodeKind === "item" ? node.item : undefined) : node;
      if (item) return library.openSource(item);
    }),
    vscode.commands.registerCommand("fw.openSpecEditor", (args?: OpenSpecEditorArgs) => {
      if (args?.root && args?.target) return specEditor.openEditTarget(args.root, args.target);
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
      if (tab instanceof vscode.TabInputCustom)
        return editor.session(tab.uri)?.connectUri(context.node, context.port, context.side);
    }),
    vscode.commands.registerCommand("fw.exposePort", (context: { node: string; port: string; side: "in" | "out" }) => {
      const tab = vscode.window.tabGroups.activeTabGroup.activeTab?.input;
      if (tab instanceof vscode.TabInputCustom)
        return editor.session(tab.uri)?.exposePort(context.node, context.port, context.side);
    }),
    vscode.commands.registerCommand("fw.configOverrides", (context: { node: string }) =>
      activeSession()?.configOverrides(context.node),
    ),
    vscode.commands.registerCommand("fw.replaceBlock", (context: { node: string }) =>
      activeSession()?.replaceNode(context.node),
    ),
    // The same questions under two names: a ROS boundary block's topics or service, an mcap driver's recording and topics
    ...["fw.bindRos", "fw.bindRecording"].map((command) =>
      vscode.commands.registerCommand(command, (context: { node: string }) => activeSession()?.bindRos(context.node)),
    ),
    vscode.commands.registerCommand("fw.scaffoldBlock", (context: { node: string }) =>
      activeSession()?.scaffoldNode(context.node),
    ),
    vscode.commands.registerCommand("fw.editBlock", (context: { node: string }) =>
      activeSession()?.editNode(context.node),
    ),
    // The selected blocks when the one right-clicked is among them, else that one
    vscode.commands.registerCommand("fw.newGroup", (context: { nodes: string[] }) =>
      activeSession()?.newGroup(context.nodes),
    ),
    // A sub-graph's: the outputs (and traces) of the selected blocks into a probe
    vscode.commands.registerCommand("fw.probeFromSelection", (context: { nodes: string[] }) =>
      activeSession()?.probeFromSelection(context.nodes),
    ),
    vscode.commands.registerCommand("fw.exportPackage", (root?: string) =>
      exportPackage((uri) => editor.setupScript(uri), typeof root === "string" ? root : undefined),
    ),
    vscode.commands.registerCommand("fw.doctor", (root?: string) =>
      checkEnvironment(editor, editor.log, typeof root === "string" ? root : undefined),
    ),
    vscode.commands.registerCommand("fw.updateSkill", (root?: string) =>
      updateSkill(editor, typeof root === "string" ? root : undefined),
    ),
    vscode.commands.registerCommand("fw.openDocs", (root?: string) =>
      openDocs(editor, typeof root === "string" ? root : undefined),
    ),
    vscode.commands.registerCommand("fw.generateDocs", (root?: string) =>
      generateDocs(editor, typeof root === "string" ? root : undefined),
    ),
    vscode.workspace.registerTextDocumentContentProvider(TYPE_DOC_SCHEME, new TypeDocProvider(editor)),
    // From a project type in the fw Library (its entry), an installed one (id and project root), a port's type on the
    // canvas (its context), or picked from all of them
    vscode.commands.registerCommand(
      "fw.showTypeDoc",
      (arg?: string | LibraryEntry | { type: string }, root?: string) => {
        if (typeof arg === "string") return showTypeDoc(editor, arg, typeof root === "string" ? root : undefined);
        if (arg && "group" in arg) return showTypeDoc(editor, arg.name, arg.root);
        return showTypeDoc(editor, arg && "type" in arg ? arg.type : undefined);
      },
    ),
    vscode.commands.registerCommand("fw.extractSubgraph", (context: { nodes: string[] }) =>
      activeSession()?.extractSubgraph(context.nodes),
    ),
    vscode.commands.registerCommand("fw.exportLaunch", () => activeSession()?.exportLaunch()),
    // Ctrl+S in a group's tab saves its graph. The context key can lag a tab change: with no group's
    // tab in front, it is VS Code's own Save, so a text file is never left unsaved by it
    vscode.commands.registerCommand("fw.saveGraph", async () => {
      const s = editor.groupTabSession();
      if (s) return void (await s.doc.save());
      await vscode.commands.executeCommand("workbench.action.files.save");
    }),
    // The canvas toolbar's Build, from the command palette: the project of the graph in front
    vscode.commands.registerCommand("fw.build", () => {
      const s = activeSession();
      if (s && "buildNow" in s) return s.buildNow();
      void vscode.window.showInformationMessage(
        "fw: Build builds the project of the graph in front: open a graph (graphs/*.graph.yaml) first.",
      );
    }),
    // The Real | Sim switch in the graph tab's title bar
    vscode.commands.registerCommand("fw.targetSim", () => activeSession()?.chooseTarget("sim")),
    vscode.commands.registerCommand("fw.targetReal", () => activeSession()?.chooseTarget("real")),
    // The robot's repository: from /robots (managed by fw sim) or a robot.yaml
    vscode.commands.registerCommand("fw.addRobot", () => activeSession()?.addRobot()),
    vscode.commands.registerCommand("fw.importBtXml", () => editor.btXml?.importXml()),
    vscode.commands.registerCommand("fw.exportBtXml", (uri?: vscode.Uri) =>
      editor.btXml?.exportXml(uri instanceof vscode.Uri ? uri : undefined),
    ),
    vscode.commands.registerCommand("fw.newGraph", () => editor.newGraph()),
    vscode.commands.registerCommand("fw.newProject", () => editor.newProject?.run()),
  );
  return inTestReach(context) ? editor : undefined;
}
