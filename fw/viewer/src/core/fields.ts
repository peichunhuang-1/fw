// A message's fields for the panels (§6 M9 S4-3, S4-4): field paths (pose.position.x, covariance[0]), what the
// message tree is sent, and a curve's points downsampled without losing its peaks

export type PathPart = string | number;

// pose.position.x → ["pose", "position", "x"]; covariance[0] → ["covariance", 0]; undefined: not a path
export function parsePath(path: string): PathPart[] | undefined {
  const m = /^[A-Za-z_]\w*/.exec(path);
  if (!m) return undefined;
  const out: PathPart[] = [m[0]];
  const re = /\.([A-Za-z_]\w*)|\[(\d+)\]/y;
  re.lastIndex = m[0].length;
  while (re.lastIndex < path.length) {
    const p = re.exec(path);
    if (!p) return undefined;
    out.push(p[1] ?? Number(p[2]));
  }
  return out;
}

export function formatPath(parts: PathPart[]): string {
  return parts.map((p, i) => (typeof p === "number" ? `[${p}]` : i ? `.${p}` : p)).join("");
}

// The value at a path; undefined: not there
export function getPath(value: unknown, parts: PathPart[]): unknown {
  let v = value;
  for (const p of parts) {
    if (v === null || v === undefined) return undefined;
    if (typeof p === "number") {
      if (!Array.isArray(v) && !ArrayBuffer.isView(v)) return undefined;
      v = (v as ArrayLike<unknown>)[p];
    } else {
      if (typeof v !== "object" || Array.isArray(v) || ArrayBuffer.isView(v)) return undefined;
      v = (v as Record<string, unknown>)[p];
    }
  }
  return v;
}

// A plottable value as a number (int, float, bool; S4-4); undefined: not one
export function asNumber(v: unknown): number | undefined {
  if (typeof v === "number") return v;
  if (typeof v === "bigint") return Number(v);
  if (typeof v === "boolean") return v ? 1 : 0;
  return undefined;
}

// What the message tree shows (S4-3): arrays cut at ARRAY_ITEMS with how many more, byte arrays as their length only,
// bigints exact. Plain JSON, so that it goes to the page as it is.
export const ARRAY_ITEMS = 50;
export type Shown =
  | null | boolean | number | string
  | { $big: string }
  | { $bytes: number }
  | { $array: Shown[]; $more: number; $typed?: string }
  | { [field: string]: Shown };

export function shown(v: unknown, depth = 0): Shown {
  if (v === null || v === undefined) return null;
  if (typeof v === "bigint") return Number.isSafeInteger(Number(v)) ? Number(v) : { $big: v.toString() };
  if (typeof v === "number" || typeof v === "boolean" || typeof v === "string") return v;
  if (depth > 32) return "…";
  if (v instanceof Uint8Array || v instanceof Int8Array || v instanceof Uint8ClampedArray) return { $bytes: v.length };
  if (ArrayBuffer.isView(v) || Array.isArray(v)) {
    const a = v as unknown as ArrayLike<unknown>;
    const n = Math.min(a.length, ARRAY_ITEMS);
    const items: Shown[] = [];
    for (let i = 0; i < n; i++) items.push(shown(a[i], depth + 1));
    return { $array: items, $more: a.length - n, ...(ArrayBuffer.isView(v) ? { $typed: v.constructor.name } : {}) };
  }
  if (typeof v === "object") {
    const out: Record<string, Shown> = {};
    for (const [k, x] of Object.entries(v as Record<string, unknown>)) out[k] = shown(x, depth + 1);
    return out;
  }
  return String(v);
}

// At most `max` points (S4-4: only above that): per bucket of equal x width its first, min, max and last, so a
// peak is never lost. xs ascending.
export function downsample(xs: Float64Array, ys: Float64Array, max: number): { x: Float64Array; y: Float64Array } {
  const n = xs.length;
  if (n <= max) return { x: xs, y: ys };
  const buckets = Math.max(1, Math.floor(max / 4));
  const x0 = xs[0], span = xs[n - 1] - x0 || 1;
  const ox: number[] = [], oy: number[] = [];
  let i = 0;
  for (let b = 0; b < buckets && i < n; b++) {
    const end = b === buckets - 1 ? Infinity : x0 + ((b + 1) * span) / buckets;
    const first = i;
    let lo = i, hi = i;
    while (i < n && xs[i] < end) {
      if (ys[i] < ys[lo]) lo = i;
      if (ys[i] > ys[hi]) hi = i;
      i++;
    }
    if (i === first) continue;
    const last = i - 1;
    for (const k of [...new Set([first, lo, hi, last])].sort((a, b) => a - b)) {
      ox.push(xs[k]);
      oy.push(ys[k]);
    }
  }
  return { x: Float64Array.from(ox), y: Float64Array.from(oy) };
}
