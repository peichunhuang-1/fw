// Pure edit-mode helpers for Block Editor 2b.5 (explicit rename tracking, manifest fallback view,
// C++ registration CodeLens locator, and cross-file unified diff preview).
// Zero VS Code / Node-only imports so both extension host and React webview can share it cleanly.
import type { SourcePos, SpecApplyResult, SpecRenamePair, SpecTextEdit } from "./spec_protocol";
import { SPEC_VERSION } from "./spec_protocol";

export const ORIGIN_KEY = "__fwOrigin";

const PORT_ARRAY_KEYS = ["inputs", "outputs", "resources", "calls", "serves"] as const;
const FIELD_ARRAY_KEYS = ["fields", "request", "response"] as const;

export interface ManifestBlockLike {
  name: string;
  kind: string;
  bt_kind?: string;
  package?: string;
  inputs: {
    name: string;
    type: string;
    trigger?: "trigger" | "latest" | "sync";
    inout?: boolean;
    watchdog_ns?: number | null;
  }[];
  outputs: { name: string; type: string }[];
  calls: { name: string; request: string; response: string }[];
  serves: { name: string; request: string; response: string }[];
  resources: { name: string; type: string; file?: boolean }[];
  handlers?: {
    name: string;
    kind: string;
    triggers: string[];
    uses: { port: string; optional: boolean }[];
    emits: string[];
    calls: string[];
    resources: string[];
    emergency?: boolean;
    sync_timeout_ns?: number | null;
    sync_exact?: boolean;
    sync_slop_ns?: number | null;
  }[];
  options?: { reentrant?: boolean; threads?: number; restart_process?: boolean };
  ros?: { defaults?: Record<string, { topic?: string }>; tf_output?: boolean } | null;
  source?: { file: string; line: number } | null;
}

// ---- Renames: only those the user made, never guessed ----

function clonePlain<T>(v: T): T {
  return JSON.parse(JSON.stringify(v)) as T;
}

// Stamp original loaded names onto every port/field row so in-place renames emit explicit `renames`,
// whereas delete + add produces a new row without ORIGIN_KEY (not treated as a rename).
export function stampOriginalNames(spec: Record<string, unknown>): Record<string, unknown> {
  const out = clonePlain(spec);
  for (const key of [...PORT_ARRAY_KEYS, ...FIELD_ARRAY_KEYS]) {
    const arr = out[key];
    if (!Array.isArray(arr)) continue;
    out[key] = arr.map((item) => {
      if (!item || typeof item !== "object") return item;
      const obj = { ...(item as Record<string, unknown>) };
      if (typeof obj.name === "string" && obj.name.length > 0) {
        obj[ORIGIN_KEY] = obj.name;
      }
      return obj;
    });
  }
  return out;
}

// Recursively remove private UI tracking keys (`__fwOrigin`) before sending spec to `fw`.
export function stripOriginKeys(spec: Record<string, unknown>): Record<string, unknown> {
  const out: Record<string, unknown> = {};
  for (const [k, v] of Object.entries(spec)) {
    if (k === ORIGIN_KEY) continue;
    if (Array.isArray(v)) {
      out[k] = v.map((el) =>
        el && typeof el === "object" && !Array.isArray(el) ? stripOriginKeys(el as Record<string, unknown>) : el,
      );
    } else if (v && typeof v === "object") {
      out[k] = stripOriginKeys(v as Record<string, unknown>);
    } else {
      out[k] = v;
    }
  }
  return out;
}

// Collect explicit `{ from, to }` rename pairs from rows whose name changed from their stamped `__fwOrigin`.
export function computeExplicitRenames(spec: Record<string, unknown>): SpecRenamePair[] {
  const kind = typeof spec.kind === "string" ? spec.kind : "";
  const isService = kind === "service";
  const keys =
    kind === "params" || kind === "hardware" || kind === "type" || kind === "msg" || isService
      ? FIELD_ARRAY_KEYS
      : PORT_ARRAY_KEYS;
  const out: SpecRenamePair[] = [];
  for (const key of keys) {
    const arr = spec[key];
    if (!Array.isArray(arr)) continue;
    const prefix = isService ? (key === "request" ? "Request." : key === "response" ? "Response." : "") : "";
    for (const item of arr) {
      if (!item || typeof item !== "object") continue;
      const obj = item as Record<string, unknown>;
      const orig = typeof obj[ORIGIN_KEY] === "string" ? obj[ORIGIN_KEY] : "";
      const cur = typeof obj.name === "string" ? obj.name : "";
      if (orig && cur && orig !== cur) {
        out.push({ from: `${prefix}${orig}`, to: `${prefix}${cur}` });
      }
    }
  }
  return out;
}

// ---- Manifest -> Read-Only SpecView Fallback ----

export function manifestBlockToSpec(block: ManifestBlockLike): Record<string, unknown> {
  let kind = block.kind;
  if (block.bt_kind && block.bt_kind !== "none") {
    kind = block.bt_kind === "stateful" ? "bt_stateful" : block.bt_kind === "condition" ? "bt_condition" : "bt_action";
  } else if (block.ros?.tf_output) {
    kind = "tf_output";
  }
  const spec: Record<string, unknown> = {
    fw_spec: SPEC_VERSION,
    kind,
    name: block.name,
  };
  if (block.source?.file) spec.file = block.source.file;
  if (block.inputs.length > 0) {
    spec.inputs = block.inputs.map((p) => {
      const entry: Record<string, unknown> = {
        name: p.name,
        type: { id: p.type },
      };
      if (p.inout) entry.role = "inout";
      else if (p.trigger) entry.role = p.trigger;
      if (typeof p.watchdog_ns === "number" && p.watchdog_ns > 0) entry.watchdog = p.watchdog_ns;
      return entry;
    });
  }
  if (block.outputs.length > 0) {
    spec.outputs = block.outputs.map((p) => ({ name: p.name, type: { id: p.type } }));
  }
  if (block.resources.length > 0) {
    spec.resources = block.resources.map((r) => ({ name: r.name, type: { id: r.type }, access: "read" }));
  }
  if (block.calls.length > 0) {
    spec.calls = block.calls.map((c) => ({ name: c.name, srv: { id: c.request.replace(/_Request$/, "") } }));
  }
  if (block.serves.length > 0) {
    spec.serves = block.serves.map((s) => ({ name: s.name, srv: { id: s.request.replace(/_Request$/, "") } }));
  }
  if (block.handlers && block.handlers.length > 0) {
    spec.form = "class";
    // A manifest has the handlers of sync inputs as data handlers
    const pairs = (name: string | undefined) => block.inputs.some((p) => p.name === name && p.trigger === "sync");
    spec.handlers = block.handlers.map((h) => {
      const late = typeof h.sync_timeout_ns === "number";
      const sync = h.kind === "data" && pairs(h.triggers[0]);
      const out: Record<string, unknown> = {
        kind: h.emergency ? "emergency" : late ? "sync_timeout" : sync ? "sync" : h.kind,
        method: h.name,
      };
      if (h.triggers.length > 0) out.triggers = [...h.triggers];
      if (late) out.timeout = h.sync_timeout_ns;
      if (h.sync_exact) out.sync_exact = true;
      if (typeof h.sync_slop_ns === "number") out.sync_slop = h.sync_slop_ns;
      if (h.uses.length > 0) {
        out.uses = h.uses.map((u) => (u.optional ? { port: u.port, optional: true } : { port: u.port }));
      }
      if (h.emits.length > 0) out.emits = [...h.emits];
      return out;
    });
  }
  if (block.options) {
    const opts: Record<string, unknown> = {};
    if (block.options.reentrant) opts.reentrant = true;
    if (typeof block.options.threads === "number") opts.threads = block.options.threads;
    if (block.options.restart_process) opts.restart_process = true;
    if (Object.keys(opts).length > 0) spec.options = opts;
  }
  return spec;
}

// ---- Lightweight C++ Registration Macro Locator for CodeLens ----

export interface RegistrationLensHit {
  macro: string;
  name: string;
  line: number; // 0-based line number for vscode.Range
}

// Blank out // comments, /* ... */ comments, and string/char/raw-string literals (preserving newlines)
// so commented-out or literal macros are ignored, while respecting C++14 digit separators (1'000, 0xAB'CD).
export function blankCppCommentsAndStrings(text: string): string {
  const chars = [...text];
  const isHexDigit = (ch: string | undefined) => ch !== undefined && /^[0-9a-fA-F]$/.test(ch);
  const isWord = (ch: string | undefined) => ch !== undefined && /^[A-Za-z0-9_]$/.test(ch);
  for (let i = 0; i < chars.length; i++) {
    const c = chars[i];
    const next = chars[i + 1];
    if (c === "/" && next === "/") {
      while (i < chars.length && chars[i] !== "\n") {
        chars[i] = " ";
        i++;
      }
    } else if (c === "/" && next === "*") {
      chars[i] = " ";
      chars[i + 1] = " ";
      i += 2;
      while (i < chars.length) {
        if (chars[i] === "*" && chars[i + 1] === "/") {
          chars[i] = " ";
          chars[i + 1] = " ";
          i++;
          break;
        }
        if (chars[i] !== "\n") chars[i] = " ";
        i++;
      }
    } else if (
      c === '"' &&
      i > 0 &&
      chars[i - 1] === "R" &&
      (i === 1 ||
        !isWord(chars[i - 2]) ||
        chars[i - 2] === "u" ||
        chars[i - 2] === "U" ||
        chars[i - 2] === "L" ||
        chars[i - 2] === "8")
    ) {
      // C++11 raw string literal R"delim(...)delim" (may span multiple lines)
      let open = i + 1;
      while (open < chars.length && chars[open] !== "(" && chars[open] !== "\n") open++;
      if (open < chars.length && chars[open] === "(") {
        const delim = chars.slice(i + 1, open).join("");
        const endSeq = `)${delim}"`;
        chars[i] = " ";
        i++;
        while (i < chars.length) {
          if (chars.slice(i, i + endSeq.length).join("") === endSeq) {
            for (let k = 0; k < endSeq.length; k++) chars[i + k] = " ";
            i += endSeq.length - 1;
            break;
          }
          if (chars[i] !== "\n") chars[i] = " ";
          i++;
        }
      }
    } else if (c === '"' || c === "'") {
      // Skip C++14 digit separators like 1'000 or 0xAB'CD (but not u8'x')
      if (c === "'" && i > 0 && isHexDigit(chars[i - 1]) && !(i >= 2 && chars[i - 2] === "u" && chars[i - 1] === "8")) {
        continue;
      }
      const q = c;
      chars[i] = " ";
      i++;
      while (i < chars.length && chars[i] !== "\n") {
        if (chars[i] === "\\" && i + 1 < chars.length) {
          chars[i] = " ";
          chars[i + 1] = " ";
          i += 2;
          continue;
        }
        const cur = chars[i];
        chars[i] = " ";
        if (cur === q) break;
        i++;
      }
    }
  }
  return chars.join("");
}

function bareCppName(raw: string): string {
  const cleaned = raw.trim().replace(/^::/, "");
  const parts = cleaned.split("::");
  return parts[parts.length - 1] ?? cleaned;
}

// Find FW_REGISTER_*, FW_PARAMS, FW_HARDWARE, FW_ENUM declarations for VS Code CodeLens placement.
// Note: actual semantic parsing is ALWAYS done by `fw spec show`.
export function findRegistrationMacros(text: string): RegistrationLensHit[] {
  const blanked = blankCppCommentsAndStrings(text);
  const lines = blanked.split("\n");
  const rawHits: { macro: string; arg0: string; line: number }[] = [];
  const re = /\b(FW_REGISTER_[A-Z0-9_]+|FW_PARAMS|FW_HARDWARE|FW_ENUM)\s*\(\s*([A-Za-z_][A-Za-z0-9_:]*)/g;

  for (const [line, ln] of lines.entries()) {
    if (ln.trimStart().startsWith("#")) continue; // skip #define FW_REGISTER_...
    // Both groups always take part in a match
    for (const m of ln.matchAll(re)) rawHits.push({ macro: m[1]!, arg0: m[2]!, line });
  }

  // Collapse paired FW_REGISTER_TYPE(ns::Svc::Request, ...) + FW_REGISTER_TYPE(ns::Svc::Response, ...) into one service lens
  const out: RegistrationLensHit[] = [];
  const skipped = new Set<number>();
  for (const [i, hit] of rawHits.entries()) {
    if (skipped.has(i)) continue;
    if (hit.macro === "FW_REGISTER_TYPE" && hit.arg0.endsWith("::Request")) {
      const base = hit.arg0.slice(0, -"::Request".length);
      const respIdx = rawHits.findIndex(
        (other, j) => j > i && other.macro === "FW_REGISTER_TYPE" && other.arg0 === `${base}::Response`,
      );
      if (respIdx >= 0) {
        skipped.add(respIdx);
        out.push({ macro: "FW_REGISTER_TYPE", name: bareCppName(base), line: hit.line });
        continue;
      }
    }
    out.push({ macro: hit.macro, name: bareCppName(hit.arg0), line: hit.line });
  }
  return out;
}

// ---- Cross-File Unified Diff Preview (pure JSX-safe data) ----

export interface DiffLine {
  kind: "ctx" | "add" | "del" | "hunk";
  text: string;
}

export interface FileDiffPreview {
  file: string;
  kind: "edit" | "create";
  added: number;
  removed: number;
  lines: DiffLine[];
}

// Convert 1-based UTF-8 byte column on `lineText` to UTF-16 char offset (browser & Node safe, zero Buffer dependency).
const utf8Encoder = new TextEncoder();

function utf8ByteColToCharIndex(lineText: string, col1: number): number {
  const targetByte = Math.max(0, Math.floor(col1) - 1);
  if (targetByte === 0 || lineText.length === 0) return 0;
  let bytePos = 0;
  let utf16Pos = 0;
  for (const ch of lineText) {
    const chBytes = utf8Encoder.encode(ch).length;
    if (bytePos + chBytes > targetByte) break;
    bytePos += chBytes;
    utf16Pos += ch.length;
  }
  return utf16Pos;
}

// Apply 1-based UTF-8 byte `{line, col}` TextEdits in memory to produce preview text.
export function applyTextEditsInMemory(orig: string, edits: readonly SpecTextEdit[]): string {
  const lineStarts: number[] = [0];
  for (let i = 0; i < orig.length; i++) {
    if (orig[i] === "\n") lineStarts.push(i + 1);
  }
  const toOffset = (pos: SourcePos): number => {
    const line0 = Math.max(0, Math.min(lineStarts.length - 1, pos.line - 1));
    const start = lineStarts[line0]!; // line0 is clamped into lineStarts, which has one at least
    const nextStart = lineStarts[line0 + 1] ?? orig.length;
    const lineEnd = nextStart > start && orig[nextStart - 1] === "\n" ? nextStart - 1 : nextStart;
    const lineText = orig.slice(start, lineEnd);
    return start + utf8ByteColToCharIndex(lineText, pos.col);
  };
  const resolved = edits
    .map((e) => ({ s: toOffset(e.start), e: toOffset(e.end), text: e.text }))
    .sort((a, b) => (b.s !== a.s ? b.s - a.s : b.e - a.e));
  let out = orig;
  for (const r of resolved) {
    out = out.slice(0, r.s) + r.text + out.slice(r.e);
  }
  return out;
}

// Compact LCS line diff with context lines around changes.
function computeUnifiedDiffLines(
  before: string,
  after: string,
  context = 3,
): { added: number; removed: number; lines: DiffLine[] } {
  const a = before.length === 0 ? [] : before.replace(/\r\n/g, "\n").split("\n");
  const b = after.length === 0 ? [] : after.replace(/\r\n/g, "\n").split("\n");
  // Trim shared trailing empty split element when both end with '\n'
  if (a.length > 0 && a[a.length - 1] === "" && before.endsWith("\n")) a.pop();
  if (b.length > 0 && b[b.length - 1] === "" && after.endsWith("\n")) b.pop();

  // Trim common prefix and suffix for O(d^2) speed on large files
  let pre = 0;
  while (pre < a.length && pre < b.length && a[pre] === b[pre]) pre++;
  let suf = 0;
  while (suf < a.length - pre && suf < b.length - pre && a[a.length - 1 - suf] === b[b.length - 1 - suf]) suf++;

  const aMid = a.slice(pre, a.length - suf);
  const bMid = b.slice(pre, b.length - suf);

  const ops: { kind: "ctx" | "add" | "del"; text: string; aLine: number; bLine: number }[] = [];
  // Every index into a, b, aMid, bMid, dp and ops below is under the length its loop checks
  for (let i = 0; i < pre; i++) ops.push({ kind: "ctx", text: a[i]!, aLine: i + 1, bLine: i + 1 });

  // Standard DP LCS on changed middle region (fallback to pure del+add if huge)
  if (aMid.length * bMid.length <= 250_000) {
    const m = aMid.length;
    const n = bMid.length;
    const dp: Int32Array[] = Array.from({ length: m + 1 }, () => new Int32Array(n + 1));
    for (let i = m - 1; i >= 0; i--) {
      const row = dp[i]!,
        below = dp[i + 1]!;
      for (let j = n - 1; j >= 0; j--) {
        row[j] = aMid[i] === bMid[j] ? below[j + 1]! + 1 : Math.max(below[j]!, row[j + 1]!);
      }
    }
    let i = 0;
    let j = 0;
    while (i < m || j < n) {
      if (i < m && j < n && aMid[i] === bMid[j]) {
        ops.push({ kind: "ctx", text: aMid[i]!, aLine: pre + i + 1, bLine: pre + j + 1 });
        i++;
        j++;
      } else if (i < m && (j === n || dp[i + 1]![j]! >= dp[i]![j + 1]!)) {
        ops.push({ kind: "del", text: aMid[i]!, aLine: pre + i + 1, bLine: pre + j + 1 });
        i++;
      } else {
        ops.push({ kind: "add", text: bMid[j]!, aLine: pre + i + 1, bLine: pre + j + 1 });
        j++;
      }
    }
  } else {
    for (const [i, text] of aMid.entries()) ops.push({ kind: "del", text, aLine: pre + i + 1, bLine: pre + 1 });
    for (const [j, text] of bMid.entries())
      ops.push({ kind: "add", text, aLine: pre + aMid.length + 1, bLine: pre + j + 1 });
  }

  for (let i = 0; i < suf; i++) {
    ops.push({
      kind: "ctx",
      text: a[a.length - suf + i]!,
      aLine: a.length - suf + i + 1,
      bLine: b.length - suf + i + 1,
    });
  }

  // Group into hunks with `context` lines
  const changedIndices: number[] = [];
  let added = 0;
  let removed = 0;
  for (const [idx, op] of ops.entries()) {
    if (op.kind === "add") {
      added++;
      changedIndices.push(idx);
    } else if (op.kind === "del") {
      removed++;
      changedIndices.push(idx);
    }
  }
  if (changedIndices.length === 0) return { added: 0, removed: 0, lines: [] };

  const ranges: [number, number][] = [];
  for (const ci of changedIndices) {
    const start = Math.max(0, ci - context);
    const end = Math.min(ops.length - 1, ci + context);
    const last = ranges[ranges.length - 1];
    if (last && start <= last[1] + 1) {
      last[1] = Math.max(last[1], end);
    } else {
      ranges.push([start, end]);
    }
  }

  const lines: DiffLine[] = [];
  for (const [s, e] of ranges) {
    const first = ops[s]!; // a range is within ops
    lines.push({ kind: "hunk", text: `@@ -${first.aLine} +${first.bLine} @@` });
    for (const op of ops.slice(s, e + 1)) lines.push({ kind: op.kind, text: op.text });
  }
  return { added, removed, lines };
}

export function buildEditPlanDiffs(
  plan: SpecApplyResult,
  readFile: (rel: string) => string | null,
  extraFileReplacements?: ReadonlyMap<string, { before: string; after: string }>,
): FileDiffPreview[] {
  const out: FileDiffPreview[] = [];
  for (const cr of plan.creates) {
    const diff = computeUnifiedDiffLines("", cr.text, 0);
    out.push({ file: cr.file, kind: "create", added: diff.added, removed: 0, lines: diff.lines });
  }
  const byFile = new Map<string, SpecTextEdit[]>();
  for (const ed of plan.edits) {
    const list = byFile.get(ed.file) ?? [];
    list.push(ed);
    byFile.set(ed.file, list);
  }
  for (const [rel, edits] of byFile.entries()) {
    const before = readFile(rel) ?? "";
    const after = applyTextEditsInMemory(before, edits);
    const diff = computeUnifiedDiffLines(before, after, 3);
    if (diff.lines.length > 0) {
      out.push({ file: rel, kind: "edit", added: diff.added, removed: diff.removed, lines: diff.lines });
    }
  }
  if (extraFileReplacements) {
    for (const [rel, { before, after }] of extraFileReplacements.entries()) {
      const diff = computeUnifiedDiffLines(before, after, 3);
      if (diff.lines.length > 0) {
        out.push({ file: rel, kind: "edit", added: diff.added, removed: diff.removed, lines: diff.lines });
      }
    }
  }
  return out;
}
