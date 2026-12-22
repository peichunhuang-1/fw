// What the replay page is sent, built from a replay without VS Code
import * as path from "node:path";
import { STATUS_NAMES, stateJson } from "./core/bt";
import type { Replay } from "./core/replay";
import type { BlockView, ChannelView, FileView, StateView, ToPage } from "./protocol";

const BINS = 600;
const MARKS = 5000; // at most this many marks of one kind per lane

export function initView(r: Replay, paths: string[]): Extract<ToPage, { op: "init" }> {
  const rel = (t: bigint) => Number(t - r.start);
  const opt = (t: bigint | undefined) => (t === undefined ? null : rel(t));
  const files: FileView[] = r.files.map((f) => ({
    path: f.path,
    size: f.size,
    summary: f.summary,
    truncated: f.truncated,
    error: f.error,
    run: f.metadata.get("fw_run") ?? null,
    attachments: f.attachments.map((a) => a.name),
    messages: f.messages,
    start: opt(f.start),
    end: opt(f.end),
  }));
  const channels: ChannelView[] = r.channels().map((c) => ({
    file: r.files.indexOf(c.file),
    topic: c.info.topic,
    type: c.info.schemaName,
    count: c.info.count,
    start: opt(c.info.start),
    end: opt(c.info.end),
    bt: /\/_(trace|checkpoint|tree_info)$/.test(c.info.topic),
    density: r.density(c.file, c.info.id, BINS),
  }));
  const span = Number(r.end - r.start) || 1;
  const blocks: BlockView[] = r.blocks.map((b) => {
    const density = new Array(BINS).fill(0);
    for (const t of b.bt.ticks) density[Math.min(BINS - 1, Math.max(0, Math.floor((rel(t.stamp) / span) * BINS)))]++;
    return {
      id: b.id,
      file: r.files.indexOf(b.file),
      segments: b.bt.segments.map((s) => ({ index: s.index, start: rel(s.start), end: rel(s.end) })),
      density,
      gaps: b.bt.gaps.map((g) => ({
        after: Number(g.after),
        from: rel(g.from),
        to: g.to === undefined ? null : rel(g.to),
      })),
      clockBack: b.bt.ticks
        .filter((t) => t.clockBack)
        .slice(0, MARKS)
        .map((t) => rel(t.stamp)),
      completions: b.bt.completions.slice(0, MARKS).map((c) => ({ t: rel(c.stamp), result: STATUS_NAMES[c.result] })),
      ticks: b.bt.ticks.length,
    };
  });
  const title = paths.length === 1 ? path.basename(paths[0]) : path.basename(path.dirname(paths[0]));
  return {
    op: "init",
    title,
    base: r.start.toString(),
    end: Number(r.end - r.start),
    bins: BINS,
    files,
    channels,
    blocks,
    errors: r.errors,
  };
}

export function stateViews(r: Replay): StateView[] {
  return r.blocks.map((b) => {
    const s = b.bt.stateAt(r.cursor);
    const j = stateJson(s) as { nodes: StateView["nodes"] };
    return {
      id: b.id,
      tick_seq: Number(s.tick_seq),
      stamp: Number(s.stamp - r.start),
      segment: s.segment,
      segments: s.segments,
      known: s.known,
      gap_after: Number(s.gap_after),
      root_since: Number(s.root_since),
      checked: s.checked,
      mismatched: s.mismatched,
      tree: s.tree,
      nodes: j.nodes,
    };
  });
}
