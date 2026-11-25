// The replay page (§6 M9 S2-7, S2-10): the timeline (a lane per behavior block, then the other channels), the
// controls, the panels (S4), each block's state at the cursor as fw bt trace prints it, and what the files hold
import { useEffect, useLayoutEffect, useMemo, useRef, useState } from "react";
import { createRoot } from "react-dom/client";
import type { BlockView, ChannelView, FromPage, LayoutView, LiveView, PanelFrame, StateView, ToPage } from "../src/protocol";
import { unpackCloud } from "../src/core/cloud";
import { pixelsToRgba } from "../src/core/image";
import { kindsFor } from "../src/core/kinds";
import { mergeSeries } from "../src/core/series";
import { AddButtons, Env, PanelArea } from "./panels";
import "./style.css";

declare function acquireVsCodeApi(): { postMessage(m: FromPage): void };
const vscode = acquireVsCodeApi();
const post = (m: FromPage) => vscode.postMessage(m);

type Init = Extract<ToPage, { op: "init" }>;
type Cursor = Extract<ToPage, { op: "cursor" }>;

const LABEL = 190;
const LANE = 26;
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
  return [...errors.filter((e) => !CUT_OFF.test(e)),
          `${cut.length} files are read up to where they are cut off (${reasons}): ${cut.map((m) => fileName(m[1])).join(", ")}`];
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

function Timeline({ init, cursor }: { init: Init; cursor: Cursor | undefined }) {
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
  const plot = Math.max(100, width - LABEL - 8);
  const span = init.end || 1;
  const x = (t: number) => LABEL + (Math.min(Math.max(t, 0), span) / span) * plot;
  const others = init.channels.filter((c) => !c.bt);
  const height = (init.blocks.length + others.length) * LANE + 18;
  const seek = (e: React.PointerEvent) => {
    const r = (e.currentTarget as SVGElement).getBoundingClientRect();
    const t = ((e.clientX - r.left - LABEL) / plot) * span;
    post({ op: "seek", t: Math.min(Math.max(t, 0), span) });
  };
  // Many marks of a kind as one path: a live window draws its lanes every refresh, and hundreds of elements per lane
  // (600 bars, up to 5000 completions) cost the page more than the data does
  const bars = (density: number[], y: number, cls: string) => {
    const max = Math.max(1, ...density);
    const w = plot / density.length, bw = Math.max(1, w - 0.5);
    let d = "";
    density.forEach((n, i) => {
      if (!n) return;
      const h = (n / max) * (LANE - 10);
      d += `M${(LABEL + i * w).toFixed(1)},${(y + LANE - 4 - h).toFixed(1)}h${bw.toFixed(1)}v${h.toFixed(1)}h${(-bw).toFixed(1)}z`;
    });
    return d ? <path className={cls} d={d} /> : null;
  };
  const blockLane = (b: BlockView, k: number) => {
    const y = k * LANE;
    return (
      <g key={b.id} data-lane={b.id}>
        <text className="lane-label" x={4} y={y + LANE / 2 + 4} clipPath="url(#lane-names)">{b.id}<title>{b.id}</title></text>
        {b.segments.map((s) => (
          <rect key={s.index} className={`segment s${s.index % 2}`} x={x(s.start)} y={y + 3} width={Math.max(2, x(s.end) - x(s.start))} height={LANE - 6}>
            <title>activate {s.index} of {b.segments.length}</title>
          </rect>
        ))}
        {b.segments.slice(1).map((s) => <line key={`b${s.index}`} className="break" x1={x(s.start)} x2={x(s.start)} y1={y + 1} y2={y + LANE - 1} />)}
        {bars(b.density, y, "tick")}
        {b.gaps.map((g, i) => (
          <rect key={`g${i}`} className="gap" x={x(g.from)} y={y + 3} width={Math.max(2, x(g.to ?? span) - x(g.from))} height={LANE - 6}>
            <title>data missing after tick {g.after}: unknown until the next checkpoint</title>
          </rect>
        ))}
        {b.clockBack.length > 0 && (
          <path className="clock-back" d={b.clockBack.map((t) => `M${x(t).toFixed(1)},${y + 2}V${y + LANE - 2}`).join("")}>
            <title>clock inconsistent: a tick stamped before the tick before it</title>
          </path>
        )}
        {(["SUCCESS", "FAILURE"] as const).map((result) => {
          const marks = b.completions.filter((c) => (c.result === "SUCCESS") === (result === "SUCCESS"));
          return marks.length > 0 && (
            <path key={result} className={result === "SUCCESS" ? "done-ok" : "done-fail"}
                  d={marks.map((c) => `M${(x(c.t) - 3).toFixed(1)},${y + 3}l6,0l-3,5z`).join("")}>
              <title>{`root ${result === "SUCCESS" ? "SUCCESS" : "FAILURE"} (${marks.length})`}</title>
            </path>
          );
        })}
      </g>
    );
  };
  const channelLane = (c: ChannelView, k: number) => {
    const y = k * LANE;
    return (
      <g key={`${c.file}:${c.topic}`}>
        <text className="lane-label channel" x={4} y={y + LANE / 2 + 4} clipPath="url(#lane-names)" data-open={c.topic}
              onClick={() => kindsFor(c.type)[0] && post({ op: "addPanel", kind: kindsFor(c.type)[0], topic: c.topic })}>
          {c.topic.replace(/^\/fw\/tap\//, "")}
          {init.files.length > 1 ? ` · ${fileName(init.files[c.file].path)}` : ""}
          <title>{`${c.topic} (${c.type}, ${c.count} messages) in ${init.files[c.file].path}\nClick to open a panel of it`}</title>
        </text>
        {bars(c.density, y, "msg")}
      </g>
    );
  };
  // Drawn again only when the window or the width changed: a cursor that moves (playing, following a live window)
  // moves only its line
  // eslint-disable-next-line react-hooks/exhaustive-deps
  const lanes = useMemo(() => <>{init.blocks.map(blockLane)}{others.map((c, k) => channelLane(c, init.blocks.length + k))}</>, [init, plot]);
  return (
    <div className="timeline" ref={ref}>
      <svg
        width={width}
        height={height}
        onPointerDown={(e) => {
          if (e.clientX - e.currentTarget.getBoundingClientRect().left < LABEL) return;  // a lane's name: not a time
          dragging.current = true;
          (e.target as Element).setPointerCapture?.(e.pointerId);
          seek(e);
        }}
        onPointerMove={(e) => dragging.current && seek(e)}
        onPointerUp={() => (dragging.current = false)}
      >
        {/* a long name ends where the plot starts; its title has all of it */}
        <clipPath id="lane-names"><rect x={0} y={0} width={LABEL - 6} height={height} /></clipPath>
        {lanes}
        <text className="axis" x={LABEL} y={height - 4}>+0 s</text>
        <text className="axis" x={LABEL + plot} y={height - 4} textAnchor="end">+{seconds(span)} s</text>
        {cursor && <line className="cursor" x1={x(cursor.t)} x2={x(cursor.t)} y1={0} y2={height - 16} />}
      </svg>
    </div>
  );
}

function StateTable({ s, canOpenTree }: { s: StateView; canOpenTree: boolean }) {
  const depth = (n: number) => {
    let d = 0;
    for (let q = s.nodes[n].parent; q >= 0 && d < 64; q = s.nodes[q]?.parent ?? -1) d++;
    return d;
  };
  return (
    <section className="state" data-block={s.id}>
      <div className="state-head">
        <b>{s.id}</b> tick {s.tick_seq} · {offset(s.stamp)} s · activate {s.segment} of {s.segments}
        {s.root_since ? ` · root RUNNING since tick ${s.root_since}` : ""}
        {s.tree ? ` · ${s.tree}` : ""}
        {canOpenTree && s.tree && (
          <button className="open-tree" data-act="open-tree" title="Show this tree in the fw editor's tree tab, following this replay"
                  onClick={() => post({ op: "openTree", block: s.id })}>Open tree</button>
        )}
      </div>
      {!s.known && (
        <div className="note">
          {s.gap_after
            ? `Data missing after tick ${s.gap_after}: the state is unknown until the next checkpoint.`
            : "No checkpoint yet at this time: the state is unknown."}
          {s.nodes.length ? " The last known state follows." : ""}
        </div>
      )}
      {s.mismatched > 0 && (
        <div className="warn">
          {s.mismatched} of {s.checked} checkpoints differ from the state rebuilt from the traces
        </div>
      )}
      {s.nodes.length > 0 && (
        <table>
          <thead>
            <tr><th>node</th><th>kind</th><th>status</th><th>result</th><th>last tick</th><th /></tr>
          </thead>
          <tbody>
            {s.nodes.map((n, i) => (
              <tr key={i} className={s.known ? "" : "stale"}>
                <td style={{ paddingLeft: 6 + 14 * depth(i) }}>{n.path ? n.path.slice(n.path.lastIndexOf("/") + 1) : `#${i}`}</td>
                <td>{n.kind}</td>
                <td className={`st ${n.status}`}>{n.status}</td>
                <td className={`st ${n.last_tick ? n.result : ""}`}>{n.last_tick ? n.result : "-"}</td>
                <td>{n.last_tick || "-"}</td>
                <td>{n.ticked ? "*" : ""}</td>
              </tr>
            ))}
          </tbody>
        </table>
      )}
    </section>
  );
}

// A running graph's window (§6 M9 S5-2, S5-4): following the newest, and what its boxes stream
function LiveBar({ live }: { live: LiveView }) {
  const watched = live.tappables.filter((t) => t.watched).length;
  return (
    <section className="live">
      <div className="liveline">
        <span className={`dot ${live.connected && live.boxes.length ? "on" : "off"}`} />
        {!live.connected ? "fw_agent is not running" : live.boxes.length ? live.boxes.map((b) => `${b.box} (${b.pid})`).join(", ") : "the graph is not running"}
        <button data-act="follow" disabled={live.follow} onClick={() => post({ op: "follow", on: true })}
                title="The cursor follows the newest message; moving it by hand stops that">{live.follow ? "following" : "back to live"}</button>
        <span className="abs">{size(live.bytes)} kept{live.dropped ? `, ${live.dropped} older messages let go` : ""}</span>
      </div>
      <details className="streams">
        <summary>{watched} of {live.tappables.length} streamed</summary>
        <table>
          <tbody>
            {live.tappables.map((t) => {
              const off = t.kind === "resource" && !t.period;
              return (
                <tr key={`${t.pid}:${t.kind}:${t.name}`}>
                  <td><input type="checkbox" checked={t.watched} disabled={off} data-stream={`${t.kind}:${t.name}`}
                             title={off ? "A resource streams once its tap has a period (taps: in the graph, or the editor)" : "Stream it to this window"}
                             onChange={(e) => post({ op: "watch", pid: t.pid, kind: t.kind, name: t.name, on: e.target.checked })} /></td>
                  <td>{t.kind}</td>
                  <td>{t.name}</td>
                  <td>{t.type}</td>
                  <td>{live.boxes.length > 1 ? t.box : ""}</td>
                  <td className="err">{t.error ?? ""}</td>
                </tr>
              );
            })}
          </tbody>
        </table>
      </details>
    </section>
  );
}

function Files({ init }: { init: Init }) {
  return (
    <details className="files">
      <summary>{init.files.length} file{init.files.length > 1 ? "s" : ""}, {init.channels.length} channels</summary>
      {init.files.map((f, i) => (
        <div key={i} className="file">
          <div>
            <b>{fileName(f.path)}</b> · {size(f.size)} · {f.messages} messages
            {f.summary ? "" : " · no summary (scanned)"}
            {f.truncated ? ` · cut off: ${f.error}` : ""}
          </div>
          {f.run && (
            <div className="run">
              {Object.entries(f.run).filter(([, v]) => v).map(([k, v]) => <span key={k}>{k}: {v}</span>)}
            </div>
          )}
          {f.attachments.length > 0 && <div className="run">attachments: {f.attachments.join(", ")}</div>}
          <table>
            <thead>
              <tr><th>topic</th><th>type</th><th>messages</th><th>from</th><th>to</th><th>panels</th></tr>
            </thead>
            <tbody>
              {init.channels.filter((c) => c.file === i).map((c) => (
                <tr key={c.topic}>
                  <td>{c.topic}</td>
                  <td>{c.type}</td>
                  <td>{c.count}</td>
                  <td>{c.start === null ? "" : `+${seconds(c.start)}`}</td>
                  <td>{c.end === null ? "" : `+${seconds(c.end)}`}</td>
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
  const [cursor, setCursor] = useState<Cursor>();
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
      } else if (m.op === "cursor") setCursor(m);
      else if (m.op === "loading") setLoading(m.text);
      else if (m.op === "layout") setLayout(m.layout);
      else if (m.op === "frame") setFrames((f) => {
        const frame = received(f.get(m.id)?.frame, m.frame);
        if (!frame) {  // an update of a curve this page does not have as the host thinks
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
    for (const c of init?.channels ?? []) if (c.start !== null && c.start < (out.get(c.topic) ?? Infinity)) out.set(c.topic, c.start);
    return out;
  }, [init]);
  if (!init) return <div className="loading">{loading}</div>;
  const rootOff = !block || block.completionSource === "none";
  return (
    <div className="app">
      <header>
        <span className="title">{init.title}</span>
        {cursor && (
          <span className="time">
            +{seconds(cursor.t)} s <span className="abs">{absolute(init.base, cursor.t)}</span>
          </span>
        )}
      </header>
      {shownErrors(init.errors).map((e, i) => <div key={i} className="warn">{e}</div>)}
      {live && <LiveBar live={live} />}
      <div className="controls">
        {init.blocks.length > 0 && (
          <select value={target} onChange={(e) => setTarget(e.target.value)} title="The block that the step buttons follow">
            {init.blocks.map((b) => <option key={b.id} value={b.id}>{b.id}</option>)}
          </select>
        )}
        <button disabled={rootOff} onClick={() => block && post({ op: "root", block: block.id, dir: -1 })} title="Previous root completion" data-act="root-prev">⇤ root</button>
        <button disabled={!block} onClick={() => block && post({ op: "step", block: block.id, dir: -1 })} title="Previous tick (←)" data-act="prev">◀ tick</button>
        <button onClick={() => post(cursor?.playing ? { op: "pause" } : { op: "play", speed })} title="Play / pause (space)" data-act="play">
          {cursor?.playing ? "❚❚" : "▶"}
        </button>
        <button disabled={!block} onClick={() => block && post({ op: "step", block: block.id, dir: 1 })} title="Next tick (→)" data-act="next">tick ▶</button>
        <button onClick={() => block && post({ op: "root", block: block.id, dir: 1 })} data-act="root-next" disabled={rootOff}
                title={rootOff ? "No root completions recorded: this trace has no ticked and the block's status output was not tapped" : `Next root completion (from ${block?.completionSource})`}>root ⇥</button>
        <select value={speed} onChange={(e) => {
          const v = Number(e.target.value);
          setSpeed(v);
          if (cursor?.playing) post({ op: "play", speed: v });
        }} title="Playback speed">
          {SPEEDS.map((s) => <option key={s} value={s}>{s}×</option>)}
        </select>
      </div>
      <Timeline init={init} cursor={cursor} />
      <Env.Provider value={{ post, cursor: cursor?.t ?? 0, end: init.end, firstAt, plots: layout?.panels.filter((p) => p.kind === "plot") ?? [], xRange, setXRange }}>
        <PanelArea layout={layout} frames={frames} channels={init.channels} />
      {init.blocks.length === 0 && <div className="note">{live ? "No behavior tree trace streamed yet." : "No behavior tree trace in these files."}</div>}
      <div className="states">{cursor?.states.map((s) => <StateTable key={s.id} s={s} canOpenTree={!!init.canOpenTree} />)}</div>
      <Files init={init} />
      </Env.Provider>
    </div>
  );
}

createRoot(document.getElementById("root")!).render(<App />);
