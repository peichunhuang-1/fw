// A recording's name, the same in the editor and the viewer
import * as path from "node:path";

// In a list or a tab's title: its session folder for several files, else the file
export function recordingName(files: readonly string[]): string {
  const [first = ""] = files;
  return files.length === 1 ? path.basename(first) : path.basename(path.dirname(first));
}
