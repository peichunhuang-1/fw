// The "fw recordings" view: every place recordings are in, as fw rec finds them
// (the project's out/runs, FW_RUNTIME_DIR's, ~/.local/share/fw/<package>'s), renamed, removed, noted and recovered
// with fw rec; without fw, each workspace folder's out/ as read here, to open only
import * as fs from "node:fs";
import * as os from "node:os";
import * as path from "node:path";
import * as vscode from "vscode";
import type { AgentStream, LiveBox } from "./core/agent_stream";
import {
  findFw,
  type Fw,
  type Place,
  placeLabel,
  placesOf,
  pruneList,
  type PruneRule,
  recAction,
  type RecList,
  recList,
  type RecSession,
} from "./core/fw_rec";
import { fileOf, listRecordings, type RecordingFile, type Session, sessionRecordings } from "./core/sessions";

export type Item =
  | { kind: "folder"; folder: vscode.WorkspaceFolder }
  | { kind: "place"; place: Place }
  | { kind: "session"; session: Session }
  | { kind: "recSession"; rec: RecSession; place: Place }
  | { kind: "file"; file: RecordingFile }
  | { kind: "unsessioned"; files: RecordingFile[] }
  | { kind: "recUnsessioned"; paths: string[] }
  | { kind: "empty"; text: string }
  | { kind: "live" }
  | { kind: "liveGraph"; graph: string; boxes: LiveBox[] };

function formatSize(n: number): string {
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
  return s < 60
    ? `${s.toFixed(1)} s`
    : s < 3600
      ? `${Math.floor(s / 60)} min ${Math.round(s % 60)} s`
      : `${(s / 3600).toFixed(1)} h`;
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
  #recCache = new Map<string, Promise<RecList | string>>();
  #fw: Promise<Fw | null> | undefined;
  // How it asks and tells (tests replace them)
  ask = (prompt: string, value: string) => vscode.window.showInputBox({ prompt, value }) as Promise<string | undefined>;
  confirm = async (message: string, yes: string, detail?: string) =>
    (await vscode.window.showWarningMessage(message, { modal: true, detail }, yes)) === yes;
  choose = async <T>(title: string, rows: (vscode.QuickPickItem & { value: T })[]): Promise<T | undefined> =>
    (await vscode.window.showQuickPick(rows, { title }))?.value;
  tell = (message: string) => void vscode.window.showErrorMessage(message);
  say = (message: string) => void vscode.window.showInformationMessage(message);

  // live: the running graphs, told by fw_agent
  #running = new Set<number>();

  constructor(private live?: AgentStream) {
    live?.on("boxes", () => {
      // A box gone: its recordings are finished, so they are read again, with no Refresh
      const now = new Set((this.live?.boxes() ?? []).map((b) => b.pid));
      const ended = [...this.#running].some((pid) => !now.has(pid));
      this.#running = now;
      if (ended) this.#cache.clear();
      this.#changed.fire();
    });
  }

  // The running graphs, by graph file, with their boxes
  liveGraphs(): { graph: string; boxes: LiveBox[] }[] {
    const by = new Map<string, LiveBox[]>();
    for (const b of this.live?.boxes() ?? []) by.set(b.graph, [...(by.get(b.graph) ?? []), b]);
    return [...by].sort((a, b) => (a[0] < b[0] ? -1 : 1)).map(([graph, boxes]) => ({ graph, boxes }));
  }

  refresh() {
    this.#cache.clear();
    this.#recCache.clear();
    this.#fw = undefined; // a build may have brought it, or a setup script
    this.#changed.fire();
  }

  // The places fw rec finds, the project's of each folder first, and the folders it cannot list (no package.xml). Null
  // without fw
  async #places(): Promise<{ fw: Fw; places: Place[]; without: vscode.WorkspaceFolder[] } | null> {
    const fw = await this.fw();
    if (!fw) return null;
    const lists: { folder: string; list: RecList }[] = [];
    const without: vscode.WorkspaceFolder[] = [];
    for (const folder of vscode.workspace.workspaceFolders ?? []) {
      const list = await this.#recList(fw, folder.uri.fsPath);
      if (typeof list === "string") without.push(folder);
      else lists.push({ folder: folder.uri.fsPath, list });
    }
    return { fw, places: placesOf(lists), without };
  }

  #list(root: string) {
    let p = this.#cache.get(root);
    if (!p) this.#cache.set(root, (p = listRecordings(root)));
    return p;
  }

  // fw: the window's, else the workspace folders' setup script's (fw.setupScript, as the graph editor reads it)
  fw(): Promise<Fw | null> {
    if (!this.#fw) {
      const scripts = (vscode.workspace.workspaceFolders ?? []).map((f) => {
        const s = vscode.workspace.getConfiguration("fw", f.uri).get<string>("setupScript") || "install/setup.bash";
        return path.isAbsolute(s) ? s : path.join(f.uri.fsPath, s);
      });
      this.#fw = findFw(scripts);
    }
    return this.#fw;
  }

  #recList(fw: Fw, root: string) {
    let p = this.#recCache.get(root);
    if (!p) this.#recCache.set(root, (p = recList(fw, root)));
    return p;
  }

  async getChildren(item?: Item): Promise<Item[]> {
    const folders = vscode.workspace.workspaceFolders ?? [];
    if (!item) {
      const live: Item[] = this.live ? [{ kind: "live" }] : [];
      // With fw: every place; one place alone is not a group. A folder fw rec cannot list is read here
      const found = await this.#places();
      const groups: Item[] = [
        ...(found?.places ?? []).map((place): Item => ({ kind: "place", place })),
        ...(found?.without ?? folders).map((folder): Item => ({ kind: "folder", folder })),
      ];
      if (groups.length === 1) return [...(await this.getChildren(groups[0])), ...live];
      return [...groups, ...live];
    }
    if (item.kind === "live") {
      this.live?.want("view", true); // expanded: until it is collapsed (liveCollapsed)
      const g = this.liveGraphs();
      if (g.length) return g.map((x) => ({ kind: "liveGraph", ...x }));
      return [
        {
          kind: "empty",
          text: this.live?.connected ? "No running graph" : "No running graph (fw_agent is not running)",
        },
      ];
    }
    return this.#rest(item);
  }

  // The Live node collapsed (or the view hidden): no connection kept for it
  liveCollapsed() {
    this.live?.want("view", false);
  }

  async #rest(item: Item): Promise<Item[]> {
    if (item.kind === "place") {
      const out: Item[] = item.place.sessions.map((rec) => ({ kind: "recSession", rec, place: item.place }));
      if (item.place.unsessioned.length)
        out.push({ kind: "recUnsessioned", paths: item.place.unsessioned.map((f) => f.path) });
      if (!out.length) out.push({ kind: "empty", text: "No recordings in out/ (record with tap_record: true)" });
      return out;
    }
    if (item.kind === "recSession")
      return (await sessionRecordings(item.rec.dir)).map((file) => ({ kind: "file", file }));
    if (item.kind === "recUnsessioned")
      return Promise.all(item.paths.map(async (p): Promise<Item> => ({ kind: "file", file: await fileOf(p) })));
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
      case "place": {
        const p = item.place;
        const t = new vscode.TreeItem(placeLabel(p, os.homedir()), vscode.TreeItemCollapsibleState.Expanded);
        t.description = p.location;
        t.tooltip = `${p.kind === "project" ? "The project's" : p.kind === "env" ? "FW_RUNTIME_DIR's" : p.kind === "given" ? "The" : "An installed package's"} recordings: ${path.join(p.location, "out", "runs")}`;
        t.iconPath = new vscode.ThemeIcon(p.kind === "project" ? "root-folder" : "folder-library");
        t.contextValue = "fw.recordings.place";
        t.resourceUri = vscode.Uri.file(p.location);
        return t;
      }
      case "recSession": {
        const s = item.rec;
        const t = new vscode.TreeItem(s.session, vscode.TreeItemCollapsibleState.Collapsed);
        const boxText = Object.entries(s.boxes)
          .map(([b, k]) => (k > 1 ? `${b}×${k}` : b))
          .join(", ");
        const len =
          s.length_s > 0
            ? s.length_s < 60
              ? `${s.length_s.toFixed(1)} s`
              : s.length_s < 3600
                ? `${Math.floor(s.length_s / 60)} min ${Math.round(s.length_s % 60)} s`
                : `${(s.length_s / 3600).toFixed(1)} h`
            : "";
        t.description = [s.graph, boxText, len, formatSize(s.size), s.state === "done" ? "" : s.state, s.note]
          .filter(Boolean)
          .join(" · ");
        t.tooltip = new vscode.MarkdownString(
          [
            `**${s.session}**`,
            `graph ${s.graph || "?"} · started ${s.start.replace("T", " ")}`,
            s.git ? `git ${s.git}` : "",
            `\`${s.dir}\``,
            s.state === "interrupted"
              ? "Cut off: Recover repairs its .partial files"
              : s.state === "recording"
                ? "Still being recorded"
                : "",
            s.changed ? "Its graph or trees differ from the project now" : "",
            s.note,
          ]
            .filter(Boolean)
            .join("\n\n"),
        );
        t.iconPath = new vscode.ThemeIcon(
          s.state === "recording" ? "record" : s.state === "interrupted" ? "warning" : "history",
        );
        t.contextValue = `fw.session.managed${s.state === "done" ? "" : "." + s.state}`;
        t.resourceUri = vscode.Uri.file(s.dir);
        t.command = { command: "fw.viewer.openSession", title: "Open the session", arguments: [s.dir] };
        return t;
      }
      case "recUnsessioned": {
        const t = new vscode.TreeItem("Without a session", vscode.TreeItemCollapsibleState.Collapsed);
        t.description = `${item.paths.length} file${item.paths.length > 1 ? "s" : ""}`;
        t.tooltip = "Recordings elsewhere under out/, or without fw_run metadata";
        return t;
      }
      case "live": {
        const t = new vscode.TreeItem("Live", vscode.TreeItemCollapsibleState.Collapsed);
        t.iconPath = new vscode.ThemeIcon("pulse");
        t.tooltip = "Running graphs: open one to watch its trees and taps as they run (streamed through fw_agent)";
        return t;
      }
      case "liveGraph": {
        const t = new vscode.TreeItem(item.graph ? path.basename(item.graph) : "(no graph file)");
        t.description = item.boxes.map((b) => `${b.box} (${b.pid})`).join(", ");
        // Where it records: the session folder its boxes told
        const recording = item.boxes.find((b) => b.session)?.session;
        if (recording) t.description += ` · recording to ${path.basename(recording)}`;
        t.tooltip = recording ? `${item.graph}\nrecording to ${recording}` : item.graph;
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
        const last = s.files.reduce<bigint | undefined>(
          (a, f) => (f.end !== undefined && (a === undefined || f.end > a) ? f.end : a),
          undefined,
        );
        t.description = [
          s.graph,
          boxes(s),
          length(first?.start, last),
          formatSize(s.size),
          unfinished ? "unfinished" : "",
          s.notes,
        ]
          .filter(Boolean)
          .join(" · ");
        const git = s.files[0]?.run?.git_commit;
        t.tooltip = new vscode.MarkdownString(
          [
            `**${s.id}**`,
            `graph ${s.graph || "?"}`,
            git ? `git ${git.slice(0, 7)}${s.files[0]?.run?.git_dirty === "true" ? "*" : ""}` : "",
            unfinished ? "Unfinished files: `fw rec show " + s.id + "` tells whether they are still recording" : "",
            s.notes,
          ]
            .filter(Boolean)
            .join("\n\n"),
        );
        t.iconPath = new vscode.ThemeIcon(unfinished ? "record" : "history");
        t.contextValue = "fw.session";
        t.resourceUri = vscode.Uri.file(s.dir);
        t.command = { command: "fw.viewer.openSession", title: "Open the session", arguments: [s.dir] };
        return t;
      }
      case "file": {
        const f = item.file;
        const t = new vscode.TreeItem(path.basename(f.path));
        t.description = [
          f.state === "unfinished" ? "unfinished" : "",
          length(f.start, f.end),
          formatSize(f.size),
          f.error ?? "",
        ]
          .filter(Boolean)
          .join(" · ");
        t.resourceUri = vscode.Uri.file(f.path);
        t.iconPath = new vscode.ThemeIcon(f.state === "unfinished" ? "warning" : "file-binary");
        t.contextValue = "fw.recording.file";
        t.command = { command: "vscode.openWith", title: "Open", arguments: [vscode.Uri.file(f.path), "fw.mcap"] };
        return t;
      }
    }
  }

  // ---- What the context menu does: sessions through fw rec, files outside them here ----

  // The path an item stands for: a place, a session or a file
  static pathOf(item: Item): string | null {
    switch (item.kind) {
      case "place":
        return item.place.location;
      case "recSession":
        return item.rec.dir;
      case "session":
        return item.session.dir;
      case "file":
        return item.file.path;
      default:
        return null;
    }
  }

  async rename(item: Item) {
    const fw = await this.fw();
    if (item.kind === "recSession" && fw) {
      const to = (
        await this.ask(`New name of ${item.rec.session} (a folder in ${path.dirname(item.rec.dir)})`, item.rec.session)
      )?.trim();
      if (!to || to === item.rec.session) return;
      const why = await recAction(fw, item.rec, item.place.root, "mv", to);
      if (why) this.tell(`fw rec mv: ${why}`);
    } else if (item.kind === "file") {
      const name = path.basename(item.file.path);
      const to = (await this.ask(`New name of ${name}`, name))?.trim();
      if (!to || to === name) return;
      if (to.includes("/") || to.includes("\\") || to.startsWith(".")) return this.tell(`'${to}' is no file name`);
      const dest = path.join(path.dirname(item.file.path), to);
      if (fs.existsSync(dest)) return this.tell(`${dest} is there already`);
      try {
        fs.renameSync(item.file.path, dest);
      } catch (e) {
        return this.tell(`Could not rename ${name}: ${(e as Error).message}`);
      }
    } else {
      return;
    }
    this.refresh();
  }

  // Removed for good, once confirmed: no trash
  async delete(items: Item[]) {
    const gone = items.filter((i) => i.kind === "recSession" || i.kind === "file");
    if (!gone.length) return;
    const names = gone.map((i) =>
      i.kind === "recSession" ? i.rec.session : i.kind === "file" ? path.basename(i.file.path) : "",
    );
    const what =
      gone.length === 1
        ? names[0]
        : `${gone.length} recordings (${names.slice(0, 3).join(", ")}${gone.length > 3 ? ", …" : ""})`;
    if (!(await this.confirm(`Delete ${what}? It is removed for good, not moved to the trash.`, "Delete"))) return;
    const fw = await this.fw();
    const failed: string[] = [];
    for (const i of gone) {
      if (i.kind === "recSession") {
        const why = fw ? await recAction(fw, i.rec, i.place.root, "rm") : "fw is not found";
        if (why) failed.push(`${i.rec.session}: ${why}`);
      } else if (i.kind === "file") {
        try {
          fs.rmSync(i.file.path);
        } catch (e) {
          failed.push(`${path.basename(i.file.path)}: ${(e as Error).message}`);
        }
      }
    }
    if (failed.length) this.tell(`Not deleted: ${failed.join("; ")}`);
    this.refresh();
  }

  // The old recordings of a place, of all its graphs or of one: what would go is shown first, and only that goes.
  // at: the place asked on; none: the one that has any, or asked
  async prune(at?: Item) {
    const all = await this.#places();
    if (!all) return this.tell("fw is not found: old recordings are removed with fw rec");
    const some = all.places.filter((p) => p.sessions.length > 0);
    const place =
      at?.kind === "place"
        ? at.place
        : some.length > 1
          ? await this.choose(
              "Whose recordings",
              some.map((p) => ({ label: placeLabel(p, os.homedir()), description: p.location, value: p })),
            )
          : some[0];
    if (!place) return some.length === 0 ? this.say("There are no recordings to remove") : undefined;
    const graphs = [...new Set(place.sessions.map((s) => s.graph).filter(Boolean))].sort();
    const graph =
      graphs.length > 1
        ? await this.choose("The recordings of which graph", [
            { label: "Every graph", description: `${place.sessions.length} recordings`, value: "" },
            ...graphs.map((g) => ({
              label: g,
              description: `${place.sessions.filter((s) => s.graph === g).length} recordings`,
              value: g,
            })),
          ])
        : "";
    if (graph === undefined) return;
    const way = await this.choose<"keep" | "older">("Which are removed", [
      { label: "All but the newest…", description: "how many stay", value: "keep" },
      { label: "The older ones…", description: "older than how long, or than a day", value: "older" },
    ]);
    if (!way) return;
    const given = (
      await this.ask(
        way === "keep"
          ? "How many of the newest stay"
          : "Older than: 12h, 7d, or a day or time such as 2026-11-10 or 2026-11-10T08:00",
        way === "keep" ? "20" : "7d",
      )
    )?.trim();
    if (!given) return;
    if (way === "keep" && !/^\d+$/.test(given)) return this.tell(`'${given}' is no number of recordings`);
    const rule: PruneRule = {
      ...(way === "keep" ? { keep: Number(given) } : { olderThan: given }),
      ...(graph ? { graph } : {}),
    };
    const listed = await pruneList(all.fw, place, rule);
    if (typeof listed === "string") return this.tell(listed);
    const gone = listed.filter((s) => !s.recording);
    if (gone.length === 0) return this.say("Nothing to remove");
    const size = formatSize(gone.reduce((n, s) => n + s.size, 0));
    const n = `${gone.length} recording${gone.length === 1 ? "" : "s"}`;
    const rows = gone.slice(0, 12).map((s) => `${s.session}  (${formatSize(s.size)})`);
    if (gone.length > rows.length) rows.push(`and ${gone.length - rows.length} more`);
    const question = `Delete ${n} (${size}) of ${place.location}? They are removed for good, not moved to the trash.`;
    if (!(await this.confirm(question, `Delete ${n}`, rows.join("\n")))) return;
    const failed: string[] = [];
    for (const s of gone) {
      const why = await recAction(all.fw, { session: s.session, location: place.location }, place.root, "rm");
      if (why) failed.push(`${s.session}: ${why}`);
    }
    if (failed.length) this.tell(`Not deleted: ${failed.join("; ")}`);
    this.refresh();
  }

  async note(item: Item) {
    const fw = await this.fw();
    if (item.kind !== "recSession" || !fw) return;
    const text = (await this.ask(`A note on ${item.rec.session} (added to its notes.md)`, ""))?.trim();
    if (!text) return;
    const why = await recAction(fw, item.rec, item.place.root, "note", text);
    if (why) this.tell(`fw rec note: ${why}`);
    this.refresh();
  }

  async recover(item: Item) {
    const fw = await this.fw();
    if (item.kind !== "recSession" || !fw) return;
    const why = await recAction(fw, item.rec, item.place.root, "recover");
    if (why) this.tell(`fw rec recover: ${why}`);
    this.refresh();
  }
}
