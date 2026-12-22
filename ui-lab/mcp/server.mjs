// The UI lab's MCP server: operates the lab's VS Code (../lab.sh) as a person does, over the Chrome DevTools Protocol.
//
// A person sees the screen and moves a mouse; so does an agent here. Every action is real input at a point of the
// screen (CDP Input events, the browser's own hit-testing), never an event sent to an element: what is on top at
// that point is what gets the click, as it would for a hand. An action answers in text: what it aimed at, what was
// really under the pointer when that was something else, what appeared and went away on the screen, and the errors
// that came with it. A screenshot only when asked (`screenshot`, or `shot: true` on an action).
//
// The agent sees pictures only when it asks; the people who review a run need them anyway. So after every action, on
// every mark and for every screenshot, a small picture goes to $LAB_DIR/out/shots-<time>/, named after its line of the
// trace (0053-drag.jpg), with the pointer drawn where it was. It is never sent to the agent and costs it nothing.
//
// Elements are named by the refs of the latest `look` ([ref=e12], [ref=f3e7] inside a webview), or by a point.
// Every action goes to $LAB_DIR/out/trace-<time>.jsonl, so a run that found a bug can be replayed and made a test.
import { McpServer } from "@modelcontextprotocol/sdk/server/mcp.js";
import { StdioServerTransport } from "@modelcontextprotocol/sdk/server/stdio.js";
import { chromium } from "playwright-core";
import { z } from "zod";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";

const LAB = process.env.LAB_DIR ?? path.join(os.homedir(), "fw-ui-lab");
// The lab's project: the one `lab.sh up` started with (state/project, written each time, so a lab started again with
// another project, `--start diffbot_fw@b1`, is followed without restarting this server); LAB_PROJECT before any.
const project = () => {
  try {
    return fs.readFileSync(path.join(LAB, "state", "project"), "utf8").trim() || null;
  } catch {
    return null;
  }
};
const CDP = `http://127.0.0.1:${process.env.LAB_CDP_PORT ?? 9222}`;
const ROOTS = {
  get project() {
    return path.join(LAB, "work", project() ?? process.env.LAB_PROJECT ?? "demo");
  },
  docs: path.join(LAB, "docs"),
};
const LOGS = path.join(LAB, "state", "profile", "logs");
fs.mkdirSync(path.join(LAB, "out"), { recursive: true });
const STAMP = new Date().toISOString().replace(/[:.]/g, "-");
const TRACE = path.join(LAB, "out", `trace-${STAMP}.jsonl`);
const SHOTS = path.join(LAB, "out", `shots-${STAMP}`);
// out/ keeps the newest LAB_KEEP_RUNS runs (a trace and its shots folder, this one counted); older ones go. A run's
// findings keep the pictures they link (shots.mjs pick), so an old trace is needed only for its sheet.
{
  const keep = Math.max(1, Number(process.env.LAB_KEEP_RUNS ?? 5)) - 1;
  const out = path.join(LAB, "out");
  const stamps = [
    ...new Set(
      fs
        .readdirSync(out)
        .map((f) => f.match(/^(?:trace-(.+)\.jsonl|shots-(.+))$/))
        .filter(Boolean)
        .map((m) => m[1] ?? m[2]),
    ),
  ].sort();
  for (const s of stamps.slice(0, Math.max(0, stamps.length - keep)))
    for (const f of [`trace-${s}.jsonl`, `shots-${s}`]) fs.rmSync(path.join(out, f), { recursive: true, force: true });
}
// The kept pictures: scale of the screen and JPEG quality. 0.75 and 45 keep VS Code's text readable at ~45 KB a picture
const KEEP = process.env.LAB_SHOTS !== "0";
const KEEP_SCALE = Number(process.env.LAB_SHOT_SCALE ?? 0.75);
const KEEP_QUALITY = Number(process.env.LAB_SHOT_QUALITY ?? 45);

// ---- the connection to VS Code ----
let browser = null;
let page = null;
let mouseAt = { x: 0, y: 0 };
let moved = false; // the mouse moved during the current action: its picture shows the pointer
const errors = []; // what came since the last answer: console errors of the window and its webviews, the extension host's
function onPage(p) {
  p.on("console", (m) => {
    if (m.type() === "error" || m.type() === "warning") errors.push(`console ${m.type()}: ${m.text().slice(0, 400)}`);
  });
  p.on("pageerror", (e) => errors.push(`page error: ${String(e.message ?? e).slice(0, 400)}`));
}
async function connect() {
  if (page && browser?.isConnected() && !page.isClosed()) return page;
  try {
    browser = await chromium.connectOverCDP(CDP, { timeout: 10_000 });
  } catch (e) {
    throw new Error(
      `the lab's VS Code does not answer on ${CDP}: start it with ui-lab/lab.sh up (${e.message.split("\n")[0]})`,
    );
  }
  const pages = browser.contexts().flatMap((c) => c.pages());
  page = pages.find((p) => p.url().includes("workbench")) ?? pages[0];
  if (!page) throw new Error("VS Code has no window yet");
  onPage(page);
  await page.locator(".monaco-workbench").waitFor({ timeout: 60_000 });
  logOffsets(); // errors from before this session are not news
  return page;
}

// The extension host's log (and the extensions' output channels): new lines marked [error]
const logSize = new Map();
function logFiles(dir = LOGS, out = []) {
  let entries = [];
  try {
    entries = fs.readdirSync(dir, { withFileTypes: true });
  } catch {
    return out;
  }
  for (const e of entries) {
    const p = path.join(dir, e.name);
    if (e.isDirectory()) logFiles(p, out);
    else if (e.name.endsWith(".log")) out.push(p);
  }
  return out;
}
function logOffsets() {
  for (const f of logFiles()) logSize.set(f, fs.statSync(f).size);
}
function newLogErrors() {
  const found = [];
  for (const f of logFiles()) {
    const size = fs.statSync(f).size;
    const from = logSize.get(f) ?? 0;
    logSize.set(f, size);
    if (size <= from) continue;
    const fd = fs.openSync(f, "r");
    const buf = Buffer.alloc(Math.min(size - from, 1 << 20));
    fs.readSync(fd, buf, 0, buf.length, from);
    fs.closeSync(fd);
    for (const line of buf.toString("utf8").split("\n"))
      if (/\[error\]/i.test(line)) found.push(`${path.basename(f)}: ${line.slice(0, 400)}`);
  }
  return found;
}
function takeErrors() {
  const all = [...errors.splice(0), ...newLogErrors()];
  const seen = new Set();
  return all.filter((e) => !seen.has(e) && seen.add(e));
}

// ---- what is on the screen, as text ----
// VS Code draws a webview over its editor in an overlay of its own, outside .part.editor: "editor" takes both
const WEBVIEWS = ".webview-overlay-content iframe.webview";
const AREAS = {
  all: "body",
  editor: ".part.editor",
  webview: WEBVIEWS,
  sidebar: ".part.sidebar",
  panel: ".part.panel",
  statusbar: ".part.statusbar",
  quickinput: ".quick-input-widget",
  notifications: ".notifications-toasts, .notifications-center",
  menu: ".context-view, .monaco-menu-container",
  dialog: ".monaco-dialog-box",
};
async function snapshot(area = "all", boxes = false) {
  const p = await connect();
  const opts = { mode: "ai", boxes, timeout: 10_000 };
  if (area.startsWith("ref:")) {
    const loc = p.locator(`aria-ref=${area.slice(4)}`);
    if (!(await loc.count())) return `(no ${area.slice(4)} on the screen now: look again)`;
    return compact(await loc.ariaSnapshot(opts));
  }
  const parts = [];
  for (const sel of area === "editor" ? [AREAS.editor, WEBVIEWS] : [AREAS[area] ?? area]) {
    for (const loc of await p.locator(sel).all()) {
      if (area !== "all" && !(await loc.isVisible())) continue; // a webview of a tab behind others
      parts.push(compact(await loc.ariaSnapshot(opts)));
    }
  }
  return parts.length ? parts.join("\n") : `(nothing on the screen for ${area})`;
}
// Less to read, the same screen: containers without a name or text of their own go (their children move up),
// what is hidden from a screen reader goes with all it holds, and so do icon glyphs (the private-use characters
// of codicons) and text left empty by them.
const ICON = /[\uE000-\uF8FF]/g;
// [box=...] of what is inside an iframe counts from the iframe's corner: moved here to the screen's, so that a box
// is a place to click
function screenBoxes(snap) {
  const frames = []; // [indent of an iframe line, its x, its y on the screen]
  return snap
    .split("\n")
    .map((raw) => {
      const indent = raw.length - raw.trimStart().length;
      while (frames.length && frames[frames.length - 1][0] >= indent) frames.pop();
      const [ox, oy] = frames.length ? frames[frames.length - 1].slice(1) : [0, 0];
      let at = null;
      const line = raw.replace(/\[box=(-?[\d.]+),(-?[\d.]+),([\d.]+),([\d.]+)\]/, (_, x, y, w, h) => {
        at = [Math.round(+x + ox), Math.round(+y + oy)];
        return `[box=${at[0]},${at[1]},${Math.round(+w)},${Math.round(+h)}]`;
      });
      if (at && /^- iframe\b/.test(raw.trim())) frames.push([indent, at[0], at[1]]);
      return line;
    })
    .join("\n");
}
// A container that says nothing itself: no name, no text, nothing to point at but its children
const EMPTY = /^- (generic|none|presentation)(\s+\[ref=\w+\])?(\s+\[cursor=pointer\])?(\s+\[box=[\d,.-]+\])?:?$/;
function compact(snap) {
  if (snap.includes("[box=")) snap = screenBoxes(snap);
  const out = [];
  const kept = []; // the indents (in the input) of the lines kept above this one: its depth in the output
  let skipBelow = -1; // the indent of an aria-hidden line: what is deeper goes with it
  for (const raw of snap.split("\n")) {
    const indent = raw.length - raw.trimStart().length;
    if (skipBelow >= 0 && indent > skipBelow) continue;
    skipBelow = -1;
    // Any line, kept or dropped, ends what was deeper: a dropped container's children stay its siblings' peers
    while (kept.length && kept[kept.length - 1] >= indent) kept.pop();
    const line = raw.trim().replace(ICON, "").replace(/:\s+$/, ":").replace(/\s+$/, "");
    if (line.includes("[aria-hidden]")) {
      skipBelow = indent;
      continue;
    }
    if (line.startsWith("- /baseURI:") || line === "- text:" || EMPTY.test(line)) continue;
    out.push("  ".repeat(kept.length) + line);
    kept.push(indent);
  }
  return out.join("\n");
}
// One line of a snapshot: the element of a ref, as the snapshot names it
function lineOf(snap, ref) {
  const line = snap.split("\n").find((l) => l.includes(`[ref=${ref}]`));
  return line ? line.trim().replace(/^- /, "") : `ref ${ref}`;
}
// What changed between two snapshots: lines gone, lines new (a person's "what happened")
function changes(before, after, max = 40) {
  // A line is the same line with another ref: a list drawn again hands out new refs to the same items
  const key = (l) => l.trim().replace(/\s*\[ref=\w+\]/g, "");
  const left = new Map();
  for (const l of before.split("\n")) if (l.trim()) left.set(key(l), (left.get(key(l)) ?? 0) + 1);
  const came = [];
  for (const l of after.split("\n")) {
    if (!l.trim()) continue;
    const n = left.get(key(l)) ?? 0;
    if (n > 0) left.set(key(l), n - 1);
    else came.push(l);
  }
  const gone = [];
  for (const l of before.split("\n")) {
    const n = left.get(key(l)) ?? 0;
    if (n > 0 && l.trim()) {
      gone.push(l);
      left.set(key(l), n - 1);
    }
  }
  if (!gone.length && !came.length) return "no change on the screen";
  const cut = (xs, sign) =>
    xs
      .slice(0, max)
      .map((l) => `${sign} ${l.trim()}`)
      .concat(xs.length > max ? [`${sign} … ${xs.length - max} more lines`] : []);
  return ["changes on the screen:", ...cut(came, "+"), ...cut(gone, "-")].join("\n");
}
// After an action: until the screen holds still (or 4 s)
async function settle() {
  const p = await connect();
  let last = await snapshot();
  for (let i = 0; i < 10; i++) {
    await p.waitForTimeout(i === 0 ? 300 : 400);
    const now = await snapshot();
    if (now === last) return now;
    last = now;
  }
  return last;
}

// ---- where to point ----
// A target: { ref } from the latest look, or { x, y } in screen pixels. Answers the point, and what is there.
async function aim(target, snap) {
  const p = await connect();
  if (target.ref) {
    const loc = p.locator(`aria-ref=${target.ref}`);
    if (!(await loc.count())) throw new Error(`no ${target.ref} on the screen now: look again`);
    const box = await loc.boundingBox();
    if (!box || box.width === 0 || box.height === 0)
      throw new Error(`${lineOf(snap, target.ref)} is not drawn (no size): it may be hidden or folded`);
    const x = box.x + box.width / 2 + (target.dx ?? 0),
      y = box.y + box.height / 2 + (target.dy ?? 0);
    const view = await p.evaluate(() => ({ w: window.innerWidth, h: window.innerHeight }));
    if (x < 0 || y < 0 || x > view.w || y > view.h)
      throw new Error(
        `${lineOf(snap, target.ref)} is outside the window (at ${Math.round(x)},${Math.round(y)}): scroll to it first`,
      );
    // What a hand would hit there: the topmost element at that point, in the target's own document
    const local = await loc
      .evaluate(
        (el, d) => {
          const r = el.getBoundingClientRect();
          const top = document.elementFromPoint(r.left + r.width / 2 + d.dx, r.top + r.height / 2 + d.dy);
          if (!top || top === el || el.contains(top) || (top.contains(el) && top.tagName === "svg")) return null;
          const label =
            top.getAttribute("aria-label") || top.getAttribute("title") || (top.textContent ?? "").trim().slice(0, 40);
          const cls = String(top.getAttribute("class") ?? "")
            .split(/\s+/)
            .filter(Boolean)
            .slice(0, 2)
            .join(".");
          return `${top.tagName.toLowerCase()}${cls ? "." + cls : ""}${label ? ` "${label}"` : ""}`;
        },
        { dx: target.dx ?? 0, dy: target.dy ?? 0 },
      )
      .catch(() => null);
    return { x, y, what: lineOf(snap, target.ref), covered: local ?? (await coveredOnTop(p, loc, x, y)) };
  }
  if (typeof target.x === "number" && typeof target.y === "number")
    return { x: target.x, y: target.y, what: `the point (${target.x},${target.y})`, covered: null };
  throw new Error("give a ref (from look) or x and y");
}
// A webview's document cannot see what VS Code draws over its iframe (a quick pick, a menu, a notification): the
// window's own topmost element at the point must be the iframe that holds the target
async function coveredOnTop(p, loc, x, y) {
  const handle = await loc.elementHandle().catch(() => null);
  let frame = handle ? await handle.ownerFrame() : null;
  if (!frame || frame === p.mainFrame()) return null;
  while (frame.parentFrame() && frame.parentFrame() !== p.mainFrame()) frame = frame.parentFrame();
  const iframe = await frame.frameElement().catch(() => null);
  if (!iframe) return null;
  return iframe.evaluate(
    (el, at) => {
      const top = document.elementFromPoint(at.x, at.y);
      if (!top || top === el || el.contains(top)) return null;
      const label =
        top.closest("[aria-label]")?.getAttribute("aria-label") || (top.textContent ?? "").trim().slice(0, 40);
      const cls = String(top.getAttribute("class") ?? "")
        .split(/\s+/)
        .filter(Boolean)
        .slice(0, 2)
        .join(".");
      return `${top.tagName.toLowerCase()}${cls ? "." + cls : ""}${label ? ` "${label}"` : ""} (VS Code's, over the webview)`;
    },
    { x, y },
  );
}
async function moveTo(x, y) {
  const p = await connect();
  const steps = Math.max(2, Math.min(20, Math.round(Math.hypot(x - mouseAt.x, y - mouseAt.y) / 40)));
  await p.mouse.move(x, y, { steps });
  mouseAt = { x, y };
  moved = true;
}

// ---- the record of a run ----
let traceLines = 0;
function trace(tool, args, extra = {}) {
  fs.appendFileSync(TRACE, JSON.stringify({ t: new Date().toISOString(), tool, args, ...extra }) + "\n");
  traceLines++;
}

// Keep a picture for the trace line about to be written; its file name (in SHOTS) goes into that line as `shot`.
// buf: the picture the agent was shown (a screenshot, maybe of one area); otherwise a small one of the whole screen.
let cdp = null;
async function keepShot(tool, { buf, pointer } = {}) {
  if (!KEEP) return undefined;
  const name = `${String(traceLines + 1).padStart(4, "0")}-${tool}.jpg`;
  try {
    if (!buf) {
      const p = await connect();
      if (!cdp || cdp.page !== p) cdp = { page: p, session: await p.context().newCDPSession(p) };
      const [w, h] = await p.evaluate(() => [innerWidth, innerHeight]);
      if (pointer)
        await p
          .evaluate(({ x, y }) => {
            const d = document.createElement("div");
            d.id = "__lab_pointer";
            d.setAttribute("aria-hidden", "true");
            d.style.cssText =
              `position:fixed;left:${x - 11}px;top:${y - 11}px;width:18px;height:18px;border:2px solid #f00;` +
              "border-radius:50%;box-shadow:0 0 0 2px #fff;pointer-events:none;z-index:2147483647";
            document.body.appendChild(d);
          }, mouseAt)
          .catch(() => {});
      try {
        const r = await cdp.session.send("Page.captureScreenshot", {
          format: "jpeg",
          quality: KEEP_QUALITY,
          clip: { x: 0, y: 0, width: w, height: h, scale: KEEP_SCALE },
        });
        buf = Buffer.from(r.data, "base64");
      } finally {
        if (pointer) await p.evaluate(() => document.getElementById("__lab_pointer")?.remove()).catch(() => {});
      }
    }
    fs.mkdirSync(SHOTS, { recursive: true });
    fs.writeFileSync(path.join(SHOTS, name), buf);
    return name;
  } catch {
    return undefined; // a missing picture is not worth failing the action for
  }
}

// An action's answer: what it did, what changed, the errors; a screenshot when asked
async function act(tool, args, run) {
  const before = await snapshot();
  takeErrors(); // older errors were answered with the action before
  moved = false;
  let did;
  try {
    did = await run(before);
  } catch (e) {
    trace(tool, args, { failed: e.message, shot: await keepShot(tool, { pointer: moved }) });
    return { content: [{ type: "text", text: `could not: ${e.message}` }], isError: true };
  }
  const after = await settle();
  const errs = takeErrors();
  const text = [
    did.text,
    changes(before, after),
    errs.length ? `errors since the action:\n${errs.map((e) => "! " + e).join("\n")}` : null,
  ]
    .filter(Boolean)
    .join("\n\n");
  trace(tool, args, {
    target: did.target,
    covered: did.covered ?? null,
    errors: errs,
    shot: await keepShot(tool, { pointer: moved }),
  });
  const content = [{ type: "text", text }];
  if (args.shot) content.push(await shotContent());
  return { content };
}
async function shotContent(area) {
  const p = await connect();
  const opts = { type: "jpeg", quality: 70, animations: "disabled", caret: "initial" };
  let buf;
  if (area && area !== "all") {
    const loc = area.startsWith("ref:")
      ? p.locator(`aria-ref=${area.slice(4)}`)
      : p.locator(AREAS[area] ?? area).first();
    // What is not on the screen (a notification gone already) has no picture: say so, rather than wait 30 s for it
    if (!(await loc.isVisible().catch(() => false)))
      return { type: "text", text: `(nothing on the screen for ${area})` };
    buf = await loc.screenshot({ ...opts, timeout: 5000 });
  } else buf = await p.screenshot(opts);
  return { type: "image", data: buf.toString("base64"), mimeType: "image/jpeg" };
}

// ---- the tools ----
const server = new McpServer({ name: "fw-ui-lab", version: "0.1.0" });
const target = {
  ref: z.string().optional().describe("an element's ref from the latest look, e.g. e12 or f3e7"),
  x: z.number().optional().describe("screen x in pixels (instead of ref)"),
  y: z.number().optional().describe("screen y in pixels (instead of ref)"),
};
const shot = { shot: z.boolean().optional().describe("also return a screenshot after the action") };
const areaArg = z
  .string()
  .optional()
  .describe(
    `what part of the screen: ${Object.keys(AREAS).join(", ")} (default all), or ref:<ref> for one element and what is inside it`,
  );

server.registerTool(
  "look",
  {
    description:
      "Read the screen as text: the accessibility tree of VS Code and of the webviews in it, each element with a [ref=...] " +
      "to point at. Refs hold until the screen changes them. Reading is free of side effects.",
    inputSchema: {
      area: areaArg,
      boxes: z
        .boolean()
        .optional()
        .describe("add each element's place on the screen as [box=x,y,width,height]: to point at what has no ref"),
    },
  },
  async ({ area, boxes }) => {
    const snap = await snapshot(area ?? "all", boxes ?? false);
    const max = 30_000;
    const text =
      snap.length > max
        ? snap.slice(0, max) + `\n… cut at ${max} characters: look at one area (area: editor, panel, …)`
        : snap;
    trace("look", { area });
    return { content: [{ type: "text", text }] };
  },
);

server.registerTool(
  "screenshot",
  {
    description:
      "A picture of the screen, or of one area or element: to see what text does not say (layout, colours, overlaps, what is drawn on a canvas).",
    inputSchema: { area: areaArg },
  },
  async ({ area }) => {
    const c = await shotContent(area);
    trace(
      "screenshot",
      { area },
      { shot: c.type === "image" ? await keepShot("screenshot", { buf: Buffer.from(c.data, "base64") }) : undefined },
    );
    return { content: [c] };
  },
);

server.registerTool(
  "click",
  {
    description:
      "Move the mouse to an element (or a point) and click there with the real mouse. Whatever is on top at that point gets the click; " +
      "the answer says so when that is not the element aimed at.",
    inputSchema: {
      ...target,
      button: z.enum(["left", "right", "middle"]).optional(),
      count: z.number().int().min(1).max(3).optional().describe("2 for a double-click"),
      modifiers: z
        .array(z.enum(["Shift", "Control", "Alt", "Meta"]))
        .optional()
        .describe("keys held during the click"),
      ...shot,
    },
  },
  (args) =>
    act("click", args, async (snap) => {
      const p = await connect();
      const at = await aim(args, snap);
      await moveTo(at.x, at.y);
      for (const k of args.modifiers ?? []) await p.keyboard.down(k);
      await p.mouse.click(at.x, at.y, { button: args.button ?? "left", clickCount: args.count ?? 1, delay: 60 });
      for (const k of args.modifiers ?? []) await p.keyboard.up(k);
      const kind = args.count === 2 ? "double-clicked" : args.button === "right" ? "right-clicked" : "clicked";
      return {
        text:
          `${kind} ${at.what} at (${Math.round(at.x)},${Math.round(at.y)})` +
          (at.covered
            ? `\nnote: at that point the topmost element is ${at.covered}, not the target: the click went to it`
            : ""),
        target: at.what,
        covered: at.covered,
      };
    }),
);

server.registerTool(
  "hover",
  {
    description: "Move the mouse onto an element (or a point) and leave it there: tooltips, hover highlights.",
    inputSchema: { ...target, ...shot },
  },
  (args) =>
    act("hover", args, async (snap) => {
      const at = await aim(args, snap);
      await moveTo(at.x, at.y);
      await (await connect()).waitForTimeout(800); // a tooltip waits for the mouse to rest
      return {
        text: `the mouse rests on ${at.what}` + (at.covered ? `\nnote: what is on top there is ${at.covered}` : ""),
        target: at.what,
        covered: at.covered,
      };
    }),
);

server.registerTool(
  "drag",
  {
    description:
      "Press on one element (or point), move with the button held, release on another: moving blocks, drawing a connection, dragging from a palette.",
    inputSchema: {
      from: z.object(target).describe("where the press starts"),
      to: z.object(target).describe("where the release happens"),
      ...shot,
    },
  },
  (args) =>
    act("drag", args, async (snap) => {
      const p = await connect();
      const a = await aim(args.from, snap),
        b = await aim(args.to, snap);
      await moveTo(a.x, a.y);
      await p.mouse.down();
      await p.mouse.move(a.x + 6, a.y + 6, { steps: 3 }); // past the drag threshold, as a hand goes
      await p.mouse.move(b.x, b.y, { steps: 25 });
      await p.waitForTimeout(250);
      await p.mouse.up();
      mouseAt = { x: b.x, y: b.y };
      return {
        text:
          `dragged from ${a.what} to ${b.what}` +
          (a.covered ? `\nnote: the press landed on ${a.covered}` : "") +
          (b.covered ? `\nnote: the release landed on ${b.covered}` : ""),
        target: `${a.what} -> ${b.what}`,
        covered: a.covered ?? b.covered,
      };
    }),
);

server.registerTool(
  "type",
  {
    description:
      "Type text on the keyboard, key by key, into whatever has the focus (click a field first, or give its ref to click it). " +
      "Use press for Enter, Escape and shortcuts.",
    inputSchema: { text: z.string(), ...target, ...shot },
  },
  (args) =>
    act("type", args, async (snap) => {
      const p = await connect();
      let into = "the focused element";
      if (args.ref || typeof args.x === "number") {
        const at = await aim(args, snap);
        await moveTo(at.x, at.y);
        await p.mouse.click(at.x, at.y);
        into = at.what;
      }
      await p.keyboard.type(args.text, { delay: 30 });
      return { text: `typed ${JSON.stringify(args.text)} into ${into}`, target: into };
    }),
);

server.registerTool(
  "press",
  {
    description:
      "Press keys: one key or a chord (Enter, Escape, Tab, ArrowDown, Delete, Control+S, Control+Shift+P, F2), or several in a row.",
    inputSchema: {
      keys: z.array(z.string()).min(1).describe('e.g. ["Control+Shift+P"] or ["ArrowDown", "Enter"]'),
      ...shot,
    },
  },
  (args) =>
    act("press", args, async () => {
      const p = await connect();
      for (const k of args.keys) {
        await p.keyboard.press(k, { delay: 40 });
        await p.waitForTimeout(120);
      }
      return { text: `pressed ${args.keys.join(", ")}`, target: args.keys.join(" ") };
    }),
);

server.registerTool(
  "scroll",
  {
    description:
      "Turn the mouse wheel over an element (or a point): dy > 0 scrolls down. On the graph canvas the wheel may zoom instead, as it does for a person.",
    inputSchema: { ...target, dy: z.number().optional(), dx: z.number().optional(), ...shot },
  },
  (args) =>
    act("scroll", args, async (snap) => {
      const p = await connect();
      const at = await aim(args, snap);
      await moveTo(at.x, at.y);
      await p.mouse.wheel(args.dx ?? 0, args.dy ?? 300);
      return { text: `scrolled (${args.dx ?? 0},${args.dy ?? 300}) over ${at.what}`, target: at.what };
    }),
);

server.registerTool(
  "wait",
  {
    description: "Wait, then say what changed meanwhile: for a build, a run, a slow panel.",
    inputSchema: { seconds: z.number().min(0.1).max(300), ...shot },
  },
  (args) =>
    act("wait", args, async () => {
      await (await connect()).waitForTimeout(args.seconds * 1000);
      return { text: `waited ${args.seconds} s` };
    }),
);

server.registerTool(
  "errors",
  {
    description:
      "The errors since the last answer: console errors and warnings of VS Code and its webviews, and [error] lines of the extension host's logs.",
    inputSchema: {},
  },
  async () => {
    await connect();
    const errs = takeErrors();
    return { content: [{ type: "text", text: errs.length ? errs.join("\n") : "no new errors" }] };
  },
);

server.registerTool(
  "mark",
  {
    description:
      "Write a note into the run's record: what you meant to do, what you expected, what you saw. The record is how a run is replayed later.",
    inputSchema: { note: z.string() },
  },
  async ({ note }) => {
    trace("mark", { note }, { shot: await keepShot("mark") });
    return { content: [{ type: "text", text: `noted in ${path.basename(TRACE)}` }] };
  },
);

// The files a user has: their project, and the fw documentation installed with fw (fw docs --path)
function resolveUserPath(rel) {
  const [root, ...rest] = rel.replace(/^\/+/, "").split("/");
  if (!ROOTS[root])
    throw new Error(
      `a path starts with ${Object.keys(ROOTS)
        .map((r) => r + "/")
        .join(" or ")}`,
    );
  const base = fs.realpathSync(ROOTS[root]);
  const full = path.resolve(base, rest.join("/"));
  const real = fs.existsSync(full) ? fs.realpathSync(full) : full;
  if (real !== base && !real.startsWith(base + path.sep)) throw new Error("outside the project and the docs");
  return real;
}
server.registerTool(
  "list_files",
  {
    description: "List a folder of your project (project/...) or of the fw documentation (docs/...).",
    inputSchema: { path: z.string().describe("e.g. project, project/graphs, docs, docs/en/concepts") },
  },
  async ({ path: rel }) => {
    try {
      const dir = resolveUserPath(rel);
      const items = fs
        .readdirSync(dir, { withFileTypes: true })
        .filter((e) => !["build", "install", "log", ".git"].includes(e.name) || rel.split("/").length > 1)
        .map((e) => (e.isDirectory() ? e.name + "/" : e.name))
        .sort();
      return { content: [{ type: "text", text: items.join("\n") || "(empty)" }] };
    } catch (e) {
      return { content: [{ type: "text", text: e.message }], isError: true };
    }
  },
);
server.registerTool(
  "read_file",
  {
    description: "Read a file of your project (project/...) or of the fw documentation (docs/...), as a user can.",
    inputSchema: { path: z.string() },
  },
  async ({ path: rel }) => {
    try {
      const text = fs.readFileSync(resolveUserPath(rel), "utf8");
      return { content: [{ type: "text", text: text.length > 60_000 ? text.slice(0, 60_000) + "\n… (cut)" : text }] };
    } catch (e) {
      return { content: [{ type: "text", text: e.message }], isError: true };
    }
  },
);

await server.connect(new StdioServerTransport());
