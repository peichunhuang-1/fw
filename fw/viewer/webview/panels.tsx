// The panels under the timeline: message tree, curves (uPlot), image, point cloud (three.js); each
// follows the one cursor, and says when it has drawn a frame so that the host sends the next
import { createContext, useContext, useEffect, useLayoutEffect, useRef, useState } from "react";
import * as THREE from "three";
import { OrbitControls } from "three/examples/jsm/controls/OrbitControls.js";
import uPlot from "uplot";
import { Icon } from "../../shared/icons";
import { downsample, type Shown } from "../src/core/fields";
import { pixelsToRgba } from "../src/core/image";
import { kindsFor } from "../src/core/kinds";
import type { ChannelView, FromPage, LayoutView, PanelFrame, PanelKind, PanelSpec } from "../src/protocol";
import "uplot/dist/uPlot.min.css";

export interface PanelEnv {
  post: (m: FromPage) => void;
  cursor: number; // ns from the start
  end: number;
  firstAt: Map<string, number>; // a topic's first message, ns from the start
  plots: PanelSpec[];
  xRange: [number, number] | null; // the plots' shared x range, s; null: the whole replay
  setXRange: (r: [number, number] | null) => void;
}

export const Env = createContext<PanelEnv>(null!);

const KIND_LABEL: Record<PanelKind, string> = { message: "Message", image: "Image", cloud: "3D", plot: "Plot" };
// Calibrated instrument trace colors: distinct without neon glare on either light or dark surfaces
const COLORS = ["#2f81f7", "#d29922", "#3fb950", "#e5534b", "#986ee2", "#39a8a0", "#c6842c", "#c96198"];
const secs = (ns: number) => (ns / 1e9).toFixed(3);
const PLOT_POINTS = 200_000; // a curve's points drawn at most (a live one is kept whole, MAX_PLOT_POINTS)
const VIEW_SETTLE_MS = 150; // a panel's size told the host once it stops changing

// The panel buttons of a topic
export function AddButtons({ topic, type }: { topic: string; type: string }) {
  const { post } = useContext(Env);
  return (
    <span className="add-buttons">
      {kindsFor(type).map((k) => (
        <button
          key={k}
          className="btn-compact"
          data-add={k}
          data-topic={topic}
          title={`Open ${KIND_LABEL[k]} panel for ${topic}`}
          onClick={() => post({ op: "addPanel", kind: k, topic })}
        >
          {KIND_LABEL[k]}
        </button>
      ))}
    </span>
  );
}

// The area: a toolbar to add panels and keep the layout, then the panels, one column or two by width
export function PanelArea({
  layout,
  frames,
  channels,
}: {
  layout: LayoutView | undefined;
  frames: Map<string, { seq: number; frame: PanelFrame }>;
  channels: ChannelView[];
}) {
  const { post } = useContext(Env);
  const topics = [...new Map(channels.filter((c) => !c.bt).map((c) => [c.topic, c.type])).entries()];
  const [topic, setTopic] = useState("");
  const pick = topic || topics[0]?.[0] || "";
  const dragged = useRef<string | null>(null);
  if (!layout) return null;
  const sourceText =
    layout.source === "personal" ? "Local layout" : layout.source === "project" ? "Project layout" : "Unsaved layout";
  return (
    <section className="panel-area">
      <div className="panel-bar">
        <span className="section-title">Panels</span>
        {topics.length > 0 && (
          <>
            <select
              id="add-topic"
              value={pick}
              onChange={(e) => setTopic(e.target.value)}
              title="Choose topic to inspect"
            >
              {topics.map(([t, ty]) => (
                <option key={t} value={t}>
                  {t} ({ty})
                </option>
              ))}
            </select>
            <AddButtons topic={pick} type={topics.find(([t]) => t === pick)?.[1] ?? ""} />
          </>
        )}
        <span className="grow" />
        <span className="layout-source" id="layout-source">
          {sourceText}
          {layout.skipped ? ` · ${layout.skipped} hidden (topic not in replay)` : ""}
        </span>
        <button
          id="save-layout"
          disabled={!layout.project}
          onClick={() => post({ op: "saveLayout" })}
          title={layout.project ? `Save layout to ${layout.project}` : "No project graph linked to this recording"}
        >
          Save layout
        </button>
        <button
          id="restore-layout"
          disabled={!layout.projectExists}
          onClick={() => post({ op: "restoreProject" })}
          title={layout.projectExists ? `Restore ${layout.project}` : "No saved project layout"}
        >
          Restore project
        </button>
      </div>
      {layout.panels.length === 0 && topics.length > 0 && (
        <div className="panels-empty" id="no-panels">
          Choose a topic above or click a channel on the timeline to open a panel
        </div>
      )}
      {layout.panels.length > 0 && (
        <div className="panels">
          {layout.panels.map((p, i) => (
            <div
              key={p.id}
              className="panel-slot"
              onDragOver={(e) => dragged.current && e.preventDefault()}
              onDrop={(e) => {
                e.preventDefault();
                if (dragged.current && dragged.current !== p.id) post({ op: "movePanel", id: dragged.current, to: i });
                dragged.current = null;
              }}
            >
              <Panel spec={p} entry={frames.get(p.id)} onDrag={(id) => (dragged.current = id)} />
            </div>
          ))}
        </div>
      )}
    </section>
  );
}

function Panel({
  spec,
  entry,
  onDrag,
}: {
  spec: PanelSpec;
  entry: { seq: number; frame: PanelFrame } | undefined;
  onDrag: (id: string | null) => void;
}) {
  const { post } = useContext(Env);
  const [height, setHeight] = useState(spec.height);
  useEffect(() => setHeight(spec.height), [spec.height]);
  const resize = (e: React.PointerEvent) => {
    const y0 = e.clientY,
      h0 = height;
    let h = h0;
    const move = (ev: PointerEvent) => setHeight((h = Math.max(120, h0 + ev.clientY - y0)));
    const up = () => {
      window.removeEventListener("pointermove", move);
      window.removeEventListener("pointerup", up);
      post({ op: "panel", id: spec.id, height: h });
    };
    window.addEventListener("pointermove", move);
    window.addEventListener("pointerup", up);
  };
  const title = spec.kind === "plot" ? (spec.series ?? []).map((s) => `${s.topic} ${s.field}`).join(", ") : spec.topic;
  return (
    <div className="panel" data-panel={spec.id} data-kind={spec.kind} style={{ height }}>
      <div
        className="panel-head"
        draggable
        onDragStart={() => onDrag(spec.id)}
        onDragEnd={() => onDrag(null)}
        title="Drag to reorder"
      >
        <span className="kind">{KIND_LABEL[spec.kind]}</span>
        <span className="panel-title">{title}</span>
        <button
          className="close"
          data-act="close-panel"
          title="Close panel"
          aria-label="Close panel"
          onClick={() => post({ op: "closePanel", id: spec.id })}
        >
          <Icon name="x" size={14} />
        </button>
      </div>
      <div className="panel-body">
        {spec.kind === "message" && <MessagePanel spec={spec} entry={entry} />}
        {spec.kind === "image" && <ImagePanel spec={spec} entry={entry} />}
        {spec.kind === "cloud" && <CloudPanel spec={spec} entry={entry} />}
        {spec.kind === "plot" && <PlotPanel spec={spec} entry={entry} />}
      </div>
      <div className="resize" onPointerDown={resize} title="Drag to resize" />
    </div>
  );
}

// The frame drawn: the host may send the next
function useDrawn(
  spec: PanelSpec,
  entry: { seq: number } | undefined,
  info: () => Record<string, number | string> | undefined,
  deps: unknown[],
) {
  const { post } = useContext(Env);
  useEffect(() => {
    if (!entry) return;
    const i = info();
    if (i) post({ op: "drawn", id: spec.id, seq: entry.seq, info: i });
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, deps);
}

// topic: with nothing by the cursor, where its first message is, one click away
function When({ at, stamp, topic }: { at: number | null; stamp?: number | null; topic?: string }) {
  const { cursor, firstAt, post } = useContext(Env);
  const first = topic === undefined ? undefined : firstAt.get(topic);
  if (at === null)
    return (
      <span className="when">
        No message at cursor
        {first !== undefined && first > cursor && (
          <button
            className="to-first"
            data-act="to-first"
            title="Seek to first message on this topic"
            onClick={() => post({ op: "seek", t: first })}
          >
            Jump to first (+{secs(first)} s)
          </button>
        )}
      </span>
    );
  return (
    <span className="when">
      logTime +{secs(at)} s ({secs(cursor - at)} s prior)
      {stamp !== undefined && stamp !== null ? ` · stamp +${secs(stamp)} s` : ""}
    </span>
  );
}

// ---- message tree

type Part = string | number;
const pathText = (parts: Part[]) => parts.map((p, i) => (typeof p === "number" ? `[${p}]` : i ? `.${p}` : p)).join("");
const isObj = (v: Shown): v is { [k: string]: Shown } =>
  typeof v === "object" && v !== null && !("$array" in v) && !("$bytes" in v) && !("$big" in v);

function formatNumber(n: number): string {
  if (!Number.isFinite(n) || Number.isInteger(n)) return String(n);
  const abs = Math.abs(n);
  if (abs === 0) return "0";
  if (abs < 1e-4 || abs >= 1e7) return n.toExponential(4);
  return Number(n.toFixed(5)).toString();
}

function leafText(v: Shown): { display: string; full?: string } {
  if (v === null) return { display: "null" };
  if (typeof v === "string") return { display: JSON.stringify(v) };
  if (typeof v === "number") {
    const full = String(v);
    const display = formatNumber(v);
    return display !== full ? { display, full } : { display };
  }
  if (typeof v !== "object") return { display: String(v) };
  if ("$big" in v) return { display: String(v.$big) };
  if ("$bytes" in v) return { display: `${v.$bytes} bytes` };
  return { display: "" };
}

const numeric = (v: Shown) =>
  typeof v === "number" || typeof v === "boolean" || (typeof v === "object" && v !== null && "$big" in v);

function MessagePanel({ spec, entry }: { spec: PanelSpec; entry: { seq: number; frame: PanelFrame } | undefined }) {
  const f = entry?.frame.kind === "message" ? entry.frame : undefined;
  useDrawn(spec, entry, () => (f ? { at: f.at ?? -1 } : undefined), [entry]);
  if (!f)
    return (
      <div className="note" style={{ padding: 12 }}>
        Reading…
      </div>
    );
  return (
    <div className="message">
      <div className="caption">
        <span>{f.type}</span> · <When at={f.at} topic={spec.topic} />
      </div>
      {f.error && (
        <div className="warn" style={{ padding: "4px 12px" }}>
          {f.error}
        </div>
      )}
      {f.at !== null && (
        <div className="tree">
          <Node name="" value={f.value} parts={[]} topic={spec.topic} depth={0} />
        </div>
      )}
    </div>
  );
}

function Node({
  name,
  value,
  parts,
  topic,
  depth,
}: {
  name: string;
  value: Shown;
  parts: Part[];
  topic: string;
  depth: number;
}) {
  const [open, setOpen] = useState(depth < 2);
  const [menu, setMenu] = useState(false);
  const { post, plots } = useContext(Env);
  const branch = isObj(value) || (typeof value === "object" && value !== null && "$array" in value);
  if (depth === 0 && isObj(value))
    return (
      <>
        {Object.entries(value).map(([k, v]) => (
          <Node key={k} name={k} value={v} parts={[k]} topic={topic} depth={1} />
        ))}
      </>
    );
  const field = pathText(parts);
  const kids = !branch
    ? []
    : isObj(value)
      ? Object.entries(value).map(([k, v]) => [k, v, [...parts, k]] as const)
      : (value as { $array: Shown[] }).$array.map((v, i) => [`[${i}]`, v, [...parts, i]] as const);
  const more = branch && !isObj(value) ? (value as { $more: number }).$more : 0;
  const len = branch && !isObj(value) ? (value as { $array: Shown[] }).$array.length + more : 0;
  const plot = (into?: string) => {
    setMenu(false);
    post({ op: "addPanel", kind: "plot", topic, field, into });
  };
  const leaf = !branch ? leafText(value) : null;
  return (
    <div className="node" data-field={field}>
      <div className="row" style={{ paddingLeft: (depth - 1) * 16 }}>
        {branch ? (
          <button className="twist" aria-expanded={open} onClick={() => setOpen(!open)}>
            <Icon name={open ? "chevronDown" : "chevronRight"} size={12} />
          </button>
        ) : (
          <span className="twist" />
        )}
        <span className="key">{name}</span>
        {branch ? (
          <span className="dim">{isObj(value) ? "" : `${len} items`}</span>
        ) : (
          <span className="val" title={leaf?.full}>
            {leaf?.display}
          </span>
        )}
        {numeric(value) && (
          <button
            className="plot-btn"
            data-act="plot"
            title={`Plot ${field}`}
            onClick={() => (plots.length ? setMenu(!menu) : plot())}
          >
            Plot
          </button>
        )}
      </div>
      {menu && (
        <div className="plot-menu" style={{ paddingLeft: (depth - 1) * 16 + 24 }}>
          <button data-act="plot-new" onClick={() => plot()}>
            New plot
          </button>
          {plots.map((p) => (
            <button key={p.id} data-act="plot-into" data-into={p.id} onClick={() => plot(p.id)}>
              Add to {(p.series ?? []).map((s) => s.field).join(", ")}
            </button>
          ))}
        </div>
      )}
      {branch &&
        open &&
        kids.map(([k, v, p]) => <Node key={k} name={k} value={v} parts={[...p]} topic={topic} depth={depth + 1} />)}
      {branch && open && more > 0 && (
        <div className="dim" style={{ paddingLeft: depth * 16 + 24 }}>
          … {more} more
        </div>
      )}
    </div>
  );
}

// ---- curves

function useWidth(ref: React.RefObject<HTMLElement | null>): number {
  const [w, setW] = useState(400);
  useLayoutEffect(() => {
    const el = ref.current;
    if (!el) return;
    const ro = new ResizeObserver(() => setW(el.clientWidth));
    ro.observe(el);
    setW(el.clientWidth);
    return () => ro.disconnect();
  }, [ref]);
  return w;
}

// The size the panel shows its frame at, told the host (in CSS pixels: on a dense screen an image is sent at half its
// pixels a side, a quarter of the bytes, until zoomed in): it sends an image no larger and a cloud of no more points
// than that shows (full: as they are); the first at once, then once a resize settles
function usePanelView(id: string, ref: React.RefObject<HTMLElement | null>, full: boolean, deps: unknown[]) {
  const { post } = useContext(Env);
  const [size, setSize] = useState<[number, number]>([0, 0]);
  const told = useRef(false);
  useLayoutEffect(() => {
    const el = ref.current;
    if (!el) return;
    const read = () => setSize([el.clientWidth, el.clientHeight]);
    const ro = new ResizeObserver(read);
    ro.observe(el);
    read();
    return () => ro.disconnect();
  }, [ref]);
  useEffect(() => {
    if (!(size[0] > 0 && size[1] > 0)) return;
    const tell = () => post({ op: "view", id, view: { width: size[0], height: size[1], full } });
    if (!told.current) {
      told.current = true;
      tell();
      return;
    }
    const t = setTimeout(tell, VIEW_SETTLE_MS);
    return () => clearTimeout(t);
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [size[0], size[1], full, ...deps]);
}

function cssVar(name: string, fallback: string): string {
  return getComputedStyle(document.body).getPropertyValue(name).trim() || fallback;
}

function PlotPanel({ spec, entry }: { spec: PanelSpec; entry: { seq: number; frame: PanelFrame } | undefined }) {
  const env = useContext(Env);
  const box = useRef<HTMLDivElement>(null);
  const plotRef = useRef<uPlot | null>(null);
  const cursorRef = useRef(env.cursor);
  const rangeRef = useRef(env.xRange);
  const width = useWidth(box);
  const f = entry?.frame.kind === "plot" ? entry.frame : undefined;
  const ready = f && !f.progress ? f : undefined;
  const full = (): [number, number] => [0, env.end / 1e9 || 1];
  // One uPlot per set of series; the x range and the cursor line come from the page (shared by every plot)
  useEffect(() => {
    const el = box.current;
    if (!el || !ready) return;
    const good = ready.series
      .filter((s) => !s.error)
      .map((s) => (s.x.length > PLOT_POINTS ? { ...s, ...downsample(s.x, s.y, PLOT_POINTS) } : s));
    const data =
      good.length === 1
        ? ([good[0]!.x, good[0]!.y] as uPlot.AlignedData)
        : good.length
          ? uPlot.join(good.map((s) => [s.x, s.y] as uPlot.AlignedData))
          : ([[], []] as unknown as uPlot.AlignedData);
    const fg = cssVar("--vscode-descriptionForeground", "#888");
    const isDark =
      document.body.classList.contains("vscode-dark") || document.body.classList.contains("vscode-high-contrast");
    const grid = isDark ? "rgba(255, 255, 255, 0.08)" : "rgba(0, 0, 0, 0.08)";
    const monoFont = `11px ${cssVar("--vscode-editor-font-family", "monospace")}`;
    let applying = false;
    let down: [number, number] | null = null;
    const u = new uPlot(
      {
        width: Math.max(200, el.clientWidth - 16),
        height: Math.max(80, el.clientHeight - 8),
        scales: { x: { time: false, auto: false } },
        legend: { show: false },
        series: [
          { label: "s" },
          ...good.map((s, i) => ({
            label: `${s.topic} ${s.field}`,
            stroke: COLORS[i % COLORS.length],
            width: 1.5,
            spanGaps: true,
            points: { show: false },
          })),
        ],
        axes: [
          { stroke: fg, font: monoFont, grid: { stroke: grid, width: 1 }, ticks: { stroke: grid, width: 1, size: 4 } },
          {
            stroke: fg,
            font: monoFont,
            grid: { stroke: grid, width: 1 },
            ticks: { stroke: grid, width: 1, size: 4 },
            size: 56,
          },
        ],
        cursor: { drag: { x: true, y: false, setScale: true }, bind: { dblclick: () => null } },
        hooks: {
          setScale: [
            (u, key) => {
              if (key !== "x" || applying) return;
              const r: [number, number] = [u.scales.x?.min ?? 0, u.scales.x?.max ?? 1];
              env.setXRange(r);
            },
          ],
          draw: [
            (u) => {
              const x = u.valToPos(cursorRef.current / 1e9, "x", true);
              const ctx = u.ctx;
              ctx.save();
              ctx.strokeStyle = cssVar("--vscode-errorForeground", "#e5534b");
              ctx.lineWidth = 1.5 * devicePixelRatio;
              ctx.beginPath();
              ctx.moveTo(x, u.bbox.top);
              ctx.lineTo(x, u.bbox.top + u.bbox.height);
              ctx.stroke();
              ctx.restore();
            },
          ],
        },
      },
      data,
      el,
    );
    const apply = (r: [number, number]) => {
      applying = true;
      u.setScale("x", { min: r[0], max: r[1] });
      applying = false;
    };
    apply(rangeRef.current ?? full());
    (u as unknown as { applyRange: typeof apply }).applyRange = apply;
    u.over.addEventListener("pointerdown", (e) => (down = [e.clientX, e.clientY]));
    u.over.addEventListener("click", (e) => {
      if (down && Math.hypot(e.clientX - down[0], e.clientY - down[1]) > 3) return;
      const t = u.posToVal(u.cursor.left ?? 0, "x");
      if (Number.isFinite(t)) env.post({ op: "seek", t: Math.max(0, Math.min(env.end, t * 1e9)) });
    });
    u.over.addEventListener("dblclick", () => env.setXRange(null));
    plotRef.current = u;
    const kept = ready.series.filter((s) => !s.error); // as kept, before drawn downsampled
    env.post({
      op: "drawn",
      id: spec.id,
      seq: entry!.seq,
      info: {
        series: good.length,
        points: good.reduce((n, s) => n + s.x.length, 0),
        errors: ready.series.length - good.length,
        kept: kept.reduce((n, s) => n + s.x.length, 0),
        x0: kept[0]?.x[0] ?? -1,
        x1: kept[0]?.x[kept[0].x.length - 1] ?? -1,
      },
    });
    return () => {
      u.destroy();
      plotRef.current = null;
    };
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [ready]);
  useEffect(() => {
    const el = box.current;
    if (el && plotRef.current)
      plotRef.current.setSize({ width: Math.max(200, el.clientWidth - 16), height: Math.max(80, el.clientHeight - 8) });
  }, [width, spec.height]);
  useEffect(() => {
    rangeRef.current = env.xRange;
    const u = plotRef.current as (uPlot & { applyRange?: (r: [number, number]) => void }) | null;
    u?.applyRange?.(env.xRange ?? full());
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [env.xRange]);
  useEffect(() => {
    cursorRef.current = env.cursor;
    plotRef.current?.redraw(false, false);
  }, [env.cursor]);
  return (
    <div className="plot">
      <div className="legend">
        {(spec.series ?? []).map((s, i) => {
          const got = ready?.series[i];
          return (
            <span key={`${s.topic} ${s.field}`} className="series" data-series={i}>
              <i
                style={{
                  background: COLORS[(ready?.series.slice(0, i).filter((x) => !x.error).length ?? i) % COLORS.length],
                }}
              />
              <span>{s.topic}</span>
              <span className="series-field">{s.field}</span>
              {got && !got.error && got.total > got.x.length ? ` (${got.x.length}/${got.total})` : ""}
              {got && !got.error && got.total <= got.x.length && got.x.length > PLOT_POINTS
                ? ` (${got.x.length}, downsampled)`
                : ""}
              {got?.error ? <span className="err"> {got.error}</span> : null}
              <button
                className="close"
                title="Remove series"
                aria-label="Remove series"
                onClick={() => env.post({ op: "panel", id: spec.id, removeSeries: i })}
              >
                <Icon name="x" size={12} />
              </button>
            </span>
          );
        })}
        {f?.progress && <span className="dim">Reading {f.progress}</span>}
      </div>
      <div className="plot-box" ref={box} />
    </div>
  );
}

// ---- image

function ImagePanel({ spec, entry }: { spec: PanelSpec; entry: { seq: number; frame: PanelFrame } | undefined }) {
  const { post } = useContext(Env);
  const canvas = useRef<HTMLCanvasElement>(null);
  const box = useRef<HTMLDivElement>(null);
  const [size, setSize] = useState<[number, number] | null>(null);
  // Zoomed in (z > 1, by the wheel; dragged to pan; a double click: back): the host sends the image as it is
  const [zoom, setZoom] = useState({ z: 1, x: 0, y: 0 });
  const drag = useRef<{ x: number; y: number; zx: number; zy: number } | null>(null);
  usePanelView(spec.id, box, zoom.z > 1, []);
  const f = entry?.frame.kind === "image" ? entry.frame : undefined;
  useEffect(() => {
    if (!entry || !f) return;
    const done = (info: Record<string, number | string>) => post({ op: "drawn", id: spec.id, seq: entry.seq, info });
    const c = canvas.current;
    const img = f.image && pixelsToRgba(f.image); // RGBA already as kept (App's received)
    if (!c || !img || img.kind === "error") {
      setSize(null);
      return done({ width: 0, height: 0 });
    }
    if (img.kind === "rgba") {
      c.width = img.width;
      c.height = img.height;
      c.getContext("2d")!.putImageData(new ImageData(new Uint8ClampedArray(img.rgba), img.width, img.height), 0, 0);
      setSize(img.of ?? [img.width, img.height]);
      return done({
        width: img.of?.[0] ?? img.width,
        height: img.of?.[1] ?? img.height,
        sentWidth: img.width,
        sentHeight: img.height,
      });
    }
    let live = true;
    createImageBitmap(new Blob([new Uint8Array(img.data)], { type: img.mime })).then(
      (b) => {
        if (!live) return;
        c.width = b.width;
        c.height = b.height;
        c.getContext("2d")!.drawImage(b, 0, 0);
        setSize([b.width, b.height]);
        done({ width: b.width, height: b.height });
      },
      (e: Error) => {
        setSize(null);
        done({ width: 0, height: 0, error: `cannot decode: ${e.message}` });
      },
    );
    return () => {
      live = false;
    };
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [entry]);
  const shown = !!size;
  useEffect(() => {
    const el = box.current;
    if (!el || !shown) return;
    // Not passive: the wheel zooms the image, it does not scroll the page
    const wheel = (e: WheelEvent) => {
      e.preventDefault();
      const r = el.getBoundingClientRect();
      const px = e.clientX - r.left - r.width / 2,
        py = e.clientY - r.top - r.height / 2; // from the box's centre
      setZoom((o) => {
        const z = Math.min(32, Math.max(1, o.z * Math.exp(-e.deltaY * 0.002)));
        if (z === 1) return { z: 1, x: 0, y: 0 };
        // The point under the pointer stays there
        return { z, x: px - ((px - o.x) * z) / o.z, y: py - ((py - o.y) * z) / o.z };
      });
    };
    el.addEventListener("wheel", wheel, { passive: false });
    return () => el.removeEventListener("wheel", wheel);
  }, [shown]);
  const down = (e: React.PointerEvent) => {
    if (zoom.z <= 1) return;
    drag.current = { x: e.clientX, y: e.clientY, zx: zoom.x, zy: zoom.y };
    (e.target as HTMLElement).setPointerCapture(e.pointerId);
  };
  const move = (e: React.PointerEvent) => {
    const d = drag.current;
    if (d) setZoom((o) => ({ ...o, x: d.zx + e.clientX - d.x, y: d.zy + e.clientY - d.y }));
  };
  const img = f?.image ? pixelsToRgba(f.image) : f?.image;
  const shownAt = img?.kind === "rgba" && img.of ? ` (sent ${img.width}×${img.height})` : "";
  return (
    <div className="image">
      <div className="caption">
        <span className="ui-num">
          {size ? `${size[0]}×${size[1]}${shownAt} · ` : ""}
          {img?.kind === "rgba" ? img.encoding : img?.kind === "compressed" ? img.format : ""}
          {img?.kind === "rgba" && img.range ? ` · range ${img.range[0]}–${img.range[1]}` : ""}
          {zoom.z > 1 ? ` · ${zoom.z.toFixed(1)}× (double-click to reset)` : ""}
          {f?.frameId ? ` · ${f.frameId}` : ""}
        </span>
        {" · "}
        {f ? <When at={f.at} stamp={f.stamp} topic={spec.topic} /> : "Reading…"}
      </div>
      {(f?.error || img?.kind === "error") && (
        <div className="warn" style={{ padding: "4px 12px" }}>
          {f?.error ?? (img as { error: string }).error}
        </div>
      )}
      <div
        className="image-box"
        ref={box}
        onPointerDown={down}
        onPointerMove={move}
        onPointerUp={() => (drag.current = null)}
        onDoubleClick={() => setZoom({ z: 1, x: 0, y: 0 })}
        style={{ cursor: zoom.z > 1 ? "grab" : undefined }}
      >
        <canvas
          ref={canvas}
          style={{
            display: size ? "block" : "none",
            transform: zoom.z > 1 ? `translate(${zoom.x}px, ${zoom.y}px) scale(${zoom.z})` : undefined,
          }}
        />
      </div>
    </div>
  );
}

// ---- point cloud

// Turbo, as Google's polynomial fit of it
function turbo(t: number, out: Float32Array, at: number) {
  const x = Math.min(1, Math.max(0, t));
  out[at] =
    0.13572138 + x * (4.6153926 + x * (-42.66032258 + x * (132.13108234 + x * (-152.94239396 + x * 59.28637943))));
  out[at + 1] =
    0.09140261 + x * (2.19418839 + x * (4.84296658 + x * (-14.18503333 + x * (4.27729857 + x * 2.82956604))));
  out[at + 2] =
    0.1066733 + x * (12.64194608 + x * (-60.58204836 + x * (110.36276771 + x * (-89.90310912 + x * 27.34824973))));
}

interface Scene {
  renderer: THREE.WebGLRenderer;
  scene: THREE.Scene;
  camera: THREE.PerspectiveCamera;
  controls: OrbitControls;
  points: THREE.Points;
  grid: THREE.GridHelper;
  render: () => void;
  fitted: boolean;
}

function CloudPanel({ spec, entry }: { spec: PanelSpec; entry: { seq: number; frame: PanelFrame } | undefined }) {
  const { post } = useContext(Env);
  const box = useRef<HTMLDivElement>(null);
  const sc = useRef<Scene | null>(null);
  const [glError, setGlError] = useState("");
  const width = useWidth(box);
  const o = spec.options ?? {};
  const f = entry?.frame.kind === "cloud" ? entry.frame : undefined;
  const cloud = f?.cloud?.kind === "points" ? f.cloud : undefined;
  const setOption = (options: PanelSpec["options"]) => post({ op: "panel", id: spec.id, options });
  usePanelView(spec.id, box, false, []);
  useEffect(() => {
    const el = box.current!;
    let renderer: THREE.WebGLRenderer;
    try {
      renderer = new THREE.WebGLRenderer({ antialias: true });
    } catch (e) {
      setGlError(`WebGL unavailable: ${(e as Error).message}`);
      return;
    }
    renderer.setPixelRatio(devicePixelRatio);
    el.appendChild(renderer.domElement);
    const scene = new THREE.Scene();
    scene.background = new THREE.Color(cssVar("--vscode-editor-background", "#1e1e1e"));
    const camera = new THREE.PerspectiveCamera(50, 1, 0.01, 10000);
    camera.up.set(0, 0, 1); // ROS: z up
    camera.position.set(-10, -10, 10);
    const controls = new OrbitControls(camera, renderer.domElement);
    const geometry = new THREE.BufferGeometry();
    const points = new THREE.Points(
      geometry,
      new THREE.PointsMaterial({ size: 3, sizeAttenuation: false, vertexColors: true }),
    );
    const grid = new THREE.GridHelper(20, 20, 0x666666, 0x3a3a3a);
    grid.rotation.x = Math.PI / 2; // the x-y plane
    scene.add(points, grid, new THREE.AxesHelper(1));
    const render = () => renderer.render(scene, camera);
    controls.addEventListener("change", render);
    sc.current = { renderer, scene, camera, controls, points, grid, render, fitted: false };
    return () => {
      controls.dispose();
      geometry.dispose();
      renderer.dispose();
      renderer.domElement.remove();
      sc.current = null;
    };
  }, []);
  useEffect(() => {
    const s = sc.current,
      el = box.current;
    if (!s || !el) return;
    const w = Math.max(100, el.clientWidth),
      h = Math.max(80, el.clientHeight);
    s.renderer.setSize(w, h);
    s.camera.aspect = w / h;
    s.camera.updateProjectionMatrix();
    s.render();
  }, [width, spec.height]);
  // The points, coloured by the field over its range (automatic, or the panel's)
  useEffect(() => {
    if (!entry || !f) return;
    const s = sc.current;
    if (s) {
      const g = s.points.geometry;
      const n = cloud?.count ?? 0;
      g.setAttribute(
        "position",
        new THREE.BufferAttribute(cloud ? new Float32Array(cloud.xyz) : new Float32Array(0), 3),
      );
      const colors = new Float32Array(n * 3);
      const lo = o.colorMin ?? cloud?.range?.[0] ?? 0,
        hi = o.colorMax ?? cloud?.range?.[1] ?? 1;
      for (let i = 0; i < n; i++) {
        if (cloud!.color) turbo((cloud!.color[i]! - lo) / (hi - lo || 1), colors, i * 3);
        else colors.set([0.85, 0.85, 0.85], i * 3);
      }
      g.setAttribute("color", new THREE.BufferAttribute(colors, 3));
      g.computeBoundingSphere();
      (s.points.material as THREE.PointsMaterial).size = o.pointSize ?? 3;
      s.grid.visible = o.grid ?? true;
      if (!s.fitted && n > 0) {
        fit(s, "orbit");
        s.fitted = true;
      }
      s.render();
    }
    post({
      op: "drawn",
      id: spec.id,
      seq: entry.seq,
      info: { points: cloud?.count ?? 0, total: cloud?.total ?? 0, webgl: s ? 1 : 0 },
    });
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [entry, o.colorMin, o.colorMax, o.pointSize, o.grid]);
  const range = cloud?.range;
  return (
    <div className="cloud">
      <div className="caption">
        <span className="ui-num">
          {cloud ? `${cloud.count}${cloud.count < cloud.total ? ` / ${cloud.total} points (sampled)` : " points"}` : ""}
          {f?.frameId ? ` · frame ${f.frameId} (no TF)` : ""}
        </span>
        {" · "}
        {f ? <When at={f.at} stamp={f.stamp} topic={spec.topic} /> : "Reading…"}
      </div>
      <div className="cloud-tools">
        <label>
          Color{" "}
          <select
            value={cloud?.colorField ?? o.colorField ?? ""}
            onChange={(e) => setOption({ colorField: e.target.value })}
          >
            <option value="">None</option>
            {(cloud?.fields ?? []).map((x) => (
              <option key={x} value={x}>
                {x}
              </option>
            ))}
          </select>
        </label>
        <label title="Leave empty for auto range">
          Min{" "}
          <input
            type="number"
            value={o.colorMin ?? ""}
            placeholder={range ? String(range[0]) : ""}
            onChange={(e) => setOption({ colorMin: e.target.value === "" ? null : Number(e.target.value) })}
          />
        </label>
        <label title="Leave empty for auto range">
          Max{" "}
          <input
            type="number"
            value={o.colorMax ?? ""}
            placeholder={range ? String(range[1]) : ""}
            onChange={(e) => setOption({ colorMax: e.target.value === "" ? null : Number(e.target.value) })}
          />
        </label>
        <label>
          Point size{" "}
          <input
            type="range"
            min={1}
            max={10}
            value={o.pointSize ?? 3}
            onChange={(e) => setOption({ pointSize: Number(e.target.value) })}
          />
        </label>
        <label>
          <input type="checkbox" checked={o.grid ?? true} onChange={(e) => setOption({ grid: e.target.checked })} />{" "}
          Grid
        </label>
        <button data-act="top-view" onClick={() => sc.current && fit(sc.current, "top")}>
          Top view
        </button>
      </div>
      {(f?.error || f?.cloud?.kind === "error") && (
        <div className="warn" style={{ padding: "4px 12px" }}>
          {f?.error ?? (f?.cloud as { error: string }).error}
        </div>
      )}
      {glError && (
        <div className="warn" style={{ padding: "4px 12px" }}>
          {glError}
        </div>
      )}
      <div className="cloud-box" ref={box} />
    </div>
  );
}

// The camera on the points: from above (top), or from a corner
function fit(s: Scene, view: "top" | "orbit") {
  const b = s.points.geometry.boundingSphere;
  const c = b && Number.isFinite(b.radius) ? b.center : new THREE.Vector3();
  const r = b && Number.isFinite(b.radius) && b.radius > 0 ? b.radius : 5;
  const d = r / Math.sin((s.camera.fov * Math.PI) / 360);
  s.controls.target.copy(c);
  if (view === "top") s.camera.position.set(c.x, c.y - d * 0.001, c.z + d);
  else s.camera.position.set(c.x - d * 0.6, c.y - d * 0.6, c.z + d * 0.5);
  s.camera.near = d / 1000;
  s.camera.far = d * 100;
  s.camera.updateProjectionMatrix();
  s.controls.update();
  s.render();
}
