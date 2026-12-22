// Messages between the extension host and the replay page. Times are ns from `base` (the replay's
// start), as numbers: exact for 104 days.
import type { CloudFrame } from "./core/cloud";
import type { Shown } from "./core/fields";
import type { ImageFrame } from "./core/image";

export interface FileView {
  path: string;
  size: number;
  summary: boolean;
  truncated: boolean;
  error: string;
  run: Record<string, string> | null;
  attachments: string[];
  messages: number;
  start: number | null;
  end: number | null;
}

export interface ChannelView {
  file: number; // index in files
  topic: string;
  type: string;
  count: number;
  start: number | null;
  end: number | null;
  bt: boolean; // one of a behavior block's own channels (_trace, _checkpoint, _tree_info)
  density: number[];
}

export interface BlockView {
  id: string;
  file: number;
  segments: { index: number; start: number; end: number }[];
  density: number[]; // ticks per bin
  gaps: { after: number; from: number; to: number | null }[];
  clockBack: number[]; // stamps of ticks stamped before the tick before them
  completions: { t: number; result: string }[];
  ticks: number;
}

export interface NodeView {
  path: string;
  kind: string;
  parent: number;
  status: string;
  result: string;
  last_tick: number;
  ticked: boolean;
}

export interface StateView {
  id: string;
  tick_seq: number;
  stamp: number;
  segment: number;
  segments: number;
  known: boolean;
  gap_after: number;
  root_since: number;
  checked: number;
  mismatched: number;
  tree: string;
  nodes: NodeView[];
}

// The panels under the timeline: what each shows, kept by topic
export type PanelKind = "message" | "image" | "cloud" | "plot";

export interface PanelOptions {
  colorField?: string; // cloud: "" none
  colorMin?: number | null; // cloud: null automatic
  colorMax?: number | null;
  pointSize?: number;
  grid?: boolean;
}

export interface PanelSpec {
  id: string;
  kind: PanelKind;
  topic: string; // a plot's: ""
  series?: { topic: string; field: string }[]; // a plot's lines
  height: number;
  options?: PanelOptions;
}

export interface LayoutView {
  panels: PanelSpec[];
  source: "personal" | "project" | "none";
  project: string | null; // the project's layout file of this graph (graphs/<graph>.viewer.json); null: no project
  projectExists: boolean;
  skipped: number; // panels of topics this replay does not have
}

export interface Series {
  topic: string;
  field: string;
  x: Float64Array; // s from the start
  y: Float64Array;
  total: number; // points before downsampling
  error?: string;
  // A live curve (mergeSeries): start, the window's first point as numbered along the channel; at, when set, an
  // update: the page keeps its points [start, at) and appends x / y after them
  start?: number;
  at?: number;
  shift?: number; // an update's: s to add to the kept points' x (a live window's start moved since they were sent)
}

// The size a panel shows a frame at, in CSS pixels; full: zoomed in, the image as it is (not made smaller)
export interface PanelView {
  width: number;
  height: number;
  full?: boolean;
}

// What a panel draws; at: the message's logTime (ns from the start), null: none by the cursor
export type PanelFrame =
  | { kind: "message"; type: string; at: number | null; value: Shown; error?: string }
  | {
      kind: "image";
      at: number | null;
      frameId: string;
      stamp: number | null;
      image: ImageFrame | null;
      error?: string;
    }
  | {
      kind: "cloud";
      at: number | null;
      frameId: string;
      stamp: number | null;
      cloud: CloudFrame | null;
      error?: string;
    }
  | { kind: "plot"; series: Series[]; progress?: string };

// A live window's state: the graph's boxes, what they can stream and what is watched
export interface LiveView {
  connected: boolean; // fw_agent is there
  graph: string;
  boxes: { box: string; pid: number }[];
  tappables: {
    box: string;
    pid: number;
    kind: string;
    name: string;
    topic: string;
    type: string;
    watched: boolean;
    error?: string;
    period?: boolean;
  }[];
  follow: boolean; // the cursor stays at the newest
  dropped: number; // messages that left the window
  bytes: number;
}

export type ToPage =
  | {
      op: "init";
      title: string;
      base: string;
      end: number;
      bins: number;
      files: FileView[];
      channels: ChannelView[];
      blocks: BlockView[];
      errors: string[];
      canOpenTree?: boolean;
    }
  // run: another number each time the cursor moved other than by playing on (webview/clock.ts)
  | { op: "cursor"; t: number; playing: boolean; speed: number; run: number; states: StateView[] }
  | { op: "loading"; text: string }
  | { op: "layout"; layout: LayoutView }
  | { op: "frame"; id: string; seq: number; frame: PanelFrame }
  | { op: "live"; live: LiveView }
  | { op: "redraw" }; // presses "Draw again" of a page that failed (for the tests)

export type FromPage =
  | { op: "ready" }
  | { op: "seek"; t: number }
  | { op: "step"; block: string; dir: 1 | -1 }
  | { op: "root"; block: string; dir: 1 | -1 }
  | { op: "play"; speed: number }
  | { op: "pause" }
  | { op: "openTree"; block: string } // in the fw editor's tree tab
  | { op: "rendered"; blocks: number; channels: number } // the page drew an init (for the tests)
  | { op: "pageError"; message: string; stack: string } // the page could not be drawn, or a handler of it failed
  | { op: "addPanel"; kind: PanelKind; topic: string; field?: string; into?: string } // into: a plot's id
  | { op: "panel"; id: string; height?: number; options?: PanelOptions; removeSeries?: number }
  | { op: "closePanel"; id: string }
  | { op: "movePanel"; id: string; to: number }
  | { op: "saveLayout" }
  | { op: "restoreProject" }
  | { op: "drawn"; id: string; seq: number; info: Record<string, number | string> } // a frame drawn: send the next
  | { op: "view"; id: string; view: PanelView } // the size a panel shows its frame at (not kept with the layout)
  | { op: "resync"; id: string } // a live curve's update did not follow what the page kept: send it whole
  | { op: "watch"; pid: number; kind: string; name: string; on: boolean } // a live window's stream
  | { op: "follow"; on: boolean }; // a live window's cursor at the newest, or where it is
