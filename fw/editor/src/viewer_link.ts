// The fw viewer's replays, through the API it exports: its types are restated here, nothing of it is
// imported. Without the viewer, or with an API of another version, there are no replays and nothing else changes.
import * as crypto from "node:crypto";
import * as path from "node:path";
import * as vscode from "vscode";
import type { ReplayTreeState } from "./tree_replay";

const VIEWER_ID = "fw.fw-recording-viewer";
const VIEWER_API_VERSION = 1;

export interface ReplayBlock {
  id: string;
  box: string;
  block: string;
  file: string;
  tree: string;
  tree_sha256: string;
  completions: number; // of the root
}

export interface ReplayHandle {
  readonly id: string;
  readonly files: readonly string[];
  readonly start: bigint;
  readonly end: bigint;
  readonly live?: boolean; // a running graph's live window
  readonly graph?: string;
  cursor(): bigint;
  setCursor(t: bigint): void;
  onCursor(listener: (t: bigint) => void): vscode.Disposable;
  blocks(): ReplayBlock[];
  treeState(block: string, t?: bigint): ReplayTreeState | undefined;
  nextChange(block: string, node: number, t?: bigint, dir?: 1 | -1): bigint | undefined;
  step(block: string, dir: 1 | -1): boolean;
  nextCompletion(block: string, dir: 1 | -1): boolean;
  play(speed: number): void;
  pause(): void;
  playing(): { playing: boolean; speed: number };
  onPlaying(listener: (p: { playing: boolean; speed: number }) => void): vscode.Disposable;
  topics(): string[];
  onDidClose: vscode.Event<void>;
  readChannel(
    topic: string,
    t?: bigint,
  ): Promise<{ logTime: bigint; publishTime: bigint; value: unknown; file: string } | undefined>;
  attachments(): Promise<{ file: string; name: string; mediaType: string; data: Uint8Array }[]>;
}

interface ViewerApi {
  readonly apiVersion: number;
  replays(): ReplayHandle[];
  onDidChangeReplays: vscode.Event<void>;
}

export const sha256 = (text: string) => crypto.createHash("sha256").update(text, "utf8").digest("hex");

// How a replay is listed: "replay <name>", or "live history <graph>"
export function replayLabel(h: ReplayHandle): string {
  return `${h.live ? "live history" : "replay"} ${replayName(h)}`;
}

// A replay's name in a list: its session folder for several files, else the file; a live window's graph
export function replayName(h: ReplayHandle): string {
  if (h.live) return path.basename(h.graph ?? "");
  return h.files.length === 1 ? path.basename(h.files[0]) : path.basename(path.dirname(h.files[0]));
}

export class ViewerLink {
  private api: ViewerApi | undefined;
  private changed = new vscode.EventEmitter<void>();
  readonly onDidChange = this.changed.event;
  // The tree files in each replay's recordings, by the name relative to graphs/: the first file's of a name
  private trees = new Map<string, Map<string, string>>();
  private loading = new Map<string, Promise<Map<string, string>>>();
  private disposables: vscode.Disposable[] = [];

  constructor(private log: (m: string) => void) {
    void this.connect();
  }

  private async connect() {
    const ext = vscode.extensions.getExtension<ViewerApi>(VIEWER_ID);
    if (!ext) return;
    let api: ViewerApi;
    try {
      api = await ext.activate();
    } catch (e) {
      return this.log(`fw viewer did not start: ${(e as Error).message}; no replays in tree tabs`);
    }
    if (api?.apiVersion !== VIEWER_API_VERSION)
      return this.log(
        `fw viewer's API is version ${api?.apiVersion}, this editor knows ${VIEWER_API_VERSION}: no replays in tree tabs`,
      );
    this.api = api;
    this.disposables.push(api.onDidChangeReplays(() => this.replaysChanged()));
    this.replaysChanged();
  }

  private replaysChanged() {
    const open = new Set(this.replays().map((h) => h.id));
    for (const id of this.trees.keys()) if (!open.has(id)) this.trees.delete(id);
    this.changed.fire();
  }

  get connected(): boolean {
    return this.api !== undefined;
  }

  replays(): ReplayHandle[] {
    return this.api?.replays() ?? [];
  }

  replay(id: string): ReplayHandle | undefined {
    return this.replays().find((h) => h.id === id);
  }

  // A tree file recorded in the replay (trees/<rel>); null: not recorded, undefined: not read yet (a change follows)
  recordedTree(h: ReplayHandle, rel: string): string | null | undefined {
    const got = this.trees.get(h.id);
    if (got) return got.get(rel) ?? null;
    void this.recordedTrees(h);
    return undefined;
  }

  recordedTrees(h: ReplayHandle): Promise<Map<string, string>> {
    const got = this.trees.get(h.id);
    if (got) return Promise.resolve(got);
    let p = this.loading.get(h.id);
    if (!p) {
      p = h
        .attachments()
        .then(
          (all) => {
            const m = new Map<string, string>();
            for (const a of all)
              if (a.name.startsWith("trees/") && !m.has(a.name.slice(6)))
                m.set(a.name.slice(6), new TextDecoder().decode(a.data));
            return m;
          },
          () => new Map<string, string>(),
        )
        .then((m) => {
          this.loading.delete(h.id);
          this.trees.set(h.id, m);
          this.changed.fire();
          return m;
        });
      this.loading.set(h.id, p);
    }
    return p;
  }

  dispose() {
    for (const d of this.disposables) d.dispose();
    this.changed.dispose();
  }
}

// The text of the tree a replay ran, shown read-only: fw-replay:<the file's path in the project>?<replay id>
export const REPLAY_SCHEME = "fw-replay";

export class RecordedTrees implements vscode.TextDocumentContentProvider {
  private texts = new Map<string, string>();

  uri(file: string, replay: string): vscode.Uri {
    return vscode.Uri.from({ scheme: REPLAY_SCHEME, path: file, query: replay });
  }

  put(uri: vscode.Uri, text: string) {
    this.texts.set(uri.toString(), text);
  }

  provideTextDocumentContent(uri: vscode.Uri): string {
    return this.texts.get(uri.toString()) ?? "";
  }
}
