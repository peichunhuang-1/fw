// sensor_msgs PointCloud2 for the 3D panel: x / y / z and one field to colour by, as Float32Arrays,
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
  | {
      kind: "points";
      xyz: Float32Array;
      color?: Float32Array;
      colorField: string;
      fields: string[];
      count: number;
      total: number;
      range?: [number, number];
    }
  | { kind: "error"; error: string }
  | PackedCloud;

// The points as sent to the page (packCloud): positions as 16-bit steps over the points' own box (lo + q * step per
// axis), or as they are when that box is too wide for steps of 1 cm; the colour field as 16-bit steps over its range.
// Points with a position that is not a finite number are left out (they are not drawn).
export interface PackedCloud {
  kind: "packed";
  q?: Int16Array; // x y z per point, set unless xyz is
  xyz?: Float32Array;
  lo: [number, number, number];
  step: [number, number, number];
  color?: Uint16Array;
  colorLo: number;
  colorStep: number;
  colorField: string;
  fields: string[];
  count: number;
  total: number;
  range?: [number, number];
}

const PACK_STEPS = 65535;
const PACK_MAX_STEP = 0.01; // m: a box wider than 655 m keeps its positions as Float32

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
function colorFields(c: Cloud): string[] {
  return c.fields.filter((f) => TYPES[f.datatype]).map((f) => f.name);
}

// colorField "": none; undefined: intensity if there is one, else the first other field (else z)
export function cloudPoints(c: Cloud, colorField?: string, max = MAX_POINTS): CloudFrame {
  if (c.is_bigendian) return { kind: "error", error: "a big-endian cloud is not shown" };
  const field = (n: string) => c.fields.find((f) => f.name === n);
  const axes = ["x", "y", "z"].map(field);
  const missing = ["x", "y", "z"].filter((_, i) => !axes[i]);
  if (missing.length)
    return {
      kind: "error",
      error: `no ${missing.join(", ")} field (fields: ${c.fields.map((f) => f.name).join(", ") || "none"})`,
    };
  for (const f of axes)
    if (f!.datatype !== 7 && f!.datatype !== 8)
      return {
        kind: "error",
        error: `${f!.name} is ${TYPES[f!.datatype]?.name ?? `type ${f!.datatype}`}: only FLOAT32 and FLOAT64 positions are shown`,
      };
  const others = colorFields(c);
  const pick =
    colorField ??
    (others.includes("intensity") ? "intensity" : (others.find((f) => !["x", "y", "z"].includes(f)) ?? "z"));
  const cf = pick ? field(pick) : undefined;
  if (pick && !cf) return { kind: "error", error: `no field '${pick}' to colour by` };
  if (cf && !TYPES[cf.datatype])
    return { kind: "error", error: `${cf.name} is of type ${cf.datatype}, which is not known` };
  // Each field read below has a type known: an axis's is FLOAT32 or FLOAT64, the colour's was checked
  const typeOf = (f: (typeof c.fields)[number]) => TYPES[f.datatype]!;
  const total = c.width * c.height;
  const step = c.point_step;
  // A field must lie within its point: read past it, the last points run off the data (a RangeError, not a frame)
  for (const f of cf ? [...axes, cf] : axes)
    if (f!.offset + typeOf(f!).size > step)
      return { kind: "error", error: `${f!.name} at byte ${f!.offset} does not fit in a point of ${step} bytes` };
  const need = (c.height - 1) * c.row_step + c.width * step;
  if (total > 0 && c.data.length < need)
    return {
      kind: "error",
      error: `${c.data.length} bytes do not hold ${c.width}×${c.height} points of ${step} bytes`,
    };
  const count = Math.min(total, max);
  const xyz = new Float32Array(count * 3);
  const color = cf ? new Float32Array(count) : undefined;
  const v = new DataView(c.data.buffer, c.data.byteOffset, c.data.byteLength);
  const getters = axes.map((f) => [typeOf(f!).get, f!.offset] as const);
  const cg = cf ? ([typeOf(cf).get, cf.offset] as const) : undefined;
  let lo = Infinity,
    hi = -Infinity;
  for (let i = 0; i < count; i++) {
    const k = count === total ? i : Math.floor((i * total) / count);
    const row = Math.floor(k / c.width),
      col = k % c.width;
    const o = row * c.row_step + col * step;
    for (let a = 0; a < 3; a++) {
      const [get, at] = getters[a]!; // x, y and z
      xyz[i * 3 + a] = get(v, o + at);
    }
    if (cg) {
      const x = cg[0](v, o + cg[1]);
      color![i] = x;
      if (Number.isFinite(x)) {
        if (x < lo) lo = x;
        if (x > hi) hi = x;
      }
    }
  }
  return {
    kind: "points",
    xyz,
    color,
    colorField: cf?.name ?? "",
    fields: others,
    count,
    total,
    ...(color && lo <= hi ? { range: [lo, hi] as [number, number] } : {}),
  };
}

// The points in half the bytes or less (16 per point as Float32, 8 packed): over a slow link a cloud is that much
// sooner on the page
export function packCloud(c: CloudFrame): CloudFrame {
  if (c.kind !== "points") return c;
  const n = c.count,
    p = c.xyz;
  let m = 0,
    all = true;
  let lx = Infinity,
    ly = Infinity,
    lz = Infinity,
    hx = -Infinity,
    hy = -Infinity,
    hz = -Infinity;
  // Every index into p, keep, q, the colours and the steps below is under its length: n points, m of them kept
  for (let i = 0; i < n * 3; i += 3) {
    const x = p[i]!,
      y = p[i + 1]!,
      z = p[i + 2]!;
    if (x - x !== 0 || y - y !== 0 || z - z !== 0) {
      // NaN or infinite
      all = false;
      continue;
    }
    m++;
    if (x < lx) lx = x;
    if (x > hx) hx = x;
    if (y < ly) ly = y;
    if (y > hy) hy = y;
    if (z < lz) lz = z;
    if (z > hz) hz = z;
  }
  if (m === 0) lx = ly = lz = hx = hy = hz = 0;
  const lo: [number, number, number] = [lx, ly, lz];
  const step = [hx - lx, hy - ly, hz - lz].map((d) => d / PACK_STEPS || 1) as [number, number, number];
  const wide = step.some((s) => s > PACK_MAX_STEP);
  // Which points are kept (all, mostly)
  const keep = all ? undefined : new Uint32Array(m);
  if (keep) {
    let j = 0;
    for (let i = 0; i < n; i++) {
      const x = p[i * 3]!,
        y = p[i * 3 + 1]!,
        z = p[i * 3 + 2]!;
      if (!(x - x !== 0 || y - y !== 0 || z - z !== 0)) keep[j++] = i;
    }
  }
  let q: Int16Array | undefined, xyz: Float32Array | undefined;
  if (wide) {
    if (keep) {
      xyz = new Float32Array(m * 3);
      for (let j = 0; j < m; j++) xyz.set(p.subarray(keep[j]! * 3, keep[j]! * 3 + 3), j * 3);
    } else xyz = p;
  } else {
    q = new Int16Array(m * 3);
    const ix = 1 / step[0],
      iy = 1 / step[1],
      iz = 1 / step[2];
    for (let j = 0; j < m; j++) {
      const i = (keep ? keep[j]! : j) * 3,
        o = j * 3;
      q[o] = (((p[i]! - lx) * ix + 0.5) | 0) - 32768; // | 0 of what is not negative: its floor
      q[o + 1] = (((p[i + 1]! - ly) * iy + 0.5) | 0) - 32768;
      q[o + 2] = (((p[i + 2]! - lz) * iz + 0.5) | 0) - 32768;
    }
  }
  let color: Uint16Array | undefined;
  const [clo, chi] = c.range ?? [0, 0];
  const colorStep = (chi - clo) / PACK_STEPS || 1;
  if (c.color) {
    color = new Uint16Array(m);
    const inv = 1 / colorStep;
    for (let j = 0; j < m; j++) {
      const v = c.color[keep ? keep[j]! : j]!;
      color[j] = v - v === 0 ? (v - clo) * inv + 0.5 : 0;
    }
  }
  return {
    kind: "packed",
    ...(q ? { q } : { xyz }),
    lo: wide ? [0, 0, 0] : lo,
    step: wide ? [1, 1, 1] : step,
    ...(color ? { color } : {}),
    colorLo: clo,
    colorStep,
    colorField: c.colorField,
    fields: c.fields,
    count: m,
    total: c.total,
    ...(c.range ? { range: c.range } : {}),
  };
}

// The points again, on the page
export function unpackCloud(c: CloudFrame): CloudFrame {
  if (c.kind !== "packed") return c;
  const n = c.count;
  let xyz = c.xyz;
  if (!xyz) {
    xyz = new Float32Array(n * 3);
    const q = c.q!;
    for (let i = 0; i < n * 3; i++) {
      const a = i % 3; // lo and step have one for each axis, q three for each point
      xyz[i] = c.lo[a]! + (q[i]! + 32768) * c.step[a]!;
    }
  }
  let color: Float32Array | undefined;
  if (c.color) {
    color = new Float32Array(n);
    for (let i = 0; i < n; i++) color[i] = c.colorLo + c.color[i]! * c.colorStep;
  }
  return {
    kind: "points",
    xyz,
    ...(color ? { color } : {}),
    colorField: c.colorField,
    fields: c.fields,
    count: n,
    total: c.total,
    ...(c.range ? { range: c.range } : {}),
  };
}
