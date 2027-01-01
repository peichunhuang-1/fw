// Extension host manager for the Symbol Editor and Type Editor WebviewPanels.
// Security: strict per-render nonce CSP (no unsafe-inline/unsafe-eval/CDNs), all file paths verified against `<root> + sep`,
// all fw invocations through SpecClient (no shell), and all outgoing specs filtered to what fw's schema lists.
import * as crypto from "node:crypto";
import * as fs from "node:fs";
import * as path from "node:path";
import * as vscode from "vscode";
import { buildEditPlanDiffs, manifestBlockToSpec } from "../shared/spec_edit_model";
import { defaultSpecForKind } from "../shared/spec_model";
import type {
  FromSpecWebview,
  LibraryGroupId,
  RobotHardwareCandidate,
  SourcePos,
  SpecApplyResult,
  SpecEditorMode,
  SpecKind,
  SpecProbe,
  SpecRenamePair,
  SpecScaffoldResult,
  SpecSchema,
  SpecTypeRow,
  ToSpecWebview,
} from "../shared/spec_protocol";
import { filterSpecBySchema, isBlockKind } from "../shared/spec_protocol";
import { declaredParams, ownHeaders, tagTypes } from "../shared/type_tags";
import type { BuildSteps } from "./block_ui";
import { BUILD_TIMEOUT_MS, buildProject, offerBuild } from "./block_ui";
import type { FwRun } from "./fw_process";
import { runFw } from "./fw_process";
import type { GraphEditor } from "./graph_editor";
import { layoutPath } from "./layout";
import { readPackageName } from "./library_model";
import type { LibraryEntry } from "./library_view";
import type { ManifestBlock } from "./manifest";
import { filePlugins, runManifest } from "./manifest";
import { buildNeeds } from "./new_block";
import { paramsConfigYamlFromSpec } from "./params_template";
import { collectUnsavedProjectFiles, isUnderProjectRoot, normalizeProjectRel } from "./spec_client";
import { resolveSafeProjectPath } from "./spec_edits_pure";
import { applySpecPlan, renameLayoutText, snapshotOpenProjectDocs } from "./spec_workspace_edit";

const SPEC_VIEW_TYPE = "fw.specEditor";

export interface OpenSpecOptions {
  root: string;
  mode: SpecEditorMode;
  initialKind?: SpecKind;
  initialSpec?: Record<string, unknown>;
  title?: string;
  viewColumn?: vscode.ViewColumn;
  robotHardware?: RobotHardwareCandidate[];
  // 2b.5 edit mode / read-only manifest view options
  editTarget?: string;
  fallbackManifest?: ManifestBlock;
  readOnlyReason?: string;
  externalSource?: { file: string; line: number };
  onCreated?: (spec: Record<string, unknown>, result: SpecScaffoldResult) => void | Promise<void>;
  onApplied?: (spec: Record<string, unknown>, plan: SpecApplyResult) => void | Promise<void>;
  onBuilt?: (spec: Record<string, unknown>, result: SpecScaffoldResult) => void | Promise<void>;
  onError?: (error: string) => void;
  firstEnv?: () => Promise<NodeJS.ProcessEnv | string>;
}

const PROBE_TIMEOUT_MS = 10_000;
const INIT_TYPES_WAIT_MS = 250;
const RELOAD_DEBOUNCE_MS = 250;

interface LoadedEditState {
  mode: SpecEditorMode;
  spec: Record<string, unknown>;
  where: Record<string, SourcePos>;
  sourceFile: string | null;
  sourceLine: number;
  readOnly: boolean;
  readOnlyReason: string | null;
  fromManifest: boolean;
}

export class SpecEditorSession {
  readonly panel: vscode.WebviewPanel;
  readonly cspViolations: string[] = [];
  readonly pageErrors: string[] = []; // what the page could not draw, or threw (fw/shared/page_guard.tsx)
  private disposed = false;
  private ready = false;
  private schema: SpecSchema | null = null;
  private initAc: AbortController | undefined;
  private checking: AbortController | undefined;
  private previewing: AbortController | undefined;
  private probes = new Map<number, (value: unknown) => void>();
  private nextProbe = 1;
  private lastResult: SpecScaffoldResult | null = null;
  // Edit-mode state
  private editSourceFile: string | null = null;
  private editSourceLine = 1;
  private webviewDirty = false;
  private applying = false;
  private reloadTimer: NodeJS.Timeout | undefined;
  private disposables: vscode.Disposable[] = [];

  // Test overrides (same pattern as CanvasSession)
  tell = (message: string): void => void vscode.window.showInformationMessage(message);
  confirmBuild = async (message: string, actions: string[]) =>
    vscode.window.showInformationMessage(message, ...actions);
  build = (workspace: string, pkg: string, env: NodeJS.ProcessEnv, signal: AbortSignal): Promise<FwRun> =>
    runFw(["build", "--packages-select", pkg], {
      cwd: workspace,
      env,
      signal,
      program: "colcon",
      timeoutMs: BUILD_TIMEOUT_MS,
    });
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

    if (options.editTarget) {
      const hash = options.editTarget.indexOf("#");
      this.editSourceFile = hash >= 0 ? options.editTarget.slice(0, hash) : options.editTarget;
      const onDocEvent = (doc: vscode.TextDocument) => {
        if (this.disposed || this.applying || !this.editSourceFile || doc.uri.scheme !== "file") return;
        const rel = normalizeProjectRel(this.options.root, doc.uri.fsPath);
        if (rel === this.editSourceFile) {
          this.scheduleExternalReload();
        }
      };
      this.disposables.push(
        vscode.workspace.onDidChangeTextDocument((e) => onDocEvent(e.document)),
        vscode.workspace.onDidSaveTextDocument((doc) => onDocEvent(doc)),
      );
    }
  }

  get createdResult(): SpecScaffoldResult | null {
    return this.lastResult;
  }

  get isReady(): boolean {
    return this.ready;
  }

  get editKey(): string | null {
    return this.options.editTarget ? `${this.options.root}::${this.options.editTarget}` : null;
  }

  dispose() {
    if (this.disposed) return;
    this.disposed = true;
    if (this.reloadTimer) clearTimeout(this.reloadTimer);
    this.initAc?.abort();
    this.checking?.abort();
    this.previewing?.abort();
    for (const d of this.disposables) d.dispose();
    this.disposables = [];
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
    let setupScript = this.editor.setupScript(vscode.Uri.file(path.join(this.options.root, "package.xml")));
    if (!setupScript) {
      const localSetup = path.join(this.options.root, "install", "setup.bash");
      if (fs.existsSync(localSetup)) setupScript = localSetup;
    }
    if (setupScript) {
      const res = await this.editor.env.get(setupScript);
      if (res.env) return { env: res.env, setupScript };
    }
    return { env: process.env, setupScript };
  }

  private unsavedFiles(): Record<string, string> {
    return collectUnsavedProjectFiles(this.options.root, vscode.workspace.textDocuments);
  }

  // The rows with what kind each is (hardware, params, message...) and the header of each that is in the project, for
  // the webview to colour and open: read from the project's own headers, unsaved text first
  private tagged(rows: SpecTypeRow[]): SpecTypeRow[] {
    const unsaved = this.unsavedFiles();
    const declared = new Map<string, "hardware" | "params">();
    const found = new Set<string>();
    for (const rel of ownHeaders(rows)) {
      if (!isUnderProjectRoot(this.options.root, rel)) continue;
      let text = unsaved[rel];
      if (text === undefined) {
        try {
          text = fs.readFileSync(path.resolve(this.options.root, rel), "utf8");
        } catch {
          continue;
        }
      }
      found.add(rel);
      for (const [cpp, tag] of declaredParams(text)) if (!declared.has(cpp)) declared.set(cpp, tag);
    }
    return tagTypes(rows, declared, found);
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
    if (msg.type === "pageError") {
      this.pageErrors.push(msg.message);
      this.editor.log.appendLine(`${this.panel.title}: symbol editor page: ${msg.message}\n${msg.stack}`);
      return;
    }
    if (msg.type === "ready") {
      await this.initializeWebview();
      return;
    }
    if (msg.type === "check") {
      await this.runCheck(msg.seq, msg.spec, msg.renames, Boolean(msg.subView));
      return;
    }
    if (msg.type === "previewApply") {
      await this.runPreviewApply(msg.seq, msg.spec, msg.renames ?? []);
      return;
    }
    if (msg.type === "apply") {
      await this.runApply(msg.spec, msg.renames ?? [], msg.buildAfter);
      return;
    }
    if (msg.type === "reloadFromSource") {
      await this.reloadFromSource();
      return;
    }
    if (msg.type === "dirtyState") {
      this.webviewDirty = msg.dirty;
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
    if (msg.type === "openSource") {
      await this.openPrimarySource();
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

  private scheduleExternalReload(): void {
    if (this.reloadTimer) clearTimeout(this.reloadTimer);
    this.reloadTimer = setTimeout(() => {
      this.reloadTimer = undefined;
      if (this.disposed || this.applying) return;
      if (this.webviewDirty) {
        if (this.editSourceFile) this.post({ type: "externalChange", file: this.editSourceFile });
      } else {
        void this.reloadFromSource();
      }
    }, RELOAD_DEBOUNCE_MS);
  }

  private async loadEditTargetFromShow(env: NodeJS.ProcessEnv, signal: AbortSignal): Promise<LoadedEditState | null> {
    const target = this.options.editTarget;
    if (!target) return null;
    const hash = target.indexOf("#");
    const relFile = hash >= 0 ? target.slice(0, hash) : target;
    const wantName = hash >= 0 ? target.slice(hash + 1) : "";
    const unsaved = this.unsavedFiles();
    const showRes = await this.editor.specClient.show(this.options.root, env, target, unsaved, signal);
    if (!showRes.ok) {
      // Fall back to manifest if available (e.g. file moved or unreadable)
      if (this.options.fallbackManifest) {
        return {
          mode: "symbol",
          spec: manifestBlockToSpec(this.options.fallbackManifest),
          where: {},
          sourceFile: isUnderProjectRoot(this.options.root, relFile) ? relFile : null,
          sourceLine: this.options.fallbackManifest.source?.line ?? 1,
          readOnly: true,
          readOnlyReason: showRes.error,
          fromManifest: true,
        };
      }
      this.post({ type: "error", message: showRes.error });
      return null;
    }
    const items = wantName ? showRes.data.items.filter((i) => i.name === wantName) : showRes.data.items;
    const item = items[0] ?? showRes.data.items[0];
    if (!item) {
      if (this.options.fallbackManifest) {
        return {
          mode: "symbol",
          spec: manifestBlockToSpec(this.options.fallbackManifest),
          where: {},
          sourceFile: isUnderProjectRoot(this.options.root, relFile) ? relFile : null,
          sourceLine: this.options.fallbackManifest.source?.line ?? 1,
          readOnly: true,
          readOnlyReason: `No registration found in ${target}.`,
          fromManifest: true,
        };
      }
      this.post({ type: "error", message: `No registration found for ${target}.` });
      return null;
    }

    const mode: SpecEditorMode = isBlockKind(item.kind) ? "symbol" : "type";
    this.editSourceFile = item.file || relFile;
    this.editSourceLine = item.line || 1;

    if (item.readable && item.spec) {
      return {
        mode,
        spec: item.spec,
        where: item.where ?? {},
        sourceFile: this.editSourceFile,
        sourceLine: this.editSourceLine,
        readOnly: false,
        readOnlyReason: null,
        fromManifest: false,
      };
    }

    // Unreadable registration -> read-only fallback with `why` (and manifest view for blocks!)
    let mblock = this.options.fallbackManifest;
    if (!mblock && isBlockKind(item.kind)) {
      const mres = await runManifest(this.options.root, env, signal);
      mblock = mres.manifest?.blocks.get(item.name);
    }
    const fallbackSpec: Record<string, unknown> = mblock
      ? manifestBlockToSpec(mblock)
      : { fw_spec: "1.3", kind: item.kind, name: item.name, file: item.file };
    return {
      mode,
      spec: fallbackSpec,
      where: item.where ?? {},
      sourceFile: this.editSourceFile,
      sourceLine: this.editSourceLine,
      readOnly: true,
      readOnlyReason: item.why ?? "This registration is read-only.",
      fromManifest: Boolean(mblock),
    };
  }

  async reloadFromSource(): Promise<void> {
    if (this.disposed || !this.options.editTarget) return;
    const { env } = await this.resolveEnv();
    const ac = new AbortController();
    const loaded = await this.loadEditTargetFromShow(env, ac.signal);
    if (!loaded || this.disposed) return;
    this.webviewDirty = false;
    this.post({
      type: "reloaded",
      spec: loaded.spec,
      where: loaded.where,
      readOnly: loaded.readOnly,
      readOnlyReason: loaded.readOnlyReason,
      fromManifest: loaded.fromManifest,
    });
    if (!loaded.readOnly) {
      await this.runCheck(0, loaded.spec, []);
    }
  }

  private async initializeWebview(): Promise<void> {
    this.initAc?.abort();
    const ac = new AbortController();
    this.initAc = ac;
    const { env } = await this.resolveEnv();
    if (this.disposed || ac.signal.aborted) return;

    const unsaved = this.unsavedFiles();
    const cachedTypes =
      Object.keys(unsaved).length === 0 ? this.editor.specClient.cachedTypes(this.options.root, env) : null;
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

    // Load edit target (or read-only external manifest) BEFORE posting `init`
    let loadedEdit: LoadedEditState | null = null;
    if (this.options.editTarget) {
      loadedEdit = await this.loadEditTargetFromShow(env, ac.signal);
      if (this.disposed || ac.signal.aborted) return;
      if (!loadedEdit) {
        this.ready = true;
        return;
      }
    } else if (this.options.fallbackManifest && this.options.readOnlyReason) {
      loadedEdit = {
        mode: "symbol",
        spec: manifestBlockToSpec(this.options.fallbackManifest),
        where: {},
        sourceFile: null,
        sourceLine: this.options.externalSource?.line ?? 1,
        readOnly: true,
        readOnlyReason: this.options.readOnlyReason,
        fromManifest: true,
      };
    }

    let initialTypes = cachedTypes?.types ?? [];
    let initialServices = cachedTypes?.services ?? [];
    let typesResolvedInInit = false;

    if (!cachedTypes) {
      const raced = await Promise.race([
        typesPromise.then((res) => ({ kind: "done" as const, res })),
        new Promise<{ kind: "timeout" }>((resolve) =>
          setTimeout(() => resolve({ kind: "timeout" }), INIT_TYPES_WAIT_MS),
        ),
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
    const effectiveMode: SpecEditorMode = loadedEdit ? loadedEdit.mode : this.options.mode;
    const initialSpec = loadedEdit ? loadedEdit.spec : (this.options.initialSpec ?? defaultSpecForKind(defaultKind));

    if (loadedEdit && !this.options.title) {
      const nm = typeof initialSpec.name === "string" && initialSpec.name ? initialSpec.name : "Block";
      this.panel.title = loadedEdit.readOnly ? `${nm} (Read-only)` : `Edit ${nm}`;
    }

    this.post({
      type: "init",
      mode: effectiveMode,
      schema: this.schema,
      spec: initialSpec,
      types: this.tagged(initialTypes),
      services: initialServices,
      packageName: pkg,
      newerMinor: schemaRes.data.version.newerMinor,
      robotHardware: this.options.robotHardware,
      editMode: Boolean(loadedEdit),
      editTarget: this.options.editTarget ?? null,
      sourceFile: loadedEdit?.sourceFile ?? this.options.externalSource?.file ?? null,
      sourceLine: loadedEdit?.sourceLine ?? this.options.externalSource?.line ?? 1,
      where: loadedEdit?.where ?? {},
      readOnly: loadedEdit?.readOnly ?? false,
      readOnlyReason: loadedEdit?.readOnlyReason ?? null,
      fromManifest: loadedEdit?.fromManifest ?? false,
    });
    this.ready = true;

    if (!typesResolvedInInit) {
      void typesPromise.then((res) => {
        if (this.disposed || ac.signal.aborted || !res.ok) return;
        this.post({ type: "types", types: this.tagged(res.data.types), services: res.data.services });
      });
    }
    void runManifest(this.options.root, env, ac.signal).then(({ manifest }) => {
      if (this.disposed || ac.signal.aborted || !manifest) return;
      this.post({ type: "plugins", plugins: filePlugins(manifest.blocks.values()) });
    });
    if (!loadedEdit?.readOnly) {
      await this.runCheck(0, initialSpec, []);
    }
  }

  private async runCheck(
    seq: number,
    rawSpec: Record<string, unknown>,
    renames?: SpecRenamePair[],
    subView = false,
  ): Promise<void> {
    if (!this.schema) return;
    this.checking?.abort();
    const ac = new AbortController();
    this.checking = ac;
    const { env } = await this.resolveEnv();
    const spec = filterSpecBySchema(rawSpec, this.schema);
    const unsaved = this.unsavedFiles();
    const editArg =
      this.options.editTarget && !subView ? { target: this.options.editTarget, renames: renames ?? [] } : undefined;
    const res = await this.editor.specClient.check(this.options.root, env, spec, unsaved, ac.signal, editArg);
    if (ac.signal.aborted || this.disposed) return;
    if (res.ok) {
      this.post({ type: "checked", seq, result: res.data, error: null });
    } else {
      this.post({ type: "checked", seq, result: null, error: res.error });
    }
  }

  private async runPreviewApply(
    seq: number,
    rawSpec: Record<string, unknown>,
    renames: SpecRenamePair[],
  ): Promise<void> {
    if (!this.schema || !this.options.editTarget) return;
    this.previewing?.abort();
    const ac = new AbortController();
    this.previewing = ac;
    const { env } = await this.resolveEnv();
    const spec = filterSpecBySchema(rawSpec, this.schema);
    const snap = snapshotOpenProjectDocs(this.options.root);
    const res = await this.editor.specClient.apply(
      this.options.root,
      env,
      this.options.editTarget,
      spec,
      renames,
      snap.unsaved,
      ac.signal,
    );
    if (ac.signal.aborted || this.disposed) return;
    if (!res.ok) {
      this.post({ type: "applyPreview", seq, plan: null, diffs: [], error: res.error });
      return;
    }
    const readFile = (rel: string): string | null => {
      const unsaved = snap.unsaved[rel];
      if (unsaved !== undefined) return unsaved;
      const abs = resolveSafeProjectPath(this.options.root, rel);
      if (!abs) return null;
      try {
        return fs.readFileSync(abs, "utf8");
      } catch {
        return null;
      }
    };
    // Also preview synchronized *.graph.layout.json diffs
    const layoutReplacements = new Map<string, { before: string; after: string }>();
    if (res.data.renames.ports.length > 0 && res.data.renames.instances) {
      const prefix = res.data.renames.prefix ?? "";
      for (const [graphRel, insts] of Object.entries(res.data.renames.instances)) {
        const layoutRel = layoutPath(graphRel);
        const before = readFile(layoutRel);
        if (before === null) continue;
        const after = renameLayoutText(before, new Set(insts), res.data.renames.ports, prefix);
        if (after !== null && after !== before) {
          layoutReplacements.set(layoutRel, { before, after });
        }
      }
    }
    const diffs = buildEditPlanDiffs(res.data, readFile, layoutReplacements);
    this.post({ type: "applyPreview", seq, plan: res.data, diffs, error: null });
  }

  private async runApply(
    rawSpec: Record<string, unknown>,
    renames: SpecRenamePair[],
    buildAfter: boolean,
  ): Promise<void> {
    if (!this.schema || !this.options.editTarget) {
      this.post({ type: "error", message: "Edit target is not loaded." });
      return;
    }
    const spec = filterSpecBySchema(rawSpec, this.schema);
    const { env, setupScript } = await this.resolveEnv();

    this.applying = true;
    try {
      let appliedPlan: SpecApplyResult | null = null;
      let appliedEdited: string[] = [];
      let appliedCreated: string[] = [];

      for (let attempt = 0; attempt < 2; attempt++) {
        const snap = snapshotOpenProjectDocs(this.options.root);
        const ac = new AbortController();
        const planRes = await this.editor.specClient.apply(
          this.options.root,
          env,
          this.options.editTarget,
          spec,
          renames,
          snap.unsaved,
          ac.signal,
        );
        if (!planRes.ok) {
          this.post({ type: "error", message: planRes.error });
          return;
        }
        const applied = await applySpecPlan(this.options.root, planRes.data, snap.versions, snap.dirtyBefore);
        if (applied.ok) {
          appliedPlan = planRes.data;
          appliedEdited = applied.edited;
          appliedCreated = applied.created;
          break;
        }
        if (!applied.stale || attempt === 1) {
          this.post({ type: "error", message: applied.error });
          return;
        }
      }
      if (!appliedPlan) return;

      this.webviewDirty = false;
      this.editor.specClient.invalidateTypes();
      this.editor.library?.refresh();

      // Reload fresh spec & `where` coordinates from disk/open buffers so rename origins reset cleanly
      const reloaded = await this.loadEditTargetFromShow(env, new AbortController().signal);
      const nextSpec = reloaded?.spec ?? spec;
      const nextWhere = reloaded?.where ?? {};
      this.post({
        type: "applied",
        edited: appliedEdited,
        created: appliedCreated,
        plan: appliedPlan,
        spec: nextSpec,
        where: nextWhere,
      });

      await this.options.onApplied?.(nextSpec, appliedPlan);
      await this.runCheck(0, nextSpec, []);

      if (buildAfter) {
        const steps = this.buildSteps(setupScript);
        const primaryAbs = this.editSourceFile ? resolveSafeProjectPath(this.options.root, this.editSourceFile) : null;
        const name = typeof nextSpec.name === "string" && nextSpec.name ? nextSpec.name : "Block";
        const built =
          appliedPlan.level === "listed" && primaryAbs
            ? await offerBuild(name, primaryAbs, steps, appliedPlan.added)
            : await buildProject(steps);
        if (built) {
          this.editor.library?.refresh();
          await this.options.onBuilt?.(nextSpec, {
            wrote: [...appliedCreated, ...appliedEdited],
            added: appliedPlan.added,
            left: appliedPlan.unmodified_notes,
          });
        }
      }
    } finally {
      this.applying = false;
    }
  }

  private async openPrimarySource(): Promise<void> {
    if (this.editSourceFile && isUnderProjectRoot(this.options.root, this.editSourceFile)) {
      await this.openProjectFile(this.editSourceFile, this.editSourceLine, 1);
      return;
    }
    if (this.options.externalSource?.file && fs.existsSync(this.options.externalSource.file)) {
      await this.openFile(this.options.externalSource.file, this.options.externalSource.line, 1);
      return;
    }
    this.post({ type: "error", message: "No source file available for this item." });
  }

  private async refreshTypes(): Promise<void> {
    const { env } = await this.resolveEnv();
    const ac = new AbortController();
    const res = await this.editor.specClient.types(this.options.root, env, this.unsavedFiles(), ac.signal);
    if (res.ok) {
      this.post({ type: "types", types: this.tagged(res.data.types), services: res.data.services });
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

    // Compute cross-file creates + build edits (`CMakeLists.txt`, `package.xml`) against open docs and apply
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

  openEditTarget(
    root: string,
    target: string,
    extra?: Partial<Omit<OpenSpecOptions, "root" | "mode" | "editTarget">>,
  ): SpecEditorSession {
    const key = `${root}::${target}`;
    for (const s of this.openSessions) {
      if (s.editKey === key) {
        s.reveal();
        return s;
      }
    }
    const hash = target.indexOf("#");
    const name = hash >= 0 ? target.slice(hash + 1) : path.basename(target);
    return this.open({
      root,
      mode: "symbol",
      editTarget: target,
      title: extra?.title ?? `Edit ${name}`,
      ...extra,
    });
  }

  openReadOnlyManifest(
    root: string,
    block: ManifestBlock,
    reason: string,
    extra?: Partial<Omit<OpenSpecOptions, "root" | "mode" | "fallbackManifest" | "readOnlyReason">>,
  ): SpecEditorSession {
    return this.open({
      root,
      mode: "symbol",
      fallbackManifest: block,
      readOnlyReason: reason,
      title: extra?.title ?? `${block.name} (Read-only)`,
      ...extra,
    });
  }

  openForLibraryEntry(item: LibraryEntry): SpecEditorSession | null {
    if (!item.file || !isUnderProjectRoot(item.root, item.file)) {
      void vscode.window.showWarningMessage(`Cannot open '${item.name}': no source file inside the project.`);
      return null;
    }
    return this.openEditTarget(item.root, `${item.file}#${item.name}`, {
      title: item.readable ? `Edit ${item.name}` : `${item.name} (Read-only)`,
    });
  }

  dispose() {
    for (const s of [...this.openSessions]) {
      s.panel.dispose();
    }
    this.openSessions.clear();
  }
}
