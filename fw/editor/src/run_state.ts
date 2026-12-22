// What the Run and Stop buttons show (§4.9). Separate from VS Code so that a test can run it. The agent tells what runs;
// the process we started only covers the time before its boxes appear and after they are gone.
import * as crypto from "node:crypto";
import type { BoxInfo } from "./agent_client";
import type { SubFile } from "./check";
import type { CrashRecord } from "../shared/protocol";
import type { BoxFailure, RunView } from "../shared/protocol";

export function runView(input: {
  childAlive: boolean;
  stopping: boolean;
  boxes: BoxInfo[];
  textSha: string;
  exit: string | null;
  boxFailures?: BoxFailure[];
  failure: string | null;
  agentFailure: string | null;
  crashes: CrashRecord[];
  // The boxes of the text that write into the session: tap_record: true, or a block path with {session}. None given: all
  recorders?: string[];
}): RunView {
  const { childAlive, stopping, boxes } = input;
  const live = childAlive || boxes.length > 0;
  const state = !live ? "idle" : stopping ? "stopping" : boxes.length > 0 ? "running" : "starting";
  const stoppable = childAlive || boxes.some((b) => b.launch_pid !== null);
  return {
    state,
    canRun: state === "idle",
    canStop: live && !stopping && stoppable,
    external: live && !stoppable,
    stale: boxes.some((b) => b.sha256 !== input.textSha),
    exit: state === "idle" ? input.exit : null,
    boxFailures: input.boxFailures ?? [],
    failure: input.failure,
    agentFailure: input.agentFailure,
    crashes: input.crashes,
    recording: live ? boxes.find((b) => b.session)?.session ?? null : null,
    records: live && boxes.some((b) => !input.recorders || input.recorders.includes(b.box)),
  };
}

// The sha256 a box gives for a graph with this text (fw's GraphFile::sha256): the text's own, or, when it places
// sub-graphs, that of the text followed by each sub-graph file read and its sha256
export function graphSha(text: string, subFiles: SubFile[]): string {
  let all = text;
  for (const f of subFiles) all += "\n" + f.file + "\n" + f.sha256;
  return crypto.createHash("sha256").update(all).digest("hex");
}

// Only a fw launch gets the signal: a box can outlive the one that started it, and the number can be someone else's by now
export function isFwLaunch(command: string): boolean {
  return /(^|[/\s])fw launch(\s|$)/.test(command);
}
