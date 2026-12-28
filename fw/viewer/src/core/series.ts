// A live curve as the page keeps it: the host sends a curve whole once, then only what came and how much
// left at its front, so that a refresh over a slow link (Remote SSH) costs what came, not the whole window. No VS Code
// and nothing of the host here: the page bundles it.
import type { Series } from "../protocol";

// The curve after an update; undefined: the update does not follow what is kept (the host is asked to send it whole)
export function mergeSeries(prev: Series | undefined, next: Series): Series | undefined {
  if (next.at === undefined) return next; // whole
  if (!prev || prev.start === undefined || prev.topic !== next.topic || prev.field !== next.field) return undefined;
  const start = next.start ?? prev.start;
  const prevEnd = prev.start + prev.x.length;
  // What is kept from before: [start, at) of it, then what came
  if (start < prev.start || next.at < start || next.at > prevEnd) return undefined;
  const keep = next.at - start,
    from = start - prev.start;
  const x = new Float64Array(keep + next.x.length),
    y = new Float64Array(keep + next.y.length);
  const shift = next.shift ?? 0;
  if (shift)
    for (let i = 0; i < keep; i++) x[i] = prev.x[from + i]! + shift; // [start, at) is within prev
  else x.set(prev.x.subarray(from, from + keep));
  y.set(prev.y.subarray(from, from + keep));
  x.set(next.x, keep);
  y.set(next.y, keep);
  const { at: _, shift: __, ...rest } = next;
  return { ...rest, start, x, y, total: x.length };
}
