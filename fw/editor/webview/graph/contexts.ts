// What the canvas gives its nodes and panels: fw check's marks, the live numbers, the graph, the target, the taps
import { createContext } from "react";
import type { EdgeFocus } from "../edge_focus";
import type { Elsewhere, FileTap, GraphView, Problem, Target, TapKind, WorldLive } from "../../shared/protocol";
import { NO_LIVE } from "../../shared/live_stats";
import type { Live, TapRefused, TapState, TapSwitch } from "../../shared/live_stats";

// ---- What fw check marks ----

export type Marks = { errors: number; warnings: number; messages: string[] };
export interface ProblemIndex {
  blocks: Map<string, Marks>;  // blocks and resources share names
  ports: Map<string, Marks>;
  edges: Map<string, Marks>;
  boxes: Map<string, Marks>;
}

export const edgeKey = (from: string, to: string) => `${from}\0${to}`;

export function indexProblems(problems: Problem[]): ProblemIndex {
  const index: ProblemIndex = { blocks: new Map(), ports: new Map(), edges: new Map(), boxes: new Map() };
  const mark = (map: Map<string, Marks>, key: string, p: Problem) => {
    const m = map.get(key) ?? { errors: 0, warnings: 0, messages: [] };
    map.set(key, m);
    if (p.severity === "error") m.errors++;
    else m.warnings++;
    m.messages.push(p.message);
  };
  for (const p of problems) {
    for (const b of new Set([...p.blocks, ...p.resources])) mark(index.blocks, b, p);
    for (const port of p.ports) mark(index.ports, port, p);
    for (const e of p.edges) mark(index.edges, edgeKey(e.from, e.to), p);
    for (const b of p.boxes) mark(index.boxes, b, p);
  }
  return index;
}

const NO_PROBLEMS = indexProblems([]);
export const ProblemContext = createContext<ProblemIndex>(NO_PROBLEMS);
export const OverPortContext = createContext<(port: EdgeFocus | null) => void>(() => {});
export const LiveContext = createContext<Live>(NO_LIVE);
// The node whose name is to be edited now (one just placed), and that this was done
export const RenameContext = createContext<{ node: string | null; taken: () => void }>({ node: null, taken: () => {} });

export const markClass = (m: Marks | undefined) => (!m ? "" : m.errors > 0 ? " mark-error" : " mark-warning");

export const GraphContext = createContext<GraphView | null>(null);
export const TargetContext = createContext<Target>("real");
// What only the other target's check found (plan 2026-12-07 §3): counted on its side of the Real | Sim switch
export const ElsewhereContext = createContext<Elsewhere | null>(null);
export type WorldLiveState = { live: WorldLive | null; failure: string | null; looking: boolean };
export const WorldLiveContext = createContext<WorldLiveState>({ live: null, failure: null, looking: false });  // what the canvas shows: the robot, or the simulated world
export const SelectionContext = createContext<string[]>([]);  // the selected blocks

export interface TapControl {
  asked: ReadonlyMap<string, TapState>;
  refused: TapRefused[];
  press: (pid: number, kind: TapKind, target: string, which: TapSwitch, next: TapState) => void;
}
export const TapContext = createContext<TapControl>({ asked: new Map(), refused: [], press: () => {} });

// The taps the file writes (§4.10): set before a run, each run starts with them
export interface FileTaps { taps: FileTap[]; recording: string[] }
export const FileTapContext = createContext<FileTaps>({ taps: [], recording: [] });
