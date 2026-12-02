// Extension host manager for the Symbol Editor and Type Editor WebviewPanels (block editor plan 2a.3 / 2a.4 / 2b.5).
// Security: strict per-render nonce CSP (no unsafe-inline/unsafe-eval/CDNs), all file paths verified against `<root> + sep`,
// all fw invocations through SpecClient (no shell), and all outgoing specs filtered through BE11 schema allow-list.
import * as crypto from "node:crypto";
import * as fs from "node:fs";
import * as path from "node:path";
import * as vscode from "vscode";
import { defaultSpecForKind } from "../shared/spec_model";
import {
  filterSpecBySchema,
  isBlockKind,
} from "../shared/spec_protocol";
import type {
  FromSpecWebview,
  LibraryGroupId,
  RobotHardwareCandidate,
  SpecEditorMode,
  SpecKind,
  SpecProbe,
  SpecScaffoldResult,
  SpecSchema,
  ToSpecWebview,
} from "../shared/spec_protocol";
import { BUILD_TIMEOUT_MS, buildProject, offerBuild } from "./block_ui";
import type { BuildSteps } from "./block_ui";
import { runFw } from "./fw_process";
import type { FwRun } from "./fw_process";
import type { GraphEditor } from "./graph_editor";
import { readPackageName } from "./library_model";
import { buildNeeds } from "./new_block";
import { paramsConfigYamlFromSpec } from "./params_template";
import { collectUnsavedProjectFiles, isUnderProjectRoot } from "./spec_client";
import { applySpecPlan, snapshotOpenProjectDocs } from "./spec_workspace_edit";

export const SPEC_VIEW_TYPE = "fw.specEditor";

export interface OpenSpecOptions {
  root: string;
  mode: SpecEditorMode;
  initialKind?: SpecKind;
  initialSpec?: Record<string, unknown>;
  title?: string;
  viewColumn?: vscode.ViewColumn;
  robotHardware?: RobotHardwareCandidate[];
  canPlaceOnCanvas?: boolean;
  onCreated?: (spec: Record<string, unknown>, result: SpecScaffoldResult) => void | Promise<void>;
  onBuilt?: (spec: Record<string, unknown>, result: SpecScaffoldResult) => void | Promise<void>;
  onError?: (error: string) => void;
  firstEnv?: () => Promise<NodeJS.ProcessEnv | string>;
}

const PROBE_TIMEOUT_MS = 10_000;
const INIT_TYPES_WAIT_MS = 250;

export class SpecEditorSession {
  readonly panel: vscode.WebviewPanel;
  readonly cspViolations: string[] = [];
  private disposed = false;
  private ready = false;
  private schema: SpecSchema | null = null;
  private initAc: AbortController | undefined;
  private checking: AbortController | undefined;
  private probes = new Map<number, (value: unknown) => void>();
  private nextProbe = 1;
  private lastResult: SpecScaffoldResult | null = null;

  // Test overrides (same pattern as CanvasSession)
  tell = (message: string): void => void vscode.window.showInformationMessage(message);
  confirmBuild = async (message: string, actions: string[]) => vscode.window.showInformationMessage(message, ...actions);
  build = (workspace: string, pkg: string, env: NodeJS.ProcessEnv, signal: AbortSignal): Promise<FwRun> =>
    runFw(["build", "--packages-select", pkg], { cwd: workspace, env, signal, program: "colcon", timeoutMs: BUILD_TIMEOUT_MS });
  openFile = async (absPath: string, line?: number, col?: number): Promise<void> => {
    const doc = await vscode.workspace.openTextDocument(vscode.Uri.file(absPath));
    const ln = Math.max(0, (line ?? 1) - 1);
    const ch = Math.max(0, (col ?? 1) - 1);
    const pos = new vscode.Position(Math.min(ln, Math.max(0, doc.lineCount - 1)), ch);
    await vscode.window.showTextDocument(doc, {
      selection: new vscode.Range(pos, pos),
      viewColumn: vscode.ViewColumn.Beside,
    });
  };

  constructor(
    private readonly context: vscode.ExtensionContext,
    private readonly editor: GraphEditor,
    readonly options: OpenSpecOptions,
    private readonly onClose: (session: SpecEditorSession) => void,
  ) {
    const dist = vscode.Uri.joinPath(context.extensionUri, "dist");
    const title = options.title ?? (options.mode === "symbol" ? "New Block" : "New Type");
    this.panel = vscode.window.createWebviewPanel(
      SPEC_VIEW_TYPE,
      title,
      options.viewColumn ?? vscode.ViewColumn.Active,
      {
        enableScripts: true,
        retainContextWhenHidden: true,
        localResourceRoots: [dist],
      },
    );
    this.panel.webview.html = this.renderHtml(this.panel.webview, dist);
    this.panel.webview.onDidReceiveMessage((msg: FromSpecWebview) => {
      void this.handleMessage(msg);
    });
    this.panel.onDidDispose(() => this.dispose());
  }

  get createdResult(): SpecScaffoldResult | null {
    return this.lastResult;
  }

  get isReady(): boolean {
    return this.ready;
  }

  dispose() {
    if (this.disposed) return;
    this.disposed = true;
    this.initAc?.abort();
    this.checking?.abort();
    for (const resolve of this.probes.values()) resolve(null);
    this.probes.clear();
    this.onClose(this);
  }

  reveal() {
    if (!this.disposed) this.panel.reveal(undefined, false);
  }

  private post(message: ToSpecWebview) {
    if (!this.disposed) void this.panel.webview.postMessage(message);
  }

  private renderHtml(webview: vscode.Webview, dist: vscode.Uri): string {
    const nonce = crypto.randomBytes(16).toString("base64");
    const csp = [
      "default-src 'none'",
      `style-src ${webview.cspSource}`,
      `script-src 'nonce-${nonce}'`,
      `img-src ${webview.cspSource} data:`,
      "object-src 'none'",
      "frame-ancestors 'none'",
    ].join("; ");
    const file = (name: string) => webview.asWebviewUri(vscode.Uri.joinPath(dist, name));
    const testing = this.context.extensionMode === vscode.ExtensionMode.Test;
    return `<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1.0">
<meta http-equiv="Content-Security-Policy" content="${csp}">
<link rel="stylesheet" href="${file("spec_editor.css")}">
</head>
<body${testing ? " data-probe" : ""}>
<div id="root"></div>
<script nonce="${nonce}" src="${file("spec_editor.js")}"></script>
</body>
</html>`;
  }

  private async resolveEnv(): Promise<{ env: NodeJS.ProcessEnv; setupScript: string | null }> {
    const setupScript = this.editor.setupScript(vscode.Uri.file(path.join(this.options.root, "package.xml")));
    if (setupScript) {
      const res = await this.editor.env.get(setupScript);
      if (res.env) return { env: res.env, setupScript };
    }
    return { env: process.env, setupScript };
  }

  private unsavedFiles(): Record<string, string> {
    return collectUnsavedProjectFiles(this.options.root, vscode.workspace.textDocuments);
  }

  private async handleMessage(msg: FromSpecWebview): Promise<void> {
    if (this.disposed) return;
    if (msg.type === "answer") {
      const done = this.probes.get(msg.id);
      if (done) {
        this.probes.delete(msg.id);
        done(msg.value);
      }
      return;
    }
    if (msg.type === "cspViolation") {
      this.cspViolations.push(msg.detail);
      return;
    }
    if (msg.type === "ready") {
      await this.initializeWebview();
      return;
    }
    if (msg.type === "check") {
      await this.runCheck(msg.seq, msg.spec);
      return;
    }
    if (msg.type === "refreshTypes") {
      await this.refreshTypes();
      return;
    }
    if (msg.type === "openFile") {
      await this.openProjectFile(msg.file, msg.line, msg.col);
      return;
    }
    if (msg.type === "create") {
      await this.runCreate(msg.spec, msg.buildAfter, Boolean(msg.subView));
      return;
    }
    if (msg.type === "createParamsYaml") {
      await this.runCreateParamsYaml(msg.spec);
      return;
    }
  }

  private async initializeWebview(): Promise<void> {
    this.initAc?.abort();
    const ac = new AbortController();
    this.initAc = ac;
    const { env } = await this.resolveEnv();
    if (this.disposed || ac.signal.aborted) return;

    const unsaved = this.unsavedFiles();
    const cachedTypes = Object.keys(unsaved).length === 0 ? this.editor.specClient.cachedTypes(this.options.root, env) : null;
    const schemaPromise = this.editor.specClient.schema(this.options.root, env, ac.signal);
    const typesPromise = this.editor.specClient.types(this.options.root, env, unsaved, ac.signal);

    const schemaRes = await schemaPromise;
    if (this.disposed || ac.signal.aborted) return;
    if (!schemaRes.ok) {
      this.post({ type: "error", message: schemaRes.error });
      this.ready = true;
      return;
    }
    this.schema = schemaRes.data.schema;

    let initialTypes = cachedTypes?.types ?? [];
    let initialServices = cachedTypes?.services ?? [];
    let typesResolvedInInit = false;

    if (!cachedTypes) {
      const raced = await Promise.race([
        typesPromise.then((res) => ({ kind: "done" as const, res })),
        new Promise<{ kind: "timeout" }>((resolve) => setTimeout(() => resolve({ kind: "timeout" }), INIT_TYPES_WAIT_MS)),
      ]);
      if (this.disposed || ac.signal.aborted) return;
      if (raced.kind === "done") {
        typesResolvedInInit = true;
        if (raced.res.ok) {
          initialTypes = raced.res.data.types;
          initialServices = raced.res.data.services;
        }
      }
    }

    const pkg = readPackageName(this.options.root);
    const defaultKind: SpecKind = this.options.initialKind ?? (this.options.mode === "symbol" ? "algorithm" : "type");
    const initialSpec = this.options.initialSpec ?? defaultSpecForKind(defaultKind, pkg);
    this.post({
      type: "init",
      mode: this.options.mode,
      schema: this.schema,
      spec: initialSpec,
      types: initialTypes,
      services: initialServices,
      packageName: pkg,
      newerMinor: schemaRes.data.version.newerMinor,
      robotHardware: this.options.robotHardware,
      canPlaceOnCanvas: this.options.canPlaceOnCanvas,
    });
    this.ready = true;

    if (!typesResolvedInInit) {
      void typesPromise.then((res) => {
        if (this.disposed || ac.signal.aborted || !res.ok) return;
        this.post({ type: "types", types: res.data.types, services: res.data.services });
      });
    }
    await this.runCheck(0, initialSpec);
  }

  private async runCheck(seq: number, rawSpec: Record<string, unknown>): Promise<void> {
    if (!this.schema) return;
    this.checking?.abort();
    const ac = new AbortController();
    this.checking = ac;
    const { env } = await this.resolveEnv();
    const spec = filterSpecBySchema(rawSpec, this.schema);
    const unsaved = this.unsavedFiles();
    const res = await this.editor.specClient.check(this.options.root, env, spec, unsaved, ac.signal);
    if (ac.signal.aborted || this.disposed) return;
    if (res.ok) {
      this.post({ type: "checked", seq, result: res.data, error: null });
    } else {
      this.post({ type: "checked", seq, result: null, error: res.error });
    }
  }

  private async refreshTypes(): Promise<void> {
    const { env } = await this.resolveEnv();
    const ac = new AbortController();
    const res = await this.editor.specClient.types(this.options.root, env, this.unsavedFiles(), ac.signal);
    if (res.ok) {
      this.post({ type: "types", types: res.data.types, services: res.data.services });
    }
  }

  private async openProjectFile(rel: string, line?: number, col?: number): Promise<void> {
    if (!isUnderProjectRoot(this.options.root, rel)) {
      this.post({ type: "error", message: `Refused to open path outside project root: ${rel}` });
      return;
    }
    const full = path.resolve(this.options.root, rel);
    await this.openFile(full, line, col);
  }

  private async runCreate(rawSpec: Record<string, unknown>, buildAfter: boolean, subView: boolean): Promise<void> {
    if (!this.schema) {
      this.post({ type: "error", message: "Schema is not loaded yet." });
      return;
    }
    const spec = filterSpecBySchema(rawSpec, this.schema);
    const { env, setupScript } = await this.resolveEnv();

    // BE5: compute cross-file creates + build edits (`CMakeLists.txt`, `package.xml`) against open docs and apply
    // atomically in ONE `vscode.WorkspaceEdit` (retrying once if a document version changed mid-flight).
    let appliedResult: SpecScaffoldResult | null = null;
    for (let attempt = 0; attempt < 2; attempt++) {
      const snap = snapshotOpenProjectDocs(this.options.root);
      const ac = new AbortController();
      const planRes = await this.editor.specClient.scaffoldEdits(this.options.root, env, spec, snap.unsaved, ac.signal);
      if (!planRes.ok) {
        this.post({ type: "error", message: planRes.error });
        return;
      }
      const applied = await applySpecPlan(this.options.root, planRes.data, snap.versions, snap.dirtyBefore);
      if (applied.ok) {
        appliedResult = {
          wrote: applied.created,
          added: planRes.data.added,
          left: planRes.data.unmodified_notes,
        };
        break;
      }
      if (!applied.stale || attempt === 1) {
        this.post({ type: "error", message: applied.error });
        return;
      }
    }
    if (!appliedResult) return;

    this.lastResult = appliedResult;
    this.editor.specClient.invalidateTypes();
    this.editor.library?.refresh();
    if (subView) {
      await this.refreshTypes();
      this.post({ type: "created", result: appliedResult, spec, subView: true });
      return;
    }
    this.post({ type: "created", result: appliedResult, spec, subView: false });

    await this.options.onCreated?.(spec, appliedResult);

    const primaryRel = appliedResult.wrote[0];
    if (primaryRel && isUnderProjectRoot(this.options.root, primaryRel)) {
      const primaryAbs = path.resolve(this.options.root, primaryRel);
      await this.openFile(primaryAbs);
      const name = typeof spec.name === "string" && spec.name ? spec.name : path.basename(primaryRel);
      const kind = typeof spec.kind === "string" ? spec.kind : "";

      if (isBlockKind(kind) || buildAfter) {
        const steps = this.buildSteps(setupScript);
        let built = false;
        if (buildAfter) {
          let text = "";
          try {
            text = fs.readFileSync(primaryAbs, "utf8");
          } catch {
            // ignore
          }
          const needs = buildNeeds(text);
          if (needs.todo || needs.cmake) {
            built = await offerBuild(name, primaryAbs, steps, appliedResult.added);
          } else {
            built = await buildProject(steps);
          }
        } else if (isBlockKind(kind)) {
          built = await offerBuild(name, primaryAbs, steps, appliedResult.added);
        }
        if (built) {
          this.editor.library?.refresh();
          await this.options.onBuilt?.(spec, appliedResult);
        }
      }
    }
  }

  private async runCreateParamsYaml(spec: Record<string, unknown>): Promise<void> {
    const pkg = readPackageName(this.options.root);
    const built = paramsConfigYamlFromSpec(spec, pkg);
    if (!built) {
      this.post({ type: "error", message: "Cannot generate config YAML for this params spec." });
      return;
    }
    if (!isUnderProjectRoot(this.options.root, built.rel)) {
      this.post({ type: "error", message: `Refused to write path outside project root: ${built.rel}` });
      return;
    }
    const full = path.resolve(this.options.root, built.rel);
    if (fs.existsSync(full)) {
      this.post({ type: "error", message: `${built.rel} already exists.` });
      return;
    }
    try {
      fs.mkdirSync(path.dirname(full), { recursive: true });
      fs.writeFileSync(full, built.text, { flag: "wx" });
    } catch (err) {
      this.post({ type: "error", message: `Failed to write ${built.rel}: ${(err as Error).message}` });
      return;
    }
    this.post({ type: "paramsYamlCreated", file: built.rel });
    await this.openProjectFile(built.rel);
  }

  private buildSteps(setupScript: string | null): BuildSteps {
    return {
      root: this.options.root,
      setupScript,
      env: async () => {
        if (!setupScript) return "no setup script configured";
        const r = await this.editor.env.get(setupScript);
        return r.env ?? r.failure ?? "failed to source setup script";
      },
      firstEnv: this.options.firstEnv,
      output: this.editor.buildOutput,
      confirmBuild: this.confirmBuild,
      build: this.build,
      tell: this.tell,
      openFile: async (absPath: string) => this.openFile(absPath),
      fail: (error: string) => {
        this.post({ type: "error", message: error });
        this.options.onError?.(error);
        this.tell(error);
      },
    };
  }

  // Test probe (identical pattern to CanvasSession.probe)
  probe(probe: SpecProbe): Promise<unknown> {
    if (this.disposed) return Promise.resolve(null);
    const id = this.nextProbe++;
    return new Promise((resolve) => {
      const timer = setTimeout(() => {
        if (this.probes.delete(id)) resolve(null);
      }, PROBE_TIMEOUT_MS);
      this.probes.set(id, (v) => {
        clearTimeout(timer);
        resolve(v);
      });
      this.post({ type: "probe", id, probe });
    });
  }
}

export class SpecEditorManager implements vscode.Disposable {
  private readonly openSessions = new Set<SpecEditorSession>();
  private lastOpened: SpecEditorSession | null = null;

  constructor(
    private readonly context: vscode.ExtensionContext,
    private readonly editor: GraphEditor,
  ) {}

  get sessions(): SpecEditorSession[] {
    return [...this.openSessions];
  }

  get lastSession(): SpecEditorSession | null {
    return this.lastOpened;
  }

  open(options: OpenSpecOptions): SpecEditorSession {
    const session = new SpecEditorSession(this.context, this.editor, options, (closed) => {
      this.openSessions.delete(closed);
      if (this.lastOpened === closed) this.lastOpened = null;
    });
    this.openSessions.add(session);
    this.lastOpened = session;
    return session;
  }

  openNewBlock(root: string, extra?: Partial<Omit<OpenSpecOptions, "root" | "mode">>): SpecEditorSession {
    return this.open({
      root,
      mode: "symbol",
      title: "New Block",
      ...extra,
    });
  }

  openNewType(root: string, extra?: Partial<Omit<OpenSpecOptions, "root" | "mode">>): SpecEditorSession {
    return this.open({
      root,
      mode: "type",
      title: "New Type",
      ...extra,
    });
  }

  openForLibraryGroup(group: LibraryGroupId, root: string): SpecEditorSession | null {
    if (group === "blocks") return this.openNewBlock(root);
    if (group === "params") return this.openNewType(root, { initialKind: "params", title: "New Parameters" });
    if (group === "hardware") return this.openNewType(root, { initialKind: "hardware", title: "New Hardware" });
    return this.openNewType(root, { initialKind: "type", title: "New Type" });
  }

  dispose() {
    for (const s of [...this.openSessions]) {
      s.panel.dispose();
    }
    this.openSessions.clear();
  }
}
