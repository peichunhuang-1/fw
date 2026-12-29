// What an item of a graph file owns of its text, and how it is taken out or written somewhere else: the one place
// that says what becomes of comments when the canvas changes a file (graph_edits.ts finds the items, this cuts and
// writes them). The rules:
//   1. An item owns its own text, the comment after it on its last line (in { }, after its comma), and the comment
//      lines right above it: no blank line between, indented at least as far as it. A comment with a blank line under
//      it is about more than one item, and no item owns it.
//   2. Taking an item out takes what it owns and nothing else; every other line stays as it is.
//   3. A line with a comment is never joined to the next: the comment would swallow the rest, and the file would no
//      longer read as it did.
//   4. Written somewhere else, an item keeps what it owns: on its lines among lines; inside { }, on lines of their own.
//   5. Without a comment nothing of this shows: a { } is written again from its items and a moved item fits on one
//      line, as before these rules.
// test/unit_comments.ts holds every edit of graph_edits.ts to them.
import type { Node, Pair, Scalar, YAMLMap, YAMLSeq } from "yaml";
import { isMap, isSeq, Parser, stringify } from "yaml";

export type Splice = [start: number, end: number, text: string];
export type Located = Node & { range: [number, number, number] };

export function apply(text: string, splices: Splice[]): string {
  // Later ones first, so that the earlier offsets still hold; at one offset, in the order given
  for (const [start, end, s] of [...splices].sort((a, b) => b[0] - a[0]))
    text = text.slice(0, start) + s + text.slice(end);
  return text;
}

export const lineStart = (text: string, at: number) => text.lastIndexOf("\n", at - 1) + 1;
export function nextLine(text: string, at: number): number {
  const nl = text.indexOf("\n", at);
  return nl < 0 ? text.length : nl + 1;
}
export const startOf = (n: unknown) => (n as Located).range[0];

// Where the node's own text ends. A block collection's range also takes in the comments after it.
export function contentEnd(n: unknown): number {
  if ((isMap(n) || isSeq(n)) && !n.flow && n.items.length > 0) {
    const last = n.items[n.items.length - 1] as Pair | Node;
    return isMap(n) ? contentEnd((last as Pair).value ?? (last as Pair).key) : contentEnd(last);
  }
  return (n as Located).range[1];
}

// ---- Comments ----

// Where the comments are: the offsets of the syntax's comment tokens (a # in a string or a block scalar is not one).
// One edit asks about the same text many times: the last answer is kept
let known: { text: string; offsets: number[] } | null = null;
export function commentOffsets(text: string): number[] {
  if (known?.text === text) return known.offsets;
  const offsets: number[] = [];
  const walk = (t: unknown): void => {
    if (Array.isArray(t)) {
      for (const x of t) walk(x);
      return;
    }
    if (typeof t !== "object" || t === null) return;
    const o = t as { type?: unknown; offset?: unknown };
    if (o.type === "comment" && typeof o.offset === "number") offsets.push(o.offset);
    else for (const v of Object.values(t)) walk(v);
  };
  for (const token of new Parser().parse(text)) walk(token);
  known = { text, offsets };
  return offsets;
}
export const hasComment = (text: string, start: number, end: number) =>
  commentOffsets(text).some((o) => o >= start && o < end);

// Rule 1's comment lines above `at`, when it starts its line: where the first of them starts (else `at` itself)
function commentAbove(text: string, at: number): number {
  const first = lineStart(text, at);
  if (text.slice(first, at).trim() !== "") return at;
  const comments = new Set(commentOffsets(text));
  let start = first;
  while (start > 0) {
    const prev = lineStart(text, start - 1);
    const indent = text.slice(prev, start).search(/\S/);
    if (indent < at - first || !comments.has(prev + indent)) break;
    start = prev;
  }
  return start === first ? at : start;
}

// ---- Spans ----

export interface ItemSpan {
  item: unknown; // a Pair of a map, a node of a sequence
  body: [number, number]; // its own text
  cut: [number, number]; // all it owns (rule 1), and its comma in { }: what taking it out removes
  above: string[]; // the comment lines it owns above it, each as written ("# ...")
  trailing: string; // the comment it owns after it on its last line ("# ..."), or ""
  commented: boolean; // it owns a comment
}

export function itemSpan(text: string, coll: YAMLMap | YAMLSeq, item: unknown): ItemSpan {
  const start = isMap(coll) ? startOf((item as Pair).key) : startOf(item);
  const end = isMap(coll) ? contentEnd((item as Pair).value ?? (item as Pair).key) : contentEnd(item);
  const from = commentAbove(text, start);
  const above = from < start ? linesOf(text.slice(from, lineStart(text, start))) : [];
  let to: number;
  let trailing: string;
  if (coll.flow) {
    const m = /^[ \t]*,?[ \t]*(#[^\r\n]*)?/.exec(text.slice(end))!;
    to = end + m[0].length;
    trailing = m[1] ?? "";
  } else {
    to = nextLine(text, end);
    trailing = text.slice(end, to).trim();
  }
  // Among lines it takes its lines whole; in { } too, when it is alone on them
  const alone = text.slice(lineStart(text, from), from).trim() === "" && /^[ \t]*(\r?\n|$)/.test(text.slice(to));
  const cut: [number, number] = !coll.flow
    ? [lineStart(text, from), to]
    : alone
      ? [lineStart(text, from), nextLine(text, to)]
      : [from, to];
  return {
    item,
    body: [start, end],
    cut,
    above,
    trailing,
    commented: above.length > 0 || trailing !== "" || hasComment(text, start, end),
  };
}

const linesOf = (s: string) =>
  s
    .split(/\r?\n/)
    .map((l) => l.trim())
    .filter((l) => l !== "");

// ---- Taking out (rule 2) ----

// The items `drop` chooses, taken out of the collection under `key` (null at the top): when nothing stays, the
// collection says so with {} or []
export function cut(text: string, coll: YAMLMap | YAMLSeq, key: unknown, drop: (item: unknown) => boolean): Splice[] {
  const items = coll.items as unknown[];
  const kept = items.filter((i) => !drop(i));
  if (kept.length === items.length) return [];
  const [r0, r1] = (coll as unknown as Located).range;
  if (coll.flow && !hasComment(text, r0, r1)) {
    // Rule 5: written again from what stays
    const inner = kept.map((i) => text.slice(...itemSpan(text, coll, i).body)).join(", ");
    return [[r0, r1, isMap(coll) ? (kept.length > 0 ? `{ ${inner} }` : "{}") : `[${inner}]`]];
  }
  const out: Splice[] = [];
  for (const [n, i] of items.entries()) {
    if (!drop(i)) continue;
    out.push([...itemSpan(text, coll, i).cut, ""]);
    // In { }, the last one left had a comma before the next: none follows it now
    const before = n > 0 && !drop(items[n - 1]) ? items[n - 1] : undefined;
    if (coll.flow && before !== undefined && items.slice(n + 1).every((k) => drop(k))) {
      const end = itemSpan(text, coll, before).body[1];
      const comma = /^[ \t]*,/.exec(text.slice(end));
      if (comma) out.push([end + comma[0].length - 1, end + comma[0].length, ""]);
    }
  }
  if (kept.length > 0) return out;
  if (coll.flow) {
    // Nothing left in the { }, not even a comment no item owned: {} or []
    const left = commentOffsets(text).some((o) => o >= r0 && o < r1 && !out.some(([s, e]) => o >= s && o < e));
    return left ? out : [[r0, r1, isMap(coll) ? "{}" : "[]"]];
  }
  const colon = text.indexOf(":", (key as Located).range[1]);
  out.push([colon + 1, colon + 1, isMap(coll) ? " {}" : " []"]);
  return out;
}

// ---- Adding at the end of { } or [ ] (rule 3) ----

// An item added after the last: a comma and the item, on the last one's line; when a comment ends that line, the comma
// before the comment and the item on a line of its own. An item that ends with a comment of its own (movedEntry)
// brings the line the } or ] goes on
export function appendTo(text: string, coll: YAMLMap | YAMLSeq, item: string): Splice[] {
  const close = text.lastIndexOf(isMap(coll) ? "}" : "]", (coll as unknown as Located).range[1]);
  const last = coll.items[coll.items.length - 1];
  const lastEnd = last === undefined ? close : itemSpan(text, coll, last).body[1];
  if (last === undefined || !hasComment(text, lastEnd, close)) {
    let end = close;
    while (/\s/.test(text[end - 1] ?? "")) end--;
    const sep = text[end - 1] === "," ? " " : ", ";
    return [[end, /\n *$/.test(item) ? close : end, `${item.startsWith("\n") ? sep.trimEnd() : sep}${item}`]];
  }
  const indent = text.slice(lineStart(text, startOf(coll))).search(/\S/) + 2;
  const out: Splice[] = [];
  if (!/^[ \t]*,/.test(text.slice(lastEnd))) out.push([lastEnd, lastEnd, ","]);
  const own = item.replace(/^\n/, "").replace(/\n *$/, "");
  const at = lineStart(text, close);
  out.push([at, at, `${" ".repeat(indent)}${own.trimStart()}\n`]);
  return out;
}

// ---- Writing somewhere else (rules 3 and 4) ----

// Lines after the first, moved to `column`, keeping how far in each is from the others
function reindented(s: string, column: number): string {
  const lines = s.split(/\r?\n/);
  const rest = lines.slice(1).filter((l) => l.trim() !== "");
  const least = Math.min(...rest.map((l) => l.length - l.trimStart().length));
  return lines.map((l, i) => (i === 0 || l.trim() === "" ? l : " ".repeat(column) + l.slice(least))).join("\n");
}

const oneLine = (s: string) => s.replace(/\s*\r?\n\s*/g, " ");

// A map's entry as it is written where it goes, in the form graph_edits' place() takes: lines at no indentation for
// among lines, and for inside `into` (the { } on the way there, when there is one) its text, which ends with the line
// the } goes on when it has a comment
export function movedEntry(text: string, coll: YAMLMap, span: ItemSpan, into: YAMLMap | YAMLSeq | null): string {
  const pair = span.item as Pair;
  const value = pair.value;
  const valueFlow = (isMap(value) || isSeq(value)) && value.flow === true;
  const [start, end] = span.body;
  if (into) {
    const name = String((pair.key as Scalar).value);
    if (!span.commented) {
      const flowValue = valueFlow
        ? oneLine(text.slice(startOf(value), end))
        : stringify((value as Node).toJSON(), { collectionStyle: "flow", lineWidth: 0 }).trim();
      return `${name}: ${flowValue}`;
    }
    // Lines of their own, under the line the { } starts on: the comments above, the entry, the comment after it
    // (a block's last comment is its last line's, which stringify writes)
    const indent = text.slice(lineStart(text, startOf(into))).search(/\S/) + 2;
    const flowValue = valueFlow
      ? text.slice(startOf(value), end)
      : stringify(value, { collectionStyle: "flow", lineWidth: 0 }).trim();
    const trailing = coll.flow || valueFlow ? span.trailing : "";
    const item = `${name}: ${flowValue}${trailing ? ` ${trailing}` : ""}`;
    const above = span.above.length > 0 ? `\n${span.above.join("\n")}\n` : "";
    // The } too goes further in than the key whose value the { } is: at the column of its lines
    return reindented(`${above}${item}\n`, indent) + " ".repeat(indent);
  }
  if (coll.flow) {
    // Out of { }, among lines: the comments above at no indentation, as its first line; its other lines under it
    const s = text.slice(start, end);
    if (!span.commented) return oneLine(s);
    return [...span.above, reindented(s, 2) + (span.trailing ? ` ${span.trailing}` : "")].join("\n");
  }
  // Among lines, from among lines: its lines as they are, with the first at no indentation
  const column = start - lineStart(text, start);
  return text
    .slice(span.above.length > 0 ? span.cut[0] : start, span.cut[1])
    .replace(/\r?\n$/, "")
    .split(/\r?\n/)
    .map((l, i) =>
      i === 0 && span.above.length === 0 ? l : l.slice(Math.min(column, l.length - l.trimStart().length)),
    )
    .join("\n");
}
