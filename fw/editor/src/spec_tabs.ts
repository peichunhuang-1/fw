// The tabs of the block editor, kept in the workspace's state: what opens each one again once the window has reloaded or
// stopped, and what it holds that no file has (no VS Code imports: unit-tested).
import type { RobotHardwareCandidate, SpecDraft, SpecEditorMode, SpecKind } from "../shared/spec_protocol";
import { parseSpecVersion, SPEC_MAJOR } from "../shared/spec_protocol";
import type { ManifestBlock } from "./manifest";

// What a tab is opened with, but for its opener's functions: those end with the window
export interface SpecTabOptions {
  root: string;
  mode: SpecEditorMode;
  initialKind?: SpecKind;
  initialSpec?: Record<string, unknown>;
  title?: string;
  robotHardware?: RobotHardwareCandidate[];
  // Of a block that is in a file, or that is not the project's and is only looked at
  editTarget?: string;
  fallbackManifest?: ManifestBlock;
  readOnlyReason?: string;
  externalSource?: { file: string; line: number };
}

export interface KeptTab {
  options: SpecTabOptions;
  draft: SpecDraft | null; // null: the tab is as it was opened
  source?: string; // of an edit: the spec its file gave, as JSON, which the draft is a change of
  at: number; // when this was last written down (ms since 1970)
}

// vscode.Memento, as far as it is used here
export interface TabState {
  keys(): readonly string[];
  get<T>(key: string): T | undefined;
  update(key: string, value: unknown): PromiseLike<void>;
}

const PREFIX = "fw.specTab.";
const WRITE_MS = 1_000; // every key that is typed is a change
const KEPT_MS = 7 * 24 * 60 * 60 * 1_000;

const isRecord = (v: unknown): v is Record<string, unknown> => typeof v === "object" && v !== null && !Array.isArray(v);
// The keys of a spec are those of its major version
const isSpec = (v: unknown) =>
  isRecord(v) && (v.fw_spec === undefined || parseSpecVersion(String(v.fw_spec))?.major === SPEC_MAJOR);

function isKeptTab(v: unknown): v is KeptTab {
  if (!isRecord(v) || !isRecord(v.options) || typeof v.options.root !== "string" || typeof v.at !== "number")
    return false;
  if (v.options.initialSpec !== undefined && !isSpec(v.options.initialSpec)) return false;
  if (v.draft === null) return true;
  if (!isRecord(v.draft) || !isSpec(v.draft.spec)) return false;
  const { newType } = v.draft;
  return newType === undefined || (isRecord(newType) && isRecord(newType.target) && isSpec(newType.spec));
}

export class SpecTabs {
  private readonly unwritten = new Map<string, KeptTab>();
  private timer: NodeJS.Timeout | undefined;

  constructor(
    private readonly state: TabState,
    private readonly failed: (error: unknown) => void,
    private readonly now: () => number = Date.now,
  ) {}

  ids(): string[] {
    const written = this.state.keys().flatMap((k) => (k.startsWith(PREFIX) ? [k.slice(PREFIX.length)] : []));
    return [...new Set([...written, ...this.unwritten.keys()])];
  }

  // undefined: there is none. null: another version of the editor wrote it, and this one cannot read it.
  get(id: string): KeptTab | null | undefined {
    const tab = this.unwritten.get(id) ?? this.state.get<unknown>(PREFIX + id);
    return tab === undefined ? undefined : isKeptTab(tab) ? tab : null;
  }

  // Written within WRITE_MS: what a window that stops loses is no more than that
  keep(id: string, tab: Omit<KeptTab, "at">) {
    this.unwritten.set(id, { ...tab, at: this.now() });
    this.timer ??= setTimeout(() => this.write(), WRITE_MS);
  }

  drop(id: string) {
    this.unwritten.delete(id);
    this.update(id, undefined);
  }

  // Of the tabs that did not come back with the window, those that held something and are not old. The others are
  // dropped.
  lost(ids: Iterable<string>): { id: string; tab: KeptTab; draft: SpecDraft }[] {
    return [...ids].flatMap((id) => {
      const tab = this.get(id);
      if (tab?.draft && this.now() - tab.at < KEPT_MS) return [{ id, tab, draft: tab.draft }];
      this.drop(id);
      return [];
    });
  }

  dispose() {
    clearTimeout(this.timer);
  }

  private write() {
    this.timer = undefined;
    for (const [id, tab] of this.unwritten) this.update(id, tab);
    this.unwritten.clear();
  }

  private update(id: string, tab: KeptTab | undefined) {
    this.state.update(PREFIX + id, tab).then(undefined, this.failed);
  }
}

// What a draft is, in the middle of a sentence
export function draftInWords(options: SpecTabOptions, draft: SpecDraft): string {
  const what = options.editTarget ? "the changes to" : `the new ${String(draft.spec.kind ?? "block")}`;
  return draft.spec.name ? `${what} '${String(draft.spec.name)}'` : what;
}
