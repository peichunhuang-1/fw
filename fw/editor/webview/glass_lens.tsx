// The magnifier: a glass lens over the canvas that draws what is under the pointer again at a zoom where its text
// reads, for when the whole graph is in view and its words are too small. It comes up while Alt (Option) is held,
// or stays up from its button among the zoom controls, and does not come up where the canvas's text reads already.
//
// The inside is drawn again, not enlarged: a copy of the canvas's viewport, scaled, so text stays sharp at any
// zoom. Only the rim is glass (it bends what is behind it); the inside is clear, with no frost and no tint, since
// text on frosted glass loses its contrast. It is jelly: it stretches as it moves and wobbles back when it stops. It takes no pointer: a click goes to the canvas beneath.

import { ControlButton, Controls, useStore, useStoreApi } from "@xyflow/react";
import type { FitViewOptions } from "@xyflow/react";
import { useEffect, useId, useRef, useState } from "react";
import { bezel, clampScale, flatness, jellyAtRest, jellyMatrix, jellyStep, jellyTarget, lensOffset, lensShown, lensZoom, shownZoom } from "./lens_math";
import type { Jelly } from "./lens_math";

const W = 320;
const H = 168;
const RADIUS = 34;
const BEZEL = 14;  // how far in from the edge the glass bends
const REFRACT = 14;  // how far, in px, it bends at the very edge (twice the most a pixel moves)
const GAP = 20;  // the Background's dot spacing, in flow units

let refractMap: string | null = null;

/** The displacement map of the rim, once: red and green hold where each pixel takes its colour from */
function mapUrl(): string {
  if (refractMap !== null) return refractMap;
  const c = document.createElement("canvas");
  c.width = W;
  c.height = H;
  const g = c.getContext("2d");
  if (!g) return (refractMap = "");
  const img = g.createImageData(W, H);
  for (let y = 0; y < H; y++) {
    for (let x = 0; x < W; x++) {
      const v = bezel(x + 0.5, y + 0.5, W, H, RADIUS, BEZEL);
      const i = (y * W + x) * 4;
      img.data[i] = Math.round(128 + 127 * v.x);
      img.data[i + 1] = Math.round(128 + 127 * v.y);
      img.data[i + 2] = 128;
      img.data[i + 3] = 255;
    }
  }
  g.putImageData(img, 0, 0);
  return (refractMap = c.toDataURL());
}

function Lens({ on }: { on: boolean }) {
  const store = useStoreApi();
  const domNode = useStore((s) => s.domNode);
  const filterId = `glass-lens-${useId().replace(/:/g, "")}`;
  const lensRef = useRef<HTMLDivElement>(null);
  const viewRef = useRef<HTMLDivElement>(null);
  const jellyRef = useRef<HTMLDivElement>(null);
  const live = useRef({
    on,
    pointer: null as { x: number; y: number } | null,
    last: null as { x: number; y: number; t: number } | null,
    speed: 0,
    vel: { x: 0, y: 0 },
    jelly: { x: 0, y: 0, vx: 0, vy: 0 } as Jelly,
    painted: 0,
    scale: 1,
    copy: null as HTMLElement | null,
    frame: 0,
    paint: () => {},
  });
  live.current.on = on;
  const [map, setMap] = useState("");
  useEffect(() => setMap(mapUrl()), []);

  // Where the pointer is, how fast it moves, and the wheel while Alt is held: always, so the lens is in place
  // the moment it comes up
  useEffect(() => {
    if (!domNode) return;
    const l = live.current;
    const kick = () => {
      if (l.frame === 0) l.frame = requestAnimationFrame(() => {
        l.frame = 0;
        l.paint();
      });
    };
    const onMove = (e: PointerEvent) => {
      const overPanel = e.target instanceof Element && e.target.closest(".react-flow__panel, .react-flow__minimap") !== null;
      const r = domNode.getBoundingClientRect();
      const p = { x: e.clientX - r.left, y: e.clientY - r.top };
      l.pointer = overPanel ? null : p;
      if (l.last && e.timeStamp > l.last.t) {
        const v = Math.hypot(p.x - l.last.x, p.y - l.last.y) / (e.timeStamp - l.last.t);
        const dt = e.timeStamp - l.last.t;
        l.speed = 0.6 * l.speed + 0.4 * v;
        l.vel = { x: 0.6 * l.vel.x + 0.4 * (p.x - l.last.x) / dt, y: 0.6 * l.vel.y + 0.4 * (p.y - l.last.y) / dt };
      }
      l.last = { ...p, t: e.timeStamp };
      if (l.on) kick();
    };
    const onLeave = () => {
      l.pointer = null;
      l.last = null;
      l.vel = { x: 0, y: 0 };
      l.jelly = { x: 0, y: 0, vx: 0, vy: 0 };
      kick();
    };
    const onWheel = (e: WheelEvent) => {
      if (!l.on || !e.altKey || !l.pointer) return;
      e.preventDefault();
      e.stopPropagation();  // the wheel sets the lens's zoom, not the canvas's
      l.scale = clampScale(l.scale * Math.exp(-e.deltaY * 0.0015));
      kick();
    };
    domNode.addEventListener("pointermove", onMove, { passive: true });
    domNode.addEventListener("pointerleave", onLeave);
    domNode.addEventListener("wheel", onWheel, { capture: true, passive: false });
    const unsubscribe = store.subscribe(() => l.on && kick());  // a pan or a zoom moves what is under the lens
    l.paint = () => {
      const lens = lensRef.current;
      const view = viewRef.current;
      const jelly = jellyRef.current;
      if (!lens || !view || !jelly) return;
      const now = performance.now();
      const dt = l.painted === 0 ? 16 : now - l.painted;
      l.painted = now;
      const shown = l.on && l.pointer !== null && l.copy !== null;
      lens.classList.toggle("on", shown);
      if (!shown || !l.pointer || !l.copy) return;
      const [tx, ty, zoom] = store.getState().transform;
      const at = { x: (l.pointer.x - tx) / zoom, y: (l.pointer.y - ty) / zoom };
      const flat = flatness(l.speed);
      const z = shownZoom(zoom, lensZoom(zoom, l.scale), flat);
      const o = lensOffset(at, z, W, H);
      l.copy.style.transform = `translate(${o.x}px, ${o.y}px) scale(${z})`;
      const gap = GAP * z;
      view.style.backgroundSize = `${gap}px ${gap}px`;
      view.style.backgroundPosition = `${o.x % gap}px ${o.y % gap}px`;
      lens.style.transform = `translate(${l.pointer.x - W / 2}px, ${l.pointer.y - H / 2}px)`;
      // At rest the speed falls to nothing, a frame at a time: the lens comes back to full, and the jelly round
      const resting = !l.last || now - l.last.t > 50;
      if (resting) {
        l.speed *= 0.8;
        l.vel = { x: l.vel.x * 0.7, y: l.vel.y * 0.7 };
      }
      l.jelly = jellyStep(l.jelly, jellyTarget(l.vel.x, l.vel.y), dt);
      if (l.speed > 0.01 || !jellyAtRest(l.jelly)) {
        jelly.style.transform = `matrix(${jellyMatrix(l.jelly).join(", ")}, 0, 0)`;
        kick();
      } else {
        // At rest exactly round: a trace of a stretch left in the matrix would blur the text a little
        l.jelly = { x: 0, y: 0, vx: 0, vy: 0 };
        jelly.style.transform = "";
        l.painted = 0;
      }
    };
    return () => {
      domNode.removeEventListener("pointermove", onMove);
      domNode.removeEventListener("pointerleave", onLeave);
      domNode.removeEventListener("wheel", onWheel, { capture: true });
      unsubscribe();
      if (l.frame !== 0) cancelAnimationFrame(l.frame);
      l.frame = 0;
    };
  }, [domNode, store]);

  // While up, the inside is a copy of the viewport, made again whenever the canvas changes
  useEffect(() => {
    const l = live.current;
    const source = domNode?.querySelector<HTMLElement>(".react-flow__viewport");
    const view = viewRef.current;
    if (!on || !source || !view) {
      l.paint();
      return;
    }
    let pending = 0;
    const copy = () => {
      pending = 0;
      const c = source.cloneNode(true) as HTMLElement;
      // A copy is no second of anything: no ids for a test or a label to find twice
      c.removeAttribute("id");
      c.querySelectorAll("[id]").forEach((e) => e.removeAttribute("id"));
      c.classList.add("glass-lens-copy");
      view.replaceChildren(c);
      l.copy = c;
      l.paint();
    };
    copy();
    // The viewport's own transform is the pan and the zoom, which the lens follows without a new copy
    const watch = new MutationObserver((records) => {
      if (pending === 0 && records.some((r) => r.target !== source)) pending = requestAnimationFrame(copy);
    });
    watch.observe(source, { subtree: true, childList: true, attributes: true, characterData: true });
    return () => {
      watch.disconnect();
      if (pending !== 0) cancelAnimationFrame(pending);
      l.copy = null;
      l.paint();
    };
  }, [on, domNode]);

  return (
    <div ref={lensRef} className="glass-lens" aria-hidden="true" style={{ width: W, height: H }}>
      <svg className="glass-lens-defs" width="0" height="0">
        <filter id={filterId} x="0" y="0" width={W} height={H} filterUnits="userSpaceOnUse" colorInterpolationFilters="sRGB">
          <feImage href={map} x="0" y="0" width={W} height={H} preserveAspectRatio="none" result="map" />
          <feDisplacementMap in="SourceGraphic" in2="map" scale={REFRACT} xChannelSelector="R" yChannelSelector="G" />
        </filter>
      </svg>
      <div ref={jellyRef} className="glass-lens-jelly">
        <div className="glass-lens-body" style={{ borderRadius: RADIUS }}>
          <div ref={viewRef} className="glass-lens-view" />
          <div className="glass-lens-rim" style={map ? { backdropFilter: `url(#${filterId})` } : undefined} />
        </div>
      </div>
    </div>
  );
}

function LensIcon() {
  return (
    <svg viewBox="0 0 16 16" aria-hidden="true">
      <circle cx="6.5" cy="6.5" r="4.6" fill="none" stroke="currentColor" strokeWidth="1.7" />
      <path d="M10 10l4.2 4.2" fill="none" stroke="currentColor" strokeWidth="1.9" strokeLinecap="round" />
    </svg>
  );
}

/** The zoom controls, with the magnifier's button among them, and the magnifier */
// fit: what the fit button fits with, as the canvas does
export function GlassControls({ fit }: { fit?: FitViewOptions } = {}) {
  const [pinned, setPinned] = useState(false);
  const [held, setHeld] = useState(false);
  const readable = !lensShown(useStore((s) => s.transform[2]));
  useEffect(() => {
    const down = (e: KeyboardEvent) => e.key === "Alt" && setHeld(true);
    const up = (e: KeyboardEvent) => e.key === "Alt" && setHeld(false);
    const away = () => setHeld(false);  // an Alt let go in another window never comes here
    window.addEventListener("keydown", down);
    window.addEventListener("keyup", up);
    window.addEventListener("blur", away);
    return () => {
      window.removeEventListener("keydown", down);
      window.removeEventListener("keyup", up);
      window.removeEventListener("blur", away);
    };
  }, []);
  return (
    <>
      <Controls showInteractive={false} fitViewOptions={fit}>
        <ControlButton
          className={`glass-lens-toggle${pinned ? " on" : ""}`}
          title={readable
            ? "Magnifier: the text reads at this zoom; it comes up when zoomed out"
            : "Magnifier: hold Alt (Option) to look, or click to keep it up; Alt with the wheel sets its zoom"}
          aria-label="Magnifier"
          aria-pressed={pinned}
          onClick={() => setPinned((p) => !p)}
        >
          <LensIcon />
        </ControlButton>
      </Controls>
      <Lens on={(pinned || held) && !readable} />
    </>
  );
}
