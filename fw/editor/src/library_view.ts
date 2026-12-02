// Native VS Code TreeView ("fw Library", view id `fw.library`) in the Explorer sidebar (block editor plan Q4, 2a.2, D3).
// Lists project Blocks, Types, Parameters, and Hardware by merging `fw spec list` with `fw manifest`, each group with an inline `+`.
import * as path from "node:path";
import * as vscode from "vscode";
import type { LibraryGroupId } from "../shared/spec_protocol";
import { buildLibraryGroups, discoverProjectRoots, readPackageName } from "./library_model";
import type { LibraryEntry, LibraryGroupData } from "./library_model";
import { manifestStamp, runManifest } from "./manifest";
import type { ProjectEnv } from "./project_env";
import { collectUnsavedProjectFiles, isUnderProjectRoot, SpecClient } from "./spec_client";

export type { LibraryEntry, LibraryGroupData };
export { buildLibraryGroups, discoverProjectRoots };

export type LibraryNode =
  | { nodeKind: "project"; root: string; name: string }
  | { nodeKind: "group"; group: LibraryGroupData }
  | { nodeKind: "item"; item: LibraryEntry }
  | { nodeKind: "message"; text: string };

const POLL_MS = 2000;
const REFRESH_DEBOUNCE_MS = 250;

export interface LibraryHost {
  readonly specClient: SpecClient;
  readonly env: ProjectEnv;
  setupScript(uri: vscode.Uri): string | null;
  onLibraryAdd?: (group: LibraryGroupId, root: string) => void | Promise<void>;
  onLibraryOpen?: (item: LibraryEntry) => void | Promise<void>;
}

export class LibraryView implements vscode.TreeDataProvider<LibraryNode>, vscode.Disposable {
  private readonly changed = new vscode.EventEmitter<LibraryNode | undefined | void>();
  readonly onDidChangeTreeData = this.changed.event;

  private cache = new Map<string, Promise<{ groups: LibraryGroupData[]; error: string | null }>>();
  private stamps = new Map<string, string>();
  private disposables: vscode.Disposable[] = [];
  private debounceTimer: NodeJS.Timeout | undefined;
  private pollTimer: NodeJS.Timeout | undefined;

  constructor(private host: LibraryHost) {
    const watcher = vscode.workspace.createFileSystemWatcher("**/*.{cpp,cc,hpp,h,msg}");
    const schedule = () => this.scheduleRefresh();
    this.disposables.push(
      watcher,
      watcher.onDidCreate(schedule),
      watcher.onDidChange(schedule),
      watcher.onDidDelete(schedule),
      vscode.workspace.onDidSaveTextDocument(schedule),
      vscode.workspace.onDidChangeWorkspaceFolders(() => this.refresh()),
    );
    // Poll manifest timestamps so colcon builds in a container refresh built badges (same reason as GraphSession)
    this.pollTimer = setInterval(() => this.checkManifestStamps(), POLL_MS);
  }

  dispose(): void {
    if (this.debounceTimer) clearTimeout(this.debounceTimer);
    if (this.pollTimer) clearInterval(this.pollTimer);
    this.changed.dispose();
    for (const d of this.disposables) d.dispose();
  }

  refresh(): void {
    this.cache.clear();
    this.host.specClient.clearCache();
    this.changed.fire();
  }

  private scheduleRefresh(): void {
    if (this.debounceTimer) clearTimeout(this.debounceTimer);
    this.debounceTimer = setTimeout(() => {
      this.debounceTimer = undefined;
      this.cache.clear();
      this.changed.fire();
    }, REFRESH_DEBOUNCE_MS);
  }

  private checkManifestStamps(): void {
    const folders = (vscode.workspace.workspaceFolders ?? []).map((f) => f.uri.fsPath);
    let dirty = false;
    for (const folder of folders) {
      const next = manifestStamp(path.join(folder, "install"));
      const prev = this.stamps.get(folder);
      if (prev !== undefined && prev !== next) dirty = true;
      this.stamps.set(folder, next);
    }
    if (dirty) this.refresh();
  }

  private async resolveEnv(root: string): Promise<NodeJS.ProcessEnv> {
    const setup = this.host.setupScript(vscode.Uri.file(path.join(root, "package.xml")));
    if (setup) {
      const res = await this.host.env.get(setup);
      if (res.env) return res.env;
    }
    return process.env;
  }

  private loadProject(root: string): Promise<{ groups: LibraryGroupData[]; error: string | null }> {
    const hit = this.cache.get(root);
    if (hit) return hit;
    const p = this.fetchProject(root);
    this.cache.set(root, p);
    return p;
  }

  private async fetchProject(root: string): Promise<{ groups: LibraryGroupData[]; error: string | null }> {
    const env = await this.resolveEnv(root);
    const ac = new AbortController();
    // BE11: check fw_spec schema compatibility first
    const schemaRes = await this.host.specClient.schema(root, env, ac.signal);
    if (!schemaRes.ok) {
      return { groups: [], error: schemaRes.error };
    }
    const unsaved = collectUnsavedProjectFiles(root, vscode.workspace.textDocuments);
    const [listed, manifestRes] = await Promise.all([
      this.host.specClient.list(root, env, unsaved, ac.signal),
      runManifest(root, env, ac.signal),
    ]);
    if (!listed.ok) {
      return { groups: [], error: listed.error };
    }
    const manifestBlocks = manifestRes.manifest ? [...manifestRes.manifest.blocks.values()] : [];
    const own = readPackageName(root);
    return { groups: buildLibraryGroups(listed.data.items, manifestBlocks, own, root), error: null };
  }

  async getChildren(element?: LibraryNode): Promise<LibraryNode[]> {
    const folders = (vscode.workspace.workspaceFolders ?? []).map((f) => f.uri.fsPath);
    const projects = discoverProjectRoots(folders);
    if (!element) {
      if (projects.length === 0) {
        return [{ nodeKind: "message", text: "Open a ROS package folder (package.xml) to view fw Library" }];
      }
      if (projects.length === 1) {
        return this.getChildren({ nodeKind: "project", root: projects[0].root, name: projects[0].name });
      }
      return projects.map((p) => ({ nodeKind: "project", root: p.root, name: p.name }));
    }
    if (element.nodeKind === "project") {
      const data = await this.loadProject(element.root);
      if (data.error) return [{ nodeKind: "message", text: data.error }];
      return data.groups.map((group) => ({ nodeKind: "group", group }));
    }
    if (element.nodeKind === "group") {
      if (element.group.items.length === 0) {
        return [{ nodeKind: "message", text: `No ${element.group.label.toLowerCase()} yet (click + to create)` }];
      }
      return element.group.items.map((item) => ({ nodeKind: "item", item }));
    }
    return [];
  }

  getTreeItem(element: LibraryNode): vscode.TreeItem {
    if (element.nodeKind === "project") {
      const t = new vscode.TreeItem(element.name, vscode.TreeItemCollapsibleState.Expanded);
      t.iconPath = new vscode.ThemeIcon("package");
      t.tooltip = element.root;
      return t;
    }
    if (element.nodeKind === "group") {
      const g = element.group;
      const t = new vscode.TreeItem(
        g.label,
        g.items.length > 0 ? vscode.TreeItemCollapsibleState.Expanded : vscode.TreeItemCollapsibleState.Collapsed,
      );
      t.description = String(g.items.length);
      t.contextValue = `fw.library.group.${g.id}`;
      t.iconPath = new vscode.ThemeIcon(
        g.id === "blocks" ? "symbol-module" : g.id === "types" ? "symbol-struct" : g.id === "params" ? "settings-gear" : "circuit-board",
      );
      return t;
    }
    if (element.nodeKind === "item") {
      const it = element.item;
      const t = new vscode.TreeItem(it.name, vscode.TreeItemCollapsibleState.None);
      t.description = it.description;
      t.tooltip = it.why ? `${it.file}:${it.line}\n${it.why}` : `${it.file}:${it.line} (${it.kind})`;
      t.contextValue = `fw.library.item.${it.group}`;
      t.iconPath = new vscode.ThemeIcon(
        !it.readable ? "lock" : it.group === "blocks" ? (it.built ? "symbol-class" : "circle-outline") : "symbol-interface",
      );
      t.command = {
        command: "fw.library.openItem",
        title: "Open source",
        arguments: [it],
      };
      return t;
    }
    const msg = new vscode.TreeItem(element.text, vscode.TreeItemCollapsibleState.None);
    msg.iconPath = new vscode.ThemeIcon("info");
    return msg;
  }

  async openItem(item: LibraryEntry): Promise<void> {
    if (this.host.onLibraryOpen) {
      await this.host.onLibraryOpen(item);
      return;
    }
    await this.openSource(item);
  }

  async openSource(item: LibraryEntry): Promise<void> {
    if (!item.file || !isUnderProjectRoot(item.root, item.file)) {
      void vscode.window.showWarningMessage(`Cannot open '${item.name}': no source file inside the project.`);
      return;
    }
    const abs = path.resolve(item.root, item.file);
    const doc = await vscode.workspace.openTextDocument(vscode.Uri.file(abs));
    const line = Math.max(0, item.line - 1);
    const col = Math.max(0, item.col - 1);
    const pos = new vscode.Position(line, col);
    await vscode.window.showTextDocument(doc, {
      selection: new vscode.Range(pos, pos),
      preview: false,
    });
  }

  async addToGroup(node?: LibraryNode): Promise<void> {
    const group: LibraryGroupId = node?.nodeKind === "group" ? node.group.id : "blocks";
    const root =
      node?.nodeKind === "group"
        ? node.group.root
        : discoverProjectRoots((vscode.workspace.workspaceFolders ?? []).map((f) => f.uri.fsPath))[0]?.root;
    if (!root) {
      void vscode.window.showWarningMessage("Open a ROS package folder (package.xml) first.");
      return;
    }
    if (this.host.onLibraryAdd) {
      await this.host.onLibraryAdd(group, root);
      return;
    }
    void vscode.window.showInformationMessage(`Create in fw Library (${group}) will open the spec editor.`);
  }
}
