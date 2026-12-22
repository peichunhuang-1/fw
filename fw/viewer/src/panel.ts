// A replay shown in a webview: the custom editor of one .mcap, or a panel of a session's files
import * as path from "node:path";
import * as vscode from "vscode";
import type { LiveSession } from "./core/live";
import { Replay } from "./core/replay";
import { PanelHost } from "./panels";
import type { FromPage, StateView, ToPage } from "./protocol";
import { initView, stateViews } from "./views";
import { over } from "./link";

const SHOW_PROGRESS_MS = 300;
const LIVE_REFRESH_MS = 500; // a live window is read again at most this often
// ... and a refresh that took long waits this many times as long before the next: a large window costs at most a
// fifth of a core, however long its refreshes take
const LIVE_REFRESH_BACKOFF = 4;
let panels = 0;

export class ReplayPanel {
  readonly id = `replay-${++panels}`;
  readonly paths: string[];
  replay: Replay | undefined;
  rendered: { blocks: number; channels: number } | undefined; // what the page last drew (tests)
  readonly pageErrors: string[] = []; // what the page said went wrong in it (tests)
  log: vscode.OutputChannel | undefined;
  readonly ready: Promise<Replay | undefined>;
  #webview: vscode.Webview;
  #disposables: vscode.Disposable[] = [];
  #playing = false;
  #speed = 1;
  #timer: NodeJS.Timeout | undefined;
  #last = 0;
  #run = 0; // counted up when the cursor moves other than by playing on: the page starts its clock again there
  #ticking = false;
  #pageReady = false;
  #sent = false;
  #onDispose: () => void;
  readonly #playListeners = new Set<(p: { playing: boolean; speed: number }) => void>();
  readonly #closed = new vscode.EventEmitter<void>();
  readonly onDidClose = this.#closed.event;
  canOpenTree = false; // the fw editor is there to show a block's tree
  layoutStore: vscode.Memento | undefined; // this machine's layouts
  panels: PanelHost | undefined;
  #panel: vscode.WebviewPanel;
  readonly live: LiveSession | undefined; // a running graph's window, else recordings
  follow = true; // live: the cursor stays at the newest
  #dirty = false;
  #liveTimer: NodeJS.Timeout | undefined;
  #disposed = false;
  #refreshing = false;
  readonly #blocksChanged = new vscode.EventEmitter<void>();
  readonly onDidChangeBlocks = this.#blocksChanged.event; // live: blocks came or went

  constructor(
    panel: vscode.WebviewPanel,
    extensionUri: vscode.Uri,
    paths: string[],
    onDispose: () => void,
    live?: LiveSession,
  ) {
    this.live = live;
    this.paths = paths;
    this.#onDispose = onDispose;
    this.#webview = panel.webview;
    this.#panel = panel;
    panel.webview.options = { enableScripts: true, localResourceRoots: [vscode.Uri.joinPath(extensionUri, "dist")] };
    panel.webview.html = html(panel.webview, extensionUri);
    this.#disposables.push(
      panel.webview.onDidReceiveMessage((m: FromPage) => over("toHost", m, () => this.receive(m))),
      panel.onDidDispose(() => this.dispose()),
    );
    this.ready = this.#open();
  }

  async #open(): Promise<Replay | undefined> {
    if (this.live) return this.#openLive(this.live);
    const started = Date.now();
    let opened: Replay;
    try {
      opened = await Replay.open(this.paths, (p, done, total) => {
        if (Date.now() - started > SHOW_PROGRESS_MS && total > 0)
          this.#post({ op: "loading", text: `${path.basename(p)}: ${Math.floor((100 * done) / total)}%` });
      });
    } catch (e) {
      if (!this.#disposed) void vscode.window.showErrorMessage(`fw viewer: ${(e as Error).message}`);
      return undefined;
    }
    // Closed while it opened: dispose() found no replay to close, so its files are closed here, and nothing starts
    if (this.#disposed) {
      void opened.close();
      return undefined;
    }
    this.replay = opened;
    this.panels = new PanelHost(this.replay, this.paths, (m) => this.#sent && this.#post(m), this.layoutStore);
    await this.panels.load().catch((e) => console.error(`fw viewer: the layout: ${(e as Error).message}`));
    if (this.#disposed) return undefined; // dispose() closed the replay
    this.#disposables.push(
      this.replay.onCursor(() => {
        if (!this.#ticking) this.#run++;
        this.#sendCursor();
        this.panels?.cursor();
      }),
    );
    this.#sendInit();
    return this.replay;
  }

  async #openLive(live: LiveSession): Promise<Replay | undefined> {
    const r = await Replay.fromFiles([live.file]);
    if (this.#disposed) {
      // closed while it opened: no refresh is scheduled on a closed panel
      void r.close();
      return undefined;
    }
    this.replay = r;
    const watch = (topic: string) => void live.watchTopic(topic),
      release = (topic: string) => live.releaseTopic(topic);
    this.panels = new PanelHost(r, this.paths, (m) => this.#sent && this.#post(m), this.layoutStore, {
      graph: live.graph,
      watch,
      release,
    });
    await this.panels.load().catch((e) => console.error(`fw viewer: the layout: ${(e as Error).message}`));
    if (this.#disposed) return undefined; // dispose() closed the replay
    this.#disposables.push(
      r.onCursor(() => {
        if (!this.#ticking) this.#run++;
        this.#sendCursor();
        this.panels?.cursor();
      }),
    );
    const sub = live.onChange((what) => {
      if (what === "data") this.#dirty = true;
      else this.#sendLive();
    });
    this.#disposables.push({ dispose: () => sub.dispose() });
    this.#dirty = true; // what came while this was being made
    // A hidden tab is not refreshed (what comes is still kept): it is brought up to date when it shows again
    this.#disposables.push(
      this.#panel.onDidChangeViewState(() => {
        if (this.#panel.visible && this.#dirty && !this.#refreshing) this.#scheduleLive(0);
      }),
    );
    this.#scheduleLive(LIVE_REFRESH_MS);
    this.#sendInit();
    return r;
  }

  #scheduleLive(ms: number) {
    if (this.#liveTimer) clearTimeout(this.#liveTimer);
    this.#liveTimer = setTimeout(async () => {
      this.#liveTimer = undefined;
      const t0 = Date.now();
      this.#refreshing = true;
      try {
        await this.#refreshLive();
      } finally {
        this.#refreshing = false;
        if (!this.#disposed && !this.#liveTimer)
          this.#scheduleLive(Math.max(LIVE_REFRESH_MS, LIVE_REFRESH_BACKOFF * (Date.now() - t0)));
      }
    }, ms);
  }

  // The window again: the page's init, the cursor at the newest while following, the panels
  async #refreshLive() {
    const r = this.replay;
    if (!r || !this.#dirty || !this.#panel.visible) return;
    this.#dirty = false;
    const blocks = r.blocks.map((b) => b.id).join("\n");
    await r.refresh();
    if (this.follow) r.setCursor(r.end);
    // The page's init again (the window moved), not its panels': they keep what they were sent, and refreshed()
    // sends what changed (sending them all again sent each live curve whole, and every frame, at every refresh)
    if (this.#sent) {
      this.#sent = false;
      this.#sendInit(false);
    }
    this.panels?.refreshed();
    if (r.blocks.map((b) => b.id).join("\n") !== blocks) this.#blocksChanged.fire();
  }

  liveView(): Extract<ToPage, { op: "live" }>["live"] | undefined {
    const l = this.live;
    if (!l) return undefined;
    return {
      connected: l.connected,
      graph: l.graph,
      boxes: l.boxes().map((b) => ({ box: b.box, pid: b.pid })),
      tappables: l.tappables(),
      follow: this.follow,
      dropped: l.file.dropped,
      bytes: l.file.size,
    };
  }

  #sendLive() {
    const live = this.liveView();
    if (live && this.#sent) this.#post({ op: "live", live });
  }

  setFollow(on: boolean) {
    if (!this.live || this.follow === on) return;
    this.follow = on;
    if (on && this.replay) this.replay.setCursor(this.replay.end);
    this.#sendLive();
  }

  #post(m: ToPage) {
    over("toPage", m, () => void this.#webview.postMessage(m));
  }

  // panels: theirs too (a page that has none of them yet)
  #sendInit(panels = true) {
    const r = this.replay;
    if (!r || !this.#pageReady || this.#sent) return;
    this.#sent = true;
    const init = initView(r, this.paths);
    if (this.live) init.title = `live · ${path.basename(this.live.graph)}`;
    this.#post({ ...init, canOpenTree: this.canOpenTree });
    this.#sendCursor();
    this.#sendLive();
    if (panels) this.panels?.sendAll();
  }

  reveal() {
    this.#panel.reveal(undefined, true);
  }

  states(): StateView[] {
    return this.replay ? stateViews(this.replay) : [];
  }

  #sendCursor() {
    const r = this.replay;
    if (!r || !this.#sent) return;
    this.#post({
      op: "cursor",
      t: Number(r.cursor - r.start),
      playing: this.#playing,
      speed: this.#speed,
      run: this.#run,
      states: this.states(),
    });
  }

  // A message from the page (the tests send them too)
  receive(m: FromPage) {
    const r = this.replay;
    switch (m.op) {
      case "ready":
        this.#pageReady = true;
        this.#sent = false; // a page reloaded (hidden and shown again) needs everything again
        this.#sendInit();
        return;
      case "rendered":
        this.rendered = { blocks: m.blocks, channels: m.channels };
        return;
      case "pageError":
        this.pageErrors.push(m.message);
        this.log?.appendLine(
          `${new Date().toISOString()} ${this.paths.map((p) => path.basename(p)).join(", ")}: the page: ${m.message}\n${m.stack}`,
        );
        return;
    }
    if (!r || this.panels?.receive(m)) return;
    // Moved by hand: a live window stops following
    if (["seek", "step", "root", "play"].includes(m.op)) this.setFollow(false);
    switch (m.op) {
      case "watch":
        void this.live?.watch(m.pid, m.kind as never, m.name, m.on);
        break;
      case "follow":
        this.setFollow(m.on);
        break;
      case "seek":
        r.setCursor(r.start + BigInt(Math.round(m.t)));
        break;
      case "step": {
        const t = r.stepFrom(m.block, m.dir);
        if (t !== undefined) r.setCursor(t);
        break;
      }
      case "root": {
        const t = r.completionFrom(m.block, m.dir);
        if (t !== undefined) r.setCursor(t);
        break;
      }
      case "openTree":
        void vscode.commands.executeCommand("fw.tree.openReplay", { replay: this.id, block: m.block });
        break;
      case "play":
        this.play(m.speed);
        break;
      case "pause":
        this.pause();
        break;
    }
  }

  // Real time by the stamps, from the cursor; at the end it stops
  play(speed: number) {
    const r = this.replay;
    if (!r) return;
    this.#speed = Math.min(8, Math.max(0.25, speed));
    if (r.cursor >= r.end) r.setCursor(r.start);
    if (!this.#playing) {
      this.#playing = true;
      this.#last = Date.now();
      this.#timer = setInterval(() => {
        const now = Date.now();
        const dt = BigInt(Math.round((now - this.#last) * 1e6 * this.#speed));
        this.#last = now;
        this.#ticking = true;
        try {
          r.setCursor(r.cursor + dt);
        } finally {
          this.#ticking = false;
        }
        if (r.cursor >= r.end) this.pause();
      }, 40);
    }
    this.#run++;
    this.#sendCursor();
    this.#playChanged();
  }

  get playState(): { playing: boolean; speed: number } {
    return { playing: this.#playing, speed: this.#speed };
  }

  onPlaying(listener: (p: { playing: boolean; speed: number }) => void): vscode.Disposable {
    this.#playListeners.add(listener);
    return { dispose: () => this.#playListeners.delete(listener) };
  }

  #playChanged() {
    for (const l of this.#playListeners) l(this.playState);
  }

  pause() {
    if (this.#timer) clearInterval(this.#timer);
    this.#timer = undefined;
    const was = this.#playing;
    this.#playing = false;
    this.#sendCursor();
    if (was) this.#playChanged();
  }

  dispose() {
    this.pause();
    this.#disposed = true;
    if (this.#liveTimer) clearTimeout(this.#liveTimer);
    this.live?.dispose();
    this.#blocksChanged.dispose();
    for (const d of this.#disposables) d.dispose();
    this.#disposables = [];
    void this.replay?.close();
    this.#onDispose();
    this.#closed.fire();
    this.#closed.dispose();
  }
}

function html(webview: vscode.Webview, extensionUri: vscode.Uri): string {
  const nonce = Math.random().toString(36).slice(2) + Math.random().toString(36).slice(2);
  const js = webview.asWebviewUri(vscode.Uri.joinPath(extensionUri, "dist", "webview.js"));
  const css = webview.asWebviewUri(vscode.Uri.joinPath(extensionUri, "dist", "webview.css"));
  return `<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="UTF-8">
<meta http-equiv="Content-Security-Policy" content="default-src 'none'; style-src ${webview.cspSource} 'unsafe-inline'; script-src 'nonce-${nonce}';">
<meta name="viewport" content="width=device-width, initial-scale=1.0">
<link rel="stylesheet" href="${css}">
<title>fw replay</title>
</head>
<body>
<div id="root"><p class="loading">Loading the viewer… If this stays, close the tab and open it again.</p></div>
<script nonce="${nonce}" src="${js}"></script>
</body>
</html>`;
}
