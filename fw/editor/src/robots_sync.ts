// The project's robot and the shared one of its name: what fw robots diff and fw robots sync say, and how the editor
// asks before one is copied over the other
import * as path from "node:path";
import { sharedInWords } from "../shared/shared_robot";

// What fw robots sync did, or with --dry-run would do
export interface RobotsSync {
  name: string;
  from: string;
  to: string;
  done: boolean;
  written: string[]; // relative to the robot's folder
  fresh: string[]; // of those: not there before
  onlyThere: string[]; // left as they are
  lost: string[]; // of those written: what was there is committed nowhere
  note: string;
  error: string; // why not; empty: nothing stopped it
}

const strings = (v: unknown): string[] => (Array.isArray(v) ? v.filter((x): x is string => typeof x === "string") : []);
const text = (v: unknown): string => (typeof v === "string" ? v : "");

function parsed(stdout: string, version: string): Record<string, unknown> | null {
  try {
    const doc: unknown = JSON.parse(stdout);
    return typeof doc === "object" && doc !== null && (doc as Record<string, unknown>)[version] === 1
      ? (doc as Record<string, unknown>)
      : null;
  } catch {
    return null;
  }
}

// fw robots sync --json; null: not that, or of a version this editor does not know
export function readRobotsSync(stdout: string): RobotsSync | null {
  const doc = parsed(stdout, "fw_robots_sync");
  return (
    doc && {
      name: text(doc.name),
      from: text(doc.from),
      to: text(doc.to),
      done: doc.done === true,
      written: strings(doc.written),
      fresh: strings(doc.new),
      onlyThere: strings(doc.only_there),
      lost: strings(doc.lost),
      note: text(doc.note),
      error: text(doc.error),
    }
  );
}

// fw robots diff --json: for each of the project's own robots, by its folder, whether it is the shared one
export function readRobotStates(stdout: string): Map<string, string> {
  const robots = parsed(stdout, "fw_robots_diff")?.robots;
  return new Map(
    (Array.isArray(robots) ? (robots as Record<string, unknown>[]) : []).map((r) => [
      text(r.folder),
      sharedInWords(text(r.state), Array.isArray(r.differences) ? r.differences.length : 0),
    ]),
  );
}

const SHOWN = 12;
function listed(files: string[], mark: (f: string) => string = () => ""): string {
  const more = files.length - SHOWN;
  return [...files.slice(0, SHOWN).map((f) => `  ${f}${mark(f)}`), ...(more > 0 ? [`  and ${more} more`] : [])].join(
    "\n",
  );
}

export const filesCount = (n: number) => `${n} file${n === 1 ? "" : "s"}`;

// The question before a sync, from its dry run
export function syncQuestion(plan: RobotsSync, toShared: boolean): { message: string; detail: string } {
  const files = filesCount(plan.written.length);
  const first = plan.fresh.length === plan.written.length && plan.onlyThere.length === 0;
  const message = first
    ? toShared
      ? `Copy this project's ${plan.name} (${files}) into the shared robots?`
      : `Copy the shared ${plan.name} (${files}) into this project?`
    : toShared
      ? `Copy ${files} of this project's ${plan.name} over the shared one?`
      : `Copy ${files} of the shared ${plan.name} over this project's?`;
  return {
    message,
    detail: [
      `To ${plan.to}:`,
      listed(plan.written, (f) => (plan.fresh.includes(f) ? " (new)" : "")),
      ...(plan.onlyThere.length > 0 ? ["Only there, left as they are:", listed(plan.onlyThere)] : []),
      ...(toShared ? ["Every project and simulated world that uses this robot reads the shared one."] : []),
    ].join("\n"),
  };
}

// And a second one when something would be gone for good
export function lostQuestion(plan: RobotsSync): { message: string; detail: string } {
  return {
    message: `What is in ${filesCount(plan.lost.length)} of ${plan.to} now is not committed in git, and would be lost`,
    detail: `${listed(plan.lost)}\nTo keep it, cancel and commit first.`,
  };
}

// What to say once it is done
export function syncDone(r: RobotsSync, toShared: boolean): string {
  return [
    `Copied ${filesCount(r.written.length)} into ${r.to}.`,
    ...(r.note ? [`Note: ${r.note}.`] : []),
    ...(toShared ? ["A world that is open has the robot from before: reload it in fw sim."] : []),
  ].join(" ");
}

// A file of a robot's folder that matters to what it is: not git's own
export const isRobotFile = (folder: string, file: string): boolean => {
  const rel = path.relative(folder, file);
  return rel !== "" && !rel.split(path.sep).some((p) => p === ".." || p === ".git");
};
