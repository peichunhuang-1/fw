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
  | { kind: "rgba"; width: number; height: number; rgba: Uint8ClampedArray; encoding: string; range?: [number, number] }
  | { kind: "compressed"; format: string; mime: string; data: Uint8Array }
  | { kind: "error"; error: string };

export const IMAGE_ENCODINGS = ["rgb8", "bgr8", "rgba8", "bgra8", "mono8", "mono16", "16UC1", "32FC1"];

// The image as RGBA; 16-bit and float ones scaled by their own min / max to grey, with that range (S4-5)
export function imageToRgba(m: RawImage): ImageFrame {
  const { width: w, height: h, encoding: enc, step } = m;
  const data = m.data;
  const px = w * h;
  const bpp: Record<string, number> = { rgb8: 3, bgr8: 3, rgba8: 4, bgra8: 4, mono8: 1, "8UC1": 1, mono16: 2, "16UC1": 2, "32FC1": 4 };
  const b = bpp[enc];
  if (b === undefined) return { kind: "error", error: `encoding '${enc}' is not shown (shown: ${IMAGE_ENCODINGS.join(", ")})` };
  if (!(w > 0 && h > 0)) return { kind: "error", error: `an empty image (${w}×${h})` };
  if (step < w * b || data.length < step * (h - 1) + w * b)
    return { kind: "error", error: `${data.length} bytes do not hold ${w}×${h} ${enc} with a step of ${step}` };
  const out = new Uint8ClampedArray(px * 4);
  const big = !!m.is_bigendian;
  const view = new DataView(data.buffer, data.byteOffset, data.byteLength);
  if (b >= 3 || b === 1) {
    if (enc === "32FC1") return grey(w, h, out, enc, (x, y) => view.getFloat32(y * step + x * 4, !big));
    const [r, g, bl, a] = enc.startsWith("bgr") ? [2, 1, 0, 3] : [0, 1, 2, 3];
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
  return grey(w, h, out, enc, (x, y) => view.getUint16(y * step + x * 2, !big));
}

function grey(w: number, h: number, out: Uint8ClampedArray, enc: string, at: (x: number, y: number) => number): ImageFrame {
  const v = new Float64Array(w * h);
  let lo = Infinity, hi = -Infinity;
  for (let y = 0; y < h; y++)
    for (let x = 0; x < w; x++) {
      const k = at(x, y);
      v[y * w + x] = k;
      if (Number.isFinite(k)) {
        if (k < lo) lo = k;
        if (k > hi) hi = k;
      }
    }
  if (lo > hi) lo = hi = 0;
  const span = hi - lo || 1;
  for (let i = 0; i < v.length; i++) {
    const g = Number.isFinite(v[i]) ? ((v[i] - lo) / span) * 255 : 0;
    out[i * 4] = out[i * 4 + 1] = out[i * 4 + 2] = g;
    out[i * 4 + 3] = 255;
  }
  return { kind: "rgba", width: w, height: h, rgba: out, encoding: enc, range: [lo, hi] };
}

// A CompressedImage: its format names jpeg or png (as image_transport writes "rgb8; jpeg compressed bgr8")
export function compressedImage(m: { format: string; data: Uint8Array }): ImageFrame {
  const f = m.format.toLowerCase();
  const mime = /png/.test(f) ? "image/png" : /jpe?g/.test(f) ? "image/jpeg" : "";
  if (!mime) return { kind: "error", error: `format '${m.format}' is not shown (jpeg, png)` };
  return { kind: "compressed", format: m.format, mime, data: m.data };
}
