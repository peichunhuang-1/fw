// A graph file on the canvas. The text document is the truth: undo, the unsaved mark, saving and outside changes are
// VS Code's.
import * as crypto from "node:crypto";
import * as fs from "node:fs";
import * as path from "node:path";
import * as vscode from "vscode";
import { parse as parseYaml } from "yaml";
import { beforeFirst } from "../../shared/text";
import type { ConfigView } from "../shared/config_form";
import { valueProblem } from "../shared/config_form";
import { foldedInto, foldGroups, isLoopId, LOOP_ID } from "../shared/group_view";
import type { LiveSample, TapRefused, TapSwitch } from "../shared/live_stats";
import { instanceSample } from "../shared/live_stats";
import type { ParamsResult, ParamsUnit, PendingGroup, PendingLine } from "../shared/pending_view";
import { configFilesOf, pendingGroups } from "../shared/pending_view";
import type {
  CrashRecord,
  Elsewhere,
  FileTap,
  FileTapKind,
  FromWebview,
  GraphEdge,
  GraphResource,
  GraphUri,
  GraphView,
  PaletteItem,
  Positions,
  Probe,
  Problem,
  RosName,
  TapKind,
  Target,
  ThreadBudget,
  ToWebview,
  WorldLive,
} from "../shared/protocol";
import { HARDWARE_HANDLE, PORT_SCHEME } from "../shared/protocol";
import { dataFileOf, optionOff, optionsWithout } from "../shared/resource_options";
import { createdTypeRef, TYPE_EDITOR_KINDS } from "../shared/spec_model";
import type { LibraryGroupId, RobotHardwareCandidate, SpecKind } from "../shared/spec_protocol";
import { BLOCK_KIND_GROUPS, isBlockKind } from "../shared/spec_protocol";
import { kindNote } from "../shared/spec_schema";
import type { SubgraphInfo } from "../shared/subgraph_info";
import type { TreeInfo } from "../shared/tree_info";
import type { TreeInstance } from "../shared/tree_live";
import { blockTrees, tapRequest, treeInstances } from "../shared/tree_live";
import { TREE_VIEW_TYPE } from "../shared/tree_protocol";
import type { BoxInfo } from "./agent_client";
import { AgentClient } from "./agent_client";
import type { ReplaceCandidate, TreeCandidate } from "./block_ports";
import { replaceCandidates, scaffoldSpec } from "./block_ports";
import type { BuildSteps } from "./block_ui";
import { buildProject, waitFor } from "./block_ui";
import type { BtXml } from "./bt_xml";
import { CanvasSession } from "./canvas_session";
import type {
  CheckConnection,
  CheckDiagnostic,
  HardwareInfo,
  InstanceConfig,
  InstancePorts,
  RobotInfo,
  SimInfo,
  SubFile,
} from "./check";
import { forTarget, runCheck, runGraphCheckFiles, runningPorts, runTreeCheck } from "./check";
import { overridesTemplate } from "./config_overrides";
import { structuresOf, subgraphConfigs } from "./config_reads";
import type { Read } from "./config_view";
import { configView, yamlOf } from "./config_view";
import type { CppCompletion } from "./cpp_completion";
import { backupRows, readBackups } from "./data_backups";
import { askFw } from "./edit_command";
import { fwOnPath, fwRunProblem, lastLine, runFw } from "./fw_process";
import { parseGraph, positionsOf } from "./graph_model";
import type { GraphOperation, OnError } from "./graph_operations";
import type { RosBound } from "./graph_reads";
import {
  boxNames,
  declaredNames,
  freshName,
  PROBE_NAME,
  probesOf,
  recordersOf,
  rosBoundOf,
  simTimeOf,
  subgraphPortSide,
  tapsOf,
} from "./graph_reads";
import { GraphRun, projectRoot } from "./graph_run";
import { groupNameProblem, groupProblem, intProblem, jitterProblem } from "./group_check";
import { exampleHint } from "./input_hint";
import type { Exposed, Routes } from "./layout";
import { readPackageName } from "./library_model";
import type { LibraryEntry, LibraryView } from "./library_view";
import type { ManifestBlock, RosBinding } from "./manifest";
import { amentPrefixes, FILE_RESOURCE, manifestStamp, rosNeeds, runManifest } from "./manifest";
import type { Choice, GraphKind } from "./new_block";
import { periodProblem, scaffoldAdded } from "./new_block";
import type { NewProject } from "./new_project";
import { textOf, writeText } from "./open_files";
import type { ParamsUse } from "./params_template";
import { configTarget, paramsFileText, scopePath } from "./params_template";
import { ProjectEnv } from "./project_env";
import type { RecordedTopic, Recording } from "./recordings";
import { bagFile, bagUri, copyToBags, listRecordings, playable, readTopics, sizeText } from "./recordings";
import { HOST_ASSETS_REL, readRobotsRoot, resolveRobotsRootDir, ROBOTS_ROOT } from "./robots_root";
import type { RobotsSync } from "./robots_sync";
import { isRobotFile, lostQuestion, readRobotsSync, readRobotStates, syncDone, syncQuestion } from "./robots_sync";
import { graphSha, runView } from "./run_state";
import { readWorldProbe } from "./sim_world";
import { isUnderProjectRoot, SpecClient } from "./spec_client";
import type { SpecEditorManager, SpecEditorSession } from "./spec_editor";
import { applySpecPlan, snapshotOpenProjectDocs } from "./spec_workspace_edit";
import {
  graphSubgraphs,
  installedPackageOf,
  listSubgraphRefs,
  placesNaming,
  subgraphInstanceName,
  subgraphPaletteItems,
} from "./subgraph_files";
import { isSubgraphFile, SUBGRAPH_BOX, subgraphToGraph } from "./subgraph_view";
import { tabIcon } from "./tab_icon";
import { inTestReach } from "./testing";
import type { TreeEditor } from "./tree_editor";
import { treeRelative } from "./tree_editor";
import {
  installedTreePath,
  listInstalledTrees,
  listTreeFiles,
  TREE_SUFFIX,
  treeBlockName,
  treePaletteItems,
} from "./tree_files";
import { durationProblem } from "./tree_header";
import type { UriScheme } from "./uri_choices";
import { uriChoices, uriFits, withPort } from "./uri_choices";

const CHECK_DEBOUNCE_MS = 300;
const MANIFEST_POLL_MS = 1000;
const PARAMS_REFRESH_MS = 250; // an algorithm can propose on every frame
const TREE_CHECKS_AT_ONCE = 4; // Replace reads every tree file's interface
const WORLD_PROBE_MS = 15_000; // how often the world node looks at the running world again
type WorldLiveMessage = Extract<ToWebview, { type: "worldLive" }>;
const CHECK_WAIT_MS = 30_000; // New block from the world, for a robot just added: how long its fw check may take
// New block: a block only in the world, bound to one of its sensors
const FROM_WORLD = "from the world (sim only)";
// What a sub-graph leaves to the graph that places it (fw check's subgraph_parent_key)
const SUBGRAPH_NO_ROBOT =
  "A sub-graph drives no robot of its own: the graph that places it names the robot, binds the " +
  "sub-graph's sim ports on the instance (sim:) and connects robot://<robot>/hardware to one of its inputs.";
const SUBGRAPH_NO_ROS =
  "A ROS boundary belongs to the graph that places the sub-graph: its topic and service names are " +
  "the graph's, and every instance would share them. Expose the port here (Expose as Sub-graph Port…) and place the " +
  "ROS block in that graph.";
export const VIEW_TYPE = "fw.graph";

// A binding of a ROS boundary block: topics.<port>, service.name
type RosKey = Pick<RosName, "map" | "key">;

// The last rows of an mcap driver's lists, which are not a recording or a topic of the list
const BROWSE = "\0browse";
const SEVERAL = "\0several";
const LATER = "\0later";

const rosNameProblem = (v: string) => (/^\S+$/.test(v.trim()) ? null : "a ROS name, without spaces");

// doc: the file the diagnostic is placed in, when it is open here (a tree file's may not be: the line is kept as is)
export function toVscodeDiagnostic(d: CheckDiagnostic, doc: vscode.TextDocument | null): vscode.Diagnostic {
  let range = new vscode.Range(0, 0, 0, 0);
  if (!doc && d.line > 0) {
    range = new vscode.Range(d.line - 1, Math.max(d.column - 1, 0), d.line - 1, Number.MAX_SAFE_INTEGER);
  } else if (doc && d.line > 0 && d.line <= doc.lineCount) {
    const line = doc.lineAt(d.line - 1);
    const start = Math.min(Math.max(d.column - 1, line.firstNonWhitespaceCharacterIndex), line.range.end.character);
    range = new vscode.Range(d.line - 1, start, d.line - 1, line.range.end.character);
  }
  const severity =
    d.severity === "error"
      ? vscode.DiagnosticSeverity.Error
      : d.severity === "warning"
        ? vscode.DiagnosticSeverity.Warning
        : vscode.DiagnosticSeverity.Information;
  const out = new vscode.Diagnostic(range, d.message, severity);
  out.source = "fw check";
  if (d.code) out.code = d.code;
  return out;
}

// Boxes report the path with its links resolved
function realPath(file: string): string {
  try {
    return fs.realpathSync(file);
  } catch {
    return file;
  }
}

// One document, however many tabs show it
export class GraphSession extends CanvasSession<ToWebview, GraphOperation> {
  protected readonly editCommand = "graph";
  private groupPanels = new Map<string, vscode.WebviewPanel>(); // a group's own tab, by group; also in panels
  private problems: ToWebview = { type: "problems", problems: [], budget: null };
  private pendingLines: PendingLine[] = [];
  private paramsFailure: string | null = null;
  private paramsTimer: NodeJS.Timeout | undefined;
  private watcher: vscode.FileSystemWatcher | undefined;
  private watching = "";
  private treeUris = new Set<string>(); // tree files this graph's check placed diagnostics in
  private checked: Problem[] | null = null; // the last check's diagnostics under the target; null: it has not run
  // All the last check found, under every target it checked; null: it has not run
  private allChecked: { diagnostics: Problem[]; targetsChecked: string[]; budget: ThreadBudget | null } | null = null;
  private treeInfos: TreeInfo[] = []; // and the tree files it read
  private prefixes: string[] = []; // AMENT_PREFIX_PATH but the project's install: pkg:// sub-graphs, installed packages
  private subgraphInfos: SubgraphInfo[] = []; // the sub-graphs the graph places, as last read
  // A *.subgraph.yaml: shown and edited as a graph of one box (subgraph_view.ts); fw check and Run take the graphs that
  // place it, not the file itself
  readonly subgraphMode: boolean;
  private simInfo: SimInfo | null = null; // and the world its robot.yaml offers
  private robotInfos: RobotInfo[] = []; // the graph's robots and their hardware, as fw check read them
  private instanceConfigs: InstanceConfig[] = []; // the instances' config pins, as fw check read them
  private subFiles: SubFile[] = [];
  private instancePorts: InstancePorts[] = []; // the instances' ports in flattened names, as fw check last read them  // the sub-graph files the box's sha256 takes, as fw check last read them
  private hardwareInfos: HardwareInfo[] = []; // how the robot fills each FW_HARDWARE input, as fw check read it
  private connections: CheckConnection[] = []; // the cross-box connections' QoS, as fw check last resolved them
  private target: Target = "real"; // what the canvas shows and Run runs
  private worldLive: WorldLiveMessage = { type: "worldLive", live: null, failure: null, looking: false }; // the running world, under sim
  private worldTimer: NodeJS.Timeout | undefined;
  private probing: AbortController | undefined;
  private treeFiles: string[]; // every tree file of the project, for the palette
  private treeWatcher: vscode.FileSystemWatcher;
  private subgraphWatcher: vscode.FileSystemWatcher; // the project's sub-graph files: the palette, and placed ones' ports
  private configWatcher: vscode.FileSystemWatcher; // the files of config/: what the details of their nodes show
  private shown: ToWebview = { type: "graph", graph: null, parseError: null, routes: {}, exposed: {} };
  private lastGraph: GraphView | null = null;
  private stopFollowing: vscode.Disposable;
  private live = new Map<number, LiveSample>();
  // A sub-graph's file opened from an instance of it: the graph that places it, the instance and its box.
  // What runs shows by the sub-graph's own names, and its taps are the parent's taps: <instance>/<block>..., which an
  // installed (read-only) sub-graph can have too: they are written in the placing project's file, not the package's.
  private instanceView: { parentFile: string; instance: string; box: string } | null = null; // by pid: the last of each box, for a page that comes back
  private refused = new Map<string, TapRefused & { pid: number }>();
  private periods = new Map<string, number>(); // a resource tap's, by pid and name: the statistics do not say it
  // Tests answer in place of the input box
  ask = (prompt: string, placeHolder: string, problem?: (value: string) => string | null, value?: string) =>
    vscode.window.showInputBox({
      prompt,
      placeHolder: exampleHint(placeHolder),
      value,
      // A name is typed over; what starts with a scheme goes on after it
      valueSelection: value?.endsWith("://") ? [value.length, value.length] : undefined,
      validateInput: problem ? (v) => problem(v) ?? undefined : undefined,
    });
  // A choice shown at once with what is known now; what comes later (the running world, asked for seconds) is added
  // below it as it comes, the list busy till then; a row that is there already gets its late description. The rows shown
  // do not move and the highlighted one stays highlighted: put first, the late rows took the Enter or the click meant for
  // the row the user was on.
  // Tests answer in place of it.
  pickSoon = async <T extends string>(
    title: string,
    now: Choice<T>[],
    ...later: Promise<Choice<T>[]>[]
  ): Promise<T | undefined> => {
    type Item = vscode.QuickPickItem & { value: T };
    const qp = vscode.window.createQuickPick<Item>();
    qp.title = title;
    qp.items = now.map((c) => ({ ...c }));
    qp.busy = true;
    let open = true;
    const arrived = later.map((l) =>
      l.then(
        (more) => {
          if (!open || more.length === 0) return;
          const on = qp.activeItems[0]?.value;
          const late = new Map(more.map((c) => [c.value, { ...c }]));
          const shown = qp.items.map((i) => late.get(i.value) ?? i);
          qp.items = [...shown, ...[...late.values()].filter((c) => !shown.includes(c))];
          const again = qp.items.find((i) => i.value === on);
          if (again) qp.activeItems = [again];
        },
        () => undefined,
      ),
    );
    void Promise.all(arrived).finally(() => {
      if (open) qp.busy = false;
    });
    return new Promise<T | undefined>((resolve) => {
      qp.onDidAccept(() => {
        const v = qp.selectedItems[0]?.value;
        if (v === undefined) return; // Enter on nothing: the list stays, as a quick pick's does
        open = false;
        resolve(v);
        qp.dispose();
      });
      qp.onDidHide(() => {
        open = false;
        resolve(undefined);
        qp.dispose();
      });
      qp.show();
    });
  };
  // Tests answer in place of these two: recordings from anywhere, or several of the project's
  pickRecordingFiles = async (from: string): Promise<string[] | undefined> =>
    (
      await vscode.window.showOpenDialog({
        title: "The recording, or several played as one",
        defaultUri: vscode.Uri.file(from),
        canSelectMany: true,
        filters: { Recordings: ["mcap"] },
      })
    )?.map((u) => u.fsPath);
  pickMany = async (title: string, rows: Choice<string>[]): Promise<string[] | undefined> =>
    (await vscode.window.showQuickPick(rows, { title, canPickMany: true }))?.map((r) => r.value);
  // Tests answer in place of the file dialog: the robot.yaml picked, or undefined
  pickRobot = async (from: string): Promise<string | undefined> =>
    (
      await vscode.window.showOpenDialog({
        title: "The robot's description (robot.yaml)",
        defaultUri: vscode.Uri.file(from),
        canSelectMany: false,
        filters: { "Robot description": ["yaml"] },
      })
    )?.[0]?.fsPath;
  warn = async (message: string, actions: string[]) => vscode.window.showWarningMessage(message, ...actions);
  // Before files are written over: which ones, and the action to go on
  confirmFiles = async (q: { message: string; detail: string }, action: string) =>
    (await vscode.window.showWarningMessage(q.message, { modal: true, detail: q.detail }, action)) === action;
  confirmSave = async (action = "Save and run") =>
    (await vscode.window.showWarningMessage(
      "This graph has unsaved changes, and fw launch reads the file.",
      { modal: true },
      action,
    )) === action;
  pickBlock = (title: string, candidates: ReplaceCandidate[]) => pickCandidate(title, candidates);
  // undefined: cancelled; NEW_ONE: not one of these
  pickBox = (title: string, boxes: string[]) => pickOrNew(title, boxes, "New box…");
  // files: those not on the graph yet, offered after its own URIs; fresh: the schemes of a new one, each a row, which
  // answers with its prefix
  pickUri = async (title: string, uris: string[], files: string[], fresh: UriScheme[]): Promise<string | undefined> =>
    (
      await vscode.window.showQuickPick(
        [
          ...uris.map((label) => ({ label, description: "on the graph", value: label })),
          ...files.map((label) => ({ label, description: "not on the graph yet", value: label })),
          ...fresh.map((s) => ({ label: `New ${s.prefix}…`, description: s.note, value: s.prefix, alwaysShow: true })),
        ],
        { title },
      )
    )?.value;
  confirmCreate = async (message: string, action: string) =>
    (await vscode.window.showInformationMessage(message, action)) === action;
  // more: kinds only some graphs offer (a block from the world's resources, under sim:)
  pickKind = async (more: string[] = []): Promise<string | undefined> =>
    (await vscode.window.showQuickPick(this.kindRows(more), { title: "What kind of block", matchOnDescription: true }))
      ?.label;
  // What fw writes, as its schema says it. A tree's leaves are left to its own New block: here a behavior tree is a file
  async kindRows(more: string[]): Promise<vscode.QuickPickItem[]> {
    const env = await this.fwEnv();
    const read =
      typeof env === "string"
        ? null
        : await this.editor.specClient.schema(projectRoot(this.doc.uri.fsPath), env).catch(() => null);
    const group = (label: string, kinds: readonly string[], note?: string): vscode.QuickPickItem[] => [
      { label, kind: vscode.QuickPickItemKind.Separator },
      ...kinds.map((k) => ({ label: k, description: note ?? (read?.ok ? kindNote(read.data.schema, k) : "") })),
    ];
    return [
      ...BLOCK_KIND_GROUPS.flatMap((g) =>
        g.kinds.includes("bt_action") ? group(g.label, ["tree"], "a behavior tree's file") : group(g.label, g.kinds),
      ),
      ...group("Types", TYPE_EDITOR_KINDS),
      ...(more.length > 0 ? group("Simulation", more, "one of the robot's sensors, only in the simulated world") : []),
    ];
  }
  openFile = async (file: string, line?: number) => {
    const doc = await vscode.workspace.openTextDocument(vscode.Uri.file(file));
    const editor = await vscode.window.showTextDocument(doc, { viewColumn: this.besideColumn() });
    if (line && line > 0) {
      const position = new vscode.Position(Math.min(line, doc.lineCount) - 1, 0);
      editor.selection = new vscode.Selection(position, position);
      editor.revealRange(new vscode.Range(position, position), vscode.TextEditorRevealType.InCenter);
    }
  };

  constructor(doc: vscode.TextDocument, editor: GraphEditor) {
    super(doc, editor, true);
    this.subgraphMode = isSubgraphFile(doc.uri.fsPath);
    const pkg = installedPackageOf(doc.uri.fsPath);
    if (pkg !== null)
      this.viewOnly =
        `From the installed package ${pkg} (read-only). To change its parameters, connect a config overrides ` +
        "file to the instance's config pin in the graph that places it.";
    const graphs = path.join(projectRoot(doc.uri.fsPath), "graphs");
    this.treeFiles = listTreeFiles(graphs);
    this.treeWatcher = vscode.workspace.createFileSystemWatcher(
      new vscode.RelativePattern(vscode.Uri.file(graphs), "**/*.tree.yaml"),
    );
    const relist = () => {
      const now = listTreeFiles(graphs);
      if (now.join("\n") === this.treeFiles.join("\n")) return;
      this.treeFiles = now;
      this.post(this.paletteMessage());
    };
    this.treeWatcher.onDidCreate(relist);
    this.treeWatcher.onDidDelete(relist);
    this.subgraphWatcher = vscode.workspace.createFileSystemWatcher(
      new vscode.RelativePattern(vscode.Uri.file(graphs), "**/*.subgraph.yaml"),
    );
    const subgraphsChanged = () => {
      this.post(this.paletteMessage());
      this.reparse();
    };
    this.subgraphWatcher.onDidCreate(subgraphsChanged);
    this.subgraphWatcher.onDidChange(subgraphsChanged);
    this.subgraphWatcher.onDidDelete(subgraphsChanged);
    this.configWatcher = vscode.workspace.createFileSystemWatcher(
      new vscode.RelativePattern(vscode.Uri.file(this.configDir), "**/*.{yaml,yml}"),
    );
    const configChanged = (u: vscode.Uri) => this.configChanged(u.fsPath);
    this.configWatcher.onDidCreate(configChanged);
    this.configWatcher.onDidChange(configChanged);
    this.configWatcher.onDidDelete(configChanged);
    this.reparse();
    void this.loadProject();
    this.stopFollowing = editor.runChanged((run) => {
      if (run === this.run) this.publishRun();
    });
  }

  get run(): GraphRun {
    return this.editor.runFor(this.doc.uri.fsPath);
  }

  // One of its tabs is the one in front: the graph's, or a group's
  get hasActivePanel(): boolean {
    return [...this.panels].some((p) => p.active);
  }

  // A group's tab is in front. It is a panel with no document of its own, so VS Code's Save does nothing there: fw's
  // Save, on Ctrl+S while the context key fw.groupTab is set, saves the graph the group is in
  get groupTabActive(): boolean {
    return [...this.groupPanels.values()].some((p) => p.active);
  }

  // A group's own tab: its blocks, on a canvas of their own. It goes with the graph's tab, or with the group.
  openGroup(group: string) {
    const open = this.groupPanels.get(group);
    if (open) return open.reveal();
    if (!this.lastGraph?.groups.some((g) => g.id === group)) return;
    const panel = vscode.window.createWebviewPanel(VIEW_TYPE, this.groupTitle(group), this.besideColumn(), {});
    this.groupPanels.set(group, panel);
    this.editor.showPage(panel, group);
    this.attach(panel);
    panel.onDidChangeViewState(() => this.editor.groupTabChanged());
    panel.onDidDispose(() => this.editor.groupTabChanged());
    this.editor.groupTabChanged();
  }

  private groupTitle(group: string): string {
    return `${group} · ${path.basename(this.doc.uri.fsPath)}`;
  }

  attach(panel: vscode.WebviewPanel) {
    this.panels.add(panel);
    panel.iconPath = tabIcon("graph");
    // The tab's title bar shows this graph's target while one of its tabs is in front
    panel.onDidChangeViewState(() => this.showTitleTarget());
    this.showTitleTarget();
    panel.webview.onDidReceiveMessage((m: FromWebview) => {
      switch (m.type) {
        case "ready":
          // Also after the tab comes back: a hidden webview is thrown away
          void panel.webview.postMessage(this.shown);
          void panel.webview.postMessage({
            type: "status",
            message: this.status,
            build: this.statusBuild,
          } satisfies ToWebview);
          void panel.webview.postMessage(this.problems);
          void panel.webview.postMessage(this.paletteMessage());
          void panel.webview.postMessage(this.runMessage());
          void panel.webview.postMessage({ type: "target", target: this.target } satisfies ToWebview);
          void panel.webview.postMessage(this.worldLive);
          for (const sample of this.live.values())
            void panel.webview.postMessage({ type: "live", sample } satisfies ToWebview);
          void panel.webview.postMessage(this.tapsMessage(null));
          void panel.webview.postMessage(this.fileTapsMessage());
          void panel.webview.postMessage(this.paramsMessage());
          this.refreshParams();
          break;
        case "csp":
          this.cspViolations.push(`${m.directive}: ${m.blocked}`);
          this.editor.log.appendLine(`webview blocked by its content security policy: ${m.directive}: ${m.blocked}`);
          break;
        case "pageError":
          this.pageErrors.push(m.message);
          this.editor.log.appendLine(`${this.doc.uri.fsPath}: graph page: ${m.message}\n${m.stack}`);
          break;
        case "answer":
          this.answered(m.id, m.value);
          break;
        case "add":
          void this.addFromPalette(m.item, m.box, m.x, m.y);
          break;
        case "connect":
          void this.edit([{ op: "connect", from: m.from, to: m.to }]); // a sub-graph's port too, as port://<name>
          break;
        case "remove":
          void this.edit([{ op: "remove", nodes: m.nodes, edges: m.edges, boxes: m.boxes, groups: m.groups }]);
          break;
        case "newGroup":
          void this.newGroup(m.nodes);
          break;
        case "groupMembers":
          void this.groupMembers(m.nodes, m.group);
          break;
        case "setGroup":
          void this.setGroup(m.group, m.key);
          break;
        case "openNode":
          void this.openNode(m.node);
          break;
        case "configPin":
          void this.configOverrides(m.node);
          break;
        case "openGroup":
          this.openGroup(m.group);
          break;
        case "expose":
          this.expose(m.group, m.port, m.on);
          break;
        case "newBox":
          void this.newBox();
          break;
        case "build":
          void this.buildNow();
          break;
        case "openLive":
          void this.openLive();
          break;
        case "newBlock":
          void this.newBlock(m.at ?? null);
          break;
        case "renameBox":
          void this.edit([{ op: "rename_box", from: m.from, to: m.to }]);
          break;
        case "setBox":
          void this.edit([{ op: "set_box", box: m.box, key: m.key, value: m.value }]);
          break;
        case "setOnCrash":
          void this.setOnCrash(m.box, m.value, m.backoff);
          break;
        case "setPriority":
          void this.edit([{ op: "set_priority", box: m.box, ...m.change }]);
          break;
        case "moveToBox":
          void this.moveBlocksToBox(m.nodes, m.box);
          break;
        case "renameGroup":
          void this.renameGroup(m.from, m.to);
          break;
        case "renameRobot":
          void this.edit([{ op: "rename_robot", name: m.to }]);
          break;
        case "renamePort":
          void this.renamePort(m.from, m.to);
          break;
        case "rename":
          void this.renameNode(m.from, m.to);
          break;
        case "moved":
          this.moved(m.nodes);
          break;
        case "autoLayout":
          if (m.only) this.layoutSome(m.nodes, m.routes);
          else this.autoLayout(m.nodes, m.routes);
          break;
        case "run":
          if (this.subgraphMode) this.tell("A sub-graph runs in a graph that places it: run that graph.");
          else void this.startRun();
          break;
        case "setTarget":
          this.setTarget(m.target);
          break;
        case "bind": // a block only in the world goes with its last binding (bind_sim)
          void this.edit([{ op: "bind_sim", block: m.node, port: m.port, resource: m.resource }]);
          break;
        case "mapHardware":
          void this.edit([{ op: "map_hardware", block: m.node, field: m.field, entry: m.entry }]);
          break;
        case "setTargets":
          void this.edit([{ op: "set_targets", block: m.node, targets: m.targets }]);
          break;
        case "addRobot":
          void this.addRobot();
          break;
        case "syncRobot":
          void this.syncRobot(m.to);
          break;
        case "migrateRobotsRoot":
          void this.migrateRobotsRoot();
          break;
        case "newHardware":
          void this.newStruct("hardware");
          break;
        case "probeWorld":
          void this.probeWorld();
          break;
        case "setInstance":
          // The world asked again at once, with the one chosen: it need not be saved for the node to stop asking
          void this.edit([{ op: "set_instance", instance: m.instance }]).then((done) => {
            if (done) void this.probeWorld(true);
          });
          break;
        case "setSimMode":
          void this.edit([{ op: "set_sim", key: "mode", value: m.mode === "realtime" ? null : m.mode }]);
          break;
        case "setStepTimeout":
          void this.setStepTimeout();
          break;
        case "newSimBlock":
          void this.newSimBlock(m.resource, m.at);
          break;
        case "newSimOutput":
          void this.newSimOutput(m.block, m.resource);
          break;
        case "writeAdapter":
          void this.writeAdapter(m.portType, m.msg);
          break;
        case "stop":
          void this.run.stop();
          break;
        case "refreshParams":
          this.refreshParams();
          break;
        case "setConfig":
          void this.setConfig(m.uri, m.key, m.value);
          break;
        case "commitParams":
          void this.changeParams("commit", m.units);
          break;
        case "discardParams":
          void this.changeParams("discard", m.units);
          break;
        case "clearCrashes":
          void this.clearCrashes();
          break;
        case "revealRecording": {
          const folder = this.editor.boxesOf(this.doc.uri.fsPath).find((b) => b.session)?.session;
          if (folder) void vscode.commands.executeCommand("revealFileInOS", vscode.Uri.file(folder));
          break;
        }
        case "setFileTap":
          void this.setFileTap(m.kind, m.ref, m.which, m.on);
          break;
        case "setTapOption":
          void this.setTapOption(m);
          break;
        case "probeAdd":
          void this.addToProbe(m.entries);
          break;
        case "probeDrop":
          void this.dropFromProbe(m.probe, m.entry);
          break;
        case "probeRename":
          void this.renameProbeAsked(m.probe);
          break;
        case "setOnError":
          void this.setOnError(m.node, m.value, m.backoff);
          break;
        case "setBlock":
          void this.edit([{ op: "set_block", block: m.node, key: m.key, value: m.value }]);
          break;
        case "setInput":
          void this.edit([{ op: "set_input", block: m.node, port: m.port, key: m.key, value: m.value }]);
          break;
        case "setEdgeLink":
          void this.setEdgeLink(m.from, m.to, m.link);
          break;
        case "setEdgeQueue":
          void this.edit([{ op: "set_edge_queue", from: m.from, to: m.to, ...(m.queue ?? { depth: null }) }]);
          break;
        case "setEdgeQos":
          void this.edit([{ op: "set_edge_qos", from: m.from, to: m.to, reliability: m.reliability, depth: m.depth }]);
          break;
        case "setQueue":
          void this.edit([{ op: "set_queue", block: m.node, port: m.port, ...(m.queue ?? { depth: null }) }]);
          break;
        case "setSimTime":
          void this.edit([{ op: "set_sim_time", on: m.on }]);
          break;
        case "setGraph":
          void this.edit([{ op: "set_graph", key: m.key, value: m.value }]);
          break;
        case "setDescription":
          void this.edit([{ op: "set_description", value: m.value }]);
          break;
        case "bindRos":
          void this.bindRos(m.node, m.name);
          break;
        case "setTopicOptions":
          void this.edit([{ op: "set_topic_options", block: m.node, port: m.port, ...m.change }]);
          break;
        case "setServiceOption":
          void this.edit([{ op: "set_service_option", block: m.node, key: m.key, value: m.value }]);
          break;
        case "setResourceOption":
          void this.setResourceOption(m.resource, m.key);
          break;
        case "restoreBackup":
          void this.restoreBackup(m.resource);
          break;
        case "tap":
          void this.tap(m).then((r) => {
            if (r.error) this.post({ type: "editResult", error: r.error });
          });
          break;
      }
    });
    panel.onDidDispose(() => {
      this.panels.delete(panel);
      for (const [g, p] of this.groupPanels) if (p === panel) this.groupPanels.delete(g);
      // The groups' tabs go with the graph's last tab
      if (this.panels.size > 0 && this.panels.size === this.groupPanels.size)
        for (const p of [...this.groupPanels.values()]) p.dispose();
      if (this.panels.size === 0) this.editor.close(this);
    });
  }

  documentChanged() {
    this.reparse();
    this.publishRun();
    this.treeTextChanged();
    this.editor.trees?.graphChanged(this);
  }

  // A tree file this graph may use changed: its check reads the unsaved text
  treeTextChanged() {
    clearTimeout(this.debounce);
    this.debounce = setTimeout(() => void this.check(), CHECK_DEBOUNCE_MS);
  }

  // The instances of behavior blocks in this graph, SubTrees included; those inside its sub-graph instances
  // too, by the names they run under (slam__tracking), as fw check last read them
  get treeInstances(): TreeInstance[] {
    const inner = this.instancePorts.flatMap((i) =>
      Object.entries(i.trees ?? {}).map(([block, tree]) => ({ block, tree })),
    );
    return treeInstances([...blockTrees(this.viewText()), ...inner], this.treeInfos);
  }

  // An installed package's tree file (pkg://<pkg>/<rel>) in the first prefix that has the package; null when none does
  installedTreeFile(tree: string): string | null {
    return installedTreePath(this.prefixes, tree);
  }

  // The tree files the last check read, with their ports and SubTrees: an installed tree's view shows them
  get checkedTrees(): TreeInfo[] {
    return this.treeInfos;
  }

  // What the last check said of a tree file (relative to graphs/), load-time checks included; null: it has not run
  treeProblems(rel: string): Problem[] | null {
    return this.checked === null ? null : this.checked.filter((d) => d.file === rel);
  }

  get tapsRefused(): (TapRefused & { pid: number })[] {
    return [...this.refused.values()];
  }

  setupChanged() {
    clearTimeout(this.debounce);
    void this.loadProject();
  }

  // A right click on a port. The URI's node exists through the edge, so there is nothing else to add.
  // ---- A sub-graph file's ports: its boundary, drawn as port:// nodes ----

  // Expose: an inner block's port becomes one of the sub-graph's (its name asked for, the port's own offered)
  async exposePort(node: string, port: string, side: "in" | "out") {
    if (!this.subgraphMode)
      return this.tell(
        "Expose is for a sub-graph file (*.subgraph.yaml): its ports are what the graph that places it connects.",
      );
    const block = this.lastGraph?.blocks.find((b) => b.id === node);
    const p = [...(block?.inputs ?? []), ...(block?.outputs ?? [])].find((x) => x.name === port);
    // A device's or driver's port is data of the sub-graph, or what the graph that places it binds to the world
    const atWorld =
      (block?.kind === "device" || block?.kind === "driver") && (p?.role === "output" || p?.role === "input");
    const asSim =
      atWorld && !p?.source
        ? await this.pick(`Expose ${node}.${port} as`, [
            {
              value: "data",
              label: `${side === "in" ? "An input" : "An output"} of the sub-graph`,
              description: "the graph that places it connects it",
            },
            {
              value: "sim",
              label: "A sim port",
              description: "the graph that places it binds it to the simulated world (sim:)",
            },
          ])
        : "data";
    if (asSim === undefined) return;
    const portSide =
      asSim === "sim"
        ? "sim"
        : p?.role === "resource"
          ? "resources"
          : p?.role === "call"
            ? "calls"
            : p?.role === "serve"
              ? "serves"
              : side === "in"
                ? "inputs"
                : "outputs";
    const taken = (n: string) => subgraphPortSide(this.viewText(), n) !== null;
    let suggestion = taken(port) ? `${node}_${port}` : port;
    for (let i = 2; taken(suggestion); i++) suggestion = `${node}_${port}_${i}`;
    const name = (
      await this.ask(
        `The sub-graph's ${portSide === "sim" ? "sim" : portSide.slice(0, -1)} port for ${node}.${port}`,
        port,
        (v) => (/^[A-Za-z_][A-Za-z0-9_]*$/.test(v) ? null : "letters, digits and _, not starting with a digit"),
        suggestion,
      )
    )?.trim();
    if (!name) return;
    await this.edit([{ op: "add_port", side: portSide, name, end: `${node}.${port}` }]);
  }

  async connectUri(node: string, port: string, side: "in" | "out") {
    const ours = `${node}.${port}`;
    const title = `The URI to connect to ${ours}`;
    const block = this.lastGraph?.blocks.find((b) => b.id === node);
    const p = (side === "in" ? block?.inputs : block?.outputs)?.find((x) => x.name === port);
    const choices = uriChoices(
      {
        side,
        type: p?.type ?? null,
        generic: p?.generic ?? true,
        config: p?.config ?? false,
        source: p?.source ?? null,
      },
      this.manifest,
      this.lastGraph?.world.robotName ?? null,
    );
    if (choices.why !== null) return this.post({ type: "editResult", error: `No URI goes to ${ours}: ${choices.why}` });
    // A URI's node takes no wire, so one already in the graph is chosen here: first those used this way already, then
    // the others (a state:// one output writes, which an input reads back at the next start)
    const uris = (this.lastGraph?.uris ?? []).filter((u) => uriFits(u.id, choices));
    const used = (u: GraphUri) => (side === "in" ? u.outgoing : u.incoming);
    const there = [...uris.filter(used), ...uris.filter((u) => !used(u))].map((u) => u.id);
    // An input also reads a file that is there but on no line of the graph (its last reader was taken away)
    const files = [...choices.exact, ...(side === "in" ? this.fileUris(choices.schemes) : [])].filter(
      (f) => !there.includes(f),
    );
    // A new one starts as its scheme: which of them is chosen here, its name is typed next
    const fresh = [...new Map(choices.schemes.map((s) => [s.prefix, s])).values()];
    const chosen =
      there.length + files.length + fresh.length > 1
        ? await this.pickUri(title, there, files, fresh)
        : fresh[0]?.prefix;
    if (chosen === undefined) return;
    const uri = fresh.some((s) => s.prefix === chosen)
      ? await this.ask(
          title,
          side === "out" && chosen === "out://" ? "out://logs/run.mcap" : `${chosen}${NEW_URI_HINT[chosen] ?? "file"}`,
          (v) => (v.trim() === chosen ? `the file's name after ${chosen}` : null),
          chosen,
        )
      : chosen;
    if (!uri) return;
    const uriText = withPort(uri.trim(), choices);
    if (!uriText.includes("://"))
      return this.post({ type: "editResult", error: `'${uriText}' is not a URI: it is written scheme://path` });
    await this.edit([
      side === "in" ? { op: "connect", from: uriText, to: ours } : { op: "connect", from: ours, to: uriText },
    ]);
  }

  // The files an input can read, as URIs of these schemes: in the project's folder of each (config/, state/, a plugin's
  // prefix). Not those an installed package has in its share folder: its own sub-graphs alone read them
  private fileUris(schemes: UriScheme[]): string[] {
    const root = projectRoot(this.doc.uri.fsPath);
    const out = new Set<string>();
    const walk = (dir: string, rel: string, s: UriScheme) => {
      let names: fs.Dirent[] = [];
      try {
        names = fs.readdirSync(dir, { withFileTypes: true });
      } catch {
        return;
      }
      for (const d of names.sort((a, b) => a.name.localeCompare(b.name))) {
        if (d.name.startsWith(".")) continue;
        if (d.isDirectory()) walk(path.join(dir, d.name), `${rel}${d.name}/`, s);
        else if (s.files.test(d.name)) out.add(`${s.prefix}${rel}${d.name}${s.suffix}`);
      }
    };
    for (const s of schemes) walk(path.join(root, s.folder), "", s);
    return [...out];
  }

  // Whether this graph's check put diagnostics in that tree file
  placesDiagnosticsIn(uri: vscode.Uri): boolean {
    return this.treeUris.has(uri.toString());
  }

  // A behavior block's tree file (relative to graphs/), as the graph text writes it
  private treeOf(node: string): string | null {
    let doc: unknown;
    try {
      doc = parseYaml(this.viewText());
    } catch {
      return null;
    }
    const obj = (v: unknown) =>
      v !== null && typeof v === "object" && !Array.isArray(v) ? (v as Record<string, unknown>) : {};
    for (const box of Object.values(obj(obj(doc).boxes))) {
      const tree = obj(obj(obj(box).blocks)[node]).tree;
      if (typeof tree === "string") return tree;
    }
    return null;
  }

  // A sub-graph instance's config pin: its overrides file opens; with nothing connected, one
  // is written (config/<instance>.yaml, or a name asked for when that is taken) listing every config file the
  // instance reads with its defaults, all commented out, and connected
  async configOverrides(node: string) {
    if (this.viewOnly !== null) return this.tell(this.viewOnly);
    const connected = this.lastGraph?.edges.find(
      (e) => e.target === node && e.targetPort === "config" && e.source.startsWith("config://"),
    );
    if (connected) return this.openNode(connected.source);
    const config = this.instanceConfigs.find((c) => c.name === node);
    if (!config)
      return this.tell(`fw check has not told which config files '${node}' reads yet; save the graph and try again.`);
    const root = projectRoot(this.doc.uri.fsPath);
    const fileOf = (rel: string) => path.join(root, "config", ...rel.split("/"));
    let rel = `${node}.yaml`;
    if (fs.existsSync(fileOf(rel))) {
      const valid = (v: string) =>
        !/^[A-Za-z0-9_][A-Za-z0-9_./-]*\.ya?ml$/.test(v) || v.includes("..")
          ? "a path under config/, ending in .yaml"
          : fs.existsSync(fileOf(v))
            ? `config/${v} is there already`
            : null;
      const asked = (
        await this.ask(
          `config/${rel} is there already. The overrides file of '${node}' (under config/)`,
          `${node}_overrides.yaml`,
          valid,
          `${node}_overrides.yaml`,
        )
      )?.trim();
      if (!asked) return;
      rel = asked;
    }
    const block = this.lastGraph?.blocks.find((b) => b.id === node);
    const read = (file: string) => {
      try {
        return fs.readFileSync(file, "utf8");
      } catch {
        return null;
      }
    };
    const text = overridesTemplate(
      node,
      block?.type ?? "",
      config.files.map((f) => ({ key: f.key, defaultPath: f.default_path, text: read(f.default_path) })),
    );
    fs.mkdirSync(path.dirname(fileOf(rel)), { recursive: true });
    try {
      fs.writeFileSync(fileOf(rel), text, { flag: "wx" });
    } catch (e) {
      return this.tell(`Could not write config/${rel}: ${String(e)}`);
    }
    if (await this.edit([{ op: "connect", from: `config://${rel}`, to: `${node}.config` }]))
      await this.openFile(fileOf(rel));
  }

  async openNode(node: string) {
    let tree = this.treeOf(node);
    // In an installed package's sub-graph a tree named relative to graphs/ is the package's: its graphs/trees/ are
    // installed at share/<pkg>/trees/ (graph_file.cpp package_tree)
    const pkgOfView = installedPackageOf(this.doc.uri.fsPath);
    if (tree !== null && pkgOfView !== null && !tree.startsWith("pkg://"))
      tree = `pkg://${pkgOfView}/${tree.startsWith("trees/") ? tree.slice("trees/".length) : tree}`;
    if (tree !== null && tree.startsWith("pkg://")) {
      // an installed package's tree: in the tree editor, read-only
      const rest = tree.slice("pkg://".length);
      const pkg = rest.slice(0, rest.indexOf("/"));
      // This view's own package is the folder it was opened from (its prefixes may not be known yet: it is outside the
      // workspace); another package, the first prefix that has it
      const ownShare =
        pkg === pkgOfView
          ? this.doc.uri.fsPath.slice(0, this.doc.uri.fsPath.lastIndexOf(`${path.sep}subgraphs${path.sep}`))
          : null;
      const prefix = this.prefixes.find((p) => fs.existsSync(path.join(p, "share", pkg)));
      const share = ownShare ?? (prefix ? path.join(prefix, "share", pkg) : null);
      const file = share ? path.join(share, "trees", ...rest.slice(pkg.length + 1).split("/")) : null;
      if (!file || !fs.existsSync(file)) return this.tell(`Tree file not found: ${tree}`);
      await vscode.commands.executeCommand("vscode.openWith", vscode.Uri.file(file), TREE_VIEW_TYPE);
      // What runs it: this graph's block, or, in a view of an instance, that block of the instance in its parent
      const iv = this.instanceView;
      if (iv)
        this.editor.trees
          ?.session(vscode.Uri.file(file))
          ?.bind({ graph: iv.parentFile, instance: `${iv.instance}__${node}` });
      else if (pkgOfView === null)
        this.editor.trees?.session(vscode.Uri.file(file))?.bind({ graph: this.doc.uri.fsPath, instance: node });
      return;
    }
    if (tree !== null) {
      // a behavior block opens its tree file in the tree editor
      const file = path.join(projectRoot(this.doc.uri.fsPath), "graphs", tree);
      if (!fs.existsSync(file)) return this.tell(`Tree file not found: ${file}`);
      await vscode.commands.executeCommand("vscode.openWith", vscode.Uri.file(file), TREE_VIEW_TYPE);
      const iv = this.instanceView; // in a view of an instance: that block of the instance, in its parent
      this.editor.trees
        ?.session(vscode.Uri.file(file))
        ?.bind(
          iv
            ? { graph: iv.parentFile, instance: `${iv.instance}__${node}` }
            : { graph: this.doc.uri.fsPath, instance: node },
        );
      return;
    }
    const block = this.lastGraph?.blocks.find((candidate) => candidate.id === node);
    if (block?.kind === "subgraph") {
      // a placed sub-graph opens its file; an installed one is read-only
      const info = this.subgraphInfos.find((s) => s.ref === block.type);
      if (!info?.file) return this.tell(info?.problem ?? `Sub-graph file not found: ${block.type}`);
      // an installed one opens read-only; it shows what this instance runs
      await vscode.commands.executeCommand(
        "vscode.openWith",
        vscode.Uri.file(info.file),
        VIEW_TYPE,
        this.besideColumn(),
      );
      this.editor.session(vscode.Uri.file(info.file))?.bindInstance(this.doc.uri.fsPath, node, block.box);
      return;
    }
    if (this.rosMissing(node).length > 0) return this.bindRos(node); // code changed: bind what is new
    if (block) {
      const source = block.source;
      if (!source?.file)
        return this.tell(
          `No source location is available for ${block.type}; build the package and refresh its manifest.`,
        );
      const file = await this.editor.sourceFile(this.doc.uri.fsPath, source.file, source.package);
      if (!fs.existsSync(file)) return this.tell(`Source file not found in this workspace: ${file}`);
      return this.openFile(file, source.line);
    }
    if (!node.startsWith("config://")) return;
    const rel = beforeFirst(beforeFirst(node.slice("config://".length), "#"), ":");
    if (!rel) return;
    const root = projectRoot(this.doc.uri.fsPath);
    const config = path.resolve(root, "config");
    const file = path.resolve(config, rel);
    const relative = path.relative(config, file);
    if (relative === ".." || relative.startsWith(`..${path.sep}`) || path.isAbsolute(relative))
      return this.tell(`The config URI '${node}' does not name a file under config/.`);
    if (!fs.existsSync(file) && !(await this.createConfig(rel, file))) return;
    return this.openFile(file);
  }

  // A parameter file that is not there yet: written from the structures of the ports that read it, when it is asked
  // for. True once the file is there.
  private async createConfig(rel: string, file: string): Promise<boolean> {
    const uses: ParamsUse[] = [];
    for (const e of this.lastGraph?.edges ?? []) {
      const from = configTarget(e.source);
      if (!from || from.file !== rel || e.targetPort === null) continue;
      const block = this.lastGraph!.blocks.find((b) => b.id === e.target);
      const type = this.manifest?.blocks.get(block?.type ?? "")?.inputs.find((p) => p.name === e.targetPort)?.params;
      if (type) uses.push({ scope: from.scope, type });
    }
    const text = paramsFileText(uses, this.manifest?.params ?? new Map());
    if (text === null) {
      this.tell(`Config file not found: ${file}`);
      return false;
    }
    const types = [...new Set(uses.map((u) => u.type))].join(", ");
    if (
      !(await this.confirmCreate(`config/${rel} is not there yet. Write it with the defaults of ${types}?`, "Create"))
    )
      return false;
    try {
      fs.mkdirSync(path.dirname(file), { recursive: true });
      fs.writeFileSync(file, text, { flag: "wx" });
    } catch (e) {
      this.post({ type: "editResult", error: `config/${rel} was not written: ${(e as Error).message}` });
      return false;
    }
    return true;
  }

  override dispose() {
    super.dispose();
    clearInterval(this.worldTimer);
    this.probing?.abort();
    clearTimeout(this.paramsTimer);
    this.watcher?.dispose();
    clearTimeout(this.robotChanged);
    for (const w of this.robotWatchers) w.dispose();
    this.treeWatcher.dispose();
    this.subgraphWatcher.dispose();
    this.configWatcher.dispose();
    this.stopFollowing.dispose();
    this.editor.diagnostics.delete(this.doc.uri);
    for (const u of this.treeUris) this.editor.diagnostics.delete(vscode.Uri.parse(u));
  }

  // Tests look at the page through this; see webview/test_probe.ts. A page still loading misses the question: null.
  probe(probe: Probe, group?: string): Promise<unknown> {
    const panel =
      group === undefined
        ? [...this.panels].find((p) => ![...this.groupPanels.values()].includes(p))!
        : this.groupPanels.get(group);
    if (!panel) return Promise.resolve(null);
    return this.probePage(panel, probe);
  }

  protected override viewText(): string {
    return this.subgraphMode ? subgraphToGraph(this.doc.getText()) : this.doc.getText();
  }
  protected reparse() {
    const text = this.viewText();
    // A sub-graph's own relative references are looked for next to it first, as fw does
    this.subgraphInfos = graphSubgraphs(
      text,
      path.join(projectRoot(this.doc.uri.fsPath), "graphs"),
      this.prefixes,
      this.manifest,
      this.subgraphMode ? path.dirname(this.doc.uri.fsPath) : null,
    );
    const parsed = parseGraph(
      text,
      this.manifest,
      this.layout,
      this.treeInfos,
      this.worldNow(),
      this.robotInfos,
      this.hardwareInfos,
      this.subgraphInfos,
      this.subgraphMode,
    );
    if (parsed.graph) {
      if (this.viewOnly !== null) parsed.graph.readOnly = this.viewOnly;
      if (this.subgraphMode) parsed.graph.probes = probesOf(text);
      for (const u of parsed.graph.uris) u.config = this.configViewOf(parsed.graph, u.id) ?? undefined;
      for (const b of parsed.graph.blocks) {
        // an instance's config, as fw check last read it
        const c = b.subgraph ? this.instanceConfigs.find((x) => x.name === b.id) : undefined;
        if (b.subgraph && c)
          b.subgraph.config = {
            overrides: c.overrides,
            files: c.files.map((f) => ({
              key: f.key,
              uri: f.uri,
              defaultPath: f.default_path,
              readOnly: f.read_only,
              overridden: f.overridden_keys,
            })),
          };
        const ports = b.subgraph ? runningPorts(this.instancePorts, b.id) : null;
        if (b.subgraph && ports) b.subgraph.ports = ports;
        const probes = b.subgraph ? this.instancePorts.find((i) => i.name === b.id)?.probes : undefined;
        if (b.subgraph && probes && Object.keys(probes).length > 0) b.subgraph.probes = probes;
      }
      // A connection between boxes: its QoS, as fw check resolved it (an instance's port stands for the inner ones)
      const blockOf = new Map(parsed.graph.blocks.map((b) => [b.id, b]));
      for (const e of parsed.graph.edges) {
        if (!e.crossesBoxes || e.sourcePort === null || e.targetPort === null) continue;
        const src = blockOf.get(e.source)?.subgraph?.ports;
        const dst = blockOf.get(e.target)?.subgraph?.ports;
        const from = src ? src.outputs[e.sourcePort] : `${e.source}.${e.sourcePort}`;
        const to = dst ? (dst.inputs[e.targetPort] ?? []) : [`${e.target}.${e.targetPort}`];
        const c = this.connections.find((x) => x.from === from && to.includes(x.to));
        if (c)
          e.qos = {
            reliability: c.reliability,
            depth: c.depth,
            latest: c.latest,
            override: c.override,
            stream: c.stream,
            job: c.job,
            toBox: c.to_box,
          };
      }
      this.markUnmounted(parsed.graph);
      this.lastGraph = parsed.graph;
    }
    this.shown = {
      type: "graph",
      graph: parsed.graph,
      parseError: parsed.error,
      routes: this.routes,
      exposed: this.exposed,
    };
    this.post(this.shown);
    if (parsed.graph) this.post(this.fileTapsMessage());
    if (parsed.graph) for (const v of this.instanceViews()) v.refreshFileTaps(); // their taps are in this file
    // A group that is gone takes its tab with it
    for (const [g, p] of this.groupPanels)
      if (parsed.graph && !parsed.graph.groups.some((x) => x.id === g)) p.dispose();
    this.post(this.paramsMessage()); // which files this graph reads may be different now
  }

  private runMessage(): ToWebview {
    const run = this.run;
    return {
      type: "run",
      run: runView({
        childAlive: run.childAlive,
        stopping: run.stopping,
        boxes: this.editor.boxesOf(this.doc.uri.fsPath),
        textSha: graphSha(this.doc.getText(), this.subFiles),
        exit: run.exit,
        boxFailures: run.boxFailures,
        failure: run.failure,
        agentFailure: this.editor.agent.failure,
        crashes: this.editor.crashesOf(this.doc.uri.fsPath),
        recorders: recordersOf(this.doc.getText()),
      }),
    };
  }

  private publishRun() {
    this.post(this.runMessage());
  }

  // ---- What runs: statistics and taps ----

  get liveBoxes(): LiveSample[] {
    return [...this.live.values()];
  }

  // The graph file whose boxes this view shows: its own, or the one placing the instance it was opened from
  get liveFile(): string {
    return this.instanceView?.parentFile ?? this.doc.uri.fsPath;
  }

  // Opened from an instance: what runs is that instance's, its taps the parent's (see instanceView)
  bindInstance(parentFile: string, instance: string, box: string) {
    if (!this.subgraphMode) return;
    const was = this.instanceView;
    if (was && was.parentFile === parentFile && was.instance === instance && was.box === box) return;
    this.instanceView = { parentFile, instance, box };
    for (const pid of [...this.live.keys()]) {
      this.live.delete(pid);
      this.post({ type: "liveGone", pid });
    }
    for (const s of this.editor.session(vscode.Uri.file(parentFile))?.liveBoxes ?? []) this.liveSample(s);
    for (const p of this.panels) p.title = `${path.basename(this.doc.uri.fsPath)} — ${instance}`;
    this.refreshFileTaps();
  }

  liveSample(sample: LiveSample) {
    const iv = this.instanceView;
    if (iv) {
      if (sample.box !== iv.box) return;
      sample = instanceSample(sample, iv.instance, SUBGRAPH_BOX);
    }
    this.live.set(sample.pid, sample);
    this.post({ type: "live", sample });
    this.editor.trees?.liveSample(this, sample);
  }

  // Only what the agent says runs. With no agent the numbers would stay as they were, as if nothing changed.
  keepLive(boxes: BoxInfo[]) {
    const running = new Set(boxes.map((b) => b.pid));
    for (const pid of [...this.live.keys()]) {
      if (running.has(pid)) continue;
      this.live.delete(pid);
      this.post({ type: "liveGone", pid });
      this.editor.trees?.liveGone(this, pid);
    }
    let less = false;
    for (const [key, r] of this.refused) {
      if (!running.has(r.pid)) less = this.refused.delete(key) || less;
    }
    for (const key of this.periods.keys()) if (!running.has(Number(beforeFirst(key, "\0")))) this.periods.delete(key);
    if (less) this.post(this.tapsMessage(null));
  }

  // ---- The unsaved parameter changes ----

  get paramsRoot(): string {
    return realPath(projectRoot(this.doc.uri.fsPath));
  }

  get paramGroups(): PendingGroup[] {
    return pendingGroups(this.pendingLines, configFilesOf((this.lastGraph?.uris ?? []).map((u) => u.id)));
  }

  private paramsMessage(): ToWebview {
    return { type: "params", groups: this.paramGroups, failure: this.paramsFailure };
  }

  // ---- The parameter files, as the details of their nodes show them ----

  private get configDir(): string {
    return path.join(projectRoot(this.doc.uri.fsPath), "config");
  }

  private configViewOf(graph: GraphView, uri: string): ConfigView | null {
    const at = configTarget(uri);
    if (!at || !this.manifest) return null;
    const schemas = this.manifest.params;
    const reads: Read[] = structuresOf(graph, uri, schemas).map((type) => ({ path: scopePath(at.scope), type }));
    for (const e of graph.edges) {
      const instance = e.source === uri && e.targetPort === "config" ? e.target : null;
      const placed = this.instanceConfigs.find((c) => c.name === instance);
      const ref = graph.blocks.find((b) => b.id === instance)?.type;
      const file = this.subgraphInfos.find((i) => i.ref === ref)?.file;
      if (!placed || !file) continue;
      const graphs = path.join(projectRoot(this.doc.uri.fsPath), "graphs");
      for (const c of subgraphConfigs(file, graphs, this.prefixes, this.manifest)) {
        const under = placed.files.find((f) => f.key === c.key)?.default_path;
        if (under) reads.push({ path: c.path, type: c.type, over: { file: c.key, text: textOf(under) } });
      }
    }
    const text = textOf(path.join(this.configDir, ...at.file.split("/")));
    return configView(at.file, text, reads, schemas, this.manifest.enums);
  }

  // A parameter file changed, in VS Code or under it
  configChanged(file: string) {
    const rel = path.relative(this.configDir, file).split(path.sep).join("/");
    if (this.lastGraph?.uris.some((u) => configTarget(u.id)?.file === rel)) this.reparse();
  }

  // A field's new value. What runs takes it at once and the file keeps what it has until it is committed (fw params
  // set); with nothing that reads the file, or to take a key out, it is the file that changes (fw params edit).
  private settingConfig: Promise<void> = Promise.resolve(); // one at a time: each reads what the one before it wrote
  private setConfig(uri: string, key: string, typed: string | null): Promise<void> {
    return (this.settingConfig = this.settingConfig.then(() => this.setConfigNow(uri, key, typed)));
  }
  private async setConfigNow(uri: string, key: string, typed: string | null) {
    const fail = (error: string) => this.post({ type: "editResult", error });
    if (this.viewOnly !== null) return this.tell(this.viewOnly);
    const at = configTarget(uri);
    const parts = this.lastGraph?.uris.find((u) => u.id === uri)?.config?.parts ?? [];
    const field = parts.flatMap((p) => p.fields).find((f) => f.key === key);
    const unknown = parts.some((p) => p.unknown.some((u) => u.key === key)); // it can only be taken out
    if (!at || !(field || (unknown && typed === null))) return fail(`${uri} has no ${key} any more`);
    const why = field && typed !== null ? valueProblem(field, typed) : null;
    if (why) return fail(`${field!.name} has to be ${why}`);
    const value = field && typed !== null ? yamlOf(field, typed) : null;
    const file = path.join(this.configDir, ...at.file.split("/"));
    if (value !== null && this.editor.agent.connected && this.liveBoxes.length > 0) {
      const root = this.paramsRoot;
      const reply = await this.editor.agent
        .request({ op: "set", root, path: path.join(root, "config", ...at.file.split("/")), key, value })
        .catch((e: unknown) => ({ ok: false, error: (e as Error).message }) as Record<string, unknown>);
      if (reply.ok === true) return;
      const errors = [reply.error, ...((reply.errors as string[] | undefined) ?? [])].filter(Boolean).map(String);
      if (!errors.some((e) => e.startsWith("no running box reads"))) return fail(errors.join("\n"));
    }
    const text = textOf(file);
    const answer = await askFw<{ text: string }>(
      ["params", "edit"],
      path.dirname(this.doc.uri.fsPath),
      { text: text ?? "", edits: [{ key, value }] },
      await this.editor.editEnv(this.doc.uri),
    );
    const problem =
      "error" in answer
        ? answer.error
        : textOf(file) !== text
          ? "it changed meanwhile"
          : await writeText(file, answer.text);
    if (problem) return fail(`config/${at.file} was not written: ${problem}`);
    this.post({ type: "editResult", error: null });
    this.configChanged(file);
  }

  // The timer ends before asking: a change told while the answer is on its way asks once more
  refreshParams() {
    if (this.paramsTimer) return;
    this.paramsTimer = setTimeout(() => {
      this.paramsTimer = undefined;
      void this.askParams();
    }, PARAMS_REFRESH_MS);
  }

  private async askParams() {
    if (!this.editor.agent.connected) return; // connecting asks again; what it said last stays
    try {
      const reply = await this.editor.agent.request({ op: "diff", root: this.paramsRoot });
      this.paramsFailure = typeof reply.error === "string" ? reply.error : null;
      this.pendingLines = this.paramsFailure ? [] : (reply.lines as PendingLine[]);
      this.post(this.paramsMessage());
    } catch {
      // It went away: connecting asks again
    }
  }

  // One request, so a file with several of the groups changes once and has one copy in .fw/history/
  private async changeParams(op: "commit" | "discard", units: ParamsUnit[]) {
    const result: ParamsResult = { op, done: 0, refused: [], notes: [], error: null };
    try {
      const reply = await this.editor.agent.request({ op, root: this.paramsRoot, units });
      if (typeof reply.error === "string") {
        result.error = reply.error;
      } else {
        result.done = ((op === "commit" ? reply.written : reply.lines) as unknown[]).length;
        result.refused = (reply.refused as string[] | undefined) ?? [];
        result.notes = (reply.notes as string[] | undefined) ?? [];
      }
    } catch (e) {
      result.error = (e as Error).message;
    }
    this.post({ type: "paramsResult", result });
    this.refreshParams(); // a refusal changes nothing, so nothing else tells that the file has changed
  }

  private async clearCrashes() {
    let why: string | null = null;
    try {
      const reply = await this.editor.agent.request({ op: "clear_crashes", graph: realPath(this.doc.uri.fsPath) });
      if (reply.ok !== true) why = String(reply.error);
    } catch (e) {
      why = (e as Error).message;
    }
    if (why) this.post({ type: "editResult", error: `The crash records were not cleared: ${why}` });
  }

  private fileTapsMessage(): ToWebview {
    const iv = this.instanceView;
    if (!iv) return { type: "fileTaps", ...tapsOf(this.viewText()) };
    // The parent's taps inside this instance, by the sub-graph's names
    let text: string;
    try {
      text = this.editor.session(vscode.Uri.file(iv.parentFile))?.viewText() ?? fs.readFileSync(iv.parentFile, "utf8");
    } catch {
      return { type: "fileTaps", taps: [], recording: [] };
    }
    const all = tapsOf(text);
    const prefix = `${iv.instance}/`;
    return {
      type: "fileTaps",
      taps: all.taps
        .filter((t) => (t.kind === "output" || t.kind === "trace") && t.ref.startsWith(prefix))
        .map((t) => ({ ...t, ref: t.ref.slice(prefix.length) })),
      recording: all.recording.includes(iv.box) ? [SUBGRAPH_BOX] : [],
    };
  }

  // ---- A sub-graph's probes: sets of taps its author offers, turned on by name where it is placed ----

  // Taps (block.port, or a behavior block's trace: block) added to a probe: one the sub-graph has, or a new one
  async addToProbe(entries: string[]) {
    if (!this.subgraphMode) return this.tell("Probes are a sub-graph's: open its .subgraph.yaml to offer some");
    if (this.viewOnly !== null) return this.tell(this.viewOnly);
    if (entries.length === 0) return this.tell("Nothing to add: choose blocks with outputs, or behavior blocks");
    const NEW = "\u0000new";
    const have = Object.keys(probesOf(this.viewText()));
    const what = entries.length === 1 ? entries[0] : `${entries.length} taps`;
    const picked =
      have.length === 0
        ? NEW
        : await this.pick(`Add ${what} to a probe`, [
            ...have.map((n) => ({ value: n, label: n })),
            { value: NEW, label: "New probe…" },
          ]);
    if (!picked) return;
    const name =
      picked === NEW
        ? (
            await this.ask(`A name for the probe of ${what}`, "tracking", (v) =>
              !PROBE_NAME.test(v.trim())
                ? "letters, digits and _, not starting with a digit"
                : have.includes(v.trim())
                  ? `there is a probe '${v.trim()}' already`
                  : null,
            )
          )?.trim()
        : picked;
    if (!name) return;
    await this.edit([{ op: "add_probe", probe: name, entries }]);
  }

  async dropFromProbe(probe: string, entry: string | null) {
    if (this.viewOnly !== null) return this.tell(this.viewOnly);
    await this.edit([{ op: "drop_probe", probe, entry }]);
  }

  async renameProbeAsked(probe: string) {
    if (this.viewOnly !== null) return this.tell(this.viewOnly);
    const to = (
      await this.ask(
        `Rename the probe ${probe}`,
        probe,
        (v) => (PROBE_NAME.test(v.trim()) ? null : "letters, digits and _, not starting with a digit"),
        probe,
      )
    )?.trim();
    if (!to || to === probe) return;
    await this.edit([{ op: "rename_probe", from: probe, to }]);
  }

  // Make probe from selection…: every output of the chosen blocks, and a behavior block's trace
  async probeFromSelection(nodes: string[]) {
    const blocks = (this.lastGraph?.blocks ?? []).filter((b) => nodes.includes(b.id));
    const entries = blocks.flatMap((b) => [
      ...(b.kind === "tree" ? [b.id] : []),
      ...b.outputs.filter((o) => o.role === "output" && !o.unknown).map((o) => `${b.id}.${o.name}`),
    ]);
    await this.addToProbe(entries);
  }

  refreshFileTaps() {
    this.post(this.fileTapsMessage());
  }

  // The views of sub-graphs opened from this graph's instances
  private instanceViews(): GraphSession[] {
    return this.editor
      .openSessions()
      .filter(
        (s) =>
          s !== this &&
          s.instanceView !== null &&
          realPath(s.instanceView.parentFile) === realPath(this.doc.uri.fsPath),
      );
  }

  // A tap written in taps:, so every run has it. A new resource tap asks how often; Esc writes nothing.
  async setFileTap(kind: FileTapKind, ref: string, which: TapSwitch, on: boolean): Promise<boolean> {
    const iv = this.instanceView;
    if (iv) {
      // written in the parent's taps:, as <instance>/<block>.<port>, <instance>/<block> or <instance>/<block>/<key>
      const parent = this.editor.session(vscode.Uri.file(iv.parentFile));
      if (kind === "resource" || kind === "probe")
        this.tell(`A ${kind} inside a sub-graph instance is tapped from the graph that places it`);
      else if (!parent) this.tell(`Open ${path.basename(iv.parentFile)} to write this instance's taps in it`);
      else await parent.setFileTap(kind, `${iv.instance}/${ref}`, which, on);
      this.refreshFileTaps();
      return true;
    }
    let period: string | null = null;
    if (kind === "resource" && on && !tapsOf(this.viewText()).taps.some((t) => t.kind === kind && t.ref === ref)) {
      period = (await this.ask(`How often to sample ${ref} (period)`, "1s", periodProblem, "1s"))?.trim() ?? null;
      if (!period || periodProblem(period)) {
        this.post(this.fileTapsMessage()); // the switch goes back
        return false;
      }
    }
    const done = await this.edit([{ op: "set_tap", kind, ref, switch: which, on, period }]);
    if (!done) this.post(this.fileTapsMessage());
    return done;
  }

  // How often a resource's tap samples it, or a tree's writes its whole state. In a sub-graph's view of an instance the
  // taps are the parent's, as setFileTap has it
  private async setTapOption({ kind, ref, key, value }: Extract<FromWebview, { type: "setTapOption" }>) {
    const iv = this.instanceView;
    const at = iv ? this.editor.session(vscode.Uri.file(iv.parentFile)) : this;
    if (!at) this.tell(`Open ${path.basename(iv!.parentFile)} to write this instance's taps in it`);
    else await at.edit([{ op: "set_tap_option", kind, ref: iv ? `${iv.instance}/${ref}` : ref, key, value }]);
    this.refreshFileTaps(); // also when it was not written: the field goes back
  }

  // The taps written in this graph (taps:), as a behavior block's view reads its keys'
  get fileTaps(): FileTap[] {
    return tapsOf(this.viewText()).taps;
  }

  // What the block does once it is in error. restart asks how long to wait before each restart; Esc writes nothing.
  // ---- Control-loop groups ----
  // What fw check would refuse is said before anything is written; then the name, the period and the optional settings
  async newGroup(nodes: string[]) {
    const graph = this.lastGraph;
    if (!graph) return;
    const problem = groupProblem(graph, nodes);
    if (problem) return this.post({ type: "editResult", error: `No group: ${problem}` });
    const taken = graph.groups.map((g) => g.id);
    const name = (await this.ask("The group's name", "control_loop", (v) => groupNameProblem(v.trim(), taken)))?.trim();
    if (!name || groupNameProblem(name, taken)) return;
    const period = (await this.ask(`How often ${name} runs a cycle`, "2ms", periodProblem))?.trim();
    if (!period || periodProblem(period)) return;
    const jitter = (
      await this.ask("Warn when a cycle starts later than this part of the period (empty: 10%)", "20%", (v) =>
        v.trim() === "" ? null : jitterProblem(v),
      )
    )?.trim();
    if (jitter === undefined || (jitter !== "" && jitterProblem(jitter))) return;
    const rt = (
      await this.ask("Its thread's realtime priority, SCHED_FIFO 1 to 99 (empty: normal scheduling)", "80", (v) =>
        v.trim() === "" ? null : intProblem(v, 1, 99),
      )
    )?.trim();
    if (rt === undefined || (rt !== "" && intProblem(rt, 1, 99))) return;
    const cpu = (
      await this.ask("The CPU its thread is pinned to (empty: any)", "3", (v) =>
        v.trim() === "" ? null : intProblem(v, 0, null),
      )
    )?.trim();
    if (cpu === undefined || (cpu !== "" && intProblem(cpu, 0, null))) return;
    // In the order of the file, which is the order the canvas lists them in; a cycle's own order comes from the connections
    const ordered = graph.blocks.map((b) => b.id).filter((id) => nodes.includes(id));
    await this.edit([
      {
        op: "add_group",
        name,
        blocks: ordered,
        period,
        jitter_warn: jitter === "" ? null : jitter,
        rt_priority: rt === "" ? null : Number(rt),
        cpu: cpu === "" ? null : Number(cpu),
      },
    ]);
  }

  // Extract to Subgraph…: the chosen blocks of one box go into graphs/subgraphs/<name>.subgraph.yaml,
  // and the graph places it once in their stead, every crossing connection through a port (fw graph extract)
  async extractSubgraph(nodes: string[]) {
    const graph = this.lastGraph;
    if (!graph) return;
    const blocks = graph.blocks.filter((b) => nodes.includes(b.id)).map((b) => b.id); // in the file's order
    if (blocks.length === 0)
      return this.post({ type: "editResult", error: "Extract to Subgraph: choose blocks, not resources or URIs" });
    const dir = path.join(projectRoot(this.doc.uri.fsPath), "graphs", "subgraphs");
    const fileOf = (name: string) => path.join(dir, `${name}.subgraph.yaml`);
    const nameProblem = (v: string) =>
      !/^[a-z_][a-z0-9_]*$/.test(v)
        ? "lower-case letters, digits and _"
        : fs.existsSync(fileOf(v))
          ? `graphs/subgraphs/${v}.subgraph.yaml is there already`
          : null;
    const name = (
      await this.ask(
        "The sub-graph's name (its file: graphs/subgraphs/<name>.subgraph.yaml)",
        "drive_loop",
        (v) => nameProblem(v.trim()),
        blocks.length === 1 ? blocks[0] : undefined,
      )
    )?.trim();
    if (!name || nameProblem(name)) return;
    const description = (
      await this.ask("What it does, in a line (empty: none)", "the wheels' speed loop", () => null)
    )?.trim();
    if (description === undefined) return;
    const ref = `subgraphs/${name}.subgraph.yaml`;
    const taken = declaredNames(this.viewText());
    for (const b of blocks) taken.delete(b);
    const instance = subgraphInstanceName(ref, taken);
    // The ports that are not data, which fw asks the packages for and the canvas knows already
    const roles = Object.fromEntries(
      graph.blocks.flatMap((b) =>
        [...b.inputs, ...b.outputs].flatMap((p) => (p.role ? [[`${b.id}.${p.name}`, p.role] as const] : [])),
      ),
    );
    await this.edited();
    const from = this.doc.getText();
    const out = await askFw<{ text: string; subgraph: string }>(
      ["graph", "extract", path.basename(this.doc.uri.fsPath)],
      path.dirname(this.doc.uri.fsPath),
      { text: from, blocks, instance, ref, roles, description },
      await this.editor.editEnv(this.doc.uri),
    );
    if ("error" in out) return this.post({ type: "editResult", error: `Extract to Subgraph: ${out.error}` });
    const file = fileOf(name);
    try {
      fs.mkdirSync(dir, { recursive: true });
      fs.writeFileSync(file, out.subgraph, { flag: "wx" });
    } catch (e) {
      return this.post({
        type: "editResult",
        error: `Extract to Subgraph: cannot write ${file}: ${e instanceof Error ? e.message : String(e)}`,
      });
    }
    if (
      !(await this.edit((now) =>
        now === from ? { text: out.text } : { error: "Extract to Subgraph: the graph changed meanwhile: do it again" },
      ))
    ) {
      fs.rmSync(file, { force: true }); // the graph did not change: nothing refers to the file
      return;
    }
    this.post(this.paletteMessage());
    this.reparse();
  }

  // Dragged into a group, or out of theirs (group null). Joining is checked as the whole group would be.
  async groupMembers(nodes: string[], group: string | null) {
    await this.edit(() => this.groupMembersNow(nodes, group)); // the whole list is written
  }
  private groupMembersNow(nodes: string[], group: string | null): GraphOperation[] | { error: string } {
    const graph = this.lastGraph;
    if (!graph) return [];
    const leaving = graph.groups.filter((g) => g.id !== group && g.blocks.some((b) => nodes.includes(b)));
    const target = group === null ? null : graph.groups.find((g) => g.id === group);
    if (group !== null && !target) return { error: `There is no group ${group} any more` };
    if (target) {
      const after = [...target.blocks, ...nodes.filter((n) => !target.blocks.includes(n))];
      const others = {
        ...graph,
        groups: graph.groups.map((g) =>
          leaving.includes(g) ? { ...g, blocks: g.blocks.filter((b) => !nodes.includes(b)) } : g,
        ),
      };
      const problem = groupProblem(others, after, target.id);
      if (problem) return { error: `Not in ${target.id}: ${problem}` };
    }
    const ops: GraphOperation[] = leaving.map((g) => ({
      op: "set_group_blocks",
      group: g.id,
      blocks: g.blocks.filter((b) => !nodes.includes(b)),
    }));
    if (target)
      ops.push({
        op: "set_group_blocks",
        group: target.id,
        blocks: [...target.blocks, ...nodes.filter((n) => !target.blocks.includes(n))],
      });
    return ops;
  }

  async setGroup(group: string, key: "period" | "jitter_warn" | "rt_priority" | "cpu") {
    const g = this.lastGraph?.groups.find((x) => x.id === group);
    if (!g) return;
    const ask = {
      period: {
        prompt: `How often ${group} runs a cycle`,
        hint: "2ms",
        now: g.period,
        problem: periodProblem,
        optional: false,
      },
      jitter_warn: {
        prompt: "Warn when a cycle starts later than this part of the period (empty: 10%)",
        hint: "20%",
        now: g.jitterWarn,
        problem: jitterProblem,
        optional: true,
      },
      rt_priority: {
        prompt: "Its thread's realtime priority, SCHED_FIFO 1 to 99 (empty: normal scheduling)",
        hint: "80",
        now: g.rtPriority === null ? null : String(g.rtPriority),
        problem: (v: string) => intProblem(v, 1, 99),
        optional: true,
      },
      cpu: {
        prompt: "The CPU its thread is pinned to (empty: any)",
        hint: "3",
        now: g.cpu === null ? null : String(g.cpu),
        problem: (v: string) => intProblem(v, 0, null),
        optional: true,
      },
    }[key];
    const v = (
      await this.ask(
        ask.prompt,
        ask.hint,
        (x) => (ask.optional && x.trim() === "" ? null : ask.problem(x)),
        ask.now ?? undefined,
      )
    )?.trim();
    if (v === undefined || (v === "" && !ask.optional) || (v !== "" && ask.problem(v))) return;
    await this.edit([{ op: "set_group", group, key, value: v === "" ? null : v }]);
  }

  // In lockstep, how long a box waits for a step's data before it goes on without them (sim: step_timeout; empty: 2s)
  async setStepTimeout() {
    const now = this.lastGraph?.world.stepTimeout ?? undefined;
    const problem = (x: string) => (x.trim() === "" ? null : durationProblem(x));
    const v = (
      await this.ask(
        "In lockstep, how long a box waits for a step's data before it goes on without them (empty: 2s)",
        "2s",
        problem,
        now,
      )
    )?.trim();
    if (v === undefined || problem(v)) return;
    await this.edit([{ op: "set_sim", key: "step_timeout", value: v === "" ? null : v }]);
  }

  // A group runs in one box: what moves to another leaves its group (fw check would refuse it there)
  private async moveBlocksToBox(nodes: string[], box: string) {
    const leaving = (this.lastGraph?.groups ?? []).filter((g) => g.blocks.some((b) => nodes.includes(b)));
    const done = await this.edit([{ op: "move_to_box", nodes, box }]);
    if (done && leaving.length > 0)
      this.tell(`Moved to ${box}, so out of ${leaving.map((g) => g.id).join(", ")}: a group runs in one box.`);
  }

  // What a restart needs: how long to wait first. undefined: a cancel, and nothing is written
  private async askBackoff(what: string, now: string | null): Promise<string | undefined> {
    const backoff = await this.ask(
      `How long ${what} waits before each restart (restart_backoff)`,
      "1s",
      periodProblem,
      now ?? "1s",
    );
    return backoff && !periodProblem(backoff.trim()) ? backoff.trim() : undefined;
  }

  async setOnError(node: string, value: OnError, now: string | null) {
    const backoff = value === "restart" ? await this.askBackoff(node, now) : null;
    if (backoff !== undefined) await this.edit([{ op: "set_on_error", block: node, value, backoff }]);
  }

  async setOnCrash(box: string, value: "report" | "restart", now: string | null) {
    const backoff = value === "restart" ? await this.askBackoff(`box ${box}`, now) : null;
    if (backoff !== undefined) await this.edit([{ op: "set_on_crash", box, value, backoff }]);
  }

  // A box has one subscription for an output of another, and one more where its latest inputs take it: every connection
  // of one travels the same way, or fw check refuses them
  private async setEdgeLink(from: string, to: string, link: "shm" | "ros" | null) {
    await this.edit(() => {
      const graph = this.lastGraph;
      const box = (e: GraphEdge) => graph?.blocks.find((b) => b.id === e.target)?.box;
      const latest = (e: GraphEdge) =>
        e.qos?.latest ??
        graph?.blocks.find((b) => b.id === e.target)?.inputs.find((p) => p.name === e.targetPort)?.trigger === "latest";
      const one = graph?.edges.find((e) => e.from === from && e.to === to);
      const all = one
        ? graph!.edges.filter((e) => e.from === from && box(e) === box(one) && latest(e) === latest(one))
        : [{ from, to }];
      return all.map((e): GraphOperation => ({ op: "set_edge_link", from: e.from, to: e.to, link }));
    });
  }

  // A resource's option from its details (resources.md): each asked as it is written. A value left empty takes it out, and
  // with it what means nothing without it.
  // A backup of a resource's data:// file put back: the one chosen of those fw data backups lists
  async restoreBackup(name: string) {
    const r = this.lastGraph?.resources.find((x) => x.id === name);
    const uri = r && dataFileOf(r);
    if (!r || !uri) return this.post({ type: "editResult", error: `there is no data:// file of a resource '${name}'` });
    const at = [uri, "--root", projectRoot(this.doc.uri.fsPath)];
    const out = await this.runFwHere(["data", "backups", ...at, "--json"], `The backups of ${uri} were not listed`);
    if (out === null) return;
    const backups = readBackups(out) ?? [];
    if (backups.length === 0) {
      const when = r.options?.backup_on_open === "true" ? "" : "; with backup_on_open, at each start too";
      return this.tell(`${uri} has no backups yet: one is made when a crash left the file open${when}`);
    }
    const rows = backupRows(backups);
    const picked = await this.pick(`Which backup of ${uri} is put back`, rows);
    const chosen = rows.find((x) => x.value === picked);
    if (!chosen) return;
    const left = backups[Number(chosen.value)]!.clean ? "" : "A crash had left the file open when it was made. ";
    const question = {
      message: `Put the backup of ${chosen.label} in place of ${uri}?`,
      detail: `${left}The file as it is now becomes a backup itself.`,
    };
    if (!(await this.confirmFiles(question, "Restore"))) return;
    const done = await this.runFwHere(["data", "restore", ...at, "--backup", chosen.value], `${uri} was not restored`);
    if (done !== null) this.tell(`${uri}: ${lastLine(done)}`);
  }

  async setResourceOption(name: string, key: string) {
    const r = this.lastGraph?.resources.find((x) => x.id === name);
    if (!r) return this.post({ type: "editResult", error: `there is no resource '${name}' any more` });
    const options = r.options ?? {};
    const off = optionOff(r.type === FILE_RESOURCE, options, key);
    if (off) return this.post({ type: "editResult", error: `${name}'s ${key}: ${off}` });
    const now = options[key] ?? null;
    const sets: [string, string | null][] = [];
    const yes = async (title: string) =>
      this.pick(title, [
        { value: "true", label: "true", description: now === "true" ? "as it is" : "" },
        { value: "", label: "not written", description: `false${now === null ? ": as it is" : ""}` },
      ]);
    const count = async (prompt: string, value: string | null) =>
      this.ask(prompt, "empty: not written", (v) => (v.trim() === "" ? null : intProblem(v, 1, null)), value ?? "");
    let v: string | undefined;
    switch (key) {
      case "type":
      case "plugin":
        return this.setResourceKind(r, key);
      case "policy":
        v = await this.pick(`How ${name} is shared (policy)`, [
          { value: "", label: "writer_pref", description: "not written: a reader waits while it is written" },
          {
            value: "versioned",
            label: "versioned",
            description: "a reader gets the version of now and waits for no writer (a copy-on-write type)",
          },
        ]);
        break;
      case "max_retained_tiles":
        v = await count(`How many old tiles ${name} keeps for readers (max_retained_tiles)`, now);
        break;
      case "store":
        v = await this.ask(
          `Where ${name} is loaded from at start and saved at a clean stop (store)`,
          "data://graph/graph.txt",
          (x) =>
            x.trim() === "" || x.trim().startsWith("data://")
              ? null
              : "a data:// URI (the project's data/ folder), or empty: not stored",
          now ?? "data://",
        );
        break;
      case "create_if_missing":
        v = await yes(
          `When ${name}'s file is not there: start with ${r.type === FILE_RESOURCE ? "an empty one" : "the type's default"} (create_if_missing)`,
        );
        break;
      case "backup_on_open":
        v = await yes(`Back ${name}'s file up before it is opened (backup_on_open)`);
        if (v && !options.keep) {
          const keep = await count(`How many backups of ${name} are kept (keep: backup_on_open needs it)`, "3");
          if (!keep?.trim()) return;
          sets.push(["keep", keep.trim()]);
        }
        break;
      case "keep":
        v = await count(`How many backups of ${name} are kept (keep)`, now);
        if (v !== undefined && !v.trim() && options.backup_on_open === "true")
          return this.post({ type: "editResult", error: "backup_on_open needs keep: take backup_on_open out first" });
        break;
      case "after_crash":
        v = await this.pick(`What ${name} uses after a run that did not close it (after_crash)`, [
          { value: "", label: "use_as_is", description: "not written: the file as it is, the block degraded" },
          { value: "restore_last_clean", label: "restore_last_clean", description: "the last backup of a clean close" },
        ]);
        break;
      case "validate":
        v = await this.pickValidator(name, now);
        break;
      case "copy_on_open":
        v = await yes(`Give the block a copy of ${name}'s file, which stays as it is (copy_on_open)`);
        break;
      default:
        return this.post({
          type: "editResult",
          error: `'${key}' is not an option the canvas sets: change it in the text`,
        });
    }
    if (v === undefined) return;
    const value = v.trim();
    if (value) sets.unshift([key, value]);
    else for (const k of optionsWithout(options, key)) sets.push([k, null]);
    await this.edit(sets.map(([key, value]) => ({ op: "set_resource", resource: name, key, value })));
  }

  // What a resource is: its type, one that a built package's blocks use, or the file that it opens
  private async setResourceKind(r: GraphResource, key: "type" | "plugin") {
    const fileProblem = (v: string) => (/^[a-z][\w+.-]*:\/\/./.test(v.trim()) ? null : "a URI: data://maps/site.db");
    let value: string | undefined;
    if (key === "plugin") {
      value = (
        await this.ask(`The file ${r.id} opens (plugin)`, "data://maps/site.db", fileProblem, r.plugin ?? "data://")
      )?.trim();
      if (!value || fileProblem(value)) return;
    } else {
      const types = (this.manifest?.palette ?? [])
        .filter((i) => i.section === "resource" && i.name !== FILE_RESOURCE)
        .map((i) => ({
          value: i.name,
          label: i.name,
          description: i.name === r.type ? `${i.group}: as it is` : i.group,
        }));
      if (types.length === 0)
        return this.post({
          type: "editResult",
          error: this.manifest
            ? "No block of a built package uses a resource, so there is no type to choose: build the package first"
            : `There is nothing to choose from: ${this.manifestFailure ?? "fw manifest has not run"}`,
        });
      value = await this.pick(`What ${r.id} holds (type)`, types);
    }
    if (value && value !== (key === "plugin" ? r.plugin : r.type))
      await this.edit([{ op: "set_resource", resource: r.id, key, value }]);
  }

  // The function that checks a backup of a file resource before it is restored: one that a built package registers
  private async pickValidator(name: string, now: string | null): Promise<string | undefined> {
    const known = [...(this.manifest?.validators ?? [])].sort(([a], [b]) => a.localeCompare(b));
    if (known.length === 0 && now === null) {
      this.post({
        type: "editResult",
        error: this.manifest
          ? "No built package has a file validator: New block… makes one (file_validator), then Build"
          : `There is nothing to choose from: ${this.manifestFailure ?? "fw manifest has not run"}`,
      });
      return undefined;
    }
    return this.pick(`What checks a backup of ${name} before it is restored (validate)`, [
      { value: "", label: "not written", description: "nothing: the last backup of a clean close" },
      ...known.map(([value, pkg]) => ({ value, label: value, description: value === now ? `${pkg}: as it is` : pkg })),
      ...(now !== null && !known.some(([v]) => v === now)
        ? [{ value: now, label: now, description: "as it is: no built package has it" }]
        : []),
    ]);
  }

  private tapsMessage(failed: string | null): ToWebview {
    return {
      type: "taps",
      refused: [...this.refused.values()].map(({ target, which, why }) => ({ target, which, why })),
      failed,
    };
  }

  // Only what runs changes, not the file; a refused switch stays off until the box next starts. A tree tab asks
  // through here too, so the refusals are one list. ok: it was done; error: why it could not be asked.
  async tap(m: {
    pid: number;
    kind: TapKind;
    target: string;
    which: TapSwitch;
    record: boolean;
    publish: boolean;
  }): Promise<{ ok: boolean; error: string | null }> {
    const failed = (why: string | null) => {
      this.post(this.tapsMessage(m.target));
      this.editor.trees?.tapsChanged(this);
      return { ok: false, error: why };
    };
    const periodKey = `${m.pid}\0${m.target}`;
    let period: number | undefined;
    if (m.kind === "resource" && (m.record || m.publish)) {
      period = this.periods.get(periodKey);
      if (period === undefined) {
        // not guessed: how often to sample is whoever asks for it
        const text = await this.ask(`How often to sample ${m.target}, in seconds`, "1.0");
        if (!text) return failed(null);
        period = Number(text.trim());
        if (!Number.isFinite(period) || period <= 0)
          return failed(`'${text}' is not a period: a number of seconds above 0`);
      }
    }
    let reply: Record<string, unknown>;
    try {
      reply = await this.editor.agent.request({
        op: "tap",
        pid: m.pid,
        ...tapRequest(m.kind, this.instanceView ? `${this.instanceView.instance}__${m.target}` : m.target),
        record: m.record,
        publish: m.publish,
        ...(period === undefined ? {} : { period_s: period }),
      });
    } catch (e) {
      return failed(`could not change the tap: ${(e as Error).message}`);
    }
    if (reply.ok !== true) {
      this.refused.set(`${periodKey}\0${m.which}`, {
        pid: m.pid,
        target: m.target,
        which: m.which,
        why: String(reply.error),
      });
      return failed(null);
    }
    if (period !== undefined) this.periods.set(periodKey, period);
    this.post(this.tapsMessage(null));
    this.editor.trees?.tapsChanged(this);
    return { ok: true, error: null };
  }

  // fw launch reads the file, so what it runs must be there; saving is asked, never done on the quiet
  private async startRun() {
    const run = this.run;
    if (run.childAlive || this.editor.boxesOf(this.doc.uri.fsPath).length > 0) return;
    if (this.doc.isDirty) {
      if (!(await this.confirmSave()) || !(await this.doc.save())) return;
    }
    const env = await this.fwEnv();
    if (typeof env === "string") {
      run.failure = env;
      return this.publishRun();
    }
    run.start(env, this.target === "sim" ? ["--target", "sim"] : []);
  }

  // ---- The simulated world (sim-protocol.md) ----

  // The Real | Sim switch in the tab's title bar: its commands, shown by these context keys
  chooseTarget(target: Target) {
    this.setTarget(target);
  }

  private showTitleTarget() {
    if (!this.hasActivePanel) return;
    void vscode.commands.executeCommand("setContext", "fw.graphTarget", this.target);
    void vscode.commands.executeCommand("setContext", "fw.subgraphTab", this.subgraphMode);
  }

  private setTarget(target: Target) {
    const changed = target !== this.target;
    this.target = target;
    this.showLayoutOf(target);
    this.post({ type: "target", target });
    this.showTitleTarget();
    if (!changed) return;
    this.publishChecked(); // Problems and the canvas show this target's
    this.editor.trees?.graphChanged(this);
    // Under sim the world node says how the running world is, looked at again every so often
    clearInterval(this.worldTimer);
    this.worldTimer = undefined;
    if (target === "sim") {
      void this.probeWorld();
      this.worldTimer = setInterval(() => void this.probeWorld(), WORLD_PROBE_MS);
    } else {
      this.probing?.abort();
    }
  }

  // What the world node shows: what the running world built of the robot the graph drives, when it is running (the
  // design: the world is asked); else what the robot.yaml says, if the graph names one
  private worldNow(): SimInfo | null {
    const live = this.worldLive.live;
    const base = this.simInfo;
    if (!live?.found) return base;
    const robot = base?.name || this.lastGraph?.world?.robot || "";
    const mine = live.instances.filter((i) => i.robot === robot);
    const inst = live.instances.find((i) => i.ns === live.instance) ?? (mine.length === 1 ? mine[0] : undefined);
    if (!inst) return base;
    return {
      robot: base?.robot ?? "",
      name: inst.robot,
      instance: inst.ns,
      mode: base?.mode ?? live.mode,
      resources: inst.resources,
      ports: base?.ports ?? {},
    };
  }

  // fw sim world on the saved graph: the world as a box of it would find it, without starting one
  // again: a look that was running started before a change, so it is dropped for a new one
  private async probeWorld(again = false) {
    if (again) this.probing?.abort();
    else if (this.probing) return; // one at a time; the next round looks again
    const probing = (this.probing = new AbortController());
    const send = (m: Partial<WorldLiveMessage>) => {
      this.worldLive = { ...this.worldLive, ...m };
      this.post(this.worldLive);
    };
    send({ looking: true });
    try {
      const env = await this.fwEnv();
      if (probing.signal.aborted) return;
      if (typeof env === "string") return send({ failure: env, looking: false });
      // The instance as the graph is now, saved or not (fw sim world reads the saved file)
      const instance = this.lastGraph?.world.instance;
      const look = (graph: string[]) =>
        runFw(["sim", "world", ...graph, "--json", "--timeout", "3", ...(instance ? ["--instance", instance] : [])], {
          cwd: path.dirname(this.doc.uri.fsPath),
          env,
          signal: probing.signal,
          timeoutMs: 20_000,
        });
      let run = await look([this.doc.uri.fsPath]);
      let graphless = false;
      if (probing.signal.aborted) return;
      // A graph with its robot but no block bound to the world yet has no sim target: fw sim world refuses it, and
      // the node's question (is the world up, with my robot?) needs no graph: the world as it is, then
      if (run.kind === "ended" && !run.stdout.trim().startsWith("{") && run.stderr.includes("has no sim target")) {
        run = await look([]);
        graphless = true;
        if (probing.signal.aborted) return;
      }
      // Exit code 1 is a world the graph cannot run in, said in the JSON
      if (run.kind !== "ended" || run.signal || !run.stdout.trim().startsWith("{"))
        return send({ failure: fwRunProblem(["sim", "world"], run) ?? "fw sim world gave no result", looking: false });
      const live = readWorldProbe(run.stdout);
      if (typeof live === "string") return send({ failure: `${live}: ${lastLine(run.stderr)}`, looking: false });
      if (graphless && live.found && !live.instance) {
        // The one the graph would drive, as fw sim world chooses it: the instance it names, else its kind's only one
        const robot = this.simInfo?.name || this.lastGraph?.world.name || "";
        const mine = live.instances.filter((i) => i.robot === robot);
        live.instance = instance ?? (mine.length === 1 ? mine[0]!.ns : "");
      }
      const before = JSON.stringify(this.worldNow());
      send({ live, failure: null, looking: false });
      if (JSON.stringify(this.worldNow()) !== before) this.reparse(); // the world node lists what the world built
    } finally {
      if (this.probing === probing) this.probing = undefined;
    }
  }

  // ---- The robot's repository ----
  // Shared robot repositories live on the host at ~/<HOST_ASSETS_REL>/robots (managed by fw_sim) and are mounted at
  // ROBOTS_ROOT (/robots) in fw's dev container; tests may override this property.
  robotsRoot = resolveRobotsRootDir();

  // The robots under the fixed robots root: each folder with a robot.yaml whose name: is the folder's
  robotsUnderRoot(): { name: string; dir: string; graphDir: string }[] {
    let names: string[] = [];
    try {
      names = fs.readdirSync(this.robotsRoot).sort();
    } catch {
      return [];
    }
    const graphBase = this.robotsRoot === resolveRobotsRootDir() ? ROBOTS_ROOT : this.robotsRoot;
    return names.flatMap((n) => {
      if (n.startsWith(".")) return [];
      const dir = path.join(this.robotsRoot, n);
      return robotYamlName(dir) === n ? [{ name: n, dir, graphDir: path.posix.join(graphBase, n) }] : [];
    });
  }

  // The project's own robots: robots/<folder>/robot.yaml, each by its name:
  private ownRobots(): { name: string; dir: string; folder: string }[] {
    const robots = path.join(projectRoot(this.doc.uri.fsPath), "robots");
    let names: string[] = [];
    try {
      names = fs.readdirSync(robots).sort();
    } catch {
      return [];
    }
    return names.flatMap((n) => {
      const dir = path.join(robots, n);
      const name = robotYamlName(dir);
      return name ? [{ name, dir, folder: `robots/${n}` }] : [];
    });
  }

  // By folder, whether each is the shared robot of its name, in words (fw robots diff)
  private async ownRobotStates(own: { dir: string }[]): Promise<Map<string, string>> {
    const run = own.length > 0 ? await this.runFwJson(["robots", "diff", "--json"]) : "";
    return readRobotStates(typeof run === "string" ? "" : run.stdout);
  }

  // fw's answer in JSON, whatever its exit code says; or why there is none
  private async runFwJson(args: string[]): Promise<{ stdout: string } | string> {
    const env = await this.fwEnv();
    if (typeof env === "string") return env;
    const run = await runFw(args, {
      cwd: path.dirname(this.doc.uri.fsPath),
      env,
      signal: new AbortController().signal,
    });
    if (run.kind === "ended" && !run.signal && run.stdout.trim().startsWith("{")) return { stdout: run.stdout };
    return fwRunProblem(args, run) ?? `fw ${args.slice(0, 2).join(" ")} gave no result`;
  }

  // Update the shared robot (to: shared) and Take the shared robot (to: project): fw robots sync of the graph's robot,
  // once the files it writes are agreed to
  private syncing = false;
  async syncRobot(to: "shared" | "project"): Promise<boolean> {
    if (this.syncing) return false;
    this.syncing = true;
    try {
      return await this.sync(to);
    } finally {
      this.syncing = false;
    }
  }

  private async sync(to: "shared" | "project"): Promise<boolean> {
    const toShared = to === "shared";
    const fail = (why: string) => {
      this.post({ type: "editResult", error: `The robot was not copied: ${why}` });
      return false;
    };
    this.post({ type: "editResult", error: null });
    const world = this.lastGraph?.world;
    const info = this.robotInfos.find((r) => r.name === world?.robotName);
    if (!info?.file) return fail("the graph names no folder of its robot");
    // The graph's folder of it, wherever that is; the shared one itself is copied into the project by its name
    const which = info.shared?.state === "shared" ? info.kind : path.dirname(info.file);
    const args = ["robots", "sync", which, toShared ? "--to-shared" : "--from-shared", "--json"];
    const run = async (more: string[]): Promise<RobotsSync | string> => {
      const out = await this.runFwJson([...args, ...more]);
      if (typeof out === "string") return out;
      return readRobotsSync(out.stdout) ?? "fw robots sync gave a result this editor does not know";
    };
    const plan = await run(["--dry-run"]);
    if (typeof plan === "string") return fail(plan);
    if (plan.error) {
      const root = toShared ? await this.runFwJson(["robots", "root", "--json"]) : "";
      const status = typeof root === "string" ? "" : readRobotsRoot(root.stdout)?.status;
      if (status !== "mounted_ro" && status !== "unmounted") return fail(plan.error);
      const update = "Update .devcontainer…";
      if ((await this.warn(plan.error, [update])) === update) await this.migrateRobotsRoot();
      return false;
    }
    if (plan.written.length === 0) {
      this.tell(`${plan.to} already has the files of ${plan.from}`);
      return true;
    }
    const open = vscode.workspace.textDocuments.find(
      (d) => d.isDirty && [plan.from, plan.to].some((f) => isRobotFile(f, d.uri.fsPath)),
    );
    if (open) return fail(`${open.uri.fsPath} has unsaved changes: save it first`);
    if (
      !(await this.confirmFiles(
        syncQuestion(plan, toShared),
        toShared ? "Update the shared robot" : "Take the shared robot",
      ))
    )
      return false;
    if (plan.lost.length > 0 && !(await this.confirmFiles(lostQuestion(plan), "Lose it and copy"))) return false;
    const done = await run(plan.lost.length > 0 ? ["--force"] : []);
    if (typeof done === "string") return fail(done);
    if (done.error) return fail(done.error);
    void this.check();
    this.tell(syncDone(done, toShared));
    return true;
  }

  // The robot's own files and the shared one's, changed by anyone (fw sim, an editor of the URDF): checked again. Saved
  // in VS Code too: its watcher of the workspace misses what is in a folder made a moment ago
  private robotWatchers: vscode.Disposable[] = [];
  private robotWatching = "";
  private robotChanged: ReturnType<typeof setTimeout> | undefined;
  private watchRobot() {
    const info = this.robotInfos.find((r) => r.name === this.lastGraph?.world.robotName);
    const folders = info?.file ? [path.dirname(info.file), info.shared?.folder ?? ""] : [];
    const watch = [...new Set(folders)].filter((f) => f !== "" && fs.existsSync(f));
    if (watch.join("\n") === this.robotWatching) return;
    this.robotWatching = watch.join("\n");
    for (const w of this.robotWatchers.splice(0)) w.dispose();
    const again = (u: vscode.Uri) => {
      if (!watch.some((folder) => isRobotFile(folder, u.fsPath))) return;
      clearTimeout(this.robotChanged); // a clone or a sync writes many at once
      this.robotChanged = setTimeout(() => void this.check(), 300);
    };
    for (const folder of watch) {
      const w = vscode.workspace.createFileSystemWatcher(new vscode.RelativePattern(vscode.Uri.file(folder), "**/*"));
      w.onDidCreate(again);
      w.onDidChange(again);
      w.onDidDelete(again);
      this.robotWatchers.push(w);
    }
    if (watch.length > 0) this.robotWatchers.push(vscode.workspace.onDidSaveTextDocument((d) => again(d.uri)));
  }

  // Older dev container without the fixed /robots mount: the robot node says so, with a one-time warning to update
  // .devcontainer/devcontainer.json and Rebuild Container
  unmountedWarned = false; // public for the tests
  private markUnmounted(graph: GraphView) {
    const w = graph.world!;
    const root = path.resolve(ROBOTS_ROOT);
    const under =
      w.robot !== "" && path.isAbsolute(w.robot) && (path.resolve(w.robot) + path.sep).startsWith(root + path.sep);
    const named = w.robot === "" && graph.edges.some((e) => e.sourcePort === HARDWARE_HANDLE);
    let mounted = true;
    try {
      mounted = fs.statSync(path.resolve(this.robotsRoot)).isDirectory();
    } catch {
      mounted = false;
    }
    w.unmounted = w.inRobots && (under || named) && !mounted ? root : null;
    if (!w.unmounted) {
      this.unmountedWarned = false;
      return;
    }
    if (this.unmountedWarned) return;
    this.unmountedWarned = true;
    const update = "Update .devcontainer…";
    void this.warn(
      `${root} is not mounted in this container, so the robot '${w.robotName ?? w.name ?? "?"}' has no hardware and no ` +
        `resources here. Update .devcontainer/devcontainer.json to mount ~/${HOST_ASSETS_REL}/robots at ${root}, then Rebuild Container.`,
      [update],
    ).then((a) => (a === update ? this.migrateRobotsRoot() : undefined));
  }

  // Add robot… (Change robot… once the graph has one): the one robot the graph runs on, written into robots:.
  // Offered: the project's own robots, the fixed robots root's (managed by fw sim), the running world's, and a robot.yaml
  // from anywhere.
  private choosingRobot = false;
  async addRobot(): Promise<boolean> {
    if (this.subgraphMode) {
      this.tell(SUBGRAPH_NO_ROBOT);
      return false;
    }
    if (this.choosingRobot) return false;
    this.choosingRobot = true;
    try {
      return await this.chooseRobot();
    } finally {
      this.choosingRobot = false;
    }
  }

  private async chooseRobot(): Promise<boolean> {
    const dir = path.dirname(this.doc.uri.fsPath);
    const has = this.lastGraph !== null && !this.lastGraph.world.none;
    // The running world is asked while the list shows: fw sim world waits seconds for an answer
    let live: WorldLive | null = null;
    const asking = this.liveWorld(dir).then((l) => {
      live = l;
      // Counted as fw sim world lists them: a camera's camera_info is a row of its own on the node, not a resource more
      return (l?.instances ?? []).map((i) => ({
        label: `${i.ns} (${i.robot})`,
        description: `in the running world: ${i.resources.filter((r) => r.kind !== "camera_info").length} resources`,
        value: `world:${i.ns}`,
      }));
    });
    const own = this.ownRobots();
    const under = this.robotsUnderRoot();
    const FILE = "\0file";
    const OWN = (r: { folder: string }) => `${r.folder}: this project's`;
    const chosen = await this.pickSoon(
      has ? "The robot this graph runs on, in place of its own" : "The robot this graph runs on",
      [
        ...own.map((r) => ({ label: r.name, description: OWN(r), value: `own:${r.folder}` })),
        ...under.map((r) => ({ label: r.name, description: `${r.graphDir}: shared`, value: `root:${r.name}` })),
        {
          label: "A robot.yaml…",
          description:
            under.length === 0
              ? `pick a local robot.yaml (shared robots under ${ROBOTS_ROOT} are managed in fw sim)`
              : `a robot in a folder outside ${ROBOTS_ROOT}`,
          value: FILE,
        },
      ],
      asking,
      this.ownRobotStates(own).then((states) =>
        own.flatMap((r) => {
          const state = states.get(r.dir);
          return state ? [{ label: r.name, description: `${OWN(r)}, ${state}`, value: `own:${r.folder}` }] : [];
        }),
      ),
    );
    if (chosen === undefined) return false;
    let robot: { kind: string; dir: string | null; instance: string | null; mode: string | null } | null = null;
    if (chosen === FILE) {
      // From the project's robots/, where a project keeps its own, else the graph's folder
      const robots = path.join(projectRoot(this.doc.uri.fsPath), "robots");
      const picked = await this.pickRobot(fs.existsSync(robots) ? robots : dir);
      if (!picked) return false;
      const folder = path.basename(picked) === "robot.yaml" ? path.dirname(picked) : picked;
      const kind = robotYamlName(folder);
      if (!kind) {
        this.post({
          type: "editResult",
          error: `${path.join(folder, "robot.yaml")} has no name: (fw_robot: 1, name: <robot>)`,
        });
        return false;
      }
      const rel = path.relative(dir, folder).split(path.sep).join("/");
      const inRoot = path.isAbsolute(folder) && folder.startsWith(this.robotsRoot + path.sep);
      const graphPath = inRoot
        ? path.posix.join(
            this.robotsRoot === resolveRobotsRootDir() ? ROBOTS_ROOT : this.robotsRoot,
            path.basename(folder),
          )
        : rel || ".";
      robot = { kind, dir: graphPath, instance: null, mode: null };
    } else if (chosen.startsWith("own:")) {
      const r = own.find((x) => `own:${x.folder}` === chosen)!;
      robot = { kind: r.name, dir: path.relative(dir, r.dir).split(path.sep).join("/"), instance: null, mode: null };
    } else if (chosen.startsWith("root:")) {
      const r = under.find((x) => `root:${x.name}` === chosen)!;
      robot = { kind: r.name, dir: r.graphDir, instance: null, mode: null };
    } else {
      const world = live as WorldLive | null; // a world entry is only offered once it answered
      const inst = world!.instances.find((i) => `world:${i.ns}` === chosen)!;
      const underDir = inst.robotDir ? path.join(this.robotsRoot, path.basename(inst.robotDir)) : "";
      const dirHere =
        inst.robotDir &&
        (fs.existsSync(path.join(inst.robotDir, "robot.yaml")) || fs.existsSync(path.join(underDir, "robot.yaml")))
          ? inst.robotDir
          : null;
      const several = world!.instances.filter((i) => i.robot === inst.robot).length > 1;
      robot = {
        kind: inst.robot,
        dir: dirHere,
        instance: several || inst.ns !== inst.robot ? inst.ns : null,
        mode: world!.mode || "realtime",
      };
    }
    const r = robot;
    const done = await this.edit([
      has
        ? { op: "replace_robot", kind: r.kind, path: r.dir, instance: r.instance }
        : {
            op: "add_robot",
            name: r.instance ?? r.kind,
            kind: r.kind,
            path: r.dir,
            instance: r.instance,
            sim_mode: r.mode,
          },
    ]);
    if (done && chosen.startsWith("world:")) this.setTarget("sim");
    return Boolean(done);
  }

  // The running world, if one answers (fw sim world): its robots for Add robot…
  private async liveWorld(dir: string): Promise<WorldLive | null> {
    const env = await this.fwEnv();
    if (typeof env === "string") return null;
    const run = await runFw(["sim", "world", "--json", "--timeout", "3"], {
      cwd: dir,
      env,
      signal: new AbortController().signal,
      timeoutMs: 20_000,
    });
    const live = run.kind === "ended" && run.stdout.trim().startsWith("{") ? readWorldProbe(run.stdout) : null;
    return live && typeof live !== "string" && live.found ? live : null;
  }

  // Update .devcontainer…: fw robots migrate, then propose Rebuild Container so /robots is mounted
  private migratingRoot = false;
  async migrateRobotsRoot() {
    if (this.migratingRoot) return;
    this.migratingRoot = true;
    try {
      const out = await this.runFwHere(["robots", "migrate"], "The devcontainer was not updated");
      if (out === null) return;
      const rebuild = "Rebuild Container";
      // Every line: after "updated …" migrate may add notes (a host folder no longer mounted, a kept initializeCommand)
      const said = out
        .trim()
        .split(/\r?\n/)
        .map((l) => l.replace(/^fw robots migrate: /, ""))
        .join(" ");
      if ((await this.confirmBuild(`fw robots migrate: ${said}`, [rebuild])) === rebuild) {
        try {
          await this.runCommand("remote-containers.rebuildContainer");
        } catch (e) {
          this.tell(`Rebuild the container yourself (Dev Containers: Rebuild Container): ${(e as Error).message}`);
        }
      }
    } finally {
      this.migratingRoot = false;
    }
  }

  // The robot a world instance is, as the graph's robots: entry: named as the instance, its folder when this side has
  // it too (the robots root), null when the graph has a robot already
  private robotFromWorld(ns: string): { name: string; kind: string; dir: string | null } | null {
    if (/^\s*robots\s*:/m.test(this.viewText())) return null;
    const live = this.worldLive.live;
    const inst = live?.instances.find((i) => i.ns === ns);
    if (!inst) return null;
    const dir = inst.robotDir && fs.existsSync(path.join(inst.robotDir, "robot.yaml")) ? inst.robotDir : null;
    return { name: inst.ns, kind: inst.robot, dir };
  }

  // A block only in the world, from one of the robot's resources (ground truth, say): one output bound to it
  // A binding refused for a missing TypeAdapter:
  // uses `fw spec show` + `fw spec apply --edits --json --stdin-files` and applies the cross-file edits
  // (`types/<snake>_ros.hpp`, type header, `CMakeLists.txt`, `package.xml`) via ONE atomic `WorkspaceEdit`.
  // Falls back to `fw scaffold --kind adapter` only if `fw spec show` cannot read the type's header.
  async writeAdapter(portType: string, msg: string) {
    this.post({ type: "editResult", error: null });
    const fail = (why: string) => {
      this.post({ type: "editResult", error: `The TypeAdapter was not written: ${why}` });
    };
    const root = projectRoot(this.doc.uri.fsPath);
    const env = await this.fwEnv();
    if (typeof env === "string") return fail(env);

    const pkg = readPackageName(root);
    const targetId = !portType.includes("/") && !portType.includes("::") && pkg ? `${pkg}/${portType}` : portType;
    const snap0 = snapshotOpenProjectDocs(root);
    const ac = new AbortController();
    const typesRes = await this.editor.specClient.types(root, env, snap0.unsaved, ac.signal);
    const row = typesRes.ok
      ? typesRes.data.types.find((r) => r.id === targetId || r.cpp === portType || r.cpp === `::${portType}`)
      : undefined;

    if (row && row.source === "package" && row.header && row.cpp) {
      const typeName = row.cpp.split("::").pop() ?? "";
      const target = `${row.header}#${typeName}`;
      const showRes = await this.editor.specClient.show(root, env, target, snap0.unsaved, ac.signal);
      const item = showRes.ok ? showRes.data.items[0] : undefined;
      if (item && item.readable && item.spec && item.spec.kind === "type") {
        for (let attempt = 0; attempt < 2; attempt++) {
          const snap = attempt === 0 ? snap0 : snapshotOpenProjectDocs(root);
          const updatedSpec: Record<string, unknown> = {
            ...item.spec,
            wire: { id: msg },
            adapter: true,
          };
          const applyRes = await this.editor.specClient.apply(
            root,
            env,
            target,
            updatedSpec,
            [],
            snap.unsaved,
            new AbortController().signal,
          );
          if (!applyRes.ok) return fail(applyRes.error);
          const applied = await applySpecPlan(root, applyRes.data, snap.versions, snap.dirtyBefore);
          if (!applied.ok) {
            if (applied.stale && attempt === 0) continue;
            return fail(applied.error);
          }
          this.editor.specClient.invalidateTypes();
          this.editor.library?.refresh();
          const createdRel = applied.created[0];
          if (createdRel && isUnderProjectRoot(root, createdRel)) {
            await this.openFile(path.resolve(root, createdRel));
          } else if (isUnderProjectRoot(root, row.header)) {
            await this.openFile(path.resolve(root, row.header));
          }
          const registered = applied.edited.includes(row.header)
            ? ` (${row.header} includes it and registers ${portType} with ${msg})`
            : "";
          const added = applyRes.data.added;
          this.tell(
            `Fill in its two conversions${registered}.` +
              (added.length > 0 ? ` ${added.join("; ")}.` : "") +
              ` Build, then draw the binding again: ${portType} crosses as ${msg} then.`,
          );
          return;
        }
      }
    }

    // Fallback for hand-written headers (e.g. structs with methods) where `fw spec show` is read-only
    const out = await this.runFwHere(
      ["scaffold", portType, "--kind", "adapter", "--to", msg],
      "The TypeAdapter was not written",
    );
    const file = out?.match(/^fw scaffold: wrote (.+)$/m)?.[1];
    if (!file) return;
    const registered = out!.match(/^fw scaffold: (.+?) includes it now/m)?.[1];
    const header = out!.match(/^fw scaffold: by hand, in (.+?): /m)?.[1];
    const lines = [...out!.matchAll(/^ {4}(.+)$/gm)].map((x) => x[1]);
    if (header) await this.openFile(path.join(root, header));
    await this.openFile(file);
    const added = scaffoldAdded(out!);
    const where = header
      ? `; in ${header}, before its FW_REGISTER_TYPE (after the namespace closes): ${lines.join("  and  ")}`
      : registered
        ? ` (${registered} includes it and registers ${portType} with ${msg})`
        : "";
    this.tell(
      `Fill in its two conversions${where}.` +
        (added.length > 0 ? ` ${added.join("; ")}.` : "") +
        ` Build, then draw the binding again: ${portType} crosses as ${msg} then.`,
    );
  }

  // The name of an output bound to a resource of the world: the user's (what taps and lines name), the resource's the
  // default
  private async askSimOutput(resource: string, taken: Set<string>): Promise<string | undefined> {
    const last = resource.split("/").pop() ?? resource;
    const fits = (v: string) => /^[A-Za-z_][A-Za-z0-9_]*$/.test(v);
    const own = fits(last) ? last : `r_${last.replace(/[^A-Za-z0-9_]/g, "_")}`;
    const suggested = taken.has(own) ? freshName(own, taken) : own;
    const name = await this.ask(
      `The name of the block's output bound to ${resource}`,
      suggested,
      (v) =>
        !fits(v.trim())
          ? "letters, digits and _, not starting with a digit"
          : taken.has(v.trim())
            ? `the block has an output '${v.trim()}' already`
            : null,
      suggested,
    );
    return name?.trim();
  }

  private async newSimOutput(block: string, resource: string) {
    const b = this.lastGraph?.blocks.find((x) => x.id === block);
    if (!b) return;
    const port = await this.askSimOutput(resource, new Set(Object.keys(b.sim)));
    if (port) await this.edit([{ op: "bind_sim", block, port, resource }]);
  }

  private async newSimBlock(resource: string, at: { x: number; y: number; box: string | null }) {
    let box = at.box;
    if (box === null) {
      const boxes = boxNames(this.viewText());
      if (boxes.length === 0)
        return this.post({ type: "editResult", error: "The graph has no box to put the block in: make one first" });
      const chosen = boxes.length === 1 ? boxes[0] : await this.pickBox(boxFor(`the block of ${resource}`), boxes);
      if (chosen === undefined || chosen === NEW_ONE) return;
      box = chosen;
    }
    const last = resource.split("/").pop() ?? resource;
    const port = await this.askSimOutput(resource, new Set()); // its ports are its bindings
    if (!port) return;
    const inBox = box;
    // From the running world, into a graph with no robots: yet: the robot comes along
    const live = this.worldLive.live;
    const robot = live?.found ? this.robotFromWorld(live.instance) : null;
    const along: GraphOperation[] = robot
      ? [{ op: "add_robot", name: robot.name, kind: robot.kind, path: robot.dir, instance: live!.instance }]
      : [];
    await this.addNew(
      (taken) => freshName(last, taken),
      at,
      (name) => [{ op: "add_sim_block", box: inBox, name, port, resource }, ...along],
    );
  }

  // Something new, named when its turn comes: of several asked for at once, each sees the ones before. Its name can be
  // typed over at once
  private async addNew(
    nameFrom: (taken: Set<string>) => string,
    at: { x: number; y: number },
    add: (name: string) => GraphOperation[],
    played = false,
  ) {
    let name = "";
    const change = () => {
      const now = nameFrom(declaredNames(this.viewText()));
      if (name && name !== now) this.unplace(name); // the text changed since it was chosen
      name = now;
      this.placeNew(name, at.x, at.y);
      return add(name);
    };
    if (await (played ? this.editPlayed(change) : this.edit(change))) this.post({ type: "renameNow", node: name });
  }

  // What to run fw with, or why it cannot run
  private fwEnv(): Promise<NodeJS.ProcessEnv | string> {
    return this.editor.fwEnv(this.doc.uri);
  }

  // fw itself, from the graph's folder; what it printed, or why not. An error of its own is all its "error:" lines.
  private async runFwHere(args: string[], failing: string): Promise<string | null> {
    this.post({ type: "editResult", error: null });
    const fail = (why: string) => {
      this.post({ type: "editResult", error: `${failing}: ${why}` });
      return null;
    };
    const env = await this.fwEnv();
    if (typeof env === "string") return fail(env);
    const run = await runFw(args, {
      cwd: path.dirname(this.doc.uri.fsPath),
      env,
      signal: new AbortController().signal,
    });
    const why = fwRunProblem(args, run);
    if (why !== null || run.kind !== "ended") return fail(why ?? "");
    return run.stdout;
  }

  // ---- Export, replace, scaffold ----

  async exportLaunch() {
    if (this.doc.isDirty) {
      if (!(await this.confirmSave("Save and export")) || !(await this.doc.save())) return;
    }
    const out = await this.runFwHere(["launch", "--no-run", this.doc.uri.fsPath], "The launch file was not written");
    if (out !== null) this.tell(lastLine(out));
  }

  async replaceNode(node: string) {
    const graph = this.lastGraph;
    if (!this.manifest)
      return this.post({
        type: "editResult",
        error: `There is nothing to replace it with: ${this.manifestFailure ?? "fw manifest has not run"}`,
      });
    if (!graph) return;
    const manifest = this.manifest;
    const trees = await this.treeCandidates();
    if (typeof trees === "string")
      return this.post({ type: "editResult", error: `The tree files were not read: ${trees}` });
    const chosen = await this.pickBlock(`Replace ${node}`, replaceCandidates(graph, manifest, node, trees));
    if (chosen && chosen.why === null)
      await this.edit([{ op: "replace_block", block: node, kind: chosen.key, type: chosen.name }]);
  }

  // Every tree file's interface, from fw check --tree with the unsaved text of the open ones; or why not
  private async treeCandidates(): Promise<TreeCandidate[] | string> {
    if (this.treeFiles.length === 0) return [];
    const env = await this.fwEnv();
    if (typeof env === "string") return env;
    const unsaved: Record<string, string> = {};
    for (const t of this.editor.openTrees(this.doc.uri.fsPath)) unsaved[treeRelative(t.uri.fsPath)!] = t.getText();
    const graphs = path.join(projectRoot(this.doc.uri.fsPath), "graphs");
    const signal = new AbortController().signal;
    const one = async (rel: string): Promise<TreeCandidate> => {
      const outcome = await runTreeCheck(path.join(graphs, rel), unsaved, env, signal);
      if (outcome.diagnostics === null) return { path: rel, info: null, failure: outcome.failure };
      const info = outcome.trees.find((t) => t.path === rel) ?? null;
      const error = outcome.diagnostics.find((d) => d.severity === "error" && (d.file ?? "") === rel)?.message;
      return { path: rel, info, failure: info ? null : (error ?? "it did not parse") };
    };
    const out: TreeCandidate[] = [];
    for (let i = 0; i < this.treeFiles.length; i += TREE_CHECKS_AT_ONCE)
      out.push(...(await Promise.all(this.treeFiles.slice(i, i + TREE_CHECKS_AT_ONCE).map(one))));
    return out;
  }

  private wireSpecSession(session: SpecEditorSession): SpecEditorSession {
    session.confirmBuild = (m, actions) => this.confirmBuild(m, actions);
    session.build = (r, w, env, signal) => this.build(r, w, env, signal);
    session.tell = (m) => this.tell(m);
    session.openFile = async (f, line) => {
      await this.openFile(f, line);
    };
    return session;
  }

  // From what is around it: opens the Symbol Editor prefilled with wired ports and device: true.
  async scaffoldNode(node: string) {
    const block = this.lastGraph?.blocks.find((b) => b.id === node);
    if (!block) return;
    if (!["algorithm", "driver", "device"].includes(block.kind))
      return this.post({
        type: "editResult",
        error: `'${node}' is a ${block.kind || "block of no kind"}: only an algorithm, a driver or a device has a source file of its own`,
      });
    const root = projectRoot(this.doc.uri.fsPath);
    const initialSpec = scaffoldSpec(this.lastGraph!, block);
    const specSession = this.editor.specEditor?.openNewBlock(root, {
      initialKind: block.kind as GraphKind,
      initialSpec,
      title: `Create ${block.type}`,
      viewColumn: this.besideColumn(),
      firstEnv: () => this.firstBuildEnv(),
      onError: (error) => this.post({ type: "editResult", error }),
      onBuilt: async () => {
        void this.loadProject();
      },
    });
    if (specSession) this.wireSpecSession(specSession);
  }

  // Canvas context menu `Edit block…`: opens the Block Editor in edit mode for project blocks,
  // or read-only manifest view for external / built-in / unreadable blocks.
  async editNode(node: string) {
    const block = this.lastGraph?.blocks.find((b) => b.id === node);
    if (!block || !block.type || block.kind === "tree") return;
    const root = projectRoot(this.doc.uri.fsPath);
    const specEditor = this.editor.specEditor;
    if (!specEditor) return;

    const mblock = this.manifest?.blocks.get(block.type);
    const srcFile = mblock?.source?.file;
    if (srcFile) {
      const rel = path.isAbsolute(srcFile) ? path.relative(root, srcFile).split(path.sep).join("/") : srcFile;
      if (isUnderProjectRoot(root, rel)) {
        const s = specEditor.openEditTarget(root, `${rel}#${block.type}`, {
          fallbackManifest: mblock,
          viewColumn: this.besideColumn(),
          firstEnv: () => this.firstBuildEnv(),
          onError: (error) => this.post({ type: "editResult", error }),
          onBuilt: async () => {
            void this.loadProject();
          },
        });
        this.wireSpecSession(s);
        return;
      }
      // External or built-in package block -> read-only manifest view
      const pkgLabel = mblock.package ? `package '${mblock.package}'` : "external package";
      const s = specEditor.openReadOnlyManifest(
        root,
        mblock,
        `Block '${block.type}' belongs to ${pkgLabel} outside this project (read-only).`,
        {
          viewColumn: this.besideColumn(),
          externalSource: { file: srcFile, line: mblock.source?.line ?? 1 },
        },
      );
      this.wireSpecSession(s);
      return;
    }

    // Fallback when manifest has no source (e.g. not built yet): locate via `fw spec list`
    let setup = this.editor.setupScript(this.doc.uri);
    if (!setup) {
      const localSetup = path.join(root, "install", "setup.bash");
      if (fs.existsSync(localSetup)) setup = localSetup;
    }
    const envRes = setup ? await this.editor.env.get(setup) : { env: process.env };
    const env = envRes.env ?? process.env;
    const snap = snapshotOpenProjectDocs(root);
    const listed = await this.editor.specClient.list(root, env, snap.unsaved, new AbortController().signal);
    const hit = listed.ok
      ? listed.data.items.find((it) => it.name === block.type && isUnderProjectRoot(root, it.file))
      : undefined;
    if (hit) {
      const s = specEditor.openEditTarget(root, `${hit.file}#${hit.name}`, {
        fallbackManifest: mblock,
        viewColumn: this.besideColumn(),
        firstEnv: () => this.firstBuildEnv(),
        onError: (error) => this.post({ type: "editResult", error }),
        onBuilt: async () => {
          void this.loadProject();
        },
      });
      this.wireSpecSession(s);
      return;
    }
    if (mblock) {
      const s = specEditor.openReadOnlyManifest(
        root,
        mblock,
        `Source file for '${block.type}' was not found in this project (read-only manifest view).`,
        { viewColumn: this.besideColumn() },
      );
      this.wireSpecSession(s);
      return;
    }
    this.post({ type: "editResult", error: `Cannot locate source or manifest entry for '${block.type}'.` });
  }

  // Tree and from-the-world stay on the canvas; C++ blocks open the Symbol Editor and structs open the Type Editor.
  // Blocks are placed on the canvas only after building.
  private async newBlock(at: { x: number; y: number; box: string | null } | null) {
    // A block only in the world (targets: [sim]), from one of the world's sensors or truth links. Every
    // graph offers it: one with no robot yet picks it first, and goes on with what fw check reads of its robot.yaml.
    // A sub-graph does not: it has no robot, and its instance's sim: binds its ports.
    const kind = await this.pickKind(this.subgraphMode ? [] : [FROM_WORLD]);
    if (!kind) return;
    if (kind === FROM_WORLD) {
      // Waited for from the edit on: a check that was running before it ends on the old text, and does not count
      if (this.lastGraph?.world.none) {
        if (!(await this.addRobot())) return;
        await this.nextCheck();
      }
      const sensors = (this.worldNow()?.resources ?? []).filter((r) => !r.actuator);
      if (sensors.length === 0)
        return this.post({
          type: "editResult",
          error: "The robot's sensors are not known: fw check has not read its robot.yaml (see Problems)",
        });
      const resource = await this.pick(
        "The world's resource it sends (a block only in the simulated world)",
        sensors.map((r) => ({ value: r.name, label: r.name, description: `${r.kind} · ${r.type}` })),
      );
      if (resource) await this.newSimBlock(resource, at ?? { x: 0, y: 0, box: null });
      return;
    }
    if (kind === "tree") return this.newTree();
    if (!isBlockKind(kind)) return this.newStruct(kind as SpecKind);
    const root = projectRoot(this.doc.uri.fsPath);
    const specSession = this.editor.specEditor?.openNewBlock(root, {
      initialKind: kind,
      viewColumn: this.besideColumn(),
      firstEnv: () => this.firstBuildEnv(),
      onError: (error) => this.post({ type: "editResult", error }),
      onBuilt: async (spec) => {
        const name = typeof spec.name === "string" ? spec.name : "";
        if (!name) return;
        void this.loadProject();
        await waitFor(() => this.manifest?.blocks.has(name) ?? false);
        if (!this.manifest?.blocks.has(name))
          return this.tell(`${name}'s package is built, but its manifest has no ${name}: see Output (fw build).`);
        const item = this.manifest.palette.find((i) => i.name === name && i.key !== "resource");
        if (item) {
          if (at) await this.addFromPalette(item, at.box, at.x, at.y);
        } else if (spec.prefix)
          this.tell(`${name} is built: an edge from or to ${String(spec.prefix)}://<file> uses it.`);
        else this.tell(`${name} is built: it goes in behavior trees, from their palette.`);
      },
    });
    if (specSession) this.wireSpecSession(specSession);
  }

  // Opens the Type Editor, for hardware with the robot.yaml's entries to pick from
  private async newStruct(kind: SpecKind) {
    const root = projectRoot(this.doc.uri.fsPath);
    const world = this.lastGraph?.world;
    const robotHardware: RobotHardwareCandidate[] | undefined =
      kind === "hardware" && world?.hardware
        ? world.hardware.map((e) => ({
            key: e.name,
            value: e.value,
            unit: e.unit || undefined,
            isList: e.value.trim().startsWith("["),
          }))
        : undefined;
    const title = kind === "params" ? "New Parameters" : kind === "hardware" ? "New Hardware" : "New Type";
    const specSession = this.editor.specEditor?.openNewType(root, {
      initialKind: kind,
      title,
      viewColumn: this.besideColumn(),
      robotHardware,
      firstEnv: () => this.firstBuildEnv(),
      onError: (error) => this.post({ type: "editResult", error }),
      onCreated: async (spec) => {
        const pkg = readPackageName(root);
        const ref = createdTypeRef(spec, pkg);
        const id = ref?.id ?? ref?.cpp ?? String(spec.name ?? "");
        const uses: Record<string, string> = {
          hardware: `: a port's type menu has it, and an input of it takes robot://${world?.robotName ?? "<robot>"}/hardware`,
          service: ": the menu of a call's or a serve's service has it",
          file_validator: ": a file resource names it, as validate:",
        };
        this.tell(`${id} is written${uses[String(spec.kind ?? kind)] ?? ": a port's type menu has it"}.`);
      },
    });
    if (specSession) this.wireSpecSession(specSession);
  }

  // What runs, in the fw viewer: its trees and taps as they come. The viewer is another extension, and may not be there.
  runCommand = (command: string, ...args: unknown[]): Thenable<unknown> =>
    vscode.commands.executeCommand(command, ...args);
  async openLive() {
    try {
      await this.runCommand("fw.viewer.openLive", realPath(this.doc.uri.fsPath));
      this.post({ type: "editResult", error: null });
    } catch (e) {
      this.post({
        type: "editResult",
        error: `The live window did not open: is the fw viewer installed? (${(e as Error).message})`,
      });
    }
  }

  // A project never built has no install/setup.bash to start from: the window's ROS
  private async firstBuildEnv(): Promise<NodeJS.ProcessEnv | string> {
    const script = this.editor.rosSetupScript();
    if (script === null)
      return "the project was never built, and this window has no ROS_DISTRO to find ROS by: run colcon build once in a terminal where ROS is sourced";
    const env = await this.editor.env.get(script);
    return env.env ?? `the project was never built, and ${env.failure}`;
  }

  private buildSteps(): BuildSteps {
    return {
      root: projectRoot(this.doc.uri.fsPath),
      setupScript: this.editor.setupScript(this.doc.uri),
      env: () => this.fwEnv(),
      firstEnv: () => this.firstBuildEnv(),
      output: this.editor.buildOutput,
      confirmBuild: (m, actions) => this.confirmBuild(m, actions),
      build: (r, w, env, signal) => this.build(r, w, env, signal),
      tell: (m) => this.tell(m),
      openFile: (f) => this.openFile(f),
      fail: (error) => this.post({ type: "editResult", error }),
    };
  }

  // The toolbar's Build: this project's package, after its C++ changed. One at a time; the palette and the ports follow
  // the manifest it leaves, as after any build.
  private building = false;
  async buildNow(): Promise<boolean> {
    if (this.building) return false;
    this.building = true;
    this.post({ type: "editResult", error: null });
    try {
      const built = await buildProject(this.buildSteps());
      // A first build is what fw sim world needs: the world node says the world now, not the build's lack of it
      if (built && this.target === "sim") void this.probeWorld(true);
      return built;
    } finally {
      this.building = false;
    }
  }

  // A behavior block's tree: an empty file under graphs/trees/, opened in the tree editor to be filled in
  private async newTree() {
    const name = (await this.ask("The new tree's name: its file is graphs/trees/<name>.tree.yaml", "my_tree"))?.trim();
    if (!name) return;
    if (!/^[A-Za-z0-9_][A-Za-z0-9_-]*$/.test(name))
      return this.post({
        type: "editResult",
        error: `'${name}' cannot be a tree file's name: letters, digits, _ and -`,
      });
    const file = path.join(projectRoot(this.doc.uri.fsPath), "graphs", "trees", name + TREE_SUFFIX);
    // Its root comes from the palette
    const why = await this.editor.newFile(["tree", "new", file], file);
    if (why !== null) return this.post({ type: "editResult", error: `The tree was not made: ${why}` });
    this.post({ type: "editResult", error: null });
    await vscode.commands.executeCommand("vscode.openWith", vscode.Uri.file(file), TREE_VIEW_TYPE);
  }

  private paletteMessage(): ToWebview {
    const root = projectRoot(this.doc.uri.fsPath);
    // A sub-graph cannot place itself
    const own = this.subgraphMode
      ? path.relative(path.join(root, "graphs"), this.doc.uri.fsPath).split(path.sep).join("/")
      : null;
    const subgraphs = subgraphPaletteItems(
      listSubgraphRefs(path.join(root, "graphs"), this.prefixes, readPackageName(root)).filter((r) => r.ref !== own),
    );
    // Nor can it hold a ROS boundary: its topics are the graph's (fw check refuses one)
    const ownItems = (this.manifest?.palette ?? []).filter((i) => !(this.subgraphMode && i.key === "ros"));
    // Before the first build fw manifest cannot run: the palette says so, not nothing
    const hint =
      this.projectLoaded && this.manifest === null && this.manifestFailure === null
        ? "No blocks yet: the palette lists the project's blocks once it is built."
        : null;
    return {
      type: "palette",
      items: [
        ...ownItems,
        ...treePaletteItems([...this.treeFiles, ...listInstalledTrees(this.prefixes, readPackageName(root))]),
        ...subgraphs,
      ],
      failure: this.manifestFailure,
      hint,
    };
  }
  private projectLoaded = false; // loadProject has ended once: no manifest then is not "not read yet"

  private async newBox() {
    const name = (await this.ask("The name of the new box", "sensing"))?.trim();
    if (name) await this.edit([{ op: "add_box", name }]);
  }

  // Dropped in a box, it goes there. Outside of them nothing says which, so it is a new box: main if it is the first,
  // otherwise whatever it is called
  async addFromPalette(item: PaletteItem, dropped: string | null, x: number, y: number) {
    if (this.subgraphMode && item.key === "ros") return this.tell(SUBGRAPH_NO_ROS);
    let box = dropped;
    let newBox = box === null;
    if (box === null) {
      await this.edited(); // the one dropped before may have made the first box
      const boxes = boxNames(this.viewText());
      const chosen = boxes.length === 0 ? "main" : await this.pickBox(boxFor(item.name), boxes);
      if (chosen === undefined) return;
      box =
        chosen === NEW_ONE
          ? ((await this.ask(`The name of a new box to put ${item.name} in`, "sensing"))?.trim() ?? "")
          : chosen;
      if (!box) return;
      newBox = boxes.length === 0 || chosen === NEW_ONE;
    }
    const inBox = box;
    const nameFrom = (taken: Set<string>) =>
      item.key === "tree"
        ? (treeBlockName(item.name, taken) ?? freshName(path.posix.basename(item.name, ".tree.yaml"), taken))
        : item.key === "subgraph"
          ? subgraphInstanceName(item.name, taken) // drive_loop, drive_loop_2, ...
          : freshName(item.name, taken);
    if (item.key !== "resource") {
      const bind =
        item.key === "ros" || item.key === "driver"
          ? await this.askRosBinding(item.name, nameFrom(declaredNames(this.viewText())))
          : null;
      if (bind === undefined) return;
      const binding = bind && {
        files: bind.files,
        topics: Object.fromEntries(bind.topics),
        service: bind.service?.name,
        timeout: bind.service?.timeout || undefined,
      };
      const kind = item.key;
      const add = (name: string): GraphOperation[] => [
        { op: "add_block", box: inBox, name, kind, type: item.name, new_box: newBox, ...binding },
      ];
      return this.addNew(nameFrom, { x, y }, add, !!bind?.files);
    }
    let what: { type: string } | { plugin: string } = { type: item.name };
    if (item.name === FILE_RESOURCE) {
      // a file is declared by where it is
      const uri = await this.ask("The file this resource opens", "data://maps/site.db");
      if (!uri) return;
      what = { plugin: uri.trim() };
    }
    const add = (name: string): GraphOperation[] => [
      { op: "add_resource", box: inBox, name, ...what, new_box: newBox },
    ];
    return this.addNew(nameFrom, { x, y }, add);
  }

  // A ROS boundary block is nothing until it is bound: asked as it is dropped, like a file resource's URI, so that it
  // is not an error from the start. A topic starts as /<port>, which is the caller's to accept; undefined is a cancel.
  private async askRosBinding(type: string, name: string): Promise<RosBinding | undefined> {
    const block = this.manifest?.blocks.get(type);
    const needs = rosNeeds(block);
    if (needs.file) return this.askPlayed(name, block!, { topics: new Map(), service: null, files: [] }, null);
    const bind: RosBinding = { topics: [], service: null };
    if (needs.service) {
      const service = (await this.ask(`The ROS service of ${name}`, "/nav/reset", rosNameProblem, `/${name}`))?.trim();
      if (!service || rosNameProblem(service)) return undefined;
      bind.service = { name: service, timeout: null };
      if (needs.service === "in") {
        // the framework chooses no timeout for external clients
        const timeout = (
          await this.ask(`How long a call of ${service} may take (service.timeout)`, "2s", periodProblem)
        )?.trim();
        if (!timeout || periodProblem(timeout)) return undefined;
        bind.service.timeout = timeout;
      }
    }
    for (const port of needs.topics) {
      const topic = (await this.ask(`The ROS topic of ${name}.${port}`, "/scan", rosNameProblem, `/${port}`))?.trim();
      if (!topic || rosNameProblem(topic)) return undefined;
      bind.topics.push([port, topic]);
    }
    return bind;
  }

  // What an mcap driver plays: the recording, unless it has one, then for each output a topic of it that carries the
  // output's type. The only one is taken without asking, and what it has stays where the recording has it. With one
  // named (the details' Change…), the recording and what no longer fits it, or that output's topic. undefined: a cancel.
  private async askPlayed(
    name: string,
    block: ManifestBlock,
    now: RosBound,
    only: RosKey | null,
  ): Promise<RosBinding | undefined> {
    const asksFile = only ? only.map === "file" : now.files.length === 0;
    const files = asksFile ? await this.askRecording(name, now.files) : now.files;
    if (files === undefined) return undefined;
    const root = projectRoot(this.doc.uri.fsPath);
    const listed =
      files.length > 0
        ? await this.runFwHere(
            ["rec", "topics", ...files.map((f) => bagFile(root, f)), "--json"],
            "The recording's topics were not read, so their names are typed",
          )
        : null;
    const recorded = listed === null ? null : readTopics(listed);
    const topics: [string, string][] = [];
    const without: string[] = [];
    const asked = only?.map === "topics" ? only.key : null;
    for (const port of block.outputs) {
      if (asked !== null && asked !== port.name) continue;
      const wire = this.manifest?.wires?.get(port.type) ?? port.type;
      const fits = recorded && playable(recorded, wire);
      if (fits?.length === 0) {
        without.push(`${name}.${port.name} (${wire})`);
        continue;
      }
      const has = now.topics.get(port.name);
      const stays = has !== undefined && (!fits || fits.some((t) => t.topic === has));
      if (asked === null && (stays || files.length === 0)) continue;
      const topic =
        asked === null && fits?.length === 1
          ? fits[0]!.topic
          : await this.askTopic(`${name}.${port.name}`, port.name, fits, has);
      if (topic === undefined) return undefined;
      topics.push([port.name, topic]);
    }
    if (without.length > 0) this.tell(`Nothing in ${files.join(", ")} can be played by ${without.join(", ")}`);
    return { topics, service: null, files: asksFile ? files : undefined };
  }

  // One of the project's recordings, or several, as the URIs a graph names them by; one outside bags/ is copied into it
  private async askRecording(name: string, now: string[]): Promise<string[] | undefined> {
    const root = projectRoot(this.doc.uri.fsPath);
    const { bags, runs } = listRecordings(root);
    const row = (r: Recording, from: string, more = ""): Choice<string> => ({
      value: r.file,
      label: path.relative(from, r.file),
      description: [sizeText(r.size), new Date(r.time).toLocaleString(), more].filter(Boolean).join(" · "),
    });
    const rows = [
      ...bags.map((r) => row(r, path.join(root, "bags"), now.includes(bagUri(root, r.file) ?? "") ? "played now" : "")),
      ...runs.map((r) => row(r, root, "copied into bags/")),
    ];
    const title = `The recording ${name} plays`;
    const chosen = await this.pick(title, [
      ...rows,
      { value: BROWSE, label: "Browse…", description: "an .mcap file from elsewhere, copied into bags/" },
      ...(rows.length > 1 ? [{ value: SEVERAL, label: "Several files…", description: "played as one, by time" }] : []),
      ...(now.length === 0 ? [{ value: LATER, label: "Not yet", description: "chosen later, in its details" }] : []),
    ]);
    if (chosen === LATER) return [];
    const files =
      chosen === undefined
        ? undefined
        : chosen === BROWSE
          ? await this.pickRecordingFiles(root)
          : chosen === SEVERAL
            ? await this.pickMany(title, rows)
            : [chosen];
    if (!files || files.length === 0) return undefined;
    const out: string[] = [];
    for (const file of files) {
      try {
        out.push(bagUri(root, file) ?? bagUri(root, await this.copyRecording(root, file))!);
      } catch (e) {
        this.post({ type: "editResult", error: `${file} was not copied into bags/: ${(e as Error).message}` });
        return undefined;
      }
    }
    return out;
  }

  private copyRecording(root: string, file: string): Thenable<string> {
    return vscode.window.withProgress(
      { location: vscode.ProgressLocation.Notification, title: `Copying ${path.basename(file)} into bags/` },
      () => copyToBags(root, file),
    );
  }

  // recorded: what the output can play; null: not known, so its name is typed, as it is for one not in the list
  private async askTopic(output: string, port: string, recorded: RecordedTopic[] | null, now: string | undefined) {
    const title = `The recorded topic ${output} plays`;
    if (recorded) {
      const chosen = await this.pick(title, [
        ...recorded.map((t) => ({
          value: t.topic,
          label: t.topic,
          description: `${t.messages} messages${t.envelope ? " in fw envelopes" : ""}${t.topic === now ? " · played now" : ""}`,
        })),
        { value: NEW_ONE, label: "Type a name…" },
      ]);
      if (chosen !== NEW_ONE) return chosen;
    }
    const topic = (await this.ask(title, "/scan", rosNameProblem, now ?? `/${port}`))?.trim();
    return topic && !rosNameProblem(topic) ? topic : undefined;
  }

  // What a ROS boundary block or an mcap driver placed in the graph must still be given: its code may have changed since
  // it was dropped
  private rosMissing(node: string): RosKey[] {
    const block = this.lastGraph?.blocks.find((b) => b.id === node);
    const bound = rosBoundOf(this.viewText(), node);
    if ((block?.kind !== "ros" && block?.kind !== "driver") || !bound) return [];
    const needs = rosNeeds(this.manifest?.blocks.get(block.type));
    const out: RosKey[] = [];
    if (needs.file && bound.files.length === 0) out.push({ map: "file", key: "file" });
    if (needs.service && !bound.service?.name) out.push({ map: "service", key: "name" });
    if (needs.service === "in" && !bound.service?.timeout) out.push({ map: "service", key: "timeout" });
    for (const port of needs.topics) if (!bound.topics.has(port)) out.push({ map: "topics", key: port });
    return out;
  }

  // Asks for what is not bound yet; with all of it bound, for the one to change; with one named (the details' Change…),
  // for that one. One edit, so one undo takes it back.
  async bindRos(node: string, only: RosKey | null = null) {
    const block = this.lastGraph?.blocks.find((b) => b.id === node);
    if (block?.kind !== "ros" && block?.kind !== "driver")
      return this.post({ type: "editResult", error: `'${node}' is neither a ROS boundary block nor an mcap driver` });
    if (!this.manifest)
      return this.post({
        type: "editResult",
        error: `What it needs is not known: ${this.manifestFailure ?? "fw manifest has not run"}`,
      });
    const bound = rosBoundOf(this.viewText(), node);
    if (!bound) return this.post({ type: "editResult", error: `'${node}' was not found in the file` });
    const type = this.manifest.blocks.get(block.type);
    let keys: RosKey[] = only ? [{ map: only.map, key: only.key }] : this.rosMissing(node);
    const missing = !only && keys.length > 0;
    if (keys.length === 0) {
      const needs = rosNeeds(type);
      const all: RosKey[] = [
        ...(needs.file ? [{ map: "file", key: "file" } as RosKey] : []),
        ...(needs.service ? [{ map: "service", key: "name" } as RosKey] : []),
        ...(needs.service === "in" ? [{ map: "service", key: "timeout" } as RosKey] : []),
        ...needs.topics.map((port): RosKey => ({ map: "topics", key: port })),
      ];
      if (all.length === 0) return this.tell(`${node} has nothing to bind: its code gives every topic`);
      const chosen = await vscode.window.showQuickPick(
        all.map((k) => ({
          label: k.map === "service" ? `service.${k.key}` : k.map === "file" ? "recording" : k.key,
          description:
            (k.map === "file"
              ? bound.files.join(", ")
              : k.map === "topics"
                ? bound.topics.get(k.key)
                : k.key === "name"
                  ? bound.service?.name
                  : bound.service?.timeout) ?? "",
          k,
        })),
        { title: `Which binding of ${node} to change` },
      );
      if (!chosen) return;
      keys = [chosen.k];
    }
    if (type && rosNeeds(type).file) {
      const play = await this.askPlayed(node, type, bound, missing ? null : (keys[0] ?? null));
      if (!play) return;
      const ops: GraphOperation[] = play.files?.length ? [{ op: "set_files", block: node, files: play.files }] : [];
      for (const [port, topic] of play.topics)
        ops.push({ op: "set_ros", block: node, map: "topics", key: port, value: topic });
      await this.editPlayed(ops);
      return;
    }
    const values: [RosKey, string][] = [];
    for (const k of keys) {
      const now =
        k.map === "topics" ? bound.topics.get(k.key) : k.key === "name" ? bound.service?.name : bound.service?.timeout;
      const service = values.find(([x]) => x.map === "service" && x.key === "name")?.[1] ?? bound.service?.name ?? "";
      const v =
        k.map === "topics"
          ? await this.ask(`The ROS topic of ${node}.${k.key}`, "/scan", rosNameProblem, now ?? `/${k.key}`)
          : k.key === "name"
            ? await this.ask(`The ROS service of ${node}`, "/nav/reset", rosNameProblem, now ?? `/${node}`)
            : await this.ask(
                `How long a call of ${service} may take (service.timeout)`,
                "2s",
                periodProblem,
                now ?? undefined,
              );
      const problem = k.key === "timeout" && k.map === "service" ? periodProblem : rosNameProblem;
      if (!v?.trim() || problem(v)) return; // a cancel: nothing is written
      values.push([k, v.trim()]);
    }
    await this.edit(
      values.flatMap(([k, value]): GraphOperation[] =>
        k.map === "file" ? [] : [{ op: "set_ros", block: node, map: k.map, key: k.key, value }],
      ),
    );
  }

  // An edit of what an mcap driver plays, with the sim time such a graph must have: said, as it is the whole graph's
  private async editPlayed(ops: GraphOperation[] | (() => GraphOperation[])): Promise<boolean> {
    if (this.subgraphMode) return this.edit(ops);
    let before = false;
    const done = await this.edit(() => {
      before = simTimeOf(this.viewText());
      return [...(Array.isArray(ops) ? ops : ops()), { op: "set_sim_time", on: true }];
    });
    if (done && !before) this.tell("use_sim_time: true is written too: the graph's clock is the recording's");
    return done;
  }

  private async renameNode(from: string, to: string) {
    await this.renamed([{ op: "rename", from, to }], from, to);
  }

  // An edit that gives a node another name: it stays where it is
  private async renamed(ops: GraphOperation[], from: string, to: string): Promise<boolean> {
    const moved = this.layout[from] ?? (this.lastGraph ? positionsOf(this.lastGraph)[from] : undefined);
    const done = await this.edit(ops);
    if (done && moved && from !== to) {
      this.renamePlace(from, to, moved);
      this.keepLayout();
      this.reparse();
    }
    return done;
  }

  // Its folded node stays where it is with the ports it shows, and its own tab stays open, as the new name's
  private async renameGroup(from: string, to: string) {
    const panel = this.groupPanels.get(from);
    const exposed = this.exposed[from];
    this.groupPanels.delete(from);
    const done = await this.renamed([{ op: "rename_group", from, to }], LOOP_ID + from, LOOP_ID + to);
    const name = done ? to : from;
    if (panel && this.panels.has(panel)) {
      this.groupPanels.set(name, panel);
      if (done) {
        panel.title = this.groupTitle(to);
        this.editor.showPage(panel, to);
      }
    }
    if (done && exposed && from !== to) {
      const { [from]: _gone, ...others } = this.exposed;
      this.exposed = { ...others, [to]: exposed };
      this.keepLayout();
      this.reparse();
    }
  }

  // A port of this sub-graph file. The graphs that place it name it too, and are not changed: which, is said
  private async renamePort(from: string, to: string) {
    if (!(await this.renamed([{ op: "rename_port", from, to }], PORT_SCHEME + from, PORT_SCHEME + to))) return;
    const graphs = path.join(projectRoot(this.doc.uri.fsPath), "graphs");
    const still = placesNaming(this.doc.uri.fsPath, from, graphs, this.prefixes);
    if (still.length > 0)
      this.tell(
        `${still.join(", ")} still name${still.length === 1 ? "s" : ""} the port ${from}: change it there to ${to}`,
      );
  }

  // ---- The layout file (CanvasSession keeps it) ----

  // The groups' folded nodes too: placed by their blocks only until something is moved, in the graph or in a tab
  protected positionsNow(): Positions | null {
    if (!this.lastGraph) return null;
    const folded = foldGroups(this.lastGraph, this.exposed, this.target).blocks.filter((b) => isLoopId(b.id));
    return { ...positionsOf(this.lastGraph), ...Object.fromEntries(folded.map(({ id, x, y }) => [id, { x, y }])) };
  }

  protected edgesNow() {
    return this.lastGraph?.edges ?? [];
  }

  // A line between two blocks of a group is in the group's tab, at the blocks; one that leaves it is at the group's node
  protected override endsOf(e: { source: string; target: string }): [string, string] {
    if (!this.lastGraph) return [e.source, e.target];
    const owner = foldedInto(this.lastGraph);
    const [from, to] = [owner.get(e.source), owner.get(e.target)];
    return from !== undefined && from === to ? [e.source, e.target] : [from ?? e.source, to ?? e.target];
  }

  protected override ownTabs(): string[][] {
    return (this.lastGraph?.groups ?? []).map((g) => g.blocks);
  }

  // A port of a group's block shown on its folded node, or not: the editor's own, kept with the places
  private expose(group: string, port: string, on: boolean) {
    const now = new Set(this.exposed[group] ?? []);
    if (on) now.add(port);
    else now.delete(port);
    this.exposed = { ...this.exposed, [group]: [...now] };
    this.keepLayout();
    this.reparse();
  }

  // A group's tab placed its blocks: they move, with the lines between them; everything else stays where it is
  private layoutSome(nodes: { id: string; x: number; y: number }[], routes: Routes) {
    this.moved(nodes);
    for (const [id, line] of Object.entries(routes)) this.routes[id] = line;
    this.keepLayout();
    this.reparse();
  }

  // A port stays chosen while its block is in the group; the manifest may not say its ports yet
  protected override pruneExposed() {
    const exposed: Exposed = {};
    for (const g of this.lastGraph?.groups ?? []) {
      const ports = (this.exposed[g.id] ?? []).filter((p) => g.blocks.includes(p.slice(0, p.indexOf("."))));
      if (ports.length > 0) exposed[g.id] = ports;
    }
    this.exposed = exposed;
  }

  private setProblems(problems: Problem[], budget: ThreadBudget | null, elsewhere: Elsewhere | null = null) {
    this.problems = { type: "problems", problems, budget, elsewhere };
    this.post(this.problems);
  }

  // The last check's diagnostics under the current target, to Problems (a tree file's to that file, file: relative to
  // graphs/) and the canvas; what only the other target found is counted on the switch
  private publishChecked() {
    if (this.allChecked === null) return;
    const { shown, elsewhere } = forTarget(this.allChecked.diagnostics, this.allChecked.targetsChecked, this.target);
    const trees = new Map<string, vscode.Diagnostic[]>();
    const graphs = path.join(projectRoot(this.doc.uri.fsPath), "graphs");
    for (const d of shown) {
      if (!d.file) continue;
      const uri = vscode.Uri.file(path.join(graphs, d.file));
      const open = vscode.workspace.textDocuments.find((t) => t.uri.toString() === uri.toString()) ?? null;
      const list = trees.get(uri.toString()) ?? [];
      list.push(toVscodeDiagnostic(d, open));
      trees.set(uri.toString(), list);
    }
    for (const u of this.treeUris) if (!trees.has(u)) this.editor.diagnostics.delete(vscode.Uri.parse(u));
    for (const [u, list] of trees) this.editor.diagnostics.set(vscode.Uri.parse(u), list);
    this.treeUris = new Set(trees.keys());
    this.editor.diagnostics.set(
      this.doc.uri,
      shown.filter((d) => !d.file).map((d) => toVscodeDiagnostic(d, this.doc)),
    );
    this.setProblems(shown, this.allChecked.budget, elsewhere);
    this.checked = shown;
  }

  private watch(script: string) {
    if (script === this.watching) return;
    this.watcher?.dispose();
    this.watching = script;
    this.watcher = vscode.workspace.createFileSystemWatcher(
      new vscode.RelativePattern(vscode.Uri.file(path.dirname(script)), path.basename(script)),
    );
    const again = () => this.setupChanged();
    this.watcher.onDidCreate(again);
    this.watcher.onDidChange(again);
    this.watcher.onDidDelete(again);
    // A build may leave the setup script as it was and change what is installed; a build writes many of these at once,
    // so it counts when they have stopped changing
    clearInterval(this.manifestTimer);
    const install = path.dirname(script);
    // Installed packages too (apt-get install / remove): the prefixes once the setup script's environment is known
    let prefixes: string[] = [];
    let last = manifestStamp(install);
    void this.editor.env.get(script).then((r) => {
      if (this.watching !== script) return;
      prefixes = amentPrefixes(r.env ?? undefined, install);
      last = manifestStamp(install, prefixes);
      if (prefixes.join(":") !== this.prefixes.join(":")) {
        // pkg:// sub-graphs can be found now
        this.prefixes = prefixes;
        this.reparse();
        this.post(this.paletteMessage());
      }
    });
    let settling = false;
    this.manifestTimer = setInterval(() => {
      const now = manifestStamp(install, prefixes);
      if (now !== last) {
        last = now;
        settling = true;
      } else if (settling) {
        settling = false;
        this.setupChanged();
      }
    }, MANIFEST_POLL_MS);
  }

  private async loadProject() {
    void this.check();
    this.loading?.abort();
    const loading = (this.loading = new AbortController());
    const script = this.editor.setupScript(this.doc.uri);
    const env = script === null ? null : await this.editor.env.get(script);
    if (loading.signal.aborted) return;
    if (env?.env) this.editor.specClient.warm(projectRoot(this.doc.uri.fsPath), env.env, loading.signal);
    // With no environment the check's banner already says why
    const outcome = env?.env ? await runManifest(path.dirname(this.doc.uri.fsPath), env.env, loading.signal) : null;
    if (loading.signal.aborted) return;
    this.manifest = outcome?.manifest ?? null;
    this.manifestFailure = outcome?.failure ?? null;
    this.projectLoaded = true;
    this.post(this.paletteMessage());
    this.reparse();
  }

  // The next fw check to end, or CHECK_WAIT_MS, whichever comes first
  private checkWaiters: (() => void)[] = [];
  private nextCheck(): Promise<void> {
    return new Promise((resolve) => {
      const timer = setTimeout(resolve, CHECK_WAIT_MS);
      this.checkWaiters.push(() => {
        clearTimeout(timer);
        resolve();
      });
    });
  }
  private checkEnded() {
    for (const w of this.checkWaiters.splice(0)) w();
  }

  private async check() {
    this.running?.abort();
    if (this.subgraphMode) {
      // fw check reads graphs: a sub-graph's problems are told in the graphs that place it, where its ports are fed
      this.checked = null;
      this.allChecked = null;
      this.setProblems([], null);
      this.setStatus("A sub-graph is checked in the graphs that place it: open one of them to see its problems.");
      this.checkEnded();
      return;
    }
    const running = (this.running = new AbortController());
    const fail = (why: string, build = false) => {
      this.editor.diagnostics.delete(this.doc.uri); // what an earlier run said may no longer hold
      this.checked = null;
      this.allChecked = null;
      this.editor.trees?.graphChanged(this);
      this.setProblems([], null);
      this.setStatus(`fw check did not run: ${why}`, build);
      this.checkEnded();
    };
    const script = this.editor.setupScript(this.doc.uri);
    if (script === null) return fail("fw.setupScript is relative and this file is outside the workspace folders");
    this.watch(script);
    const version = this.doc.version;
    const env = await this.editor.env.get(script);
    if (running.signal.aborted) return;
    if (env.env === null) return fail(env.failure, !fs.existsSync(script)); // not built yet: the banner offers Build
    // The open tree files of this project, saved or not: fw reads those texts in place of the disk's
    const unsaved: Record<string, string> = {};
    const read: [vscode.TextDocument, number][] = [];
    for (const t of this.editor.openTrees(this.doc.uri.fsPath)) {
      unsaved[treeRelative(t.uri.fsPath)!] = t.getText();
      read.push([t, t.version]);
    }
    const outcome =
      read.length === 0
        ? await runCheck(this.doc.uri.fsPath, this.doc.getText(), env.env, running.signal)
        : await runGraphCheckFiles(this.doc.uri.fsPath, this.doc.getText(), unsaved, env.env, running.signal);
    if (running.signal.aborted || version !== this.doc.version) return;
    if (read.some(([t, v]) => t.version !== v)) return; // a tree file changed meanwhile: that change runs it again
    if (outcome.diagnostics === null) return fail(outcome.failure);
    this.allChecked = {
      diagnostics: outcome.diagnostics,
      targetsChecked: outcome.targetsChecked,
      budget: outcome.budget,
    };
    this.publishChecked();
    this.setStatus(null);
    // A graph file with an error in it is not read: fw says nothing of its world, robot or instances then, and the
    // canvas keeps what the last check that read it said (the robot node stays as it was while the error is fixed)
    if (!outcome.graphRead)
      Object.assign(outcome, {
        sim: this.simInfo,
        robots: this.robotInfos,
        hardware: this.hardwareInfos,
        subgraphs: this.instanceConfigs,
        subFiles: this.subFiles,
        instancePorts: this.instancePorts,
        connections: this.connections,
      });
    const subFilesChanged = JSON.stringify(outcome.subFiles) !== JSON.stringify(this.subFiles);
    this.subFiles = outcome.subFiles;
    if (subFilesChanged) this.publishRun(); // what runs may be this text now, or no longer
    const portsChanged =
      JSON.stringify(outcome.trees) !== JSON.stringify(this.treeInfos) ||
      JSON.stringify(outcome.sim) !== JSON.stringify(this.simInfo) ||
      JSON.stringify(outcome.robots) !== JSON.stringify(this.robotInfos) ||
      JSON.stringify(outcome.hardware) !== JSON.stringify(this.hardwareInfos) ||
      JSON.stringify(outcome.subgraphs) !== JSON.stringify(this.instanceConfigs) ||
      JSON.stringify(outcome.instancePorts) !== JSON.stringify(this.instancePorts) ||
      JSON.stringify(outcome.connections) !== JSON.stringify(this.connections);
    this.instancePorts = outcome.instancePorts;
    this.connections = outcome.connections;
    this.treeInfos = outcome.trees;
    this.simInfo = outcome.sim;
    this.robotInfos = outcome.robots;
    this.hardwareInfos = outcome.hardware;
    this.instanceConfigs = outcome.subgraphs;
    // A behavior block's ports come from its tree file; the world's resources, the ports a binding may name and the
    // robot's hardware from what fw check read
    if (portsChanged) this.reparse();
    this.watchRobot();
    this.editor.trees?.graphChanged(this);
    this.checkEnded();
  }
}

// A robot folder's robot.yaml name:, null: no robot.yaml there, or no name in it
function robotYamlName(dir: string): string | null {
  try {
    return /^name:\s*["']?([A-Za-z0-9_]+)/m.exec(fs.readFileSync(path.join(dir, "robot.yaml"), "utf8"))?.[1] ?? null;
  } catch {
    return null;
  }
}

// A block goes in a box, and nothing said which: it was dropped outside them, or made by New block…
const boxFor = (what: string) => `The box to put ${what} in`;

// An example of the name after a new URI's scheme
const NEW_URI_HINT: Record<string, string> = { "config://": "cam.yaml", "state://": "last_pose" };

// One of these, or the last row: something that is not there yet
export const NEW_ONE = "\0new";
async function pickOrNew(
  title: string,
  items: string[],
  other: string,
  more: string[] = [],
  moreText = "",
): Promise<string | undefined> {
  const chosen = await vscode.window.showQuickPick(
    [
      ...items.map((label) => ({ label })),
      ...more.map((label) => ({ label, description: moreText })),
      { label: other, alwaysShow: true },
    ],
    { title },
  );
  return chosen === undefined ? undefined : chosen.label === other ? NEW_ONE : chosen.label;
}

// A row that cannot be taken stays in the list with its reason; Enter on it does nothing (a quick pick has no disabled row)
function pickCandidate(title: string, candidates: ReplaceCandidate[]): Promise<ReplaceCandidate | undefined> {
  return new Promise((resolve) => {
    type Row = vscode.QuickPickItem & { candidate: ReplaceCandidate };
    const pick = vscode.window.createQuickPick<Row>();
    pick.title = title;
    pick.matchOnDescription = true;
    pick.items = candidates.map((c) => ({
      label: c.why === null ? c.name : `$(circle-slash) ${c.name}`,
      description: `${c.key} · ${c.group}`,
      detail: c.why ?? undefined,
      candidate: c,
    }));
    let chosen: ReplaceCandidate | undefined;
    pick.onDidAccept(() => {
      const row = pick.selectedItems[0];
      if (!row || row.candidate.why !== null) return;
      chosen = row.candidate;
      pick.hide();
    });
    pick.onDidHide(() => {
      pick.dispose();
      resolve(chosen);
    });
    pick.show();
  });
}

// A graph file's name without its ending, and not one that is there
function graphNameProblem(root: string, value: string): string | null {
  const name = value.trim();
  if (!/^[A-Za-z0-9_][A-Za-z0-9_-]*$/.test(name)) return "letters, digits, _ and -: the ending .graph.yaml is added";
  return fs.existsSync(path.join(root, "graphs", name + ".graph.yaml")) ? `graphs/${name}.graph.yaml exists` : null;
}

export class GraphEditor implements vscode.CustomTextEditorProvider {
  readonly diagnostics = vscode.languages.createDiagnosticCollection("fw");
  readonly log = vscode.window.createOutputChannel("fw");
  private buildChannel: vscode.OutputChannel | undefined;
  get buildOutput(): vscode.OutputChannel {
    return (this.buildChannel ??= vscode.window.createOutputChannel("fw build"));
  }
  readonly env = new ProjectEnv();
  readonly specClient = new SpecClient();
  newProject?: NewProject; // here so that tests reach it
  trees?: TreeEditor; // the tree files' editor, here so that tests reach it
  btXml?: BtXml; // BehaviorTree.CPP XML in and out, here so that tests reach it
  cppCompletion?: CppCompletion; // here so that tests reach it
  library?: LibraryView; // sidebar fw Library TreeView
  specEditor?: SpecEditorManager; // Symbol & Type Editor WebviewPanel manager
  onLibraryAdd?: (group: LibraryGroupId, root: string) => void | Promise<void>;
  onLibraryOpen?: (item: LibraryEntry) => void | Promise<void>;
  readonly agent: AgentClient;
  private sessions = new Map<string, GraphSession>();
  private runs = new Map<string, GraphRun>();
  private runEvents = new vscode.EventEmitter<GraphRun>();
  readonly runChanged = this.runEvents.event;

  constructor(private context: vscode.ExtensionContext) {
    this.agent = new AgentClient(
      () => this.agentEnv(),
      () => {
        for (const run of this.runs.values()) {
          run.boxesChanged(this.boxesOf(run.file));
          this.runEvents.fire(run);
        }
        for (const s of this.sessions.values()) {
          s.keepLive(this.agent.connected ? this.boxesOf(s.liveFile) : []);
          s.refreshParams();
        }
      },
      (m) => {
        if (m.op === "pending_changed") {
          for (const s of this.sessions.values()) if (s.paramsRoot === m.root) s.refreshParams();
        }
        if (m.op !== "stats") return;
        const graph = this.agent.box(m.pid as number)?.graph;
        const sample: LiveSample = {
          box: m.box as string,
          pid: m.pid as number,
          state: m.state as string,
          at: Date.now(),
          stats: m.stats as LiveSample["stats"],
        };
        for (const s of this.sessions.values()) if (realPath(s.liveFile) === graph) s.liveSample(sample);
      },
      (line) => this.log.appendLine(line),
    );
    context.subscriptions.push(
      this.diagnostics,
      this.log,
      this.runEvents,
      { dispose: () => this.agent.close() },
      { dispose: () => this.buildChannel?.dispose() },
      {
        dispose: () => {
          for (const r of this.runs.values()) r.dispose();
        },
      },
      vscode.workspace.onDidChangeTextDocument((e) => {
        this.sessions.get(e.document.uri.toString())?.documentChanged();
        if (/\.ya?ml$/.test(e.document.fileName))
          for (const s of this.sessions.values()) s.configChanged(e.document.uri.fsPath);
        if (!e.document.fileName.endsWith(".tree.yaml")) return; // the graphs of its project check it again
        const root = projectRoot(e.document.uri.fsPath);
        for (const s of this.sessions.values()) if (projectRoot(s.doc.uri.fsPath) === root) s.treeTextChanged();
      }),
      // A parameter file edited here can be a conflict now
      vscode.workspace.onDidSaveTextDocument((d) => {
        if (!/\.ya?ml$/.test(d.fileName)) return;
        for (const s of this.sessions.values()) s.refreshParams();
      }),
      vscode.workspace.onDidChangeConfiguration((e) => {
        if (!e.affectsConfiguration("fw.setupScript")) return;
        for (const s of this.sessions.values()) s.setupChanged();
        this.library?.refresh();
      }),
      {
        dispose: () => {
          for (const s of this.sessions.values()) s.dispose();
        },
      },
    );
  }

  session(uri: vscode.Uri): GraphSession | undefined {
    return this.sessions.get(uri.toString());
  }

  openSessions(): GraphSession[] {
    return [...this.sessions.values()];
  }

  // The graph whose group's tab is in front, for Ctrl+S there (fw.groupTab)
  groupTabSession(): GraphSession | undefined {
    return [...this.sessions.values()].find((s) => s.groupTabActive);
  }

  groupTabChanged() {
    void vscode.commands.executeCommand("setContext", "fw.groupTab", this.groupTabSession() !== undefined);
  }

  // An open graph's check placed diagnostics in this tree file: its say, with the load-time checks, wins
  treeClaimed(uri: vscode.Uri): boolean {
    return [...this.sessions.values()].some((s) => s.placesDiagnosticsIn(uri));
  }

  close(session: GraphSession) {
    this.sessions.delete(session.doc.uri.toString());
    session.dispose();
    this.trees?.graphChanged(session); // a tab bound to it shows nothing that runs any more
    if (this.sessions.size === 0) this.agent.close();
  }

  // What to run fw with for a file, or why it cannot run
  async fwEnv(uri: vscode.Uri): Promise<NodeJS.ProcessEnv | string> {
    const script = this.setupScript(uri);
    const env = script === null ? null : await this.env.get(script);
    return env?.env ?? env?.failure ?? "fw.setupScript is relative and this file is outside the workspace folders";
  }
  // ROS's own setup script, of the distro this window was started in. Nothing is looked for elsewhere: without
  // ROS_DISTRO the first build is a terminal's.
  rosSetupScript = (): string | null =>
    process.env.ROS_DISTRO ? `/opt/ros/${process.env.ROS_DISTRO}/setup.bash` : null;
  // What to run fw with to change a file, or why it cannot run. That needs nothing the project builds, so a project
  // never built, or one whose setup script fails, has the window's ROS, or the window's own environment
  async editEnv(uri: vscode.Uri): Promise<NodeJS.ProcessEnv | string> {
    const own = await this.fwEnv(uri);
    if (typeof own !== "string") return own;
    const ros = this.rosSetupScript();
    const env = (ros === null ? null : (await this.env.get(ros)).env) ?? process.env;
    return fwOnPath(env) === null ? own : env;
  }

  // Lasts as long as the window, tab or no tab: what it started goes on without one
  runFor(file: string): GraphRun {
    let run = this.runs.get(file);
    if (!run) {
      run = new GraphRun(
        file,
        () => this.fwEnv(vscode.Uri.file(file)),
        () => this.runEvents.fire(run!),
      );
      this.runs.set(file, run);
    }
    return run;
  }

  // The tree files open in this window, saved or not, under the graphs/ folder of this graph's project
  openTrees(graph: string): vscode.TextDocument[] {
    const root = projectRoot(graph);
    return vscode.workspace.textDocuments.filter(
      (t) =>
        t.fileName.endsWith(".tree.yaml") && projectRoot(t.uri.fsPath) === root && treeRelative(t.uri.fsPath) !== null,
    );
  }

  // The open graph sessions, for the tree tabs
  get graphSessions(): GraphSession[] {
    return [...this.sessions.values()];
  }

  boxesOf(file: string): BoxInfo[] {
    const real = realPath(file);
    return this.agent.boxes.filter((b) => b.graph === real);
  }

  crashesOf(file: string): CrashRecord[] {
    const real = realPath(file);
    return this.agent.crashes.filter((c) => c.graph === real);
  }

  async sourceFile(graph: string, file: string, packageName?: string): Promise<string> {
    if (path.isAbsolute(file)) return file;
    const local = path.resolve(projectRoot(graph), file);
    if (!packageName || packageName === "built-in") return local;
    const manifests = await vscode.workspace.findFiles("**/package.xml", "**/{build,install,log}/**");
    let packageRoot: string | undefined;
    for (const manifest of manifests) {
      let xml: string;
      try {
        xml = fs.readFileSync(manifest.fsPath, "utf8");
      } catch {
        continue;
      }
      const name = /<name>\s*([^<]+?)\s*<\/name>/.exec(xml)?.[1]?.trim();
      if (name !== packageName) continue;
      packageRoot = path.dirname(manifest.fsPath);
      const source = path.resolve(packageRoot, file);
      if (fs.existsSync(source)) return source;
    }
    return packageRoot ? path.resolve(packageRoot, file) : local;
  }

  private async agentEnv(): Promise<NodeJS.ProcessEnv | null> {
    const session = [...this.sessions.values()][0];
    const script = session ? this.setupScript(session.doc.uri) : null;
    return script === null ? null : (await this.env.get(script)).env;
  }

  setupScript(uri: vscode.Uri): string | null {
    const setting = vscode.workspace.getConfiguration("fw", uri).get<string>("setupScript", "install/setup.bash");
    if (path.isAbsolute(setting)) return setting;
    const folder = vscode.workspace.getWorkspaceFolder(uri);
    return folder ? path.join(folder.uri.fsPath, setting) : null;
  }

  askGraphName = (problem: (value: string) => string | null) =>
    vscode.window.showInputBox({
      prompt: "The new graph's name: its file is graphs/<name>.graph.yaml",
      placeHolder: exampleHint("nav"),
      validateInput: (v) => problem(v) ?? undefined,
    });

  async newGraph() {
    const folders = vscode.workspace.workspaceFolders ?? [];
    if (folders.length === 0) {
      void vscode.window.showWarningMessage("Open a ROS package folder before creating an fw graph.");
      return;
    }
    const folder = folders.length === 1 ? folders[0] : await vscode.window.showWorkspaceFolderPick();
    if (!folder) return;
    const defaultUri = vscode.Uri.file(path.join(folder.uri.fsPath, "graphs", "untitled.graph.yaml"));
    const setup = this.setupScript(defaultUri);
    const configured = setup ? await this.env.get(setup) : null;
    const distro =
      configured?.env?.ROS_DISTRO ??
      process.env.ROS_DISTRO ??
      (await vscode.window.showInputBox({
        prompt: "ROS distribution for this graph",
        placeHolder: exampleHint("humble"),
      }));
    if (!distro?.trim()) return;
    // Only its name is asked, as a new tree's is: a save dialog adds the two-part ending a second time
    const active = vscode.window.activeTextEditor?.document.uri;
    const from =
      active?.scheme === "file" && vscode.workspace.getWorkspaceFolder(active) === folder
        ? active.fsPath
        : defaultUri.fsPath;
    const root = fs.existsSync(path.join(projectRoot(from), "package.xml")) ? projectRoot(from) : folder.uri.fsPath;
    if (!fs.existsSync(path.join(root, "package.xml"))) {
      void vscode.window.showWarningMessage("A graph is in a ROS package: this folder has no package.xml.");
      return;
    }
    const name = (await this.askGraphName((v) => graphNameProblem(root, v)))?.trim();
    if (!name) return;
    const uri = vscode.Uri.file(path.join(root, "graphs", name + ".graph.yaml"));
    const why = await this.newFile(["graph", "new", uri.fsPath, "--ros-distro", distro.trim()], uri.fsPath);
    if (why !== null) {
      void vscode.window.showErrorMessage(`The graph was not made: ${why}`);
      return;
    }
    await vscode.commands.executeCommand("vscode.openWith", uri, VIEW_TYPE);
  }

  // fw graph new and fw tree new; null: the file is made, else why not
  async newFile(args: string[], file: string): Promise<string | null> {
    const env = await this.editEnv(vscode.Uri.file(file));
    return typeof env === "string" ? env : fwRunProblem(args, await runFw(args, { cwd: projectRoot(file), env }));
  }

  resolveCustomTextEditor(doc: vscode.TextDocument, panel: vscode.WebviewPanel): void {
    const dist = vscode.Uri.joinPath(this.context.extensionUri, "dist");
    panel.webview.options = { enableScripts: true, localResourceRoots: [dist] };
    const key = doc.uri.toString();
    let session = this.sessions.get(key);
    if (!session) {
      session = new GraphSession(doc, this);
      this.sessions.set(key, session);
    }
    session.attach(panel);
    this.agent.open();
    panel.webview.html = this.page(panel.webview, dist);
  }

  // A group's tab is the same page, told which group it shows
  showPage(panel: vscode.WebviewPanel, group: string) {
    const dist = vscode.Uri.joinPath(this.context.extensionUri, "dist");
    panel.webview.options = { enableScripts: true, localResourceRoots: [dist] };
    panel.webview.html = this.page(panel.webview, dist, group);
  }

  private page(webview: vscode.Webview, dist: vscode.Uri, group?: string): string {
    const nonce = Buffer.from(crypto.getRandomValues(new Uint8Array(16))).toString("base64");
    const csp = [
      "default-src 'none'",
      `style-src ${webview.cspSource}`,
      `script-src 'nonce-${nonce}'`,
      `img-src ${webview.cspSource} data:`,
    ].join("; ");
    const file = (name: string) => webview.asWebviewUri(vscode.Uri.joinPath(dist, name));
    const testing = inTestReach(this.context);
    return `<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta http-equiv="Content-Security-Policy" content="${csp}">
<link rel="stylesheet" href="${file("webview.css")}">
</head>
<body${testing ? " data-probe" : ""}${group === undefined ? "" : ` data-group="${group.replace(/&/g, "&amp;").replace(/"/g, "&quot;").replace(/</g, "&lt;")}"`}>
<div id="root"><p id="page-loading">Loading the graph… If this stays, close the tab and open it again.</p></div>
<script nonce="${nonce}" src="${file("webview.js")}"></script>
</body>
</html>`;
  }
}
