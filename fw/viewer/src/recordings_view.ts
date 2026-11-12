// The "fw recordings" view (§6 M9 R8, S2-4): every workspace folder's sessions and the recordings outside them
import * as path from "node:path";
import * as vscode from "vscode";
import type { AgentStream, LiveBox } from "./core/agent_stream";
import { listRecordings, type RecordingFile, type Session } from "./core/sessions";

type Item =
  | { kind: "folder"; folder: vscode.WorkspaceFolder }
  | { kind: "session"; session: Session }
  | { kind: "file"; file: RecordingFile }
  | { kind: "unsessioned"; files: RecordingFile[] }
  | { kind: "empty"; text: string }
  | { kind: "live" }
  | { kind: "liveGraph"; graph: string; boxes: LiveBox[] };

export function formatSize(n: number): string {
  const u = ["B", "KB", "MB", "GB", "TB"];
  let i = 0;
  while (n >= 1024 && i < u.length - 1) {
    n /= 1024;
    i++;
  }
  return `${i ? n.toFixed(1) : n} ${u[i]}`;
}

function length(start?: bigint, end?: bigint): string {
  if (start === undefined || end === undefined) return "";
  const s = Number(end - start) / 1e9;
  return s < 60 ? `${s.toFixed(1)} s` : s < 3600 ? `${Math.floor(s / 60)} min ${Math.round(s % 60)} s` : `${(s / 3600).toFixed(1)} h`;
}

function boxes(s: Session): string {
  const n = new Map<string, number>();
  for (const f of s.files) {
    const b = f.run?.box ?? "?";
    n.set(b, (n.get(b) ?? 0) + 1);
  }
  return [...n].map(([b, k]) => (k > 1 ? `${b}×${k}` : b)).join(", ");
}

export class RecordingsView implements vscode.TreeDataProvider<Item> {
  #changed = new vscode.EventEmitter<void>();
  readonly onDidChangeTreeData = this.#changed.event;
  #cache = new Map<string, Promise<Awaited<ReturnType<typeof listRecordings>>>>();

  // live: the running graphs (§6 M9 S5-2), told by fw_agent
  constructor(private live?: AgentStream) {
    live?.on("boxes", () => this.#changed.fire());
  }

  // The running graphs, by graph file, with their boxes
  liveGraphs(): { graph: string; boxes: LiveBox[] }[] {
    const by = new Map<string, LiveBox[]>();
    for (const b of this.live?.boxes() ?? []) by.set(b.graph, [...(by.get(b.graph) ?? []), b]);
    return [...by].sort((a, b) => (a[0] < b[0] ? -1 : 1)).map(([graph, boxes]) => ({ graph, boxes }));
  }

  refresh() {
    this.#cache.clear();
    this.#changed.fire();
  }

  #list(root: string) {
    let p = this.#cache.get(root);
    if (!p) this.#cache.set(root, (p = listRecordings(root)));
    return p;
  }

  async getChildren(item?: Item): Promise<Item[]> {
    const folders = vscode.workspace.workspaceFolders ?? [];
    if (!item) {
      const live: Item[] = this.live ? [{ kind: "live" }] : [];
      if (folders.length === 1) return [...(await this.getChildren({ kind: "folder", folder: folders[0] })), ...live];
      return [...folders.map((folder): Item => ({ kind: "folder", folder })), ...live];
    }
    if (item.kind === "live") {
      this.live?.want("view", true);  // expanded: until it is collapsed (liveCollapsed)
      const g = this.liveGraphs();
      if (g.length) return g.map((x) => ({ kind: "liveGraph", ...x }));
      return [{ kind: "empty", text: this.live?.connected ? "No running graph" : "No running graph (fw_agent is not running)" }];
    }
    return this.#rest(item);
  }

  // The Live node collapsed (or the view hidden): no connection kept for it
  liveCollapsed() {
    this.live?.want("view", false);
  }

  async #rest(item: Item): Promise<Item[]> {
    if (item.kind === "folder") {
      const r = await this.#list(item.folder.uri.fsPath);
      const out: Item[] = r.sessions.map((session) => ({ kind: "session", session }));
      if (r.unsessioned.length) out.push({ kind: "unsessioned", files: r.unsessioned });
      if (!out.length) out.push({ kind: "empty", text: "No recordings in out/ (record with tap_record: true)" });
      return out;
    }
    if (item.kind === "session") return item.session.files.map((file) => ({ kind: "file", file }));
    if (item.kind === "unsessioned") return item.files.map((file) => ({ kind: "file", file }));
    return [];
  }

  getTreeItem(item: Item): vscode.TreeItem {
    switch (item.kind) {
      case "folder":
        return new vscode.TreeItem(item.folder.name, vscode.TreeItemCollapsibleState.Expanded);
      case "empty":
        return new vscode.TreeItem(item.text);
      case "live": {
        const t = new vscode.TreeItem("Live", vscode.TreeItemCollapsibleState.Collapsed);
        t.iconPath = new vscode.ThemeIcon("pulse");
        t.tooltip = "Running graphs: open one to watch its trees and taps as they run (streamed through fw_agent)";
        return t;
      }
      case "liveGraph": {
        const t = new vscode.TreeItem(item.graph ? path.basename(item.graph) : "(no graph file)");
        t.description = item.boxes.map((b) => `${b.box} (${b.pid})`).join(", ");
        t.tooltip = item.graph;
        t.iconPath = new vscode.ThemeIcon("play-circle");
        t.command = { command: "fw.viewer.openLive", title: "Watch it live", arguments: [item.graph] };
        return t;
      }
      case "unsessioned": {
        const t = new vscode.TreeItem("Without a session", vscode.TreeItemCollapsibleState.Collapsed);
        t.description = `${item.files.length} file${item.files.length > 1 ? "s" : ""}`;
        t.tooltip = "Recordings elsewhere under out/, or without fw_run metadata";
        return t;
      }
      case "session": {
        const s = item.session;
        const t = new vscode.TreeItem(s.id, vscode.TreeItemCollapsibleState.Collapsed);
        const unfinished = s.files.some((f) => f.state === "unfinished");
        const first = s.files.find((f) => f.start !== undefined);
        const last = s.files.reduce<bigint | undefined>((a, f) => (f.end !== undefined && (a === undefined || f.end > a) ? f.end : a), undefined);
        t.description = [s.graph, boxes(s), length(first?.start, last), formatSize(s.size), unfinished ? "unfinished" : "", s.notes].filter(Boolean).join(" · ");
        const git = s.files[0]?.run?.git_commit;
        t.tooltip = new vscode.MarkdownString(
          [`**${s.id}**`, `graph ${s.graph || "?"}`, git ? `git ${git.slice(0, 7)}${s.files[0].run?.git_dirty === "true" ? "*" : ""}` : "",
           unfinished ? "Unfinished files: `fw rec show " + s.id + "` tells whether they are still recording" : "", s.notes]
            .filter(Boolean).join("\n\n"));
        t.iconPath = new vscode.ThemeIcon(unfinished ? "record" : "history");
        t.contextValue = "fw.session";
        t.command = { command: "fw.viewer.openSession", title: "Open the session", arguments: [s.dir] };
        return t;
      }
      case "file": {
        const f = item.file;
        const t = new vscode.TreeItem(path.basename(f.path));
        t.description = [f.state === "unfinished" ? "unfinished" : "", length(f.start, f.end), formatSize(f.size), f.error ?? ""].filter(Boolean).join(" · ");
        t.resourceUri = vscode.Uri.file(f.path);
        t.iconPath = new vscode.ThemeIcon(f.state === "unfinished" ? "warning" : "file-binary");
        t.command = { command: "vscode.openWith", title: "Open", arguments: [vscode.Uri.file(f.path), "fw.mcap"] };
        return t;
      }
    }
  }
}
