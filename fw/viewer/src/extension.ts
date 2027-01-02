// fw recording viewer: a read-only editor of .mcap files, the "fw recordings" view, and the API that
// other extensions replay through
import * as fs from "node:fs";
import * as path from "node:path";
import * as vscode from "vscode";
import { recordingName } from "../../shared/recording";
import { API_VERSION, type ReplayHandle, type ViewerApi } from "./api";
import { AgentStream } from "./core/agent_stream";
import { LiveSession, MB } from "./core/live";
import { emulateLink } from "./link";
import { ReplayPanel } from "./panel";
import { type Item, RecordingsView } from "./recordings_view";

const panels = new Set<ReplayPanel>();
const changed = new vscode.EventEmitter<void>();

function handle(p: ReplayPanel): ReplayHandle | undefined {
  const r = p.replay;
  if (!r) return undefined;
  const block = (id: string) => r.block(id);
  const go = (t: bigint | undefined) => {
    if (t === undefined) return false;
    r.setCursor(t);
    return true;
  };
  return {
    id: p.id,
    files: p.paths,
    get start() {
      return r.start;
    },
    get end() {
      return r.end;
    },
    live: !!p.live,
    graph: p.live?.graph,
    cursor: () => r.cursor,
    setCursor: (t) => r.setCursor(t),
    onCursor: (l) => r.onCursor(l),
    blocks: () =>
      r.blocks.map((b) => {
        const s = b.bt.stateAt(undefined);
        return {
          id: b.id,
          box: b.bt.box,
          block: b.bt.block,
          file: b.file.path,
          tree: s.tree,
          tree_sha256: s.tree_sha256,
          completions: b.bt.completions.length,
        };
      }),
    treeState: (id, t) => block(id)?.bt.stateAt(t ?? r.cursor),
    nextChange: (id, node, t, dir) => block(id)?.bt.nextChange(node, t ?? r.cursor, dir ?? 1),
    step: (id, dir) => go(r.stepFrom(id, dir)),
    nextCompletion: (id, dir) => go(r.completionFrom(id, dir)),
    play: (speed) => p.play(speed),
    pause: () => p.pause(),
    playing: () => p.playState,
    onPlaying: (l) => p.onPlaying(l),
    topics: () => [...new Set(r.channels().map((c) => c.info.topic))],
    onDidClose: p.onDidClose,
    readChannel: (topic, t) => r.readChannel(topic, t ?? r.cursor),
    openPanel: (kind, topic, field) => {
      const id = p.panels?.add(kind, topic, field);
      if (id) p.reveal();
      return id;
    },
    attachments: async () => {
      const out = [];
      for (const f of r.files)
        for (const a of f.attachments) {
          const data = await f.attachment(a.name);
          if (data) out.push({ file: f.path, name: a.name, mediaType: a.mediaType, data });
        }
      return out;
    },
  };
}

let log: vscode.OutputChannel | undefined; // what went wrong in a page

// The fw editor shows a block's tree, by its command fw.tree.openReplay; nothing of it is imported here
const editorThere = () => vscode.extensions.getExtension("fw.fw-graph-editor") !== undefined;

function track(p: ReplayPanel, context: vscode.ExtensionContext) {
  p.canOpenTree = editorThere();
  p.layoutStore = context.workspaceState;
  p.log = log;
  panels.add(p);
  p.onDidChangeBlocks(() => changed.fire());
  void p.ready.then(() => changed.fire());
}

function untrack(p: ReplayPanel) {
  if (panels.delete(p)) changed.fire();
}

function openPanel(context: vscode.ExtensionContext, files: string[], title: string): ReplayPanel {
  const panel = vscode.window.createWebviewPanel("fw.replay", title, vscode.ViewColumn.Active, {
    retainContextWhenHidden: true,
  });
  const p: ReplayPanel = new ReplayPanel(panel, context.extensionUri, files, () => untrack(p));
  track(p, context);
  return p;
}

// The recordings of a session folder: its .mcap and .mcap.partial files, by name
function sessionFiles(dir: string): string[] {
  return fs
    .readdirSync(dir)
    .filter((n) => n.endsWith(".mcap") || n.endsWith(".mcap.partial"))
    .sort()
    .map((n) => path.join(dir, n));
}

class McapEditor implements vscode.CustomReadonlyEditorProvider {
  constructor(private readonly context: vscode.ExtensionContext) {}
  openCustomDocument(uri: vscode.Uri): vscode.CustomDocument {
    return { uri, dispose: () => {} };
  }
  resolveCustomEditor(document: vscode.CustomDocument, panel: vscode.WebviewPanel): void {
    const p: ReplayPanel = new ReplayPanel(panel, this.context.extensionUri, [document.uri.fsPath], () => untrack(p));
    track(p, this.context);
  }
}

// A running graph's live window: one per graph, shown again when asked again
function openLive(context: vscode.ExtensionContext, stream: AgentStream, graph: string): ReplayPanel {
  const had = [...panels].find((p) => p.live?.graph === graph);
  if (had) {
    had.reveal();
    return had;
  }
  const cfg = vscode.workspace.getConfiguration("fw.viewer.live");
  const budgets = {
    channel: Math.max(1, cfg.get<number>("channelBudgetMB", 16)) * MB,
    total: Math.max(1, cfg.get<number>("totalBudgetMB", 256)) * MB,
  };
  const panel = vscode.window.createWebviewPanel(
    "fw.replay",
    `live · ${path.basename(graph)}`,
    vscode.ViewColumn.Active,
    { retainContextWhenHidden: true },
  );
  const session = new LiveSession(stream, graph, budgets);
  const p: ReplayPanel = new ReplayPanel(panel, context.extensionUri, [session.file.path], () => untrack(p), session);
  track(p, context);
  return p;
}

export interface TestHooks {
  panels(): ReplayPanel[];
  recordings: RecordingsView;
  stream: AgentStream;
  link: typeof emulateLink; // a slow link between host and page (test/suite/remote.bench.ts)
}

export function activate(context: vscode.ExtensionContext): ViewerApi & { __test: TestHooks } {
  const stream = new AgentStream();
  context.subscriptions.push((log = vscode.window.createOutputChannel("fw viewer")));
  context.subscriptions.push({ dispose: () => stream.close() });
  const view = new RecordingsView(stream);
  const tree = vscode.window.createTreeView("fw.recordings", { treeDataProvider: view, canSelectMany: true });
  context.subscriptions.push(
    vscode.window.registerCustomEditorProvider("fw.mcap", new McapEditor(context), {
      webviewOptions: { retainContextWhenHidden: true },
      supportsMultipleEditorsPerDocument: true,
    }),
    tree,
    tree.onDidCollapseElement((e) => e.element.kind === "live" && view.liveCollapsed()),
    tree.onDidChangeVisibility((e) => !e.visible && view.liveCollapsed()),
    vscode.commands.registerCommand("fw.viewer.refreshRecordings", () => view.refresh()),
    // The recordings' context menu; Delete takes what is selected with the item
    vscode.commands.registerCommand("fw.viewer.renameRecording", (item?: Item) => item && view.rename(item)),
    vscode.commands.registerCommand("fw.viewer.deleteRecording", (item?: Item, selected?: Item[]) =>
      view.delete(selected?.length ? selected : item ? [item] : []),
    ),
    vscode.commands.registerCommand("fw.viewer.pruneRecordings", (item?: Item) => view.prune(item)),
    vscode.commands.registerCommand("fw.viewer.noteRecording", (item?: Item) => item && view.note(item)),
    vscode.commands.registerCommand("fw.viewer.recoverRecording", (item?: Item) => item && view.recover(item)),
    vscode.commands.registerCommand("fw.viewer.revealRecording", (item?: Item) => {
      const p = item && RecordingsView.pathOf(item);
      if (p) void vscode.commands.executeCommand("revealFileInOS", vscode.Uri.file(p));
    }),
    vscode.commands.registerCommand("fw.viewer.copyRecordingPath", (item?: Item) => {
      const p = item && RecordingsView.pathOf(item);
      if (p) void vscode.env.clipboard.writeText(p);
    }),
    vscode.commands.registerCommand("fw.viewer.openLive", async (graph?: string) => {
      if (graph === undefined) {
        stream.want("command", true); // a moment to hear of the running graphs
        await new Promise((r) => setTimeout(r, stream.connected ? 0 : 500));
        const g = view.liveGraphs();
        stream.want("command", false);
        if (!g.length)
          return void vscode.window.showInformationMessage("fw viewer: no graph is running (or fw_agent is not)");
        const pick =
          g.length === 1
            ? g[0]
            : await vscode.window.showQuickPick(
                g.map((x) => ({ label: path.basename(x.graph), description: x.graph, x })),
              );
        if (!pick) return;
        graph = "x" in pick ? pick.x.graph : pick.graph;
      }
      const p = openLive(context, stream, graph);
      await p.ready;
      return p.id;
    }),
    vscode.commands.registerCommand("fw.viewer.openSession", (dir?: string | vscode.Uri) => {
      const d = typeof dir === "string" ? dir : dir?.fsPath;
      if (!d) return;
      const files = sessionFiles(d);
      if (!files.length) {
        void vscode.window.showInformationMessage(`fw viewer: no recordings in ${d}`);
        return;
      }
      openPanel(context, files, path.basename(d));
    }),
  );
  // The view follows out/: a launch adds a session, fw rec rm removes one
  const watcher = vscode.workspace.createFileSystemWatcher("**/out/**/*.{mcap,partial}");
  // A recording being written changes on every flush: its growing size is brought up to date every few seconds, not
  // at each change (each refresh lists every recording and reads every summary). A new or removed one shows at once.
  let pending: NodeJS.Timeout | undefined;
  let pendingAt = 0; // when the scheduled refresh runs
  const refreshIn = (ms: number) => {
    const at = Date.now() + ms;
    if (pending && pendingAt <= at) return; // one sooner is already coming
    if (pending) clearTimeout(pending);
    pendingAt = at;
    pending = setTimeout(() => {
      pending = undefined;
      view.refresh();
    }, ms);
  };
  const later = () => refreshIn(500);
  context.subscriptions.push(
    watcher,
    watcher.onDidCreate(later),
    watcher.onDidDelete(later),
    watcher.onDidChange(() => refreshIn(5000)),
    { dispose: () => pending && clearTimeout(pending) },
  );
  return {
    apiVersion: API_VERSION,
    openReplay: async (files) => {
      const p = openPanel(context, files, recordingName(files));
      await p.ready;
      return handle(p);
    },
    replays: () => [...panels].map(handle).filter((h): h is ReplayHandle => !!h),
    onDidChangeReplays: changed.event,
    __test: { panels: () => [...panels], recordings: view, stream, link: emulateLink },
  };
}

export function deactivate() {
  for (const p of panels) p.dispose();
}
