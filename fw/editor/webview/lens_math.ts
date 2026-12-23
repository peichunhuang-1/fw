// The magnifier's numbers, apart from the page so the tests can reach them

/** Inside the lens the nodes are drawn at this zoom: nine tenths of their own size, where their text still reads */
export const READ_ZOOM = 0.9;
/** At this zoom and above the canvas's own text reads, and the lens does not come up */
export const SHOWN_BELOW = 0.8;
/** The lens always shows at least this much larger than the canvas around it */
const LEAST = 1.25;
/** The wheel, with the lens up, scales its zoom within these */
export const SCALE_MIN = 0.6;
export const SCALE_MAX = 3;

export const lensShown = (zoom: number) => zoom < SHOWN_BELOW;

/** The zoom inside the lens: the reading zoom times what the wheel set, never below LEAST times the canvas */
export const lensZoom = (zoom: number, scale: number) => Math.max(READ_ZOOM * scale, zoom * LEAST);

export const clampScale = (s: number) => Math.min(SCALE_MAX, Math.max(SCALE_MIN, s));

/**
 * Speed-coupled flattening (Gutwin 2002; Appert, Chapuis and Pietriga 2010): a lens that moves fast magnifies
 * less, so what is in it does not leap, and comes back to full once it rests. speed is in px per ms; the result,
 * from 0 at rest to 1 in a fast move, is how flat it goes.
 */
export const flatness = (speed: number) => Math.min(1, Math.max(0, (speed - 0.3) / 1.7));

/** The zoom shown, between the canvas's and the lens's, by how flat it is */
export const shownZoom = (zoom: number, lens: number, flat: number) => lens + (zoom - lens) * 0.4 * flat;

/**
 * Where the lens's inside maps to the canvas: screen = flow * z + offset, so the flow point under the pointer
 * (at, in flow coordinates) lies at the lens's centre (w/2, h/2).
 */
export const lensOffset = (at: { x: number; y: number }, z: number, w: number, h: number) => ({
  x: w / 2 - at.x * z,
  y: h / 2 - at.y * z,
});

/**
 * The refraction at a point of a rounded rectangle w by h, corner radius r, as the glass's edge bends it: a
 * vector, each part in [-1, 1], that points inward (where the pixel takes its colour from) and grows towards the
 * edge over the bezel's width. Zero inside the bezel, and outside the rectangle.
 */
export function bezel(x: number, y: number, w: number, h: number, r: number, width: number): { x: number; y: number } {
  const px = x - w / 2;
  const py = y - h / 2;
  const qx = Math.abs(px) - (w / 2 - r);
  const qy = Math.abs(py) - (h / 2 - r);
  let inside: number; // how far in from the edge
  let nx: number; // the outward normal
  let ny: number;
  if (qx > 0 && qy > 0) {
    const l = Math.hypot(qx, qy);
    inside = r - l;
    nx = qx / l;
    ny = qy / l;
  } else if (qx > qy) {
    inside = r - qx;
    nx = 1;
    ny = 0;
  } else {
    inside = r - qy;
    nx = 0;
    ny = 1;
  }
  if (inside < 0 || inside >= width) return { x: 0, y: 0 };
  const f = (1 - inside / width) ** 3; // soft inside, the bend kept close to the very edge
  return { x: -Math.sign(px) * nx * f, y: -Math.sign(py) * ny * f };
}

/**
 * The lens's jelly: moving, it stretches along the way it goes and draws in across it; stopping, a spring brings it
 * back past round and to rest, a wobble or two. d is the stretch (its length) along its direction, v how it changes.
 */
export interface Jelly {
  x: number;
  y: number;
  vx: number;
  vy: number;
}
export const JELLY_MAX = 0.1;
const JELLY_GAIN = 0.07; // stretch per px/ms of pointer speed
const JELLY_HZ = 3.2;
const JELLY_DAMPING = 0.3; // below 1, so it overshoots: the bounce

export function jellyTarget(vx: number, vy: number): { x: number; y: number } {
  const x = vx * JELLY_GAIN;
  const y = vy * JELLY_GAIN;
  const l = Math.hypot(x, y);
  return l > JELLY_MAX ? { x: (x * JELLY_MAX) / l, y: (y * JELLY_MAX) / l } : { x, y };
}

/** One frame of the spring, dt in ms (a long frame counts as a short one, so a stalled page does not fling it) */
export function jellyStep(j: Jelly, target: { x: number; y: number }, dt: number): Jelly {
  const s = Math.min(dt, 34) / 1000;
  const w = 2 * Math.PI * JELLY_HZ;
  const vx = j.vx + (w * w * (target.x - j.x) - 2 * JELLY_DAMPING * w * j.vx) * s;
  const vy = j.vy + (w * w * (target.y - j.y) - 2 * JELLY_DAMPING * w * j.vy) * s;
  return { x: j.x + vx * s, y: j.y + vy * s, vx, vy };
}

export const jellyAtRest = (j: Jelly) => Math.hypot(j.x, j.y) < 0.0015 && Math.hypot(j.vx, j.vy) < 0.01;

/** The CSS matrix(a, b, c, d) of the stretch: 1 + s along d, 1 / (1 + s) across it, so it keeps its area */
export function jellyMatrix(d: { x: number; y: number }): [number, number, number, number] {
  const s = Math.hypot(d.x, d.y);
  if (s < 1e-4) return [1, 0, 0, 1];
  const c = d.x / s;
  const n = d.y / s;
  const a = 1 + s;
  const b = 1 / a;
  return [a * c * c + b * n * n, (a - b) * c * n, (a - b) * c * n, a * n * n + b * c * c];
}
