// fw as a child process: re-exports shared runner and adds colcon build progress parsing
import * as fs from "node:fs";
export { FW_TIMEOUT_MS, type FwRun, fwOnPath, fwRunProblem, lastLine, runFw } from "../../shared/fw_process";

// ---- A colcon build's progress, from its log while it runs ----

export interface BuildProgress {
  line: string; // what it does now, short: "Compiling example_pulse.cpp", "Linking libdemo_fw_blocks.so"
  percent: number | null; // make's [ 45%], or ninja's [3/10] as a percent
}

// The last progress line of a build's output: make's "[ 45%] Building CXX object …/x.cpp.o", ninja's "[3/10] …".
// Null when there is none yet (CMake still configuring).
export function buildProgress(log: string): BuildProgress | null {
  const lines = log.split("\n");
  for (const line of lines.reverse()) {
    const make = /^\[\s*(\d+)%\]\s*(.*)$/.exec(line.trim());
    const ninja = make ? null : /^\[(\d+)\/(\d+)\]\s*(.*)$/.exec(line.trim());
    if (!make && !ninja) continue;
    const percent = make ? Number(make[1]) : Math.round((Number(ninja![1]) / Math.max(1, Number(ninja![2]))) * 100);
    const what = ((make ? make[2] : ninja![3]) ?? "") // (.*) always takes part
      .replace(/^Building (CXX|C) object (\S+\/)?([^/\s]+?)\.o$/, "Compiling $3")
      .replace(
        /^Linking (CXX|C) (shared module|shared library|executable|static library) (\S+\/)?(\S+)$/,
        "Linking $4",
      );
    return { line: what.length > 60 ? what.slice(0, 59) + "…" : what, percent: Math.min(100, percent) };
  }
  return null;
}

// colcon writes a package's output to <workspace>/log/latest_build/<pkg>/stdout.log as it builds. A log older than
// this build (the last one's, before colcon moved latest_build) says nothing about it: null then, and when unreadable.
export function readBuildProgress(workspace: string, pkg: string, since: number): BuildProgress | null {
  const file = `${workspace}/log/latest_build/${pkg}/stdout.log`;
  try {
    const st = fs.statSync(file);
    if (st.mtimeMs < since - 1000) return null;
    const length = Math.min(st.size, 8192);
    const buf = Buffer.alloc(length);
    const fd = fs.openSync(file, "r");
    try {
      fs.readSync(fd, buf, 0, length, st.size - length);
    } finally {
      fs.closeSync(fd);
    }
    return buildProgress(buf.toString("utf8"));
  } catch {
    return null;
  }
}
