// VS Code's API as far as the extension uses it, in memory: host.ts runs the real extension with it, and esbuild puts
// it in place of "vscode". What VS Code would ask the user, `answers` answers (host.ts sets them).
import * as fs from "node:fs";
import * as path from "node:path";

// ---- Events and values ----

export class Disposable {
  constructor(private readonly end: () => unknown) {}
  dispose() {
    this.end();
  }
}
const nothing = () => new Disposable(() => undefined);

export class EventEmitter<T> {
  private readonly listeners = new Set<(e: T) => unknown>();
  readonly event = (listener: (e: T) => unknown) => {
    this.listeners.add(listener);
    return new Disposable(() => this.listeners.delete(listener));
  };
  fire(e: T) {
    for (const l of [...this.listeners]) l(e);
  }
  dispose() {
    this.listeners.clear();
  }
}

export class Position {
  constructor(
    readonly line: number,
    readonly character: number,
  ) {}
}
export class Range {
  readonly start: Position;
  readonly end: Position;
  constructor(start: Position | number, end: Position | number, endLine?: number, endCharacter?: number) {
    this.start = start instanceof Position ? start : new Position(start, end as number);
    this.end = end instanceof Position ? end : new Position(endLine!, endCharacter!);
  }
}
export class Selection extends Range {}

export class Uri {
  private constructor(
    readonly scheme: string,
    readonly authority: string,
    readonly path: string,
    readonly query: string,
    readonly fragment: string,
  ) {}
  static file(file: string) {
    return new Uri("file", "", path.resolve(file), "", "");
  }
  static parse(text: string) {
    const [, scheme, authority, at, query, fragment] =
      /^([a-z][\w+.-]*):(?:\/\/([^/?#]*))?([^?#]*)(?:\?([^#]*))?(?:#(.*))?$/i.exec(text) ?? [];
    if (!scheme) throw new Error(`not a URI: ${text}`);
    return new Uri(scheme, authority ?? "", decodeURIComponent(at), query ?? "", fragment ?? "");
  }
  static from(p: { scheme: string; authority?: string; path?: string; query?: string; fragment?: string }) {
    return new Uri(p.scheme, p.authority ?? "", p.path ?? "", p.query ?? "", p.fragment ?? "");
  }
  static joinPath(base: Uri, ...parts: string[]) {
    return new Uri(base.scheme, base.authority, path.posix.join(base.path, ...parts), base.query, base.fragment);
  }
  get fsPath() {
    return this.path;
  }
  toString() {
    const end = (this.query && `?${this.query}`) + (this.fragment && `#${this.fragment}`);
    return `${this.scheme}://${this.authority}${encodeURI(this.path)}${end}`;
  }
}

export class RelativePattern {
  readonly baseUri: Uri;
  constructor(
    base: Uri | { uri: Uri },
    readonly pattern: string,
  ) {
    this.baseUri = base instanceof Uri ? base : base.uri;
  }
}

export class ThemeIcon {
  constructor(readonly id: string) {}
}
export class TreeItem {
  constructor(
    readonly label: string,
    readonly collapsibleState?: number,
  ) {}
}
export class CodeLens {
  constructor(
    readonly range: Range,
    readonly command?: unknown,
  ) {}
}
export class Diagnostic {
  code?: unknown;
  source?: string;
  constructor(
    readonly range: Range,
    readonly message: string,
    readonly severity = 0,
  ) {}
}
export class TabInputCustom {
  constructor(
    readonly uri: Uri,
    readonly viewType: string,
  ) {}
}
export class TabInputWebview {
  constructor(readonly viewType: string) {}
}

export const ViewColumn = { Active: -1, Beside: -2, One: 1, Two: 2 };
export const DiagnosticSeverity = { Error: 0, Warning: 1, Information: 2, Hint: 3 };
export const ExtensionMode = { Production: 1, Development: 2, Test: 3 };
export const TreeItemCollapsibleState = { None: 0, Collapsed: 1, Expanded: 2 };
export const QuickPickItemKind = { Separator: -1, Default: 0 };
export const ProgressLocation = { SourceControl: 1, Window: 10, Notification: 15 };
export const TextEditorRevealType = { Default: 0, InCenter: 1 };

// ---- Documents ----

const changed = new EventEmitter<{ document: TextDocument; contentChanges: unknown[] }>();
const saved = new EventEmitter<TextDocument>();

export class TextDocument {
  version = 1;
  isDirty = false;
  readonly isUntitled = false;
  readonly languageId = "yaml";
  private before: string[] = []; // what undo goes back to
  private after: string[] = []; // and redo
  constructor(
    readonly uri: Uri,
    private text: string,
  ) {}
  get fileName() {
    return this.uri.fsPath;
  }
  get lineCount() {
    return this.text.split("\n").length;
  }
  getText(range?: Range) {
    return range ? this.text.slice(this.offsetAt(range.start), this.offsetAt(range.end)) : this.text;
  }
  offsetAt(at: Position) {
    const lines = this.text.split("\n");
    if (at.line >= lines.length) return this.text.length;
    const start = lines.slice(0, at.line).reduce((n, l) => n + l.length + 1, 0);
    return start + Math.min(at.character, lines[at.line].length);
  }
  positionAt(offset: number) {
    const lines = this.text.slice(0, offset).split("\n");
    return new Position(lines.length - 1, lines[lines.length - 1].length);
  }
  lineAt(line: number) {
    const text = this.text.split("\n")[line];
    return { text, lineNumber: line, range: new Range(line, 0, line, text.length) };
  }
  save() {
    fs.writeFileSync(this.fileName, this.text);
    this.isDirty = false;
    saved.fire(this);
    return Promise.resolve(true);
  }
  // Not VS Code's: what its edits, undo and redo do
  become(text: string) {
    if (text === this.text) return;
    this.before.push(this.text);
    this.after = [];
    this.show(text);
  }
  step(back: boolean) {
    const [from, to] = back ? [this.before, this.after] : [this.after, this.before];
    const text = from.pop();
    if (text === undefined) return;
    to.push(this.text);
    this.show(text);
  }
  private show(text: string) {
    this.text = text;
    this.version++;
    this.isDirty = true;
    changed.fire({ document: this, contentChanges: [{ text }] });
  }
}

export class WorkspaceEdit {
  readonly parts: { uri: Uri; range: Range; text: string }[] = [];
  readonly files: { uri: Uri; text: string }[] = [];
  replace(uri: Uri, range: Range, text: string) {
    this.parts.push({ uri, range, text });
  }
  insert(uri: Uri, at: Position, text: string) {
    this.replace(uri, new Range(at, at), text);
  }
  createFile(uri: Uri, options?: { contents?: Uint8Array }) {
    this.files.push({ uri, text: Buffer.from(options?.contents ?? []).toString("utf8") });
  }
}

// ---- The workspace ----

const documents = new Map<string, TextDocument>();
const settings = new Map<string, unknown>();
export const root = { dir: "" }; // the one folder open in the window

// "**/*.tree.yaml", "a.layout.json", "{build,install}/**": what the extension asks for
function globRegExp(glob: string): RegExp {
  const out = glob.replace(/\*\*\/|\*\*|\*|\?|\{[^}]*\}|[.+^$()|[\]\\]/g, (m) => {
    if (m === "**/") return "(?:.*/)?";
    if (m === "**") return ".*";
    if (m === "*") return "[^/]*";
    if (m === "?") return "[^/]";
    if (m.startsWith("{")) {
      const each = m.slice(1, -1).split(",");
      return `(?:${each.map((e) => globRegExp(e).source.slice(1, -1)).join("|")})`;
    }
    return "\\" + m;
  });
  return new RegExp(`^${out}$`);
}

function filesUnder(dir: string, glob: string): string[] {
  let names: string[];
  try {
    names = fs.readdirSync(dir, { recursive: true, encoding: "utf8" });
  } catch {
    return [];
  }
  const match = globRegExp(glob);
  return names.filter((n) => match.test(n)).map((n) => path.join(dir, n));
}

class FileSystemWatcher {
  private readonly events = [new EventEmitter<Uri>(), new EventEmitter<Uri>(), new EventEmitter<Uri>()];
  readonly onDidCreate = this.events[0].event;
  readonly onDidChange = this.events[1].event;
  readonly onDidDelete = this.events[2].event;
  private seen: Map<string, string>;
  private readonly timer: NodeJS.Timeout;
  constructor(
    private readonly dir: string,
    private readonly glob: string,
  ) {
    this.seen = this.look();
    this.timer = setInterval(() => this.compare(), 250);
  }
  dispose() {
    clearInterval(this.timer);
  }
  private look() {
    const now = new Map<string, string>();
    for (const f of filesUnder(this.dir, this.glob)) {
      const s = fs.statSync(f, { throwIfNoEntry: false });
      if (s) now.set(f, `${s.mtimeMs} ${s.size} ${s.ino}`);
    }
    return now;
  }
  private compare() {
    const was = this.seen;
    this.seen = this.look();
    for (const [f, stamp] of this.seen) {
      if (!was.has(f)) this.events[0].fire(Uri.file(f));
      else if (was.get(f) !== stamp) this.events[1].fire(Uri.file(f));
    }
    for (const f of was.keys()) if (!this.seen.has(f)) this.events[2].fire(Uri.file(f));
  }
}

const folder = () => ({ uri: Uri.file(root.dir), name: path.basename(root.dir), index: 0 });

export const workspace = {
  get workspaceFolders() {
    return [folder()];
  },
  get textDocuments() {
    return [...documents.values()];
  },
  getWorkspaceFolder: (uri: Uri) => (uri.fsPath.startsWith(root.dir + "/") ? folder() : undefined),
  getConfiguration: (section: string) => ({
    get: (key: string, otherwise?: unknown) => settings.get(`${section}.${key}`) ?? otherwise,
  }),
  openTextDocument(uri: Uri) {
    const open = documents.get(uri.toString()) ?? new TextDocument(uri, fs.readFileSync(uri.fsPath, "utf8"));
    documents.set(uri.toString(), open);
    return Promise.resolve(open);
  },
  async applyEdit(edit: WorkspaceEdit) {
    for (const f of edit.files) {
      fs.mkdirSync(path.dirname(f.uri.fsPath), { recursive: true });
      fs.writeFileSync(f.uri.fsPath, f.text);
    }
    for (const at of new Set(edit.parts.map((p) => p.uri.toString()))) {
      const doc = await workspace.openTextDocument(Uri.parse(at));
      const parts = edit.parts
        .filter((p) => p.uri.toString() === at)
        .map((p) => ({ from: doc.offsetAt(p.range.start), to: doc.offsetAt(p.range.end), text: p.text }))
        .sort((a, b) => b.from - a.from);
      doc.become(parts.reduce((text, p) => text.slice(0, p.from) + p.text + text.slice(p.to), doc.getText()));
    }
    return true;
  },
  createFileSystemWatcher: (pattern: RelativePattern | string) =>
    typeof pattern === "string"
      ? new FileSystemWatcher(root.dir, pattern)
      : new FileSystemWatcher(pattern.baseUri.fsPath, pattern.pattern),
  findFiles: (glob: string | RelativePattern, but?: string) => {
    const [dir, pattern] = typeof glob === "string" ? [root.dir, glob] : [glob.baseUri.fsPath, glob.pattern];
    const out = but ? globRegExp(but) : null;
    return Promise.resolve(
      filesUnder(dir, pattern)
        .filter((f) => !out?.test(path.relative(dir, f)))
        .map((f) => Uri.file(f)),
    );
  },
  fs: {
    createDirectory: (uri: Uri) => fs.promises.mkdir(uri.fsPath, { recursive: true }),
    writeFile: (uri: Uri, data: Uint8Array) => fs.promises.writeFile(uri.fsPath, data),
  },
  registerTextDocumentContentProvider: nothing,
  onDidChangeTextDocument: changed.event,
  onDidSaveTextDocument: saved.event,
  onDidChangeConfiguration: new EventEmitter<unknown>().event,
  onDidChangeWorkspaceFolders: new EventEmitter<unknown>().event,
};

// ---- The window ----

type Row = string | { label: string; kind?: number };
export const answers = {
  // The place of the row picked; undefined: Escape
  pick: (_title: string, _rows: Row[]): number | undefined => undefined,
  // What is typed; undefined: Escape
  type: (_prompt: string, _problem: (value: string) => string | null, _value: string): string | undefined => undefined,
  // Which button of a message
  press: (_message: string, _buttons: string[]): string | undefined => undefined,
  log: (_channel: string, _line: string): void => undefined,
};

class QuickPick {
  title = "";
  placeholder = "";
  value = "";
  busy = false;
  items: Row[] = [];
  activeItems: Row[] = [];
  selectedItems: Row[] = [];
  private readonly accepted = new EventEmitter<void>();
  private readonly hidden = new EventEmitter<void>();
  readonly onDidAccept = this.accepted.event;
  readonly onDidHide = this.hidden.event;
  readonly onDidChangeValue = new EventEmitter<string>().event;
  readonly onDidChangeActive = new EventEmitter<Row[]>().event;
  readonly onDidChangeSelection = new EventEmitter<Row[]>().event;
  readonly onDidTriggerItemButton = new EventEmitter<unknown>().event;
  show() {
    setTimeout(() => {
      const n = answers.pick(this.title || this.placeholder, this.items);
      if (n === undefined) return this.hidden.fire();
      this.selectedItems = [this.items[n]];
      this.accepted.fire();
    }, 20);
  }
  hide() {
    this.hidden.fire();
  }
  dispose() {}
}

export class WebviewPanel {
  active = true;
  visible = true;
  title = "";
  readonly viewColumn = ViewColumn.One;
  private readonly received = new EventEmitter<unknown>();
  private readonly closed = new EventEmitter<void>();
  readonly onDidDispose = this.closed.event;
  readonly onDidChangeViewState = new EventEmitter<unknown>().event;
  readonly webview = {
    html: "",
    options: {},
    cspSource: "'self'",
    asWebviewUri: (uri: Uri) => `/dist/${path.basename(uri.fsPath)}`,
    postMessage: (message: unknown) => {
      this.send(message);
      return Promise.resolve(true);
    },
    onDidReceiveMessage: this.received.event,
  };
  // Not VS Code's: the page's end of it (host.ts)
  send: (message: unknown) => void = () => undefined;
  receive(message: unknown) {
    this.received.fire(message);
  }
  reveal() {}
  dispose() {
    this.closed.fire();
  }
}

export const editors = new Map<string, { resolveCustomTextEditor(doc: TextDocument, panel: WebviewPanel): void }>();
const tab = { input: undefined as unknown };
const message = (text: string, ...rest: unknown[]) =>
  Promise.resolve(
    answers.press(
      text,
      rest.filter((r) => typeof r === "string"),
    ),
  );

export const window = {
  tabGroups: {
    all: [{ viewColumn: ViewColumn.One, tabs: [] }],
    activeTabGroup: { activeTab: tab },
    onDidChangeTabs: nothing,
    onDidChangeTabGroups: nothing,
  },
  activeTextEditor: undefined,
  showInformationMessage: message,
  showWarningMessage: message,
  showErrorMessage: message,
  async showQuickPick(
    rows: Row[] | Promise<Row[]>,
    options?: { title?: string; placeHolder?: string; canPickMany?: boolean },
  ) {
    const all = (await rows).filter((r) => typeof r === "string" || r.kind !== QuickPickItemKind.Separator);
    const n = answers.pick(options?.title ?? options?.placeHolder ?? "", all);
    return n === undefined ? undefined : options?.canPickMany ? [all[n]] : all[n];
  },
  async showInputBox(options?: {
    prompt?: string;
    value?: string;
    validateInput?: (value: string) => string | null | undefined | Promise<string | null | undefined>;
  }) {
    const typed = answers.type(options?.prompt ?? "", () => null, options?.value ?? "");
    if (typed === undefined) return undefined;
    return (await options?.validateInput?.(typed)) ? undefined : typed; // Enter does nothing then; the next is Escape
  },
  showOpenDialog: () => Promise.resolve(undefined),
  showSaveDialog: () => Promise.resolve(undefined),
  showWorkspaceFolderPick: () => Promise.resolve(folder()),
  createQuickPick: () => new QuickPick(),
  createOutputChannel: (name: string) => ({
    append: (text: string) => answers.log(name, text),
    appendLine: (line: string) => answers.log(name, line),
    show() {},
    clear() {},
    dispose() {},
  }),
  createWebviewPanel: (_type: string, title: string) => Object.assign(new WebviewPanel(), { title }),
  createTerminal: () => ({ show() {}, sendText() {}, dispose() {} }),
  registerCustomEditorProvider(type: string, provider: never) {
    editors.set(type, provider);
    return nothing();
  },
  registerTreeDataProvider: nothing,
  registerWebviewPanelSerializer: nothing,
  showTextDocument: (document: TextDocument) =>
    Promise.resolve({ document, selection: new Selection(0, 0, 0, 0), revealRange() {} }),
  withProgress: (_options: unknown, task: (progress: unknown, cancel: unknown) => unknown) =>
    task({ report() {} }, { isCancellationRequested: false, onCancellationRequested: new EventEmitter().event }),
};

export const languages = {
  createDiagnosticCollection: () => ({ set() {}, delete() {}, clear() {}, dispose() {} }),
  registerCodeLensProvider: nothing,
};
export const extensions = { getExtension: () => undefined };

// ---- Commands ----

const known = new Map<string, (...args: never[]) => unknown>();
export const commands = {
  registerCommand(name: string, run: (...args: never[]) => unknown) {
    known.set(name, run);
    return new Disposable(() => known.delete(name));
  },
  executeCommand: async (name: string, ...args: unknown[]) => known.get(name)?.(...(args as never[])),
};

// Not VS Code's: opens a file in the editor of its kind, as a double click in the Explorer does
export async function openWith(file: string, type: string): Promise<{ doc: TextDocument; panel: WebviewPanel }> {
  const doc = await workspace.openTextDocument(Uri.file(file));
  tab.input = new TabInputCustom(doc.uri, type);
  const panel = new WebviewPanel();
  editors.get(type)!.resolveCustomTextEditor(doc, panel);
  return { doc, panel };
}
