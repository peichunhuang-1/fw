// A tree file (graphs/trees/*.tree.yaml) on a canvas of its own. As with graph files the text document is
// the truth: undo, the unsaved mark and saving are VS Code's, so the control and data views share one history.
import * as crypto from "node:crypto";
import * as fs from "node:fs";
import * as path from "node:path";
import * as vscode from "vscode";
import { beforeFirst } from "../../shared/text";
import type { LiveSample, TapSwitch } from "../shared/live_stats";
import type { Positions, Probe, Problem } from "../shared/protocol";
import {
  connectProblem,
  declarable,
  declaredNameProblem,
  freeKeyName,
  layoutIdOf,
  newKeyFor,
  newNameProblem,
  renameProblem,
} from "../shared/tree_data";
import type { TreeInfo } from "../shared/tree_info";
import { isInputMode, queued } from "../shared/tree_inputs";
import type { TreeLive } from "../shared/tree_live";
import { installedTree, isInstalledTree, keyTapTarget, treeLive } from "../shared/tree_live";
import type {
  BindingOption,
  BindTarget,
  DataPort,
  DataView,
  FromTreeWebview,
  KeyOrigin,
  PortField,
  ReplayBar,
  ReplayOp,
  ToTreeWebview,
  TreeNodeView,
  TreeView,
} from "../shared/tree_protocol";
import { TREE_VIEW_TYPE } from "../shared/tree_protocol";
import { waitFor } from "./block_ui";
import { CanvasSession } from "./canvas_session";
import { runTreeCheck } from "./check";
import { fwRunProblem, runFw } from "./fw_process";
import type { GraphEditor, GraphSession } from "./graph_editor";
import { toVscodeDiagnostic } from "./graph_editor";
import { projectRoot } from "./graph_run";
import { exampleHint } from "./input_hint";
import { readPackageName } from "./library_model";
import { amentPrefixes, manifestStamp, runManifest } from "./manifest";
import type { Asker, LeafKind, TypeRow } from "./new_block";
import { readTypes } from "./new_block";
import { tabIcon } from "./tab_icon";
import { inTestReach } from "./testing";
import type { KeyParams, PortRef } from "./tree_edits";
import {
  addEntry,
  chain,
  connectPort,
  dropStaleSync,
  flowValueProblem,
  freeName,
  insertNode,
  moveEntry,
  moveNode,
  newNodeText,
  removeKey,
  removeNodes,
  removeResource,
  renameKey,
  setEntryField,
  setEntryText,
  setNodeKey,
  setTreeSetting,
} from "./tree_edits";
import { installedTreePath, listInstalledTrees } from "./tree_files";
import { askPortFields, askQueue, askSync, depthProblem, durationProblem, keyKinds, queueText } from "./tree_header";
import { builtinViews, parseTree, takenNames, treeClasses, treePalette } from "./tree_model";
import type { ReplayKeyValue } from "./tree_replay";
import { keySlot, keyTopic, nodeIndex, replayLive } from "./tree_replay";
import type { ReplayHandle } from "./viewer_link";
import { RecordedTrees, REPLAY_SCHEME, replayLabel, replayName, sha256, ViewerLink } from "./viewer_link";

const CHECK_DEBOUNCE_MS = 300;
const MANIFEST_POLL_MS = 1000;

// The file's path relative to the project's graphs/ folder, as fw writes it; an installed package's tree
// (<prefix>/share/<pkg>/trees/<rel>) as pkg://<pkg>/<rel>; null when it is neither
export function treeRelative(file: string): string | null {
  const graphs = path.join(projectRoot(file), "graphs");
  const rel = path.relative(graphs, file);
  if (rel === "" || rel.startsWith("..") || path.isAbsolute(rel)) return installedTree(path.resolve(file));
  return rel.split(path.sep).join("/");
}

// What a tab bound to a replay does not take
const EDITS = new Set<FromTreeWebview["type"]>([
  "add",
  "move",
  "remove",
  "set",
  "connect",
  "connectThrough",
  "disconnect",
  "newKey",
  "renameKey",
  "removeKey",
  "removeResource",
  "keyType",
  "setInit",
  "moved",
  "autoLayout",
  "newBlock",
  "tap",
  "addPort",
  "setPort",
  "changeRole",
  "setTree",
]);
// The file a replay ran from: a running graph's, or the recording's first
const replayFile = (h: ReplayHandle): string => (h.live ? (h.graph ?? "") : (h.files[0] ?? ""));

const READ_ONLY = "This tab shows a replay: it takes no edits (choose another binding to edit)";
const INSTALLED =
  "This tree is installed with its package: it takes no edits here (change it in its own project). " +
  "What it records is written in the graph that places it";
// What a change to the tree's interface does not change
const NOT_FOLLOWED =
  "The trees and graphs that connect to it are not changed; fw check will show where they no longer fit.";

export interface ReplayContext {
  link: ViewerLink;
  recorded: RecordedTrees;
  open: (
    h: ReplayHandle,
    block: string,
    instance: string,
    rel: string,
    aliases: Record<string, string>,
    from: string,
    recorded: boolean,
  ) => Promise<void>;
}

const LEAF_KINDS: (vscode.QuickPickItem & { scaffold: LeafKind })[] = [
  { label: "action", description: "returns SUCCESS or FAILURE on each tick", scaffold: "bt_action" },
  {
    label: "stateful action",
    description: "start, then running until done; halted when no longer needed",
    scaffold: "bt_stateful",
  },
  { label: "condition", description: "reads its inputs, writes nothing", scaffold: "bt_condition" },
];

export class TreeSession extends CanvasSession<ToTreeWebview, never> {
  protected readonly editCommand = "tree";
  private infos: TreeInfo[] = [];
  private problems: Problem[] = [];
  private last: TreeView | null = null;
  private shown: ToTreeWebview = { type: "tree", tree: null, parseError: null, file: "", routes: {} };
  private polling = ""; // the install folder watched for builds
  // Tests answer in place of the pickers
  pickTree = async (choices: string[]) =>
    vscode.window.showQuickPick(choices, { title: "The tree file this SubTree runs" });
  confirm = async (message: string, action: string) =>
    (await vscode.window.showWarningMessage(message, { modal: true }, action)) === action;
  pickLeafKind = async () =>
    (await vscode.window.showQuickPick(LEAF_KINDS, { title: "What kind of BT algorithm" }))?.scaffold;
  // Questions in an input box, as the graph editor asks them; value: what it begins with
  askChecked = (prompt: string, placeHolder: string, problem: (value: string) => string | null, value?: string) =>
    vscode.window.showInputBox({
      prompt,
      value,
      placeHolder: exampleHint(placeHolder),
      validateInput: (v) => problem(v) ?? undefined,
    });
  openFile = async (file: string) =>
    void (await vscode.window.showTextDocument(await vscode.workspace.openTextDocument(vscode.Uri.file(file)), {
      viewColumn: this.besideColumn(),
    }));
  // The instance whose numbers it shows, and its box's last two samples
  private binding: { graph: string; instance: string } | null = null;
  private liveNow: LiveSample | null = null;
  private liveBefore: LiveSample | null = null;
  // A replay of the fw viewer, bound instead of an instance that runs, and what it shows at its cursor
  private replay: {
    handle: ReplayHandle;
    block: string;
    instance: string;
    aliases: Record<string, string>;
    subs: vscode.Disposable[];
  } | null = null;
  private replayShown: TreeLive | null = null;
  private replaySeq = 0;

  // The data view's layout file is kept as the graph editor keeps its own (CanvasSession)
  constructor(
    doc: vscode.TextDocument,
    editor: GraphEditor,
    private replays?: ReplayContext,
  ) {
    super(doc, editor, false);
    this.reparse();
    void this.loadProject();
  }

  get rel(): string | null {
    return treeRelative(this.doc.uri.fsPath);
  }

  attach(panel: vscode.WebviewPanel, onClose: () => void) {
    this.panels.add(panel);
    panel.title = this.title;
    panel.iconPath = tabIcon("tree");
    panel.webview.onDidReceiveMessage((m: FromTreeWebview) => {
      // An installed tree takes its key taps (only what runs changes); a replay has none
      if (this.readOnly && EDITS.has(m.type) && !(m.type === "tap" && !this.replay && !this.isRecorded)) {
        if (m.type !== "moved" && m.type !== "autoLayout" && m.type !== "tap")
          this.refuse(this.installed ? INSTALLED : READ_ONLY);
        return;
      }
      switch (m.type) {
        case "ready":
          void panel.webview.postMessage(this.shown);
          void panel.webview.postMessage({ type: "status", message: this.status } satisfies ToTreeWebview);
          void panel.webview.postMessage(this.problemsMessage());
          void panel.webview.postMessage(this.paletteMessage());
          void panel.webview.postMessage(this.bindingMessage());
          void panel.webview.postMessage({ type: "live", live: this.liveView() } satisfies ToTreeWebview);
          void panel.webview.postMessage(this.fileKeyTapsMessage());
          void panel.webview.postMessage(this.replayMessage());
          break;
        case "csp":
          this.cspViolations.push(`${m.directive}: ${m.blocked}`);
          this.editor.log.appendLine(
            `tree webview blocked by its content security policy: ${m.directive}: ${m.blocked}`,
          );
          break;
        case "pageError":
          this.pageErrors.push(m.message);
          this.editor.log.appendLine(`${this.rel ?? this.doc.uri.fsPath}: tree page: ${m.message}\n${m.stack}`);
          break;
        case "answer":
          this.answered(m.id, m.value);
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
          void this.newKey(m.path, m.port, m.at);
          break;
        case "renameKey":
          void this.renameKey(m.from, m.to);
          break;
        case "removeKey":
          void this.removeKey(m.name);
          break;
        case "removeResource":
          void this.edit((text) => removeResource(text, m.name, this.portsOn(m.name)));
          break;
        case "keyType":
          void this.keyType(m.name);
          break;
        case "setInit":
          void this.setInit(m.name, m.value);
          break;
        case "addPort":
          void this.addPort(m.section);
          break;
        case "connectThrough":
          void this.connectThrough(m.from, m.to);
          break;
        case "setPort":
          void this.setPort(m.name, m.field, m.value);
          break;
        case "changeRole":
          void this.changeRole(m.name, m.to);
          break;
        case "setTree":
          void this.setTree(m.field, m.value);
          break;
        case "moved":
          this.moved(m.nodes);
          break;
        case "autoLayout":
          this.autoLayout(m.nodes, m.routes);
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
        case "fileKeyTap":
          void this.fileKeyTap(m.slot, m.which, m.on);
          break;
        case "replayOp":
          void this.replayOp(m.op);
          break;
      }
    });
    panel.onDidDispose(() => {
      this.panels.delete(panel);
      if (this.panels.size === 0) onClose();
    });
  }

  documentChanged() {
    this.reparse();
    this.postLive(); // whether what runs is this text
    if (this.replay) void this.refreshReplay(); // whether the recording ran this text
    clearTimeout(this.debounce);
    this.debounce = setTimeout(() => void this.check(), CHECK_DEBOUNCE_MS);
  }

  setupChanged() {
    void this.loadProject();
  }

  override dispose() {
    super.dispose();
    this.unbindReplay();
    if (!this.editor.treeClaimed(this.doc.uri)) this.editor.diagnostics.delete(this.doc.uri);
  }

  probe(probe: Probe): Promise<unknown> {
    const [panel] = this.panels;
    if (!panel) return Promise.resolve(null);
    return this.probePage(panel, probe);
  }

  private paletteMessage(): ToTreeWebview {
    return {
      type: "palette",
      items: treePalette(this.manifest),
      builtins: builtinViews(this.manifest),
      failure: this.manifestFailure,
    };
  }

  protected reparse() {
    const rel = this.rel;
    // Bound to a replay it has no graph: an open one that places this tree read the same file
    const graph = this.installed
      ? (this.boundGraph() ?? this.editor.graphSessions.find((g) => g.checkedTrees.some((t) => t.path === rel)))
      : null;
    const infos = graph?.checkedTrees ?? this.infos;
    const info = infos.find((t) => t.path === rel) ?? null;
    const parsed = parseTree(this.doc.getText(), info, infos, this.manifest, this.layout);
    if (parsed.tree) this.last = parsed.tree;
    this.shown = {
      type: "tree",
      tree: parsed.tree ?? this.last,
      parseError: parsed.error,
      file: rel ?? "",
      routes: this.routes,
    };
    this.post(this.shown);
  }

  private async env(): Promise<NodeJS.ProcessEnv | string> {
    const script = this.editor.setupScript(this.doc.uri);
    if (script === null) return "fw.setupScript is relative and this file is outside the workspace folders";
    const env = await this.editor.env.get(script);
    return env.env ?? env.failure;
  }

  // A build changes what is installed, maybe not the setup script: it counts once the manifests stop changing (as the
  // graph editor does)
  private pollBuilds() {
    const script = this.editor.setupScript(this.doc.uri);
    const install = script === null ? "" : path.dirname(script);
    if (install === this.polling) return;
    this.polling = install;
    clearInterval(this.manifestTimer);
    if (!install) return;
    // Installed packages too (apt-get install / remove), once the setup script's environment is known
    let prefixes: string[] = [];
    let last = manifestStamp(install);
    void this.env().then((env) => {
      if (this.polling !== install || typeof env === "string") return;
      prefixes = amentPrefixes(env, install);
      last = manifestStamp(install, prefixes);
    });
    let settling = false;
    this.manifestTimer = setInterval(() => {
      const now = manifestStamp(install, prefixes);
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

  // Parsed only: without a graph it is not known whether this tree is a root or a SubTree
  private async check() {
    this.running?.abort();
    const running = (this.running = new AbortController());
    const rel = this.rel;
    if (rel === null) return this.setStatus("fw check did not run: a tree file is in the project's graphs/ folder");
    // fw checks an installed tree with the graph that places it (its marks are that graph's)
    if (isInstalledTree(rel)) return this.setStatus(null);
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
    if (!this.editor.treeClaimed(this.doc.uri) && !this.isRecorded)
      this.editor.diagnostics.set(
        this.doc.uri,
        this.problems.map((d) => toVscodeDiagnostic(d, this.doc)),
      );
    this.setStatus(null);
    this.reparse();
  }

  private refuse(error: string) {
    this.post({ type: "editResult", error });
  }

  // ---- The data view ----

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
      out.set(
        b.kind,
        new Map(b.params.filter((p) => ["key", "key_ref", "value"].includes(p.form)).map((p) => [p.name, p])),
      );
    return out;
  }

  // Ports that name a resource: a rename or removal of a key of the same name leaves them
  private resourcePorts(): PortRef[] {
    return (this.data?.cards ?? []).flatMap((c) =>
      c.ports
        .filter((p) => p.dir === "resource")
        .map((p) => ({ path: c.id === "" ? [] : c.id.split(".").map(Number), port: p.name })),
    );
  }

  // The ports that name this resource as written ("{map}"); those using it by its name write nothing
  private portsOn(resource: string): PortRef[] {
    return (this.data?.cards ?? []).flatMap((c) =>
      c.ports
        .filter((p) => p.dir === "resource" && p.key === resource)
        .map((p) => ({ path: c.id === "" ? [] : c.id.split(".").map(Number), port: p.name })),
    );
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
    const problem = connectProblem(data, nodePath.join("."), port, key);
    if (problem) return this.refuse(problem);
    await this.edit((text) => connectPort(text, nodePath, port, key, p.form));
  }

  private async disconnect(nodePath: number[], port: string) {
    const p = this.portOf(nodePath, port);
    if (p?.required) return this.refuse(`${port} must name a key: connect it to another key instead`);
    await this.edit((text) => setNodeKey(text, nodePath, port, null));
  }

  // One card's output to another's input (the gesture of a graph's line): the key the output writes, or a new key of the
  // tree named as the output (no question: a key of this tree only, as {goal} between next_goal and GoTo), placed
  // between the two cards
  private async connectThrough(from: { path: number[]; port: string }, to: { path: number[]; port: string }) {
    const out = this.portOf(from.path, from.port),
      inp = this.portOf(to.path, to.port);
    const data = this.data;
    if (!out || !inp || !data) return this.refuse("that port is no longer in the file");
    if (out.dir === "resource" || inp.dir === "resource") return this.refuse("a resource port connects to a resource");
    const choice = out.key !== null ? { name: out.key, exists: true } : newKeyFor(out, data.keys);
    if (choice.exists) {
      const problem = connectProblem(data, to.path.join("."), to.port, choice.name);
      if (problem) return this.refuse(problem);
    } else if (out.type && inp.type && out.type !== inp.type) {
      return this.refuse(`${from.port} is ${out.type}, ${to.port} is ${inp.type}`);
    }
    if (!choice.exists) {
      const a = data.cards.find((c) => c.id === from.path.join(".")),
        b = data.cards.find((c) => c.id === to.path.join("."));
      if (a && b) this.placeNew(`key:${choice.name}`, (a.x + b.x) / 2, (a.y + b.y) / 2 + 60);
    }
    await this.edit((text) =>
      chain(text, [
        (t) => (out.key !== null ? { text: t } : connectPort(t, from.path, from.port, choice.name, out.form)),
        (t) => connectPort(t, to.path, to.port, choice.name, inp.form),
      ]),
    );
  }

  // A new key for a port, or a resource for a resource port. Let go over empty space (at) the port gets the one of its
  // name, placed there; from its menu (null), which has those there are, the name is asked
  private async newKey(nodePath: number[], port: string, at: { x: number; y: number } | null) {
    const p = this.portOf(nodePath, port);
    const data = this.data;
    if (!p || !data) return this.refuse("that port is no longer in the file");
    const asked = async (what: string, taken: readonly { name: string }[]) => {
      const name = await this.askChecked(
        `The name of the new ${what} for ${port}`,
        port,
        (v) => newNameProblem(v.trim(), taken),
        freeKeyName(port, taken),
      );
      return name?.trim() ? { name: name.trim(), exists: false } : null;
    };
    if (p.dir === "resource") {
      const asKeys = data.resources.map((r) => ({
        id: r.id,
        name: r.name,
        origin: "blackboard" as const,
        type: r.type || null,
        inferred: false,
        init: null,
        line: r.line,
      }));
      const choice = at ? newKeyFor(p, asKeys) : await asked("resource", asKeys);
      if (!choice) return;
      if (!choice.exists && !p.type)
        return this.refuse(`the type of ${port} is not known, so a resource for it cannot be declared`);
      if (at) this.placeNew(`resource:${choice.name}`, at.x, at.y);
      return this.edit((text) => {
        const added = choice.exists ? { text } : addEntry(text, "resources", choice.name, `{ type: ${p.type} }`);
        return "error" in added ? added : connectPort(added.text, nodePath, port, choice.name, null);
      });
    }
    const choice = at ? newKeyFor(p, data.keys) : await asked("key", data.keys);
    if (!choice) return;
    if (choice.exists) return void this.edit((text) => connectPort(text, nodePath, port, choice.name, p.form));
    // What kind of key it is
    const kind = await this.pick(`The new key '${choice.name}' for ${port}`, keyKinds(p.dir));
    if (!kind) return;
    const asker = this.asker();
    let fields = "";
    let sync: [string, string] | null = null;
    if (kind === "inputs" || kind === "outputs") {
      const got = await askPortFields(kind, choice.name, p.type, asker);
      if (!got) return;
      fields = got.fields;
      if (got.mode === "sync" && !this.hasSync()) {
        const s = await askSync(asker);
        if (!s) return;
        sync = s;
      }
    } else if (kind === "blackboard") {
      const type = p.type ?? (await asker.pickType(`The type of key '${choice.name}'`));
      if (!type) return;
      fields = `{ type: ${type} }`;
    }
    if (at) this.placeNew(`key:${choice.name}`, at.x, at.y);
    await this.edit((text) =>
      chain(text, [
        (t) => (kind === "implicit" ? { text: t } : addEntry(t, kind, choice.name, fields)),
        (t) => connectPort(t, nodePath, port, choice.name, p.form),
        (t) => (sync ? setTreeSetting(t, "sync", sync[0], sync[1]) : { text: t }),
      ]),
    );
  }

  // How the interface's questions are asked (as New block's); fw types is read when a type is first asked for
  private asker(): Asker {
    let types: TypeRow[] | null = null;
    return {
      pick: (title, choices) => this.pick(title, choices),
      ask: async (prompt, placeHolder, problem) => this.askChecked(prompt, placeHolder, problem),
      pickType: async (title, now) => {
        types ??= await this.types();
        return types ? this.pickType(title, types, now) : undefined;
      },
    };
  }

  private async types(): Promise<TypeRow[] | null> {
    const fail = (why: string) => (this.refuse(`The port types were not listed: ${why}`), null);
    const env = await this.env();
    if (typeof env === "string") return fail(env);
    const args = ["types", "--json"];
    const run = await runFw(args, {
      cwd: path.dirname(this.doc.uri.fsPath),
      env,
      signal: new AbortController().signal,
    });
    const why = fwRunProblem(args, run);
    if (why !== null || run.kind !== "ended") return fail(why ?? "");
    const types = readTypes(run.stdout);
    return typeof types === "string" ? fail(types) : types;
  }

  private hasSync(): boolean {
    return (this.last?.settings.syncLine ?? 0) > 0;
  }

  private headerKey(name: string) {
    return this.data?.keys.find((k) => k.name === name) ?? null;
  }

  // A question about the tree's interface, asked once: the field that sent it sends it again as the dialog takes its
  // focus (and once more as the focus comes back), and each was a dialog of its own. While one is asked, the same request
  // again is dropped; once it is done, what it set is in the file, and the same value asks nothing.
  private asking = new Set<string>();
  private async confirmOnce(request: string, message: string, action: string): Promise<boolean> {
    if (this.asking.has(request)) return false;
    this.asking.add(request);
    try {
      return await this.confirm(message, action);
    } finally {
      this.asking.delete(request);
    }
  }

  // A tree input or output, by its questions; or a key of the tree's own blackboard: (its type, and an init if any). A
  // key that the nodes name and nothing declares becomes it, of the type it has: those are offered first
  private async addPort(section: "inputs" | "outputs" | "blackboard") {
    const data = this.data;
    if (!data) return this.refuse("this text is not a tree yet");
    const asker = this.asker();
    const [title, example, why] = {
      inputs: ["The tree's new input", "goal", "nothing in the tree writes it"],
      outputs: ["The tree's new output", "cmd", "the tree writes it"],
      blackboard: [
        "The tree's new blackboard key: a variable of the tree, kept between ticks",
        "wp",
        "not declared yet",
      ],
    }[section] as [string, string, string];
    const keys = declarable(data, section);
    const chosen =
      keys.length === 0
        ? ""
        : await asker.pick(title, [
            ...keys.map((k) => ({
              value: k.name,
              label: k.name,
              description: `${k.type ?? "type not known"}: ${why}`,
            })),
            { value: "", label: "a new key…", description: "its name is asked" },
          ]);
    if (chosen === undefined) return;
    const name =
      chosen ||
      (
        await asker.ask(section === "blackboard" ? title : `${title}: its name is its key's`, example, (v) =>
          declaredNameProblem(v.trim(), data.keys),
        )
      )?.trim();
    if (!name) return;
    const known = data.keys.find((k) => k.name === name)?.type ?? null;
    if (section === "blackboard") {
      const type = known ?? (await asker.pickType(`The type of key '${name}'`));
      if (!type) return;
      const init = (
        await this.askChecked("Its value at the start (init), as YAML; empty: the type's default", "0", (v) =>
          v.trim() === "" ? null : flowValueProblem(v.trim()),
        )
      )?.trim();
      if (init === undefined) return;
      const fields = `{ type: ${type}${init ? `, init: ${init}` : ""} }`;
      await this.edit((text) => addEntry(text, "blackboard", name, fields));
      return;
    }
    const got = await askPortFields(section, name, known, asker);
    if (!got) return;
    const sync = got.mode === "sync" && !this.hasSync() ? await askSync(asker) : null;
    if (sync === undefined) return;
    await this.edit((text) =>
      chain(text, [
        (t) => addEntry(t, section, name, got.fields),
        (t) => (sync ? setTreeSetting(t, "sync", sync[0], sync[1]) : { text: t }),
      ]),
    );
  }

  // The type of a key that is declared, chosen as a new one's is. An input's or output's is the tree's interface: asked
  // first, as a rename is
  private async keyType(name: string) {
    const key = this.headerKey(name);
    if (!key || key.origin === "implicit") return this.refuse(`'${name}' is no longer declared in this tree`);
    const section = key.origin;
    const type = await this.asker().pickType(`The type of key '${name}'`, key.type);
    if (!type || type === key.type) return;
    if (
      section !== "blackboard" &&
      !(await this.confirm(
        `'${name}' is one of this tree's ${section}: changing its type changes the tree's interface. ${NOT_FOLLOWED}`,
        "Change",
      ))
    )
      return;
    await this.edit((text) => setEntryField(text, section, name, "type", type));
  }

  // What a blackboard key or a latest input holds until something writes it
  private async setInit(name: string, value: string | null) {
    const key = this.headerKey(name);
    if (!key || (key.origin !== "blackboard" && key.origin !== "inputs"))
      return this.refuse(`'${name}' is no longer a blackboard key or an input of this tree`);
    const section = key.origin;
    const mode = key.mode ?? "latest";
    if (section === "inputs" && mode !== "latest")
      return this.refuse(`init applies to latest inputs; ${name} is ${mode}`);
    await this.edit((text) => setEntryField(text, section, name, "init", value));
  }

  // An input's mode and queue from its panel
  private async setPort(name: string, field: PortField, value: string | null) {
    const key = this.headerKey(name);
    if (key?.origin !== "inputs") return this.refuse(`'${name}' is no longer one of the tree's inputs`);
    const mode = key.mode ?? "latest";
    if (field === "mode") {
      const to = value ?? "latest";
      if (!isInputMode(to)) return this.refuse(`'${to}' is not an input's mode: trigger, latest, sync or wake`);
      if (to === mode) return;
      const asker = this.asker();
      const queue = queued(to) && !key.queue ? await askQueue(name, asker) : null;
      if (queue === undefined) return;
      const sync = to === "sync" && !this.hasSync() ? await askSync(asker) : null;
      if (sync === undefined) return;
      await this.edit((text) =>
        chain(text, [
          (t) => setEntryText(t, "inputs", name, "mode", to),
          (t) =>
            queued(to)
              ? queue
                ? setEntryText(t, "inputs", name, "queue", queue)
                : { text: t }
              : setEntryText(t, "inputs", name, "queue", null),
          (t) => (to === "latest" ? { text: t } : setEntryText(t, "inputs", name, "init", null)),
          (t) => (sync ? setTreeSetting(t, "sync", sync[0], sync[1]) : dropStaleSync(t)),
        ]),
      );
      return;
    }
    if (!queued(mode)) return this.refuse(`a queue applies to trigger and wake inputs; ${name} is ${mode}`);
    const depth = field === "depth" ? value : (key.queue?.depth ?? null);
    const policy = field === "policy" ? value : (key.queue?.policy ?? null);
    if (depth === null) return this.refuse(`${name} is ${mode}, so it needs a queue depth`);
    const problem = depthProblem(depth);
    if (problem) return this.refuse(`queue depth: ${problem}`);
    if (policy !== null && policy !== "drop_oldest" && policy !== "drop_newest")
      return this.refuse(`'${policy}' is not a queue policy: drop_oldest or drop_newest`);
    await this.edit((text) => setEntryText(text, "inputs", name, "queue", queueText(depth, policy)));
  }

  // A key's role. A change to or from the tree's interface is asked first; the new section's fields by questions.
  private async changeRole(name: string, to: KeyOrigin) {
    const key = this.headerKey(name);
    if (!key) return this.refuse(`there is no key '${name}' any more`);
    const from = key.origin;
    if (from === to) return;
    const data = this.data!;
    if (to === "implicit" && !data.edges.some((e) => e.source === key.id || e.target === key.id))
      return this.refuse(
        `nothing connects to '${name}': as a key of this tree only, it would be gone (Delete removes it)`,
      );
    const iface = (o: KeyOrigin) => o === "inputs" || o === "outputs";
    if (iface(from) || iface(to)) {
      const ok = await this.confirmOnce(
        `role|${name}|${to}`,
        `'${name}' ${iface(from) ? `is one of this tree's ${from}` : `becomes one of this tree's ${to}`}: ` +
          `this changes the tree's interface. ${NOT_FOLLOWED}`,
        "Change",
      );
      if (!ok) return;
    }
    const asker = this.asker();
    let fields = "";
    let sync: [string, string] | null = null;
    if (to === "inputs" || to === "outputs") {
      const got = await askPortFields(to, name, key.type, asker, key.init);
      if (!got) return;
      fields = got.fields;
      if (got.mode === "sync" && !this.hasSync()) {
        const s = await askSync(asker);
        if (!s) return;
        sync = s;
      }
    } else if (to === "blackboard") {
      const type = key.type ?? (await asker.pickType(`The type of key '${name}'`));
      if (!type) return;
      fields = `{ type: ${type}${key.init !== null ? `, init: ${key.init}` : ""} }`;
    }
    await this.edit((text) =>
      chain(text, [
        (t) => moveEntry(t, name, from === "implicit" ? null : from, to === "implicit" ? null : to, fields),
        (t) => (sync ? setTreeSetting(t, "sync", sync[0], sync[1]) : dropStaleSync(t)),
      ]),
    );
  }

  // An input or output goes when asked, as a rename is; sync: with the last sync input
  private async removeKey(name: string) {
    const key = this.headerKey(name);
    if (key && (key.origin === "inputs" || key.origin === "outputs")) {
      const ok = await this.confirmOnce(
        `remove|${name}`,
        `'${name}' is one of this tree's ${key.origin}: removing it changes the tree's interface. ${NOT_FOLLOWED}`,
        "Remove",
      );
      if (!ok) return;
    }
    await this.edit((text) =>
      chain(text, [(t) => removeKey(t, name, this.keyParams(), this.resourcePorts()), dropStaleSync]),
    );
  }

  // The tree's tick: and sync:
  private async setTree(field: "tick" | "slop" | "exact", value: string | null) {
    const v = value?.trim() ?? null;
    if (field === "exact") {
      if (v !== null && v !== "true") return this.refuse("sync exact is true or not written");
      await this.edit((text) =>
        chain(text, [
          (t) => setTreeSetting(t, "sync", "exact", v),
          (t) => (v === null ? { text: t } : setTreeSetting(t, "sync", "slop", null)),
        ]),
      );
      return;
    }
    const problem = v === null ? null : durationProblem(v);
    if (problem) return this.refuse(`${field === "tick" ? "tick period" : "sync slop"}: ${problem}`);
    if (field === "tick") return void this.edit((text) => setTreeSetting(text, "tick", "period", v));
    await this.edit((text) =>
      chain(text, [
        (t) => setTreeSetting(t, "sync", "slop", v),
        (t) => (v === null ? { text: t } : setTreeSetting(t, "sync", "exact", null)),
      ]),
    );
  }

  private async renameKey(from: string, to: string) {
    const data = this.data;
    const key = data?.keys.find((k) => k.name === from);
    if (!data || !key) return this.refuse(`there is no key '${from}' any more`);
    const problem = renameProblem(to, data.keys, from);
    if (problem) return this.refuse(problem);
    if (from === to) return;
    if (key.origin === "inputs" || key.origin === "outputs") {
      const ok = await this.confirmOnce(
        `rename|${from}|${to}`,
        `'${from}' is one of this tree's ${key.origin}: renaming it changes the tree's interface. ` +
          "The trees and graphs that connect to it are not changed; fw check will show where they no longer fit.",
        "Rename",
      );
      if (!ok) return;
    }
    const done = await this.edit((text) => renameKey(text, from, to, this.keyParams(), this.resourcePorts()));
    if (done) this.moveLayoutEntry(`key:${from}`, `key:${to}`);
  }

  // ---- The layout file (CanvasSession keeps it) ----

  protected positionsNow(): Positions {
    const out: Positions = {};
    const d = this.data;
    if (!d) return out;
    for (const n of [...d.cards, ...d.keys, ...d.resources]) {
      const id = layoutIdOf(n.id, this.nameOf);
      if (id !== null) out[id] = { x: n.x, y: n.y };
    }
    return out;
  }

  protected edgesNow() {
    return this.data?.edges ?? [];
  }

  protected override layoutId(id: string): string | null {
    return layoutIdOf(id, this.nameOf);
  }

  private moveLayoutEntry(from: string, to: string) {
    const at = this.layout[from] ?? this.positionsNow()[from];
    if (!at) return;
    this.layout[to] = at; // the old one stays until the tree is saved, for an undo
    this.keepLayout();
    this.reparse();
  }

  // A node from the palette, with its name written
  async add(kind: string, parent: number[] | null, index: number) {
    const tree = this.last;
    if (tree && tree.nodes.some((n) => n.name === null))
      return this.post({
        type: "editResult",
        error: "fw check has not named this tree's nodes yet, so a new name could clash; try again in a moment",
      });
    const name = freeName(kind, takenNames(tree));
    const extra: [string, string][] = [];
    if (kind === "SubTree") {
      const file = await this.pickSubtree();
      if (!file) return;
      extra.push(["tree", file]);
    }
    await this.edit((text) =>
      insertNode(text, parent, index, newNodeText(kind, name, extra), treeClasses(this.manifest)),
    );
  }

  private async pickSubtree(): Promise<string | undefined> {
    const root = projectRoot(this.doc.uri.fsPath);
    const graphs = path.join(root, "graphs");
    const found = await vscode.workspace.findFiles(
      new vscode.RelativePattern(vscode.Uri.file(graphs), "**/*.tree.yaml"),
    );
    // Then the installed packages' trees, by pkg://, once the setup script's environment is known
    const script = this.editor.setupScript(this.doc.uri);
    const env = await this.env();
    const installed =
      typeof env === "string"
        ? []
        : listInstalledTrees(amentPrefixes(env, script === null ? "" : path.dirname(script)), readPackageName(root));
    const choices = [
      ...found
        .map((u) => path.relative(graphs, u.fsPath).split(path.sep).join("/"))
        .filter((r) => r !== this.rel)
        .sort(),
      ...installed,
    ];
    if (choices.length === 0) {
      this.tell("There is no other tree file under graphs/, or in an installed package, for a SubTree to run.");
      return undefined;
    }
    return this.pickTree(choices);
  }

  // ---- What runs ----

  get bound(): { graph: string; instance: string } | null {
    return this.binding;
  }

  // The tab's title names the instance it shows
  private get title(): string {
    const file = path.basename(this.doc.uri.fsPath) + (this.isRecorded ? " (recorded)" : "");
    if (this.replay) return `${file} — replay ${this.replay.instance}`;
    return this.binding ? `${file} — ${this.binding.instance}` : file;
  }

  private boundGraph(): GraphSession | undefined {
    const b = this.binding;
    return b ? this.editor.graphSessions.find((s) => s.doc.uri.fsPath === b.graph) : undefined;
  }

  // The instances of the open graphs that run this file; the bound one stays listed when it is no longer there
  bindingOptions(): BindingOption[] {
    const rel = this.rel;
    const out: BindingOption[] = [];
    for (const s of this.editor.graphSessions)
      for (const i of s.treeInstances)
        if (i.tree === rel)
          out.push({
            graph: s.doc.uri.fsPath,
            instance: i.instance,
            label: `${path.basename(s.doc.uri.fsPath)} · ${i.instance}`,
            missing: false,
          });
    const b = this.binding;
    if (b && !out.some((o) => o.graph === b.graph && o.instance === b.instance))
      out.push({
        graph: b.graph,
        instance: b.instance,
        label: `${path.basename(b.graph)} · ${b.instance} (no longer in the graph)`,
        missing: true,
      });
    return [...out, ...this.replayOptions()];
  }

  private bindingMessage(): ToTreeWebview {
    const options = this.bindingOptions();
    const b = this.binding;
    const r = this.replay;
    const at = r
      ? options.findIndex((o) => o.replay === r.handle.id && o.block === r.block && o.instance === r.instance)
      : b
        ? options.findIndex((o) => !o.replay && o.graph === b.graph && o.instance === b.instance)
        : -1;
    return { type: "binding", options, current: at < 0 ? null : at };
  }

  private get bindingMissing(): boolean {
    return this.bindingOptions().some((o) => o.missing);
  }

  // Bound: the marks are the bound graph's, load-time checks included; else this file's own check
  private problemsMessage(): ToTreeWebview {
    const rel = this.rel;
    const graph = this.bindingMissing || rel === null ? null : (this.boundGraph()?.treeProblems(rel) ?? null);
    return { type: "problems", problems: graph ?? this.problems };
  }

  bind(to: BindTarget | null) {
    if (to?.replay && to.block) {
      const h = this.replays?.link.replay(to.replay);
      if (h) this.bindReplay(h, to.block, to.instance, {});
      return;
    }
    if (this.replay) {
      this.unbindReplay();
      if (!to) {
        for (const p of this.panels) p.title = this.title;
        this.post(this.bindingMessage());
        this.post(this.problemsMessage());
        this.postLive();
        this.post(this.replayMessage());
        return;
      }
      this.post(this.replayMessage());
    }
    const same = to && this.binding && to.graph === this.binding.graph && to.instance === this.binding.instance;
    if (same || (!to && !this.binding)) return;
    this.binding = to;
    this.liveNow = this.liveBefore = null;
    const block = to ? beforeFirst(to.instance, "/") : undefined;
    // What its box sent last, if it runs: no waiting a second for the next
    for (const sample of this.boundGraph()?.liveBoxes ?? [])
      if (sample.stats.trees.some((t) => t.block === block)) this.liveNow = sample;
    for (const p of this.panels) p.title = this.title;
    if (this.installed) this.reparse(); // its ports and SubTrees are as the graph's check read them
    this.post(this.bindingMessage());
    this.post(this.problemsMessage());
    this.postLive();
    this.post(this.fileKeyTapsMessage());
  }

  // The bound graph checked, changed, or closed: the instances and its marks may be others now. Closed, what it sent
  // goes: opened again, it would show as if it still ran
  graphChanged() {
    if (this.binding && !this.boundGraph()) this.liveNow = this.liveBefore = null;
    if (this.installed) this.reparse();
    this.post(this.fileKeyTapsMessage());
    this.post(this.bindingMessage());
    this.post(this.problemsMessage());
    this.postLive();
  }

  liveSample(graph: GraphSession, sample: LiveSample) {
    if (!this.binding || graph.doc.uri.fsPath !== this.binding.graph) return;
    const block = beforeFirst(this.binding.instance, "/");
    if (!sample.stats.trees.some((t) => t.block === block)) return;
    this.liveBefore = this.liveNow?.pid === sample.pid ? this.liveNow : null;
    this.liveNow = sample;
    this.postLive();
  }

  // Its box ended, or the agent went away: nothing is shown that no longer runs
  liveGone(graph: GraphSession, pid: number) {
    if (!this.binding || graph.doc.uri.fsPath !== this.binding.graph || this.liveNow?.pid !== pid) return;
    this.liveNow = this.liveBefore = null;
    this.postLive();
  }

  tapsChanged(graph: GraphSession) {
    if (this.binding && graph.doc.uri.fsPath === this.binding.graph) this.postLive();
  }

  // The bound block as the graph's taps: write it: slam__tracking runs inside instance slam as slam/tracking
  private get tapBlock(): string | null {
    if (!this.binding || this.replay) return null;
    return beforeFirst(this.binding.instance, "/").split("__").join("/");
  }

  // The key taps written in the bound graph, of the bound block: every run has them
  private fileKeyTapsMessage(): ToTreeWebview {
    const block = this.tapBlock;
    const graph = this.boundGraph();
    if (block === null || !graph || this.bindingMissing) return { type: "fileKeyTaps", taps: null };
    const prefix = `${block}/`;
    return {
      type: "fileKeyTaps",
      taps: graph.fileTaps
        .filter((t) => t.kind === "key" && t.ref.startsWith(prefix))
        .map((t) => ({ slot: t.ref.slice(prefix.length), record: t.record, publish: t.publish })),
    };
  }

  private async fileKeyTap(slot: string, which: TapSwitch, on: boolean) {
    const block = this.tapBlock;
    const graph = this.boundGraph();
    if (block === null || !graph) this.refuse("Bind this tab to a graph that runs it to write its taps there");
    else await graph.setFileTap("key", `${block}/${slot}`, which, on);
    this.post(this.fileKeyTapsMessage());
  }

  liveView(): TreeLive | null {
    if (this.replay) return this.replayShown;
    const rel = this.rel;
    const graph = this.boundGraph();
    if (!this.binding || !this.liveNow || !graph || rel === null || this.bindingMissing) return null;
    const sha = crypto.createHash("sha256").update(this.doc.getText(), "utf8").digest("hex");
    return treeLive(
      this.liveNow,
      this.liveBefore,
      this.binding.instance,
      rel,
      sha,
      graph.tapsRefused.filter((r) => r.pid === this.liveNow!.pid),
    );
  }

  private postLive() {
    this.post({ type: "live", live: this.liveView() });
  }

  // A key's tap: asked through the graph's session, which keeps the refusals
  private async tap(slot: string, which: TapSwitch, record: boolean, publish: boolean) {
    const live = this.liveView();
    const graph = this.boundGraph();
    if (!live || !graph) return this.post({ type: "tapDone", slot, ok: false });
    const r = await graph.tap({
      pid: live.pid,
      kind: "key",
      target: keyTapTarget(live.block, slot),
      which,
      record,
      publish,
    });
    if (r.error) this.refuse(r.error);
    this.post({ type: "tapDone", slot, ok: r.ok });
  }

  // ---- A replay ----

  get isRecorded(): boolean {
    return this.doc.uri.scheme === REPLAY_SCHEME;
  }

  get readOnly(): boolean {
    return this.replay !== null || this.isRecorded || this.installed;
  }

  get installed(): boolean {
    return isInstalledTree(this.rel);
  }

  get replayBound(): { replay: string; block: string; instance: string } | null {
    const r = this.replay;
    return r ? { replay: r.handle.id, block: r.block, instance: r.instance } : null;
  }

  // The replays' blocks that ran this file; one that cannot be matched to this text is listed, not chosen
  private replayOptions(): BindingOption[] {
    const rel = this.rel;
    const link = this.replays?.link;
    if (!link || rel === null) return [];
    const out: BindingOption[] = [];
    for (const h of link.replays())
      for (const b of h.blocks())
        if (b.tree === rel) {
          const why = this.unmatched(h, b.id, rel);
          out.push({
            graph: "",
            instance: b.block,
            replay: h.id,
            block: b.id,
            label: `${replayLabel(h)} · ${b.id}`,
            missing: false,
            disabled: why && why !== "pending" && !why.canOpen ? why.message : undefined,
          });
        }
    const r = this.replay;
    if (r && !out.some((o) => o.replay === r.handle.id && o.block === r.block && o.instance === r.instance))
      out.push({
        graph: "",
        instance: r.instance,
        replay: r.handle.id,
        block: r.block,
        label: `${replayLabel(r.handle)} · ${r.block} · ${r.instance}`,
        missing: false,
      });
    return out;
  }

  // Why the recording's tree is not this text: null when it is; "pending" while the recording's files are read
  private unmatched(
    h: ReplayHandle,
    block: string,
    rel: string,
  ): { message: string; canOpen: boolean } | "pending" | null {
    if (this.isRecorded) return null;
    const recorded = this.replays!.link.recordedTree(h, rel);
    if (recorded === undefined) return "pending";
    const mine = sha256(this.doc.getText());
    if (recorded !== null)
      return sha256(recorded) === mine
        ? null
        : { message: "The tree file recorded differs from this one, so the replay is not shown on it", canOpen: true };
    const b = h.blocks().find((x) => x.id === block);
    if (b && b.tree === rel && b.tree_sha256 === mine) return null;
    return {
      message:
        "The recording does not hold this tree file, and this file is not the one it ran: nothing is matched by name",
      canOpen: false,
    };
  }

  bindReplay(h: ReplayHandle, block: string, instance: string, aliases: Record<string, string>) {
    this.unbindReplay();
    this.binding = null;
    this.liveNow = this.liveBefore = null;
    const subs = [
      h.onCursor(() => void this.refreshReplay()),
      h.onPlaying(() => this.post(this.replayMessage())),
      h.onDidClose(() => {
        if (this.replay?.handle === h) this.bind(null);
      }),
    ];
    this.replay = { handle: h, block, instance, aliases, subs };
    for (const p of this.panels) p.title = this.title;
    this.post(this.bindingMessage());
    this.post(this.problemsMessage());
    this.post(this.replayMessage());
    void this.refreshReplay();
  }

  private unbindReplay() {
    for (const d of this.replay?.subs ?? []) d.dispose();
    this.replay = null;
    this.replayShown = null;
  }

  // The viewer's replays changed: a closed one goes (its onDidClose too), and the list is another
  replaysChanged() {
    const r = this.replay;
    if (r && !this.replays?.link.replay(r.handle.id)) return this.bind(null);
    this.post(this.bindingMessage());
    if (r) void this.refreshReplay();
  }

  // The state at the cursor and the keys' last recorded values
  private async refreshReplay() {
    const r = this.replay;
    const rel = this.rel;
    if (!r || rel === null) return;
    const seq = ++this.replaySeq;
    const b = r.handle.blocks().find((x) => x.id === r.block);
    const state = r.handle.treeState(r.block);
    let shown: TreeLive | null = null;
    if (b && state && this.unmatched(r.handle, r.block, rel) === null) {
      const topics = new Set(r.handle.topics());
      const keys: Record<string, ReplayKeyValue & { slot: string; type: string }> = {};
      await Promise.all(
        (this.last?.data.keys ?? []).map(async (k) => {
          const slot = keySlot(r.instance, k.name, r.aliases);
          const topic = keyTopic(b.box, b.block, slot);
          if (!topics.has(topic)) {
            keys[k.name] = { recorded: false, slot, type: k.type ?? "" };
            return;
          }
          const m = await r.handle.readChannel(topic).catch(() => undefined);
          keys[k.name] = { recorded: true, stamp: m?.logTime, value: m?.value, slot, type: k.type ?? "" };
        }),
      );
      shown = replayLive(state, r.instance, keys);
    }
    if (seq !== this.replaySeq || this.replay !== r) return;
    this.replayShown = shown;
    this.postLive();
    this.post(this.replayMessage());
  }

  private replayMessage(): ToTreeWebview {
    const r = this.replay;
    const rel = this.rel;
    if (!r || rel === null) return { type: "replay", bar: null, readOnly: this.readOnly };
    const h = r.handle;
    const b = h.blocks().find((x) => x.id === r.block);
    const st = this.replayShown?.replay;
    const why = this.unmatched(h, r.block, rel);
    const play = h.playing();
    const parts = [`+${(Number(h.cursor() - h.start) / 1e9).toFixed(3)} s`];
    if (st) parts.push(`tick ${st.tick}`, `activate ${st.segment} of ${st.segments}`);
    if (st?.rootSince) parts.push(`root RUNNING since tick ${st.rootSince}`);
    const bar: ReplayBar = {
      label: `${replayName(h)} · ${r.block}`,
      time: parts.join(" · "),
      playing: play.playing,
      speed: play.speed,
      rootOff: b?.completions === 0 ? "No root completion recorded" : null,
      mismatch: why === "pending" ? null : why,
    };
    return { type: "replay", bar, readOnly: this.readOnly };
  }

  private async replayOp(op: ReplayOp) {
    const r = this.replay;
    if (!r) return;
    const h = r.handle;
    switch (op.op) {
      case "step":
        h.step(r.block, op.dir);
        break;
      case "root":
        h.nextCompletion(r.block, op.dir);
        break;
      case "change": {
        const name = this.nameOf(op.node);
        const state = h.treeState(r.block);
        const i = name && state ? nodeIndex(state, r.instance, name) : -1;
        const t = i >= 0 ? h.nextChange(r.block, i, undefined, op.dir) : undefined;
        if (t !== undefined) h.setCursor(t);
        break;
      }
      case "play":
        h.play(op.speed);
        break;
      case "pause":
        h.pause();
        break;
      case "openRecorded": {
        const rel = this.rel;
        if (rel !== null && this.replays)
          await this.replays.open(h, r.block, r.instance, rel, r.aliases, this.doc.uri.fsPath, true);
        break;
      }
    }
  }

  // A SubTree's interface keys are the parent's keys they are remapped to (x: "{goal}"), in what runs (SubTree
  // aliases): as the file writes them, so without waiting for fw check
  private subtreeAliases(node: TreeNodeView): Record<string, string> {
    const r = this.replay!;
    const out: Record<string, string> = {};
    for (const { key, text } of node.settings) {
      const m = /^(["']?)\{\s*([^{}\s]+)\s*\}\1$/.exec(text.trim());
      if (m) out[key] = keySlot(r.instance, m[2]!, r.aliases); // the group is not optional
    }
    return out;
  }

  // Opens the Symbol Editor defaulted to the chosen BT leaf kind (bt_action / bt_stateful / bt_condition).
  // Built when asked: once the manifest has it, it shows in the tree palette.
  private async newBlock() {
    const kind = await this.pickLeafKind();
    if (!kind) return;
    const root = projectRoot(this.doc.uri.fsPath);
    const specSession = this.editor.specEditor?.openNewBlock(root, {
      initialKind: kind,
      title: `New ${kind}`,
      viewColumn: this.besideColumn(),
      onError: (error) => this.post({ type: "editResult", error }),
      onBuilt: async (spec) => {
        const name = typeof spec.name === "string" ? spec.name : "";
        if (!name) return;
        void this.loadProject();
        if (await waitFor(() => this.manifest?.blocks.has(name) ?? false)) {
          this.tell(`${name} is built: drag it from the palette into the tree.`);
        } else {
          this.tell(`${name}'s package is built, but its manifest has no ${name}: see Output (fw build).`);
        }
      },
    });
    if (specSession) {
      specSession.confirmBuild = (m, actions) => this.confirmBuild(m, actions);
      specSession.build = (r, w, e, signal) => this.build(r, w, e, signal);
      specSession.tell = (m) => this.tell(m);
      specSession.openFile = async (f) => {
        await this.openFile(f);
      };
    }
  }

  // A SubTree's file: the project's, under graphs/; an installed package's (pkg://), where it is installed. An installed
  // tree names its SubTrees as its project did (relative to graphs/): they are its package's (tree_file.cpp)
  private subtreeRel(tree: string): string {
    const mine = this.rel;
    if (!isInstalledTree(mine) || tree.startsWith("pkg://")) return tree;
    const pkg = beforeFirst(mine!.slice("pkg://".length), "/");
    return `pkg://${pkg}/${tree.startsWith("trees/") ? tree.slice("trees/".length) : tree}`;
  }

  private subtreeFile(written: string): string | null {
    const mine = this.rel;
    const tree = this.subtreeRel(written);
    if (!tree.startsWith("pkg://")) return path.join(projectRoot(this.doc.uri.fsPath), "graphs", tree);
    // This tree's own package: the folder it is in (share/<pkg>/trees/), whatever the prefixes
    if (isInstalledTree(mine)) {
      const [pkg, ...rest] = mine!.slice("pkg://".length).split("/");
      const [want, ...wantRest] = tree.slice("pkg://".length).split("/");
      if (want === pkg)
        return path.join(
          path.resolve(path.dirname(this.doc.uri.fsPath), ...rest.slice(1).map(() => "..")),
          ...wantRest,
        );
    }
    const graph = this.boundGraph() ?? this.editor.graphSessions[0];
    return graph?.installedTreeFile(tree) ?? null;
  }

  async open(nodePath: number[]) {
    const node = this.last?.nodes.find((n) => n.id === nodePath.join("."));
    if (!node) return;
    if (node.cls === "subtree") {
      if (!node.tree) return this.tell("This SubTree names no tree file (tree: <file>).");
      // Bound to a replay, so is the SubTree's tab
      const r = this.replay;
      if (r && this.replays) {
        if (!node.name) return this.tell("fw check has not named this SubTree yet; try again in a moment.");
        return this.replays.open(
          r.handle,
          r.block,
          `${r.instance}/${node.name}`,
          this.subtreeRel(node.tree),
          this.subtreeAliases(node),
          this.doc.uri.fsPath,
          false,
        );
      }
      const file = this.subtreeFile(node.tree);
      if (!file || !fs.existsSync(file)) return this.tell(`Tree file not found: ${file ?? node.tree}`);
      await vscode.commands.executeCommand("vscode.openWith", vscode.Uri.file(file), TREE_VIEW_TYPE);
      // Bound here, so is the SubTree's tab: to this instance's SubTree
      if (this.binding && node.name)
        this.editor.trees
          ?.session(vscode.Uri.file(file))
          ?.bind({ graph: this.binding.graph, instance: `${this.binding.instance}/${node.name}` });
      return;
    }
    if (node.builtin) return;
    const block = this.manifest?.blocks.get(node.kind);
    if (!block?.source?.file)
      return this.tell(`No source location is available for ${node.kind}; build the package and refresh its manifest.`);
    const file = await this.editor.sourceFile(this.doc.uri.fsPath, block.source.file, block.package);
    if (!fs.existsSync(file)) return this.tell(`Source file not found in this workspace: ${file}`);
    const doc = await vscode.workspace.openTextDocument(vscode.Uri.file(file));
    const shown = await vscode.window.showTextDocument(doc, { viewColumn: this.besideColumn() });
    if (block.source.line > 0) {
      const at = new vscode.Position(Math.min(block.source.line, doc.lineCount) - 1, 0);
      shown.selection = new vscode.Selection(at, at);
      shown.revealRange(new vscode.Range(at, at), vscode.TextEditorRevealType.InCenter);
    }
  }
}

export class TreeEditor implements vscode.CustomTextEditorProvider {
  private sessions = new Map<string, TreeSession>();
  // The fw viewer's replays, and the recorded tree files shown read-only
  readonly viewer: ViewerLink;
  private recorded = new RecordedTrees();
  private replays: ReplayContext;
  tell = (message: string): void => void vscode.window.showInformationMessage(message);

  constructor(
    private context: vscode.ExtensionContext,
    private editor: GraphEditor,
  ) {
    this.viewer = new ViewerLink((m) => editor.log.appendLine(m));
    this.replays = { link: this.viewer, recorded: this.recorded, open: (...a) => this.openReplayTree(...a) };
    context.subscriptions.push(
      this.viewer,
      this.viewer.onDidChange(() => {
        for (const s of this.sessions.values()) s.replaysChanged();
      }),
      vscode.workspace.registerTextDocumentContentProvider(REPLAY_SCHEME, this.recorded),
      // From the viewer's panel: a block's tree, following that replay
      vscode.commands.registerCommand("fw.tree.openReplay", async (args?: { replay?: string; block?: string }) => {
        const h = args?.replay ? this.viewer.replay(args.replay) : undefined;
        const b = h?.blocks().find((x) => x.id === args?.block);
        if (!h || !b) return this.tell("That replay is no longer open.");
        if (!b.tree) return this.tell(`${b.id} recorded no tree file name.`);
        await this.openReplayTree(h, b.id, b.block, b.tree, {}, replayFile(h), false);
      }),
      vscode.workspace.onDidChangeTextDocument((e) => this.sessions.get(e.document.uri.toString())?.documentChanged()),
      vscode.workspace.onDidChangeConfiguration((e) => {
        if (e.affectsConfiguration("fw.setupScript")) for (const s of this.sessions.values()) s.setupChanged();
      }),
      {
        dispose: () => {
          for (const s of this.sessions.values()) s.dispose();
        },
      },
    );
  }

  session(uri: vscode.Uri): TreeSession | undefined {
    return this.sessions.get(uri.toString());
  }

  sessionsNow(): TreeSession[] {
    return [...this.sessions.values()];
  }

  // A tree file bound to a replay: the project's file (from: a file in the project, whose project it
  // is), or the recorded one read-only when asked for or when the project has none
  private async openReplayTree(
    h: ReplayHandle,
    block: string,
    instance: string,
    rel: string,
    aliases: Record<string, string>,
    from: string,
    recorded: boolean,
  ) {
    const file = isInstalledTree(rel) ? await this.installedFile(h, rel) : path.join(projectRoot(from), "graphs", rel);
    let uri = vscode.Uri.file(file);
    if (recorded || !fs.existsSync(file)) {
      const text = (await this.viewer.recordedTrees(h)).get(rel);
      if (text === undefined)
        return this.tell(
          `${rel} is neither ${isInstalledTree(rel) ? "installed" : "in this project"} nor in the recording.`,
        );
      uri = this.recorded.uri(file, h.id);
      this.recorded.put(uri, text);
    }
    await vscode.commands.executeCommand("vscode.openWith", uri, TREE_VIEW_TYPE);
    this.session(uri)?.bindReplay(h, block, instance, aliases);
  }

  // Where a replay's installed tree (pkg://<pkg>/<rel>) is, with the environment of the project it ran in. Not
  // installed here: the place it would have in the project's install/, so that a recorded copy keeps its pkg:// name
  private async installedFile(h: ReplayHandle, rel: string): Promise<string> {
    const project = projectRoot(replayFile(h));
    const script = this.editor.setupScript(vscode.Uri.file(path.join(project, "package.xml")));
    const env = script === null ? null : await this.editor.env.get(script);
    const [pkg = "", ...rest] = rel.slice("pkg://".length).split("/");
    return (
      installedTreePath(amentPrefixes(env?.env ?? undefined), rel) ??
      path.join(project, "install", "share", pkg, "trees", ...rest)
    );
  }

  // From the graphs' sessions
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
      session = new TreeSession(doc, this.editor, this.replays);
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
    const testing = inTestReach(this.context);
    return `<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta http-equiv="Content-Security-Policy" content="${csp}">
<link rel="stylesheet" href="${file("tree.css")}">
</head>
<body${testing ? " data-probe" : ""}>
<div id="root"><p id="page-loading">Loading the tree… If this stays, close the tab and open it again.</p></div>
<script nonce="${nonce}" src="${file("tree.js")}"></script>
</body>
</html>`;
  }
}
