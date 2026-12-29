// Native VS Code TreeView ("fw Library", view id `fw.library`) in the Explorer sidebar.
// Lists project Blocks, Types, Parameters, and Hardware by merging `fw spec list` with `fw manifest`, each group with an inline `+`;
// then the project's Sub-graphs and Trees, and the Installed Packages `fw packages --json` finds.
import * as fs from "node:fs";
import * as path from "node:path";
import * as vscode from "vscode";
import type { LibraryGroupId } from "../shared/spec_protocol";
import { fwRunProblem, runFw } from "./fw_process";
import type { AssetEntry, InstalledPackage, LibraryEntry, LibraryGroupData } from "./library_model";
import {
  buildLibraryGroups,
  discoverProjectRoots,
  installedAssets,
  installedTypes,
  otherPackages,
  packageTooltip,
  projectAssets,
  readInstalledPackages,
  readPackageName,
} from "./library_model";
import { amentPrefixes, manifestStamp, runManifest } from "./manifest";
import type { ProjectEnv } from "./project_env";
import { collectUnsavedProjectFiles, isUnderProjectRoot, SpecClient } from "./spec_client";
import type { TypeSummary } from "./type_doc_model";

export type { AssetEntry, InstalledPackage, LibraryEntry, LibraryGroupData };

export type LibraryNode =
  | { nodeKind: "project"; root: string; name: string }
  | { nodeKind: "group"; group: LibraryGroupData }
  | { nodeKind: "item"; item: LibraryEntry }
  | { nodeKind: "assets"; label: string; kind: AssetEntry["kind"]; items: AssetEntry[] }
  | { nodeKind: "asset"; asset: AssetEntry }
  | { nodeKind: "installed"; root: string; packages: InstalledPackage[]; error: string | null }
  | { nodeKind: "package"; root: string; pkg: InstalledPackage }
  | { nodeKind: "types"; root: string; pkg: InstalledPackage }
  | { nodeKind: "type"; root: string; type: TypeSummary }
  | { nodeKind: "message"; text: string };

interface ProjectData {
  groups: LibraryGroupData[];
  subgraphs: AssetEntry[];
  trees: AssetEntry[];
  installed: InstalledPackage[];
  installedError: string | null;
  error: string | null;
}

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

  private cache = new Map<string, Promise<ProjectData>>();
  private stamps = new Map<string, string>();
  private prefixes = new Map<string, string[]>(); // per workspace folder: its AMENT_PREFIX_PATH, once known
  private disposables: vscode.Disposable[] = [];
  private debounceTimer: NodeJS.Timeout | undefined;
  private pollTimer: NodeJS.Timeout | undefined;

  constructor(private host: LibraryHost) {
    const watcher = vscode.workspace.createFileSystemWatcher("**/*.{cpp,cc,hpp,h,msg,subgraph.yaml,tree.yaml}");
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
      const next = manifestStamp(path.join(folder, "install"), this.prefixes.get(folder) ?? []);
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

  private loadProject(root: string): Promise<ProjectData> {
    const hit = this.cache.get(root);
    if (hit) return hit;
    const p = this.fetchProject(root);
    this.cache.set(root, p);
    return p;
  }

  private async fetchProject(root: string): Promise<ProjectData> {
    const env = await this.resolveEnv(root);
    for (const f of vscode.workspace.workspaceFolders ?? []) {
      const folder = f.uri.fsPath;
      if (root === folder || root.startsWith(folder + path.sep))
        this.prefixes.set(folder, amentPrefixes(env, path.join(folder, "install")));
    }
    const own = readPackageName(root);
    const { subgraphs, trees } = projectAssets(root, own);
    const failed = (error: string): ProjectData => ({
      groups: [],
      subgraphs,
      trees,
      installed: [],
      installedError: null,
      error,
    });
    const ac = new AbortController();
    // Check fw_spec schema compatibility first
    const schemaRes = await this.host.specClient.schema(root, env, ac.signal);
    if (!schemaRes.ok) return failed(schemaRes.error);
    const unsaved = collectUnsavedProjectFiles(root, vscode.workspace.textDocuments);
    const [listed, manifestRes, packagesRun] = await Promise.all([
      this.host.specClient.list(root, env, unsaved, ac.signal),
      runManifest(root, env, ac.signal),
      runFw(["packages", "--json"], { cwd: root, env, signal: ac.signal }),
    ]);
    if (!listed.ok) return failed(listed.error);
    const manifestBlocks = manifestRes.manifest ? [...manifestRes.manifest.blocks.values()] : [];
    // fw packages exits 1 when it found a problem (two packages registering one block, ...) but still prints them all
    let installed: InstalledPackage[] = [];
    let installedError: string | null = null;
    if (packagesRun.kind === "ended" && packagesRun.stdout.trim()) {
      const read = readInstalledPackages(packagesRun.stdout);
      if (typeof read === "string") installedError = read;
      else installed = otherPackages(read.packages, own);
    } else {
      installedError = fwRunProblem(["packages"], packagesRun) ?? "fw packages printed nothing";
    }
    return {
      groups: buildLibraryGroups(listed.data.items, manifestBlocks, own, root),
      subgraphs,
      trees,
      installed,
      installedError,
      error: null,
    };
  }

  async getChildren(element?: LibraryNode): Promise<LibraryNode[]> {
    const folders = (vscode.workspace.workspaceFolders ?? []).map((f) => f.uri.fsPath);
    const projects = discoverProjectRoots(folders);
    if (!element) {
      if (projects.length === 0) {
        return [{ nodeKind: "message", text: "Open a ROS package folder (package.xml) to view fw Library" }];
      }
      const [only] = projects;
      if (projects.length === 1 && only) {
        return this.getChildren({ nodeKind: "project", root: only.root, name: only.name });
      }
      return projects.map((p) => ({ nodeKind: "project", root: p.root, name: p.name }));
    }
    if (element.nodeKind === "project") {
      const data = await this.loadProject(element.root);
      const assets: LibraryNode[] = [
        { nodeKind: "assets", label: "Sub-graphs", kind: "subgraph", items: data.subgraphs },
        { nodeKind: "assets", label: "Trees", kind: "tree", items: data.trees },
      ];
      if (data.error) return [{ nodeKind: "message", text: data.error }, ...assets];
      return [
        ...data.groups.map((group): LibraryNode => ({ nodeKind: "group", group })),
        ...assets,
        { nodeKind: "installed", root: element.root, packages: data.installed, error: data.installedError },
      ];
    }
    if (element.nodeKind === "assets") {
      if (element.items.length === 0) {
        const where = element.kind === "subgraph" ? "graphs/**/*.subgraph.yaml" : "graphs/**/*.tree.yaml";
        return [{ nodeKind: "message", text: `None yet (${where})` }];
      }
      return element.items.map((asset) => ({ nodeKind: "asset", asset }));
    }
    if (element.nodeKind === "installed") {
      if (element.error) return [{ nodeKind: "message", text: element.error }];
      if (element.packages.length === 0)
        return [{ nodeKind: "message", text: "No other fw packages on AMENT_PREFIX_PATH" }];
      return element.packages.map((pkg) => ({ nodeKind: "package", root: element.root, pkg }));
    }
    if (element.nodeKind === "package") {
      const assets: LibraryNode[] = installedAssets(element.pkg).map((asset) => ({ nodeKind: "asset", asset }));
      const types: LibraryNode[] = element.pkg.docsIndex
        ? [{ nodeKind: "types", root: element.root, pkg: element.pkg }]
        : [];
      if (assets.length + types.length === 0) return [{ nodeKind: "message", text: "No types, sub-graphs or trees" }];
      return [...types, ...assets];
    }
    if (element.nodeKind === "types") {
      const types = installedTypes(element.pkg);
      if (typeof types === "string") return [{ nodeKind: "message", text: types }];
      if (types.length === 0) return [{ nodeKind: "message", text: "No types" }];
      return types.map((type) => ({ nodeKind: "type", root: element.root, type }));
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
        g.id === "blocks"
          ? "symbol-module"
          : g.id === "types"
            ? "symbol-struct"
            : g.id === "params"
              ? "settings-gear"
              : "circuit-board",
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
        !it.readable
          ? "lock"
          : it.group === "blocks"
            ? it.built
              ? "symbol-class"
              : "circle-outline"
            : "symbol-interface",
      );
      t.command = {
        command: "fw.library.openItem",
        title: "Open source",
        arguments: [it],
      };
      return t;
    }
    if (element.nodeKind === "assets") {
      const t = new vscode.TreeItem(
        element.label,
        element.items.length > 0 ? vscode.TreeItemCollapsibleState.Expanded : vscode.TreeItemCollapsibleState.Collapsed,
      );
      t.description = String(element.items.length);
      t.contextValue = `fw.library.assets.${element.kind}`;
      t.iconPath = new vscode.ThemeIcon(element.kind === "subgraph" ? "type-hierarchy" : "list-tree");
      return t;
    }
    if (element.nodeKind === "asset") {
      const a = element.asset;
      const t = new vscode.TreeItem(a.name, vscode.TreeItemCollapsibleState.None);
      t.description = a.readOnly ? a.ref : path.dirname(a.ref) === "." ? "" : path.dirname(a.ref);
      t.tooltip = `${a.ref}\n${a.file}${a.readOnly ? "\n(installed: read-only)" : ""}`;
      t.contextValue = `fw.library.asset.${a.kind}${a.readOnly ? ".installed" : ""}`;
      t.iconPath = new vscode.ThemeIcon(a.readOnly ? "lock" : a.kind === "subgraph" ? "type-hierarchy" : "list-tree");
      t.command = { command: "fw.library.openAsset", title: "Open", arguments: [a] };
      return t;
    }
    if (element.nodeKind === "installed") {
      const t = new vscode.TreeItem("Installed Packages", vscode.TreeItemCollapsibleState.Collapsed);
      t.description = element.error ? "unavailable" : String(element.packages.length);
      t.contextValue = "fw.library.installed";
      t.iconPath = new vscode.ThemeIcon("library");
      return t;
    }
    if (element.nodeKind === "types") {
      const t = new vscode.TreeItem("Types", vscode.TreeItemCollapsibleState.Collapsed);
      t.description = String(element.pkg.counts.types);
      t.iconPath = new vscode.ThemeIcon("symbol-struct");
      return t;
    }
    if (element.nodeKind === "type") {
      const ty = element.type;
      const t = new vscode.TreeItem(ty.id, vscode.TreeItemCollapsibleState.None);
      t.description = [ty.kind, ty.wire ?? ""].filter(Boolean).join(" · ");
      t.tooltip = ty.description || ty.id;
      t.contextValue = "fw.library.type";
      t.iconPath = new vscode.ThemeIcon("symbol-interface");
      t.command = { command: "fw.showTypeDoc", title: "Show Type Doc", arguments: [ty.id, element.root] };
      return t;
    }
    if (element.nodeKind === "package") {
      const p = element.pkg;
      const t = new vscode.TreeItem(p.package, vscode.TreeItemCollapsibleState.Collapsed);
      const flags = [
        p.abiStatus !== "ok" ? `ABI ${p.abiStatus}` : "",
        p.shadowed.length > 0 ? `hides ${p.shadowed.length}` : "",
      ].filter(Boolean);
      t.description = [p.version ?? "", ...flags].filter(Boolean).join(" · ");
      t.tooltip = packageTooltip(p);
      t.contextValue = "fw.library.package";
      t.iconPath = new vscode.ThemeIcon(p.abiStatus === "ok" ? "package" : "warning");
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

  // A tree opens in the tree editor, a project's sub-graph on the graph canvas (its sub-graph mode). An installed sub-graph
  // is under a prefix the user does not own: it opens as text, read-only
  async openAsset(asset: AssetEntry): Promise<void> {
    const uri = vscode.Uri.file(asset.file);
    if (asset.kind === "tree") await vscode.commands.executeCommand("vscode.openWith", uri, "fw.tree");
    else if (!asset.readOnly) await vscode.commands.executeCommand("vscode.openWith", uri, "fw.graph");
    else await vscode.window.showTextDocument(await vscode.workspace.openTextDocument(uri), { preview: true });
  }

  // An installed sub-graph or tree, copied into the project (graphs/subgraphs/ or graphs/trees/) to be changed there,
  // and opened in its editor. Placing the copy means writing its path, not pkg://: the two are different files.
  async copyToProject(asset: AssetEntry, root?: string): Promise<void> {
    const project =
      root ?? discoverProjectRoots((vscode.workspace.workspaceFolders ?? []).map((f) => f.uri.fsPath))[0]?.root;
    if (!project) {
      void vscode.window.showWarningMessage("Open a ROS package folder (package.xml) to copy it into.");
      return;
    }
    const dir = path.join(project, "graphs", asset.kind === "subgraph" ? "subgraphs" : "trees");
    const target = path.join(dir, path.basename(asset.file));
    if (fs.existsSync(target)) {
      void vscode.window.showWarningMessage(
        `${path.relative(project, target)} is there already: rename or remove it first.`,
      );
      return;
    }
    try {
      fs.mkdirSync(dir, { recursive: true });
      fs.copyFileSync(asset.file, target, fs.constants.COPYFILE_EXCL);
    } catch (e) {
      void vscode.window.showErrorMessage(`Cannot copy ${asset.ref}: ${e instanceof Error ? e.message : String(e)}`);
      return;
    }
    this.refresh();
    await this.openAsset({
      ...asset,
      file: target,
      ref: path.relative(path.join(project, "graphs"), target).split(path.sep).join("/"),
      package: readPackageName(project),
      readOnly: false,
    });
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
