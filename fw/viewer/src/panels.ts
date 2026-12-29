// The panels of a replay page: which are open, what each is sent at the cursor (latest wins), and
// the layout, kept on this machine and saved to the project on request
import * as fs from "node:fs/promises";
import * as path from "node:path";
import * as vscode from "vscode";
import { packCloud } from "./core/cloud";
import { frameAt, kindsFor, LivePlots, plotSeries, type SentCurve } from "./core/frames";
import type { Replay } from "./core/replay";
import type { FromPage, LayoutView, PanelKind, PanelSpec, PanelView, Series, ToPage } from "./protocol";

const DEFAULT_HEIGHT: Record<PanelKind, number> = { message: 260, image: 320, cloud: 380, plot: 240 };
const STALE_MS = 3000; // a frame the page has not said it drew by then: send the next anyway
const PROGRESS_MS = 200;

// The layout as stored: panels by topic, without ids
interface StoredLayout {
  version: 1;
  panels: Omit<PanelSpec, "id">[];
}

interface FrameState {
  seq: number;
  key?: string;
  busy: boolean;
  dirty: boolean;
  sentAt: number; // 0: none waiting for the page
}

export class PanelHost {
  #specs: PanelSpec[] = [];
  #hidden: Omit<PanelSpec, "id">[] = []; // of topics this replay does not have: kept in what is stored
  #state = new Map<string, FrameState>();
  #series = new Map<string, Series>();
  #livePlots: LivePlots | undefined; // a live window's curves, kept up as it moves
  #sentCurves = new Map<string, { lines: string; curves: Map<string, SentCurve> }>(); // per plot: what its page has
  #plotting = new Map<string, boolean>(); // a plot being sent (true: again once done)
  #views = new Map<string, PanelView>(); // the size each image and cloud panel shows its frame at
  #ids = 0;
  #source: LayoutView["source"] = "none";
  #project: string | null = null;
  #projectExists = false;
  #storeKey: string;
  readonly drawn = new Map<string, Record<string, number | string>>(); // what the page last drew per panel (tests)
  resyncs = 0; // live curves' updates the page could not merge (tests: none)

  // live: a live window's graph (its layout is that graph's), and how a panel's topic gets streamed
  constructor(
    private r: Replay,
    paths: string[],
    private post: (m: ToPage) => void,
    private store: vscode.Memento | undefined,
    private live?: { graph: string; watch: (topic: string) => void; release?: (topic: string) => void },
  ) {
    if (live) this.#livePlots = new LivePlots(r);
    const g = this.graphFile();
    this.#storeKey = `fw.viewer.layout/${g ? `graph:${g}` : `files:${paths.join("|")}`}`;
  }

  // The graph these recordings ran (the attachment graph/<file>)
  graphFile(): string | undefined {
    if (this.live) return path.basename(this.live.graph);
    for (const f of this.r.files)
      for (const a of f.attachments) if (a.name.startsWith("graph/")) return a.name.slice(6);
    return undefined;
  }

  // The project's layout file: next to the graph in a workspace folder's graphs/; none without the graph there
  async #findProject(): Promise<string | null> {
    const g = this.graphFile();
    if (!g || !vscode.workspace.workspaceFolders?.length) return null;
    const hits = await vscode.workspace.findFiles(
      `**/graphs/**/${g}`,
      "**/{node_modules,.git,out,install,build}/**",
      2,
    );
    if (!hits.length) return null;
    return path.join(
      path.dirname(hits[0]!.fsPath),
      `${g.replace(/\.graph\.ya?ml$/, "").replace(/\.ya?ml$/, "")}.viewer.json`,
    );
  }

  async #readProject(): Promise<StoredLayout | undefined> {
    if (!this.#project) return undefined;
    try {
      const j = JSON.parse(await fs.readFile(this.#project, "utf8")) as StoredLayout;
      this.#projectExists = true;
      return Array.isArray(j?.panels) ? j : undefined;
    } catch {
      this.#projectExists = false;
      return undefined;
    }
  }

  // At open: this machine's layout, else the project's
  async load() {
    this.#project = await this.#findProject();
    const project = await this.#readProject();
    const mine = this.store?.get<StoredLayout>(this.#storeKey);
    if (mine) this.#apply(mine, "personal");
    else if (project) this.#apply(project, "project");
    this.#watchAll();
  }

  // The topics a panel shows (a plot's: each line's)
  static topicsOf(p: Omit<PanelSpec, "id">): string[] {
    return p.kind === "plot" ? (p.series ?? []).map((s) => s.topic) : [p.topic];
  }

  // The topics some panel shows (a hidden one's too: it comes once its topic does)
  #inUse(): Set<string> {
    return new Set([...this.#specs, ...this.#hidden].flatMap((p) => PanelHost.topicsOf(p)));
  }

  // Panels closed: the streams of topics none shows any more end (a box taps nothing nobody looks at)
  #release(before: Set<string>) {
    if (!this.live?.release) return;
    const now = this.#inUse();
    for (const t of before) if (!now.has(t)) this.live.release(t);
  }

  #watchAll() {
    if (!this.live) return;
    for (const p of [...this.#specs, ...this.#hidden]) for (const t of PanelHost.topicsOf(p)) this.live.watch(t);
  }

  // A live window moved: hidden panels whose topics came, curves again, frames at the cursor
  refreshed() {
    if (this.#hidden.length) {
      const topics = new Set(this.r.channels().map((c) => c.info.topic));
      const come = this.#hidden.filter((p) => PanelHost.topicsOf(p).some((t) => topics.has(t)));
      if (come.length) {
        this.#hidden = this.#hidden.filter((p) => !come.includes(p));
        for (const p of come)
          this.#specs.push({ ...p, id: `p${++this.#ids}`, height: p.height || DEFAULT_HEIGHT[p.kind] });
        this.sendLayout();
      }
    }
    if (this.#livePlots) this.#livePlots.keep(this.#specs.flatMap((s) => s.series ?? []));
    else this.#series.clear();
    for (const s of this.#specs) {
      if (s.kind === "plot") void this.#plot(s);
      else void this.#frame(s.id); // live messages' keys do not repeat (LiveFile.keyOf)
    }
  }

  #apply(l: StoredLayout, source: LayoutView["source"]) {
    const topics = new Set(this.r.channels().map((c) => c.info.topic));
    this.#specs = [];
    this.#hidden = [];
    this.#state.clear();
    for (const p of l.panels ?? []) {
      if (!p || !["message", "image", "cloud", "plot"].includes(p.kind)) continue;
      const ok = p.kind === "plot" ? (p.series ?? []).some((s) => topics.has(s.topic)) : topics.has(p.topic);
      if (!ok) {
        this.#hidden.push(p);
        continue;
      }
      const series = p.kind === "plot" ? (p.series ?? []).filter((s) => topics.has(s.topic)) : undefined;
      this.#specs.push({
        ...p,
        id: `p${++this.#ids}`,
        ...(series ? { series } : {}),
        height: p.height || DEFAULT_HEIGHT[p.kind],
      });
    }
    this.#source = source;
  }

  #stored(): StoredLayout {
    return { version: 1, panels: [...this.#specs.map(({ id: _, ...p }) => p), ...this.#hidden] };
  }

  #changed() {
    void this.store?.update(this.#storeKey, this.#stored());
    this.#source = "personal";
    this.sendLayout();
  }

  get specs(): readonly PanelSpec[] {
    return this.#specs;
  }

  layoutView(): LayoutView {
    return {
      panels: this.#specs,
      source: this.#source,
      project: this.#project,
      projectExists: this.#projectExists,
      skipped: this.#hidden.length,
    };
  }

  sendLayout() {
    this.post({ op: "layout", layout: this.layoutView() });
  }

  // Everything again (a page reloaded): the layout and each panel's frame
  sendAll() {
    this.sendLayout();
    this.#sentCurves.clear();
    for (const s of this.#specs) {
      const st = this.#state.get(s.id);
      if (st) Object.assign(st, { key: undefined, sentAt: 0 });
      void this.#refresh(s);
    }
  }

  cursor() {
    for (const s of this.#specs) if (s.kind !== "plot") void this.#frame(s.id);
  }

  // A panel of a topic; a plot's field goes to a new plot or into one open (into); undefined: not for it
  add(kind: PanelKind, topic: string, field?: string, into?: string): string | undefined {
    this.live?.watch(topic);
    const type = this.r.topicType(topic);
    if (type === undefined) return undefined;
    if (kind === "plot") {
      if (!field) return undefined;
      const target = into ? this.#specs.find((s) => s.id === into && s.kind === "plot") : undefined;
      if (target) {
        if (!target.series!.some((s) => s.topic === topic && s.field === field)) target.series!.push({ topic, field });
        this.#changed();
        void this.#plot(target);
        return target.id;
      }
    } else if (!kindsFor(type).includes(kind)) return undefined;
    const spec: PanelSpec = {
      id: `p${++this.#ids}`,
      kind,
      topic: kind === "plot" ? "" : topic,
      height: DEFAULT_HEIGHT[kind],
      ...(kind === "plot" ? { series: [{ topic, field: field! }] } : {}),
    };
    this.#specs.push(spec);
    this.#changed();
    void this.#refresh(spec);
    return spec.id;
  }

  #refresh(s: PanelSpec): Promise<void> {
    return s.kind === "plot" ? this.#plot(s) : this.#frame(s.id);
  }

  // The panel's message at the cursor, unless the page still draws the last one (then once it says so)
  async #frame(id: string): Promise<void> {
    const s = this.#specs.find((x) => x.id === id);
    if (!s || s.kind === "plot") return;
    let st = this.#state.get(id);
    if (!st) this.#state.set(id, (st = { seq: 0, busy: false, dirty: false, sentAt: 0 }));
    if (st.busy || (st.sentAt && Date.now() - st.sentAt < STALE_MS)) {
      st.dirty = true;
      return;
    }
    // An image or a cloud once the page has said how large it shows it: not made the whole size first
    const view = this.#views.get(id);
    if (s.kind !== "message" && !view) {
      st.dirty = true;
      return;
    }
    st.busy = true;
    st.dirty = false;
    try {
      const { key, frame } = await frameAt(this.r, s.kind, s.topic, this.r.cursor, s.options, view);
      if (!this.#specs.includes(s)) return;
      if (key !== st.key) {
        st.key = key;
        st.sentAt = Date.now();
        this.post({
          op: "frame",
          id,
          seq: ++st.seq,
          frame: frame.kind === "cloud" && frame.cloud ? { ...frame, cloud: packCloud(frame.cloud) } : frame,
        });
      }
    } finally {
      st.busy = false;
    }
    if (st.dirty) void this.#frame(id);
  }

  async #plot(s: PanelSpec): Promise<void> {
    if (this.#livePlots) {
      // Only what came since the last refresh is read, and sent (the page keeps the rest); one at a time, so that the
      // page gets the updates in the order they follow each other
      if (this.#plotting.has(s.id)) {
        this.#plotting.set(s.id, true);
        return;
      }
      this.#plotting.set(s.id, false);
      try {
        const wants = s.series ?? [];
        const lines = wants.map((w) => `${w.topic}\n${w.field}`).join("\n\n");
        let sent = this.#sentCurves.get(s.id);
        if (!sent || sent.lines !== lines) this.#sentCurves.set(s.id, (sent = { lines, curves: new Map() }));
        const series = await this.#livePlots.updates(wants, sent.curves);
        if (this.#specs.includes(s)) this.post({ op: "frame", id: s.id, seq: 0, frame: { kind: "plot", series } });
        else this.#sentCurves.delete(s.id);
      } finally {
        const again = this.#plotting.get(s.id);
        this.#plotting.delete(s.id);
        if (again) void this.#plot(s);
      }
      return;
    }
    const key = (w: { topic: string; field: string }) => `${w.topic}\n${w.field}`;
    const missing = (s.series ?? []).filter((w) => !this.#series.has(key(w)));
    if (missing.length) {
      let last = 0;
      const got = await plotSeries(this.r, missing, (text) => {
        if (Date.now() - last < PROGRESS_MS) return;
        last = Date.now();
        this.post({ op: "frame", id: s.id, seq: 0, frame: { kind: "plot", series: [], progress: text } });
      });
      got.forEach((g, i) => this.#series.set(key(missing[i]!), g)); // one for each
    }
    if (!this.#specs.includes(s)) return;
    this.post({
      op: "frame",
      id: s.id,
      seq: 0,
      frame: { kind: "plot", series: (s.series ?? []).map((w) => this.#series.get(key(w))!) },
    });
  }

  // Handles the page's panel messages; false: not one of them
  receive(m: FromPage): boolean {
    const before = m.op === "panel" || m.op === "closePanel" ? this.#inUse() : undefined;
    const handled = this.#receive(m);
    if (before) this.#release(before);
    return handled;
  }

  #receive(m: FromPage): boolean {
    switch (m.op) {
      case "addPanel":
        this.add(m.kind, m.topic, m.field, m.into);
        return true;
      case "panel": {
        const s = this.#specs.find((x) => x.id === m.id);
        if (!s) return true;
        if (m.height) s.height = Math.max(120, Math.min(2000, Math.round(m.height)));
        if (m.options) {
          const recolor = m.options.colorField !== undefined && m.options.colorField !== s.options?.colorField;
          s.options = { ...s.options, ...m.options };
          if (recolor) {
            const st = this.#state.get(s.id);
            if (st) Object.assign(st, { key: undefined, sentAt: 0 });
            void this.#frame(s.id);
          }
        }
        if (m.removeSeries !== undefined && s.series) {
          s.series.splice(m.removeSeries, 1);
          if (!s.series.length) this.#specs = this.#specs.filter((x) => x !== s);
          else void this.#plot(s);
        }
        this.#changed();
        return true;
      }
      case "view": {
        const was = this.#views.get(m.id);
        const v = {
          width: Math.max(1, Math.round(m.view.width)),
          height: Math.max(1, Math.round(m.view.height)),
          full: !!m.view.full,
        };
        this.#views.set(m.id, v);
        if (was && was.width === v.width && was.height === v.height && was.full === v.full) return true;
        const st = this.#state.get(m.id);
        if (st) st.sentAt = 0; // the frame at the new size, not once the last one is drawn
        void this.#frame(m.id);
        return true;
      }
      case "resync": {
        this.resyncs++;
        this.#sentCurves.delete(m.id);
        const s = this.#specs.find((x) => x.id === m.id);
        if (s?.kind === "plot") void this.#plot(s);
        return true;
      }
      case "closePanel":
        this.#specs = this.#specs.filter((x) => x.id !== m.id);
        this.#state.delete(m.id);
        this.#views.delete(m.id);
        this.#sentCurves.delete(m.id);
        this.#changed();
        return true;
      case "movePanel": {
        const i = this.#specs.findIndex((x) => x.id === m.id);
        if (i < 0) return true;
        const moved = this.#specs.splice(i, 1);
        this.#specs.splice(Math.max(0, Math.min(this.#specs.length, m.to)), 0, ...moved);
        this.#changed();
        return true;
      }
      case "drawn": {
        this.drawn.set(m.id, m.info);
        const st = this.#state.get(m.id);
        if (st && m.seq && m.seq === st.seq) {
          st.sentAt = 0;
          if (st.dirty) void this.#frame(m.id);
        }
        return true;
      }
      case "saveLayout":
        void this.saveProject();
        return true;
      case "restoreProject":
        void this.restoreProject();
        return true;
    }
    return false;
  }

  // The layout to the project's file, only on request
  async saveProject(): Promise<boolean> {
    if (!this.#project) return false;
    // Whole or not at all: a reader (another window, git) never sees it half written
    const tmp = `${this.#project}.${process.pid}.tmp`;
    try {
      await fs.writeFile(tmp, `${JSON.stringify(this.#stored(), null, 2)}\n`);
      await fs.rename(tmp, this.#project);
    } catch (e) {
      await fs.rm(tmp, { force: true }).catch(() => {});
      void vscode.window.showErrorMessage(
        `fw viewer: cannot save the layout to ${this.#project}: ${(e as Error).message}`,
      );
      return false;
    }
    this.#projectExists = true;
    void this.store?.update(this.#storeKey, undefined); // this machine follows the project's again
    this.#source = "project";
    this.sendLayout();
    return true;
  }

  // Back to the project's layout: this machine's is forgotten
  async restoreProject(): Promise<boolean> {
    const l = await this.#readProject();
    if (!l) {
      this.sendLayout();
      return false;
    }
    void this.store?.update(this.#storeKey, undefined);
    const before = this.#inUse();
    this.#apply(l, "project");
    this.#watchAll();
    this.#release(before);
    this.sendAll();
    return true;
  }
}
