import { ReactFlowProvider } from "@xyflow/react";
import { useEffect, useMemo, useRef, useState } from "react";
import { createRoot } from "react-dom/client";
import { PageGuard, tellPageErrors } from "../../shared/page_guard";
import { groupOnly } from "../shared/group_view";
import type { Live, TapRefused, TapState } from "../shared/live_stats";
import { addSample, NO_LIVE, removeBox, settleAsked } from "../shared/live_stats";
import type {
  Elsewhere,
  GraphView,
  PaletteItem,
  Problem,
  RunView,
  Target,
  ThreadBudget,
  ToWebview,
} from "../shared/protocol";
import { Canvas } from "./graph/canvas";
import type { FileTaps, TapControl, WorldLiveState } from "./graph/contexts";
import { ElsewhereContext, FileTapContext, RenameContext, TapContext, WorldLiveContext } from "./graph/contexts";
import { host } from "./graph/host";
import type { Routes } from "./graph/model";
import { Palette } from "./graph/palette";
import type { ParamsState } from "./graph/panels";
import { NO_PARAMS } from "./graph/panels";
import { answerProbe } from "./test_probe";
import "@xyflow/react/dist/style.css";
import "./style.css";

const FOCUS = document.body.dataset.group ?? null; // a group's own tab

function App() {
  const [graph, setGraph] = useState<GraphView | null>(null);
  const [routes, setRoutes] = useState<Routes>({});
  const [exposed, setExposed] = useState<Record<string, string[]>>({});
  const [parseError, setParseError] = useState<string | null>(null);
  const [status, setStatus] = useState<{ message: string | null; build: boolean }>({ message: null, build: false });
  const [palette, setPalette] = useState<{ items: PaletteItem[]; failure: string | null; hint: string | null }>({
    items: [],
    failure: null,
    hint: null,
  });
  const [editError, setEditError] = useState<string | null>(null);
  const [problems, setProblems] = useState<{
    problems: Problem[];
    budget: ThreadBudget | null;
    elsewhere: Elsewhere | null;
  }>({ problems: [], budget: null, elsewhere: null });
  const [fitNonce, setFitNonce] = useState(0);
  const [run, setRun] = useState<RunView | null>(null);
  const [live, setLive] = useState<Live>(NO_LIVE);
  const [asked, setAsked] = useState<ReadonlyMap<string, TapState>>(new Map());
  const [refused, setRefused] = useState<TapRefused[]>([]);
  const [fileTaps, setFileTaps] = useState<FileTaps>({ taps: [], recording: [] });
  const [params, setParams] = useState<ParamsState>(NO_PARAMS);
  const [renameNow, setRenameNow] = useState<string | null>(null);
  const [target, setTarget] = useState<Target>("real");
  const [worldLive, setWorldLive] = useState<WorldLiveState>({ live: null, failure: null, looking: false });
  const renaming = useMemo(() => ({ node: renameNow, taken: () => setRenameNow(null) }), [renameNow]);
  const manifestSeen = useRef(false);
  useEffect(() => setAsked((old) => settleAsked(old, live)), [live]);
  const tapControl = useMemo<TapControl>(
    () => ({
      asked,
      refused,
      press: (pid, kind, target, which, next) => {
        setAsked((old) => new Map(old).set(target, next));
        host.postMessage({ type: "tap", pid, kind, target, which, ...next });
      },
    }),
    [asked, refused],
  );
  useEffect(() => {
    const probing = document.body.hasAttribute("data-probe");
    const onMessage = ({ data }: MessageEvent<ToWebview>) => {
      if (data.type === "graph") {
        if (data.graph) {
          setGraph(data.graph);
          setRoutes(data.routes);
          setExposed(data.exposed);
        }
        setParseError(data.parseError);
      } else if (data.type === "status") {
        setStatus({ message: data.message, build: data.build ?? false });
      } else if (data.type === "problems") {
        setProblems({ problems: data.problems, budget: data.budget, elsewhere: data.elsewhere ?? null });
      } else if (data.type === "palette") {
        setPalette({ items: data.items, failure: data.failure, hint: data.hint ?? null });
        // The first manifest gives the blocks all their ports: taller, so what fit before may not any more
        if (data.items.length > 0 && !manifestSeen.current) {
          manifestSeen.current = true;
          setFitNonce((n) => n + 1);
        }
      } else if (data.type === "editResult") {
        setEditError(data.error);
      } else if (data.type === "run") {
        setRun(data.run);
      } else if (data.type === "live") {
        setLive((old) => addSample(old, data.sample));
      } else if (data.type === "params") {
        setParams((before) => ({ ...before, groups: data.groups, failure: data.failure }));
      } else if (data.type === "paramsResult") {
        setParams((before) => ({ ...before, result: data.result }));
      } else if (data.type === "target") {
        setTarget(data.target);
      } else if (data.type === "worldLive") {
        setWorldLive({ live: data.live, failure: data.failure, looking: data.looking });
      } else if (data.type === "renameNow") {
        setRenameNow(data.node);
      } else if (data.type === "liveGone") {
        setLive((old) => removeBox(old, data.pid));
      } else if (data.type === "fileTaps") {
        setFileTaps({ taps: data.taps, recording: data.recording });
      } else if (data.type === "taps") {
        setRefused(data.refused);
        if (data.failed !== null) {
          const failed = data.failed;
          setAsked((old) => {
            const next = new Map(old);
            next.delete(failed);
            return next;
          });
        }
      } else if (data.type === "probe" && probing) {
        void answerProbe(data.probe).then((value) => host.postMessage({ type: "answer", id: data.id, value }));
      }
    };
    window.addEventListener("message", onMessage);
    host.postMessage({ type: "ready" });
    return () => window.removeEventListener("message", onMessage);
  }, []);
  return (
    <div className="page">
      {graph?.readOnly && (
        <div className="banner" id="read-only">
          {graph.readOnly}
        </div>
      )}
      {parseError && (
        <div className="banner banner-error" id="parse-error">
          Parse error — showing last valid graph: {parseError}
        </div>
      )}
      {status.message && (
        <div className="banner" id="check-status">
          {status.message}
          {status.build && (
            <button
              id="status-build"
              className="tool banner-action"
              onClick={() => host.postMessage({ type: "build" })}
            >
              Build
            </button>
          )}
        </div>
      )}
      {palette.failure && (
        <div className="banner" id="manifest-status">
          {palette.failure}
        </div>
      )}
      {editError && (
        <div className="banner banner-error" id="edit-error">
          {editError}
        </div>
      )}
      {run?.agentFailure && (
        <div className="banner" id="agent-status">
          {run.agentFailure}
        </div>
      )}
      {run?.failure && (
        <div className="banner banner-error" id="run-failure">
          {run.failure}
        </div>
      )}
      {run?.exit && (
        <div className="banner banner-error" id="run-exit">
          {run.exit}: see its terminal
        </div>
      )}
      {run?.boxFailures.map((f, i) => (
        <div key={i} className="banner banner-error" data-box-failed={f.box}>
          Box {f.box} {f.started ? `ended with exit code ${f.code}` : "did not start"}: {f.reason ?? "see its terminal"}
          {run.state === "running" && ". The other boxes run on without it."}
        </div>
      ))}
      {run?.stale && (
        <div className="banner" id="run-stale">
          Graph modified since launch — restart to apply
        </div>
      )}
      <div className="workspace">
        {FOCUS === null && <Palette items={palette.items} hint={palette.hint} />}
        <div className="canvas">
          {graph && FOCUS !== null && !groupOnly(graph, FOCUS) && (
            <div className="banner" id="group-gone">
              The group {FOCUS} has no blocks any more
            </div>
          )}
          {graph && (FOCUS === null || groupOnly(graph, FOCUS)) && (
            <ReactFlowProvider>
              <TapContext.Provider value={tapControl}>
                <FileTapContext.Provider value={fileTaps}>
                  <RenameContext.Provider value={renaming}>
                    <WorldLiveContext.Provider value={worldLive}>
                      <ElsewhereContext.Provider value={problems.elsewhere}>
                        <Canvas
                          graph={graph}
                          focus={FOCUS}
                          exposed={exposed}
                          routes={routes}
                          problems={problems.problems}
                          budget={problems.budget}
                          fitNonce={fitNonce}
                          run={run}
                          live={live}
                          params={params}
                          forgetParamsResult={() => setParams((before) => ({ ...before, result: null }))}
                          target={target}
                        />
                      </ElsewhereContext.Provider>
                    </WorldLiveContext.Provider>
                  </RenameContext.Provider>
                </FileTapContext.Provider>
              </TapContext.Provider>
            </ReactFlowProvider>
          )}
        </div>
      </div>
    </div>
  );
}

const tellError = (message: string, stack: string) => host.postMessage({ type: "pageError", message, stack });
tellPageErrors(tellError);
// The tests' questions while the page says it could not be drawn: App, which answers them, is gone then
if (document.body.hasAttribute("data-probe"))
  window.addEventListener("message", ({ data }: MessageEvent<ToWebview>) => {
    if (data.type === "probe" && document.getElementById("page-error"))
      void answerProbe(data.probe).then((value) => host.postMessage({ type: "answer", id: data.id, value }));
  });
createRoot(document.getElementById("root")!).render(
  <PageGuard tell={tellError} safe="The file is not changed" log="fw">
    <App />
  </PageGuard>,
);
