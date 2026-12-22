// Precision optical loupe over the canvas: re-renders the viewport around the pointer at readable scale when the
// whole graph is zoomed out. Hold Alt (Option) to inspect or toggle from the zoom controls; Alt + wheel adjusts zoom.
// Uses crisp flat optics with a subtle crosshair and live magnification readout — zero jelly stretch or bouncy spring.

import type { FitViewOptions } from "@xyflow/react";
import { ControlButton, Controls, useStore, useStoreApi } from "@xyflow/react";
import { useEffect, useRef, useState } from "react";
import { Icon } from "../../shared/icons";
import { clampScale, flatness, lensOffset, lensShown, lensZoom, shownZoom } from "./lens_math";

const W = 320;
const H = 168;
const GAP = 20; // Background dot spacing in flow units

function Lens({ on }: { on: boolean }) {
  const store = useStoreApi();
  const domNode = useStore((s) => s.domNode);
  const lensRef = useRef<HTMLDivElement>(null);
  const viewRef = useRef<HTMLDivElement>(null);
  const readoutRef = useRef<HTMLSpanElement>(null);
  const live = useRef({
    on,
    pointer: null as { x: number; y: number } | null,
    last: null as { x: number; y: number; t: number } | null,
    speed: 0,
    scale: 1,
    copy: null as HTMLElement | null,
    frame: 0,
    paint: () => {},
  });
  live.current.on = on;

  useEffect(() => {
    if (!domNode) return;
    const l = live.current;
    const kick = () => {
      if (l.frame === 0)
        l.frame = requestAnimationFrame(() => {
          l.frame = 0;
          l.paint();
        });
    };
    const onMove = (e: PointerEvent) => {
      const overPanel =
        e.target instanceof Element && e.target.closest(".react-flow__panel, .react-flow__minimap") !== null;
      const r = domNode.getBoundingClientRect();
      const p = { x: e.clientX - r.left, y: e.clientY - r.top };
      l.pointer = overPanel ? null : p;
      if (l.last && e.timeStamp > l.last.t) {
        const v = Math.hypot(p.x - l.last.x, p.y - l.last.y) / (e.timeStamp - l.last.t);
        l.speed = 0.6 * l.speed + 0.4 * v;
      }
      l.last = { ...p, t: e.timeStamp };
      if (l.on) kick();
    };
    const onLeave = () => {
      l.pointer = null;
      l.last = null;
      l.speed = 0;
      kick();
    };
    const onWheel = (e: WheelEvent) => {
      if (!l.on || !e.altKey || !l.pointer) return;
      e.preventDefault();
      e.stopPropagation();
      l.scale = clampScale(l.scale * Math.exp(-e.deltaY * 0.0015));
      kick();
    };
    domNode.addEventListener("pointermove", onMove, { passive: true });
    domNode.addEventListener("pointerleave", onLeave);
    domNode.addEventListener("wheel", onWheel, { capture: true, passive: false });
    const unsubscribe = store.subscribe(() => l.on && kick());
    l.paint = () => {
      const lens = lensRef.current;
      const view = viewRef.current;
      if (!lens || !view) return;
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
      if (readoutRef.current) readoutRef.current.textContent = `${(z / Math.max(zoom, 0.01)).toFixed(1)}×`;
      const now = performance.now();
      const resting = !l.last || now - l.last.t > 50;
      if (resting) l.speed *= 0.8;
      if (l.speed > 0.01) kick();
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
      c.removeAttribute("id");
      c.querySelectorAll("[id]").forEach((e) => e.removeAttribute("id"));
      c.classList.add("glass-lens-copy");
      view.replaceChildren(c);
      l.copy = c;
      l.paint();
    };
    copy();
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
      <div className="glass-lens-body">
        <div ref={viewRef} className="glass-lens-view" />
        <div className="glass-lens-reticle" />
        <span ref={readoutRef} className="glass-lens-readout" />
      </div>
    </div>
  );
}

/** Zoom controls with precision optical loupe toggle */
export function GlassControls({ fit }: { fit?: FitViewOptions } = {}) {
  const [pinned, setPinned] = useState(false);
  const [held, setHeld] = useState(false);
  const readable = !lensShown(useStore((s) => s.transform[2]));
  useEffect(() => {
    const down = (e: KeyboardEvent) => e.key === "Alt" && setHeld(true);
    const up = (e: KeyboardEvent) => e.key === "Alt" && setHeld(false);
    const away = () => setHeld(false);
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
          title={
            readable
              ? "Loupe: active when zoomed out (Alt to peek)"
              : "Loupe: hold Alt to peek or click to pin; Alt + wheel adjusts magnification"
          }
          aria-label="Magnifier"
          aria-pressed={pinned}
          onClick={() => setPinned((p) => !p)}
        >
          <Icon name="loupe" size={14} />
        </ControlButton>
      </Controls>
      <Lens on={(pinned || held) && !readable} />
    </>
  );
}
