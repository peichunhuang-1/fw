// sensor_msgs Image and CompressedImage for the image panel (§6 M9 S4-5): raw encodings to RGBA here, compressed
// ones left to the page's browser to decode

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
  | { kind: "rgba"; width: number; height: number; rgba: Uint8ClampedArray; encoding: string; range?: [number, number];
      of?: [number, number] }  // of: the image's own size, when made smaller
  | { kind: "compressed"; format: string; mime: string; data: Uint8Array }
  | { kind: "error"; error: string };

export const IMAGE_ENCODINGS = ["rgb8", "bgr8", "rgba8", "bgra8", "mono8", "mono16", "16UC1", "32FC1"];

// How many pixels a side of the image are made one (k × k averaged) for a panel showing it at width × height device
// pixels: as many as keep it at least that size, so nothing is lost on the screen; 1: as it is
export function imageScale(w: number, h: number, view: { width: number; height: number; full?: boolean } | undefined): number {
  if (!view || view.full || !(view.width > 0 && view.height > 0)) return 1;
  // Shown whole in the panel (contain), the image is scaled by the smaller of view / image: the larger of image / view
  return Math.max(1, Math.floor(Math.max(w / view.width, h / view.height)));
}

// The image as RGBA, each k × k pixels averaged into one (k = 1: as it is); 16-bit and float ones scaled by their own
// min / max to grey, with that range (S4-5). Made smaller here, only the pixels kept are written and sent: over a slow
// link (Remote SSH) a frame is that much sooner on the page.
export function imageToRgba(m: RawImage, k = 1): ImageFrame {
  const { width: w, height: h, encoding: enc, step } = m;
  const data = m.data;
  const bpp: Record<string, number> = { rgb8: 3, bgr8: 3, rgba8: 4, bgra8: 4, mono8: 1, "8UC1": 1, mono16: 2, "16UC1": 2, "32FC1": 4 };
  const b = bpp[enc];
  if (b === undefined) return { kind: "error", error: `encoding '${enc}' is not shown (shown: ${IMAGE_ENCODINGS.join(", ")})` };
  if (!(w > 0 && h > 0)) return { kind: "error", error: `an empty image (${w}×${h})` };
  if (step < w * b || data.length < step * (h - 1) + w * b)
    return { kind: "error", error: `${data.length} bytes do not hold ${w}×${h} ${enc} with a step of ${step}` };
  k = Math.max(1, Math.min(Math.floor(k) || 1, Math.max(w, h)));
  const ow = Math.ceil(w / k), oh = Math.ceil(h / k);
  const out = new Uint8ClampedArray(ow * oh * 4);
  const big = !!m.is_bigendian;
  const view = new DataView(data.buffer, data.byteOffset, data.byteLength);
  const sized = (f: ImageFrame) => (k > 1 && f.kind === "rgba" ? { ...f, of: [w, h] as [number, number] } : f);
  if (enc === "32FC1") return sized(grey(w, h, k, out, enc, (x, y) => view.getFloat32(y * step + x * 4, !big)));
  if (b === 2) return sized(grey(w, h, k, out, enc, (x, y) => view.getUint16(y * step + x * 2, !big)));
  const [r, g, bl, a] = enc.startsWith("bgr") ? [2, 1, 0, 3] : [0, 1, 2, 3];
  if (k === 1) {
    for (let y = 0; y < h; y++)
      for (let x = 0; x < w; x++) {
        const s = y * step + x * b, d = (y * w + x) * 4;
        if (b === 1) out[d] = out[d + 1] = out[d + 2] = data[s];
        else {
          out[d] = data[s + r];
          out[d + 1] = data[s + g];
          out[d + 2] = data[s + bl];
        }
        out[d + 3] = b === 4 ? data[s + a] : 255;
      }
    return { kind: "rgba", width: w, height: h, rgba: out, encoding: enc };
  }
  // Each output row: the sums of its k (or fewer, at the edge) input rows by output column, then their means; no
  // division or branch per input pixel
  const sum = new Uint32Array(ow * 3);
  const ch = b === 1 ? [0, 0, 0] : [r, g, bl];
  const c0 = ch[0], c1 = ch[1], c2 = ch[2];
  for (let oy = 0; oy < oh; oy++) {
    sum.fill(0);
    const y1 = Math.min(h, oy * k + k);
    for (let y = oy * k; y < y1; y++) {
      let s = y * step;
      for (let o = 0, x = 0; o < ow; o++) {
        const xe = Math.min(w, x + k);
        let s0 = 0, s1 = 0, s2 = 0;
        for (; x < xe; x++, s += b) {
          s0 += data[s + c0];
          s1 += data[s + c1];
          s2 += data[s + c2];
        }
        sum[o * 3] += s0;
        sum[o * 3 + 1] += s1;
        sum[o * 3 + 2] += s2;
      }
    }
    const rows = y1 - oy * k;
    for (let o = 0; o < ow; o++) {
      const n = rows * (Math.min(w, o * k + k) - o * k), d = (oy * ow + o) * 4;
      out[d] = sum[o * 3] / n;
      out[d + 1] = sum[o * 3 + 1] / n;
      out[d + 2] = sum[o * 3 + 2] / n;
      out[d + 3] = 255;
    }
  }
  if (b === 4) {  // the alpha's means
    for (let oy = 0; oy < oh; oy++)
      for (let o = 0; o < ow; o++) {
        let t = 0, n = 0;
        for (let y = oy * k; y < Math.min(h, oy * k + k); y++)
          for (let x = o * k; x < Math.min(w, o * k + k); x++, n++) t += data[y * step + x * 4 + a];
        out[(oy * ow + o) * 4 + 3] = t / n;
      }
  }
  return { kind: "rgba", width: ow, height: oh, rgba: out, encoding: enc, of: [w, h] };
}

function grey(w: number, h: number, k: number, out: Uint8ClampedArray, enc: string, at: (x: number, y: number) => number): ImageFrame {
  const ow = Math.ceil(w / k), oh = Math.ceil(h / k);
  // The mean of each k × k block's finite values (NaN: none); the range over those means
  const v = new Float64Array(ow * oh), cnt = new Uint32Array(ow * oh);
  for (let y = 0; y < h; y++)
    for (let x = 0; x < w; x++) {
      const val = at(x, y);
      if (!Number.isFinite(val)) continue;
      const o = Math.floor(y / k) * ow + Math.floor(x / k);
      v[o] += val;
      cnt[o]++;
    }
  let lo = Infinity, hi = -Infinity;
  for (let i = 0; i < v.length; i++) {
    if (!cnt[i]) {
      v[i] = NaN;
      continue;
    }
    v[i] /= cnt[i];
    if (v[i] < lo) lo = v[i];
    if (v[i] > hi) hi = v[i];
  }
  if (lo > hi) lo = hi = 0;
  const span = hi - lo || 1;
  for (let i = 0; i < v.length; i++) {
    const g = Number.isFinite(v[i]) ? ((v[i] - lo) / span) * 255 : 0;
    out[i * 4] = out[i * 4 + 1] = out[i * 4 + 2] = g;
    out[i * 4 + 3] = 255;
  }
  return { kind: "rgba", width: ow, height: oh, rgba: out, encoding: enc, range: [lo, hi] };
}

// A CompressedImage: its format names jpeg or png (as image_transport writes "rgb8; jpeg compressed bgr8")
export function compressedImage(m: { format: string; data: Uint8Array }): ImageFrame {
  const f = m.format.toLowerCase();
  const mime = /png/.test(f) ? "image/png" : /jpe?g/.test(f) ? "image/jpeg" : "";
  if (!mime) return { kind: "error", error: `format '${m.format}' is not shown (jpeg, png)` };
  return { kind: "compressed", format: m.format, mime, data: m.data };
}
