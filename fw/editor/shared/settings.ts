// The settings of the graph file that are one value each (no React, no Node or VS Code imports): a box's, a block's and
// an input's. What each takes, what there is where the file says nothing, and why one cannot be written where it would
// mean nothing. The details panel draws them from here, and the host writes them (set_box, set_block, set_input).
// What fw takes is said by src/graph_file.cpp and src/validate.cpp; test/unit_settings.ts holds the defaults to the
// reference page's.
import type { GraphBlock, GraphPort } from "./protocol";

export interface Known {
  value: string;
  label?: string; // what the menu shows, where that is not the value
  title?: string;
  off?: string; // why it cannot be chosen
}

export interface Setting<Key extends string = string> {
  key: Key;
  as: "count" | "time" | "flag" | "choice";
  title: string;
  byDefault: string | null; // what there is when it is not written; null: nothing of its own, and without says what then
  without?: string;
  needed?: boolean; // it has to be written
  min?: number; // a count's
  max?: number;
  words?: readonly Known[]; // a time's values that are no time
  options?: readonly Known[]; // a choice's
}

// A setting as it is in the file, and why it cannot be written (only when it is not there: what is there can be taken out)
export interface SettingNow<Key extends string = string> extends Setting<Key> {
  written: string | null;
  off?: string;
}

// A time as the file writes one, in the largest unit that gives a whole number
export function durationText(ns: number): string {
  for (const [unit, n] of [
    ["s", 1e9],
    ["ms", 1e6],
    ["us", 1e3],
  ] as const)
    if (ns !== 0 && ns % n === 0) return `${ns / n}${unit}`;
  return `${ns}ns`;
}

// ---- A box

export const BOX_SETTINGS = [
  {
    key: "workers",
    as: "count",
    byDefault: "2",
    min: 1,
    title: "The threads that run its blocks' handlers, and that decode what comes from other boxes and from ROS",
  },
  {
    key: "stop_timeout",
    as: "time",
    byDefault: "5s",
    title: "How long stopping waits for the blocks; after it the box ends with exit code 3",
  },
  {
    key: "eos_timeout",
    as: "time",
    byDefault: "5s",
    title:
      "When the data ends, how long to wait for the last of it between boxes; after it a warning says what was lost",
  },
  {
    key: "connect_timeout",
    as: "time",
    byDefault: "30s",
    title: "As a job, how long this box waits for the others to connect",
  },
  {
    key: "stats_window",
    as: "time",
    byDefault: "1s",
    title: "How long its statistics are of: the numbers on the canvas and in fw top",
  },
  {
    key: "detection_min_samples",
    as: "count",
    byDefault: "20",
    min: 1,
    title: "How many samples an input without a max_wait needs before a warning says that it waits too long",
  },
  {
    key: "tap_record",
    as: "flag",
    byDefault: "false",
    title: "Write what its taps record into the run's session; a tap's record switch turns this on",
  },
  {
    key: "tap_queue",
    as: "count",
    byDefault: "256",
    min: 1,
    title: "How many tapped items wait to be recorded and published; what comes when it is full is dropped and counted",
  },
] as const satisfies readonly Setting[];
export type BoxKey = (typeof BOX_SETTINGS)[number]["key"] | RestartKey;

// How often a box, or a block, is restarted before it is left as it is
export type RestartKey = "max_restarts" | "restart_window";
export const restartSettings = (least: 0 | 1): readonly Setting<RestartKey>[] => [
  {
    key: "max_restarts",
    as: "count",
    byDefault: null,
    without: "no limit",
    min: least,
    title: "How many restarts there may be, within restart_window if that is set; then it is left as it is",
  },
  {
    key: "restart_window",
    as: "time",
    byDefault: null,
    without: "no window",
    title: "The time max_restarts counts over: older restarts no longer count. Without it all of the run's do",
  },
];

// Written by themselves, as the process's scheduling (set_priority)
export const NICE = { least: -20, most: 19, first: 5 };
export const REALTIME = { least: 1, most: 99, first: 50 };

// ---- A block

const OPS: readonly Known[] = [
  { value: "lt", title: "a < b" },
  { value: "le", title: "a <= b" },
  { value: "gt", title: "a > b" },
  { value: "ge", title: "a >= b" },
  { value: "eq", title: "a == b" },
  { value: "ne", title: "a != b" },
];
export type BlockKey = "threads" | "period" | "actuate" | "op" | RestartKey;

const COMPARE = "fw/Compare";
const GATES = ["fw/Gate", "fw/Switch"];

const now = <K extends string>(s: Setting<K>, written: string | undefined, off?: string): SettingNow<K> => ({
  ...s,
  written: written ?? null,
  ...(off && written === undefined ? { off } : {}),
});

// Those that mean something to this block, and any other the file has: it can be taken out here. group: the control-loop
// group it is in. The restart settings are beside on_error (restartsOf).
export function blockSettings(block: GraphBlock, group: string | null): SettingNow<BlockKey>[] {
  const w = block.written ?? {};
  const out: SettingNow<BlockKey>[] = [];
  if (block.kind === "algorithm" || w.threads !== undefined)
    out.push(
      now(
        {
          key: "threads",
          as: "count",
          byDefault: block.declared?.threads ?? null,
          without: "its THREADS",
          min: 1,
          title:
            "How many of its handlers may run at once, in place of its THREADS; each above one adds a thread to the box",
        },
        w.threads,
        group !== null ? `It runs on the thread of its group, ${group}` : undefined,
      ),
    );
  if (block.declared?.period !== undefined || w.period !== undefined)
    out.push(
      now(
        {
          key: "period",
          as: "time",
          byDefault: block.declared?.period ?? null,
          without: "its PERIOD",
          title: "How often the device is read, in place of its PERIOD",
        },
        w.period,
        group !== null ? `It is read once per cycle of its group, ${group}` : undefined,
      ),
    );
  if (block.kind === "device" || w.actuate !== undefined)
    out.push(
      now(
        {
          key: "actuate",
          as: "flag",
          byDefault: "false",
          title: "Opened and driven in a replay and in a job too, where a device is left closed otherwise",
        },
        w.actuate,
      ),
    );
  if (block.type === COMPARE || w.op !== undefined)
    out.push(
      now(
        {
          key: "op",
          as: "choice",
          byDefault: null,
          without: "not set",
          needed: block.type === COMPARE,
          options: OPS,
          title: "How it compares",
        },
        w.op,
      ),
    );
  return out;
}

export function restartsOf(
  written: Readonly<Record<string, string>> | undefined,
  least: 0 | 1,
): SettingNow<RestartKey>[] {
  return restartSettings(least).map((s) => now(s, written?.[s.key]));
}

// ---- An input of a block

export type InputKey = "max_wait" | "input_timeout" | "watchdog" | "init";

export function inputSettings(block: GraphBlock, port: GraphPort): SettingNow<InputKey>[] {
  const w = port.written ?? {};
  const d = port.declared;
  const out: SettingNow<InputKey>[] = [];
  const waits = port.trigger !== null && port.trigger !== "latest";
  const emergency = block.handlers.some((h) => h.emergency && h.triggers.includes(port.name));
  if ((block.actuator && port.trigger === "trigger" && !emergency) || w.watchdog !== undefined)
    out.push(
      now(
        {
          key: "watchdog",
          as: "time",
          byDefault: d?.watchdog ?? null,
          without: "none",
          words: [{ value: "0", label: "off", title: "No watchdog on this input, whatever its WATCHDOG says" }],
          title: "With no command for this long, its SAFE_STOP sends the devices their stop values",
        },
        w.watchdog,
      ),
    );
  if (waits || w.input_timeout !== undefined)
    out.push(
      now(
        {
          key: "input_timeout",
          as: "time",
          byDefault: null,
          without: "none",
          title: "With nothing on this input for this long the block is degraded, until something comes again",
        },
        w.input_timeout,
      ),
    );
  if ((waits && block.kind !== "tree") || w.max_wait !== undefined)
    out.push(
      now(
        {
          key: "max_wait",
          as: "time",
          byDefault: d?.maxWait ?? null,
          without: "the mean time between arrivals",
          words: [{ value: "unbounded", title: "No warning, however long they wait" }],
          title: "A warning comes when items wait longer than this for their handler; it changes nothing else",
        },
        w.max_wait,
      ),
    );
  if ((GATES.includes(block.type) && port.name === "when") || w.init !== undefined)
    out.push(
      now(
        {
          key: "init",
          as: "flag",
          byDefault: null,
          without: "none: closed until the first value",
          title: "What it starts with, before the first value comes",
        },
        w.init,
      ),
    );
  return out;
}

// ---- A tap of the file

export const TAP_PERIOD: Setting<"period"> = {
  key: "period",
  as: "time",
  byDefault: null,
  needed: true,
  title: "How often the resource is sampled",
};
export const TAP_CHECKPOINT: Setting<"checkpoint"> = {
  key: "checkpoint",
  as: "time",
  byDefault: "3s",
  title: "How often the whole state of the tree is written, which a replay starts from",
};

// ---- Connections

export const LINKS: readonly Known[] = [
  { value: "", label: "the run's", title: "As the run's profile says: DDS with dev, shared memory with prod" },
  { value: "shm", title: "Shared memory, in every run; both boxes on one computer" },
  { value: "ros", title: "DDS, in every run; also between computers, and ros2 topic sees it" },
];

// The distributions fw is built for
export const ROS_DISTROS: readonly Known[] = [{ value: "humble" }];
