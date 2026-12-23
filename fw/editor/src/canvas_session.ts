// What the canvas of a graph file and of a tree file have alike: one text document however many tabs
// show it, the messages to those tabs and the tests' probes through them, the questions tests answer in place of VS
// Code's, an edit made from the canvas, and the layout file that keeps where the nodes are.
//
// A subclass's own fields are set after this constructor has run (ES2022 class fields), so it calls nothing a subclass
// overrides; the subclass's constructor reads the document (reparse) and starts what it loads.
import * as path from "node:path";
import * as vscode from "vscode";
import type { CanvasToPage, Positions, Probe } from "../shared/protocol";
import { BUILD_TIMEOUT_MS, pickTypeRow } from "./block_ui";
import type { FwRun } from "./fw_process";
import { runFw } from "./fw_process";
import type { GraphEditor } from "./graph_editor";
import type { EditResult } from "./graph_edits";
import { minimalChange } from "./graph_edits";
import type { Exposed, Routes } from "./layout";
import { layoutPath, LayoutWriter, readLayoutFile, writeLayoutText } from "./layout";
import type { Manifest } from "./manifest";
import type { Choice, TypeRow } from "./new_block";

// The first group that is not `own`; with none, a new one beside it
function besideOf(
  own: vscode.ViewColumn | undefined,
  groups: readonly (vscode.ViewColumn | undefined)[],
): vscode.ViewColumn {
  return groups.find((g) => g !== undefined && g !== own) ?? vscode.ViewColumn.Beside;
}

export abstract class CanvasSession<ToPage> {
  readonly cspViolations: string[] = [];
  readonly pageErrors: string[] = []; // what the pages could not draw, or threw (fw/shared/page_guard.tsx)
  protected panels = new Set<vscode.WebviewPanel>();
  protected status: string | null = null;
  protected statusBuild = false; // the status says the project is not built: the page offers Build
  protected debounce: NodeJS.Timeout | undefined;
  protected running: AbortController | undefined;
  protected loading: AbortController | undefined;
  protected manifestTimer: NodeJS.Timeout | undefined;
  protected manifest: Manifest | null = null;
  protected manifestFailure: string | null = null;
  private probes = new Map<number, (value: unknown) => void>();
  private nextProbe = 1;
  // Tests answer in place of these
  tell = (message: string): void => void vscode.window.showInformationMessage(message);
  pick = async <T extends string>(title: string, choices: Choice<T>[]): Promise<T | undefined> =>
    (
      await vscode.window.showQuickPick(
        choices.map((c) => ({ ...c })),
        { title },
      )
    )?.value;
  pickType = (title: string, types: TypeRow[]) => pickTypeRow(title, types);
  confirmBuild = async (message: string, actions: string[]) =>
    vscode.window.showInformationMessage(message, ...actions);
  build = (workspace: string, pkg: string, env: NodeJS.ProcessEnv, signal: AbortSignal): Promise<FwRun> =>
    runFw(["build", "--packages-select", pkg], {
      cwd: workspace,
      env,
      signal,
      program: "colcon",
      timeoutMs: BUILD_TIMEOUT_MS,
    });
  // The layout file: where the nodes are, the lines of the last automatic layout, and (a graph's) the ports each
  // group's folded node shows. layoutText is what the file holds as far as we know, to tell our writes
  // from someone else's.
  protected layoutFile: string;
  // Why this file is not changed from the canvas (an installed package's); null: it is
  protected viewOnly: string | null = null;
  protected layout: Positions;
  protected routes: Routes;
  protected exposed: Exposed = {};
  protected layoutText: string;
  private layoutWriter: LayoutWriter;
  private layoutWatcher: vscode.FileSystemWatcher;
  private saved: vscode.Disposable;

  // exposedPorts: the layout file keeps the ports groups' folded nodes show (a graph's does, a tree's does not)
  constructor(
    readonly doc: vscode.TextDocument,
    protected editor: GraphEditor,
    private exposedPorts: boolean,
  ) {
    this.layoutFile = layoutPath(doc.uri.fsPath);
    const read = readLayoutFile(this.layoutFile);
    this.layout = read.nodes;
    this.routes = read.edges;
    if (exposedPorts) this.exposed = read.exposed;
    this.layoutText = read.text;
    this.layoutWriter = new LayoutWriter(this.layoutFile, (m) => editor.log.appendLine(m));
    this.layoutWatcher = vscode.workspace.createFileSystemWatcher(
      new vscode.RelativePattern(vscode.Uri.file(path.dirname(this.layoutFile)), path.basename(this.layoutFile)),
    );
    const reload = () => this.layoutChangedOutside();
    this.layoutWatcher.onDidCreate(reload);
    this.layoutWatcher.onDidChange(reload);
    this.layoutWatcher.onDidDelete(reload);
    // An undo brings a deleted node back to its place, so names leave the layout file only when the file is saved.
    // Reload the companion layout immediately when it is saved in VS Code (e.g. by a rename) so a graph save
    // immediately afterward does not prune against stale in-memory routes before the OS watcher fires.
    const layoutUri = vscode.Uri.file(this.layoutFile).toString();
    this.saved = vscode.workspace.onDidSaveTextDocument((d) => {
      if (d.uri.toString() === doc.uri.toString()) this.pruneLayout();
      else if (d.uri.toString() === layoutUri) this.layoutChangedOutside();
    });
  }

  // The page again from the text and what fw said of it
  protected abstract reparse(): void;
  // Where the nodes are now, by their ids in the layout file; null: nothing is shown yet
  protected abstract positionsNow(): Positions | null;
  // The lines on the canvas now
  protected abstract edgesNow(): { id: string; source: string; target: string }[];
  // A node's id in the layout file, from its id on the canvas; null: one the file does not keep
  protected layoutId(id: string): string | null {
    return id;
  }

  get panelCount(): number {
    return this.panels.size;
  }

  dispose() {
    clearTimeout(this.debounce);
    this.running?.abort();
    this.loading?.abort();
    clearInterval(this.manifestTimer);
    this.layoutWatcher.dispose();
    this.saved.dispose();
  }

  // Where a file opened from a tab goes: a group beside the tab's own. Not beside the active group: after a first file
  // took the focus that is the tab's group, and the second file would cover the tab, or open a third group and narrow
  // the canvas again.
  protected besideColumn(): vscode.ViewColumn {
    const own = ([...this.panels].find((p) => p.active) ?? [...this.panels][0])?.viewColumn;
    return besideOf(
      own,
      vscode.window.tabGroups.all.map((g) => g.viewColumn),
    );
  }

  protected post(message: ToPage | CanvasToPage) {
    for (const p of this.panels) void p.webview.postMessage(message);
  }

  protected setStatus(message: string | null, build = false) {
    this.status = message;
    this.statusBuild = build;
    this.post({ type: "status", message, build });
  }

  // Tests look at the page through this (webview/test_probe.ts): its answer, or null when it gives none in time. A
  // drag takes as many frames as it has steps, and a window behind others gets few of them.
  protected probePage(panel: vscode.WebviewPanel, probe: Probe): Promise<unknown> {
    const id = this.nextProbe++;
    return new Promise((resolve) => {
      const timer = setTimeout(
        () => {
          this.probes.delete(id);
          resolve(null);
        },
        probe.action.toLowerCase().includes("drag") || probe.action.toLowerCase().includes("drop") ? 10_000 : 1000,
      );
      this.probes.set(id, (value) => {
        clearTimeout(timer);
        resolve(value);
      });
      void panel.webview.postMessage({ type: "probe", id, probe } satisfies CanvasToPage);
    });
  }

  // The page's answer to a probe
  protected answered(id: number, value: unknown) {
    this.probes.get(id)?.(value);
    this.probes.delete(id);
  }

  // The canvas asks; the document is what changes, and everything else follows from that as with any other edit.
  // One at a time: each reads the text the one before it made. Two sent close together (quick deletes, a drag then a
  // rename) both read the text before either landed, and the second was put at offsets the first had moved.
  private editing: Promise<unknown> = Promise.resolve();
  protected edit(change: (text: string) => EditResult): Promise<boolean> {
    const run = this.editing.then(() => this.editNow(change));
    this.editing = run.catch(() => undefined);
    return run;
  }

  private async editNow(change: (text: string) => EditResult): Promise<boolean> {
    if (this.viewOnly !== null) {
      // an installed package's file: shown, not changed
      this.post({ type: "editResult", error: this.viewOnly });
      return false;
    }
    const before = this.doc.getText();
    const changed = change(this.viewText());
    const result = "error" in changed ? changed : this.toFile(changed.text);
    if ("error" in result) {
      this.post({ type: "editResult", error: result.error });
      return false;
    }
    this.post({ type: "editResult", error: null });
    const replace = minimalChange(before, result.text);
    if (!replace) return true;
    this.fixPositions();
    this.keepLayout();
    const edit = new vscode.WorkspaceEdit();
    edit.replace(
      this.doc.uri,
      new vscode.Range(this.doc.positionAt(replace.start), this.doc.positionAt(replace.end)),
      replace.text,
    );
    return vscode.workspace.applyEdit(edit);
  }

  // The text the canvas reads and edits, and what an edit of it makes of the file: the file's own, unless the canvas
  // shows it as something else (a sub-graph's, as a graph: subgraph_view.ts)
  protected viewText(): string {
    return this.doc.getText();
  }
  protected toFile(text: string): EditResult {
    return { text };
  }

  // ---- The layout file ----

  // The first change made on the canvas fixes where everything is: otherwise a new edge would move all that is
  // placed automatically, under the hand of whoever is wiring. Text edits leave it automatic.
  protected fixPositions() {
    const now = this.positionsNow();
    if (now) this.layout = { ...now, ...this.layout };
  }

  protected placeNew(id: string, x: number, y: number) {
    this.fixPositions();
    this.layout[id] = { x, y };
    this.keepLayout();
  }

  protected moved(nodes: { id: string; x: number; y: number }[]) {
    this.fixPositions();
    for (const n of nodes) {
      const id = this.layoutId(n.id);
      if (id !== null) this.layout[id] = { x: n.x, y: n.y };
    }
    // A line drawn for where a node was no longer stands
    const ids = new Set(nodes.map((n) => n.id));
    for (const e of this.edgesNow()) if (ids.has(e.source) || ids.has(e.target)) delete this.routes[e.id];
    this.keepLayout();
    this.reparse();
  }

  // The page places every node (ELK, with the sizes it measured) and draws the lines; what it did not place, which it
  // had not shown yet, is placed here as before
  protected autoLayout(nodes: { id: string; x: number; y: number }[], routes: Routes) {
    this.layout = {};
    for (const n of nodes) {
      const id = this.layoutId(n.id);
      if (id !== null) this.layout[id] = { x: n.x, y: n.y };
    }
    this.routes = { ...routes };
    this.reparse();
    this.fixPositions();
    this.keepLayout();
  }

  protected keepLayout() {
    if (this.viewOnly !== null) return; // where the nodes are stays in this view: the package's folder is not ours
    const text = writeLayoutText(this.layout, this.routes, this.exposed);
    if (text === this.layoutText) return;
    this.layoutText = text;
    void this.layoutWriter.write(text);
  }

  // What the file names and the canvas no longer has, once the file is saved
  private pruneLayout() {
    const here = this.positionsNow();
    if (!here) return;
    const kept: Positions = {};
    for (const id of Object.keys(this.layout)) if (id in here) kept[id] = this.layout[id];
    this.layout = kept;
    const edges = new Set(this.edgesNow().map((e) => e.id));
    for (const id of Object.keys(this.routes)) if (!edges.has(id)) delete this.routes[id];
    this.pruneExposed();
    if (Object.keys(kept).length > 0 || this.layoutText !== "") this.keepLayout();
  }

  // The ports shown on groups' folded nodes that no longer stand (a graph's)
  protected pruneExposed() {}

  private layoutChangedOutside() {
    const read = readLayoutFile(this.layoutFile);
    if (read.text === this.layoutText) return;
    // During a write of ours the file may hold what we wrote before; the last write puts it right
    this.layoutText = read.text;
    this.layout = read.nodes;
    this.routes = read.edges;
    if (this.exposedPorts) this.exposed = read.exposed;
    this.reparse();
  }
}
