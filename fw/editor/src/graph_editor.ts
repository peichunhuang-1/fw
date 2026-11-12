// A graph file on the canvas. The text document is the truth: undo, the unsaved mark, saving and outside changes are
// VS Code's (§4.9).
import * as crypto from "node:crypto";
import * as fs from "node:fs";
import * as path from "node:path";
import * as vscode from "vscode";
import { AgentClient } from "./agent_client";
import type { BoxInfo, CrashRecord } from "./agent_client";
import { runCheck, runGraphCheckFiles, runTreeCheck } from "./check";
import type { CheckDiagnostic, TreeInfo } from "./check";
import { replaceCandidates, scaffoldArgs } from "./block_ports";
import type { ReplaceCandidate, TreeCandidate } from "./block_ports";
import { fwRunProblem, lastLine, runFw } from "./fw_process";
import type { FwRun } from "./fw_process";
import { BUILD_TIMEOUT_MS, offerBuild, pickTypeRow, waitFor } from "./block_ui";
import { askNewBlock, readTypes } from "./new_block";
import type { Choice, GraphKind, TypeRow } from "./new_block";
import { addBlock, addBox, addEdge, addResource, boxNames, declaredNames, emptyGraphText, freshName, minimalChange, moveToBox, remove, rename, renameBox, replaceBlock } from "./graph_edits";
import type { EditResult } from "./graph_edits";
import { parseGraph, positionsOf } from "./graph_model";
import { GraphRun, projectRoot } from "./graph_run";
import { LayoutWriter, layoutPath, readLayoutFile, writeLayoutText } from "./layout";
import type { Positions } from "./layout";
import { FILE_RESOURCE, manifestStamp, runManifest } from "./manifest";
import type { Manifest } from "./manifest";
import type { LiveSample, TapRefused, TapSwitch } from "./live_stats";
import { configFilesOf, pendingGroups } from "./pending_view";
import type { ParamsResult, ParamsUnit, PendingGroup, PendingLine } from "./pending_view";
import type { NewProject } from "./new_project";
import { ProjectEnv } from "./project_env";
import type { FromWebview, GraphView, PaletteItem, Probe, Problem, TapKind, ThreadBudget, ToWebview } from "./protocol";
import { runView } from "./run_state";
import type { BtXml } from "./bt_xml";
import type { TreeEditor } from "./tree_editor";
import { treeRelative } from "./tree_editor";
import { blockTrees, tapRequest, treeInstances } from "./tree_live";
import type { TreeInstance } from "./tree_live";
import { TREE_VIEW_TYPE } from "./tree_protocol";
import { TREE_SUFFIX, listTreeFiles, treeBlockName, treePaletteItems } from "./tree_files";
import { parse as parseYaml } from "yaml";

const CHECK_DEBOUNCE_MS = 300;
const MANIFEST_POLL_MS = 1000;
const PARAMS_REFRESH_MS = 250;  // an algorithm can propose on every frame
const TREE_CHECKS_AT_ONCE = 4;  // Replace reads every tree file's interface
export const VIEW_TYPE = "fw.graph";

// doc: the file the diagnostic is placed in, when it is open here (a tree file's may not be: the line is kept as is)
export function toVscodeDiagnostic(d: CheckDiagnostic, doc: vscode.TextDocument | null): vscode.Diagnostic {
  let range = new vscode.Range(0, 0, 0, 0);
  if (!doc && d.line > 0) {
    range = new vscode.Range(d.line - 1, Math.max(d.column - 1, 0), d.line - 1, Number.MAX_SAFE_INTEGER);
  } else if (doc && d.line > 0 && d.line <= doc.lineCount) {
    const line = doc.lineAt(d.line - 1);
    const start = Math.min(Math.max(d.column - 1, line.firstNonWhitespaceCharacterIndex), line.range.end.character);
    range = new vscode.Range(d.line - 1, start, d.line - 1, line.range.end.character);
  }
  const severity = d.severity === "error" ? vscode.DiagnosticSeverity.Error
                 : d.severity === "warning" ? vscode.DiagnosticSeverity.Warning
                 : vscode.DiagnosticSeverity.Information;
  const out = new vscode.Diagnostic(range, d.message, severity);
  out.source = "fw check";
  if (d.code) out.code = d.code;
  return out;
}

// Boxes report the path with its links resolved
function realPath(file: string): string {
  try {
    return fs.realpathSync(file);
  } catch {
    return file;
  }
}

// One document, however many tabs show it
export class GraphSession {
  readonly cspViolations: string[] = [];
  private panels = new Set<vscode.WebviewPanel>();
  private status: string | null = null;
  private problems: ToWebview = { type: "problems", problems: [], budget: null };
  private pendingLines: PendingLine[] = [];
  private paramsFailure: string | null = null;
  private paramsTimer: NodeJS.Timeout | undefined;
  private debounce: NodeJS.Timeout | undefined;
  private running: AbortController | undefined;
  private watcher: vscode.FileSystemWatcher | undefined;
  private watching = "";
  private treeUris = new Set<string>();  // tree files this graph's check placed diagnostics in (§4.13)
  private checked: Problem[] | null = null;  // the last check's diagnostics; null: it has not run
  private treeInfos: TreeInfo[] = [];        // and the tree files it read (K5)
  private treeFiles: string[];                // every tree file of the project, for the palette (S6e E1)
  private treeWatcher: vscode.FileSystemWatcher;
  private manifestTimer: NodeJS.Timeout | undefined;
  private probes = new Map<number, (value: unknown) => void>();
  private nextProbe = 1;
  private shown: ToWebview = { type: "graph", graph: null, parseError: null };
  private lastGraph: GraphView | null = null;
  private manifest: Manifest | null = null;
  private manifestFailure: string | null = null;
  private loading: AbortController | undefined;
  private layoutFile: string;
  private layout: Positions;
  private layoutText: string;  // what the file holds as far as we know, to tell our writes from someone else's
  private layoutWriter: LayoutWriter;
  private layoutWatcher: vscode.FileSystemWatcher;
  private saved: vscode.Disposable;
  private stopFollowing: vscode.Disposable;
  private live = new Map<number, LiveSample>();  // by pid: the last of each box, for a page that comes back
  private refused = new Map<string, TapRefused & { pid: number }>();
  private periods = new Map<string, number>();  // a resource tap's, by pid and name: the statistics do not say it
  // Tests answer in place of the input box
  ask = (prompt: string, placeHolder: string, problem?: (value: string) => string | null) =>
    vscode.window.showInputBox({ prompt, placeHolder, validateInput: problem ? (v) => problem(v) ?? undefined : undefined });
  pick = async <T extends string>(title: string, choices: Choice<T>[]): Promise<T | undefined> =>
    (await vscode.window.showQuickPick(choices.map((c) => ({ ...c })), { title }))?.value;
  pickType = (title: string, types: TypeRow[]) => pickTypeRow(title, types);
  confirmBuild = async (message: string, actions: string[]) => vscode.window.showInformationMessage(message, ...actions);
  build = (workspace: string, pkg: string, env: NodeJS.ProcessEnv, signal: AbortSignal): Promise<FwRun> =>
    runFw(["build", "--packages-select", pkg], { cwd: workspace, env, signal, program: "colcon", timeoutMs: BUILD_TIMEOUT_MS });
  confirmSave = async (action = "Save and run") => (await vscode.window.showWarningMessage("This graph has unsaved changes, and fw launch reads the file.", { modal: true }, action)) === action;
  pickBlock = (title: string, candidates: ReplaceCandidate[]) => pickCandidate(title, candidates);
  pickKind = () => vscode.window.showQuickPick(["algorithm", "driver", "tree"], { title: "What kind of block" });
  tell = (message: string): void => void vscode.window.showInformationMessage(message);
  openFile = async (file: string, line?: number) => {
    const doc = await vscode.workspace.openTextDocument(vscode.Uri.file(file));
    const editor = await vscode.window.showTextDocument(doc, { viewColumn: vscode.ViewColumn.Beside });
    if (line && line > 0) {
      const position = new vscode.Position(Math.min(line, doc.lineCount) - 1, 0);
      editor.selection = new vscode.Selection(position, position);
      editor.revealRange(new vscode.Range(position, position), vscode.TextEditorRevealType.InCenter);
    }
  };

  constructor(readonly doc: vscode.TextDocument, private editor: GraphEditor) {
    this.layoutFile = layoutPath(doc.uri.fsPath);
    const read = readLayoutFile(this.layoutFile);
    this.layout = read.nodes;
    this.layoutText = read.text;
    this.layoutWriter = new LayoutWriter(this.layoutFile, (m) => editor.log.appendLine(m));
    this.layoutWatcher = vscode.workspace.createFileSystemWatcher(
      new vscode.RelativePattern(vscode.Uri.file(path.dirname(this.layoutFile)), path.basename(this.layoutFile)));
    const reload = () => this.layoutChangedOutside();
    this.layoutWatcher.onDidCreate(reload);
    this.layoutWatcher.onDidChange(reload);
    this.layoutWatcher.onDidDelete(reload);
    // An undo brings a deleted block back to its place, so names leave the layout file only when the graph is saved
    this.saved = vscode.workspace.onDidSaveTextDocument((d) => {
      if (d.uri.toString() === doc.uri.toString()) this.pruneLayout();
    });
    const graphs = path.join(projectRoot(doc.uri.fsPath), "graphs");
    this.treeFiles = listTreeFiles(graphs);
    this.treeWatcher = vscode.workspace.createFileSystemWatcher(new vscode.RelativePattern(vscode.Uri.file(graphs), "**/*.tree.yaml"));
    const relist = () => {
      const now = listTreeFiles(graphs);
      if (now.join("\n") === this.treeFiles.join("\n")) return;
      this.treeFiles = now;
      this.post(this.paletteMessage());
    };
    this.treeWatcher.onDidCreate(relist);
    this.treeWatcher.onDidDelete(relist);
    this.reparse();
    void this.loadProject();
    this.stopFollowing = editor.runChanged((run) => {
      if (run === this.run) this.publishRun();
    });
  }

  get run(): GraphRun {
    return this.editor.runFor(this.doc.uri.fsPath);
  }

  get panelCount(): number {
    return this.panels.size;
  }

  attach(panel: vscode.WebviewPanel) {
    this.panels.add(panel);
    panel.webview.onDidReceiveMessage((m: FromWebview) => {
      switch (m.type) {
        case "ready":
          // Also after the tab comes back: a hidden webview is thrown away
          void panel.webview.postMessage(this.shown);
          void panel.webview.postMessage({ type: "status", message: this.status } satisfies ToWebview);
          void panel.webview.postMessage(this.problems);
          void panel.webview.postMessage(this.paletteMessage());
          void panel.webview.postMessage(this.runMessage());
          for (const sample of this.live.values()) void panel.webview.postMessage({ type: "live", sample } satisfies ToWebview);
          void panel.webview.postMessage(this.tapsMessage(null));
          void panel.webview.postMessage(this.paramsMessage());
          this.refreshParams();
          break;
        case "csp":
          this.cspViolations.push(`${m.directive}: ${m.blocked}`);
          this.editor.log.appendLine(`webview blocked by its content security policy: ${m.directive}: ${m.blocked}`);
          break;
        case "answer":
          this.probes.get(m.id)?.(m.value);
          this.probes.delete(m.id);
          break;
        case "add":
          void this.addFromPalette(m.item, m.box, m.x, m.y);
          break;
        case "connect":
          void this.edit((text) => addEdge(text, m.from, m.to));
          break;
        case "remove":
          void this.edit((text) => remove(text, { nodes: m.nodes, edges: m.edges, boxes: m.boxes }));
          break;
        case "openNode":
          void this.openNode(m.node);
          break;
        case "newBox":
          void this.newBox();
          break;
        case "newBlock":
          void this.newBlock(m.at ?? null);
          break;
        case "renameBox":
          void this.edit((text) => renameBox(text, m.from, m.to));
          break;
        case "moveToBox":
          void this.edit((text) => moveToBox(text, m.nodes, m.box));
          break;
        case "rename":
          void this.renameNode(m.from, m.to);
          break;
        case "moved":
          this.moved(m.nodes);
          break;
        case "autoLayout":
          this.autoLayout();
          break;
        case "run":
          void this.startRun();
          break;
        case "stop":
          void this.run.stop(this.editor.boxesOf(this.doc.uri.fsPath));
          break;
        case "refreshParams":
          this.refreshParams();
          break;
        case "commitParams":
          void this.changeParams("commit", m.units);
          break;
        case "discardParams":
          void this.changeParams("discard", m.units);
          break;
        case "clearCrashes":
          void this.clearCrashes();
          break;
        case "tap":
          void this.tap(m).then((r) => {
            if (r.error) this.post({ type: "editResult", error: r.error });
          });
          break;
      }
    });
    panel.onDidDispose(() => {
      this.panels.delete(panel);
      if (this.panels.size === 0) this.editor.close(this);
    });
  }

  documentChanged() {
    this.reparse();
    this.publishRun();
    this.treeTextChanged();
    this.editor.trees?.graphChanged(this);
  }

  // A tree file this graph may use changed (K4): its check reads the unsaved text
  treeTextChanged() {
    clearTimeout(this.debounce);
    this.debounce = setTimeout(() => void this.check(), CHECK_DEBOUNCE_MS);
  }

  // The instances of behavior blocks in this graph, SubTrees included (S6d L1)
  get treeInstances(): TreeInstance[] {
    return treeInstances(blockTrees(this.doc.getText()), this.treeInfos);
  }

  // What the last check said of a tree file (relative to graphs/), load-time checks included; null: it has not run
  treeProblems(rel: string): Problem[] | null {
    return this.checked === null ? null : this.checked.filter((d) => d.file === rel);
  }

  get tapsRefused(): (TapRefused & { pid: number })[] {
    return [...this.refused.values()];
  }

  setupChanged() {
    clearTimeout(this.debounce);
    void this.loadProject();
  }

  // A right click on a port. The URI's node exists through the edge, so there is nothing else to add.
  async connectUri(node: string, port: string, side: "in" | "out") {
    const uri = await this.ask(`The URI to connect to ${node}.${port}`, side === "in" ? "config://cam.yaml" : "out://logs/run.mcap");
    if (!uri) return;
    const uriText = uri.trim();
    if (!uriText.includes("://")) return this.post({ type: "editResult", error: `'${uriText}' is not a URI: it is written scheme://path` });
    const ours = `${node}.${port}`;
    await this.edit((text) => (side === "in" ? addEdge(text, uriText, ours) : addEdge(text, ours, uriText)));
  }

  // Whether this graph's check put diagnostics in that tree file
  placesDiagnosticsIn(uri: vscode.Uri): boolean {
    return this.treeUris.has(uri.toString());
  }

  // A behavior block's tree file (relative to graphs/), as the graph text writes it (§4.13)
  private treeOf(node: string): string | null {
    let doc: unknown;
    try {
      doc = parseYaml(this.doc.getText());
    } catch {
      return null;
    }
    const obj = (v: unknown) => (v !== null && typeof v === "object" && !Array.isArray(v) ? (v as Record<string, unknown>) : {});
    for (const box of Object.values(obj(obj(doc).boxes))) {
      const tree = obj(obj(obj(box).blocks)[node]).tree;
      if (typeof tree === "string") return tree;
    }
    return null;
  }

  async openNode(node: string) {
    const tree = this.treeOf(node);
    if (tree !== null) {  // a behavior block opens its tree file in the tree editor (K1)
      const file = path.join(projectRoot(this.doc.uri.fsPath), "graphs", tree);
      if (!fs.existsSync(file)) return this.tell(`Tree file not found: ${file}`);
      await vscode.commands.executeCommand("vscode.openWith", vscode.Uri.file(file), TREE_VIEW_TYPE);
      this.editor.trees?.session(vscode.Uri.file(file))?.bind({ graph: this.doc.uri.fsPath, instance: node });  // K2
      return;
    }
    const block = this.lastGraph?.blocks.find((candidate) => candidate.id === node);
    if (block) {
      const source = block.source;
      if (!source?.file) return this.tell(`No source location is available for ${block.type}; build the package and refresh its manifest.`);
      const file = await this.editor.sourceFile(this.doc.uri.fsPath, source.file, source.package);
      if (!fs.existsSync(file)) return this.tell(`Source file not found in this workspace: ${file}`);
      return this.openFile(file, source.line);
    }
    if (!node.startsWith("config://")) return;
    const rel = node.slice("config://".length).split("#", 1)[0].split(":", 1)[0];
    if (!rel) return;
    const root = projectRoot(this.doc.uri.fsPath);
    const config = path.resolve(root, "config");
    const file = path.resolve(config, rel);
    const relative = path.relative(config, file);
    if (relative === ".." || relative.startsWith(`..${path.sep}`) || path.isAbsolute(relative))
      return this.tell(`The config URI '${node}' does not name a file under config/.`);
    if (!fs.existsSync(file)) return this.tell(`Config file not found: ${file}`);
    return this.openFile(file);
  }

  dispose() {
    clearTimeout(this.debounce);
    clearTimeout(this.paramsTimer);
    this.running?.abort();
    this.loading?.abort();
    this.watcher?.dispose();
    clearInterval(this.manifestTimer);
    this.layoutWatcher.dispose();
    this.treeWatcher.dispose();
    this.saved.dispose();
    this.stopFollowing.dispose();
    this.editor.diagnostics.delete(this.doc.uri);
    for (const u of this.treeUris) this.editor.diagnostics.delete(vscode.Uri.parse(u));
  }

  // Tests look at the page through this; see webview/test_probe.ts. A page still loading misses the question: null.
  probe(probe: Probe): Promise<unknown> {
    const panel = [...this.panels][0];
    const id = this.nextProbe++;
    return new Promise((resolve) => {
      // A drag takes as many frames as it has steps, and a window behind others gets few of them
      const timer = setTimeout(() => {
        this.probes.delete(id);
        resolve(null);
      }, probe.action.toLowerCase().includes("drag") || probe.action.toLowerCase().includes("drop") ? 10_000 : 1000);
      this.probes.set(id, (value) => {
        clearTimeout(timer);
        resolve(value);
      });
      void panel.webview.postMessage({ type: "probe", id, probe } satisfies ToWebview);
    });
  }

  private post(message: ToWebview) {
    for (const p of this.panels) void p.webview.postMessage(message);
  }

  private reparse() {
    const parsed = parseGraph(this.doc.getText(), this.manifest, this.layout, this.treeInfos);
    if (parsed.graph) this.lastGraph = parsed.graph;
    this.shown = { type: "graph", graph: parsed.graph, parseError: parsed.error };
    this.post(this.shown);
    this.post(this.paramsMessage());  // which files this graph reads may be different now
  }

  private runMessage(): ToWebview {
    const run = this.run;
    return {
      type: "run",
      run: runView({
        childAlive: run.childAlive,
        stopping: run.stopping,
        boxes: this.editor.boxesOf(this.doc.uri.fsPath),
        textSha: crypto.createHash("sha256").update(this.doc.getText()).digest("hex"),
        exit: run.exit,
        failure: run.failure,
        agentFailure: this.editor.agent.failure,
        crashes: this.editor.crashesOf(this.doc.uri.fsPath),
      }),
    };
  }

  private publishRun() {
    this.post(this.runMessage());
  }

  // ---- What runs: statistics and taps ----

  get liveBoxes(): LiveSample[] {
    return [...this.live.values()];
  }

  liveSample(sample: LiveSample) {
    this.live.set(sample.pid, sample);
    this.post({ type: "live", sample });
    this.editor.trees?.liveSample(this, sample);
  }

  // Only what the agent says runs. With no agent the numbers would stay as they were, as if nothing changed.
  keepLive(boxes: BoxInfo[]) {
    const running = new Set(boxes.map((b) => b.pid));
    for (const pid of [...this.live.keys()]) {
      if (running.has(pid)) continue;
      this.live.delete(pid);
      this.post({ type: "liveGone", pid });
      this.editor.trees?.liveGone(this, pid);
    }
    let less = false;
    for (const [key, r] of this.refused) {
      if (!running.has(r.pid)) less = this.refused.delete(key) || less;
    }
    for (const key of this.periods.keys()) if (!running.has(Number(key.split("\0")[0]))) this.periods.delete(key);
    if (less) this.post(this.tapsMessage(null));
  }

  // ---- The unsaved parameter changes ----

  get paramsRoot(): string {
    return realPath(projectRoot(this.doc.uri.fsPath));
  }

  get paramGroups(): PendingGroup[] {
    return pendingGroups(this.pendingLines, configFilesOf((this.lastGraph?.uris ?? []).map((u) => u.id)));
  }

  private paramsMessage(): ToWebview {
    return { type: "params", groups: this.paramGroups, failure: this.paramsFailure };
  }

  // The timer ends before asking: a change told while the answer is on its way asks once more
  refreshParams() {
    if (this.paramsTimer) return;
    this.paramsTimer = setTimeout(() => {
      this.paramsTimer = undefined;
      void this.askParams();
    }, PARAMS_REFRESH_MS);
  }

  private async askParams() {
    if (!this.editor.agent.connected) return;  // connecting asks again; what it said last stays
    try {
      const reply = await this.editor.agent.request({ op: "diff", root: this.paramsRoot });
      this.paramsFailure = typeof reply.error === "string" ? reply.error : null;
      this.pendingLines = this.paramsFailure ? [] : (reply.lines as PendingLine[]);
      this.post(this.paramsMessage());
    } catch {
      // It went away: connecting asks again
    }
  }

  // One request, so a file with several of the groups changes once and has one copy in .fw/history/
  private async changeParams(op: "commit" | "discard", units: ParamsUnit[]) {
    const result: ParamsResult = { op, done: 0, refused: [], notes: [], error: null };
    try {
      const reply = await this.editor.agent.request({ op, root: this.paramsRoot, units });
      if (typeof reply.error === "string") {
        result.error = reply.error;
      } else {
        result.done = ((op === "commit" ? reply.written : reply.lines) as unknown[]).length;
        result.refused = (reply.refused as string[] | undefined) ?? [];
        result.notes = (reply.notes as string[] | undefined) ?? [];
      }
    } catch (e) {
      result.error = (e as Error).message;
    }
    this.post({ type: "paramsResult", result });
    this.refreshParams();  // a refusal changes nothing, so nothing else tells that the file has changed
  }

  private async clearCrashes() {
    let why: string | null = null;
    try {
      const reply = await this.editor.agent.request({ op: "clear_crashes", graph: realPath(this.doc.uri.fsPath) });
      if (reply.ok !== true) why = String(reply.error);
    } catch (e) {
      why = (e as Error).message;
    }
    if (why) this.post({ type: "editResult", error: `The crash records were not cleared: ${why}` });
  }

  private tapsMessage(failed: string | null): ToWebview {
    return { type: "taps", refused: [...this.refused.values()].map(({ target, which, why }) => ({ target, which, why })), failed };
  }

  // Only what runs changes, not the file; a refused switch stays off until the box next starts (§4.9). A tree tab asks
  // through here too (S6d L8), so the refusals are one list. ok: it was done; error: why it could not be asked.
  async tap(m: { pid: number; kind: TapKind; target: string; which: TapSwitch; record: boolean; publish: boolean }): Promise<{ ok: boolean; error: string | null }> {
    const failed = (why: string | null) => {
      this.post(this.tapsMessage(m.target));
      this.editor.trees?.tapsChanged(this);
      return { ok: false, error: why };
    };
    const periodKey = `${m.pid}\0${m.target}`;
    let period: number | undefined;
    if (m.kind === "resource" && (m.record || m.publish)) {
      period = this.periods.get(periodKey);
      if (period === undefined) {  // not guessed: how often to sample is whoever asks for it
        const text = await this.ask(`How often to sample ${m.target}, in seconds`, "1.0");
        if (!text) return failed(null);
        period = Number(text.trim());
        if (!Number.isFinite(period) || period <= 0) return failed(`'${text}' is not a period: a number of seconds above 0`);
      }
    }
    let reply: Record<string, unknown>;
    try {
      reply = await this.editor.agent.request({
        op: "tap",
        pid: m.pid,
        ...tapRequest(m.kind, m.target),
        record: m.record,
        publish: m.publish,
        ...(period === undefined ? {} : { period_s: period }),
      });
    } catch (e) {
      return failed(`could not change the tap: ${(e as Error).message}`);
    }
    if (reply.ok !== true) {
      this.refused.set(`${periodKey}\0${m.which}`, { pid: m.pid, target: m.target, which: m.which, why: String(reply.error) });
      return failed(null);
    }
    if (period !== undefined) this.periods.set(periodKey, period);
    this.post(this.tapsMessage(null));
    this.editor.trees?.tapsChanged(this);
    return { ok: true, error: null };
  }

  // fw launch reads the file, so what it runs must be there; saving is asked, never done on the quiet
  private async startRun() {
    const run = this.run;
    if (run.childAlive || this.editor.boxesOf(this.doc.uri.fsPath).length > 0) return;
    if (this.doc.isDirty) {
      if (!(await this.confirmSave()) || !(await this.doc.save())) return;
    }
    const env = await this.fwEnv();
    if (typeof env === "string") {
      run.failure = env;
      return this.publishRun();
    }
    run.start(env);
  }

  // What to run fw with, or why it cannot run
  private async fwEnv(): Promise<NodeJS.ProcessEnv | string> {
    const script = this.editor.setupScript(this.doc.uri);
    const env = script === null ? null : await this.editor.env.get(script);
    return env?.env ?? env?.failure ?? "fw.setupScript is relative and this file is outside the workspace folders";
  }

  // fw itself, from the graph's folder; what it printed, or why not. An error of its own is all its "error:" lines.
  private async runFwHere(args: string[], failing: string): Promise<string | null> {
    this.post({ type: "editResult", error: null });
    const fail = (why: string) => {
      this.post({ type: "editResult", error: `${failing}: ${why}` });
      return null;
    };
    const env = await this.fwEnv();
    if (typeof env === "string") return fail(env);
    const run = await runFw(args, { cwd: path.dirname(this.doc.uri.fsPath), env, signal: new AbortController().signal });
    const why = fwRunProblem(args, run);
    if (why !== null || run.kind !== "ended") return fail(why ?? "");
    return run.stdout;
  }

  // ---- Export, replace, scaffold (§4.9) ----

  async exportLaunch() {
    if (this.doc.isDirty) {
      if (!(await this.confirmSave("Save and export")) || !(await this.doc.save())) return;
    }
    const out = await this.runFwHere(["launch", "--no-run", this.doc.uri.fsPath], "The launch file was not written");
    if (out !== null) this.tell(lastLine(out));
  }

  async replaceNode(node: string) {
    const graph = this.lastGraph;
    if (!this.manifest) return this.post({ type: "editResult", error: `There is nothing to replace it with: ${this.manifestFailure ?? "fw manifest has not run"}` });
    if (!graph) return;
    const manifest = this.manifest;
    const trees = await this.treeCandidates();
    if (typeof trees === "string") return this.post({ type: "editResult", error: `The tree files were not read: ${trees}` });
    const chosen = await this.pickBlock(`Replace ${node}`, replaceCandidates(graph, manifest, node, trees));
    if (chosen && chosen.why === null) await this.edit((text) => replaceBlock(text, node, chosen.key, chosen.name));
  }

  // Every tree file's interface, from fw check --tree with the unsaved text of the open ones (E2); or why not
  private async treeCandidates(): Promise<TreeCandidate[] | string> {
    if (this.treeFiles.length === 0) return [];
    const env = await this.fwEnv();
    if (typeof env === "string") return env;
    const unsaved: Record<string, string> = {};
    for (const t of this.editor.openTrees(this.doc.uri.fsPath)) unsaved[treeRelative(t.uri.fsPath)!] = t.getText();
    const graphs = path.join(projectRoot(this.doc.uri.fsPath), "graphs");
    const signal = new AbortController().signal;
    const one = async (rel: string): Promise<TreeCandidate> => {
      const outcome = await runTreeCheck(path.join(graphs, rel), unsaved, env, signal);
      if (outcome.diagnostics === null) return { path: rel, info: null, failure: outcome.failure };
      const info = outcome.trees.find((t) => t.path === rel) ?? null;
      const error = outcome.diagnostics.find((d) => d.severity === "error" && (d.file ?? "") === rel)?.message;
      return { path: rel, info, failure: info ? null : error ?? "it did not parse" };
    };
    const out: TreeCandidate[] = [];
    for (let i = 0; i < this.treeFiles.length; i += TREE_CHECKS_AT_ONCE)
      out.push(...await Promise.all(this.treeFiles.slice(i, i + TREE_CHECKS_AT_ONCE).map(one)));
    return out;
  }

  // From what is around it. A block's name is global, so a second one would stop the build of its package.
  async scaffoldNode(node: string) {
    const block = this.lastGraph?.blocks.find((b) => b.id === node);
    if (!block) return;
    if (block.kind !== "algorithm" && block.kind !== "driver")
      return this.post({ type: "editResult", error: `'${node}' is a ${block.kind || "block of no kind"}: only an algorithm or a driver has a source file of its own` });
    await this.scaffold(scaffoldArgs(this.lastGraph!, block));
  }

  // M6 / M8 supplement B1-B3: the ports by questions, a file that builds as it is, then the build and the block placed
  // where the canvas was when New block was pressed
  private async newBlock(at: { x: number; y: number; box: string | null } | null) {
    const kind = await this.pickKind();
    if (!kind) return;
    if (kind === "tree") return this.newTree();
    const name = (await this.ask(`The new ${kind}'s name`, kind === "driver" ? "my_camera" : "my_filter",
      (v) => (/^[A-Za-z_][A-Za-z0-9_]*$/.test(v.trim()) ? null : "a C++ name: letters, digits and _, not starting with a digit")))?.trim();
    if (!name) return;
    if (this.manifest?.blocks.has(name)) return this.post({ type: "editResult", error: `There is a block '${name}' already` });
    const listed = await this.runFwHere(["types", "--json"], "The port types were not listed");
    if (listed === null) return;
    const types = readTypes(listed);
    if (typeof types === "string") return this.post({ type: "editResult", error: `The port types were not listed: ${types}` });
    const args = await askNewBlock(kind as GraphKind, name, {
      pick: (title, choices) => this.pick(title, choices),
      ask: async (prompt, placeHolder, problem) => this.ask(prompt, placeHolder, problem),
      pickType: (title) => this.pickType(title, types),
    });
    if (!args) return;
    const file = await this.scaffold(args);
    if (file) await this.offerBuild(name, kind as GraphKind, file, at);
  }

  // B2, B3: built when asked, then placed once the manifest has it
  private async offerBuild(name: string, kind: GraphKind, file: string, at: { x: number; y: number; box: string | null } | null) {
    const built = await offerBuild(name, file, {
      root: projectRoot(this.doc.uri.fsPath),
      setupScript: this.editor.setupScript(this.doc.uri),
      env: () => this.fwEnv(),
      output: this.editor.buildOutput,
      confirmBuild: (m, actions) => this.confirmBuild(m, actions),
      build: (w, pkg, env, signal) => this.build(w, pkg, env, signal),
      tell: (m) => this.tell(m),
      openFile: (f) => this.openFile(f),
      fail: (error) => this.post({ type: "editResult", error }),
    });
    if (!built) return;
    void this.loadProject();
    await waitFor(() => this.manifest?.blocks.has(name) ?? false);
    const item = this.manifest?.palette.find((i) => i.name === name && i.key === kind);
    if (!item) return this.tell(`${name}'s package is built, but its manifest has no ${name}: see Output (fw build).`);
    if (at) await this.addFromPalette(item, at.box, at.x, at.y);
  }

  // A behavior block's tree (§4.13): an empty file under graphs/trees/, opened in the tree editor to be filled in
  private async newTree() {
    const name = (await this.ask("The new tree's name: its file is graphs/trees/<name>.tree.yaml", "my_tree"))?.trim();
    if (!name) return;
    if (!/^[A-Za-z0-9_][A-Za-z0-9_-]*$/.test(name))
      return this.post({ type: "editResult", error: `'${name}' cannot be a tree file's name: letters, digits, _ and -` });
    const file = path.join(projectRoot(this.doc.uri.fsPath), "graphs", "trees", name + TREE_SUFFIX);
    try {
      fs.mkdirSync(path.dirname(file), { recursive: true });
      fs.writeFileSync(file, "version: 1\n", { flag: "wx" });  // its root comes from the palette
    } catch (e) {
      const why = (e as NodeJS.ErrnoException).code === "EEXIST" ? "it exists" : (e as Error).message;
      return this.post({ type: "editResult", error: `The tree file ${file} was not written: ${why}` });
    }
    this.post({ type: "editResult", error: null });
    await vscode.commands.executeCommand("vscode.openWith", vscode.Uri.file(file), TREE_VIEW_TYPE);
  }

  private async scaffold(args: string[]): Promise<string | null> {
    const out = await this.runFwHere(args, "The block's file was not written");
    const file = out?.match(/^fw scaffold: wrote (.+)$/m)?.[1];
    if (file) await this.openFile(file);
    return file ?? null;
  }

  private paletteMessage(): ToWebview {
    return { type: "palette", items: [...(this.manifest?.palette ?? []), ...treePaletteItems(this.treeFiles)], failure: this.manifestFailure };
  }

  // The canvas asks; the document is what changes, and everything else follows from that as with any other edit
  private async edit(change: (text: string) => EditResult): Promise<boolean> {
    const before = this.doc.getText();
    const result = change(before);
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
    edit.replace(this.doc.uri, new vscode.Range(this.doc.positionAt(replace.start), this.doc.positionAt(replace.end)), replace.text);
    return vscode.workspace.applyEdit(edit);
  }

  private async newBox() {
    const name = (await this.ask("The name of the new box", "sensing"))?.trim();
    if (name) await this.edit((text) => addBox(text, name));
  }

  // Dropped in a box, it goes there. Outside of them nothing says which, so it is a new box: main if it is the first,
  // otherwise whatever it is called
  async addFromPalette(item: PaletteItem, dropped: string | null, x: number, y: number) {
    let box = dropped;
    const newBox = box === null;
    if (box === null) {
      box = boxNames(this.doc.getText()).length === 0 ? "main" : (await this.ask("Dropped outside the boxes: the name of a new box for it", "sensing"))?.trim() ?? "";
      if (!box) return;
    }
    const taken = declaredNames(this.doc.getText());
    const name = item.key === "tree"
      ? treeBlockName(item.name, taken) ?? freshName(path.posix.basename(item.name, ".tree.yaml"), taken)
      : freshName(item.name, taken);
    if (item.key !== "resource") {
      this.placeNew(name, x, y);
      await this.edit((text) => addBlock(text, box, name, item.key, item.name, newBox));
      return;
    }
    let value = `type: ${item.name}`;
    if (item.name === FILE_RESOURCE) {  // a file is declared by where it is
      const uri = await this.ask("The file this resource opens", "data://maps/site.db");
      if (!uri) return;
      value = `plugin: ${JSON.stringify(uri.trim())}`;
    }
    this.placeNew(name, x, y);
    await this.edit((text) => addResource(text, box, name, value, newBox));
  }

  private async renameNode(from: string, to: string) {
    const moved = this.layout[from] ?? (this.lastGraph ? positionsOf(this.lastGraph)[from] : undefined);
    const done = await this.edit((text) => rename(text, from, to));
    // The old name stays until the graph is saved, for an undo
    if (done && moved && from !== to) {
      this.layout[to] = moved;
      this.keepLayout();
      this.reparse();
    }
  }

  // ---- The layout file ----

  // The first change made on the canvas fixes where everything is: otherwise a new edge would move all that is
  // placed automatically, under the hand of whoever is wiring. Text edits leave it automatic.
  private fixPositions() {
    if (this.lastGraph) this.layout = { ...positionsOf(this.lastGraph), ...this.layout };
  }

  private placeNew(name: string, x: number, y: number) {
    this.fixPositions();
    this.layout[name] = { x, y };
    this.keepLayout();
  }

  private moved(nodes: { id: string; x: number; y: number }[]) {
    this.fixPositions();
    for (const n of nodes) this.layout[n.id] = { x: n.x, y: n.y };
    this.keepLayout();
    this.reparse();
  }

  private autoLayout() {
    this.layout = {};
    this.reparse();
    this.fixPositions();
    this.keepLayout();
  }

  private keepLayout() {
    const text = writeLayoutText(this.layout);
    if (text === this.layoutText) return;
    this.layoutText = text;
    void this.layoutWriter.write(text);
  }

  private pruneLayout() {
    if (!this.lastGraph) return;
    const here = positionsOf(this.lastGraph);
    const kept: Positions = {};
    for (const id of Object.keys(this.layout)) if (id in here) kept[id] = this.layout[id];
    this.layout = kept;
    if (Object.keys(kept).length > 0 || this.layoutText !== "") this.keepLayout();
  }

  private layoutChangedOutside() {
    const read = readLayoutFile(this.layoutFile);
    if (read.text === this.layoutText) return;
    // During a write of ours the file may hold what we wrote before; the last write puts it right
    this.layoutText = read.text;
    this.layout = read.nodes;
    this.reparse();
  }

  private setProblems(problems: Problem[], budget: ThreadBudget | null) {
    this.problems = { type: "problems", problems, budget };
    this.post(this.problems);
  }

  private setStatus(message: string | null) {
    this.status = message;
    this.post({ type: "status", message });
  }

  private watch(script: string) {
    if (script === this.watching) return;
    this.watcher?.dispose();
    this.watching = script;
    this.watcher = vscode.workspace.createFileSystemWatcher(
      new vscode.RelativePattern(vscode.Uri.file(path.dirname(script)), path.basename(script)));
    const again = () => this.setupChanged();
    this.watcher.onDidCreate(again);
    this.watcher.onDidChange(again);
    this.watcher.onDidDelete(again);
    // A build may leave the setup script as it was and change what is installed; a build writes many of these at once,
    // so it counts when they have stopped changing
    clearInterval(this.manifestTimer);
    const install = path.dirname(script);
    let last = manifestStamp(install);
    let settling = false;
    this.manifestTimer = setInterval(() => {
      const now = manifestStamp(install);
      if (now !== last) {
        last = now;
        settling = true;
      } else if (settling) {
        settling = false;
        this.setupChanged();
      }
    }, MANIFEST_POLL_MS);
  }

  private async loadProject() {
    void this.check();
    this.loading?.abort();
    const loading = (this.loading = new AbortController());
    const script = this.editor.setupScript(this.doc.uri);
    const env = script === null ? null : await this.editor.env.get(script);
    if (loading.signal.aborted) return;
    // With no environment the check's banner already says why
    const outcome = env?.env ? await runManifest(path.dirname(this.doc.uri.fsPath), env.env, loading.signal) : null;
    if (loading.signal.aborted) return;
    this.manifest = outcome?.manifest ?? null;
    this.manifestFailure = outcome?.failure ?? null;
    this.post(this.paletteMessage());
    this.reparse();
  }

  private async check() {
    this.running?.abort();
    const running = (this.running = new AbortController());
    const fail = (why: string) => {
      this.editor.diagnostics.delete(this.doc.uri);  // what an earlier run said may no longer hold
      this.checked = null;
      this.editor.trees?.graphChanged(this);
      this.setProblems([], null);
      this.setStatus(`fw check did not run: ${why}`);
    };
    const script = this.editor.setupScript(this.doc.uri);
    if (script === null) return fail("fw.setupScript is relative and this file is outside the workspace folders");
    this.watch(script);
    const version = this.doc.version;
    const env = await this.editor.env.get(script);
    if (running.signal.aborted) return;
    if (env.env === null) return fail(env.failure);
    // The open tree files of this project, saved or not (K4): fw reads those texts in place of the disk's
    const unsaved: Record<string, string> = {};
    const read: [vscode.TextDocument, number][] = [];
    for (const t of this.editor.openTrees(this.doc.uri.fsPath)) {
      unsaved[treeRelative(t.uri.fsPath)!] = t.getText();
      read.push([t, t.version]);
    }
    const outcome = read.length === 0
      ? await runCheck(this.doc.uri.fsPath, this.doc.getText(), env.env, running.signal)
      : await runGraphCheckFiles(this.doc.uri.fsPath, this.doc.getText(), unsaved, env.env, running.signal);
    if (running.signal.aborted || version !== this.doc.version) return;
    if (read.some(([t, v]) => t.version !== v)) return;  // a tree file changed meanwhile: that change runs it again
    if (outcome.diagnostics === null) return fail(outcome.failure);
    // A tree file's diagnostics (file: relative to graphs/) go to that file
    const trees = new Map<string, vscode.Diagnostic[]>();
    const graphs = path.join(projectRoot(this.doc.uri.fsPath), "graphs");
    for (const d of outcome.diagnostics) {
      if (!d.file) continue;
      const uri = vscode.Uri.file(path.join(graphs, d.file));
      const open = vscode.workspace.textDocuments.find((t) => t.uri.toString() === uri.toString()) ?? null;
      const list = trees.get(uri.toString()) ?? [];
      list.push(toVscodeDiagnostic(d, open));
      trees.set(uri.toString(), list);
    }
    for (const u of this.treeUris) if (!trees.has(u)) this.editor.diagnostics.delete(vscode.Uri.parse(u));
    for (const [u, list] of trees) this.editor.diagnostics.set(vscode.Uri.parse(u), list);
    this.treeUris = new Set(trees.keys());
    this.editor.diagnostics.set(this.doc.uri, outcome.diagnostics.filter((d) => !d.file).map((d) => toVscodeDiagnostic(d, this.doc)));
    this.setProblems(outcome.diagnostics, outcome.budget);
    this.setStatus(null);
    this.checked = outcome.diagnostics;
    const portsChanged = JSON.stringify(outcome.trees) !== JSON.stringify(this.treeInfos);
    this.treeInfos = outcome.trees;
    if (portsChanged) this.reparse();  // a behavior block's ports come from its tree file (K10)
    this.editor.trees?.graphChanged(this);
  }
}

// A row that cannot be taken stays in the list with its reason; Enter on it does nothing (a quick pick has no disabled row)
function pickCandidate(title: string, candidates: ReplaceCandidate[]): Promise<ReplaceCandidate | undefined> {
  return new Promise((resolve) => {
    type Row = vscode.QuickPickItem & { candidate: ReplaceCandidate };
    const pick = vscode.window.createQuickPick<Row>();
    pick.title = title;
    pick.matchOnDescription = true;
    pick.items = candidates.map((c) => ({
      label: c.why === null ? c.name : `$(circle-slash) ${c.name}`,
      description: `${c.key} · ${c.group}`,
      detail: c.why ?? undefined,
      candidate: c,
    }));
    let chosen: ReplaceCandidate | undefined;
    pick.onDidAccept(() => {
      const row = pick.selectedItems[0];
      if (!row || row.candidate.why !== null) return;
      chosen = row.candidate;
      pick.hide();
    });
    pick.onDidHide(() => {
      pick.dispose();
      resolve(chosen);
    });
    pick.show();
  });
}

export class GraphEditor implements vscode.CustomTextEditorProvider {
  readonly diagnostics = vscode.languages.createDiagnosticCollection("fw");
  readonly log = vscode.window.createOutputChannel("fw");
  private buildChannel: vscode.OutputChannel | undefined;
  get buildOutput(): vscode.OutputChannel {
    return (this.buildChannel ??= vscode.window.createOutputChannel("fw build"));
  }
  readonly env = new ProjectEnv();
  newProject?: NewProject;  // here so that tests reach it
  trees?: TreeEditor;  // the tree files' editor (§4.13), here so that tests reach it
  btXml?: BtXml;  // BehaviorTree.CPP XML in and out (S6e E4 E5), here so that tests reach it
  readonly agent: AgentClient;
  private sessions = new Map<string, GraphSession>();
  private runs = new Map<string, GraphRun>();
  private runEvents = new vscode.EventEmitter<GraphRun>();
  readonly runChanged = this.runEvents.event;

  constructor(private context: vscode.ExtensionContext) {
    this.agent = new AgentClient(
      () => this.agentEnv(),
      () => {
        for (const run of this.runs.values()) {
          run.boxesChanged(this.boxesOf(run.file));
          this.runEvents.fire(run);
        }
        for (const s of this.sessions.values()) {
          s.keepLive(this.agent.connected ? this.boxesOf(s.doc.uri.fsPath) : []);
          s.refreshParams();
        }
      },
      (m) => {
        if (m.op === "pending_changed") {
          for (const s of this.sessions.values()) if (s.paramsRoot === m.root) s.refreshParams();
        }
        if (m.op !== "stats") return;
        const graph = this.agent.box(m.pid as number)?.graph;
        const sample: LiveSample = { box: m.box as string, pid: m.pid as number, state: m.state as string, at: Date.now(), stats: m.stats as LiveSample["stats"] };
        for (const s of this.sessions.values()) if (realPath(s.doc.uri.fsPath) === graph) s.liveSample(sample);
      },
      (line) => this.log.appendLine(line),
    );
    context.subscriptions.push(
      this.diagnostics,
      this.log,
      this.runEvents,
      { dispose: () => this.agent.close() },
      { dispose: () => this.buildChannel?.dispose() },
      { dispose: () => { for (const r of this.runs.values()) r.dispose(); } },
      vscode.workspace.onDidChangeTextDocument((e) => {
        this.sessions.get(e.document.uri.toString())?.documentChanged();
        if (!e.document.fileName.endsWith(".tree.yaml")) return;  // the graphs of its project check it again (K4)
        const root = projectRoot(e.document.uri.fsPath);
        for (const s of this.sessions.values()) if (projectRoot(s.doc.uri.fsPath) === root) s.treeTextChanged();
      }),
      // A parameter file edited here can be a conflict now
      vscode.workspace.onDidSaveTextDocument((d) => {
        if (!/\.ya?ml$/.test(d.fileName)) return;
        for (const s of this.sessions.values()) s.refreshParams();
      }),
      vscode.workspace.onDidChangeConfiguration((e) => {
        if (!e.affectsConfiguration("fw.setupScript")) return;
        for (const s of this.sessions.values()) s.setupChanged();
      }),
      { dispose: () => { for (const s of this.sessions.values()) s.dispose(); } },
    );
  }

  session(uri: vscode.Uri): GraphSession | undefined {
    return this.sessions.get(uri.toString());
  }

  // An open graph's check placed diagnostics in this tree file: its say, with the load-time checks, wins
  treeClaimed(uri: vscode.Uri): boolean {
    return [...this.sessions.values()].some((s) => s.placesDiagnosticsIn(uri));
  }

  close(session: GraphSession) {
    this.sessions.delete(session.doc.uri.toString());
    session.dispose();
    this.trees?.graphChanged(session);  // a tab bound to it shows nothing that runs any more
    if (this.sessions.size === 0) this.agent.close();
  }

  // Lasts as long as the window, tab or no tab: what it started goes on without one
  runFor(file: string): GraphRun {
    let run = this.runs.get(file);
    if (!run) {
      run = new GraphRun(file, () => this.runEvents.fire(run!));
      this.runs.set(file, run);
    }
    return run;
  }

  // The tree files open in this window, saved or not, under the graphs/ folder of this graph's project
  openTrees(graph: string): vscode.TextDocument[] {
    const root = projectRoot(graph);
    return vscode.workspace.textDocuments.filter((t) =>
      t.fileName.endsWith(".tree.yaml") && projectRoot(t.uri.fsPath) === root && treeRelative(t.uri.fsPath) !== null);
  }

  // The open graph sessions, for the tree tabs (S6d L1)
  get graphSessions(): GraphSession[] {
    return [...this.sessions.values()];
  }

  boxesOf(file: string): BoxInfo[] {
    const real = realPath(file);
    return this.agent.boxes.filter((b) => b.graph === real);
  }

  crashesOf(file: string): CrashRecord[] {
    const real = realPath(file);
    return this.agent.crashes.filter((c) => c.graph === real);
  }

  async sourceFile(graph: string, file: string, packageName?: string): Promise<string> {
    if (path.isAbsolute(file)) return file;
    const local = path.resolve(projectRoot(graph), file);
    if (!packageName || packageName === "built-in") return local;
    const manifests = await vscode.workspace.findFiles("**/package.xml", "**/{build,install,log}/**");
    let packageRoot: string | undefined;
    for (const manifest of manifests) {
      let xml: string;
      try {
        xml = fs.readFileSync(manifest.fsPath, "utf8");
      } catch {
        continue;
      }
      const name = /<name>\s*([^<]+?)\s*<\/name>/.exec(xml)?.[1]?.trim();
      if (name !== packageName) continue;
      packageRoot = path.dirname(manifest.fsPath);
      const source = path.resolve(packageRoot, file);
      if (fs.existsSync(source)) return source;
    }
    return packageRoot ? path.resolve(packageRoot, file) : local;
  }

  private async agentEnv(): Promise<NodeJS.ProcessEnv | null> {
    const session = [...this.sessions.values()][0];
    const script = session ? this.setupScript(session.doc.uri) : null;
    return script === null ? null : (await this.env.get(script)).env;
  }

  setupScript(uri: vscode.Uri): string | null {
    const setting = vscode.workspace.getConfiguration("fw", uri).get<string>("setupScript", "install/setup.bash");
    if (path.isAbsolute(setting)) return setting;
    const folder = vscode.workspace.getWorkspaceFolder(uri);
    return folder ? path.join(folder.uri.fsPath, setting) : null;
  }

  async newGraph() {
    const folders = vscode.workspace.workspaceFolders ?? [];
    if (folders.length === 0) {
      void vscode.window.showWarningMessage("Open a ROS package folder before creating an fw graph.");
      return;
    }
    const folder = folders.length === 1 ? folders[0] : await vscode.window.showWorkspaceFolderPick();
    if (!folder) return;
    const defaultUri = vscode.Uri.file(path.join(folder.uri.fsPath, "graphs", "untitled.graph.yaml"));
    const setup = this.setupScript(defaultUri);
    const configured = setup ? await this.env.get(setup) : null;
    const distro = configured?.env?.ROS_DISTRO ?? process.env.ROS_DISTRO ??
      await vscode.window.showInputBox({ prompt: "ROS distribution for this graph", placeHolder: "humble" });
    if (!distro?.trim()) return;
    const uri = await vscode.window.showSaveDialog({
      defaultUri,
      filters: { "fw graph": ["graph.yaml"] },
    });
    if (!uri) return;
    const root = projectRoot(uri.fsPath);
    if (!fs.existsSync(path.join(root, "package.xml"))) {
      void vscode.window.showWarningMessage("Save the graph inside a ROS package containing package.xml.");
      return;
    }
    await vscode.workspace.fs.createDirectory(vscode.Uri.file(path.dirname(uri.fsPath)));
    await vscode.workspace.fs.writeFile(uri, Buffer.from(emptyGraphText(distro.trim()), "utf8"));
    await vscode.commands.executeCommand("vscode.openWith", uri, VIEW_TYPE);
  }

  resolveCustomTextEditor(doc: vscode.TextDocument, panel: vscode.WebviewPanel): void {
    const dist = vscode.Uri.joinPath(this.context.extensionUri, "dist");
    panel.webview.options = { enableScripts: true, localResourceRoots: [dist] };
    const key = doc.uri.toString();
    let session = this.sessions.get(key);
    if (!session) {
      session = new GraphSession(doc, this);
      this.sessions.set(key, session);
    }
    session.attach(panel);
    this.agent.open();
    panel.webview.html = this.page(panel.webview, dist);
  }

  private page(webview: vscode.Webview, dist: vscode.Uri): string {
    const nonce = Buffer.from(crypto.getRandomValues(new Uint8Array(16))).toString("base64");
    const csp = [
      "default-src 'none'",
      `style-src ${webview.cspSource}`,
      `script-src 'nonce-${nonce}'`,
      `img-src ${webview.cspSource} data:`,
    ].join("; ");
    const file = (name: string) => webview.asWebviewUri(vscode.Uri.joinPath(dist, name));
    const testing = this.context.extensionMode === vscode.ExtensionMode.Test;
    return `<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta http-equiv="Content-Security-Policy" content="${csp}">
<link rel="stylesheet" href="${file("webview.css")}">
</head>
<body${testing ? " data-probe" : ""}>
<div id="root"></div>
<script nonce="${nonce}" src="${file("webview.js")}"></script>
</body>
</html>`;
  }
}

