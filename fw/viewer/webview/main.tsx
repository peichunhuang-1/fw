// The replay page: the timeline (a lane per behavior block, then the other channels), the
// controls, the panels, each block's state at the cursor as fw bt trace prints it, and what the files hold
import { useEffect, useLayoutEffect, useMemo, useRef, useState } from "react";
import { createRoot } from "react-dom/client";
import { Icon } from "../../shared/icons";
import { PageGuard, tellPageErrors } from "../../shared/page_guard";
import { unpackCloud } from "../src/core/cloud";
import { pixelsToRgba } from "../src/core/image";
import { kindsFor } from "../src/core/kinds";
import { mergeSeries } from "../src/core/series";
import type {
  BlockView,
  ChannelView,
  FromPage,
  LayoutView,
  LiveView,
  PanelFrame,
  StateView,
  ToPage,
} from "../src/protocol";
import { PlayClock } from "./clock";
import { AddButtons, Env, PanelArea } from "./panels";
import "./style.css";

declare function acquireVsCodeApi(): { postMessage(m: FromPage): void };
const vscode = acquireVsCodeApi();
const post = (m: FromPage) => vscode.postMessage(m);

type Init = Extract<ToPage, { op: "init" }>;
type Cursor = Extract<ToPage, { op: "cursor" }>;

const LABEL = 200;
const LANE = 28;
const AXIS_H = 24;
const DRAW_MS = 30; // while playing, the cursor is drawn at most this often
const SPEEDS = [0.25, 0.5, 1, 2, 4, 8];

const seconds = (ns: number) => (ns / 1e9).toFixed(3);
// A time from the start with its sign: a stamp can be before the first message
const offset = (ns: number) => {
  const s = seconds(ns);
  return Number(s) < 0 ? s : `+${s.replace(/^-/, "")}`;
};
// The files read up to where they were cut off, as one line: a session still recording has one for each of its files
const CUT_OFF = /^(.*): read up to where it is cut off \((.*)\)$/;
function shownErrors(errors: string[]): string[] {
  const cut = errors.map((e) => CUT_OFF.exec(e)).filter((m): m is RegExpExecArray => m !== null);
  if (cut.length < 2) return errors;
  const reasons = [...new Set(cut.map((m) => m[2]))].join("; ");
  return [
    ...errors.filter((e) => !CUT_OFF.test(e)),
    `${cut.length} files read up to cutoff (${reasons}): ${cut.map((m) => fileName(m[1]!)).join(", ")}`,
  ];
}
const fileName = (p: string) => p.slice(p.lastIndexOf("/") + 1);

function size(n: number): string {
  const u = ["B", "KB", "MB", "GB"];
  let i = 0;
  while (n >= 1024 && i < u.length - 1) {
    n /= 1024;
    i++;
  }
  return `${i ? n.toFixed(1) : n} ${u[i]}`;
}

function absolute(base: string, rel: number): string {
  const ms = Number(BigInt(base) / 1000000n) + rel / 1e6;
  const d = new Date(ms);
  return Number.isFinite(ms) ? `${d.toLocaleString()}.${String(Math.floor(ms % 1000)).padStart(3, "0")}` : "";
}

function statusDotClass(status: string): string {
  if (status === "SUCCESS") return "ui-dot ui-dot-ok";
  if (status === "RUNNING") return "ui-dot ui-dot-warn";
  if (status === "FAILURE") return "ui-dot ui-dot-error";
  return "ui-dot";
}

function Timeline({ init, cursor, target }: { init: Init; cursor: Cursor | undefined; target: string }) {
  const ref = useRef<HTMLDivElement>(null);
  const [width, setWidth] = useState(800);
  const dragging = useRef(false);
  useLayoutEffect(() => {
    const el = ref.current;
    if (!el) return;
    const ro = new ResizeObserver(() => setWidth(el.clientWidth));
    ro.observe(el);
    setWidth(el.clientWidth);
    return () => ro.disconnect();
  }, []);
  const plot = Math.max(100, width - LABEL - 12);
  const span = init.end || 1;
  const x = (t: number) => LABEL + (Math.min(Math.max(t, 0), span) / span) * plot;
  const others = init.channels.filter((c) => !c.bt);
  const totalLanes = init.blocks.length + others.length;
  const plotBottom = totalLanes * LANE;
  const height = plotBottom + AXIS_H;
  const seek = (e: React.PointerEvent) => {
    const r = (e.currentTarget as SVGElement).getBoundingClientRect();
    const t = ((e.clientX - r.left - LABEL) / plot) * span;
    post({ op: "seek", t: Math.min(Math.max(t, 0), span) });
  };
  // Many marks of a kind as one path: a live window draws its lanes every refresh, and hundreds of elements per lane
  // (600 bars, up to 5000 completions) cost the page more than the data does
  const bars = (density: number[], y: number, cls: string) => {
    const max = Math.max(1, ...density);
    const w = plot / density.length,
      bw = Math.max(1, w - 0.5);
    let d = "";
    density.forEach((n, i) => {
      if (!n) return;
      const h = Math.max(2, (n / max) * (LANE - 12));
      d += `M${(LABEL + i * w).toFixed(1)},${(y + LANE - 5 - h).toFixed(1)}h${bw.toFixed(1)}v${h.toFixed(1)}h${(-bw).toFixed(1)}z`;
    });
    return d ? <path className={cls} d={d} /> : null;
  };
  const blockLane = (b: BlockView, k: number) => {
    const y = k * LANE;
    const isTarget = b.id === target;
    return (
      <g key={b.id} data-lane={b.id} className={isTarget ? "lane-target" : undefined}>
        {(isTarget || k % 2 === 1) && (
          <rect className={isTarget ? "lane-bg-target" : "lane-bg-alt"} x={0} y={y} width={width} height={LANE} />
        )}
        <line className="lane-rule" x1={0} x2={width} y1={y + LANE} y2={y + LANE} />
        <text
          className={`lane-label${isTarget ? " lane-label-target" : ""}`}
          x={12}
          y={y + LANE / 2 + 4}
          clipPath="url(#lane-names)"
        >
          {b.id}
          <title>{b.id}</title>
        </text>
        {b.segments.map((s) => (
          <rect
            key={s.index}
            className={`segment s${s.index % 2}`}
            x={x(s.start)}
            y={y + 4}
            width={Math.max(2, x(s.end) - x(s.start))}
            height={LANE - 8}
            rx={2}
          >
            <title>
              Activate {s.index} of {b.segments.length}
            </title>
          </rect>
        ))}
        {b.segments.slice(1).map((s) => (
          <line key={`b${s.index}`} className="break" x1={x(s.start)} x2={x(s.start)} y1={y + 2} y2={y + LANE - 2} />
        ))}
        {bars(b.density, y, "tick")}
        {b.gaps.map((g, i) => (
          <rect
            key={`g${i}`}
            className="gap"
            x={x(g.from)}
            y={y + 4}
            width={Math.max(2, x(g.to ?? span) - x(g.from))}
            height={LANE - 8}
          >
            <title>Data missing after tick {g.after}: state unknown until next checkpoint</title>
          </rect>
        ))}
        {b.clockBack.length > 0 && (
          <path
            className="clock-back"
            d={b.clockBack.map((t) => `M${x(t).toFixed(1)},${y + 2}V${y + LANE - 2}`).join("")}
          >
            <title>Clock inconsistent: tick timestamp went backward</title>
          </path>
        )}
        {(["SUCCESS", "FAILURE"] as const).map((result) => {
          const marks = b.completions.filter((c) => (c.result === "SUCCESS") === (result === "SUCCESS"));
          return (
            marks.length > 0 && (
              <path
                key={result}
                className={result === "SUCCESS" ? "done-ok" : "done-fail"}
                d={marks.map((c) => `M${(x(c.t) - 3).toFixed(1)},${y + 3}l6,0l-3,5z`).join("")}
              >
                <title>{`Root ${result} (${marks.length})`}</title>
              </path>
            )
          );
        })}
      </g>
    );
  };
  const channelLane = (c: ChannelView, k: number) => {
    const y = k * LANE;
    const file = init.files[c.file]!.path; // c.file is the index of one of them
    const [kind] = kindsFor(c.type);
    return (
      <g key={`${c.file}:${c.topic}`}>
        {k % 2 === 1 && <rect className="lane-bg-alt" x={0} y={y} width={width} height={LANE} />}
        <line className="lane-rule" x1={0} x2={width} y1={y + LANE} y2={y + LANE} />
        <text
          className="lane-label channel"
          x={12}
          y={y + LANE / 2 + 4}
          clipPath="url(#lane-names)"
          data-open={c.topic}
          onClick={() => kind && post({ op: "addPanel", kind, topic: c.topic })}
        >
          {c.topic.replace(/^\/fw\/tap\//, "")}
          {init.files.length > 1 ? ` · ${fileName(file)}` : ""}
          <title>{`${c.topic} (${c.type}, ${c.count} messages) in ${file}\nClick to open panel`}</title>
        </text>
        {bars(c.density, y, "msg")}
      </g>
    );
  };
  // Drawn again only when the window, target, or width changed: a cursor that moves moves only its line
  const lanes = useMemo(
    () => (
      <>
        {init.blocks.map(blockLane)}
        {others.map((c, k) => channelLane(c, init.blocks.length + k))}
      </>
    ),
    // eslint-disable-next-line react-hooks/exhaustive-deps
    [init, plot, target, width],
  );
  const midTick = span / 2;
  return (
    <div className="timeline" ref={ref}>
      <svg
        width={width}
        height={height}
        onPointerDown={(e) => {
          if (e.clientX - e.currentTarget.getBoundingClientRect().left < LABEL) return; // a lane's name: not a time
          dragging.current = true;
          (e.target as Element).setPointerCapture?.(e.pointerId);
          seek(e);
        }}
        onPointerMove={(e) => dragging.current && seek(e)}
        onPointerUp={() => (dragging.current = false)}
      >
        <clipPath id="lane-names">
          <rect x={0} y={0} width={LABEL - 8} height={height} />
        </clipPath>
        {lanes}
        {init.blocks.length > 0 && others.length > 0 && (
          <line
            className="lane-divider"
            x1={0}
            x2={width}
            y1={init.blocks.length * LANE}
            y2={init.blocks.length * LANE}
          />
        )}
        <line className="lane-rule" x1={LABEL - 1} x2={LABEL - 1} y1={0} y2={plotBottom} />
        <rect className="axis-bar" x={0} y={plotBottom} width={width} height={AXIS_H} />
        <text className="axis" x={LABEL} y={plotBottom + 16}>
          +0.000 s
        </text>
        {plot > 260 && (
          <text className="axis" x={LABEL + plot / 2} y={plotBottom + 16} textAnchor="middle">
            +{seconds(midTick)} s
          </text>
        )}
        <text className="axis" x={LABEL + plot} y={plotBottom + 16} textAnchor="end">
          +{seconds(span)} s
        </text>
        {cursor && (
          <>
            <line className="cursor" x1={x(cursor.t)} x2={x(cursor.t)} y1={0} y2={plotBottom} />
            <path className="cursor-cap" d={`M${(x(cursor.t) - 4).toFixed(1)},0h8l-4,5z`} />
          </>
        )}
      </svg>
    </div>
  );
}

function StateTable({ s, canOpenTree }: { s: StateView; canOpenTree: boolean }) {
  const depth = (n: number) => {
    let d = 0;
    for (let q = s.nodes[n]?.parent ?? -1; q >= 0 && d < 64; q = s.nodes[q]?.parent ?? -1) d++;
    return d;
  };
  return (
    <section className="state" data-block={s.id}>
      <div className="state-head">
        <span className="state-id">{s.id}</span>
        <span className="state-meta">
          tick {s.tick_seq} · {offset(s.stamp)} s · activate {s.segment}/{s.segments}
          {s.root_since ? ` · running since tick ${s.root_since}` : ""}
          {s.tree ? ` · ${s.tree}` : ""}
        </span>
        {canOpenTree && s.tree && (
          <button
            className="open-tree"
            data-act="open-tree"
            title="Open this tree in fw editor following this replay"
            onClick={() => post({ op: "openTree", block: s.id })}
          >
            Open tree
            <Icon name="externalLink" size={12} />
          </button>
        )}
      </div>
      {!s.known && (
        <div className="note">
          {s.gap_after
            ? `Data missing after tick ${s.gap_after} — state unknown until next checkpoint`
            : "No checkpoint at this time — state unknown"}
          {s.nodes.length ? " (showing last known state)" : ""}
        </div>
      )}
      {s.mismatched > 0 && (
        <div className="warn">
          {s.mismatched} of {s.checked} checkpoints differ from rebuilt trace state
        </div>
      )}
      {s.nodes.length > 0 && (
        <div className="state-body">
          <table>
            <thead>
              <tr>
                <th>Node</th>
                <th>Kind</th>
                <th>Status</th>
                <th>Result</th>
                <th className="col-num">Last tick</th>
                <th aria-label="Ticked" />
              </tr>
            </thead>
            <tbody>
              {s.nodes.map((n, i) => (
                <tr key={i} className={s.known ? "" : "stale"}>
                  <td style={{ paddingLeft: 12 + 16 * depth(i) }}>
                    {n.path ? n.path.slice(n.path.lastIndexOf("/") + 1) : `#${i}`}
                  </td>
                  <td className="dim">{n.kind}</td>
                  <td>
                    <span className={`st ${n.status}`}>
                      <span className={statusDotClass(n.status)} />
                      {n.status}
                    </span>
                  </td>
                  <td>
                    <span className={`st ${n.last_tick ? n.result : ""}`}>{n.last_tick ? n.result : "—"}</span>
                  </td>
                  <td className="col-num">{n.last_tick || "—"}</td>
                  <td>{n.ticked ? <span className="tick-mark" title="Ticked on this step" /> : null}</td>
                </tr>
              ))}
            </tbody>
          </table>
        </div>
      )}
    </section>
  );
}

// A running graph's window: following the newest, and what its boxes stream
function LiveBar({ live }: { live: LiveView }) {
  const watched = live.tappables.filter((t) => t.watched).length;
  return (
    <section className="live">
      <div className="liveline">
        <span className={`dot ${live.connected && live.boxes.length ? "on" : "off"}`} />
        <span className="live-boxes">
          {!live.connected
            ? "fw_agent is not running"
            : live.boxes.length
              ? live.boxes.map((b) => `${b.box} (${b.pid})`).join(", ")
              : "Graph is not running"}
        </span>
        <button
          className={live.follow ? "btn-compact" : "btn-compact btn-primary"}
          data-act="follow"
          disabled={live.follow}
          onClick={() => post({ op: "follow", on: true })}
          title="Keep cursor locked to newest message"
        >
          {live.follow ? "Following" : "Jump to live"}
        </button>
        <span className="live-spacer" />
        <span className="abs ui-num">
          {size(live.bytes)} buffered{live.dropped ? ` · ${live.dropped} dropped` : ""}
        </span>
      </div>
      {live.connected && live.boxes.length > 0 && live.tappables.length === 0 ? (
        // A running graph with nothing to stream: "0 of 0" read as "no data". Only outputs of a
        // message type, or a type with a VIEW, are tapped; the numbers of the others are in the editor's statistics
        <p className="streams-none" id="streams-none">
          Nothing in this graph can be streamed here: only outputs of a message type (or a type with a VIEW) can be, and
          basic types such as int cannot. To see their numbers, select a block on the graph editor's canvas while it
          runs.
        </p>
      ) : (
        <details className="streams">
          <summary className="ui-num">
            {watched} of {live.tappables.length} streams active
          </summary>
          <table>
            <tbody>
              {live.tappables.map((t) => {
                const off = t.kind === "resource" && !t.period;
                return (
                  <tr key={`${t.pid}:${t.kind}:${t.name}`}>
                    <td>
                      <input
                        type="checkbox"
                        checked={t.watched}
                        disabled={off}
                        data-stream={`${t.kind}:${t.name}`}
                        title={off ? "Resource streams require a tap period in the graph" : "Stream to this window"}
                        onChange={(e) =>
                          post({ op: "watch", pid: t.pid, kind: t.kind, name: t.name, on: e.target.checked })
                        }
                      />
                    </td>
                    <td className="dim">{t.kind}</td>
                    <td>{t.name}</td>
                    <td className="dim">{t.type}</td>
                    <td className="dim">{live.boxes.length > 1 ? t.box : ""}</td>
                    <td className="err">{t.error ?? ""}</td>
                  </tr>
                );
              })}
            </tbody>
          </table>
        </details>
      )}
    </section>
  );
}

function Files({ init }: { init: Init }) {
  return (
    <details className="files">
      <summary className="ui-num">
        {init.files.length} file{init.files.length === 1 ? "" : "s"} · {init.channels.length} channels
      </summary>
      {init.files.map((f, i) => (
        <div key={i} className="file">
          <div className="file-head">
            <span className="file-name">{fileName(f.path)}</span> · {size(f.size)} · {f.messages} messages
            {f.summary ? "" : " · scanned (no summary)"}
            {f.truncated ? ` · truncated: ${f.error}` : ""}
          </div>
          {f.run && (
            <div className="run">
              {Object.entries(f.run)
                .filter(([, v]) => v)
                .map(([k, v]) => (
                  <span key={k}>
                    {k}: {v}
                  </span>
                ))}
            </div>
          )}
          {f.attachments.length > 0 && <div className="run">attachments: {f.attachments.join(", ")}</div>}
          <table>
            <thead>
              <tr>
                <th>Topic</th>
                <th>Type</th>
                <th className="col-num">Messages</th>
                <th className="col-num">From</th>
                <th className="col-num">To</th>
                <th>Panels</th>
              </tr>
            </thead>
            <tbody>
              {init.channels
                .filter((c) => c.file === i)
                .map((c) => (
                  <tr key={c.topic}>
                    <td>{c.topic}</td>
                    <td className="dim">{c.type}</td>
                    <td className="col-num">{c.count}</td>
                    <td className="col-num">{c.start === null ? "—" : `+${seconds(c.start)}`}</td>
                    <td className="col-num">{c.end === null ? "—" : `+${seconds(c.end)}`}</td>
                    <td>{c.bt ? "" : <AddButtons topic={c.topic} type={c.type} />}</td>
                  </tr>
                ))}
            </tbody>
          </table>
        </div>
      ))}
    </details>
  );
}

// A frame as the page keeps it: a live curve's update merged into what it has (undefined: it does not follow), a
// cloud's packed points unpacked, an image's channels made RGBA
function received(prev: PanelFrame | undefined, next: PanelFrame): PanelFrame | undefined {
  if (next.kind === "cloud" && next.cloud) return { ...next, cloud: unpackCloud(next.cloud) };
  if (next.kind === "image" && next.image) return { ...next, image: pixelsToRgba(next.image) };
  if (next.kind !== "plot" || !next.series.some((s) => s.at !== undefined)) return next;
  const was = prev?.kind === "plot" ? prev.series : [];
  const series = next.series.map((s, i) => mergeSeries(was[i], s));
  return series.every((s) => s) ? { ...next, series: series as typeof next.series } : undefined;
}

function App() {
  const [init, setInit] = useState<Init>();
  const [cursor, setCursor] = useState<Cursor>(); // t: as drawn, while playing by the page's own clock
  const clock = useRef(new PlayClock());
  const newest = useRef<Cursor>(undefined);
  const [loading, setLoading] = useState("Reading…");
  const [target, setTarget] = useState("");
  const [speed, setSpeed] = useState(1);
  const [layout, setLayout] = useState<LayoutView>();
  const [frames, setFrames] = useState(new Map<string, { seq: number; frame: PanelFrame }>());
  const [xRange, setXRange] = useState<[number, number] | null>(null);
  const [live, setLive] = useState<LiveView>();
  useEffect(() => {
    const on = (e: MessageEvent<ToPage>) => {
      const m = e.data;
      if (m.op === "init") {
        setInit(m);
        setTarget((t) => t || m.blocks[0]?.id || "");
      } else if (m.op === "cursor") {
        clock.current.receive(m, performance.now());
        // While playing the newest message is drawn with the next frame, where the clock is by then
        if (!m.playing || !newest.current?.playing) setCursor(m);
        newest.current = m;
      } else if (m.op === "loading") setLoading(m.text);
      else if (m.op === "layout") setLayout(m.layout);
      else if (m.op === "frame")
        setFrames((f) => {
          const frame = received(f.get(m.id)?.frame, m.frame);
          if (!frame) {
            // an update of a curve this page does not have as the host thinks
            post({ op: "resync", id: m.id });
            return f;
          }
          return new Map(f).set(m.id, { seq: m.seq, frame });
        });
      else if (m.op === "live") setLive(m.live);
    };
    window.addEventListener("message", on);
    post({ op: "ready" });
    return () => window.removeEventListener("message", on);
  }, []);
  useEffect(() => {
    if (init) post({ op: "rendered", blocks: init.blocks.length, channels: init.channels.length });
  }, [init]);
  const playing = !!cursor?.playing,
    end = init?.end ?? 0;
  useEffect(() => {
    if (!playing) return;
    let id = 0,
      drawn = 0;
    const draw = (now: number) => {
      id = requestAnimationFrame(draw);
      const m = newest.current;
      if (now - drawn < DRAW_MS || !m?.playing) return;
      drawn = now;
      setCursor({ ...m, t: clock.current.at(performance.now(), end) });
    };
    id = requestAnimationFrame(draw);
    return () => cancelAnimationFrame(id);
  }, [playing, end]);
  const block = useMemo(() => init?.blocks.find((b) => b.id === target), [init, target]);
  useEffect(() => {
    const key = (e: KeyboardEvent) => {
      if (!block || ["SELECT", "INPUT"].includes((e.target as HTMLElement).tagName)) return;
      if (e.key === "ArrowRight") post({ op: "step", block: block.id, dir: 1 });
      else if (e.key === "ArrowLeft") post({ op: "step", block: block.id, dir: -1 });
      else if (e.key === " ") post(cursor?.playing ? { op: "pause" } : { op: "play", speed });
      else return;
      e.preventDefault();
    };
    window.addEventListener("keydown", key);
    return () => window.removeEventListener("keydown", key);
  }, [block, cursor?.playing, speed]);
  // When each topic's first message is, for a panel that has nothing by the cursor yet
  const firstAt = useMemo(() => {
    const out = new Map<string, number>();
    for (const c of init?.channels ?? [])
      if (c.start !== null && c.start < (out.get(c.topic) ?? Infinity)) out.set(c.topic, c.start);
    return out;
  }, [init]);
  if (!init) return <div className="loading">{loading}</div>;
  const rootOff = !block || block.completions.length === 0;
  return (
    <div className="app">
      <header className="viewer-header">
        <div className="viewer-title-group">
          {live && <span className={`ui-dot ${live.connected && live.boxes.length ? "ui-dot-ok" : ""}`} />}
          <span className="title">{init.title}</span>
        </div>
        {cursor && (
          <div className="time-readout">
            <span className="time">+{seconds(cursor.t)} s</span>
            <span className="abs">{absolute(init.base, cursor.t)}</span>
          </div>
        )}
      </header>
      {shownErrors(init.errors).map((e, i) => (
        <div key={i} className="warn-banner">
          <Icon name="alertTriangle" size={14} />
          <span>{e}</span>
        </div>
      ))}
      {live && <LiveBar live={live} />}
      <section className="timeline-card">
        <div className="controls">
          {init.blocks.length > 0 && (
            <select
              value={target}
              onChange={(e) => setTarget(e.target.value)}
              title="Behavior block followed by step controls"
            >
              {init.blocks.map((b) => (
                <option key={b.id} value={b.id}>
                  {b.id}
                </option>
              ))}
            </select>
          )}
          <div className="transport-group">
            <button
              disabled={rootOff}
              onClick={() => block && post({ op: "root", block: block.id, dir: -1 })}
              title={rootOff ? "No root completion recorded" : "Previous root completion"}
              data-act="root-prev"
            >
              <Icon name="skipBack" size={14} />
              <span>Root</span>
            </button>
            <button
              disabled={!block}
              onClick={() => block && post({ op: "step", block: block.id, dir: -1 })}
              title="Previous tick (←)"
              data-act="prev"
            >
              <Icon name="chevronLeft" size={14} />
              <span>Tick</span>
            </button>
            <button
              className={cursor?.playing ? "playing" : undefined}
              onClick={() => post(cursor?.playing ? { op: "pause" } : { op: "play", speed })}
              title="Play / pause (Space)"
              aria-label={cursor?.playing ? "Pause" : "Play"}
              data-act="play"
            >
              <Icon name={cursor?.playing ? "pause" : "play"} size={14} />
            </button>
            <button
              disabled={!block}
              onClick={() => block && post({ op: "step", block: block.id, dir: 1 })}
              title="Next tick (→)"
              data-act="next"
            >
              <span>Tick</span>
              <Icon name="chevronRight" size={14} />
            </button>
            <button
              onClick={() => block && post({ op: "root", block: block.id, dir: 1 })}
              data-act="root-next"
              disabled={rootOff}
              title={rootOff ? "No root completion recorded" : "Next root completion"}
            >
              <span>Root</span>
              <Icon name="skipForward" size={14} />
            </button>
          </div>
          <select
            value={speed}
            onChange={(e) => {
              const v = Number(e.target.value);
              setSpeed(v);
              if (cursor?.playing) post({ op: "play", speed: v });
            }}
            title="Playback speed"
            className="ui-num"
          >
            {SPEEDS.map((s) => (
              <option key={s} value={s}>
                {s}×
              </option>
            ))}
          </select>
          {block && (
            <span className="transport-hints" aria-hidden="true">
              <span className="transport-hint-pair">
                <kbd className="ui-kbd">←</kbd>
                <kbd className="ui-kbd">→</kbd> step
              </span>
              <span className="transport-hint-pair">
                <kbd className="ui-kbd">Space</kbd> play
              </span>
            </span>
          )}
        </div>
        <Timeline init={init} cursor={cursor} target={target} />
      </section>
      <Env.Provider
        value={{
          post,
          cursor: cursor?.t ?? 0,
          end: init.end,
          firstAt,
          plots: layout?.panels.filter((p) => p.kind === "plot") ?? [],
          xRange,
          setXRange,
        }}
      >
        <PanelArea layout={layout} frames={frames} channels={init.channels} />
        {init.blocks.length === 0 && (
          <div className="note">
            {live ? "No behavior tree trace streamed yet" : "No behavior tree trace in these files"}
          </div>
        )}
        {cursor && cursor.states.length > 0 && (
          <div className="states">
            {cursor.states.map((s) => (
              <StateTable key={s.id} s={s} canOpenTree={!!init.canOpenTree} />
            ))}
          </div>
        )}
        <Files init={init} />
      </Env.Provider>
    </div>
  );
}

const tellError = (message: string, stack: string) => post({ op: "pageError", message, stack });
tellPageErrors(tellError);
window.addEventListener("message", (e: MessageEvent<ToPage>) => {
  if (e.data.op === "redraw") document.getElementById("page-retry")?.click();
});
createRoot(document.getElementById("root")!).render(
  <PageGuard tell={tellError} safe="The recording is not changed" log="fw viewer">
    <App />
  </PageGuard>,
);
