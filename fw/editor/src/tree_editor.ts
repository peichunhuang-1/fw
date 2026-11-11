// A tree file (graphs/trees/*.tree.yaml) on a canvas of its own (§4.13, K1). As with graph files the text document is
// the truth: undo, the unsaved mark and saving are VS Code's, so the control and data views share one history.
import * as crypto from "node:crypto";
import * as fs from "node:fs";
import * as path from "node:path";
import * as vscode from "vscode";
import { runTreeCheck } from "./check";
import { fwRunProblem, runFw } from "./fw_process";
import type { TreeInfo } from "./check";
import { minimalChange } from "./graph_edits";
import type { GraphEditor, GraphSession } from "./graph_editor";
import { toVscodeDiagnostic } from "./graph_editor";
import { projectRoot } from "./graph_run";
import { LayoutWriter, layoutPath, readLayoutFile, writeLayoutText } from "./layout";
import type { Positions } from "./layout";
import { manifestStamp, runManifest } from "./manifest";
import type { Manifest } from "./manifest";
import type { LiveSample, TapSwitch } from "./live_stats";
import type { Probe, Problem } from "./protocol";
import { addEntry, connectPort, freeName, insertNode, moveNode, newNodeText, removeKey, removeNodes, removeResource, renameKey,
         setEntryField, setNodeKey } from "./tree_edits";
import type { EditResult, KeyParams, PortRef } from "./tree_edits";
import { connectProblem, keyNameProblem, layoutIdOf, newKeyFor } from "./tree_data";
import { builtinViews, parseTree, takenNames, treeClasses, treePalette } from "./tree_model";
import { TREE_VIEW_TYPE } from "./tree_protocol";
import { keyTapTarget, treeLive } from "./tree_live";
import type { TreeLive } from "./tree_live";
import type { BindingOption, DataPort, DataView, FromTreeWebview, ToTreeWebview, TreeView } from "./tree_protocol";

const CHECK_DEBOUNCE_MS = 300;
const MANIFEST_POLL_MS = 1000;

// The file's path relative to the project's graphs/ folder, as fw writes it; null when it is not under it
export function treeRelative(file: string): string | null {
  const graphs = path.join(projectRoot(file), "graphs");
  const rel = path.relative(graphs, file);
  if (rel === "" || rel.startsWith("..") || path.isAbsolute(rel)) return null;
  return rel.split(path.sep).join("/");
}

const LEAF_KINDS: (vscode.QuickPickItem & { scaffold: string })[] = [
  { label: "action", description: "returns SUCCESS or FAILURE on each tick", scaffold: "bt_action" },
  { label: "stateful action", description: "start, then running until done; halted when no longer needed", scaffold: "bt_stateful" },
  { label: "condition", description: "reads its inputs, writes nothing", scaffold: "bt_condition" },
];

export class TreeSession {
  readonly cspViolations: string[] = [];
  private panels = new Set<vscode.WebviewPanel>();
  private manifest: Manifest | null = null;
  private manifestFailure: string | null = null;
  private infos: TreeInfo[] = [];
  private problems: Problem[] = [];
  private status: string | null = null;
  private last: TreeView | null = null;
  private shown: ToTreeWebview = { type: "tree", tree: null, parseError: null, file: "" };
  private debounce: NodeJS.Timeout | undefined;
  private running: AbortController | undefined;
  private loading: AbortController | undefined;
  private manifestTimer: NodeJS.Timeout | undefined;
  private polling = "";  // the install folder watched for builds
  private probes = new Map<number, (value: unknown) => void>();
  private nextProbe = 1;
  // Tests answer in place of the pickers
  pickTree = async (choices: string[]) => vscode.window.showQuickPick(choices, { title: "The tree file this SubTree runs" });
  tell = (message: string): void => void vscode.window.showInformationMessage(message);
  confirm = async (message: string, action: string) => (await vscode.window.showWarningMessage(message, { modal: true }, action)) === action;
  ask = (prompt: string, value: string) => vscode.window.showInputBox({ prompt, value });
  pickLeafKind = async () => (await vscode.window.showQuickPick(LEAF_KINDS, { title: "What kind of BT algorithm" }))?.scaffold;
  openFile = async (file: string) => void await vscode.window.showTextDocument(await vscode.workspace.openTextDocument(vscode.Uri.file(file)), { viewColumn: vscode.ViewColumn.Beside });
  // The data view's layout file (D9), as the graph editor keeps its own
  private layoutFile: string;
  private layout: Positions;
  private layoutText: string;
  private layoutWriter: LayoutWriter;
  private layoutWatcher: vscode.FileSystemWatcher;
  private saved: vscode.Disposable;
  // The instance whose numbers it shows (K2, S6d L1), and its box's last two samples (L2)
  private binding: { graph: string; instance: string } | null = null;
  private liveNow: LiveSample | null = null;
  private liveBefore: LiveSample | null = null;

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
    // An undo brings a deleted node back to its place, so names leave the layout file only when the tree is saved
    this.saved = vscode.workspace.onDidSaveTextDocument((d) => {
      if (d.uri.toString() === doc.uri.toString()) this.pruneLayout();
    });
    this.reparse();
    void this.loadProject();
  }

  get rel(): string | null {
    return treeRelative(this.doc.uri.fsPath);
  }

  attach(panel: vscode.WebviewPanel, onClose: () => void) {
    this.panels.add(panel);
    panel.title = this.title;
    panel.webview.onDidReceiveMessage((m: FromTreeWebview) => {
      switch (m.type) {
        case "ready":
          void panel.webview.postMessage(this.shown);
          void panel.webview.postMessage({ type: "status", message: this.status } satisfies ToTreeWebview);
          void panel.webview.postMessage(this.problemsMessage());
          void panel.webview.postMessage(this.paletteMessage());
          void panel.webview.postMessage(this.bindingMessage());
          void panel.webview.postMessage({ type: "live", live: this.liveView() } satisfies ToTreeWebview);
          break;
        case "csp":
          this.cspViolations.push(`${m.directive}: ${m.blocked}`);
          this.editor.log.appendLine(`tree webview blocked by its content security policy: ${m.directive}: ${m.blocked}`);
          break;
        case "answer":
          this.probes.get(m.id)?.(m.value);
          this.probes.delete(m.id);
          break;
        case "add":
          void this.add(m.kind, m.parent, m.index);
          break;
        case "move":
          void this.edit((text) => moveNode(text, m.from, m.parent, m.index, treeClasses(this.manifest)));
          break;
        case "remove":
          void this.edit((text) => removeNodes(text, m.paths));
          break;
        case "set":
          void this.set(m.path, m.key, m.value);
          break;
        case "connect":
          void this.connect(m.path, m.port, m.key);
          break;
        case "disconnect":
          void this.disconnect(m.path, m.port);
          break;
        case "newKey":
          void this.newKey(m.path, m.port, m.x, m.y);
          break;
        case "renameKey":
          void this.renameKey(m.from, m.to);
          break;
        case "removeKey":
          void this.edit((text) => removeKey(text, m.name, this.keyParams(), this.resourcePorts()));
          break;
        case "removeResource":
          void this.edit((text) => removeResource(text, m.name, this.portsOn(m.name)));
          break;
        case "declareKey":
          void this.declareKey(m.name);
          break;
        case "setKey":
          void this.setKey(m.name, m.field, m.value);
          break;
        case "moved":
          this.moved(m.nodes);
          break;
        case "open":
          void this.open(m.path);
          break;
        case "newBlock":
          void this.newBlock();
          break;
        case "bind":
          this.bind(m.to);
          break;
        case "tap":
          void this.tap(m.slot, m.which, m.record, m.publish);
          break;
      }
    });
    panel.onDidDispose(() => {
      this.panels.delete(panel);
      if (this.panels.size === 0) onClose();
    });
  }

  get panelCount(): number {
    return this.panels.size;
  }

  documentChanged() {
    this.reparse();
    this.postLive();  // whether what runs is this text
    clearTimeout(this.debounce);
    this.debounce = setTimeout(() => void this.check(), CHECK_DEBOUNCE_MS);
  }

  setupChanged() {
    void this.loadProject();
  }

  dispose() {
    clearTimeout(this.debounce);
    this.running?.abort();
    this.loading?.abort();
    clearInterval(this.manifestTimer);
    this.layoutWatcher.dispose();
    this.saved.dispose();
    if (!this.editor.treeClaimed(this.doc.uri)) this.editor.diagnostics.delete(this.doc.uri);
  }

  probe(probe: Probe): Promise<unknown> {
    const panel = [...this.panels][0];
    const id = this.nextProbe++;
    return new Promise((resolve) => {
      const timer = setTimeout(() => {
        this.probes.delete(id);
        resolve(null);
      }, probe.action.toLowerCase().includes("drag") || probe.action.toLowerCase().includes("drop") ? 10_000 : 1000);
      this.probes.set(id, (value) => {
        clearTimeout(timer);
        resolve(value);
      });
      void panel.webview.postMessage({ type: "probe", id, probe } satisfies ToTreeWebview);
    });
  }

  private post(message: ToTreeWebview) {
    for (const p of this.panels) void p.webview.postMessage(message);
  }

  private paletteMessage(): ToTreeWebview {
    return { type: "palette", items: treePalette(this.manifest), builtins: builtinViews(this.manifest), failure: this.manifestFailure };
  }

  private reparse() {
    const rel = this.rel;
    const info = this.infos.find((t) => t.path === rel) ?? null;
    const parsed = parseTree(this.doc.getText(), info, this.infos, this.manifest, this.layout);
    if (parsed.tree) this.last = parsed.tree;
    this.shown = { type: "tree", tree: parsed.tree ?? this.last, parseError: parsed.error, file: rel ?? "" };
    this.post(this.shown);
  }

  private setStatus(message: string | null) {
    this.status = message;
    this.post({ type: "status", message });
  }

  private async env(): Promise<NodeJS.ProcessEnv | string> {
    const script = this.editor.setupScript(this.doc.uri);
    if (script === null) return "fw.setupScript is relative and this file is outside the workspace folders";
    const env = await this.editor.env.get(script);
    return env.env ?? env.failure;
  }

  // A build changes what is installed, maybe not the setup script: it counts once the manifests stop changing (as the
  // graph editor does, §4.9)
  private pollBuilds() {
    const script = this.editor.setupScript(this.doc.uri);
    const install = script === null ? "" : path.dirname(script);
    if (install === this.polling) return;
    this.polling = install;
    clearInterval(this.manifestTimer);
    if (!install) return;
    let last = manifestStamp(install);
    let settling = false;
    this.manifestTimer = setInterval(() => {
      const now = manifestStamp(install);
      if (now !== last) {
        last = now;
        settling = true;
      } else if (settling) {
        settling = false;
        void this.loadProject();
      }
    }, MANIFEST_POLL_MS);
  }

  private async loadProject() {
    this.pollBuilds();
    void this.check();
    this.loading?.abort();
    const loading = (this.loading = new AbortController());
    const env = await this.env();
    if (loading.signal.aborted || typeof env === "string") return;
    const outcome = await runManifest(path.dirname(this.doc.uri.fsPath), env, loading.signal);
    if (loading.signal.aborted) return;
    this.manifest = outcome.manifest;
    this.manifestFailure = outcome.failure;
    this.post(this.paletteMessage());
    this.reparse();
  }

  // Parsed only (K4): without a graph it is not known whether this tree is a root or a SubTree
  private async check() {
    this.running?.abort();
    const running = (this.running = new AbortController());
    const rel = this.rel;
    if (rel === null) return this.setStatus("fw check did not run: a tree file is in the project's graphs/ folder");
    const env = await this.env();
    if (running.signal.aborted) return;
    if (typeof env === "string") return this.setStatus(`fw check did not run: ${env}`);
    const version = this.doc.version;
    const outcome = await runTreeCheck(this.doc.uri.fsPath, { [rel]: this.doc.getText() }, env, running.signal);
    if (running.signal.aborted || version !== this.doc.version) return;
    if (outcome.diagnostics === null) {
      this.problems = [];
      this.post(this.problemsMessage());
      return this.setStatus(`fw check did not run: ${outcome.failure}`);
    }
    if (outcome.trees.length > 0) this.infos = outcome.trees;
    this.problems = outcome.diagnostics.filter((d) => d.file === rel || d.file === "");
    this.post(this.problemsMessage());
    // A graph that uses this tree says more (load-time checks); its diagnostics win
    if (!this.editor.treeClaimed(this.doc.uri))
      this.editor.diagnostics.set(this.doc.uri, this.problems.map((d) => toVscodeDiagnostic(d, this.doc)));
    this.setStatus(null);
    this.reparse();
  }

  private async edit(change: (text: string) => EditResult): Promise<boolean> {
    const before = this.doc.getText();
    const result = change(before);
    if ("error" in result) {
      this.refuse(result.error);
      return false;
    }
    this.post({ type: "editResult", error: null });
    const replace = minimalChange(before, result.text);
    if (!replace) return true;
    // As on the graph: the first change on the canvas fixes where the data view's nodes are
    this.fixPositions();
    this.keepLayout();
    const edit = new vscode.WorkspaceEdit();
    edit.replace(this.doc.uri, new vscode.Range(this.doc.positionAt(replace.start), this.doc.positionAt(replace.end)), replace.text);
    return vscode.workspace.applyEdit(edit);
  }

  private refuse(error: string) {
    this.post({ type: "editResult", error });
  }

  // ---- The data view (S6c) ----

  private get data(): DataView | null {
    return this.last?.data ?? null;
  }

  private nameOf = (id: string) => this.last?.nodes.find((n) => n.id === id)?.name ?? null;

  private portOf(path: number[], port: string): DataPort | null {
    return this.data?.cards.find((c) => c.id === path.join("."))?.ports.find((p) => p.name === port) ?? null;
  }

  private keyParams(): KeyParams {
    const out = new Map<string, Map<string, { form: string; required: boolean }>>();
    for (const b of builtinViews(this.manifest))
      out.set(b.kind, new Map(b.params.filter((p) => ["key", "key_ref", "value"].includes(p.form)).map((p) => [p.name, p])));
    return out;
  }

  // Ports that name a resource: a rename or removal of a key of the same name leaves them
  private resourcePorts(): PortRef[] {
    return (this.data?.cards ?? []).flatMap((c) => c.ports.filter((p) => p.dir === "resource")
      .map((p) => ({ path: c.id === "" ? [] : c.id.split(".").map(Number), port: p.name })));
  }

  // The ports that name this resource as written ("{map}"); those using it by its name write nothing
  private portsOn(resource: string): PortRef[] {
    return (this.data?.cards ?? []).flatMap((c) => c.ports.filter((p) => p.dir === "resource" && p.key === resource)
      .map((p) => ({ path: c.id === "" ? [] : c.id.split(".").map(Number), port: p.name })));
  }

  private async set(nodePath: number[], key: string, value: string | null) {
    const before = key === "name" ? this.nameOf(nodePath.join(".")) : null;
    const done = await this.edit((text) => setNodeKey(text, nodePath, key, value));
    // A renamed node keeps its place in the data view
    if (done && before && value && before !== value.trim()) this.moveLayoutEntry(before, value.trim());
  }

  private async connect(nodePath: number[], port: string, key: string) {
    const p = this.portOf(nodePath, port);
    const data = this.data;
    if (!p || !data) return this.refuse("that port is no longer in the file");
    if (p.dir === "resource") {
      const r = data.resources.find((x) => x.name === key);
      if (r && p.type && r.type && p.type !== r.type) return this.refuse(`${port} is ${p.type}, resource '${key}' is ${r.type}`);
    } else {
      const problem = connectProblem(data, nodePath.join("."), port, key);
      if (problem) return this.refuse(problem);
    }
    await this.edit((text) => connectPort(text, nodePath, port, key, p.form));
  }

  private async disconnect(nodePath: number[], port: string) {
    const p = this.portOf(nodePath, port);
    if (p?.required) return this.refuse(`${port} must name a key: connect it to another key instead`);
    await this.edit((text) => setNodeKey(text, nodePath, port, null));
  }

  // A port dragged to empty space (D4): a key of its name, or a resource for a resource port
  private async newKey(nodePath: number[], port: string, x: number, y: number) {
    const p = this.portOf(nodePath, port);
    const data = this.data;
    if (!p || !data) return this.refuse("that port is no longer in the file");
    if (p.dir === "resource") {
      const asKeys = data.resources.map((r) => ({ id: r.id, name: r.name, origin: "blackboard" as const, type: r.type || null,
                                                  inferred: false, init: null, line: r.line }));
      const choice = newKeyFor(p, asKeys);
      if (!choice.exists && !p.type) return this.refuse(`the type of ${port} is not known, so a resource for it cannot be declared`);
      this.placeNew(`resource:${choice.name}`, x, y);
      return this.edit((text) => {
        const added = choice.exists ? { text } : addEntry(text, "resources", choice.name, `{ type: ${p.type} }`);
        return "error" in added ? added : connectPort(added.text, nodePath, port, choice.name, null);
      });
    }
    const choice = newKeyFor(p, data.keys);
    if (!choice.exists) this.placeNew(`key:${choice.name}`, x, y);
    await this.edit((text) => connectPort(text, nodePath, port, choice.name, p.form));
  }

  private async renameKey(from: string, to: string) {
    const data = this.data;
    const key = data?.keys.find((k) => k.name === from);
    if (!data || !key) return this.refuse(`there is no key '${from}' any more`);
    const problem = keyNameProblem(to, data.keys, from);
    if (problem) return this.refuse(problem);
    if (from === to) return;
    if (key.origin === "inputs" || key.origin === "outputs") {
      const ok = await this.confirm(`'${from}' is one of this tree's ${key.origin}: renaming it changes the tree's interface. ` +
        "The trees and graphs that connect to it are not changed; fw check will show where they no longer fit.", "Rename");
      if (!ok) return;
    }
    const done = await this.edit((text) => renameKey(text, from, to, this.keyParams(), this.resourcePorts()));
    if (done) this.moveLayoutEntry(`key:${from}`, `key:${to}`);
  }

  // An implicit key written into blackboard: (D5), its type the one inferred, or asked for
  private async declareKey(name: string) {
    const key = this.data?.keys.find((k) => k.name === name);
    if (!key) return this.refuse(`there is no key '${name}' any more`);
    const type = key.type ?? (await this.ask(`The type of key '${name}' (a type ID, as fw manifest lists it)`, ""))?.trim();
    if (!type) return;
    await this.edit((text) => addEntry(text, "blackboard", name, `{ type: ${type} }`));
  }

  private async setKey(name: string, field: "type" | "init", value: string | null) {
    if (field === "type" && value === null) return this.refuse("a blackboard key needs a type");
    await this.edit((text) => setEntryField(text, "blackboard", name, field, value));
  }

  // ---- The layout file ----

  private positionsNow(): Positions {
    const out: Positions = {};
    const d = this.data;
    if (!d) return out;
    for (const n of [...d.cards, ...d.keys, ...d.resources]) {
      const id = layoutIdOf(n.id, this.nameOf);
      if (id !== null) out[id] = { x: n.x, y: n.y };
    }
    return out;
  }

  private fixPositions() {
    this.layout = { ...this.positionsNow(), ...this.layout };
  }

  private placeNew(id: string, x: number, y: number) {
    this.fixPositions();
    this.layout[id] = { x, y };
    this.keepLayout();
  }

  private moveLayoutEntry(from: string, to: string) {
    const at = this.layout[from] ?? this.positionsNow()[from];
    if (!at) return;
    this.layout[to] = at;  // the old one stays until the tree is saved, for an undo
    this.keepLayout();
    this.reparse();
  }

  private moved(nodes: { id: string; x: number; y: number }[]) {
    this.fixPositions();
    for (const n of nodes) {
      const id = layoutIdOf(n.id, this.nameOf);
      if (id !== null) this.layout[id] = { x: n.x, y: n.y };
    }
    this.keepLayout();
    this.reparse();
  }

  private keepLayout() {
    const text = writeLayoutText(this.layout);
    if (text === this.layoutText) return;
    this.layoutText = text;
    void this.layoutWriter.write(text);
  }

  private pruneLayout() {
    const here = this.positionsNow();
    const kept: Positions = {};
    for (const id of Object.keys(this.layout)) if (id in here) kept[id] = this.layout[id];
    this.layout = kept;
    if (Object.keys(kept).length > 0 || this.layoutText !== "") this.keepLayout();
  }

  private layoutChangedOutside() {
    const read = readLayoutFile(this.layoutFile);
    if (read.text === this.layoutText) return;
    this.layoutText = read.text;
    this.layout = read.nodes;
    this.reparse();
  }

  // A node from the palette, with its name written (K6)
  async add(kind: string, parent: number[] | null, index: number) {
    const tree = this.last;
    if (tree && tree.nodes.some((n) => n.name === null))
      return this.post({ type: "editResult", error: "fw check has not named this tree's nodes yet, so a new name could clash; try again in a moment" });
    const name = freeName(kind, takenNames(tree));
    const extra: [string, string][] = [];
    if (kind === "SubTree") {
      const file = await this.pickSubtree();
      if (!file) return;
      extra.push(["tree", file]);
    }
    await this.edit((text) => insertNode(text, parent, index, newNodeText(kind, name, extra), treeClasses(this.manifest)));
  }

  private async pickSubtree(): Promise<string | undefined> {
    const graphs = path.join(projectRoot(this.doc.uri.fsPath), "graphs");
    const found = await vscode.workspace.findFiles(new vscode.RelativePattern(vscode.Uri.file(graphs), "**/*.tree.yaml"));
    const choices = found.map((u) => path.relative(graphs, u.fsPath).split(path.sep).join("/")).filter((r) => r !== this.rel).sort();
    if (choices.length === 0) {
      this.tell("There is no other tree file under graphs/ for a SubTree to run.");
      return undefined;
    }
    return this.pickTree(choices);
  }

  // ---- What runs (K2, K3, K11, K12; S6d) ----

  get bound(): { graph: string; instance: string } | null {
    return this.binding;
  }

  // The tab's title names the instance it shows
  private get title(): string {
    const file = path.basename(this.doc.uri.fsPath);
    return this.binding ? `${file} — ${this.binding.instance}` : file;
  }

  private boundGraph(): GraphSession | undefined {
    const b = this.binding;
    return b ? this.editor.graphSessions.find((s) => s.doc.uri.fsPath === b.graph) : undefined;
  }

  // The instances of the open graphs that run this file; the bound one stays listed when it is no longer there (L1)
  bindingOptions(): BindingOption[] {
    const rel = this.rel;
    const out: BindingOption[] = [];
    for (const s of this.editor.graphSessions)
      for (const i of s.treeInstances)
        if (i.tree === rel) out.push({ graph: s.doc.uri.fsPath, instance: i.instance, label: `${path.basename(s.doc.uri.fsPath)} · ${i.instance}`, missing: false });
    const b = this.binding;
    if (b && !out.some((o) => o.graph === b.graph && o.instance === b.instance))
      out.push({ graph: b.graph, instance: b.instance, label: `${path.basename(b.graph)} · ${b.instance} (no longer in the graph)`, missing: true });
    return out;
  }

  private bindingMessage(): ToTreeWebview {
    const options = this.bindingOptions();
    const b = this.binding;
    const at = b ? options.findIndex((o) => o.graph === b.graph && o.instance === b.instance) : -1;
    return { type: "binding", options, current: at < 0 ? null : at };
  }

  private get bindingMissing(): boolean {
    return this.bindingOptions().some((o) => o.missing);
  }

  // Bound: the marks are the bound graph's, load-time checks included; else this file's own check (L1)
  private problemsMessage(): ToTreeWebview {
    const rel = this.rel;
    const graph = this.bindingMissing || rel === null ? null : this.boundGraph()?.treeProblems(rel) ?? null;
    return { type: "problems", problems: graph ?? this.problems };
  }

  bind(to: { graph: string; instance: string } | null) {
    const same = to && this.binding && to.graph === this.binding.graph && to.instance === this.binding.instance;
    if (same || (!to && !this.binding)) return;
    this.binding = to;
    this.liveNow = this.liveBefore = null;
    const block = to?.instance.split("/")[0];
    // What its box sent last, if it runs: no waiting a second for the next
    for (const sample of this.boundGraph()?.liveBoxes ?? [])
      if (sample.stats.trees?.some((t) => t.block === block)) this.liveNow = sample;
    for (const p of this.panels) p.title = this.title;
    this.post(this.bindingMessage());
    this.post(this.problemsMessage());
    this.postLive();
  }

  // The bound graph checked, changed, or closed: the instances and its marks may be others now. Closed, what it sent
  // goes: opened again, it would show as if it still ran (L7)
  graphChanged() {
    if (this.binding && !this.boundGraph()) this.liveNow = this.liveBefore = null;
    this.post(this.bindingMessage());
    this.post(this.problemsMessage());
    this.postLive();
  }

  liveSample(graph: GraphSession, sample: LiveSample) {
    if (!this.binding || graph.doc.uri.fsPath !== this.binding.graph) return;
    const block = this.binding.instance.split("/")[0];
    if (!sample.stats.trees?.some((t) => t.block === block)) return;
    this.liveBefore = this.liveNow?.pid === sample.pid ? this.liveNow : null;
    this.liveNow = sample;
    this.postLive();
  }

  // Its box ended, or the agent went away: nothing is shown that no longer runs (L7)
  liveGone(graph: GraphSession, pid: number) {
    if (!this.binding || graph.doc.uri.fsPath !== this.binding.graph || this.liveNow?.pid !== pid) return;
    this.liveNow = this.liveBefore = null;
    this.postLive();
  }

  tapsChanged(graph: GraphSession) {
    if (this.binding && graph.doc.uri.fsPath === this.binding.graph) this.postLive();
  }

  liveView(): TreeLive | null {
    const rel = this.rel;
    const graph = this.boundGraph();
    if (!this.binding || !this.liveNow || !graph || rel === null || this.bindingMissing) return null;
    const sha = crypto.createHash("sha256").update(this.doc.getText(), "utf8").digest("hex");
    return treeLive(this.liveNow, this.liveBefore, this.binding.instance, rel, sha, graph.tapsRefused.filter((r) => r.pid === this.liveNow!.pid));
  }

  private postLive() {
    this.post({ type: "live", live: this.liveView() });
  }

  // A key's tap (L8): asked through the graph's session, which keeps the refusals
  private async tap(slot: string, which: TapSwitch, record: boolean, publish: boolean) {
    const live = this.liveView();
    const graph = this.boundGraph();
    if (!live || !graph) return this.post({ type: "tapDone", slot, ok: false });
    const r = await graph.tap({ pid: live.pid, kind: "key", target: keyTapTarget(live.block, slot), which, record, publish });
    if (r.error) this.refuse(r.error);
    this.post({ type: "tapDone", slot, ok: r.ok });
  }

  // A double-click: a SubTree opens its tree file, a BT algorithm its source
  // A BT algorithm of no ports, as the graph's New block… writes one (fw scaffold): it shows in the palette once built
  private async newBlock() {
    const kind = await this.pickLeafKind();
    if (!kind) return;
    const name = (await this.ask("The new BT algorithm's name", kind === "bt_condition" ? "is_ready" : "my_action"))?.trim();
    if (!name) return;
    const fail = (why: string) => this.post({ type: "editResult", error: `The block's file was not written: ${why}` });
    if (this.manifest?.blocks.has(name)) return this.post({ type: "editResult", error: `There is a block '${name}' already` });
    const env = await this.env();
    if (typeof env === "string") return fail(env);
    const args = ["scaffold", name, "--kind", kind];
    const run = await runFw(args, { cwd: path.dirname(this.doc.uri.fsPath), env, signal: new AbortController().signal });
    const why = fwRunProblem(args, run);
    if (why !== null || run.kind !== "ended") return fail(why ?? "");
    this.post({ type: "editResult", error: null });
    const file = run.stdout.match(/^fw scaffold: wrote (.+)$/m)?.[1];
    if (file) await this.openFile(file);
  }

  async open(nodePath: number[]) {
    const node = this.last?.nodes.find((n) => n.id === nodePath.join("."));
    if (!node) return;
    if (node.cls === "subtree") {
      if (!node.tree) return this.tell("This SubTree names no tree file (tree: <file>).");
      const file = path.join(projectRoot(this.doc.uri.fsPath), "graphs", node.tree);
      if (!fs.existsSync(file)) return this.tell(`Tree file not found: ${file}`);
      await vscode.commands.executeCommand("vscode.openWith", vscode.Uri.file(file), TREE_VIEW_TYPE);
      // Bound here, so is the SubTree's tab: to this instance's SubTree (K2)
      if (this.binding && node.name) this.editor.trees?.session(vscode.Uri.file(file))?.bind({ graph: this.binding.graph, instance: `${this.binding.instance}/${node.name}` });
      return;
    }
    if (node.builtin) return;
    const block = this.manifest?.blocks.get(node.kind);
    if (!block?.source?.file) return this.tell(`No source location is available for ${node.kind}; build the package and refresh its manifest.`);
    const file = await this.editor.sourceFile(this.doc.uri.fsPath, block.source.file, block.package);
    if (!fs.existsSync(file)) return this.tell(`Source file not found in this workspace: ${file}`);
    const doc = await vscode.workspace.openTextDocument(vscode.Uri.file(file));
    const shown = await vscode.window.showTextDocument(doc, { viewColumn: vscode.ViewColumn.Beside });
    if (block.source.line > 0) {
      const at = new vscode.Position(Math.min(block.source.line, doc.lineCount) - 1, 0);
      shown.selection = new vscode.Selection(at, at);
      shown.revealRange(new vscode.Range(at, at), vscode.TextEditorRevealType.InCenter);
    }
  }
}

export class TreeEditor implements vscode.CustomTextEditorProvider {
  private sessions = new Map<string, TreeSession>();

  constructor(private context: vscode.ExtensionContext, private editor: GraphEditor) {
    context.subscriptions.push(
      vscode.workspace.onDidChangeTextDocument((e) => this.sessions.get(e.document.uri.toString())?.documentChanged()),
      vscode.workspace.onDidChangeConfiguration((e) => {
        if (e.affectsConfiguration("fw.setupScript")) for (const s of this.sessions.values()) s.setupChanged();
      }),
      { dispose: () => { for (const s of this.sessions.values()) s.dispose(); } },
    );
  }

  session(uri: vscode.Uri): TreeSession | undefined {
    return this.sessions.get(uri.toString());
  }

  // From the graphs' sessions (S6d)
  graphChanged(_graph: GraphSession) {
    for (const s of this.sessions.values()) s.graphChanged();
  }

  liveSample(graph: GraphSession, sample: LiveSample) {
    for (const s of this.sessions.values()) s.liveSample(graph, sample);
  }

  liveGone(graph: GraphSession, pid: number) {
    for (const s of this.sessions.values()) s.liveGone(graph, pid);
  }

  tapsChanged(graph: GraphSession) {
    for (const s of this.sessions.values()) s.tapsChanged(graph);
  }

  resolveCustomTextEditor(doc: vscode.TextDocument, panel: vscode.WebviewPanel): void {
    const dist = vscode.Uri.joinPath(this.context.extensionUri, "dist");
    panel.webview.options = { enableScripts: true, localResourceRoots: [dist] };
    const key = doc.uri.toString();
    let session = this.sessions.get(key);
    if (!session) {
      session = new TreeSession(doc, this.editor);
      this.sessions.set(key, session);
    }
    const s = session;
    s.attach(panel, () => {
      this.sessions.delete(key);
      s.dispose();
    });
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
<link rel="stylesheet" href="${file("tree.css")}">
</head>
<body${testing ? " data-probe" : ""}>
<div id="root"></div>
<script nonce="${nonce}" src="${file("tree.js")}"></script>
</body>
</html>`;
  }
}
