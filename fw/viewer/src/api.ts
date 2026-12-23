// What the viewer exports to other extensions: the fw editor's tree tab replays through it.
// Times are absolute ns (bigint), as the recordings' stamps. An incompatible change bumps API_VERSION; a caller that
// does not know the version turns its replay off.
import type * as vscode from "vscode";
import type { TreeState } from "./core/bt";

export const API_VERSION = 1;

export interface ReplayHandle {
  readonly id: string; // this replay's, while it is open
  readonly files: readonly string[]; // a live window: ["live:<graph>"]
  readonly start: bigint; // a live window's move as it runs
  readonly end: bigint;
  // A running graph's live window: its history in memory, the cursor at the newest unless moved
  readonly live?: boolean;
  readonly graph?: string;
  cursor(): bigint;
  setCursor(t: bigint): void;
  onCursor(listener: (t: bigint) => void): vscode.Disposable;
  // The behavior blocks: id is box/block (#2 ... when two files have the same block)
  // completions: how many of the root's there are
  blocks(): {
    id: string;
    box: string;
    block: string;
    file: string;
    tree: string;
    tree_sha256: string;
    completions: number;
  }[];
  // The state at a time (default: the cursor); undefined: no such block
  treeState(block: string, t?: bigint): TreeState | undefined;
  // The next (dir 1, the default) or previous (-1) trace from a time (default: the cursor) changing a node's status
  // (node: index in BtTreeInfo.path)
  nextChange(block: string, node: number, t?: bigint, dir?: 1 | -1): bigint | undefined;
  // The cursor to a block's next / previous tick, root completion; false: there is none
  step(block: string, dir: 1 | -1): boolean;
  nextCompletion(block: string, dir: 1 | -1): boolean;
  // Real time by the stamps, 0.25x to 8x, shared by every view of this replay
  play(speed: number): void;
  pause(): void;
  playing(): { playing: boolean; speed: number };
  onPlaying(listener: (p: { playing: boolean; speed: number }) => void): vscode.Disposable;
  // The topics recorded, over all its files
  topics(): string[];
  onDidClose: vscode.Event<void>;
  // The last message on a topic at or before a time, decoded; undefined: not recorded by then
  readChannel(
    topic: string,
    t?: bigint,
  ): Promise<{ logTime: bigint; publishTime: bigint; value: unknown; file: string } | undefined>;
  // A panel of a topic under the timeline: message, image (Image, CompressedImage), cloud (PointCloud2), or
  // plot of a field (pose.position.x); its id, undefined: not recorded or not of such a type
  openPanel(kind: "message" | "image" | "cloud" | "plot", topic: string, field?: string): string | undefined;
  // Every file's attachments (the graph, the tree files, the manifest pieces)
  attachments(): Promise<{ file: string; name: string; mediaType: string; data: Uint8Array }[]>;
}

export interface ViewerApi {
  readonly apiVersion: number;
  // Shows the files in one replay panel (a session, say) and returns it once read
  openReplay(files: string[]): Promise<ReplayHandle | undefined>;
  // The replays open now, and when that changes
  replays(): ReplayHandle[];
  onDidChangeReplays: vscode.Event<void>;
}
