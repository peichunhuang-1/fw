// sensor_msgs PointCloud2 for the 3D panel (§6 M9 S4-6): x / y / z and one field to colour by, as Float32Arrays,
// sampled evenly above a limit

export interface PointField {
  name: string;
  offset: number;
  datatype: number;
  count: number;
}

export interface Cloud {
  header?: { frame_id?: string };
  height: number;
  width: number;
  fields: PointField[];
  is_bigendian: boolean;
  point_step: number;
  row_step: number;
  data: Uint8Array;
}

export type CloudFrame =
  | { kind: "points"; xyz: Float32Array; color?: Float32Array; colorField: string; fields: string[]; count: number; total: number;
      range?: [number, number] }
  | { kind: "error"; error: string };

export const MAX_POINTS = 2_000_000;

const TYPES: Record<number, { name: string; size: number; get: (v: DataView, o: number) => number }> = {
  1: { name: "INT8", size: 1, get: (v, o) => v.getInt8(o) },
  2: { name: "UINT8", size: 1, get: (v, o) => v.getUint8(o) },
  3: { name: "INT16", size: 2, get: (v, o) => v.getInt16(o, true) },
  4: { name: "UINT16", size: 2, get: (v, o) => v.getUint16(o, true) },
  5: { name: "INT32", size: 4, get: (v, o) => v.getInt32(o, true) },
  6: { name: "UINT32", size: 4, get: (v, o) => v.getUint32(o, true) },
  7: { name: "FLOAT32", size: 4, get: (v, o) => v.getFloat32(o, true) },
  8: { name: "FLOAT64", size: 8, get: (v, o) => v.getFloat64(o, true) },
};

// The fields that can colour the points: one number each, of a known type
export function colorFields(c: Cloud): string[] {
  return c.fields.filter((f) => TYPES[f.datatype]).map((f) => f.name);
}

// colorField "": none; undefined: intensity if there is one, else the first other field (else z)
export function cloudPoints(c: Cloud, colorField?: string, max = MAX_POINTS): CloudFrame {
  if (c.is_bigendian) return { kind: "error", error: "a big-endian cloud is not shown" };
  const field = (n: string) => c.fields.find((f) => f.name === n);
  const axes = ["x", "y", "z"].map(field);
  const missing = ["x", "y", "z"].filter((_, i) => !axes[i]);
  if (missing.length) return { kind: "error", error: `no ${missing.join(", ")} field (fields: ${c.fields.map((f) => f.name).join(", ") || "none"})` };
  for (const f of axes) if (f!.datatype !== 7 && f!.datatype !== 8)
    return { kind: "error", error: `${f!.name} is ${TYPES[f!.datatype]?.name ?? `type ${f!.datatype}`}: only FLOAT32 and FLOAT64 positions are shown` };
  const others = colorFields(c);
  const pick = colorField ?? (others.includes("intensity") ? "intensity" : others.find((f) => !["x", "y", "z"].includes(f)) ?? "z");
  const cf = pick ? field(pick) : undefined;
  if (pick && !cf) return { kind: "error", error: `no field '${pick}' to colour by` };
  if (cf && !TYPES[cf.datatype]) return { kind: "error", error: `${cf.name} is of type ${cf.datatype}, which is not known` };
  const total = c.width * c.height;
  const step = c.point_step;
  const need = (c.height - 1) * c.row_step + c.width * step;
  if (total > 0 && c.data.length < need) return { kind: "error", error: `${c.data.length} bytes do not hold ${c.width}×${c.height} points of ${step} bytes` };
  const count = Math.min(total, max);
  const xyz = new Float32Array(count * 3);
  const color = cf ? new Float32Array(count) : undefined;
  const v = new DataView(c.data.buffer, c.data.byteOffset, c.data.byteLength);
  const getters = axes.map((f) => [TYPES[f!.datatype].get, f!.offset] as const);
  const cg = cf ? [TYPES[cf.datatype].get, cf.offset] as const : undefined;
  let lo = Infinity, hi = -Infinity;
  for (let i = 0; i < count; i++) {
    const k = count === total ? i : Math.floor((i * total) / count);
    const row = Math.floor(k / c.width), col = k % c.width;
    const o = row * c.row_step + col * step;
    for (let a = 0; a < 3; a++) xyz[i * 3 + a] = getters[a][0](v, o + getters[a][1]);
    if (cg) {
      const x = cg[0](v, o + cg[1]);
      color![i] = x;
      if (Number.isFinite(x)) {
        if (x < lo) lo = x;
        if (x > hi) hi = x;
      }
    }
  }
  return { kind: "points", xyz, color, colorField: cf?.name ?? "", fields: others, count, total, ...(color && lo <= hi ? { range: [lo, hi] as [number, number] } : {}) };
}
