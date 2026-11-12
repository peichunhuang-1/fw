// What each panel draws at the cursor (§6 M9 S4-3 .. S4-6), and a curve's points over a whole channel (S4-4); no
// VS Code here: the tests use it too
import type { PanelFrame, PanelKind, PanelOptions, Series } from "../protocol";
import { cloudPoints, type Cloud } from "./cloud";
import { asNumber, downsample, getPath, parsePath, shown } from "./fields";
import { compressedImage, imageToRgba, type RawImage } from "./image";
import { kindsFor, norm } from "./kinds";
import type { Replay } from "./replay";

export const MAX_PLOT_POINTS = 200_000;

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

// The frame at time t; key: which message it is (the same key, nothing new to draw)
export async function frameAt(r: Replay, kind: Exclude<PanelKind, "plot">, topic: string, t: bigint, options: PanelOptions = {}):
    Promise<{ key: string; frame: PanelFrame }> {
  const none = (error?: string): PanelFrame =>
    kind === "message" ? { kind, type: r.topicType(topic) ?? "", at: null, value: null, error }
    : kind === "image" ? { kind, at: null, frameId: "", stamp: null, image: null, error }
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
    const image = norm(m.type) === "sensor_msgs/msg/CompressedImage" ? compressedImage(m.value as { format: string; data: Uint8Array })
                                                                       : imageToRgba(m.value as RawImage);
    return { key: m.key, frame: { kind, at, frameId, stamp, image } };
  }
  const key = `${m.key}:${options.colorField ?? "auto"}`;
  return { key, frame: { kind, at, frameId, stamp, cloud: cloudPoints(m.value as Cloud, options.colorField) } };
}

// The curves of fields over their topics' whole channels, a topic decoded once for all its fields (S4-4)
export async function plotSeries(r: Replay, wants: { topic: string; field: string }[], progress?: (text: string) => void): Promise<Series[]> {
  const out = new Map<string, Series>();
  const key = (w: { topic: string; field: string }) => `${w.topic}\n${w.field}`;
  const topics = [...new Set(wants.map((w) => w.topic))];
  for (const topic of topics) {
    const fields = wants.filter((w) => w.topic === topic);
    const parsed = fields.map((w) => parsePath(w.field));
    const xs: number[][] = fields.map(() => []), ys: number[][] = fields.map(() => []);
    const bad: (string | undefined)[] = parsed.map((p, i) => (p ? undefined : `'${fields[i].field}' is not a field path`));
    try {
      await r.eachMessage(topic, (logTime, value) => {
        const x = Number(logTime - r.start) / 1e9;
        parsed.forEach((p, i) => {
          if (!p) return;
          const v = getPath(value, p);
          const y = asNumber(v);
          if (y !== undefined) {
            xs[i].push(x);
            ys[i].push(y);
          } else if (v !== undefined && !bad[i]) bad[i] = `${fields[i].field} is not a number`;
        });
      }, (done, total) => progress?.(`${topic}: ${Math.floor((100 * done) / total)}%`));
    } catch (e) {
      fields.forEach((_, i) => (bad[i] ??= (e as Error).message));
    }
    fields.forEach((w, i) => {
      const d = downsample(Float64Array.from(xs[i]), Float64Array.from(ys[i]), MAX_PLOT_POINTS);
      const error = xs[i].length === 0 ? bad[i] ?? `${w.field}: not in any message of ${topic}` : undefined;
      out.set(key(w), { topic, field: w.field, x: d.x, y: d.y, total: xs[i].length, ...(error ? { error } : {}) });
    });
  }
  return wants.map((w) => out.get(key(w))!);
}
