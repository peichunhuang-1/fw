// A graph file on the canvas. The text document is the truth: undo, the unsaved mark, saving and outside changes are
// VS Code's (§4.9).
import * as crypto from "node:crypto";
import * as fs from "node:fs";
import * as path from "node:path";
import * as vscode from "vscode";
import { AgentClient } from "./agent_client";
import type { BoxInfo, CrashRecord } from "./agent_client";
import { runCheck } from "./check";
import type { CheckDiagnostic } from "./check";
import { replaceCandidates, scaffoldArgs } from "./block_ports";
import type { ReplaceCandidate } from "./block_ports";
import { lastLine, runFw } from "./fw_process";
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
import type { FromWebview, GraphView, PaletteItem, Probe, Problem, ThreadBudget, ToWebview } from "./protocol";
import { runView } from "./run_state";

const CHECK_DEBOUNCE_MS = 300;
const MANIFEST_POLL_MS = 1000;
const PARAMS_REFRESH_MS = 250;  // an algorithm can propose on every frame
export const VIEW_TYPE = "fw.graph";

export function toVscodeDiagnostic(d: CheckDiagnostic, doc: vscode.TextDocument): vscode.Diagnostic {
  let range = new vscode.Range(0, 0, 0, 0);
  if (d.line > 0 && d.line <= doc.lineCount) {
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
  ask = (prompt: string, placeHolder: string) => vscode.window.showInputBox({ prompt, placeHolder });
  confirmSave = async (action = "Save and run") => (await vscode.window.showWarningMessage("This graph has unsaved changes, and fw launch reads the file.", { modal: true }, action)) === action;
  pickBlock = (title: string, candidates: ReplaceCandidate[]) => pickCandidate(title, candidates);
  pickKind = () => vscode.window.showQuickPick(["algorithm", "driver"], { title: "What kind of block" });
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
          void this.newBlock();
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
          void this.tap(m);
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
    clearTimeout(this.debounce);
    this.debounce = setTimeout(() => void this.check(), CHECK_DEBOUNCE_MS);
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

  async openNode(node: string) {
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
    this.saved.dispose();
    this.stopFollowing.dispose();
    this.editor.diagnostics.delete(this.doc.uri);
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
    const parsed = parseGraph(this.doc.getText(), this.manifest, this.layout);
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
  }

  // Only what the agent says runs. With no agent the numbers would stay as they were, as if nothing changed.
  keepLive(boxes: BoxInfo[]) {
    const running = new Set(boxes.map((b) => b.pid));
    for (const pid of [...this.live.keys()]) {
      if (running.has(pid)) continue;
      this.live.delete(pid);
      this.post({ type: "liveGone", pid });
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

  // Only what runs changes, not the file; a refused switch stays off until the box next starts (§4.9)
  private async tap(m: { pid: number; kind: "output" | "resource"; target: string; which: TapSwitch; record: boolean; publish: boolean }) {
    const failed = (why: string | null) => {
      if (why) this.post({ type: "editResult", error: why });
      this.post(this.tapsMessage(m.target));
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
        [m.kind]: m.target,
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
    switch (run.kind) {
      case "timeout": return fail(`fw ${args[0]} did not finish in time`);
      case "not_found": return fail("fw is not on the PATH after sourcing the setup script");
      case "failed": return fail(run.message);
    }
    if (run.signal || run.code !== 0) {
      const errors = run.stderr.split("\n").filter((l) => l.startsWith("error: ")).map((l) => l.slice(7));
      return fail(errors.length === 0 ? lastLine(run.stderr) : errors.length === 1 ? errors[0] : `${errors[0]} (and ${errors.length - 1} more: see Problems)`);
    }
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
    const chosen = await this.pickBlock(`Replace ${node}`, replaceCandidates(graph, this.manifest, node));
    if (chosen && chosen.why === null) await this.edit((text) => replaceBlock(text, node, chosen.key, chosen.name));
  }

  // From what is around it. A block's name is global, so a second one would stop the build of its package.
  async scaffoldNode(node: string) {
    const block = this.lastGraph?.blocks.find((b) => b.id === node);
    if (!block) return;
    if (block.kind !== "algorithm" && block.kind !== "driver")
      return this.post({ type: "editResult", error: `'${node}' is a ${block.kind || "block of no kind"}: only an algorithm or a driver has a source file of its own` });
    await this.scaffold(scaffoldArgs(this.lastGraph!, block));
  }

  private async newBlock() {
    const kind = await this.pickKind();
    if (!kind) return;
    const name = (await this.ask(`The new ${kind}'s name`, kind === "driver" ? "my_camera" : "my_filter"))?.trim();
    if (!name) return;
    if (this.manifest?.blocks.has(name)) return this.post({ type: "editResult", error: `There is a block '${name}' already` });
    // Something to fill in, so that the file shows how a port is written
    await this.scaffold(["scaffold", name, "--kind", kind, ...(kind === "driver" ? [] : ["--input", "in"]), "--output", "out"]);
  }

  private async scaffold(args: string[]) {
    const out = await this.runFwHere(args, "The block's file was not written");
    const file = out?.match(/^fw scaffold: wrote (.+)$/m)?.[1];
    if (file) await this.openFile(file);
  }

  private paletteMessage(): ToWebview {
    return { type: "palette", items: this.manifest?.palette ?? [], failure: this.manifestFailure };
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
    const name = freshName(item.name, taken);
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
    const outcome = await runCheck(this.doc.uri.fsPath, this.doc.getText(), env.env, running.signal);
    if (running.signal.aborted || version !== this.doc.version) return;
    if (outcome.diagnostics === null) return fail(outcome.failure);
    this.editor.diagnostics.set(this.doc.uri, outcome.diagnostics.map((d) => toVscodeDiagnostic(d, this.doc)));
    this.setProblems(outcome.diagnostics, outcome.budget);
    this.setStatus(null);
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
  readonly env = new ProjectEnv();
  newProject?: NewProject;  // here so that tests reach it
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
      { dispose: () => { for (const r of this.runs.values()) r.dispose(); } },
      vscode.workspace.onDidChangeTextDocument((e) => this.sessions.get(e.document.uri.toString())?.documentChanged()),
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

  close(session: GraphSession) {
    this.sessions.delete(session.doc.uri.toString());
    session.dispose();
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

