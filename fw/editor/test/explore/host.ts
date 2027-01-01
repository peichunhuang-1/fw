// The graph (or tree) page in an ordinary browser, with the real extension behind it and no VS Code: what the explorer
// Bombadil clicks through (explore.spec.ts, ../../../docker/explore_editor.sh).
//
//   node host.js <port> <folder> <file> [seed]
//
// <folder> is a project of its own, thrown away afterwards; <file> is one of its *.graph.yaml, *.subgraph.yaml or
// *.tree.yaml. What VS Code would ask the user is answered at random, the same for the same seed. What goes wrong on this
// side is told to the page, where the specification sees it: an edit that breaks the file, an error nobody caught, an fw
// that crashed. At the end it writes what was done, so that a run that did nothing does not look like a good one.
import * as fs from "node:fs";
import * as http from "node:http";
import * as path from "node:path";
import { parseDocument } from "yaml";
import packageJson from "../../package.json";
import { TREE_VIEW_TYPE } from "../../shared/tree_protocol";
import { activate } from "../../src/extension";
import { VIEW_TYPE } from "../../src/graph_editor";
import * as standin from "./vscode_standin";

const [port, dir, file, seed = "1"] = process.argv.slice(2);
const editor = path.resolve(__dirname, "../../.."); // dist/test/explore/host.js
standin.root.dir = path.resolve(dir);
const viewType = file.endsWith(".tree.yaml") ? TREE_VIEW_TYPE : VIEW_TYPE;

// ---- Answers at random ----

let state = Number(seed) >>> 0;
function random(): number {
  state = (state + 0x6d2b79f5) >>> 0; // mulberry32
  let t = state;
  t = Math.imul(t ^ (t >>> 15), t | 1);
  t ^= t + Math.imul(t ^ (t >>> 7), t | 61);
  return ((t ^ (t >>> 14)) >>> 0) / 2 ** 32;
}
const oneOf = <T>(all: readonly T[]): T => all[Math.floor(random() * all.length)];

const TYPED = [
  "left_wheel",
  "x",
  "",
  "two words",
  "2nd",
  "名前",
  "cam.out",
  "a/b",
  "config://cam.yaml",
  "10ms",
  "100",
  "-1",
  "1.5",
  "fw/Not",
  "std_msgs/String",
  "a: b # c",
  "'",
  '"q"',
  "null",
  "true",
  "[a",
  "main",
  "n".repeat(120),
];

const log: string[] = [];
const say = (line: string) => void log.push(`${((Date.now() - started) / 1000).toFixed(2)} ${line}`);
const started = Date.now();
standin.answers.log = (channel, line) => say(`[${channel}] ${line}`);
standin.answers.pick = (title, rows) => {
  const real = rows.flatMap((r, i) => (typeof r !== "string" && "kind" in r && r.kind === -1 ? [] : [i]));
  const n = real.length === 0 || random() < 0.15 ? undefined : oneOf(real);
  say(`picked in "${title}": ${n === undefined ? "Escape" : JSON.stringify(rows[n])}`);
  return n;
};
standin.answers.type = (prompt, _problem, value) => {
  const typed = random() < 0.1 ? undefined : random() < 0.2 ? value : oneOf(TYPED);
  say(`typed at "${prompt}": ${typed === undefined ? "Escape" : JSON.stringify(typed)}`);
  return typed;
};
standin.answers.press = (message, buttons) => {
  const pressed = random() < 0.3 ? undefined : oneOf(buttons);
  say(`"${message}": ${pressed ?? "closed"}`);
  return pressed;
};

// ---- What goes wrong here ----

const problems: string[] = [];
let page: http.ServerResponse | null = null; // the browser's end of the events
const tellPage = () => page?.write(`event: host\ndata: ${JSON.stringify({ problems, blocks })}\n\n`);
function problem(what: string) {
  say(`PROBLEM ${what}`);
  problems.push(what);
  tellPage();
}
process.on("uncaughtException", (e) => problem(`uncaught in the extension: ${e.stack ?? e}`));
process.on("unhandledRejection", (e) => problem(`unhandled in the extension: ${(e as Error)?.stack ?? e}`));

const yamlProblem = (text: string) => parseDocument(text).errors[0]?.message ?? null;
let sound = true; // the text before the last change was YAML
standin.workspace.onDidChangeTextDocument(({ document }) => {
  const wrong = yamlProblem(document.getText());
  if (sound && wrong)
    problem(`an edit left ${path.basename(document.fileName)} no YAML: ${wrong}\n${document.getText()}`);
  sound = !wrong;
  counts.set("(edits)", (counts.get("(edits)") ?? 0) + 1);
});

const crashes = path.join(standin.root.dir, "crashed"); // written by the fw of explore_editor.sh
setInterval(() => {
  if (!fs.existsSync(crashes)) return;
  problem(`fw crashed: ${fs.readFileSync(crashes, "utf8").trim()}`);
  fs.rmSync(crashes);
}, 500).unref();

// ---- The context menu, as VS Code makes it from package.json ----

const keys = new Map<string, unknown>([["webviewId", viewType]]);
standin.commands.registerCommand("setContext", (key: string, value: unknown) => keys.set(key, value));

function holds(when: string, context: Record<string, unknown>): boolean {
  const value = (key: string) => context[key] ?? keys.get(key);
  return when.split("&&").every((term) => {
    const [, not, key, op, literal] = /^\s*(!?)([\w.]+)\s*(?:(==|!=)\s*'?([^']*?)'?)?\s*$/.exec(term) ?? [];
    if (!key) throw new Error(`a when this does not read: ${when}`);
    if (!op) return !!value(key) !== (not === "!");
    return (String(value(key)) === literal) === (op === "==");
  });
}

function menu(context: Record<string, unknown>) {
  const items = packageJson.contributes.menus["webview/context"].filter((m) => holds(m.when, context));
  if (items.length === 0) return;
  const { command } = oneOf(items);
  count(command);
  say(`menu: ${command} ${JSON.stringify(context)}`);
  void standin.commands.executeCommand(command, context);
}

// ---- The page ----

const counts = new Map<string, number>(); // what the page asked for, and how often
const count = (what: string) => counts.set(what, (counts.get(what) ?? 0) + 1);
let blocks: string[] = []; // that the page was told of and that stand outside groups: each has to be on it

const kept = new Map<string, unknown>();
activate({
  subscriptions: [],
  workspaceState: {
    keys: () => [...kept.keys()],
    get: (key: string) => kept.get(key),
    update: async (key: string, value: unknown) => void (value === undefined ? kept.delete(key) : kept.set(key, value)),
  },
  extensionUri: standin.Uri.file(editor),
  extension: { packageJSON: packageJson },
  extensionMode: standin.ExtensionMode.Production,
} as unknown as Parameters<typeof activate>[0]);

// The page is served once fw's blocks are in the palette: a run is the same from its first state on
let loaded: () => void;
const palette = new Promise<void>((ok) => (loaded = ok));

const opened = standin.openWith(path.join(standin.root.dir, file), viewType).then(async ({ doc, panel }) => {
  sound = yamlProblem(doc.getText()) === null;
  panel.send = (message) => {
    const m = message as {
      type: string;
      graph?: { blocks: { id: string }[]; groups: { blocks: string[] }[] } | null;
      items?: unknown[];
    };
    if (m.type === "palette" && m.items!.length > 0) loaded();
    if (viewType === VIEW_TYPE && m.type === "graph") {
      const grouped = new Set(m.graph?.groups.flatMap((g) => g.blocks));
      blocks = m.graph?.blocks.map((b) => b.id).filter((id) => !grouped.has(id)) ?? [];
      tellPage();
    }
    page?.write(`data: ${JSON.stringify(message)}\n\n`);
  };
  await palette;
  return { doc, panel };
});

const SHIM = `(() => {
  const events = new EventSource("/events");
  let last = new Promise((ok) => (events.onopen = ok));
  const post = (to, body) => void (last = last.then(() => fetch(to, { method: "POST", body: JSON.stringify(body) })));
  events.onmessage = (e) => window.dispatchEvent(new MessageEvent("message", { data: JSON.parse(e.data) }));
  window.fwHost = { problems: [], blocks: [] };
  events.addEventListener("host", (e) => (window.fwHost = JSON.parse(e.data)));
  window.acquireVsCodeApi = () => ({
    postMessage: (m) => post("/message", m),
    getState: () => JSON.parse(sessionStorage.getItem("state") ?? "null") ?? undefined,
    setState: (s) => (sessionStorage.setItem("state", JSON.stringify(s)), s),
  });
  window.fwMenu = (context) => post("/menu", context);
  window.fwKey = (key) => post("/key", key);
})();`;

async function answer(req: http.IncomingMessage, res: http.ServerResponse) {
  const { doc, panel } = await opened;
  const url = req.url ?? "/";
  if (req.method === "POST") {
    let body = "";
    for await (const chunk of req) body += chunk;
    const sent = JSON.parse(body);
    res.writeHead(204).end();
    if (url === "/menu") return menu(sent);
    if (url === "/key") {
      count(`(${sent})`);
      return void (sent === "save" ? await doc.save() : doc.step(sent === "undo"));
    }
    count(sent.type);
    if (sent.type === "pageError") return problem(`page: ${sent.message}\n${sent.stack}`);
    if (sent.type === "csp") return problem(`blocked by the page's policy: ${sent.directive} ${sent.blocked}`);
    if (sent.type !== "ready") say(`page: ${JSON.stringify(sent).slice(0, 400)}`);
    return panel.receive(sent);
  }
  if (url === "/events") {
    res.writeHead(200, { "content-type": "text/event-stream", "cache-control": "no-store" });
    page = res;
    return tellPage();
  }
  if (url === "/shim.js") return void res.writeHead(200, { "content-type": "text/javascript" }).end(SHIM);
  if (url.startsWith("/dist/")) {
    const name = path.basename(url);
    const type = name.endsWith(".css") ? "text/css" : "text/javascript";
    return void res.writeHead(200, { "content-type": type }).end(fs.readFileSync(path.join(editor, "dist", name)));
  }
  if (url !== "/") return void res.writeHead(204).end(); // the browser asks for an icon
  const nonce = /'nonce-([^']+)'/.exec(panel.webview.html)![1];
  const html = panel.webview.html
    .replace("default-src 'none'", "default-src 'none'; connect-src 'self'")
    .replace("<script ", `<script nonce="${nonce}" src="/shim.js"></script>\n<script `);
  res.writeHead(200, { "content-type": "text/html", "cache-control": "no-store" }).end(html);
}

const server = http.createServer((req, res) => {
  answer(req, res).catch((e) => {
    problem(`the explorer's host: ${e.stack}`);
    res.end();
  });
});
server.listen(Number(port), "127.0.0.1", () => console.log(`http://127.0.0.1:${port}/`));

process.on("SIGTERM", async () => {
  const { doc } = await opened;
  fs.writeFileSync(path.join(standin.root.dir, "explored.log"), log.join("\n") + "\n");
  fs.writeFileSync(path.join(standin.root.dir, "explored.yaml"), doc.getText());
  console.log(
    [...counts]
      .sort((a, b) => b[1] - a[1])
      .map(([what, n]) => `  ${n} ${what}`)
      .join("\n"),
  );
  for (const p of problems) console.log(`problem: ${p}`);
  process.exit(problems.length > 0 ? 1 : 0);
});
