// sensor_msgs Image and CompressedImage for the image panel: raw encodings sent in their own channels
// and made RGBA on the page, compressed ones left to the page's browser to decode

export interface RawImage {
  header?: { stamp?: { sec: number; nanosec: number }; frame_id?: string };
  height: number;
  width: number;
  encoding: string;
  is_bigendian: number;
  step: number;
  data: Uint8Array;
}

export type ImageFrame =
  | {
      kind: "rgba";
      width: number;
      height: number;
      rgba: Uint8ClampedArray;
      encoding: string;
      range?: [number, number];
      of?: [number, number];
    } // of: the image's own size, when made smaller
  | PixelFrame
  | { kind: "compressed"; format: string; mime: string; data: Uint8Array }
  | { kind: "error"; error: string };

// A raw image as sent to the page (imagePixels): its own channels, a byte each, row after row without padding (grey
// for mono, 16-bit and float ones; red green blue (alpha), or blue first); the page makes it RGBA (pixelsToRgba).
// A third (rgb8, bgr8) or three quarters (mono, depth) less than RGBA over the link.
export interface PixelFrame {
  kind: "pixels";
  width: number;
  height: number;
  channels: 1 | 3 | 4;
  bgr: boolean;
  data: Uint8Array;
  encoding: string;
  range?: [number, number];
  of?: [number, number];
}

const IMAGE_ENCODINGS = ["rgb8", "bgr8", "rgba8", "bgra8", "mono8", "mono16", "16UC1", "32FC1"];

// How many pixels a side of the image are made one (k × k averaged) for a panel showing it at width × height (CSS
// pixels): as many as keep it at least that size; 1: as it is
export function imageScale(
  w: number,
  h: number,
  view: { width: number; height: number; full?: boolean } | undefined,
): number {
  if (!view || view.full || !(view.width > 0 && view.height > 0)) return 1;
  // Shown whole in the panel (contain), the image is scaled by the smaller of view / image: the larger of image / view
  return Math.max(1, Math.floor(Math.max(w / view.width, h / view.height)));
}

// The image as RGBA, each k × k pixels averaged into one (k = 1: as it is); 16-bit and float ones scaled by their own
// min / max to grey, with that range
export function imageToRgba(m: RawImage, k = 1): Exclude<ImageFrame, PixelFrame> {
  return pixelsToRgba(imagePixels(m, k));
}

// The image in its own channels, each k × k pixels averaged into one; 16-bit and float ones scaled by their own min /
// max to 8-bit grey, with that range. Only what is sent is written: a copy of rows for k = 1, the means for more.
export function imagePixels(m: RawImage, k = 1): ImageFrame {
  const { width: w, height: h, encoding: enc, step } = m;
  const data = m.data;
  const bpp: Record<string, number> = {
    rgb8: 3,
    bgr8: 3,
    rgba8: 4,
    bgra8: 4,
    mono8: 1,
    "8UC1": 1,
    mono16: 2,
    "16UC1": 2,
    "32FC1": 4,
  };
  const b = bpp[enc];
  if (b === undefined)
    return { kind: "error", error: `encoding '${enc}' is not shown (shown: ${IMAGE_ENCODINGS.join(", ")})` };
  if (!(w > 0 && h > 0)) return { kind: "error", error: `an empty image (${w}×${h})` };
  if (step < w * b || data.length < step * (h - 1) + w * b)
    return { kind: "error", error: `${data.length} bytes do not hold ${w}×${h} ${enc} with a step of ${step}` };
  k = Math.max(1, Math.min(Math.floor(k) || 1, Math.max(w, h)));
  const ow = Math.ceil(w / k),
    oh = Math.ceil(h / k);
  const big = !!m.is_bigendian;
  const view = new DataView(data.buffer, data.byteOffset, data.byteLength);
  const sized = <T extends object>(f: T) => (k > 1 ? { ...f, of: [w, h] as [number, number] } : f);
  if (enc === "32FC1") return sized(grey(w, h, k, enc, (x, y) => view.getFloat32(y * step + x * 4, !big)));
  if (b === 2) return sized(grey(w, h, k, enc, (x, y) => view.getUint16(y * step + x * 2, !big)));
  const c = b as 1 | 3 | 4;
  const frame = (out: Uint8Array): PixelFrame => ({
    kind: "pixels",
    width: ow,
    height: oh,
    channels: c,
    bgr: enc.startsWith("bgr"),
    data: out,
    encoding: enc,
  });
  if (k === 1) {
    if (step === w * c) return frame(data.slice(0, w * h * c));
    const out = new Uint8Array(w * h * c);
    for (let y = 0; y < h; y++) out.set(data.subarray(y * step, y * step + w * c), y * w * c);
    return frame(out);
  }
  // Each output row: the sums of its k (or fewer, at the edge) input rows by output column and channel, then their
  // means; no division or branch per input pixel
  // Every index below is under its array's length, from the sizes they are made with
  const out = new Uint8Array(ow * oh * c);
  const sum = new Uint32Array(ow * c);
  for (let oy = 0; oy < oh; oy++) {
    sum.fill(0);
    const y1 = Math.min(h, oy * k + k);
    for (let y = oy * k; y < y1; y++) {
      let s = y * step;
      for (let o = 0, x = 0; o < ow; o++) {
        const xe = Math.min(w, x + k),
          d = o * c;
        if (c === 1) for (; x < xe; x++, s++) sum[d]! += data[s]!;
        else if (c === 3)
          for (; x < xe; x++, s += 3) {
            sum[d]! += data[s]!;
            sum[d + 1]! += data[s + 1]!;
            sum[d + 2]! += data[s + 2]!;
          }
        else
          for (; x < xe; x++, s += 4) {
            sum[d]! += data[s]!;
            sum[d + 1]! += data[s + 1]!;
            sum[d + 2]! += data[s + 2]!;
            sum[d + 3]! += data[s + 3]!;
          }
      }
    }
    const rows = y1 - oy * k;
    for (let o = 0; o < ow; o++) {
      const n = rows * (Math.min(w, o * k + k) - o * k),
        d = (oy * ow + o) * c;
      for (let i = 0; i < c; i++) out[d + i] = Math.round(sum[o * c + i]! / n);
    }
  }
  return { ...frame(out), of: [w, h] };
}

// The page's: a raw image's channels as RGBA, for a canvas
export function pixelsToRgba(f: ImageFrame): Exclude<ImageFrame, PixelFrame> {
  if (f.kind !== "pixels") return f;
  const n = f.width * f.height,
    d = f.data,
    out = new Uint8ClampedArray(n * 4);
  if (f.channels === 1)
    for (let i = 0, o = 0; i < n; i++, o += 4) {
      out[o] = out[o + 1] = out[o + 2] = d[i]!;
      out[o + 3] = 255;
    }
  else {
    const c = f.channels,
      r = f.bgr ? 2 : 0,
      bl = f.bgr ? 0 : 2;
    for (let i = 0, s = 0, o = 0; i < n; i++, s += c, o += 4) {
      out[o] = d[s + r]!;
      out[o + 1] = d[s + 1]!;
      out[o + 2] = d[s + bl]!;
      out[o + 3] = c === 4 ? d[s + 3]! : 255;
    }
  }
  const { data: _, channels: __, bgr: ___, kind: ____, ...rest } = f;
  return { ...rest, kind: "rgba", rgba: out };
}

function grey(w: number, h: number, k: number, enc: string, at: (x: number, y: number) => number): PixelFrame {
  const ow = Math.ceil(w / k),
    oh = Math.ceil(h / k);
  // The mean of each k × k block's finite values (NaN: none); the range over those means
  const v = new Float64Array(ow * oh),
    cnt = new Uint32Array(ow * oh);
  for (let y = 0; y < h; y++)
    for (let x = 0; x < w; x++) {
      const val = at(x, y);
      if (!Number.isFinite(val)) continue;
      const o = Math.floor(y / k) * ow + Math.floor(x / k);
      v[o]! += val;
      cnt[o]!++;
    }
  let lo = Infinity,
    hi = -Infinity;
  for (let i = 0; i < v.length; i++) {
    if (!cnt[i]) {
      v[i] = NaN;
      continue;
    }
    const mean = (v[i] = v[i]! / cnt[i]!);
    if (mean < lo) lo = mean;
    if (mean > hi) hi = mean;
  }
  if (lo > hi) lo = hi = 0;
  const span = hi - lo || 1;
  const out = new Uint8Array(v.length);
  for (let i = 0; i < v.length; i++) out[i] = Number.isFinite(v[i]) ? Math.round(((v[i]! - lo) / span) * 255) : 0;
  return { kind: "pixels", width: ow, height: oh, channels: 1, bgr: false, data: out, encoding: enc, range: [lo, hi] };
}

// A CompressedImage: its format names jpeg or png (as image_transport writes "rgb8; jpeg compressed bgr8")
export function compressedImage(m: { format: string; data: Uint8Array }): ImageFrame {
  const f = m.format.toLowerCase();
  const mime = /png/.test(f) ? "image/png" : /jpe?g/.test(f) ? "image/jpeg" : "";
  if (!mime) return { kind: "error", error: `format '${m.format}' is not shown (jpeg, png)` };
  // Its own buffer: a view goes to the page with all of the buffer it is in (a live channel's ring, the message)
  const d = m.data,
    whole = d.byteOffset === 0 && d.byteLength === d.buffer.byteLength;
  return { kind: "compressed", format: m.format, mime, data: whole ? d : d.slice() };
}
