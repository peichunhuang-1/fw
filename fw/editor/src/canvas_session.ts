// What the canvas of a graph file and of a tree file have alike: one text document however many tabs
// show it, the messages to those tabs and the tests' probes through them, the questions tests answer in place of VS
// Code's, an edit made from the canvas, and the layout file that keeps where the nodes are.
//
// A subclass's own fields are set after this constructor has run (ES2022 class fields), so it calls nothing a subclass
// overrides; the subclass's constructor reads the document (reparse) and starts what it loads.
import * as path from "node:path";
import * as vscode from "vscode";
import type { CanvasToPage, Positions, Probe, Target } from "../shared/protocol";
import { WORLD_ID } from "../shared/protocol";
import type { BuildSteps } from "./block_ui";
import { pickTypeRow, runBuild } from "./block_ui";
import type { Change, Operation } from "./edit_command";
import { minimalChange, runEdit } from "./edit_command";
import type { GraphEditor } from "./graph_editor";
import type { Exposed, Placed, Routes } from "./layout";
import { carriedRoutes, layoutPath, LayoutWriter, readLayoutFile, writeLayoutText } from "./layout";
import type { Manifest } from "./manifest";
import type { Choice, TypeRow } from "./new_block";

// The first group that is not `own`; with none, a new one beside it
function besideOf(
  own: vscode.ViewColumn | undefined,
  groups: readonly (vscode.ViewColumn | undefined)[],
): vscode.ViewColumn {
  return groups.find((g) => g !== undefined && g !== own) ?? vscode.ViewColumn.Beside;
}

// Op: the operations of fw the canvas edits the file with
export abstract class CanvasSession<ToPage, Op extends Operation> {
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
  pickType = (title: string, types: TypeRow[], now?: string | null) => pickTypeRow(title, types, now);
  confirmBuild = async (message: string, actions: string[]) =>
    vscode.window.showInformationMessage(message, ...actions);
  build: BuildSteps["build"] = runBuild;
  // The layout file: where the nodes are, the lines of the last automatic layout, and (a graph's) the ports each
  // group's folded node shows. layoutText is what the file holds as far as we know, to tell our writes
  // from someone else's.
  protected layoutFile: string;
  // Why this file is not changed from the canvas (an installed package's); null: it is
  protected viewOnly: string | null = null;
  protected layout: Positions;
  protected routes: Routes;
  // A graph's canvas has a layout for each target: layout and routes are those of the one it shows. other: the other
  // one's; null: the sim target has none of its own, and goes where the real one's nodes go
  private shows: Target = "real";
  private other: Placed | null = null;
  private followed = ""; // the sim target's places as they were taken from the real one's: as long as they are the same, it follows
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
    this.other = read.sim;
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
  // The nodes a line's ends are at in the layout: its own, but for one folded into another (a group's)
  protected endsOf(e: { source: string; target: string }): [string, string] {
    return [e.source, e.target];
  }
  // The nodes that have a tab of their own, by tab: moved together, they keep the lines between them
  protected ownTabs(): string[][] {
    return [];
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
  // change: operations of `fw <editCommand> edit`, or what chooses them, or makes the new text itself, when its turn
  // comes: whatever depends on what the file has (a name that is free, a list written whole) is chosen there
  private editing: Promise<unknown> = Promise.resolve();
  protected edit(change: Change<Op>): Promise<boolean> {
    const run = this.editing.then(() => this.editNow(change));
    this.editing = run.catch(() => undefined);
    return run;
  }
  // The edits asked for so far are in the document
  protected edited(): Promise<unknown> {
    return this.editing;
  }
  // Which of fw's commands changes this file
  protected abstract readonly editCommand: "graph" | "tree";

  // fw runs beside the editor, so the text may change while it works, or while the change is on its way into the
  // document (VS Code refuses it then): what was made is of the text it was given, and is only put in place of that one
  private async editNow(change: Change<Op>): Promise<boolean> {
    const fails = (error: string) => {
      this.post({ type: "editResult", error });
      return false;
    };
    if (this.viewOnly !== null) return fails(this.viewOnly); // an installed package's file: shown, not changed
    for (const until = Date.now() + 5000; Date.now() < until;) {
      const before = this.doc.getText();
      const asked = typeof change === "function" ? change(before) : change;
      const result = Array.isArray(asked)
        ? await runEdit(this.editCommand, this.doc.uri.fsPath, before, asked, await this.editor.editEnv(this.doc.uri))
        : asked;
      if (this.doc.getText() !== before) continue;
      if ("error" in result) return fails(result.error);
      this.post({ type: "editResult", error: null });
      const replace = minimalChange(before, result.text);
      if (!replace || (await this.put(replace))) return true;
      if (this.doc.getText() === before) return fails("VS Code did not make this change to the file");
    }
    return fails("the file kept changing while the canvas was to change it: do it again");
  }

  private put(replace: { start: number; end: number; text: string }): Thenable<boolean> {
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

  // The text the canvas reads: the file's own, unless the canvas shows it as something else (a sub-graph's, as a graph:
  // subgraph_view.ts)
  protected viewText(): string {
    return this.doc.getText();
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
    if (this.other) this.other.nodes[id] = { x, y }; // new under both targets
    this.keepLayout();
  }

  protected unplace(id: string) {
    delete this.layout[id];
    delete this.other?.nodes[id];
  }

  protected moved(nodes: { id: string; x: number; y: number }[]) {
    this.fixPositions();
    const before = { ...this.layout };
    for (const n of nodes) {
      const id = this.layoutId(n.id);
      if (id !== null) this.layout[id] = { x: n.x, y: n.y };
    }
    // A line drawn for where a node was no longer stands
    const ids = new Set(nodes.map((n) => n.id));
    const edges = this.edgesNow();
    const carried = carriedRoutes(this.ownTabs(), edges, this.routes, before, this.layout);
    for (const e of edges) if (this.endsOf(e).some((id) => ids.has(id))) delete this.routes[e.id];
    Object.assign(this.routes, carried);
    this.keepLayout();
    this.reparse();
  }

  // The page places every node (ELK, with the sizes it measured) and draws the lines; what it did not place, which it
  // had not shown yet, is placed here as before. What a tab of its own shows goes along as it is, its lines too.
  protected autoLayout(nodes: { id: string; x: number; y: number }[], routes: Routes) {
    const before = { ...this.positionsNow(), ...this.layout };
    this.layout = {};
    for (const n of nodes) {
      const id = this.layoutId(n.id);
      if (id !== null) this.layout[id] = { x: n.x, y: n.y };
    }
    this.routes = { ...carriedRoutes(this.ownTabs(), this.edgesNow(), this.routes, before, this.layout), ...routes };
    this.reparse();
    this.fixPositions();
    this.keepLayout();
  }

  // The sim target's places while it has none of its own: the real one's, but for the robot node, which is much taller
  // there and would cover what is under it. It goes where a graph without a layout has it.
  private follow(real: Placed): Placed {
    const sim = structuredClone(real);
    delete sim.nodes[WORLD_ID];
    this.followed = writeLayoutText(sim.nodes, sim.edges);
    return sim;
  }
  private follows(sim: Placed): boolean {
    return writeLayoutText(sim.nodes, sim.edges) === this.followed;
  }

  // The canvas shows the other target: its places
  protected showLayoutOf(target: Target) {
    if (target === this.shows) return;
    const left = { nodes: this.layout, edges: this.routes };
    const next = this.other ?? this.follow(left);
    this.shows = target;
    this.other = target === "real" && this.follows(left) ? null : left;
    this.layout = next.nodes;
    this.routes = next.edges;
    this.reparse();
  }

  // A node's place under a new name, under both targets; the old name stays until the file is saved, for an undo
  protected renamePlace(from: string, to: string, at: { x: number; y: number }) {
    this.layout[to] = at;
    const there = this.other?.nodes[from];
    if (there) this.other!.nodes[to] = there;
  }

  protected keepLayout() {
    if (this.viewOnly !== null) return; // where the nodes are stays in this view: the package's folder is not ours
    const shown = { nodes: this.layout, edges: this.routes };
    const [real, sim] =
      this.shows === "real" ? [shown, this.other] : [this.other ?? shown, this.follows(shown) ? null : shown];
    const text = writeLayoutText(real.nodes, real.edges, this.exposed, sim);
    if (text === this.layoutText) return;
    this.layoutText = text;
    void this.layoutWriter.write(text);
  }

  // What the file names and the canvas no longer has, once the file is saved
  private pruneLayout() {
    const here = this.positionsNow();
    if (!here) return;
    const edges = new Set(this.edgesNow().map((e) => e.id));
    const prune = ({ nodes, edges: routes }: Placed): Placed => ({
      nodes: Object.fromEntries(Object.entries(nodes).filter(([id]) => id in here)),
      edges: Object.fromEntries(Object.entries(routes).filter(([id]) => edges.has(id))),
    });
    ({ nodes: this.layout, edges: this.routes } = prune({ nodes: this.layout, edges: this.routes }));
    if (this.other) this.other = prune(this.other);
    this.pruneExposed();
    if (Object.keys(this.layout).length > 0 || this.layoutText !== "") this.keepLayout();
  }

  // The ports shown on groups' folded nodes that no longer stand (a graph's)
  protected pruneExposed() {}

  private layoutChangedOutside() {
    const read = readLayoutFile(this.layoutFile);
    if (read.text === this.layoutText) return;
    // During a write of ours the file may hold what we wrote before; the last write puts it right
    this.layoutText = read.text;
    const real = { nodes: read.nodes, edges: read.edges };
    const shown = this.shows === "sim" ? (read.sim ?? this.follow(real)) : real;
    this.layout = shown.nodes;
    this.routes = shown.edges;
    this.other = this.shows === "sim" ? real : read.sim;
    if (this.exposedPorts) this.exposed = read.exposed;
    this.reparse();
  }
}
