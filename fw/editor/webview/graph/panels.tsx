// The panels around the canvas: the problems, crashes, parameters, thread budget, Run and the target, and the
// hints shown while a line is drawn or pointed at
import { Panel, useConnection } from "@xyflow/react";
import type { CSSProperties, ReactNode } from "react";
import { useContext, useEffect, useState } from "react";
import { Icon } from "../../../shared/icons";
import type { ParamsResult, PendingGroup } from "../../shared/pending_view";
import { unitKey } from "../../shared/pending_view";
import type { CrashRecord, GraphView, Problem, RunView, Target, ThreadBudget } from "../../shared/protocol";
import { ElsewhereContext, GraphContext, TargetContext } from "./contexts";
import { host } from "./host";
import type { Held } from "./layout";
import { wireProblem } from "./layout";
import { BOX_ID } from "./model";

// Live while the wire is over a port it does not fit. full: the graph's blocks, a folded group's too (wireProblem)
export function WireHint({ full, held, done }: { full: GraphView; held: Held | null; done: () => void }) {
  const graph = useContext(GraphContext);
  const c = useConnection();
  let text = held?.text ?? null;
  const adapter = c.inProgress ? null : (held?.adapter ?? null);
  if (c.inProgress && graph && c.toHandle) {
    // Dragged from an input, the wire runs the other way
    const [src, dst] = c.fromHandle?.type === "source" ? [c.fromHandle, c.toHandle] : [c.toHandle, c.fromHandle];
    text =
      dst && src
        ? wireProblem(full, graph, {
            source: src.nodeId,
            sourceHandle: src.id,
            target: dst.nodeId,
            targetHandle: dst.id,
          })
        : null;
  } else if (c.inProgress) {
    text = null;
  }
  if (!text) return null;
  return (
    <Panel position="bottom-center" className="hint-panel">
      <div className="wire-hint" id="wire-hint">
        {text}
        {adapter && (
          <button
            id="write-adapter"
            className="tool"
            title={`fw scaffold ${adapter.portType} --kind adapter --to ${adapter.msg}`}
            onClick={() => {
              host.postMessage({ type: "writeAdapter", portType: adapter.portType, msg: adapter.msg });
              done();
            }}
          >
            Write a TypeAdapter…
          </button>
        )}
      </div>
    </Panel>
  );
}

// What the whole of a problem points at, for its row in the list
export function problemItems(p: Problem): { nodes: string[]; edges: string[] } {
  return {
    nodes: [
      ...p.blocks,
      ...p.resources,
      ...p.boxes.map((b) => BOX_ID + b),
      ...p.ports.map((x) => x.slice(0, x.indexOf("."))),
    ],
    edges: p.edges.map((e) => `${e.from} -> ${e.to}`),
  };
}

// The toolbar has two kinds of thing. Its buttons do something (Run, Build, ...); a notice tells that something is so
// (crashes, unsaved params, problems) and opens its list. A notice is round, coloured by how bad it is and has an icon,
// so that it does not read as a button; it is there while what it tells is so, and only then. The icon is the style's
// (::before), so that the notice's text is what it says.
type NoticeLevel = "error" | "warning" | "info";
const NOTICE_ICON = { error: "alertCircle", warning: "alertTriangle", info: "info" } as const;
function Notice({
  id,
  level,
  title,
  onClick,
  children,
}: {
  id: string;
  level: NoticeLevel;
  title?: string;
  onClick: () => void;
  children: ReactNode;
}) {
  return (
    <button id={id} className={`notice notice-${level}`} title={title} onClick={onClick}>
      <Icon name={NOTICE_ICON[level]} size={13} />
      <span>{children}</span>
    </button>
  );
}

// A problem one click fixes: what the button says and does, and the name the tests find it by
export interface ProblemFix {
  id: string;
  label: string;
  title: string;
  run: () => void;
}

export function ProblemList({
  problems,
  go,
  open,
  toggle,
  fix = () => null,
}: {
  problems: Problem[];
  go: (p: Problem) => void;
  open: boolean;
  toggle: () => void;
  fix?: (p: Problem) => ProblemFix | null;
}) {
  const shown = problems.filter((p) => p.severity !== "info");
  if (shown.length === 0) return null;
  const errors = shown.filter((p) => p.severity === "error").length;
  const warnings = shown.length - errors;
  const parts = [
    errors > 0 && `${errors} error${errors === 1 ? "" : "s"}`,
    warnings > 0 && `${warnings} warning${warnings === 1 ? "" : "s"}`,
  ].filter(Boolean);
  return (
    <>
      <Notice id="problems-button" level={errors > 0 ? "error" : "warning"} onClick={toggle}>
        {parts.join(", ")}
      </Notice>
      {open && (
        <div id="problems-list" className="problem-list">
          {shown.map((p, i) => {
            const f = fix(p);
            return (
              <div key={i} className={`problem problem-${p.severity}`} onClick={() => go(p)}>
                {p.message}
                {f && (
                  <button
                    className="tool problem-fix"
                    data-problem-fix={f.id}
                    title={f.title}
                    onClick={(e) => {
                      e.stopPropagation();
                      f.run();
                    }}
                  >
                    {f.label}
                  </button>
                )}
              </div>
            );
          })}
        </div>
      )}
    </>
  );
}

export function CrashList({ crashes, open, toggle }: { crashes: CrashRecord[]; open: boolean; toggle: () => void }) {
  if (crashes.length === 0) return null;
  return (
    <>
      <Notice id="crashes-button" level="error" onClick={toggle}>
        {crashes.length} crash{crashes.length === 1 ? "" : "es"}
      </Notice>
      {open && (
        <div id="crashes-list" className="problem-list crash-list">
          {[...crashes].reverse().map((c) => (
            <div key={`${c.pid}/${c.time}`} className="crash">
              <span className="crash-box">{c.box}</span>
              <span>pid {c.pid}</span>
              <span>{new Date(c.time * 1000).toLocaleString()}</span>
            </div>
          ))}
          <div className="crash-note">Process disconnected unexpectedly — see terminal output</div>
          <div className="crash-actions">
            <button
              id="crashes-clear"
              className="tool"
              onClick={() => {
                host.postMessage({ type: "clearCrashes" });
                toggle();
              }}
            >
              Clear
            </button>
          </div>
        </div>
      )}
    </>
  );
}

export interface ParamsState {
  groups: PendingGroup[];
  failure: string | null;
  result: ParamsResult | null;
}
export const NO_PARAMS: ParamsState = { groups: [], failure: null, result: null };

const groupName = (g: PendingGroup) => `${g.scope ? `#${g.scope} ` : ""}${g.group || "(default group)"}`;

// What the last Commit or Discard did, under the notices: it is not a notice (nothing stays so), and not a button. Done
// with nothing more to say, it goes by itself; an error, a refusal or a note stays until its \u00D7.
const OUTCOME_MS = 4000;
const outcomeStays = (r: ParamsResult) => r.error !== null || r.refused.length > 0 || r.notes.length > 0;
export function ParamsOutcome({ result, forget }: { result: ParamsResult | null; forget: () => void }) {
  useEffect(() => {
    if (!result || outcomeStays(result)) return;
    const t = setTimeout(forget, OUTCOME_MS);
    return () => clearTimeout(t);
    // forget is another function at each render, which must not start the time again
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [result]);
  if (!result) return null;
  const verb = result.op === "commit" ? "written" : "discarded";
  const stays = outcomeStays(result);
  return (
    <div id="params-result" className={`params-result${stays ? "" : " params-result-going"}`}>
      <div className="params-result-head">
        {result.error ? (
          <span className="params-result-error">{result.error}</span>
        ) : (
          <span className="params-done">
            <Icon name="check" size={13} className="params-done-icon" />
            {result.done} change{result.done === 1 ? "" : "s"} {verb}
          </span>
        )}
        {stays && (
          <button
            id="params-result-close"
            className="params-result-close"
            title="Close"
            aria-label="Close"
            onClick={forget}
          >
            <Icon name="x" size={12} />
          </button>
        )}
      </div>
      {result.refused.map((r) => (
        <div key={r} className="problem problem-error params-refused">
          {r}
        </div>
      ))}
      {result.notes.map((n) => (
        <div key={n} className="problem problem-warning params-note">
          {n}
        </div>
      ))}
    </div>
  );
}

// Nothing is ticked by itself: a commit changes a file, a discard changes what runs
export function ParamsPanel({ state, open, toggle }: { state: ParamsState; open: boolean; toggle: () => void }) {
  const { groups, failure } = state;
  const [ticked, setTicked] = useState<ReadonlySet<string>>(new Set());
  useEffect(() => {
    const there = new Set(groups.map(unitKey));
    setTicked((before) =>
      [...before].every((k) => there.has(k)) ? before : new Set([...before].filter((k) => there.has(k))),
    );
  }, [groups]);
  if (groups.length === 0 && !failure) return null;

  const tick = (keys: string[], on: boolean) =>
    setTicked((before) => {
      const next = new Set(before);
      for (const k of keys) {
        if (on) next.add(k);
        else next.delete(k);
      }
      return next;
    });
  const keys = groups.reduce((n, g) => n + g.lines.length, 0);
  const chosen = groups.filter((g) => ticked.has(unitKey(g)));
  const saved = chosen.filter((g) => g.persist);
  const units = (of: PendingGroup[]) => of.map(({ file, scope, group }) => ({ file, scope, group }));
  const files = [...new Set(groups.map((g) => g.file))];
  const warn = failure || groups.some((g) => g.conflict);
  return (
    <>
      <Notice
        id="params-button"
        level={warn ? "warning" : "info"}
        title="Changes that apply now and are not in the YAML files"
        onClick={toggle}
      >
        {failure ? "Unsaved params?" : `${keys} unsaved param${keys === 1 ? "" : "s"}`}
      </Notice>
      {open && (
        <div id="params-list" className="problem-list params-list">
          {failure && (
            <div id="params-failure" className="problem problem-error">
              {failure}
            </div>
          )}
          {files.map((file) => {
            const own = groups.filter((g) => g.file === file);
            const ownKeys = own.map(unitKey);
            const some = ownKeys.some((k) => ticked.has(k));
            const all = ownKeys.every((k) => ticked.has(k));
            return (
              <div key={file} className="params-file" data-file={file}>
                <label className="params-file-name">
                  <input
                    type="checkbox"
                    checked={all}
                    ref={(el) => {
                      if (el) el.indeterminate = some && !all;
                    }}
                    onChange={(e) => tick(ownKeys, e.target.checked)}
                  />
                  config/{file}
                  {own[0].elsewhere && <span className="params-tag params-elsewhere">not read by this graph</span>}
                </label>
                {own.map((g) => (
                  <div key={unitKey(g)} className="params-group" data-group={`${file}${g.scope}@${g.group}`}>
                    <label className="params-group-name">
                      <input
                        type="checkbox"
                        checked={ticked.has(unitKey(g))}
                        onChange={(e) => tick([unitKey(g)], e.target.checked)}
                      />
                      {groupName(g)}
                      {!g.persist && (
                        <span
                          className="params-tag params-never"
                          title="PERSIST(never): applies while it runs, never written to the file"
                        >
                          not saved
                        </span>
                      )}
                      {g.conflict && (
                        <span className="params-tag params-conflict" title="Discard it, or set it again">
                          file changed
                        </span>
                      )}
                    </label>
                    {g.lines.map((l) => (
                      <div key={l.key} className="params-line">
                        <span className="params-key">{l.key}</span>
                        {l.now === null ? (
                          <span className="params-absent">(not in the file)</span>
                        ) : (
                          <span className="params-old">{l.now}</span>
                        )}
                        <span className="params-arrow">→</span>
                        <span className="params-new">{l.value}</span>
                        {l.proposal && (
                          <span
                            className="params-tag params-proposal"
                            title="Proposed by an algorithm: takes effect when committed"
                          >
                            proposal
                          </span>
                        )}
                      </div>
                    ))}
                  </div>
                ))}
              </div>
            );
          })}
          {groups.length > 0 && (
            <div className="crash-actions">
              <button
                id="params-commit"
                className="tool"
                disabled={saved.length === 0}
                title={saved.length === 0 ? "Tick the groups to write first" : "Write the ticked groups to their files"}
                onClick={() => host.postMessage({ type: "commitParams", units: units(saved) })}
              >
                Commit
              </button>
              <button
                id="params-discard"
                className="tool"
                disabled={chosen.length === 0}
                title={
                  chosen.length === 0
                    ? "Tick the groups to drop first"
                    : "Drop the ticked groups: what runs goes back to the files' values"
                }
                onClick={() => host.postMessage({ type: "discardParams", units: units(chosen) })}
              >
                Discard
              </button>
            </div>
          )}
        </div>
      )}
    </>
  );
}

export function BudgetView({ budget }: { budget: ThreadBudget | null }) {
  if (!budget) return null;
  const over = budget.cores > 0 && budget.total > budget.cores;
  const title = budget.cores_declared
    ? "Threads of all boxes / cores: in the graph"
    : "Threads of all boxes / cores of this machine: the graph has no cores:";
  return (
    <span id="budget" className={`budget${over ? " budget-over" : ""}`} title={title}>
      {budget.total} / {budget.cores || "?"} cores{budget.cores_declared ? "" : " (this machine)"}
    </span>
  );
}

const STATE_TEXT: Record<RunView["state"], string> = {
  idle: "",
  starting: "Starting…",
  running: "Running",
  stopping: "Stopping…",
};

export function RunButtons({ run }: { run: RunView }) {
  // Run says which target it runs: the one of Real | Sim, here and in the title bar. What comes and goes is at the left.
  const target = useContext(TargetContext);
  // A graph that names no robot has no hardware: Real runs it on this machine, and says so
  const robotless = useContext(GraphContext)?.world.none ?? true;
  return (
    <>
      <span id="run-state" className={`run-state run-${run.state}`}>
        {STATE_TEXT[run.state]}
      </span>
      {run.external && (
        <span
          id="run-external"
          className="run-note"
          title="Started with ros2 launch, not fw launch: stop it the way it was started"
        >
          not started here
        </span>
      )}
      {run.recording && (
        <button
          id="run-recording"
          className={`tool run-recording${run.records ? "" : " run-recording-off"}`}
          title={
            run.records
              ? `Recording to ${run.recording}: reveal in file manager`
              : `Nothing is recorded: no running box sets tap_record: true. Session folder ${run.recording}, removed at the end: reveal in file manager`
          }
          onClick={() => host.postMessage({ type: "revealRecording" })}
        >
          <span className={`ui-dot${run.records ? " ui-dot-error" : ""}`} />
          <span>{run.recording.split(/[\\/]/).pop()}</span>
        </button>
      )}
      {run.state === "running" && (
        <button
          id="open-live"
          className="tool"
          title="Open live telemetry in fw viewer"
          onClick={() => host.postMessage({ type: "openLive" })}
        >
          Live
        </button>
      )}
      <TargetSwitch />
      {run.canStop ? (
        <button id="stop" className="tool run-button" onClick={() => host.postMessage({ type: "stop" })}>
          Stop
        </button>
      ) : (
        <button
          id="run"
          className="tool tool-primary run-button"
          disabled={!run.canRun}
          data-target={target}
          title={
            target === "sim"
              ? "fw launch --target sim: robot hardware bound to simulated world"
              : robotless
                ? "fw launch: run on this machine (the graph names no robot)"
                : "fw launch: run on robot hardware"
          }
          onClick={() => host.postMessage({ type: "run" })}
        >{`Run · ${target}`}</button>
      )}
    </>
  );
}

// Real | Sim: the target the canvas shows and Run runs (the title bar's switch too). Sim with no robot yet has no world.
// A sub-graph has neither: it runs in the graph that places it.
function TargetSwitch() {
  const target = useContext(TargetContext);
  const graph = useContext(GraphContext);
  const elsewhere = useContext(ElsewhereContext);
  const none = graph?.world.none ?? true;
  if (graph?.subgraph) return null;
  // What only the other target's check found: its count here, so that switching is not hiding it
  const found = (t: Target) => {
    if (elsewhere?.target !== t || t === target) return null;
    const n = elsewhere.errors + elsewhere.warnings;
    const what = [
      elsewhere.errors && `${elsewhere.errors} error${elsewhere.errors > 1 ? "s" : ""}`,
      elsewhere.warnings && `${elsewhere.warnings} warning${elsewhere.warnings > 1 ? "s" : ""}`,
    ]
      .filter(Boolean)
      .join(" and ");
    return {
      n,
      level: elsewhere.errors > 0 ? "error" : "warning",
      title: `${what} only the ${t} target finds: switch to ${t === "real" ? "Real" : "Sim"} to see them`,
    };
  };
  const one = (t: Target, label: string, title: string) => {
    const f = found(t);
    return (
      <button
        id={`target-switch-${t}`}
        className={`target-switch-one${target === t ? " target-on" : ""}`}
        aria-pressed={target === t}
        title={f ? `${title}\n${f.title}` : title}
        onClick={() => target !== t && host.postMessage({ type: "setTarget", target: t })}
      >
        {label}
        {f && (
          <span className={`target-elsewhere target-elsewhere-${f.level}`} title={f.title}>
            <span className="ui-sr-only">⚠</span>
            <Icon name="alertTriangle" size={12} />
            {f.n}
          </span>
        )}
      </button>
    );
  };
  return (
    <span id="target-switch" className="target-switch" data-target={target}>
      {one("real", "Real", none ? "On this machine: the graph names no robot" : "On the robot, with its own hardware")}
      {one(
        "sim",
        "Sim",
        none
          ? "In the simulated world: add the graph's robot first (the robot node's Add robot…)"
          : "In the simulated world, the robot's hardware the world's",
      )}
    </span>
  );
}

// By the mouse, not in a corner of the canvas: there it went under the toolbar, which a run makes wider. It opens
// toward the middle of the window, so that it is never cut by the window's edge.
export function EdgeHint({ at, lines }: { at: { x: number; y: number }; lines: string[] }) {
  const left = at.x > window.innerWidth / 2;
  const up = at.y > window.innerHeight / 2;
  const GAP = 14;
  const style: CSSProperties = {
    left: left ? undefined : at.x + GAP,
    right: left ? window.innerWidth - at.x + GAP : undefined,
    top: up ? undefined : at.y + GAP,
    bottom: up ? window.innerHeight - at.y + GAP : undefined,
  };
  return (
    <div id="edge-hint" className="edge-hint" style={style}>
      {lines.map((l, i) => (
        <div key={i}>{l}</div>
      ))}
    </div>
  );
}
