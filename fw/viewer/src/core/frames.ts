// What each panel draws at the cursor, and a curve's points over a whole channel; no
// VS Code here: the tests use it too
import type { PanelFrame, PanelKind, PanelOptions, PanelView, Series } from "../protocol";
import { type Cloud, cloudPoints, MAX_POINTS } from "./cloud";
import { asNumber, downsample, getPath, parsePath, shown } from "./fields";
import { compressedImage, imagePixels, imageScale, type RawImage } from "./image";
import { kindsFor, norm } from "./kinds";
import type { Replay } from "./replay";
import { decoderFor } from "./ros";

const MAX_PLOT_POINTS = 200_000;

export { kindsFor };

interface Header {
  header?: { stamp?: { sec: number; nanosec: number }; frame_id?: string };
}

// A header stamp as ns from the start
function stampOf(r: Replay, v: Header): number | null {
  const s = v?.header?.stamp;
  if (!s) return null;
  return Number(BigInt(s.sec) * 1000000000n + BigInt(s.nanosec) - r.start);
}

// The points a cloud panel is sent: one a CSS pixel of it (a point is drawn 3 px wide), at least 100 000
function cloudCap(view: PanelView | undefined): number {
  if (!view || view.full || !(view.width > 0 && view.height > 0)) return MAX_POINTS;
  return Math.min(MAX_POINTS, Math.max(100_000, Math.floor(view.width * view.height)));
}

// The frame at time t, for a panel showing it at view (an image made smaller to it and in its own channels, a cloud
// sampled to it; none: as it is); key: which message it is, and how (the same key, nothing new to draw)
export async function frameAt(
  r: Replay,
  kind: Exclude<PanelKind, "plot">,
  topic: string,
  t: bigint,
  options: PanelOptions = {},
  view?: PanelView,
): Promise<{ key: string; frame: PanelFrame }> {
  const none = (error?: string): PanelFrame =>
    kind === "message"
      ? { kind, type: r.topicType(topic) ?? "", at: null, value: null, error }
      : kind === "image"
        ? { kind, at: null, frameId: "", stamp: null, image: null, error }
        : { kind, at: null, frameId: "", stamp: null, cloud: null, error };
  let m;
  try {
    m = await r.messageAt(topic, t);
  } catch (e) {
    return { key: `error:${(e as Error).message}`, frame: none((e as Error).message) };
  }
  if (!m) return { key: "none", frame: none() };
  const at = Number(m.logTime - r.start);
  const v = m.value as Header;
  if (kind === "message") return { key: m.key, frame: { kind, type: m.type, at, value: shown(m.value) } };
  const frameId = v?.header?.frame_id ?? "";
  const stamp = stampOf(r, v);
  if (kind === "image") {
    if (norm(m.type) === "sensor_msgs/msg/CompressedImage")
      return {
        key: m.key,
        frame: { kind, at, frameId, stamp, image: compressedImage(m.value as { format: string; data: Uint8Array }) },
      };
    const raw = m.value as RawImage;
    const k = imageScale(raw.width, raw.height, view);
    return { key: `${m.key}:${k}`, frame: { kind, at, frameId, stamp, image: imagePixels(raw, k) } };
  }
  const cap = cloudCap(view);
  const key = `${m.key}:${options.colorField ?? "auto"}:${cap}`;
  return { key, frame: { kind, at, frameId, stamp, cloud: cloudPoints(m.value as Cloud, options.colorField, cap) } };
}

// The curves of fields over their topics' whole channels, a topic decoded once for all its fields
export async function plotSeries(
  r: Replay,
  wants: { topic: string; field: string }[],
  progress?: (text: string) => void,
): Promise<Series[]> {
  const out = new Map<string, Series>();
  const key = (w: { topic: string; field: string }) => `${w.topic}\n${w.field}`;
  const topics = [...new Set(wants.map((w) => w.topic))];
  for (const topic of topics) {
    const fields = wants
      .filter((w) => w.topic === topic)
      .map((w) => {
        const p = parsePath(w.field);
        return {
          w,
          p,
          xs: [] as number[],
          ys: [] as number[],
          bad: p ? undefined : `'${w.field}' is not a field path`,
        };
      });
    try {
      await r.eachMessage(
        topic,
        (logTime, value) => {
          const x = Number(logTime - r.start) / 1e9;
          for (const f of fields) {
            if (!f.p) continue;
            const v = getPath(value, f.p);
            const y = asNumber(v);
            if (y !== undefined) {
              f.xs.push(x);
              f.ys.push(y);
            } else if (v !== undefined && !f.bad) f.bad = `${f.w.field} is not a number`;
          }
        },
        (done, total) => progress?.(`${topic}: ${Math.floor((100 * done) / total)}%`),
      );
    } catch (e) {
      for (const f of fields) f.bad ??= (e as Error).message;
    }
    for (const { w, xs, ys, bad } of fields) {
      const d = downsample(Float64Array.from(xs), Float64Array.from(ys), MAX_PLOT_POINTS);
      const error = xs.length === 0 ? (bad ?? `${w.field}: not in any message of ${topic}`) : undefined;
      out.set(key(w), { topic, field: w.field, x: d.x, y: d.y, total: xs.length, ...(error ? { error } : {}) });
    }
  }
  return wants.map((w) => out.get(key(w))!);
}

// A live window's curves, kept up as it moves: each refresh decodes only the messages that came since the
// last one and forgets the points that left the window, instead of decoding the whole channel again (at 500 ms a
// refresh, a 16 MB channel of small messages took a sixth of a core per curve). For a source that numbers its
// messages in arrival order (seqOf); without one, plotSeries does it all again.
export class LivePlots {
  #topics = new Map<string, LiveTopic>();

  constructor(private r: Replay) {}

  // The curves now; what is not kept yet (a new topic or field) is read from the whole window first
  async series(wants: { topic: string; field: string }[]): Promise<Series[]> {
    const out: Series[] = [];
    const byTopic = new Map<string, { topic: string; field: string }[]>();
    for (const w of wants) byTopic.set(w.topic, [...(byTopic.get(w.topic) ?? []), w]);
    for (const [topic, ws] of byTopic) {
      let t = this.#topics.get(topic);
      if (!t || ws.some((w) => !t!.fields.has(w.field))) {
        t = new LiveTopic(topic, [...new Set([...(t?.fields.keys() ?? []), ...ws.map((w) => w.field)])]);
        this.#topics.set(topic, t);
      }
      const ok = await t.update(this.r);
      if (!ok) {
        // not a source that numbers its messages: all of it again
        out.push(...(await plotSeries(this.r, ws)));
        continue;
      }
      for (const w of ws) out.push(t.series(this.r, w.field));
    }
    // In the order asked
    return wants.map((w) => out.find((s) => s.topic === w.topic && s.field === w.field)!);
  }

  // The curves as updates of what a page was sent before (sent: per curve, which points it has, kept up here): only
  // the points that came since, and where the window now begins (mergeSeries); a curve whole when the page has none
  // of it yet, or what it has is no longer kept here. Not downsampled: the page has every point of the window, and
  // draws them downsampled.
  async updates(wants: { topic: string; field: string }[], sent: Map<string, SentCurve>): Promise<Series[]> {
    const key = (w: { topic: string; field: string }) => `${w.topic}\n${w.field}`;
    const out = new Map<string, Series>();
    for (const topic of new Set(wants.map((w) => w.topic))) {
      const ws = wants.filter((w) => w.topic === topic);
      let t = this.#topics.get(topic);
      if (!t || ws.some((w) => !t!.fields.has(w.field))) {
        t = new LiveTopic(topic, [...new Set([...(t?.fields.keys() ?? []), ...ws.map((w) => w.field)])]);
        this.#topics.set(topic, t);
      }
      const ok = await t.update(this.r);
      if (!ok) {
        (await plotSeries(this.r, ws)).forEach((s, i) => {
          const w = ws[i]!; // one series for each
          sent.delete(key(w));
          out.set(key(w), s);
        });
        continue;
      }
      for (const w of ws) {
        const fl = t.fields.get(w.field)!;
        const was = sent.get(key(w));
        const from = was && was.field === fl && was.end >= fl.first() && was.end <= fl.end() ? was.end : undefined;
        const s = t.series(this.r, w.field, from ?? fl.first(), false);
        if (s.error) sent.delete(key(w));
        else sent.set(key(w), { field: fl, end: fl.end(), origin: this.r.start });
        const shift = was && from !== undefined ? Number(was.origin - this.r.start) / 1e9 : 0;
        out.set(key(w), from === undefined || s.error ? s : { ...s, at: from, ...(shift ? { shift } : {}) });
      }
    }
    return wants.map((w) => out.get(key(w))!);
  }

  // Topics no curve shows any more are forgotten
  keep(wants: { topic: string; field: string }[]) {
    const topics = new Set(wants.map((w) => w.topic));
    for (const t of [...this.#topics.keys()]) if (!topics.has(t)) this.#topics.delete(t);
  }
}

// Which points of a curve a page has: those before end (numbered as LiveField numbers them)
export interface SentCurve {
  field: object;
  end: number;
  origin: bigint; // the replay's start then: x is s from it
}

class LiveField {
  readonly path: ReturnType<typeof parsePath>;
  t: number[] = []; // logTime, ns after LiveTopic.base
  y: number[] = [];
  head = 0;
  gone = 0; // points taken off the front of t / y: t[i] is the point numbered gone + i
  first() {
    return this.gone + this.head;
  }
  end() {
    return this.gone + this.t.length;
  }
  bad?: string;
  constructor(readonly field: string) {
    this.path = parsePath(field);
    if (!this.path) this.bad = `'${field}' is not a field path`;
  }
}

class LiveTopic {
  readonly fields = new Map<string, LiveField>();
  #lastSeq = -Infinity;
  #base: bigint | undefined;
  #error: string | undefined;

  constructor(
    readonly topic: string,
    fields: string[],
  ) {
    for (const f of fields) this.fields.set(f, new LiveField(f));
  }

  // false: the source cannot say which messages are new
  async update(r: Replay): Promise<boolean> {
    const found = r.files.flatMap((f) =>
      [...f.channels.values()].filter((c) => c.topic === this.topic).map((c) => ({ f, c })),
    );
    const [only] = found;
    if (found.length !== 1 || !only?.f.seqOf) return found.length === 0;
    const { f, c } = only;
    const seqOf = f.seqOf?.bind(f);
    if (!seqOf) return false;
    const ix = f.index.get(c.id);
    if (!ix) return true;
    // Points older than the window's oldest message on this channel left it
    if (ix.length && this.#base !== undefined) {
      const oldest = Number(ix.timeAt(0) - this.#base);
      for (const fl of this.fields.values()) {
        while (fl.head < fl.t.length && fl.t[fl.head]! < oldest) fl.head++;
        if (fl.head > 4096 && fl.head * 2 > fl.t.length) {
          fl.t.splice(0, fl.head);
          fl.y.splice(0, fl.head);
          fl.gone += fl.head;
          fl.head = 0;
        }
      }
    }
    // The first message after the last one taken: arrival numbers grow along the channel
    let lo = 0,
      hi = ix.length;
    while (lo < hi) {
      const mid = (lo + hi) >> 1;
      if (seqOf(c.id, mid) <= this.#lastSeq) lo = mid + 1;
      else hi = mid;
    }
    if (lo >= ix.length) return true;
    let decode;
    try {
      decode = decoderFor(c);
    } catch (e) {
      this.#error = (e as Error).message;
      return true;
    }
    this.#base ??= ix.timeAt(lo);
    for (let p = lo; p < ix.length; p++) {
      const m = await f.message(c.id, p);
      const value = f.value?.(c.id, p) ?? decode(m.data);
      const t = Number(m.logTime - this.#base);
      for (const fl of this.fields.values()) {
        if (!fl.path) continue;
        const v = getPath(value, fl.path);
        const y = asNumber(v);
        if (y !== undefined) {
          fl.t.push(t);
          fl.y.push(y);
        } else if (v !== undefined && !fl.bad) fl.bad = `${fl.field} is not a number`;
      }
    }
    this.#lastSeq = seqOf(c.id, ix.length - 1);
    return true;
  }

  // The curve's points from the one numbered from (its first by default), downsampled or not; start: its first
  series(r: Replay, field: string, from?: number, down = true): Series {
    const fl = this.fields.get(field)!;
    const total = fl.t.length - fl.head;
    const i0 = Math.max(fl.head, (from ?? fl.first()) - fl.gone);
    const n = fl.t.length - i0;
    const xs = new Float64Array(n),
      ys = new Float64Array(n);
    const off = this.#base === undefined ? 0 : Number(this.#base - r.start);
    for (let i = 0; i < n; i++) {
      xs[i] = (fl.t[i0 + i]! + off) / 1e9; // i0 + i < fl.t.length, as long as fl.y
      ys[i] = fl.y[i0 + i]!;
    }
    const d = down ? downsample(xs, ys, MAX_PLOT_POINTS) : { x: xs, y: ys };
    const error = total === 0 ? (this.#error ?? fl.bad ?? `${field}: not in any message of ${this.topic}`) : undefined;
    return {
      topic: this.topic,
      field,
      x: d.x,
      y: d.y,
      total,
      ...(down ? {} : { start: fl.first() }),
      ...(error ? { error } : {}),
    };
  }
}
