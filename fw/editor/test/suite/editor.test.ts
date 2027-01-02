import assert from "node:assert/strict";
import { execFileSync, spawn } from "node:child_process";
import * as fs from "node:fs";
import * as path from "node:path";
import { isDeepStrictEqual } from "node:util";
import * as vscode from "vscode";
import { parse as parseYaml } from "yaml";
import type { LinePoint } from "../../shared/protocol";
import type { ReplaceCandidate } from "../../src/block_ports";
import type { BuildSteps } from "../../src/block_ui";
import { buildProject } from "../../src/block_ui";
import type { GraphEditor, GraphSession } from "../../src/graph_editor";
import { NEW_ONE } from "../../src/graph_editor";
import type { GraphOperation } from "../../src/graph_operations";
import { projectRoot } from "../../src/graph_run";
import { installPackage, manifestBlock } from "./package";

const HEAD = "version: 1\nros_distro: humble\nboxes:\n  main:\n    blocks:\n";
const GOOD = HEAD + "      a: { algorithm: fw/Not }\n      b: { algorithm: fw/Not }\nedges:\n  - a.out -> b.a\n";
const CYCLE =
  HEAD + "      a: { algorithm: fw/Not }\n      b: { algorithm: fw/Not }\nedges:\n  - a.out -> b.a\n  - b.out -> a.a\n";

const RICH =
  HEAD +
  `      cam: { driver: stereo_camera }
      gate: { algorithm: fw/Gate, init: { when: true } }
      n1: { algorithm: fw/Not }
      n2: { algorithm: fw/Not }
      n3: { algorithm: fw/Not }
edges:
  - config://cam.yaml -> cam.params
  - cam.left -> gate.in
  - gate.out -> [n1.a, n3.b]
  - n1.out -> n3.a
  - n3.out -> out://logs/x.mcap
  - n3.out -> ghost.in
`;

const TWO_BOXES = `version: 1
ros_distro: humble
boxes:
  p:
    blocks:
      a: { algorithm: fw/Not }
      b: { algorithm: fw/Not }
  q:
    blocks:
      c: { algorithm: fw/Not }
      d: { algorithm: fw/Not }
edges:
  - a.out -> b.a
  - b.out -> c.a
`;

type Rect = { x: number; y: number; width: number; height: number };
const NODES = ".react-flow__node:not(.react-flow__node-box):not(.react-flow__node-group):not(.react-flow__node-world)"; // the graph's own: not the robot's, in every graph
const EDGES = ".react-flow__edge:not(.edge-lit)"; // not the copies of those in focus
const EDGE_LINES = `${EDGES} .react-flow__edge-path`;
const frame = (box: string) => `.box-frame[data-box="${box}"]`;

const root = vscode.workspace.workspaceFolders![0]!.uri.fsPath;
const setupScript = path.join(root, "install/setup.bash");
const extraPrefix = path.join(root, "install");
let counter = 0;

async function until<T>(
  what: string,
  get: () => T | Promise<T>,
  ok: (v: T) => boolean = Boolean,
  ms = 20_000,
): Promise<T> {
  const end = Date.now() + ms;
  let last = await get();
  while (!ok(last)) {
    if (Date.now() > end) assert.fail(`${what}: still ${JSON.stringify(last)}`);
    await new Promise((r) => setTimeout(r, 50));
    last = await get();
  }
  return last;
}

function writeSetup(script = setupScript, binDir = process.env.FW_BIN_DIR!) {
  fs.mkdirSync(path.dirname(script), { recursive: true });
  const prefixes = [process.env.FW_TEST_SAMPLE, extraPrefix].filter(Boolean).join(":");
  fs.writeFileSync(
    script,
    `echo "a setup script may print" \nexport PATH="${binDir}:$PATH"\nexport AMENT_PREFIX_PATH="${prefixes}"\n`,
  );
}

async function editorApi(): Promise<GraphEditor> {
  const ext = vscode.extensions.all.find((e) => e.packageJSON.name === "fw-graph-editor")!;
  return (await ext.activate()) as GraphEditor;
}

async function open(text: string): Promise<{ uri: vscode.Uri; session: GraphSession }> {
  const uri = vscode.Uri.file(path.join(root, "graphs", `t${++counter}.graph.yaml`));
  fs.writeFileSync(uri.fsPath, text);
  await vscode.commands.executeCommand("vscode.openWith", uri, "fw.graph");
  const api = await editorApi();
  const session = await until("the session", () => api.session(uri));
  return { uri, session: session! };
}

// A recording with one message on each topic: no index, as a run that was killed leaves it
function mcap(topics: [topic: string, type: string][]): Buffer {
  const u16 = (n: number) => Buffer.from([n & 255, n >> 8]);
  const u32 = (n: number) => Buffer.concat([u16(n & 65535), u16(n >>> 16)]);
  const u64 = (n: number) => Buffer.concat([u32(n), u32(0)]);
  const text = (t: string) => Buffer.concat([u32(Buffer.byteLength(t)), Buffer.from(t)]);
  const record = (op: number, ...parts: Buffer[]) => {
    const content = Buffer.concat(parts);
    return Buffer.concat([Buffer.from([op]), u64(content.length), content]);
  };
  const magic = Buffer.from("\x89MCAP0\r\n", "latin1");
  const messages = topics.flatMap(([topic, type], i) => [
    record(3, u16(i + 1), text(type), text("ros2msg"), text("")), // schema
    record(4, u16(i + 1), u16(i + 1), text(topic), text("cdr"), u32(0)), // channel
    record(5, u16(i + 1), u32(0), u64(1), u64(1), Buffer.from([0, 1, 0, 0])), // message
  ]);
  const end = [record(15, u32(0)), record(2, u64(0), u64(0), u32(0))]; // data end, footer
  return Buffer.concat([magic, record(1, text("ros2"), text("fw's tests")), ...messages, ...end, magic]);
}

const closeAll = () => vscode.commands.executeCommand("workbench.action.closeAllEditors");
const count = (s: GraphSession, selector: string) => s.probe({ action: "count", selector }) as Promise<number>;
const attrs = (s: GraphSession, selector: string, name: string, group?: string) =>
  s.probe({ action: "attrs", selector, name }, group) as Promise<string[]>;
// The lines as they are drawn, each by points along it. `group`: in that group's tab
const linesOf = (s: GraphSession, group?: string) =>
  s.probe({ action: "lines" }, group) as Promise<Record<string, LinePoint[]>>;
// px from a point to a line
const far = (p: LinePoint, line: LinePoint[]) =>
  Math.min(
    ...line.slice(1).map((b, i) => {
      const a = line[i];
      const [dx, dy] = [b.x - a!.x, b.y - a!.y];
      const t = Math.max(0, Math.min(1, ((p.x - a!.x) * dx + (p.y - a!.y) * dy) / (dx * dx + dy * dy || 1)));
      return Math.hypot(p.x - a!.x - t * dx, p.y - a!.y - t * dy);
    }),
  );
const LIT = ".react-flow__edge.edge-lit:not(.edge-pinned)"; // by the mouse, not by a click
const CHOSEN = ".react-flow__edge.selected";
// The details open folded (details_fold.tsx): their bar names what is selected, or the graph, and opened once they stay
// open for what is selected next. `group`: in that group's tab
async function openDetails(s: GraphSession, group?: string) {
  await until(
    "the details bar",
    () => s.probe({ action: "count", selector: "#details-toggle" }, group) as Promise<number>,
    (n) => n === 1,
  );
  await s.probe({ action: "click", selector: '#details-toggle[aria-expanded="false"]' }, group);
}
const errorsOf = (uri: vscode.Uri) =>
  vscode.languages.getDiagnostics(uri).filter((d) => d.severity === vscode.DiagnosticSeverity.Error);

// A window the system has not given focus can ignore undo, and nothing here can give it focus (it happened in about
// one run in six, and only then). The key itself was tried with real input, where the window always has focus.
async function undoIfFocused(command = "undo"): Promise<boolean> {
  if (!vscode.window.state.focused) {
    console.log(`    (this window has no focus: ${command} not tested)`);
    return false;
  }
  await vscode.commands.executeCommand(command);
  return true;
}

async function replaceAll(doc: vscode.TextDocument, text: string) {
  const edit = new vscode.WorkspaceEdit();
  edit.replace(doc.uri, new vscode.Range(0, 0, doc.lineCount, 0), text);
  assert.ok(await vscode.workspace.applyEdit(edit));
}

suite("graph editor", () => {
  setup(() => writeSetup());
  teardown(async () => {
    await vscode.workspace
      .getConfiguration("fw")
      .update("setupScript", undefined, vscode.ConfigurationTarget.Workspace);
    await vscode.commands.executeCommand("workbench.action.revertAndCloseActiveEditor").then(undefined, () => {});
    await closeAll();
  });

  test("React Flow draws under the webview's content security policy", async () => {
    const { session } = await open(GOOD);
    await until(
      "two nodes",
      () => count(session, NODES),
      (n) => n === 2,
    );
    // An edge only appears once both nodes were measured, so the whole chain ran
    await until(
      "the edge",
      () => count(session, EDGE_LINES),
      (n) => n === 1,
    );
    assert.equal(
      await session.probe({ action: "style", selector: ".react-flow__node", property: "position" }),
      "absolute",
      "the stylesheet applies",
    );
    assert.ok(((await session.probe({ action: "width", selector: ".block" })) as number) > 0, "nodes have a size");
    assert.equal(await session.probe({ action: "text", selector: ".block-type-text" }), "fw/Not");

    // Zooming goes through d3-zoom and the viewport's transform
    const transform = () =>
      session.probe({ action: "style", selector: ".react-flow__viewport", property: "transform" });
    await until("the first fit", transform, (t) => t !== "none" && t !== null);
    const before = await transform();
    assert.equal(await session.probe({ action: "click", selector: ".react-flow__controls-zoomout" }), true);
    await until("the zoom", transform, (t) => t !== before);

    assert.deepEqual(session.cspViolations, []);

    // ... and that empty list means something: an inline style is refused and reported
    await session.probe({ action: "breakPolicy" });
    await until(
      "the violation",
      () => session.cspViolations,
      (v) => v.length === 1,
    );
    assert.match(session.cspViolations[0]!, /^style-src-elem/);
  });

  test("URIs, several targets and an edge to nothing are all drawn as far as they make sense", async () => {
    const { session } = await open(RICH);
    await until(
      "the nodes",
      () => count(session, NODES),
      (n) => n === 7,
    );
    await until(
      "the edges",
      () => count(session, EDGE_LINES),
      (n) => n === 6,
    );
    assert.equal(await count(session, ".uri"), 2);
    assert.equal(await session.probe({ action: "text", selector: ".uri" }), "config://cam.yaml");
    assert.deepEqual(session.cspViolations, []);
  });

  test("double-clicking a config URI opens its file under the package config directory", async () => {
    const { uri, session } = await open(RICH);
    await until(
      "the config URI",
      () => count(session, ".uri"),
      (n) => n === 2,
    );
    const opened: string[] = [];
    session.openFile = async (file) => {
      opened.push(file);
    };
    const file = path.join(projectRoot(uri.fsPath), "config", "cam.yaml");
    fs.mkdirSync(path.dirname(file), { recursive: true });
    fs.writeFileSync(file, "a: 1\n");
    try {
      assert.equal(await session.probe({ action: "dblclick", selector: ".uri" }), true);
      await until(
        "the config file open request",
        () => opened.length,
        (n) => n === 1,
      );
      assert.equal(opened[0], file);
    } finally {
      fs.rmSync(file);
    }
  });

  test("double-clicking a config URI whose file is missing says so and opens nothing", async () => {
    const { uri, session } = await open(RICH);
    await until(
      "the config URI",
      () => count(session, ".uri"),
      (n) => n === 2,
    );
    const opened: string[] = [];
    const told: string[] = [];
    session.openFile = async (file) => {
      opened.push(file);
    };
    session.tell = (m) => void told.push(m);
    const file = path.join(projectRoot(uri.fsPath), "config", "cam.yaml");
    assert.ok(!fs.existsSync(file));
    assert.equal(await session.probe({ action: "dblclick", selector: ".uri" }), true);
    await until(
      "the notice",
      () => told.length,
      (n) => n === 1,
    );
    assert.equal(told[0], `Config file not found: ${file}`);
    assert.deepEqual(opened, []);
  });

  test("edges stay through edits, and follow ports that come and go", async () => {
    const { uri, session } = await open(GOOD);
    await until(
      "the edge",
      () => count(session, EDGE_LINES),
      (n) => n === 1,
    );
    const doc = await vscode.workspace.openTextDocument(uri);
    // Same blocks, same sizes: the edge must survive it
    await replaceAll(doc, GOOD + "# a comment\n");
    await replaceAll(doc, CYCLE);
    await until(
      "the second edge, on ports that are new",
      () => count(session, EDGE_LINES),
      (n) => n === 2,
      5_000,
    );
    await replaceAll(doc, GOOD);
    await until(
      "back to one",
      () => count(session, EDGE_LINES),
      (n) => n === 1,
      5_000,
    );
    await new Promise((r) => setTimeout(r, 500));
    assert.equal(await count(session, EDGE_LINES), 1, "and it stays");
  });

  test("problems show on the right line, and unsaved text is what gets checked", async () => {
    const { uri, session } = await open(CYCLE);
    const found = await until(
      "R1",
      () => errorsOf(uri).filter((d) => d.code === "R1"),
      (d) => d.length === 1,
    );
    assert.equal(found[0]!.source, "fw check");
    assert.ok(
      [8, 9].includes(found[0]!.range.start.line),
      `the line of an edge on the cycle, not ${found[0]!.range.start.line}`,
    );
    await until(
      "both edges",
      () => count(session, EDGE_LINES),
      (n) => n === 2,
    );

    const doc = await vscode.workspace.openTextDocument(uri);
    await replaceAll(doc, GOOD);
    await until(
      "R1 gone",
      () => errorsOf(uri),
      (d) => d.length === 0,
    );
    await until(
      "one edge",
      () => count(session, EDGE_LINES),
      (n) => n === 1,
    );
    assert.equal(fs.readFileSync(uri.fsPath, "utf8"), CYCLE, "the file was not touched");
    assert.ok(doc.isDirty);

    // Undo is VS Code's, and the canvas follows
    if (await undoIfFocused()) {
      await until(
        "R1 back",
        () => ({
          errors: errorsOf(uri).length,
          undone: doc.getText() === CYCLE,
          dirty: doc.isDirty,
          tab: vscode.window.tabGroups.activeTabGroup.activeTab?.label,
        }),
        (s) => s.errors === 1,
      );
      await until(
        "two edges",
        () => count(session, EDGE_LINES),
        (n) => n === 2,
      );
    }
  });

  test("text that does not parse keeps the last graph and says why", async () => {
    const { uri, session } = await open(GOOD);
    await until(
      "two nodes",
      () => count(session, NODES),
      (n) => n === 2,
    );
    const doc = await vscode.workspace.openTextDocument(uri);
    await replaceAll(doc, "boxes: [\n");
    await until(
      "the banner",
      () => count(session, "#parse-error"),
      (n) => n === 1,
    );
    assert.equal(await count(session, NODES), 2);
    const errors = await until(
      "the YAML error",
      () => errorsOf(uri),
      (d) => d.length > 0,
    );
    assert.ok(errors[0]!.range.start.line >= 0);
    await replaceAll(doc, GOOD);
    await until(
      "the banner gone",
      () => count(session, "#parse-error"),
      (n) => n === 0,
    );
  });

  test("a graph of a project not built yet can be changed: fw is the window's", async () => {
    fs.rmSync(setupScript);
    const api = await editorApi();
    const { rosSetupScript } = api;
    const { PATH } = process.env;
    const ros = path.join(root, "ros", "setup.bash");
    try {
      const { uri, session } = await open(CYCLE);
      const added = (name: string) =>
        (session as unknown as { edit(ops: GraphOperation[]): Promise<boolean> }).edit([{ op: "add_box", name }]);
      const before = await textOf(uri);
      await until(
        "the page",
        () => count(session, NODES),
        (n) => n === 2,
      );
      api.rosSetupScript = () => null;
      process.env.PATH = "/usr/bin:/bin";
      assert.equal(await added("none"), false, "no fw anywhere");
      assert.equal(await textOf(uri), before);
      await until(
        "why, on the canvas",
        () => session.probe({ action: "text", selector: "#edit-error" }),
        (t) => typeof t === "string" && t.includes("build the project first"),
      );
      process.env.PATH = `${process.env.FW_BIN_DIR}:/usr/bin:/bin`;
      assert.ok(await added("windows"), "the window's own");
      process.env.PATH = "/usr/bin:/bin";
      writeSetup(ros);
      api.rosSetupScript = () => ros;
      assert.ok(await added("of_ros"), "the window's ROS");
      const text = await textOf(uri);
      assert.ok(text.includes("  windows:") && text.includes("  of_ros:"), text);
    } finally {
      process.env.PATH = PATH;
      api.rosSetupScript = rosSetupScript;
      writeSetup();
    }
  });

  test("a project not built yet says so, and recovers when the setup script appears", async () => {
    fs.rmSync(setupScript);
    const { uri, session } = await open(CYCLE);
    await until(
      "the hint",
      () => session.probe({ action: "text", selector: "#check-status" }),
      (t) => typeof t === "string" && t.includes("fw: Build"),
    );
    assert.equal(errorsOf(uri).length, 0);
    await until(
      "nodes anyway",
      () => count(session, NODES),
      (n) => n === 2,
    );
    // What to do about it is a button: on the banner, and on the palette, which says why it has no blocks
    assert.equal(await count(session, "#status-build"), 1);
    await until(
      "the palette's hint",
      () => count(session, "#palette-hint button"),
      (n) => n === 1,
    );
    assert.ok((await vscode.commands.getCommands(true)).includes("fw.build"), "and in the command palette");
    writeSetup();
    await until(
      "the check ran",
      () => errorsOf(uri),
      (d) => d.length === 1,
    );
    await until(
      "the hint gone",
      () => count(session, "#check-status"),
      (n) => n === 0,
    );
    await until(
      "the palette's hint gone",
      () => count(session, "#palette-hint"),
      (n) => n === 0,
    );
  });

  test("a crashing check stays in its process and clears what an earlier run said", async () => {
    const { uri, session } = await open(CYCLE);
    await until(
      "R1",
      () => errorsOf(uri),
      (d) => d.length === 1,
    );

    const fake = path.join(process.env.FW_TEST_SCRATCH!, "crash-bin");
    fs.mkdirSync(fake, { recursive: true });
    fs.writeFileSync(path.join(fake, "fw"), '#!/bin/sh\necho "boom in a block" >&2\nkill -SEGV $$\n', { mode: 0o755 });
    const other = path.join(process.env.FW_TEST_SCRATCH!, "crash-setup.bash");
    writeSetup(other, fake);
    await vscode.workspace.getConfiguration("fw").update("setupScript", other, vscode.ConfigurationTarget.Workspace);
    const message = await until(
      "the crash",
      () => session.probe({ action: "text", selector: "#check-status" }),
      (t) => typeof t === "string" && t.includes("SIGSEGV"),
    );
    assert.match(message as string, /boom in a block/);
    assert.equal(await count(session, "#status-build"), 0, "a build would not help it");
    assert.equal(errorsOf(uri).length, 0);

    await vscode.workspace
      .getConfiguration("fw")
      .update("setupScript", undefined, vscode.ConfigurationTarget.Workspace);
    await until(
      "R1 again",
      () => errorsOf(uri),
      (d) => d.length === 1,
    );
  });

  test("a change from outside the editor reaches the canvas and the check", async () => {
    const { uri, session } = await open(GOOD);
    await until(
      "one edge",
      () => count(session, EDGE_LINES),
      (n) => n === 1,
    );
    fs.writeFileSync(uri.fsPath, CYCLE);
    await until(
      "two edges",
      () => count(session, EDGE_LINES),
      (n) => n === 2,
    );
    await until(
      "R1",
      () => errorsOf(uri),
      (d) => d.length === 1,
    );
  });

  test("two tabs share one document; problems last until the last tab closes", async () => {
    const { uri, session } = await open(CYCLE);
    await until(
      "R1",
      () => errorsOf(uri),
      (d) => d.length === 1,
    );
    await vscode.commands.executeCommand("workbench.action.splitEditorRight");
    await until(
      "the second tab",
      () => session.panelCount,
      (n) => n === 2,
    );
    await vscode.commands.executeCommand("workbench.action.closeActiveEditor");
    await until(
      "one tab left",
      () => session.panelCount,
      (n) => n === 1,
    );
    assert.equal(errorsOf(uri).length, 1);
    await closeAll();
    await until(
      "problems cleared",
      () => vscode.languages.getDiagnostics(uri),
      (d) => d.length === 0,
    );
    assert.equal((await editorApi()).session(uri), undefined);
  });

  test("a graph file opens on the canvas unless asked otherwise", async () => {
    const uri = vscode.Uri.file(path.join(root, "graphs", `t${++counter}.graph.yaml`));
    fs.writeFileSync(uri.fsPath, GOOD);
    await vscode.commands.executeCommand("vscode.open", uri);
    const input = await until("the tab", () => vscode.window.tabGroups.activeTabGroup.activeTab?.input);
    assert.ok(input instanceof vscode.TabInputCustom, "a custom editor's tab");
    assert.equal(input.viewType, "fw.graph");
  });

  // ---- Editing on the canvas ----

  const node = (id: string) => `.react-flow__node[data-id="${id}"]`;
  const handle = (port: string) => `[data-port="${port}"] .react-flow__handle`;
  const textOf = async (uri: vscode.Uri) => (await vscode.workspace.openTextDocument(uri)).getText();
  const layoutOf = (uri: vscode.Uri) => uri.fsPath.replace(/\.yaml$/, "") + ".layout.json";
  const nodesReady = (s: GraphSession, n: number) =>
    until(
      "the nodes",
      () => count(s, NODES),
      (c) => c === n,
    );
  const paletteReady = (s: GraphSession) =>
    until(
      "the palette",
      () => count(s, ".palette-item"),
      (c) => c > 0,
    );
  const place = async (s: GraphSession, id: string) => {
    const m = /matrix\(1, 0, 0, 1, (-?[\d.]+), (-?[\d.]+)\)/.exec(
      String(await s.probe({ action: "style", selector: node(id), property: "transform" })),
    );
    return m ? `${Math.round(Number(m[1]))},${Math.round(Number(m[2]))}` : null;
  };
  const editedTo = (uri: vscode.Uri, want: (t: string) => boolean) => until("the edit", () => textOf(uri), want, 5_000);
  const settled = () => new Promise((r) => setTimeout(r, 300)); // React Flow finds handles by measuring, after they are drawn
  // The canvas can be narrow, with what earlier tests left open beside it: nothing can be dragged from outside it
  const intoView = async (s: GraphSession, ...ids: string[]) => {
    await s.probe({ action: "click", selector: ".react-flow__controls-fitview" });
    await settled();
    for (const id of ids)
      await until(
        `${id} in view`,
        () => s.probe({ action: "onCanvas", selector: node(id) }),
        (v) => v === true,
        3_000,
      );
  };

  // A block dropped on another node goes beside it, not over it (centered on the pointer when that is clear)
  test("a drop on a node places the new one clear of it", async () => {
    const { uri, session } = await open(HEAD + "      a:   { algorithm: fw/Not }\nedges: []\n");
    await paletteReady(session);
    await until(
      "measured",
      () => count(session, node("a")),
      (n) => n === 1,
    );
    await session.probe({ action: "paletteDropOn", item: '.palette-item[data-item="ticker"]', on: node("a") });
    await editedTo(uri, (t) => t.includes("ticker_1"));
    await until(
      "the new node",
      () => count(session, node("ticker_1")),
      (n) => n === 1,
    );
    type R = { x: number; y: number; width: number; height: number };
    const a = (await session.probe({ action: "rect", selector: node("a") })) as R;
    const b = (await until(
      "placed",
      async () => (await session.probe({ action: "rect", selector: node("ticker_1") })) as R | null,
      (r) => r !== null,
    )) as R;
    const apart = b.x >= a.x + a.width || a.x >= b.x + b.width || b.y >= a.y + a.height || a.y >= b.y + b.height;
    assert.ok(apart, `ticker_1 ${JSON.stringify(b)} over a ${JSON.stringify(a)}`);
  });

  test("the palette has built-in and package blocks, and a drop writes one line", async () => {
    const COMMENTED = HEAD + "      a:   { algorithm: fw/Not }   # aligned by hand\nedges: []\n";
    const { uri, session } = await open(COMMENTED);
    await paletteReady(session);
    assert.ok(((await session.probe({ action: "texts", selector: ".palette-item" })) as string[]).includes("fw/Not"));
    assert.equal(await count(session, '.palette-item[data-item="ticker"]'), 1);
    assert.equal(
      await count(session, '.palette-item[data-item="sample/Counts"]'),
      1,
      "a resource type some block uses",
    );
    assert.equal(await session.probe({ action: "text", selector: "summary" }), "fw_sample");

    await session.probe({ action: "paletteDropOn", item: '.palette-item[data-item="ticker"]', on: frame("main") });
    const text = await editedTo(uri, (t) => t.includes("ticker_1"));
    assert.equal(
      text,
      HEAD + "      a:   { algorithm: fw/Not }   # aligned by hand\n      ticker_1: { driver: ticker }\nedges: []\n",
    );
    await until(
      "the new node",
      () => count(session, node("ticker_1")),
      (n) => n === 1,
    );
    await until(
      "its ports",
      () => count(session, '[data-port="ticker_1.tick"]'),
      (n) => n === 1,
    );
    const saved = JSON.parse(fs.readFileSync(layoutOf(uri), "utf8"));
    assert.equal(saved.version, 1);
    assert.ok(saved.nodes.ticker_1 && saved.nodes.a, "what was placed automatically is fixed too");

    // A required key is not guessed: fw check says it is missing
    await session.probe({ action: "paletteDropOn", item: '.palette-item[data-item="fw/Compare"]', on: frame("main") });
    await editedTo(uri, (t) => t.includes("compare_1: { algorithm: fw/Compare }"));
    await until(
      "what fw check says of it",
      () => errorsOf(uri).filter((d) => d.message.includes("compare_1")),
      (d) => d.length > 0,
    );

    if (await undoIfFocused()) {
      await editedTo(uri, (t) => !t.includes("compare_1"));
      if (await undoIfFocused()) await editedTo(uri, (t) => t === COMMENTED);
    }
  });

  // A *.subgraph.yaml on the canvas, its blocks shown in one box and written at the file's top
  test("a sub-graph file opens on the canvas: a drop and Expose write its own blocks: and ports:", async () => {
    const SUB = "version: 1\nblocks:\n  a:   { algorithm: fw/Not }   # aligned by hand\nedges: []\n";
    const dir = path.join(root, "graphs", "subgraphs");
    fs.mkdirSync(dir, { recursive: true });
    const uri = vscode.Uri.file(path.join(dir, `s${++counter}.subgraph.yaml`));
    fs.writeFileSync(uri.fsPath, SUB);
    await vscode.commands.executeCommand("vscode.open", uri);
    const input = await until("the tab", () => vscode.window.tabGroups.activeTabGroup.activeTab?.input);
    assert.ok(input instanceof vscode.TabInputCustom && input.viewType === "fw.graph", "it opens on the canvas");
    const api = await editorApi();
    const session = (await until("the session", () => api.session(uri)))!;
    assert.ok(session.subgraphMode);
    await paletteReady(session);
    await until(
      "its box",
      () => count(session, frame("subgraph")),
      (n) => n === 1,
    );
    // It drives no robot of its own: no robot node, no Real | Sim, and Add robot… says where the robot goes
    assert.equal(await count(session, ".react-flow__node-world"), 0, "no robot node");
    assert.equal(await count(session, "#target-switch"), 0, "no Real | Sim");
    assert.equal(await session.addRobot(), false);
    assert.ok(
      !((await session.probe({ action: "texts", selector: ".palette-item" })) as string[]).includes(
        `subgraphs/${path.basename(uri.fsPath)}`,
      ),
      "it cannot place itself",
    );

    await session.probe({ action: "paletteDropOn", item: '.palette-item[data-item="ticker"]', on: frame("subgraph") });
    await editedTo(
      uri,
      (t) =>
        t ===
        "version: 1\nblocks:\n  a:   { algorithm: fw/Not }   # aligned by hand\n  ticker_1: { driver: ticker }\nedges: []\n",
    );

    session.ask = async () => "result";
    await session.exposePort("a", "out", "out");
    await editedTo(uri, (t) => t.endsWith("edges: []\nports:\n  outputs:\n    result: { from: a.out }\n"));
    await until(
      "its port on the boundary",
      () => count(session, node("port://result")),
      (n) => n === 1,
    );
    // No check of its own, and no problems from one: the graphs that place it say what is wrong
    assert.equal(errorsOf(uri).length, 0);
  });

  // An installed package's sub-graph is shown, never changed; its parameters change through
  // the instance's config overrides file
  test("an installed sub-graph opens on the canvas read-only: a drop is refused and nothing is written", async () => {
    const share = path.join(extraPrefix, "share", `ro_pkg${++counter}`);
    fs.mkdirSync(path.join(share, "subgraphs"), { recursive: true });
    fs.writeFileSync(path.join(share, "fw_manifest.json"), "{}");
    const SUB = "version: 1\nblocks:\n  a: { algorithm: fw/Not }\nedges: []\n";
    const uri = vscode.Uri.file(path.join(share, "subgraphs", "x.subgraph.yaml"));
    fs.writeFileSync(uri.fsPath, SUB);
    try {
      await vscode.commands.executeCommand("vscode.openWith", uri, "fw.graph");
      const api = await editorApi();
      const session = (await until("the session", () => api.session(uri)))!;
      await until(
        "the read-only banner",
        () => count(session, "#read-only"),
        (n) => n === 1,
      );
      await paletteReady(session);
      await until(
        "its box",
        () => count(session, frame("subgraph")),
        (n) => n === 1,
      );
      await session.probe({
        action: "paletteDropOn",
        item: '.palette-item[data-item="ticker"]',
        on: frame("subgraph"),
      });
      await new Promise((r) => setTimeout(r, 500));
      assert.equal((await vscode.workspace.openTextDocument(uri)).getText(), SUB, "the text is as it was");
      assert.equal(fs.readFileSync(uri.fsPath, "utf8"), SUB);
      assert.ok(!fs.existsSync(layoutOf(uri)), "no layout file in the package's folder");
    } finally {
      await closeAll();
      fs.rmSync(share, { recursive: true, force: true });
    }
  });

  test("Create Config Overrides on a sub-graph instance's config pin writes a template of what it reads, and connects it", async () => {
    const sub = `c${++counter}.subgraph.yaml`;
    const dir = path.join(root, "graphs", "subgraphs");
    fs.mkdirSync(dir, { recursive: true });
    fs.writeFileSync(
      path.join(dir, sub),
      "version: 1\nblocks:\n  cam: { driver: stereo_camera }\nedges:\n  - config://cam.yaml -> cam.params\n",
    );
    const cam = path.join(root, "config", "cam.yaml");
    fs.mkdirSync(path.dirname(cam), { recursive: true });
    fs.writeFileSync(cam, "fps: 30\n");
    const name = `rig${counter}`;
    const overrides = path.join(root, "config", `${name}.yaml`);
    try {
      const { uri, session } = await open(HEAD + `      ${name}: { subgraph: subgraphs/${sub} }\n`);
      await until(
        "the config pin",
        () => count(session, ".port-config"),
        (n) => n === 1,
      );
      const told: string[] = [];
      const opened: string[] = [];
      session.tell = (m) => void told.push(m);
      session.openFile = async (file) => {
        opened.push(file);
      };
      // fw check says which files it reads; until it has, it is asked again
      await until("the overrides file", async () => {
        if (!fs.existsSync(overrides)) await session.configOverrides(name);
        return fs.existsSync(overrides);
      });
      const text = fs.readFileSync(overrides, "utf8");
      assert.match(text, /^# cam\.yaml:   # defaults: /m, "each file it reads, commented out");
      assert.match(text, /^#   fps: 30$/m, "with its defaults");
      await editedTo(uri, (t) => t.includes(`  - config://${name}.yaml -> ${name}.config\n`));
      await until(
        "it opens",
        () => opened.length,
        (n) => n === 1,
      );
      assert.equal(opened[0], overrides);
      // connected now: the pin opens what is there
      await session.configOverrides(name);
      await until(
        "it opens again",
        () => opened.length,
        (n) => n === 2,
      );
      assert.equal(opened[1], overrides);
    } finally {
      for (const f of [cam, overrides, path.join(dir, sub)]) fs.rmSync(f, { force: true });
    }
  });

  test("the graph's Auto layout leaves the tab of a sub-graph it places, and its layout file, as they are", async () => {
    const dir = path.join(root, "graphs", "subgraphs");
    fs.mkdirSync(dir, { recursive: true });
    const file = path.join(dir, `l${++counter}.subgraph.yaml`);
    fs.writeFileSync(
      file,
      "version: 1\nblocks:\n  e: { device: Encoder }\n  a: { algorithm: Arm }\nedges:\n  - e.angle -> a.joint\n",
    );
    const inside = vscode.Uri.file(file);
    const layout = JSON.stringify({ version: 1, nodes: { e: { x: 700, y: 500 }, a: { x: 500, y: 900 } } });
    fs.writeFileSync(layoutOf(inside), layout);
    try {
      const { uri, session } = await open(
        HEAD + `      rig: { subgraph: subgraphs/${path.basename(file)} }\n      t: { driver: ticker }\n`,
      );
      await until(
        "the instance",
        () => count(session, node("rig")),
        (n) => n === 1,
      );
      await session.probe({ action: "dblclick", selector: `${node("rig")} .block-head` });
      const api = await editorApi();
      const own = (await until("its tab", () => api.session(inside)))!;
      await until(
        "its blocks",
        () => count(own, node("a")),
        (n) => n === 1,
      );
      await settled();
      const look = async () => [
        await own.probe({ action: "rect", selector: node("e") }),
        await own.probe({ action: "rect", selector: node("a") }),
        (await linesOf(own))["e.angle -> a.joint"]!.map((p) => [p.x, p.y]),
      ];
      const before = await look();
      await session.probe({ action: "click", selector: "#auto-layout" });
      await until("laid out", () => fs.existsSync(layoutOf(uri)));
      await settled();
      assert.deepEqual(await look(), before);
      assert.equal(fs.readFileSync(layoutOf(inside), "utf8"), layout);
    } finally {
      for (const f of [file, layoutOf(inside)]) fs.rmSync(f, { force: true });
    }
  });

  test("a drop goes in the box it lands in; outside of them it asks for a new box", async () => {
    const TWO =
      "version: 1\nros_distro: humble\nboxes:\n  one:\n    blocks: {}\n  two:\n    blocks:\n      a: { algorithm: fw/Not }\n";
    const { uri, session } = await open(TWO);
    await paletteReady(session);
    await until(
      "the frames",
      () => count(session, ".box-frame"),
      (n) => n === 2,
    );
    await session.probe({ action: "paletteDropOn", item: '.palette-item[data-item="fw/Not"]', on: frame("two") });
    await editedTo(uri, (t) => t.includes("      a: { algorithm: fw/Not }\n      not_1: { algorithm: fw/Not }\n"));
    assert.ok((await textOf(uri)).includes("  one:\n    blocks: {}\n"), "the other box is as it was");

    await session.probe({ action: "paletteDropOn", item: '.palette-item[data-item="fw/Not"]', on: frame("one") });
    await editedTo(uri, (t) => t.includes("  one:\n    blocks:\n      not_2: { algorithm: fw/Not }\n"));

    // Outside: nothing says which box, so it asks: one of the boxes there are, or a new one by its name
    const asked: string[] = [];
    const offered: [string, string[]][] = [];
    session.pickBox = async (title, boxes) => {
      offered.push([title, boxes]);
      return NEW_ONE;
    };
    session.ask = async (prompt) => {
      asked.push(prompt);
      return undefined;
    };
    await session.probe({ action: "paletteDrop", item: '.palette-item[data-item="fw/Not"]', dx: 5, dy: 5 });
    await until(
      "the question",
      () => asked.length,
      (n) => n === 1,
    );
    await settled();
    assert.deepEqual(offered, [["The box to put fw/Not in", ["one", "two"]]]);
    assert.deepEqual(asked, ["The name of a new box to put fw/Not in"]);
    assert.ok(!(await textOf(uri)).includes("not_3"), "cancelled: nothing added");
    session.ask = async () => "three";
    await session.probe({ action: "paletteDrop", item: '.palette-item[data-item="fw/Not"]', dx: 5, dy: 5 });
    await editedTo(uri, (t) => t.includes("  three:\n    blocks:\n      not_3: { algorithm: fw/Not }\n"));
    // Placed from the palette, its name is edited where it is; Escape keeps the one it was given
    await until(
      "the name is being edited",
      () => count(session, ".name-input"),
      (n) => n >= 1,
    );
    for (let i = 0; i < 4 && (await count(session, ".name-input")) > 0; i++)
      await session.probe({ action: "type", selector: ".name-input", text: "", end: "Escape" });
    await until(
      "the name is kept",
      () => count(session, ".name-input"),
      (n) => n === 0,
    );
    assert.ok((await textOf(uri)).includes("not_3: { algorithm: fw/Not }"));
    session.ask = async () => "two";
    await session.addFromPalette({ group: "x", section: "algorithm", key: "algorithm", name: "fw/Not" }, null, 0, 0);
    await until(
      "refused",
      () => session.probe({ action: "text", selector: "#edit-error" }),
      (t) => /already/.test(String(t)),
    );
    // A box there is: it goes in it, and nothing more is asked
    session.pickBox = async () => "one";
    session.ask = async () => {
      throw new Error("a box that exists needs no name");
    };
    await session.addFromPalette({ group: "x", section: "algorithm", key: "algorithm", name: "fw/Not" }, null, 0, 0);
    await editedTo(
      uri,
      (t) =>
        /  one:\n    blocks:\n(      not_\d: \{ algorithm: fw\/Not \}\n)+/.test(t) &&
        t.includes("not_4: { algorithm: fw/Not }"),
    );
    session.pickBox = async () => undefined;
    await session.addFromPalette({ group: "x", section: "algorithm", key: "algorithm", name: "fw/Not" }, null, 0, 0);
    assert.ok(!(await textOf(uri)).includes("not_5"), "cancelled: nothing added");
  });

  // A box is as large as what is in it. What is added or moved on the canvas can make it grow over the robot node, which
  // then goes aside; where a file was left with them so, it stays
  test("the robot node goes aside of a box that grows over it", async () => {
    type Rect = { x: number; y: number; width: number; height: number };
    const robot = ".react-flow__node-world";
    const box = frame("main");
    const text = `${HEAD}      a: { algorithm: fw/Not }\nedges: []\n`;
    const { uri, session } = await open(text);
    await nodesReady(session, 1);
    await paletteReady(session);
    const rect = async (selector: string) => (await session.probe({ action: "rect", selector })) as Rect;
    const covered = async () => {
      const [r, b] = [await rect(robot), await rect(box)];
      return r.x < b.x + b.width && b.x < r.x + r.width && r.y < b.y + b.height && b.y < r.y + r.height;
    };
    const clear = (what: string) => until(what, covered, (c) => !c);
    assert.equal(await covered(), false, "as it is laid out");
    session.pickBox = async () => "main";

    // Dropped on it: the block goes beside it, and its box's frame stands out from the block
    await session.probe({ action: "paletteDropOn", item: '.palette-item[data-item="fw/Not"]', on: robot });
    await editedTo(uri, (t) => t.includes("not_1: { algorithm: fw/Not }"));
    await nodesReady(session, 2);
    await clear("clear of the new block's box");
    await session.probe({ action: "type", selector: ".name-input", text: "", end: "Escape" });

    // Dragged over it
    const [at, a] = [await rect(robot), await rect(node("a"))];
    await session.probe({ action: "dragBy", from: node("a"), dx: at.x - a.x, dy: at.y + 20 - a.y });
    await until(
      "moved over it",
      () => rect(node("a")),
      (r) => Math.abs(r.x - a.x) + Math.abs(r.y - a.y) > 20,
    );
    await clear("clear of the box of the block that was moved");
    await vscode.workspace.openTextDocument(uri).then((d) => d.save());
    await until(
      "the layout",
      () => fs.existsSync(layoutOf(uri)),
      (there) => there,
    );
    const kept = JSON.parse(fs.readFileSync(layoutOf(uri), "utf8")) as { nodes: Record<string, Rect> };
    assert.ok(kept.nodes["@world"], JSON.stringify(kept));

    // A layout that has it over the box is shown as it is
    const again = vscode.Uri.file(uri.fsPath.replace(".graph.yaml", "b.graph.yaml"));
    fs.writeFileSync(again.fsPath, text);
    const left = JSON.stringify({ nodes: { a: { x: 0, y: 0 }, "@world": { x: 40, y: 20 } } });
    fs.writeFileSync(layoutOf(again), left);
    await vscode.commands.executeCommand("vscode.openWith", again, "fw.graph");
    const api = await editorApi();
    const second = (await until("the second session", () => api.session(again)))!;
    await nodesReady(second, 1);
    await settled();
    const [r, b] = [
      (await second.probe({ action: "rect", selector: robot })) as Rect,
      (await second.probe({ action: "rect", selector: box })) as Rect,
    ];
    assert.ok(r.x > b.x && r.x < b.x + b.width, "over the box");
    assert.equal(fs.readFileSync(layoutOf(again), "utf8"), left);
  });

  test("edits asked for at once, and typing while fw makes them: all of it is in the file", async () => {
    const not = (name: string) => `      ${name}: { algorithm: fw/Not }\n`;
    const head = "version: 1\nros_distro: humble\nboxes:\n  main:\n    blocks:\n";
    const { uri, session } = await open(
      `${head}${["a", "b", "c", "d"].map(not).join("")}groups:\n  loop: { period: 2ms, blocks: [a, c, d] }\n`,
    );
    await paletteReady(session);
    const edit = (op: GraphOperation) =>
      (session as unknown as { edit(ops: GraphOperation[]): Promise<boolean> }).edit([op]);
    const item = { group: "x", section: "algorithm", key: "algorithm", name: "fw/Not" } as const;
    const asked: Promise<unknown>[] = [
      ...[0, 1, 2].map(() => session.addFromPalette(item, "main", 0, 0)),
      edit({ op: "rename", from: "a", to: "first" }),
      edit({ op: "connect", from: "first.out", to: "c.in" }),
      session.groupMembers(["c"], null), // out of the group: its list is written whole
      session.groupMembers(["d"], null),
      edit({ op: "remove", nodes: ["b"] }),
    ];
    for (let i = 0; i < 20; i++) {
      // A key pressed is never refused, a test's edit that meets the canvas's is
      for (let done = false; !done;) {
        const typed = new vscode.WorkspaceEdit();
        typed.insert(uri, new vscode.Position(0, 0), `# typed ${i}\n`);
        done = await vscode.workspace.applyEdit(typed);
      }
      await new Promise((later) => setTimeout(later, i));
    }
    await Promise.all(asked);
    assert.equal(
      await textOf(uri),
      [...Array(20).keys()].reduce((below, i) => `# typed ${i}\n${below}`, "") +
        `${head}${["first", "c", "d", "not_1", "not_2", "not_3"].map(not).join("")}` +
        "groups:\n  loop: { period: 2ms, blocks: [first] }\nedges:\n  - first.out -> c.in\n",
    );
    const places = Object.keys((session as unknown as { layout: object }).layout);
    assert.ok(
      ["not_1", "not_2", "not_3"].every((n) => places.includes(n)),
      `${places}`,
    );
  });

  test("a ROS boundary block is bound as it is dropped: a topic for each port, a service and its timeout", async () => {
    const { uri, session } = await open("version: 1\nros_distro: humble\nboxes:\n  main:\n    blocks: {}\n");
    await paletteReady(session);
    const blocks = (session as unknown as { manifest: { blocks: Map<string, object> } }).manifest.blocks;
    const port = (name: string) => ({ name, type: "fw/Imu" });
    const none = { calls: [], serves: [], resources: [] };
    blocks.set("scan_in", {
      name: "scan_in",
      kind: "ros_input",
      inputs: [],
      outputs: [port("scan"), port("imu")],
      ...none,
      ros: { defaults: { imu: { topic: "/imu" } } },
    });
    blocks.set("reset_in", { name: "reset_in", kind: "ros_service_in", inputs: [], outputs: [], ...none });
    const item = (name: string) => ({ group: "x", section: "ros", key: "ros", name });
    const asked: [string, string | undefined][] = [];
    let answers: (string | undefined)[] = ["/front/scan"];
    session.ask = async (prompt, _hint, _problem, value) => {
      asked.push([prompt, value]);
      return answers.shift();
    };
    await session.addFromPalette(item("scan_in"), "main", 0, 0);
    await editedTo(uri, (t) => t.includes("      scan_in_1: { ros: scan_in, topics: { scan: /front/scan } }\n"));
    assert.deepEqual(
      asked,
      [["The ROS topic of scan_in_1.scan", "/scan"]],
      "only the port its type gives no topic, starting from its name",
    );

    asked.length = 0;
    answers = ["/nav/reset", "2s"];
    await session.addFromPalette(item("reset_in"), "main", 0, 0);
    await editedTo(uri, (t) =>
      t.includes("      reset_in_1: { ros: reset_in, service: { name: /nav/reset, timeout: 2s } }\n"),
    );
    assert.deepEqual(asked, [
      ["The ROS service of reset_in_1", "/reset_in_1"],
      ["How long a call of /nav/reset may take (service.timeout)", undefined],
    ]);

    answers = ["/nav/reset", undefined];
    await session.addFromPalette(item("reset_in"), "main", 0, 0);
    await settled();
    assert.ok(!(await textOf(uri)).includes("reset_in_2"), "cancelled: nothing added");
  });

  test("a ROS block whose code gained a port is bound on the canvas: a double-click asks only for what is new", async () => {
    const { uri, session } = await open(
      "version: 1\nros_distro: humble\nboxes:\n  main:\n    blocks:\n      s: { ros: scan_in, topics: { scan: /scan } }\n",
    );
    await paletteReady(session);
    const blocks = (session as unknown as { manifest: { blocks: Map<string, object> } }).manifest.blocks;
    const port = (name: string) => ({ name, type: "fw/Imu" });
    blocks.set("scan_in", {
      name: "scan_in",
      kind: "ros_input",
      inputs: [],
      outputs: [port("scan"), port("imu")],
      calls: [],
      serves: [],
      resources: [],
    });
    // Only a new parse draws what the manifest says: the graph was drawn before it changed
    (session as unknown as { reparse(): void }).reparse();
    await until(
      "the block",
      () => count(session, '.block:has([data-port="s.scan"])'),
      (n) => n === 1,
    );
    const asked: [string, string | undefined][] = [];
    let answers: (string | undefined)[] = ["/imu/data"];
    session.ask = async (prompt, _hint, _problem, value) => {
      asked.push([prompt, value]);
      return answers.shift();
    };
    await session.openNode("s");
    await editedTo(uri, (t) => t.includes("      s: { ros: scan_in, topics: { scan: /scan, imu: /imu/data } }\n"));
    assert.deepEqual(asked, [["The ROS topic of s.imu", "/imu"]], "the bound port is not asked again");

    asked.length = 0;
    answers = [undefined];
    blocks.set("scan_in", {
      name: "scan_in",
      kind: "ros_input",
      inputs: [],
      outputs: [port("scan"), port("imu"), port("odom")],
      calls: [],
      serves: [],
      resources: [],
    });
    await session.bindRos("s");
    await settled();
    assert.deepEqual(asked, [["The ROS topic of s.odom", "/odom"]]);
    assert.ok(!(await textOf(uri)).includes("odom"), "cancelled: nothing written");
  });

  test("a ROS boundary's options are chosen in its details: a topic's stamp and QoS, TF's topic, a service's timeout", async () => {
    const one = (line: string) =>
      `version: 1\nros_distro: humble\nboxes:\n  main:\n    blocks:\n      ${line}  # kept\n`;
    const { uri, session } = await open(one("s: { ros: scan_in, topics: { scan: /scan } }"));
    await paletteReady(session);
    type Known = { blocks: Map<string, object>; stamped: Map<string, boolean> };
    const { blocks, stamped } = (session as unknown as { manifest: Known }).manifest;
    const block = (name: string, kind: string, more: object) =>
      blocks.set(name, {
        name,
        kind,
        inputs: [],
        outputs: [],
        calls: [],
        serves: [],
        resources: [],
        handlers: [],
        ...more,
      });
    block("scan_in", "ros_input", { outputs: [{ name: "scan", type: "sense/Scan" }] });
    block("tf_out", "ros_output", { inputs: [{ name: "base", type: "sense/Tf" }], ros: { tf_output: true } });
    block("reset_in", "ros_service_in", {});
    stamped.set("sense/Scan", true);
    const write = async (text: string) => replaceAll(await vscode.workspace.openTextDocument(uri), text);
    const choose = (selector: string, value: string) => session.probe({ action: "select", selector, value });
    const type = (selector: string, text: string) => session.probe({ action: "type", selector, text, end: "Enter" });
    const there = (what: string, selector: string) =>
      until(
        what,
        () => count(session, selector),
        (n) => n === 1,
      );
    const written = (line: string) => editedTo(uri, (t) => t === one(line));

    (session as unknown as { reparse(): void }).reparse(); // with what the manifest says now
    await there("the block", '.block:has([data-port="s.scan"])');
    await session.probe({ action: "click", selector: node("s") });
    await openDetails(session);
    const [stamp, reliability, depth] = ["stamp", "reliability", "depth"].map((o) => `[data-topic-${o}="s.scan"]`);
    await there("its stamp", stamp!);
    assert.deepEqual(await session.probe({ action: "texts", selector: `${stamp} option` }), [
      "header (default)",
      "header_or_receive",
      "receive",
    ]);
    const details = String(await session.probe({ action: "text", selector: "#details" }));
    assert.match(details, /A ROS boundary: it has no handlers/);
    assert.doesNotMatch(details, /No handlers known/);
    await choose(stamp!, "header_or_receive");
    await written("s: { ros: scan_in, topics: { scan: { topic: /scan, stamp: header_or_receive } } }");
    await choose(reliability!, "best_effort");
    await type(depth!, "5");
    await written(
      "s: { ros: scan_in, topics: { scan: { topic: /scan, stamp: header_or_receive, qos: { reliability: best_effort, depth: 5 } } } }",
    );
    await there("its stamp as written", `${stamp} option[value="header_or_receive"]:checked`);
    await choose(stamp!, "header");
    await written(
      "s: { ros: scan_in, topics: { scan: { topic: /scan, qos: { reliability: best_effort, depth: 5 } } } }",
    );
    await choose(reliability!, "reliable");
    await written("s: { ros: scan_in, topics: { scan: { topic: /scan, qos: { depth: 5 } } } }");
    await there("the depth as written", `#details-ros .stat-row:has(${depth}):has(.block-type)`);
    assert.match(
      String(await session.probe({ action: "text", selector: `#details-ros .stat-row:has(${depth})` })),
      /\(default: 10\)/,
    );
    await type(depth!, "10");
    await written("s: { ros: scan_in, topics: { scan: { topic: /scan } } }");

    await write(one("s: { ros: tf_out }"));
    const tf = '[data-topic-static="s.base"]';
    await there("which topic of TF", `${tf} option[value="/tf"]:checked`);
    await choose(tf, "/tf_static");
    await written("s: { ros: tf_out, topics: { base: { static: true } } }");
    await there("as written", `${tf} option[value="/tf_static"]:checked`);
    await choose(tf, "/tf");
    await written("s: { ros: tf_out }");

    await write(one("s: { ros: reset_in, service: { name: /reset, timeout: 1.5s } }"));
    const [timeout, inflight] = ["timeout", "max_inflight"].map((o) => `[data-service-option="s.${o}"]`);
    await there("its timeout", timeout!);
    assert.equal(await session.probe({ action: "value", selector: timeout! }), "1.5");
    await type(timeout!, "500");
    await written("s: { ros: reset_in, service: { name: /reset, timeout: 500s } }");
    await choose(`${timeout} + select`, "ms");
    await written("s: { ros: reset_in, service: { name: /reset, timeout: 500ms } }");
    await type(inflight!, "4");
    await written("s: { ros: reset_in, service: { name: /reset, timeout: 500ms, max_inflight: 4 } }");
    assert.deepEqual(session.cspViolations, []);
  });

  test("an mcap driver is given its recording and topics on the canvas: asked for as it is dropped, changed in its details", async () => {
    const bags = path.join(root, "bags"),
      runs = path.join(root, "out", "runs");
    const write = (file: string, topics: [string, string][]) => {
      fs.mkdirSync(path.dirname(file), { recursive: true });
      fs.writeFileSync(file, mcap(topics));
    };
    const [IMU, SCAN] = ["sensor_msgs/msg/Imu", "sensor_msgs/msg/LaserScan"];
    write(path.join(bags, "drive.mcap"), [
      ["/imu", IMU],
      ["/front", SCAN],
      ["/rear", SCAN],
    ]);
    const run = path.join(runs, "20261224-0900_nav", "sense-1.mcap");
    write(run, [["/imu", IMU]]);
    try {
      const { uri, session } = await open("version: 1\nros_distro: humble\nboxes:\n  main:\n    blocks: {}\n");
      await paletteReady(session);
      type Known = { blocks: Map<string, object>; wires: Map<string, string> };
      const manifest = (session as unknown as { manifest: Known }).manifest;
      manifest.wires.set("nav/Imu", IMU).set("nav/Scan", SCAN);
      manifest.blocks.set("sense_bag", {
        name: "sense_bag",
        kind: "driver",
        inputs: [{ name: "params", type: "fw/McapPlay", params: "fw::ros::McapPlay" }],
        outputs: [
          { name: "imu", type: "nav/Imu" },
          { name: "scan", type: "nav/Scan" },
        ],
        calls: [],
        serves: [],
        resources: [],
      });
      const asked: [title: string, rows: string[]][] = [];
      const answers: string[] = [];
      session.pick = async <T>(title: string, choices: { value: T; label: string }[]) => {
        asked.push([title, choices.map((c) => c.label)]);
        const label = answers.shift();
        return choices.find((c) => c.label === label)?.value;
      };
      const told: string[] = [];
      session.tell = (m) => void told.push(m);
      const drop = () =>
        session.addFromPalette({ group: "x", section: "driver", key: "driver", name: "sense_bag" }, "main", 0, 0);
      const RECORDING = "The recording sense_bag_1 plays";
      const FILES = ["drive.mcap", "out/runs/20261224-0900_nav/sense-1.mcap", "Browse…", "Several files…"];

      // Dropped without one: placed, and still asks
      answers.push("Not yet");
      await drop();
      await editedTo(uri, (t) => t.includes("      sense_bag_1: { driver: sense_bag }\n"));
      assert.deepEqual(asked.splice(0), [[RECORDING, [...FILES, "Not yet"]]]);
      const block = '.block:has([data-port="sense_bag_1.imu"])';
      await until(
        "the block",
        () => count(session, block),
        (n) => n === 1,
      );
      const context = JSON.parse(
        (await session.probe({ action: "attr", selector: block, name: "data-vscode-context" })) as string,
      ) as { plays: boolean; ros: boolean };
      assert.deepEqual([context.plays, context.ros], [true, false], "Recording and topics… is in its menu");

      // A double-click asks for what it lacks. The only topic an output can play is taken; of two, one is chosen
      answers.push("drive.mcap", "/rear");
      await session.openNode("sense_bag_1");
      await editedTo(uri, (t) =>
        t.includes(
          "      sense_bag_1: { driver: sense_bag, file: bags://drive.mcap, topics: { imu: /imu, scan: /rear } }\n",
        ),
      );
      assert.deepEqual(asked.splice(0), [
        [RECORDING, [...FILES, "Not yet"]],
        ["The recorded topic sense_bag_1.scan plays", ["/front", "/rear", "Type a name…"]],
      ]);
      assert.match(
        await textOf(uri),
        /^version: 1\nros_distro: humble\nuse_sim_time: true\n/,
        "without it fw refuses it",
      );
      assert.deepEqual(told.splice(0), ["use_sim_time: true is written too: the graph's clock is the recording's"]);

      // In its details each is shown, with its Change…
      await session.probe({ action: "click", selector: node("sense_bag_1") });
      await openDetails(session);
      const name = (key: string) => `[data-ros-name="${key}"]`;
      await until(
        "what it plays",
        () => session.probe({ action: "text", selector: "#details-ros" }),
        (t) => /recording bags:\/\/drive\.mcap.*imu \/imu.*scan \/rear/.test(String(t)),
      );
      answers.push("/front");
      await session.probe({ action: "click", selector: name("topics.scan") });
      await editedTo(uri, (t) => t.includes("topics: { imu: /imu, scan: /front } }"));
      assert.equal(asked.splice(0).length, 1, "only for that one");

      // Another recording, of a run: copied into bags/, where a graph can name it. What it lacks is said
      answers.push("out/runs/20261224-0900_nav/sense-1.mcap");
      await session.probe({ action: "click", selector: name("file.file") });
      await editedTo(uri, (t) => t.includes("file: bags://sense-1.mcap, topics: { imu: /imu, scan: /front } }"));
      assert.deepEqual(asked.splice(0), [[RECORDING, FILES]]);
      assert.deepEqual(fs.readFileSync(path.join(bags, "sense-1.mcap")), fs.readFileSync(run));
      assert.deepEqual(told.splice(0), [`Nothing in bags://sense-1.mcap can be played by sense_bag_1.scan (${SCAN})`]);

      // A cancel writes nothing
      const before = await textOf(uri);
      await session.probe({ action: "click", selector: name("file.file") });
      await until(
        "asked",
        () => asked.length,
        (n) => n === 1,
      );
      await settled();
      assert.equal(await textOf(uri), before);
      assert.deepEqual(session.cspViolations, []);
    } finally {
      for (const dir of [bags, runs]) fs.rmSync(dir, { recursive: true, force: true });
    }
  });

  test("frames hold their members and do not overlap; an edge between boxes is marked", async () => {
    const { session } = await open(TWO_BOXES);
    await until(
      "the frames",
      () => count(session, ".box-frame"),
      (n) => n === 2,
    );
    const rect = (sel: string) => session.probe({ action: "rect", selector: sel }) as Promise<Rect>;
    const p = await until(
      "measured",
      () => rect(frame("p")),
      (r) => r.width > 100,
    );
    const q = await rect(frame("q"));
    assert.ok(p.y + p.height <= q.y || q.y + q.height <= p.y, "bands");
    const a = await rect(node("a"));
    assert.ok(
      a.x > p.x && a.y > p.y && a.x + a.width < p.x + p.width && a.y + a.height < p.y + p.height,
      "a is inside p",
    );
    assert.equal(await count(session, ".react-flow__edge.edge-cross"), 1);
    assert.equal(await count(session, EDGES), 2);
    await session.probe({ action: "hover", selector: ".react-flow__edge.edge-cross" });
    await until(
      "what it costs",
      () => session.probe({ action: "text", selector: "#edge-hint" }),
      (t) => /serialized/.test(String(t)),
    );
  });

  test("a URI connected at its other end later gets that line too", async () => {
    const one =
      HEAD + "      a: { algorithm: fw/Not }\n      b: { algorithm: fw/Not }\nedges:\n  - a.out -> state://flag\n";
    const { uri, session } = await open(one);
    await until(
      "the first line",
      () => count(session, EDGES),
      (n) => n === 1,
    );
    await until(
      "measured",
      () => count(session, '.react-flow__node[data-id="state://flag"] .react-flow__handle-left'),
      (n) => n === 1,
    );
    // Its end on the right is new: drawn, and measured, or the line to b has nowhere to start
    await replaceAll(await vscode.workspace.openTextDocument(uri), one + "  - state://flag -> b.a\n");
    await until(
      "both lines",
      () => count(session, EDGES),
      (n) => n === 2,
    );
  });

  test("the edges of what the mouse is on come forward, the others dim, and they all come back", async () => {
    const { session } = await open(TWO_BOXES);
    await until(
      "the edges",
      () => count(session, EDGE_LINES),
      (n) => n === 2,
    );
    const lit = () => count(session, ".react-flow__edge.edge-lit");
    const dim = () => count(session, ".react-flow__edge.edge-dim");

    await session.probe({ action: "hover", selector: '[data-port="c.a"]' });
    await until("the port's edge", lit, (n) => n === 1);
    assert.equal(await dim(), 1, "the other one");
    assert.equal(await count(session, EDGE_LINES), 2, "the copy is not one more edge");
    await session.probe({ action: "unhover", selector: '[data-port="c.a"]' });
    await until("back", lit, (n) => n === 0);
    assert.equal(await dim(), 0);

    await session.probe({ action: "hover", selector: '.react-flow__node[data-id="b"]' });
    await until("the node's two edges", lit, (n) => n === 2);
    assert.equal(await dim(), 0, "nothing else to dim");
    await session.probe({ action: "unhover", selector: '.react-flow__node[data-id="b"]' });
    await until("back", lit, (n) => n === 0);

    await session.probe({ action: "hover", selector: '.react-flow__node[data-id="d"]' });
    await until(
      "still",
      async () => [await lit(), await dim()],
      ([l, d]) => l === 0 && d === 0,
      500,
    ).catch(() => assert.fail("a node with no edges changes nothing"));
    await session.probe({ action: "unhover", selector: '.react-flow__node[data-id="d"]' });

    await session.probe({ action: "click", selector: '.react-flow__node[data-id="a"]' });
    await until("what is selected stays lit", lit, (n) => n === 1);
    assert.equal(await dim(), 1);
  });

  test("a clicked line stays lit while the mouse is on other things and a node is dragged, until the empty canvas is clicked", async () => {
    const { session } = await open(TWO_BOXES);
    await until(
      "the edges",
      () => count(session, EDGE_LINES),
      (n) => n === 2,
    );
    const lit = () => count(session, ".react-flow__edge.edge-lit");
    const dim = () => count(session, ".react-flow__edge.edge-dim");
    const ab = '.react-flow__edge[data-id="a.out -> b.a"]';

    await session.probe({ action: "click", selector: ab });
    await until("the clicked line", lit, (n) => n === 1);
    assert.equal(await dim(), 1);

    await session.probe({ action: "hover", selector: '.react-flow__node[data-id="d"]' });
    await until(
      "still",
      async () => [await lit(), await dim()],
      ([l, d]) => l === 1 && d === 1,
      500,
    ).catch(() => assert.fail("a node with no edges takes nothing away"));
    await session.probe({ action: "unhover", selector: '.react-flow__node[data-id="d"]' });

    await session.probe({ action: "hover", selector: '.react-flow__node[data-id="c"]' });
    await until("c's line as well", lit, (n) => n === 2);
    assert.equal(await dim(), 0);
    // The clicked line is drawn in the selection's color, heavier; the one under the mouse, in another
    const stroke = (id: string) =>
      session.probe({
        action: "style",
        selector: `.react-flow__edge[data-id="lit:${id}"] .react-flow__edge-path`,
        property: "stroke",
      });
    const width = (id: string) =>
      session.probe({
        action: "style",
        selector: `.react-flow__edge[data-id="lit:${id}"] .react-flow__edge-path`,
        property: "stroke-width",
      });
    assert.equal(
      await count(session, '.react-flow__edge.edge-pinned[data-id="lit:a.out -> b.a"]'),
      1,
      "the clicked line is pinned",
    );
    assert.equal(await count(session, ".react-flow__edge.edge-pinned"), 1, "the one under the mouse is not");
    assert.notEqual(await stroke("a.out -> b.a"), await stroke("b.out -> c.a"), "two colors");
    assert.equal(await width("a.out -> b.a"), "2.5px");
    assert.equal(await width("b.out -> c.a"), "2px");
    await session.probe({ action: "unhover", selector: '.react-flow__node[data-id="c"]' });
    await until("the clicked line alone again", lit, (n) => n === 1);

    await session.probe({ action: "hover", selector: '.react-flow__edge[data-id="b.out -> c.a"]' });
    await until("the other line as well", lit, (n) => n === 2);
    await session.probe({ action: "unhover", selector: '.react-flow__edge[data-id="b.out -> c.a"]' });
    await until("the clicked line alone again", lit, (n) => n === 1);

    await session.probe({ action: "dragBy", from: '.react-flow__node[data-id="d"]', dx: 40, dy: 30 });
    await until(
      "still, after a drag",
      async () => [await lit(), await dim()],
      ([l, d]) => l === 1 && d === 1,
      500,
    ).catch(() => assert.fail("a drag keeps the clicked line"));

    await session.probe({ action: "click", selector: ".react-flow__pane" });
    await until("nothing lit", lit, (n) => n === 0);
    assert.equal(await dim(), 0);
  });

  // The first block's line goes to the last and the last one's to the first: they turn side by side in one gap
  test("of lines close to each other the nearest to the mouse is lit, and a click selects what is lit", async () => {
    const rows = [0, 1, 2, 3];
    const { uri, session } = await open(
      HEAD +
        rows.map((i) => `      s${i}: { algorithm: fw/Not }\n      t${i}: { algorithm: fw/Not }\n`).join("") +
        "edges:\n" +
        rows.map((i) => `  - s${i}.out -> t${3 - i}.a\n`).join(""),
    );
    await nodesReady(session, 8);
    const places = rows.flatMap((i) => [
      [`s${i}`, { x: 0, y: 100 * i }],
      [`t${i}`, { x: 420, y: 100 * i }],
    ]);
    fs.writeFileSync(layoutOf(uri), JSON.stringify({ version: 1, nodes: Object.fromEntries(places) }));
    await until(
      "placed",
      () => place(session, "t3"),
      (p) => p === "420,300",
    );
    await intoView(session, "s0", "s3", "t0", "t3");
    const lines = await linesOf(session);
    assert.equal(Object.keys(lines).length, 4);
    let covered = 0;
    for (const [id, points] of Object.entries(lines)) {
      const others = Object.keys(lines).filter((o) => o !== id);
      const alone = points.filter((p) => p.on !== null && others.every((o) => far(p, lines[o]!) > 2));
      const under = alone.filter((p) => p.on !== id); // exactly on it, and yet another line is what the page has on top
      if (under.length > 0) covered++;
      const from = under.length > 0 ? under : alone;
      const { x, y } = from[Math.floor(from.length / 2)]!;
      await session.probe({ action: "mouse", x, y });
      await until(
        `${id} lit`,
        () => attrs(session, LIT, "data-id"),
        (l) => String(l) === `lit:${id}`,
        2_000,
      );
      await session.probe({ action: "mouse", x, y, click: true });
      await until(
        `${id} selected`,
        () => attrs(session, CHOSEN, "data-id"),
        (l) => String(l) === id,
        2_000,
      );
    }
    assert.ok(covered > 0, "no line was covered by another: nothing was tested");
  });

  test("where lines lie on each other clicks select them in turn, and the hint says so; Delete takes the one selected", async () => {
    const to = ["b", "c", "d", "e"];
    const text =
      HEAD +
      ["a", ...to].map((b) => `      ${b}: { algorithm: fw/Not }\n`).join("") +
      "edges:\n" +
      to.map((b) => `  - a.out -> ${b}.a\n`).join("");
    const { uri, session } = await open(text);
    await nodesReady(session, 5);
    // It draws lines out of one port on each other for as long as they go the same way
    await session.probe({ action: "click", selector: "#auto-layout" });
    await until(
      "laid out",
      () => fs.existsSync(layoutOf(uri)) && Object.keys(JSON.parse(fs.readFileSync(layoutOf(uri), "utf8")).edges ?? {}),
      (e) => e !== false && e.length === 4,
    );
    await intoView(session, "a", ...to);
    const lines = await linesOf(session);
    const [there] = Object.values(lines)
      .flat()
      .filter((p) => p.on !== null && Object.values(lines).every((l) => far(p, l) < 0.5 || far(p, l) > 3))
      .map((p) => ({ ...p, ids: Object.keys(lines).filter((id) => far(p, lines[id]!) < 0.5) }))
      .sort((p, q) => q.ids.length - p.ids.length);
    const [{ x, y, ids }, n] = [there!, there!.ids.length];
    assert.ok(n > 1, "no two lines lie on each other: nothing is tested");
    const hint = () => session.probe({ action: "text", selector: "#edge-hint" });
    await session.probe({ action: "mouse", x, y });
    await until("the hint", hint, (t) => String(t).includes(`1 of ${n} lines here: click again for the next`));
    const seen: string[] = [];
    for (let i = 0; i <= n; i++) {
      await session.probe({ action: "mouse", x, y, click: true });
      const [id] = await until(
        "the next one",
        () => attrs(session, CHOSEN, "data-id"),
        (l) => l.length === 1 && l[0] !== seen[i - 1],
        2_000,
      );
      seen.push(id!);
      await until("it is the one named", hint, (t) =>
        String(t).startsWith(`${id!.replace("->", "→")}${(i % n) + 1} of ${n} lines here`),
      );
    }
    assert.deepEqual(seen.slice(0, n).sort(), ids.sort(), "each of them");
    assert.equal(seen[n], seen[0], "and round again");
    await session.probe({ action: "key", key: "Delete" });
    await editedTo(uri, (t) => t !== text);
    assert.equal(await textOf(uri), text.replace(`  - ${seen[n]}\n`, ""));
  });

  // ---- Run and Stop: the real fw_agent, and a stand-in for fw launch and its boxes (this build has no ROS) ----

  const fakeBin = path.join(root, "fake-bin");
  const fakeBox = path.join(root, "fake_box.js");
  function useFakeLaunch() {
    fs.mkdirSync(fakeBin, { recursive: true });
    // Node, as VS Code carries it. "fw launch" stays in its command line, which is what Stop looks for.
    fs.writeFileSync(
      fakeBox,
      `
const net = require("net"), fs = require("fs"), crypto = require("crypto");
const graph = fs.realpathSync(process.argv[4]);
const text = fs.readFileSync(graph, "utf8");
console.log("launching " + graph);
if (text.includes("# fake: box fails")) {
  console.log("[fw_container_drive-2] [ERROR] [1.5] [r1.drive]: plugin 'p' (q): configure: the wheels differ");
  console.log("[fw_container_drive-2] error: box 'drive' did not start (see the log above)");
  console.log("[ERROR] [fw_container_drive-2]: process has died [pid 9, exit code 1, cmd 'fw_container'].");
}
if (text.includes("# fake: fail")) { console.error("it cannot start"); process.exit(3); }
const asked = process.env.FAKE_LAUNCH_PID ?? "self";
const launchPid = asked === "self" ? process.pid : asked === "none" ? null : Number(asked);
const dir = process.env.XDG_RUNTIME_DIR + "/fw";
const s = net.createConnection(dir + "/agent.sock", () => {
  s.write(JSON.stringify({ op: "hello", role: "box", box: "main", pid: process.pid, files: [], graph, sha256: crypto.createHash("sha256").update(text).digest("hex"), launch_pid: launchPid }) + "\\n");
  console.log("box up");
});
s.on("error", () => {});
// Statistics as a box sends them, faster; taps as Container::set_tap and set_resource_tap answer
let received = 0, timer, lines = "";
const taps = new Map();
const send = (m) => s.write(JSON.stringify(m) + "\\n");
const stats = () => ({
  ports: [{ block: "b", port: "a", received: (received += 10), dropped: text.includes("# fake: drops") ? 3 : 0, coalesced: 0, discarded: 0, sync_unmatched: 0 }],
  remote_in: [], remote_out: [],
  outputs: [{ block: "a", port: "out", sent: received, age: { count: 1, mean_ns: 1000, p95_ns: 2000000, max_ns: 3000 } }],
  handlers: [{ block: "b", handler: "on_a", calls: received, exceptions: 0, exec_total_ns: received * 1000, exec_max_ns: 5000 }],
  calls: [],
  health: [{ block: "a", health: "ok", message: "", sources: [], restarts: 0 }, { block: "b", health: "degraded", message: "camera is late", sources: [{ source: "input", health: "degraded", message: "camera is late" }], restarts: 0 }],
  taps: [...taps].map(([target, t]) => ({ block: target.split(".")[0], port: target.split(".")[1] ?? "", record: t.record, publish: t.publish })),
  resources: [{ name: "r", reads: 7, writes: 2, version: 2, wait: { count: 0 }, hold: { count: 0 } }],
  trees: [], actuators: [], devices: [], groups: [], ros_in: [], ros_out: [], ros_services: [],
});
s.on("data", (d) => {
  lines += d;
  for (let end = lines.indexOf("\\n"); end >= 0; end = lines.indexOf("\\n")) {
    const m = JSON.parse(lines.slice(0, end));
    lines = lines.slice(end + 1);
    if (m.op === "stats_on") timer = setInterval(() => send({ op: "stats", box: "main", pid: process.pid, state: "active", stats: stats() }), 200);
    else if (m.op === "stats_off") clearInterval(timer);
    else if (m.op === "tap") {
      const target = m.output ?? m.resource;
      let error = "";
      if (m.record && m.output) error = "output '" + target + "': recording needs a tap_record, and box 'main' has none";
      else if (m.resource && (m.record || m.publish) && !(m.period_s > 0)) error = "tap on resource: period must be greater than 0";
      else taps.set(target, { record: m.record, publish: m.publish });
      send({ op: "tapped", id: m.id, error });
    }
  }
});
process.on("SIGINT", () => {
  console.log("draining");
  setTimeout(() => {
    s.write(JSON.stringify({ op: "bye" }) + "\\n", () => { s.end(); console.log("stopped"); setTimeout(() => process.exit(0), 100); });
  }, 300);
});
`,
    );
    const fw = path.join(fakeBin, "fw");
    fs.writeFileSync(
      fw,
      `#!/bin/bash
if [ "$1" = launch ]; then ELECTRON_RUN_AS_NODE=1 exec "${process.execPath}" "${fakeBox}" fw launch "$2"; fi
exec "${process.env.FW_BIN_DIR}/fw" "$@"
`,
      { mode: 0o755 },
    );
    fs.writeFileSync(path.join(fakeBin, "fw_agent"), `#!/bin/bash\nexec "${process.env.FW_BIN_DIR}/fw_agent" "$@"\n`, {
      mode: 0o755,
    });
    writeSetup(setupScript, fakeBin);
  }
  const startBoxOutside = (file: string, launchPid: string) =>
    spawn(process.execPath, [fakeBox, "fw", "launch", file], {
      env: { ...process.env, ELECTRON_RUN_AS_NODE: "1", FAKE_LAUNCH_PID: launchPid },
      stdio: "ignore",
    });
  const runState = (s: GraphSession) => s.probe({ action: "text", selector: "#run-state" });
  const clickWhenThere = async (s: GraphSession, id: string) => {
    await until(
      id,
      () => count(s, `${id}:not(:disabled)`),
      (n) => n === 1,
    );
    await s.probe({ action: "click", selector: id });
  };

  test("Run starts it, its output reaches the terminal, and Stop drains it", async () => {
    useFakeLaunch();
    const { session } = await open(GOOD);
    await clickWhenThere(session, "#run");
    await until(
      "running",
      () => runState(session),
      (t) => t === "Running",
    );
    assert.equal(await count(session, "#run-stale"), 0);
    await until(
      "the terminal",
      () => session.run.recent,
      (t) => /launching[^]*box up/.test(t),
    );
    await clickWhenThere(session, "#stop");
    await until(
      "stopping",
      () => runState(session),
      (t) => t === "Stopping…" || t === "",
    );
    await until(
      "stopped",
      () => runState(session),
      (t) => t === "",
    );
    await until(
      "Run again",
      () => count(session, "#run:not(:disabled)"),
      (n) => n === 1,
    );
    assert.equal(await count(session, "#run-exit"), 0, "a stop asked for is no failure");
    await until(
      "the end of it",
      () => session.run.recent,
      (t) => /draining[^]*\[fw launch ended/.test(t),
    );
  });

  test("a box that did not start is told on the canvas while the others run, and the run's output is kept", async () => {
    useFakeLaunch();
    const { uri, session } = await open("# fake: box fails\n" + GOOD);
    await clickWhenThere(session, "#run");
    await until(
      "running",
      () => runState(session),
      (t) => t === "Running",
    );
    const told = '[data-box-failed="drive"]';
    await until(
      "why",
      () => session.probe({ action: "text", selector: told }),
      (t) => /Box drive did not start: the wheels differ\. The other boxes run on without it/.test(String(t)),
    );
    // Also with its terminal closed
    vscode.window.terminals.find((t) => t.name === `fw: ${path.basename(uri.fsPath)}`)?.dispose();
    await clickWhenThere(session, "#stop");
    await until(
      "stopped",
      () => session.run.childAlive,
      (a) => !a,
    );
    await until(
      "Run again",
      () => count(session, "#run:not(:disabled)"),
      (n) => n === 1,
    );
    assert.equal(await count(session, told), 1, "it stays until the next run");
    await replaceAll(await vscode.workspace.openTextDocument(uri), GOOD);
    session.confirmSave = async () => true;
    await clickWhenThere(session, "#run");
    await until(
      "running",
      () => runState(session),
      (t) => t === "Running",
    );
    await until(
      "gone",
      () => count(session, told),
      (n) => n === 0,
    );
    const dir = path.join(projectRoot(uri.fsPath), ".fw", "launch");
    const logs = fs.readdirSync(dir).filter((n) => n.startsWith(path.basename(uri.fsPath)) && n.endsWith(".1.log"));
    assert.equal(logs.length, 1);
    assert.match(fs.readFileSync(path.join(dir, logs[0]!), "utf8"), /the wheels differ/);
    await clickWhenThere(session, "#stop");
    await until(
      "stopped",
      () => session.run.childAlive,
      (a) => !a,
    );
  });

  test("Ctrl-C in the terminal is Stop", async () => {
    useFakeLaunch();
    const { uri, session } = await open(GOOD);
    await clickWhenThere(session, "#run");
    await until(
      "running",
      () => runState(session),
      (t) => t === "Running",
    );
    await until(
      "the terminal",
      () => session.run.recent,
      (t) => /box up/.test(t),
    );
    const terminal = await until("the terminal", () =>
      vscode.window.terminals.find((t) => t.name === `fw: ${path.basename(uri.fsPath)}`),
    );
    terminal!.sendText("\x03", false);
    await until(
      "stopped",
      () => session.run.childAlive,
      (a) => !a,
    );
    assert.equal(await count(session, "#run-exit"), 0);
  });

  test("Run asks before saving; no means nothing starts", async () => {
    useFakeLaunch();
    const { uri, session } = await open(GOOD);
    const doc = await vscode.workspace.openTextDocument(uri);
    await replaceAll(doc, GOOD + "# changed\n");
    let asked = 0;
    session.confirmSave = async () => (++asked, false);
    await clickWhenThere(session, "#run");
    await until(
      "the question",
      () => asked,
      (n) => n === 1,
    );
    await new Promise((r) => setTimeout(r, 300));
    assert.equal(session.run.childAlive, false);
    assert.ok(doc.isDirty, "and it stays unsaved");

    session.confirmSave = async () => true;
    await clickWhenThere(session, "#run");
    await until(
      "running",
      () => runState(session),
      (t) => t === "Running",
    );
    assert.ok(!doc.isDirty);
    assert.equal(await count(session, "#run-stale"), 0, "it runs what was just saved");

    await replaceAll(doc, GOOD + "# changed again\n");
    await until(
      "what runs is not this",
      () => count(session, "#run-stale"),
      (n) => n === 1,
    );
    await replaceAll(doc, GOOD + "# changed\n");
    await until(
      "it is again",
      () => count(session, "#run-stale"),
      (n) => n === 0,
    );
    await clickWhenThere(session, "#stop");
    await until(
      "stopped",
      () => session.run.childAlive,
      (a) => !a,
    );
  });

  test("a fw launch that fails says so, and Run comes back", async () => {
    useFakeLaunch();
    const { session } = await open(GOOD + "# fake: fail\n");
    await clickWhenThere(session, "#run");
    await until(
      "why",
      () => session.probe({ action: "text", selector: "#run-exit" }),
      (t) => /exit code 3/.test(String(t)),
    );
    await until(
      "Run again",
      () => count(session, "#run:not(:disabled)"),
      (n) => n === 1,
    );
    await until(
      "the terminal",
      () => session.run.recent,
      (t) => /it cannot start/.test(t),
    );
  });

  test("a graph started elsewhere: fw launch can be stopped, ros2 launch only shown, and a stale pid is left alone", async () => {
    useFakeLaunch();
    const { uri, session } = await open(GOOD);
    await until(
      "the setup",
      () => count(session, "#run:not(:disabled)"),
      (n) => n === 1,
    );

    const fromLaunch = startBoxOutside(uri.fsPath, "self");
    await until(
      "seen",
      () => runState(session),
      (t) => t === "Running",
    );
    assert.equal(await count(session, "#run"), 0);
    await clickWhenThere(session, "#stop");
    await until(
      "gone",
      () => runState(session),
      (t) => t === "",
    );
    await until(
      "really ended",
      () => fromLaunch.exitCode ?? fromLaunch.signalCode,
      (c) => c !== null,
    );

    const fromRos = startBoxOutside(uri.fsPath, "none");
    await until(
      "seen",
      () => runState(session),
      (t) => t === "Running",
    );
    assert.equal(await count(session, "#run-external"), 1);
    assert.equal(await count(session, "#stop"), 0, "nothing tells how to stop it");
    assert.equal(await count(session, "#run:not(:disabled)"), 0, "and it runs already");
    fromRos.kill("SIGKILL");
    await until(
      "gone",
      () => runState(session),
      (t) => t === "",
    );

    // The number a box reports belongs to something else by now
    const other = spawn("sleep", ["30"]);
    const orphan = startBoxOutside(uri.fsPath, String(other.pid));
    await until(
      "seen",
      () => runState(session),
      (t) => t === "Running",
    );
    await clickWhenThere(session, "#stop");
    await until(
      "refused",
      () => session.probe({ action: "text", selector: "#run-failure" }),
      (t) => /not fw launch/.test(String(t)),
    );
    assert.equal(other.exitCode, null);
    assert.equal(other.signalCode, null, "it got no signal");
    other.kill("SIGKILL");
    orphan.kill("SIGKILL");
    await until(
      "gone",
      () => runState(session),
      (t) => t === "",
    );
  });

  // ---- What runs: the same stand-in; the real one is in test/e2e ----

  const LIVE =
    HEAD +
    "      a: { algorithm: fw/Not }\n      b: { algorithm: fw/Not }\n    resources:\n      r: { type: fw/int }\nedges:\n  - a.out -> b.a\n";

  test("a running graph shows the box's state, each block's health, and what an edge carries", async () => {
    useFakeLaunch();
    const { session } = await open(LIVE + "# fake: drops\n");
    await paletteReady(session);
    assert.equal(await count(session, ".box-state"), 0, "nothing runs yet");
    await clickWhenThere(session, "#run");
    await until(
      "its state",
      () => session.probe({ action: "text", selector: ".box-state" }),
      (t) => t === "active",
    );
    await until(
      "healthy",
      () => count(session, `${node("a")} [data-health="ok"]`),
      (n) => n === 1,
    );
    await until(
      "not healthy",
      () => count(session, `${node("b")} [data-health="degraded"]`),
      (n) => n === 1,
    );
    assert.match(
      String(await session.probe({ action: "attr", selector: `${node("b")} .health`, name: "title" })),
      /camera is late/,
    );
    await until(
      "the edge changes colour",
      () => count(session, ".react-flow__edge.edge-dropping"),
      (n) => n === 1,
    );
    await session.probe({ action: "hover", selector: ".react-flow__edge.edge-dropping" });
    // 10 every 200 ms; a timer's second is not exact
    await until(
      "rate and drops",
      () => session.probe({ action: "text", selector: "#edge-hint" }),
      (t) => /^[1-9]\d* \/s · dropped 3/.test(String(t)),
    );
    await session.probe({ action: "unhover", selector: ".react-flow__edge.edge-dropping" });
    await session.probe({ action: "click", selector: node("b") });
    await openDetails(session);
    await until(
      "the numbers in the details",
      () => session.probe({ action: "text", selector: "#details-live" }),
      (t) =>
        /camera is late/.test(String(t)) &&
        /dropped 3/.test(String(t)) &&
        /on_a/.test(String(t)) &&
        /max 5\.0 µs/.test(String(t)),
    );
    assert.equal(await count(session, "#details > .details-title + #details-live"), 1, "before its settings: in sight");

    await clickWhenThere(session, "#stop");
    await until(
      "stopped",
      () => session.run.childAlive,
      (a) => !a,
    );
    await until(
      "none of it stays",
      () => count(session, ".box-state, .health, .edge-dropping, #details-live"),
      (n) => n === 0,
    );
  });

  test("a tap switch changes what runs, not the file; a refused one says why until the next start", async () => {
    useFakeLaunch();
    const { uri, session } = await open(LIVE);
    const doc = await vscode.workspace.openTextDocument(uri);
    await paletteReady(session);
    await clickWhenThere(session, "#run");
    await until(
      "its state",
      () => count(session, ".box-state"),
      (n) => n === 1,
    );
    await session.probe({ action: "click", selector: node("a") });
    await openDetails(session);
    const publish = '[data-tap="a.out/publish"]',
      record = '[data-tap="a.out/record"]';
    await until(
      "the switch",
      () => count(session, publish),
      (n) => n === 1,
    );
    await session.probe({ action: "click", selector: publish });
    await until(
      "on",
      () => count(session, `${publish}:checked`),
      (n) => n === 1,
    );
    // The switch shows what was asked for until the statistics agree, so it alone would prove nothing
    await until(
      "the box says so",
      () => session.liveBoxes[0]?.stats.taps.some((t) => t.block === "a" && t.publish),
      Boolean,
    );
    assert.equal(await count(session, `${publish}:checked`), 1);
    assert.ok(!doc.isDirty);
    assert.equal(doc.getText(), LIVE);

    await session.probe({ action: "click", selector: record });
    await until(
      "refused",
      () => count(session, `${record}:disabled`),
      (n) => n === 1,
    );
    assert.match(
      String(await session.probe({ action: "text", selector: ".tap-refused" })),
      /recording needs a tap_record/,
    );
    assert.equal(await count(session, `${record}:checked`), 0);
    assert.equal(await count(session, `${publish}:disabled`), 0, "the other still works");

    await session.probe({ action: "click", selector: publish });
    await until(
      "off",
      () => count(session, `${publish}:checked`),
      (n) => n === 0,
    );

    await clickWhenThere(session, "#stop");
    await until(
      "stopped",
      () => session.run.childAlive,
      (a) => !a,
    );
    await clickWhenThere(session, "#run");
    await until(
      "the next start",
      () => count(session, `${record}:not(:disabled)`),
      (n) => n === 1,
    );
    assert.equal(await count(session, ".tap-refused"), 0);
    await clickWhenThere(session, "#stop");
    await until(
      "stopped",
      () => session.run.childAlive,
      (a) => !a,
    );
  });

  test("before a run, the tap switches write taps:, recording with the box's tap_record", async () => {
    const { uri, session } = await open(LIVE);
    await paletteReady(session);
    await session.probe({ action: "click", selector: node("a") });
    await openDetails(session);
    const record = '[data-file-tap="a.out/record"]';
    await until(
      "the switch",
      () => count(session, record),
      (n) => n === 1,
    );
    await session.probe({ action: "click", selector: record });
    await editedTo(
      uri,
      (t) => t.includes("    tap_record: true\n") && t.endsWith("taps:\n  - { output: a.out, record: true }\n"),
    );
    await until(
      "on",
      () => count(session, `${record}:checked`),
      (n) => n === 1,
    );
    await session.probe({ action: "click", selector: record });
    await editedTo(uri, (t) => t.endsWith("taps: []\n"));

    // A resource asks how often; no answer writes nothing
    await session.probe({ action: "click", selector: node("r") });
    const publish = '[data-file-tap="r/publish"]';
    await until(
      "its switch",
      () => count(session, publish),
      (n) => n === 1,
    );
    let answer: string | undefined;
    session.ask = async () => answer;
    await session.probe({ action: "click", selector: publish });
    await settled();
    assert.ok((await textOf(uri)).endsWith("taps: []\n"));
    assert.equal(await count(session, `${publish}:checked`), 0);
    answer = "2s";
    await session.probe({ action: "click", selector: publish });
    await editedTo(uri, (t) => t.endsWith("taps:\n  - { resource: r, period: 2s, publish: true }\n"));
  });

  test("on_error is chosen in the details panel, and restart asks how long to wait", async () => {
    const { uri, session } = await open(LIVE);
    await paletteReady(session);
    await session.probe({ action: "click", selector: node("a") });
    await openDetails(session);
    const menu = "#details-on-error";
    const chosen = (v: string) => count(session, `${menu} option[value="${v}"]:checked`);
    await until(
      "the menu",
      () => chosen("report"),
      (n) => n === 1,
    );
    await session.probe({ action: "select", selector: menu, value: "stop_box" });
    await editedTo(uri, (t) => t.includes("      a: { algorithm: fw/Not, on_error: stop_box }\n"));
    await until(
      "shown",
      () => chosen("stop_box"),
      (n) => n === 1,
    );

    // restart with no answer writes nothing, and the menu goes back
    let answer: string | undefined;
    session.ask = async () => answer;
    await session.probe({ action: "select", selector: menu, value: "restart" });
    await settled();
    assert.ok((await textOf(uri)).includes("      a: { algorithm: fw/Not, on_error: stop_box }\n"));
    await until(
      "back",
      () => chosen("stop_box"),
      (n) => n === 1,
    );
    answer = "2s";
    await session.probe({ action: "select", selector: menu, value: "restart" });
    await editedTo(uri, (t) => t.includes("      a: { algorithm: fw/Not, on_error: restart, restart_backoff: 2s }\n"));
    await until(
      "its backoff",
      () => session.probe({ action: "text", selector: "#details-backoff" }),
      (t) => t === "after 2s",
    );

    // report is the default: the keys go
    await session.probe({ action: "select", selector: menu, value: "report" });
    await editedTo(uri, (t) => t.includes("      a: { algorithm: fw/Not }\n"));
    assert.equal(await count(session, "#details-backoff"), 0);
  });

  test("a resource's options in the details panel: each is written and taken out, and one that needs another says so", async () => {
    const graph = (db: string, r: string) =>
      HEAD +
      `      a: { algorithm: fw/Not }\n    resources:\n      db: { plugin: "data://run.db"${db} }\n      r: { type: fw/int${r} }\n`;
    const { uri, session } = await open(graph("", ""));
    await paletteReady(session);
    const change = (key: string) => `[data-resource-option="${key}"]`;
    const offered = async () => {
      const on = [];
      for (const key of ["create_if_missing", "backup_on_open", "keep", "after_crash", "validate", "copy_on_open"])
        if ((await count(session, `${change(key)}:not(:disabled)`)) === 1) on.push(key);
      return on.join(" ");
    };
    let asked: string[] = [];
    let answer: string | undefined;
    session.pick = async (_title, choices) => {
      asked = choices.map((c) => c.label);
      return choices.find((c) => c.label === answer)?.value;
    };
    let typed: string | undefined;
    session.ask = async () => typed;
    // Changes an option as the user does, and gives the two resources as the file then has them
    let [db, r] = ["", ""];
    const set = async (key: string, want: { db?: string; r?: string }) => {
      await until(
        `${key} can be changed`,
        () => count(session, `${change(key)}:not(:disabled)`),
        (n) => n === 1,
      );
      await session.probe({ action: "click", selector: change(key) });
      [db, r] = [want.db ?? db, want.r ?? r];
      await editedTo(uri, (t) => t === graph(db, r));
    };
    const offers = (want: string) => until("what can be changed", offered, (now) => now === want);

    // A file
    await session.probe({ action: "click", selector: node("db") });
    await openDetails(session);
    await offers("create_if_missing backup_on_open copy_on_open");
    answer = undefined; // the menu is closed: nothing is written
    await session.probe({ action: "click", selector: change("copy_on_open") });
    await until(
      "asked",
      async () => asked.join(),
      (a) => a === "true,not written",
    );
    await settled();
    assert.equal(await textOf(uri), graph("", ""));
    answer = "true";
    await set("copy_on_open", { db: ", copy_on_open: true" });
    await offers("copy_on_open");
    answer = "not written";
    await set("copy_on_open", { db: "" });
    answer = "true";
    await set("create_if_missing", { db: ", create_if_missing: true" });
    await offers("create_if_missing backup_on_open");
    answer = "not written";
    await set("create_if_missing", { db: "" });

    answer = "true";
    typed = undefined; // how many are kept is not said: no backups either
    await session.probe({ action: "click", selector: change("backup_on_open") });
    await settled();
    assert.equal(await textOf(uri), graph("", ""));
    typed = "3";
    await set("backup_on_open", { db: ", backup_on_open: true, keep: 3" });
    await offers("create_if_missing backup_on_open keep after_crash");
    typed = "5";
    await set("keep", { db: ", backup_on_open: true, keep: 5" });
    typed = "";
    await session.probe({ action: "click", selector: change("keep") });
    await until(
      "keep stays with the backups",
      () => session.probe({ action: "text", selector: "#edit-error" }),
      (t) => /backup_on_open needs keep/.test(String(t)),
    );
    answer = "restore_last_clean";
    await set("after_crash", { db: ", backup_on_open: true, keep: 5, after_crash: restore_last_clean" });
    await offers("create_if_missing backup_on_open keep after_crash validate");
    answer = "sample"; // of the package fw_sample
    const checked = ", backup_on_open: true, keep: 5, after_crash: restore_last_clean, validate: sample";
    await set("validate", { db: checked });
    assert.deepEqual(asked, ["not written", "sample"]);
    answer = "not written";
    await set("validate", { db: checked.replace(", validate: sample", "") });
    answer = "sample";
    await set("validate", { db: checked });
    answer = "use_as_is"; // no backup is restored: there is none to check
    await set("after_crash", { db: ", backup_on_open: true, keep: 5" });
    answer = "restore_last_clean";
    await set("after_crash", { db: ", backup_on_open: true, keep: 5, after_crash: restore_last_clean" });
    answer = "sample";
    await set("validate", { db: checked });
    answer = "not written"; // no backups: nothing of what was done with them stays
    await set("backup_on_open", { db: "" });
    await offers("create_if_missing backup_on_open copy_on_open");
    await session.setResourceOption("db", "validate"); // asked for by a page that is behind
    await until(
      "why not",
      () => session.probe({ action: "text", selector: "#edit-error" }),
      (t) => /db's validate: It checks the backup that after_crash: restore_last_clean restores/.test(String(t)),
    );

    // A shared resource
    await session.probe({ action: "click", selector: node("r") });
    await offers("");
    assert.equal(await count(session, change("validate")), 0, "it is a file's");
    typed = "data://r.txt";
    await set("store", { r: ', store: "data://r.txt"' });
    await offers("create_if_missing backup_on_open");
    answer = "true";
    await set("create_if_missing", { r: ', store: "data://r.txt", create_if_missing: true' });
    typed = "2";
    await set("backup_on_open", {
      r: ', store: "data://r.txt", create_if_missing: true, backup_on_open: true, keep: 2',
    });
    assert.equal(await count(session, change("max_retained_tiles")), 0);
    answer = "versioned";
    await set("policy", {
      r: ', store: "data://r.txt", create_if_missing: true, backup_on_open: true, keep: 2, policy: versioned',
    });
    typed = "64";
    await set("max_retained_tiles", {
      r: ', store: "data://r.txt", create_if_missing: true, backup_on_open: true, keep: 2, policy: versioned, max_retained_tiles: 64',
    });
    answer = "writer_pref";
    await set("policy", {
      r: ', store: "data://r.txt", create_if_missing: true, backup_on_open: true, keep: 2',
    });
    typed = "";
    await set("store", { r: "" });
    await offers("");
  });

  test("a block's details show its inputs: what gives each, and its queue, which writes queue: and goes back", async () => {
    const input = (name: string, type: string, params: string | null = null) => ({
      ...{ name, type, trigger: "latest", params },
    });
    const given = installPackage(
      extraPrefix,
      "given_pkg",
      [
        manifestBlock("steered", "algorithm", {
          inputs: [
            input("gains", "given_pkg/Gains", "given_pkg::Gains"),
            input("wheels", "given_pkg/Wheels", "given_pkg::Wheels"),
            input("tf", "fw/TfBuffer"),
            input("plan", "given_pkg/Plan"),
          ],
        }),
        manifestBlock("plans", "fs_plugin", { prefix: "plans", outputs: [{ name: "plan", type: "given_pkg/Plan" }] }),
      ],
      [
        { type: "given_pkg::Gains", hardware: false, groups: [], fields: [] },
        { type: "given_pkg::Wheels", hardware: true, groups: [], fields: [] },
      ],
    );
    try {
      const BLOCKS = "      s: { algorithm: scale }\n      arm: { algorithm: Arm }\n      to: { algorithm: steered }\n";
      const { uri, session } = await open(`${HEAD}${BLOCKS}edges:\n  - s.y -> arm.joint\n`);
      await paletteReady(session);
      const shown = async (id: string) => {
        await session.probe({ action: "click", selector: node(id) });
        await openDetails(session);
        await until(
          `${id}'s inputs`,
          () => count(session, `#details-inputs [data-input^="${id}."]`),
          (n) => n > 0,
        );
      };
      const says = (input: string) => session.probe({ action: "text", selector: `[data-input="${input}"]` });
      const depth = (input: string) => session.probe({ action: "value", selector: `[data-queue-depth="${input}"]` });
      const policy = (v: string) => count(session, `[data-queue-policy="s.x"] option[value="${v}"]:checked`);

      await shown("s");
      assert.match(String(await says("s.x")), /trigger.*from its QUEUE/);
      assert.deepEqual([await depth("s.x"), await policy("drop_newest")], ["4", 1]);
      assert.equal(await count(session, '[data-queue-depth="s.gain"]'), 0, "a latest input has no queue");
      assert.equal(await count(session, "[data-queue-default]"), 0, "nothing written: no Default");
      await session.probe({ action: "type", selector: '[data-queue-depth="s.x"]', text: "6", end: "Enter" });
      await editedTo(uri, (t) => t.includes("      s: { algorithm: scale, queue: { x: 6 } }\n"));
      await session.probe({ action: "select", selector: '[data-queue-policy="s.x"]', value: "drop_oldest" });
      await editedTo(uri, (t) => t.includes("scale, queue: { x: { depth: 6, policy: drop_oldest } } }\n"));
      await until(
        "shown as written",
        () => policy("drop_oldest"),
        (n) => n === 1,
      );
      await clickWhenThere(session, '[data-queue-default="s.x"]');
      await editedTo(uri, (t) => t.includes(BLOCKS));
      await until(
        "its block's again",
        () => depth("s.x"),
        (d) => d === "4",
      );

      await shown("arm");
      assert.equal(await depth("arm.joint"), "8");
      assert.match(String(await says("arm.joint")), /from STREAM\(8\) of s\.y/);
      await shown("to");
      for (const [name, source] of [
        ["gains", "params"],
        ["wheels", "hardware"],
        ["tf", "tf"],
      ])
        assert.equal(await count(session, `[data-input="to.${name}"] [data-source="${source}"]`), 1, name);
      assert.match(String(await says("to.plan")), /latest.*plans:\/\/<file>/);
    } finally {
      given.remove();
    }
  });

  test("with nothing selected the details are the graph's: use_sim_time and mode are set there", async () => {
    const text = HEAD + "      a: { algorithm: fw/Not }\n";
    const { uri, session } = await open(text);
    await paletteReady(session);
    await openDetails(session);
    const tick = "#graph-settings #use-sim-time";
    await until(
      "off",
      () => count(session, `${tick}:not(:checked)`),
      (n) => n === 1,
    );
    await session.probe({ action: "click", selector: tick });
    await editedTo(uri, (t) => t === text.replace("ros_distro: humble\n", "ros_distro: humble\nuse_sim_time: true\n"));
    await until(
      "on",
      () => count(session, `${tick}:checked:not(:disabled)`),
      (n) => n === 1,
    );
    await session.probe({ action: "click", selector: tick });
    await editedTo(uri, (t) => t === text);
    // service is what it is without: chosen, the line goes
    const mode = "#graph-settings #graph-mode";
    const chosen = async (value: string, note: RegExp) => {
      await until(
        `${value} is shown`,
        () => count(session, `${mode}:not(.tool-error) option[value="${value}"]:checked`),
        (n) => n === 1,
      );
      assert.match(String(await session.probe({ action: "text", selector: "#graph-settings" })), note);
    };
    await chosen("service", /It runs until it is stopped/);
    await session.probe({ action: "select", selector: mode, value: "job" });
    await editedTo(uri, (t) => t === text.replace("ros_distro: humble\n", "ros_distro: humble\nmode: job\n"));
    await chosen("job", /Devices are not opened/);
    await session.probe({ action: "select", selector: mode, value: "service" });
    await editedTo(uri, (t) => t === text);
    await session.probe({ action: "click", selector: node("a") });
    await until(
      "a block's details in their place",
      () => count(session, "#details"),
      (n) => n === 1,
    );
    assert.equal(await count(session, "#graph-settings"), 0);
  });

  test("a connection to another box shows its QoS in the block's details, and the menu and depth write qos:", async () => {
    const TWO =
      "version: 1\nros_distro: humble\nboxes:\n  p:\n    blocks:\n      a: { algorithm: fw/Not }\n" +
      "  q:\n    blocks:\n      b: { algorithm: fw/Not }\nedges:\n  - a.out -> b.a\n";
    const { uri, session } = await open(TWO);
    await paletteReady(session);
    await session.probe({ action: "click", selector: node("a") });
    await openDetails(session);
    const menu = "[data-edge-reliability]";
    const chosen = (v: string) => count(session, `${menu} option[value="${v}"]:checked`);
    await until(
      "its QoS, from its ports, once fw check read the graph",
      () => chosen("best_effort"),
      (n) => n === 1,
    );
    assert.equal(await count(session, "[data-edge-qos-default]"), 0, "nothing written: no Default");
    await session.probe({ action: "select", selector: menu, value: "reliable" });
    await editedTo(uri, (t) => t.endsWith("  - { from: a.out, to: b.a, qos: { reliability: reliable } }\n"));
    // The depth keeps the reliability written, whether or not fw check has read it yet
    await session.probe({ action: "type", selector: "[data-edge-depth]", text: "4", end: "Enter" });
    await editedTo(uri, (t) => t.endsWith("  - { from: a.out, to: b.a, qos: { reliability: reliable, depth: 4 } }\n"));
    await until(
      "shown as written",
      () => chosen("reliable"),
      (n) => n === 1,
    );
    await clickWhenThere(session, "[data-edge-qos-default]");
    await editedTo(uri, (t) => t.endsWith("  - { from: a.out, to: b.a }\n"));
  });

  test("a resource tap asks how often, and only when it does not know", async () => {
    useFakeLaunch();
    const { session } = await open(LIVE);
    await paletteReady(session);
    await clickWhenThere(session, "#run");
    await until(
      "its state",
      () => count(session, ".box-state"),
      (n) => n === 1,
    );
    await session.probe({ action: "click", selector: node("r") });
    await openDetails(session);
    const publish = '[data-tap="r/publish"]',
      record = '[data-tap="r/record"]';
    await until(
      "the switch",
      () => count(session, publish),
      (n) => n === 1,
    );
    assert.match(String(await session.probe({ action: "text", selector: "#details-live" })), /reads 7, writes 2/);

    let asked = 0;
    let answer: string | undefined;
    session.ask = async () => (++asked, answer);
    await session.probe({ action: "click", selector: publish });
    await until(
      "asked",
      () => asked,
      (n) => n === 1,
    );
    await until(
      "no answer, no tap",
      () => count(session, `${publish}:checked`),
      (n) => n === 0,
    );

    answer = "soon";
    await session.probe({ action: "click", selector: publish });
    await until(
      "not a number",
      () => session.probe({ action: "text", selector: "#edit-error" }),
      (t) => /not a period/.test(String(t)),
    );
    await until(
      "still off",
      () => count(session, `${publish}:checked`),
      (n) => n === 0,
    );
    assert.equal(await count(session, `${publish}:disabled`), 0, "a slip of the hand is not a refusal");

    answer = "0.5";
    await session.probe({ action: "click", selector: publish });
    await until(
      "on",
      () => count(session, `${publish}:checked`),
      (n) => n === 1,
    );
    await until(
      "the box says so",
      () => session.liveBoxes[0]?.stats.taps.some((t) => t.block === "r" && t.publish),
      Boolean,
    );
    assert.equal(await count(session, `${publish}:checked`), 1);
    const before = asked;
    await session.probe({ action: "click", selector: record });
    await until(
      "the other too",
      () => count(session, `${record}:checked`),
      (n) => n === 1,
    );
    assert.equal(asked, before, "the period it was given still holds");
    await clickWhenThere(session, "#stop");
    await until(
      "stopped",
      () => session.run.childAlive,
      (a) => !a,
    );
  });

  test("the params panel lists the project's changes by group and takes only what is ticked", async () => {
    const config = path.join(root, "config");
    const pending = path.join(root, ".fw", "pending");
    fs.mkdirSync(config, { recursive: true });
    fs.mkdirSync(pending, { recursive: true });
    fs.writeFileSync(path.join(config, "pa.yaml"), "a: 1  # kept\nb: 2\nc: 3\nd: 4\n");
    fs.writeFileSync(path.join(config, "pz.yaml"), "z: 1\n");
    fs.writeFileSync(
      path.join(pending, "pa.yaml.yaml"),
      "- {key: /a, value: '10', base: '1', scope: '', group: ''}\n" +
        "- {key: /b, value: '20', base: '2', scope: '', group: gains}\n" +
        "- {key: /c, value: '30', base: '3', scope: '', group: debug, persist: false}\n" +
        "- {key: /d, value: '40', base: '99', scope: '', group: stale, applied: false}\n",
    );
    fs.writeFileSync(path.join(pending, "pz.yaml.yaml"), "- {key: /z, value: '9', base: '1', scope: '', group: ''}\n");
    const fwParams = (...args: string[]) =>
      execFileSync(path.join(process.env.FW_BIN_DIR!, "fw"), ["params", ...args], { cwd: root, encoding: "utf8" });
    const graph = HEAD + "      a: { algorithm: fw/Not }\nedges:\n  - config://pa.yaml#/x -> a.a\n";
    const { session } = await open(graph);
    const text = (selector: string) => session.probe({ action: "text", selector });
    await until(
      "the count",
      () => text("#params-button"),
      (t) => t === "5 unsaved params",
    );
    await session.probe({ action: "click", selector: "#params-button" });
    await until(
      "the panel",
      () => count(session, ".params-group"),
      (n) => n === 5,
    );

    const row = (file: string, group: string) => `.params-group[data-group="${file}@${group}"]`;
    const tick = (file: string, group: string) =>
      session.probe({ action: "click", selector: `${row(file, group)} input` });
    assert.match(String(await text(`${row("pa.yaml", "gains")} .params-line`)), /\/b\s*2\s*→\s*20/);
    assert.ok(String(await text(row("pa.yaml", "debug"))).includes("not saved"));
    assert.ok(String(await text(row("pa.yaml", "stale"))).includes("file changed"));
    assert.ok(String(await text(row("pa.yaml", "stale"))).includes("proposal"));
    assert.equal(await count(session, `.params-file[data-file="pa.yaml"] .params-elsewhere`), 0);
    assert.equal(await count(session, `.params-file[data-file="pz.yaml"] .params-elsewhere`), 1);
    assert.equal(await count(session, "#params-commit:not(:disabled)"), 0, "nothing is ticked by itself");
    assert.equal(await count(session, "#params-discard:not(:disabled)"), 0);

    // The default group alone, next to named ones
    await tick("pa.yaml", "");
    await clickWhenThere(session, "#params-commit");
    await until(
      "the result",
      () => text("#params-result"),
      (t) => t === "1 change written",
    );
    assert.equal(await count(session, "#params-result-close"), 0, "done alone: it goes by itself");
    await until(
      "gone by itself",
      () => count(session, "#params-result"),
      (n) => n === 0,
      8000,
    );
    await until(
      "gone from the list",
      () => count(session, ".params-group"),
      (n) => n === 4,
    );
    assert.equal(fs.readFileSync(path.join(config, "pa.yaml"), "utf8"), "a: 10  # kept\nb: 2\nc: 3\nd: 4\n");

    // A conflict is refused with its reason, and what could be done is done
    await tick("pa.yaml", "gains");
    await tick("pa.yaml", "stale");
    await clickWhenThere(session, "#params-commit");
    const refused = String(await until("the refusal", () => text(".params-refused")));
    assert.equal(await count(session, "#params-result-close"), 1, "a refusal stays until its x");
    assert.ok(refused.includes("stale") && refused.includes("the file was edited meanwhile"), refused);
    await until(
      "gains gone",
      () => count(session, row("pa.yaml", "gains")),
      (n) => n === 0,
    );
    assert.equal(fs.readFileSync(path.join(config, "pa.yaml"), "utf8"), "a: 10  # kept\nb: 20\nc: 3\nd: 4\n");
    assert.equal(await count(session, `${row("pa.yaml", "stale")} input:checked`), 1, "a refused group stays ticked");

    // Commit never takes a PERSIST(never) group: with only that ticked there is nothing to commit
    await tick("pa.yaml", "stale");
    await tick("pa.yaml", "debug");
    assert.equal(await count(session, "#params-commit:not(:disabled)"), 0);
    await tick("pa.yaml", "debug");

    // Someone else's change reaches the panel without asking: fw params in a terminal
    fwParams("discard", "--group", "stale", "config://pa.yaml");
    await until(
      "told",
      () => count(session, row("pa.yaml", "stale")),
      (n) => n === 0,
    );
    assert.ok(session.paramGroups.some((g) => g.group === "debug"));

    // A file edited in the meantime: seen when the panel is opened again
    fs.writeFileSync(path.join(config, "pz.yaml"), "z: 5\n");
    await session.probe({ action: "click", selector: "#params-button" });
    await session.probe({ action: "click", selector: "#params-button" });
    await until(
      "a conflict",
      () => text(row("pz.yaml", "")),
      (t) => String(t).includes("file changed"),
    );

    // The file's checkbox takes all its groups; discard is the rest
    await session.probe({ action: "click", selector: `.params-file[data-file="pz.yaml"] .params-file-name input` });
    await clickWhenThere(session, "#params-discard");
    await until(
      "pz gone",
      () => count(session, `.params-file[data-file="pz.yaml"]`),
      (n) => n === 0,
    );
    assert.equal(fs.readFileSync(path.join(config, "pz.yaml"), "utf8"), "z: 5\n");
    await tick("pa.yaml", "debug");
    await clickWhenThere(session, "#params-discard");
    await until(
      "the last one gone",
      () => count(session, ".params-group"),
      (n) => n === 0,
    );
    assert.equal(await text("#params-result"), "1 change discarded");
    // Nothing unsaved: no notice that says 0, and the list it opened is closed
    assert.equal(await count(session, "#params-button"), 0);
    assert.equal(await count(session, "#params-list"), 0);
    await until(
      "nothing left to show",
      () => count(session, "#params-result"),
      (n) => n === 0,
      8000,
    );
  });

  test("a pending file that cannot be read says so", async () => {
    const pending = path.join(root, ".fw", "pending");
    fs.mkdirSync(pending, { recursive: true });
    const bad = path.join(pending, "broken.yaml.yaml");
    fs.writeFileSync(bad, "- {key: [\n");
    try {
      const { session } = await open(GOOD);
      await until(
        "the mark",
        () => session.probe({ action: "text", selector: "#params-button" }),
        (t) => t === "Unsaved params?",
      );
      await session.probe({ action: "click", selector: "#params-button" });
      assert.ok(
        String(await until("why", () => session.probe({ action: "text", selector: "#params-failure" }))).includes(
          "broken.yaml",
        ),
      );
    } finally {
      fs.rmSync(bad);
    }
  });

  test("a box that ends without goodbye is listed for its graph, and still after the agent has left", async () => {
    useFakeLaunch();
    const { uri, session } = await open(GOOD);
    const box = startBoxOutside(uri.fsPath, "none");
    await until(
      "running",
      () => runState(session),
      (t) => t === "Running",
    );
    assert.equal(await count(session, "#crashes-button"), 0);
    box.kill("SIGKILL");
    await until(
      "listed",
      () => session.probe({ action: "text", selector: "#crashes-button" }),
      (t) => t === "1 crash",
    );
    await session.probe({ action: "click", selector: "#crashes-button" });
    const row = String(await until("the row", () => session.probe({ action: "text", selector: ".crash" })));
    assert.ok(row.includes("main") && row.includes(`pid ${box.pid}`), row);

    // A stop asked for says goodbye
    await clickWhenThere(session, "#run");
    await until(
      "running",
      () => runState(session),
      (t) => t === "Running",
    );
    await clickWhenThere(session, "#stop");
    await until(
      "stopped",
      () => session.run.childAlive,
      (a) => !a,
    );
    assert.equal(await session.probe({ action: "text", selector: "#crashes-button" }), "1 crash");

    const other = await open(GOOD);
    await until(
      "its toolbar",
      () => count(other.session, "#run"),
      (n) => n === 1,
    );
    assert.equal(await count(other.session, "#crashes-button"), 0, "another graph's");

    // Nobody connected: the agent leaves, and one started later has it
    await closeAll();
    const socket = path.join(process.env.XDG_RUNTIME_DIR!, "fw", "agent.sock");
    await until(
      "the agent left",
      () => fs.existsSync(socket),
      (there) => !there,
    );
    await vscode.commands.executeCommand("vscode.openWith", uri, "fw.graph");
    const api = await editorApi();
    const again = (await until("the session", () => api.session(uri)))!;
    await until(
      "listed again",
      () => again.probe({ action: "text", selector: "#crashes-button" }),
      (t) => t === "1 crash",
    );

    // Cleared for good: another agent has none of it either
    await again.probe({ action: "click", selector: "#crashes-button" });
    await clickWhenThere(again, "#crashes-clear");
    await until(
      "cleared",
      () => count(again, "#crashes-button"),
      (n) => n === 0,
    );
    assert.deepEqual(api.crashesOf(uri.fsPath), []);
    await closeAll();
    await until(
      "the agent left",
      () => fs.existsSync(socket),
      (there) => !there,
    );
    await vscode.commands.executeCommand("vscode.openWith", uri, "fw.graph");
    const third = (await until("the session", () => api.session(uri)))!;
    await until(
      "its toolbar",
      () => count(third, "#run"),
      (n) => n === 1,
    );
    await until("connected", () => api.agent.connected);
    await new Promise((r) => setTimeout(r, 500)); // time for a record to show, had one stayed
    assert.equal(await count(third, "#crashes-button"), 0);
  });

  test("an agent that goes away is started again, and what runs is seen again", async () => {
    useFakeLaunch();
    const { uri, session } = await open(GOOD);
    const api = await editorApi();
    await until("connected", () => api.agent.connected);
    // This suite's agent, by the log file only it holds: others may run on this machine
    const pid = execFileSync("lsof", ["-t", path.join(process.env.XDG_RUNTIME_DIR!, "fw", "agent.log")], {
      encoding: "utf8",
    }).trim();
    process.kill(Number(pid), "SIGKILL");
    await until(
      "gone",
      () => api.agent.connected,
      (c) => !c,
    );
    await until("back", () => api.agent.connected);
    const box = startBoxOutside(uri.fsPath, "none");
    await until(
      "a box on the new one",
      () => runState(session),
      (t) => t === "Running",
    );
    box.kill("SIGKILL");
    await until(
      "gone",
      () => runState(session),
      (t) => t === "",
    );
  });

  test("a block dragged into another box moves there; into nothing it only moves", async () => {
    const { uri, session } = await open(TWO_BOXES);
    await until(
      "the frames",
      () => count(session, ".box-frame"),
      (n) => n === 2,
    );
    await until(
      "measured",
      () => session.probe({ action: "rect", selector: frame("p") }) as Promise<Rect>,
      (r) => r.width > 100,
    );
    const before = (await session.probe({ action: "rect", selector: frame("q") })) as Rect;

    // Empty space: the text stays, the frame grows
    await session.probe({ action: "dragBy", from: node("a"), dx: -120, dy: 0 });
    await until("the layout", () => fs.existsSync(layoutOf(uri)));
    await settled();
    assert.equal(await textOf(uri), TWO_BOXES);

    await session.probe({ action: "drag", from: node("c"), to: frame("p") });
    await editedTo(uri, (t) => t.includes("      b: { algorithm: fw/Not }\n      c: { algorithm: fw/Not }\n"));
    assert.ok((await textOf(uri)).includes("  q:\n    blocks:\n      d:"), "d stays");
    await until(
      "the edge is inside now",
      () => count(session, ".react-flow__edge.edge-cross"),
      (n) => n === 0,
    );
    assert.ok(before.height > 0);
    if (await undoIfFocused()) await editedTo(uri, (t) => t === TWO_BOXES);
  });

  // Control-loop groups, with the sample package's device and actuator
  const LOOP =
    HEAD +
    "      e: { device: Encoder }\n      a: { algorithm: Arm }\n      t: { driver: ticker }\nedges:\n  - e.angle -> a.joint\n";

  const loop = node("loop:loop"); // the group, folded into one node in the graph's tab
  const internal = '.react-flow__edge[data-id="e.angle -> a.joint"]';
  const inTab = (s: GraphSession, selector: string) =>
    s.probe({ action: "count", selector }, "loop") as Promise<number>;
  const placeIn = async (s: GraphSession, id: string) => {
    const m = /matrix\(1, 0, 0, 1, (-?[\d.]+), (-?[\d.]+)\)/.exec(
      String(await s.probe({ action: "style", selector: node(id), property: "transform" }, "loop")),
    );
    return m ? [Number(m[1]), Number(m[2])] : null;
  };
  const openTab = async (s: GraphSession) => {
    await intoView(s, "loop:loop");
    await s.probe({ action: "dblclick", selector: `${loop} .block-head` });
    await until(
      "its tab",
      () => inTab(s, node("e")),
      (n) => n === 1,
    );
  };

  test("New group asks its settings, refuses what fw check would, and folds its blocks into one node", async () => {
    const { uri, session } = await open(LOOP);
    await paletteReady(session);
    // A driver runs its own loop: said before anything is asked or written
    await vscode.commands.executeCommand("fw.newGroup", { nodes: ["e", "t"] });
    await until(
      "why not",
      () => session.probe({ action: "text", selector: "#edit-error" }),
      (t) => /'t' is a driver/.test(String(t)),
    );
    assert.equal(await textOf(uri), LOOP);
    const answers = ["loop", "2ms", "", "80", ""];
    session.ask = async () => answers.shift();
    await vscode.commands.executeCommand("fw.newGroup", { nodes: ["a", "e"] });
    const text = await editedTo(uri, (t) => t.includes("groups:"));
    assert.ok(text.endsWith("groups:\n  loop: { period: 2ms, blocks: [e, a], rt_priority: 80 }\n"), text);
    await until(
      "its node",
      () => count(session, loop),
      (n) => n === 1,
    );
    assert.equal((await count(session, node("e"))) + (await count(session, node("a"))), 0, "its blocks are in it");
    assert.equal(await count(session, node("t")), 1, "and not the others");
    assert.equal(await count(session, internal), 0, "nor the line between them");
    assert.match(String(await session.probe({ action: "text", selector: `${loop} .block-type` })), /2ms/);
  });

  test("a group's tab has its blocks: dragged there they only move, its details take one out, dropped on its node it joins", async () => {
    const { uri, session } = await open(LOOP + "groups:\n  loop: { period: 2ms, blocks: [e, a] }\n");
    await paletteReady(session);
    await until(
      "its node",
      () => count(session, loop),
      (n) => n === 1,
    );
    await openTab(session);
    assert.equal(await inTab(session, node("a")), 1);
    assert.equal(await inTab(session, node("t")), 0, "only its blocks");
    assert.equal(await inTab(session, ".palette-item"), 0, "and nothing to add");
    await until(
      "the line between them",
      () => inTab(session, internal),
      (n) => n === 1,
    );
    // As with boxes: dropped on nothing a block only moves
    await session.probe({ action: "dragBy", from: node("a"), dx: 0, dy: 200 }, "loop");
    await settled();
    assert.ok((await textOf(uri)).includes("  loop: { period: 2ms, blocks: [e, a] }\n"));
    await session.probe({ action: "click", selector: node("a") }, "loop");
    await openDetails(session, "loop");
    await until(
      "its group",
      () => inTab(session, "#details #leave-group"),
      (n) => n === 1,
    );
    await session.probe({ action: "click", selector: "#leave-group" }, "loop");
    await editedTo(uri, (t) => t.includes("  loop: { period: 2ms, blocks: [e] }\n"));
    await until(
      "out of the tab",
      () => inTab(session, node("a")),
      (n) => n === 0,
    );
    await until(
      "back in the graph",
      () => count(session, node("a")),
      (n) => n === 1,
    );
    await intoView(session, "a", "loop:loop");
    await session.probe({ action: "drag", from: node("a"), to: `${loop} .block-head` });
    await editedTo(uri, (t) => t.includes("  loop: { period: 2ms, blocks: [e, a] }\n"));
    // A driver dropped on it is refused, with the reason
    await intoView(session, "t", "loop:loop");
    await session.probe({ action: "drag", from: node("t"), to: `${loop} .block-head` });
    await until(
      "why not",
      () => session.probe({ action: "text", selector: "#edit-error" }),
      (t) => /'t' is a driver/.test(String(t)),
    );
    assert.ok((await textOf(uri)).includes("  loop: { period: 2ms, blocks: [e, a] }\n"));
  });

  // A group's tab is a panel with no document, so VS Code's Save did nothing there; fw's, bound to Ctrl+S
  // while a group's tab is in front (fw.groupTab), saves the graph
  test("Save in a group's tab saves its graph", async () => {
    const { uri, session } = await open(LOOP + "groups:\n  loop: { period: 2ms, blocks: [e, a] }\n");
    await until(
      "its node",
      () => count(session, loop),
      (n) => n === 1,
    );
    await openTab(session);
    const doc = await vscode.workspace.openTextDocument(uri);
    const edit = new vscode.WorkspaceEdit();
    edit.insert(uri, new vscode.Position(0, 0), "# changed\n");
    assert.ok(await vscode.workspace.applyEdit(edit));
    assert.ok(doc.isDirty);
    const api = await editorApi();
    await until("the group's tab in front", () => api.groupTabSession() === session);
    await vscode.commands.executeCommand("fw.saveGraph");
    await until("saved", () => !doc.isDirty);
    assert.ok(fs.readFileSync(uri.fsPath, "utf8").startsWith("# changed\n"));
  });

  test("a port wired to the outline's side in the group's tab is shown on its node; its line deleted, it is not", async () => {
    const text = LOOP + "groups:\n  loop: { period: 2ms, blocks: [e, a] }\n";
    const { uri, session } = await open(text);
    await paletteReady(session);
    await until(
      "its node",
      () => count(session, loop),
      (n) => n === 1,
    );
    await settled();
    // e.angle goes only to a: nothing outside needs it, so it is not on the node until it is chosen
    assert.equal(await count(session, `${loop} [data-port="e.angle"]`), 0);
    await openTab(session);
    await until(
      "the add pin",
      () => inTab(session, '[data-pin-add="out"] .react-flow__handle'),
      (n) => n === 1,
    );
    await until(
      "the port",
      () => inTab(session, handle("e.angle")),
      (n) => n === 1,
    );
    await settled();
    assert.ok(
      await session.probe(
        { action: "drag", from: handle("e.angle"), to: '[data-pin-add="out"] .react-flow__handle' },
        "loop",
      ),
    );
    await until(
      "on its node",
      () => count(session, `${loop} [data-port="e.angle"]`),
      (n) => n === 1,
    );
    await until(
      "its pin",
      () => inTab(session, '[data-pin="e.angle"]'),
      (n) => n === 1,
    );
    const saved = await until(
      "kept",
      () => JSON.parse(fs.readFileSync(layoutOf(uri), "utf8")),
      (l) => l.exposed?.loop?.includes("e.angle"),
    );
    assert.deepEqual(saved.exposed, { loop: ["e.angle"] });
    assert.equal(await textOf(uri), text, "the file stays as it is");
    const line = '.react-flow__edge[data-id="pin:e.angle"]';
    await until(
      "its line",
      () => inTab(session, line),
      (n) => n === 1,
    );
    await session.probe({ action: "click", selector: line }, "loop");
    await session.probe({ action: "key", key: "Delete" }, "loop");
    await until(
      "off its node",
      () => count(session, `${loop} [data-port="e.angle"]`),
      (n) => n === 0,
    );
    await until(
      "its pin gone",
      () => inTab(session, '[data-pin="e.angle"]'),
      (n) => n === 0,
    );
    assert.equal(await textOf(uri), text, "and its line inside the group stays");
  });

  test("Auto layout in a group's tab places its blocks, and leaves the group's node and the rest of the graph where they are", async () => {
    const text = LOOP + "groups:\n  loop: { period: 2ms, blocks: [e, a] }\n";
    const { uri, session } = await open(text);
    await paletteReady(session);
    await until(
      "its node",
      () => count(session, loop),
      (n) => n === 1,
    );
    await openTab(session);
    await settled();
    // a on e: the layout has to take them apart
    await session.probe({ action: "drag", from: `${node("a")} .block-head`, to: `${node("e")} .block-head` }, "loop");
    await settled();
    const [t0, l0] = [await place(session, "t"), await place(session, "loop:loop")];
    await session.probe({ action: "click", selector: "#auto-layout" }, "loop");
    const apart = (r: Rect, q: Rect) =>
      r.x + r.width <= q.x || q.x + q.width <= r.x || r.y + r.height <= q.y || q.y + q.height <= r.y;
    const rectIn = (id: string) => session.probe({ action: "rect", selector: node(id) }, "loop") as Promise<Rect>;
    await until(
      "e and a apart",
      async () => apart(await rectIn("e"), await rectIn("a")),
      (v) => v === true,
    );
    await settled();
    assert.equal(await place(session, "t"), t0, "the rest stays");
    assert.equal(await place(session, "loop:loop"), l0, "and so does the group's node");
    assert.equal(await textOf(uri), text);
  });

  // How the group's tab looks on the page: its nodes, and the line inside it with every turn, to the pixel
  const lookOf = async (s: GraphSession) => {
    const rect = async (id: string) => (await s.probe({ action: "rect", selector: node(id) }, "loop")) as Rect;
    const line = (await linesOf(s, "loop"))["e.angle -> a.joint"] ?? [];
    return [await rect("e"), await rect("a"), ...line].map((p) => [Math.round(p.x), Math.round(p.y)]);
  };
  const sameLook = (a: number[][], b: number[][]) =>
    a.length === b.length && a.every((p, i) => Math.abs(p[0]! - b[i]![0]!) <= 2 && Math.abs(p[1]! - b[i]![1]!) <= 2);

  test("the graph's Auto layout, and a drag of the group's node, leave the group's tab as it is: places, lines and view", async () => {
    const { uri, session } = await open(
      LOOP + "  - t.tick -> a.joint\ngroups:\n  loop: { period: 2ms, blocks: [e, a] }\n",
    );
    await paletteReady(session);
    // The line inside with a turn of its own, which nothing but a layout would give it; the group far from where the
    // graph's Auto layout puts it
    await until(
      "its node",
      () => count(session, loop),
      (n) => n === 1,
    );
    await openTab(session);
    await session.probe({ action: "click", selector: "#auto-layout" }, "loop");
    type Kept = { nodes: Record<string, { x: number; y: number }>; edges: Record<string, [number, number][]> };
    const kept = () => JSON.parse(fs.existsSync(layoutOf(uri)) ? fs.readFileSync(layoutOf(uri), "utf8") : "{}") as Kept;
    const id = "e.angle -> a.joint";
    const first = await until("its line kept", kept, (l) => !!l.edges?.[id]);
    const [s, t] = [first.edges[id]![0]!, first.edges[id]!.at(-1)!];
    const dip = Math.max(s[1], t[1]) + 160;
    const away = ([x, y]: [number, number]): [number, number] => [x + 900, y + 700];
    const nodes = Object.fromEntries(
      Object.entries(first.nodes).map(([n, p]) => [n, n === "t" ? p : { x: p.x + 900, y: p.y + 700 }]),
    );
    const line = [s, [s[0] + 20, s[1]], [s[0] + 20, dip], [t[0] - 20, dip], [t[0] - 20, t[1]], t] as [number, number][];
    fs.writeFileSync(layoutOf(uri), JSON.stringify({ version: 1, nodes, edges: { [id]: line.map(away) } }));
    await until(
      "the group far away",
      () => placeIn(session, "e"),
      (p) => !!p && Math.abs(p[0]! - nodes.e!.x) < 1,
    );
    await session.probe({ action: "click", selector: ".react-flow__controls-fitview" }, "loop");
    await settled();
    const [look, at] = [await lookOf(session), (await placeIn(session, "e"))!];
    const same = async (what: string) => {
      await until(
        `${what}: the group elsewhere`,
        () => placeIn(session, "e"),
        (p) => !!p && Math.abs(p[0]! - at[0]!) + Math.abs(p[1]! - at[1]!) > 20,
      );
      await settled();
      const now = await lookOf(session);
      assert.ok(sameLook(now, look), `${what}: ${JSON.stringify(look)} -> ${JSON.stringify(now)}`);
      assert.equal((await until("its line kept", kept, (l) => !!l.edges?.[id])).edges[id]!.length, line.length, what);
    };
    await session.probe({ action: "click", selector: "#auto-layout" });
    await same("Auto layout");
    at.splice(0, 2, ...(await placeIn(session, "e"))!);
    await intoView(session, "loop:loop");
    await session.probe({ action: "dragBy", from: `${loop} .block-head`, dx: 60, dy: 40 });
    await same("a drag");
  });

  // Two blocks in the group, each fed from outside: p feeds e, q feeds a
  const FED =
    HEAD +
    ["p", "q", "e", "a"].map((id) => `      ${id}: { algorithm: fw/Not }\n`).join("") +
    "edges:\n  - p.out -> e.a\n  - q.out -> a.a\ngroups:\n  loop: { period: 2ms, blocks: [e, a] }\n";
  // How the graph's tab looks: its nodes, the ports of the group's node, and each line with its turns
  const outsideOf = async (s: GraphSession) => {
    const rect = async (selector: string) => (await s.probe({ action: "rect", selector })) as Rect;
    const lines = await linesOf(s);
    return [
      ...(await Promise.all([node("p"), node("q"), loop].map(rect))),
      ...(await Promise.all(["e.a", "a.a"].map((p) => rect(`${loop} [data-port="${p}"]`)))),
      ...["p.out -> e.a", "q.out -> a.a"].flatMap((id) => lines[id] ?? []),
    ].map((p) => [Math.round(p.x), Math.round(p.y)]);
  };
  for (const arranged of [true, false])
    test(`what is moved in a group's tab leaves the graph's tab as it is, ${arranged ? "arranged before" : "never arranged"}`, async () => {
      const { uri, session } = await open(FED);
      await paletteReady(session);
      await until(
        "its node",
        () => count(session, loop),
        (n) => n === 1,
      );
      if (arranged) {
        // A line with a turn that nothing but the layout file gives it
        await session.probe({ action: "click", selector: "#auto-layout" });
        type Kept = { nodes: object; edges: Record<string, [number, number][]> };
        const id = "q.out -> a.a";
        const kept = await until(
          "laid out",
          () => JSON.parse(fs.existsSync(layoutOf(uri)) ? fs.readFileSync(layoutOf(uri), "utf8") : "{}") as Kept,
          (l) => !!l.edges?.[id],
        );
        const [s, t] = [kept.edges[id]![0]!, kept.edges[id]!.at(-1)!];
        const dip = Math.max(s[1], t[1]) + 150;
        kept.edges[id] = [s, [s[0] + 20, s[1]], [s[0] + 20, dip], [t[0] - 20, dip], [t[0] - 20, t[1]], t];
        fs.writeFileSync(layoutOf(uri), JSON.stringify(kept));
      }
      await openTab(session);
      await session.probe({ action: "click", selector: "#auto-layout" }, "loop");
      await settled();
      const before = await outsideOf(session);
      const same = async (what: string) => {
        await settled();
        const now = await outsideOf(session);
        assert.ok(sameLook(now, before), `${what}: ${JSON.stringify(before)} -> ${JSON.stringify(now)}`);
      };
      // The block that is above goes below the other, and the corner of the two with it
      const [e, a] = [(await placeIn(session, "e"))!, (await placeIn(session, "a"))!];
      const [top, other] = e[1]! <= a[1]! ? ["e", a] : ["a", e];
      await session.probe({ action: "dragBy", from: `${node(top)} .block-head`, dx: 40, dy: 260 }, "loop");
      await until(
        "the two changed places",
        () => placeIn(session, top),
        (p) => !!p && p[1]! > other[1]!,
      );
      await same("a drag");
      await session.probe({ action: "click", selector: "#auto-layout" }, "loop");
      await same("Auto layout");
    });

  // docs/plans/issues/2026-12-25-pin-lines-gone-after-auto-layout.md
  test("Auto layout pressed quickly in a group's tab keeps every line, those of the pins too, and they light", async () => {
    const { uri, session } = await open(
      LOOP + "  - t.tick -> a.joint\ngroups:\n  loop: { period: 2ms, blocks: [e, a] }\n",
    );
    await paletteReady(session);
    await until(
      "its node",
      () => count(session, loop),
      (n) => n === 1,
    );
    fs.writeFileSync(layoutOf(uri), JSON.stringify({ version: 1, nodes: {}, exposed: { loop: ["e.angle"] } }));
    await until(
      "e.angle on its node",
      () => count(session, `${loop} [data-port="e.angle"]`),
      (n) => n === 1,
    );
    await openTab(session);
    const drawn = async () => (await attrs(session, EDGES, "data-id", "loop")).sort();
    const all = ["e.angle -> a.joint", "pin:a.joint", "pin:e.angle"];
    await until("its lines", drawn, (l) => String(l) === String(all));
    for (let round = 0; round < 15; round++) {
      for (let i = 0; i < 6; i++) await session.probe({ action: "click", selector: "#auto-layout" }, "loop");
      await settled();
      assert.deepEqual(await drawn(), all, `after round ${round}`);
    }
    const lines = await linesOf(session, "loop");
    for (const id of all) {
      const on = lines[id]!.filter((p) => p.on !== null);
      const { x, y } = on[Math.floor(on.length / 2)]!;
      await session.probe({ action: "mouse", x, y }, "loop");
      await until(
        `${id} lit`,
        () => attrs(session, LIT, "data-id", "loop"),
        (l) => String(l) === `lit:${id}`,
        2_000,
      );
    }
  });

  test("a group's node moves its blocks together, and leaves the text alone", async () => {
    const text = LOOP + "groups:\n  loop: { period: 2ms, blocks: [e, a] }\n";
    const { uri, session } = await open(text);
    await paletteReady(session);
    await until(
      "its node",
      () => count(session, loop),
      (n) => n === 1,
    );
    await openTab(session);
    await settled();
    const [e0, a0] = [(await placeIn(session, "e"))!, (await placeIn(session, "a"))!];
    await intoView(session, "loop:loop");
    await session.probe({ action: "dragBy", from: `${loop} .block-head`, dx: 40, dy: 30 });
    await until(
      "e and a moved together",
      async () => [await placeIn(session, "e"), await placeIn(session, "a")],
      ([e1, a1]) =>
        !!e1 &&
        !!a1 &&
        Math.abs(e1[0]! - e0[0]!) > 5 &&
        Math.abs(e1[0]! - e0[0]! - (a1[0]! - a0[0]!)) < 1 &&
        Math.abs(e1[1]! - e0[1]! - (a1[1]! - a0[1]!)) < 1,
    );
    await settled();
    assert.equal(await textOf(uri), text);
  });

  test("a group's details change its settings, and Remove group keeps its blocks and closes its tab", async () => {
    const { uri, session } = await open(LOOP + "groups:\n  loop: { period: 2ms, blocks: [e, a] }\n");
    await paletteReady(session);
    await until(
      "its node",
      () => count(session, loop),
      (n) => n === 1,
    );
    await openTab(session);
    await session.probe({ action: "click", selector: `${loop} .block-head` });
    await openDetails(session);
    await until(
      "its details",
      () => count(session, "#details [data-group-set]"),
      (n) => n === 4,
    );
    session.ask = async () => "5ms";
    await session.probe({ action: "click", selector: '#details [data-group-set="period"]' });
    await editedTo(uri, (t) => t.includes("  loop: { period: 5ms, blocks: [e, a] }\n"));
    session.ask = async () => ""; // empty: taken out
    await session.probe({ action: "click", selector: '#details [data-group-set="jitter_warn"]' });
    await settled();
    assert.ok((await textOf(uri)).includes("  loop: { period: 5ms, blocks: [e, a] }\n"));
    await session.probe({ action: "click", selector: "#remove-group" });
    const after = await editedTo(uri, (t) => !t.includes("loop:"));
    assert.ok(after.includes("      e: { device: Encoder }\n      a: { algorithm: Arm }\n"), after);
    await until(
      "its blocks back",
      () => count(session, node("e")),
      (n) => n === 1,
    );
    await until(
      "its tab closed",
      () => session.probe({ action: "count", selector: node("e") }, "loop"),
      (n) => n === null,
    ); // no tab answers
  });

  test("deleting a group's node deletes its blocks and their lines, and the group", async () => {
    const { uri, session } = await open(
      LOOP + "  - t.tick -> a.joint\ngroups:\n  loop: { period: 2ms, blocks: [e, a] }\n",
    );
    await paletteReady(session);
    await until(
      "its node",
      () => count(session, loop),
      (n) => n === 1,
    );
    await intoView(session, "loop:loop");
    await session.probe({ action: "click", selector: `${loop} .block-head` });
    await settled();
    await session.probe({ action: "key", key: "Delete" });
    const after = await editedTo(uri, (t) => !t.includes("loop:"));
    assert.ok(!/\n {6}[ea]:/.test(after) && !after.includes("e.angle") && !after.includes("a.joint"), after);
    assert.ok(after.includes("      t: { driver: ticker }\n"), after);
    await until(
      "its node gone",
      () => count(session, loop),
      (n) => n === 0,
    );
  });

  test("a frame's title moves all that is in it, and leaves the text alone", async () => {
    const { uri, session } = await open(TWO_BOXES);
    await until(
      "the frames",
      () => count(session, ".box-frame"),
      (n) => n === 2,
    );
    await until(
      "measured",
      () => session.probe({ action: "rect", selector: frame("p") }) as Promise<Rect>,
      (r) => r.width > 100,
    );
    // Where each node is in the graph (its transform), not on screen: the canvas may fit itself again at any time (the
    // first manifest, its nodes measured), and with the robot node below them at another zoom, which moves every node
    // on screen by a different amount
    const at = async (id: string) => {
      const m = /translate\(([-\d.]+)px, ([-\d.]+)px\)/.exec(
        String(await session.probe({ action: "attr", selector: node(id), name: "style" })),
      );
      return m ? { x: Number(m[1]), y: Number(m[2]) } : { x: NaN, y: NaN };
    };
    const [a0, b0, c0] = await Promise.all([at("a"), at("b"), at("c")]);
    await session.probe({ action: "dragBy", from: `${frame("p")} .box-threads`, dx: 40, dy: -30 });
    // Both read at once, and again until they agree: a and b need not be drawn in the same frame
    await until(
      "a and b moved together",
      () => Promise.all([at("a"), at("b")]),
      ([a1, b1]) =>
        Math.abs(a1.x - a0.x) > 5 &&
        Math.abs(a1.x - a0.x - (b1.x - b0.x)) < 1 &&
        Math.abs(a1.y - a0.y - (b1.y - b0.y)) < 1,
    );
    const c1 = await at("c");
    assert.deepEqual(c1, c0, "the other box stays");
    await settled();
    assert.equal(await textOf(uri), TWO_BOXES);
    const saved = await until(
      "the layout",
      () => fs.existsSync(layoutOf(uri)) && JSON.parse(fs.readFileSync(layoutOf(uri), "utf8")),
    );
    assert.ok(saved.nodes.a && saved.nodes.b);
  });

  // ---- The settings in the details (shared/settings.ts): each is written as it is set, and Default takes it out. What
  // the file then says is compared as YAML, and fw check takes it at the end of each test.

  const setting = (at: string) => `[data-setting="${at}"]`;
  type Yaml = Record<string, Record<string, Record<string, unknown>>>;
  const yamlOf = async (uri: vscode.Uri) => parseYaml(await textOf(uri)) as Yaml;
  // What is at these keys of the file is this
  const says = (uri: vscode.Uri, at: string, want: unknown) =>
    until(
      `${at} is ${JSON.stringify(want)}`,
      async () => at.split("/").reduce<unknown>((v, k) => (v as Record<string, unknown>)?.[k], await yamlOf(uri)),
      (v) => isDeepStrictEqual(v, want),
    );
  const typed = async (s: GraphSession, selector: string, text: string, end: "Enter" | "blur" = "Enter") => {
    await until(
      `${selector} to type in`,
      () => count(s, `${selector}:not(:disabled)`),
      (n) => n === 1,
    );
    await s.probe({ action: "type", selector, text, end });
  };
  const chosen = async (s: GraphSession, selector: string, value: string) => {
    await until(
      `${selector} to choose from`,
      () => count(s, `${selector}:not(:disabled)`),
      (n) => n === 1,
    );
    await s.probe({ action: "select", selector, value });
  };
  const pressed = async (s: GraphSession, selector: string) => {
    await until(
      `${selector} to press`,
      () => count(s, `${selector}:not(:disabled)`),
      (n) => n === 1,
    );
    await s.probe({ action: "click", selector });
  };
  const takenOut = (s: GraphSession, at: string) => pressed(s, `[data-setting-default="${at}"]`);
  const noErrors = async (uri: vscode.Uri, session: GraphSession) => {
    await (session as unknown as { check(): Promise<void> }).check(); // of the text as it is now
    await until(
      "fw check takes it",
      () => errorsOf(uri).map((d) => d.message),
      (e) => e.length === 0,
    );
  };
  const selectBox = async (s: GraphSession, box: string) => {
    await until(
      "its frame",
      () => count(s, `${frame(box)} .box-threads`),
      (n) => n === 1,
    );
    await s.probe({ action: "click", selector: `${frame(box)} .box-threads` });
    await openDetails(s);
    await until(
      "its details",
      () => s.probe({ action: "text", selector: "#details .details-title" }),
      (t) => t === `${box} box`,
    );
  };

  const ONE_BOX = "version: 1\nros_distro: humble\nboxes:\n  p:\n    blocks:\n      e: { device: Encoder }\n";

  test("a box's settings are in its details: threads, times, taps, each written and taken out", async () => {
    const { uri, session } = await open(ONE_BOX);
    const blocks = (await yamlOf(uri))["boxes"]!["p"];
    await until(
      "its frame",
      () => count(session, `${frame("p")} .box-threads`),
      (n) => n === 1,
    );
    // The thread count in the header leads there: a double-click opens them
    assert.equal(await count(session, "#details"), 0);
    await session.probe({ action: "click", selector: `${frame("p")} .box-threads` });
    await until(
      "the bar names it",
      () => session.probe({ action: "text", selector: "#details-toggle" }),
      (t) => /p$/.test(String(t)),
    );
    await session.probe({ action: "dblclick", selector: `${frame("p")} .box-threads` });
    await selectBox(session, "p");

    for (const [key, text, want] of [
      ["workers", "4", 4],
      ["detection_min_samples", "50", 50],
      ["tap_queue", "64", 64],
      ["stop_timeout", "3", "3s"],
      ["eos_timeout", "2.5", "2.5s"],
      ["connect_timeout", "45", "45s"],
    ] as const) {
      await typed(session, setting(`p/${key}`), text, key === "workers" ? "blur" : "Enter");
      await says(uri, `boxes/p/${key}`, want);
    }
    // A time in another unit: the unit alone is a change too
    await chosen(session, `[data-setting-unit="p/stats_window"]`, "ms");
    await says(uri, "boxes/p/stats_window", "1ms");
    await typed(session, setting("p/stats_window"), "500");
    await says(uri, "boxes/p/stats_window", "500ms");
    await session.probe({ action: "click", selector: setting("p/tap_record") });
    await says(uri, "boxes/p/tap_record", true);

    // What cannot be is not written: the field goes back
    await typed(session, setting("p/workers"), "0");
    await typed(session, setting("p/stop_timeout"), "-1");
    await settled();
    assert.equal(await session.probe({ action: "value", selector: setting("p/workers") }), "4");
    assert.equal((await yamlOf(uri))["boxes"]!["p"]!["workers"], 4);
    await noErrors(uri, session);

    // The default, typed, is not written; Default takes out the others
    await typed(session, setting("p/workers"), "2");
    await says(uri, "boxes/p/workers", undefined);
    await session.probe({ action: "click", selector: setting("p/tap_record") });
    for (const key of [
      "stop_timeout",
      "eos_timeout",
      "connect_timeout",
      "stats_window",
      "detection_min_samples",
      "tap_queue",
    ])
      await takenOut(session, `p/${key}`);
    await says(uri, "boxes/p", blocks);
    assert.equal(await count(session, "#details-settings [data-setting-default]"), 0);
  });

  test("what happens when a box crashes, and its priority, are in its details", async () => {
    const { uri, session } = await open(ONE_BOX);
    const before = (await yamlOf(uri))["boxes"]!["p"];
    await selectBox(session, "p");
    // restart asks how long to wait; no answer writes nothing
    let answer: string | undefined;
    session.ask = async () => answer;
    await chosen(session, "#details-on-crash", "restart");
    await settled();
    await says(uri, "boxes/p", before);
    assert.equal(await count(session, setting("p/max_restarts")), 0, "a limit of restarts only where there are some");
    answer = "2s";
    await chosen(session, "#details-on-crash", "restart");
    await says(uri, "boxes/p/on_crash", "restart");
    await says(uri, "boxes/p/restart_backoff", "2s");
    await typed(session, setting("p/max_restarts"), "3");
    await says(uri, "boxes/p/max_restarts", 3);
    await typed(session, setting("p/restart_window"), "60");
    await says(uri, "boxes/p/restart_window", "60s");
    answer = "5s";
    await pressed(session, "#details-crash-backoff");
    await says(uri, "boxes/p/restart_backoff", "5s");
    await takenOut(session, "p/restart_window");
    await says(uri, "boxes/p/restart_window", undefined);
    await noErrors(uri, session);
    await chosen(session, "#details-on-crash", "report");
    await says(uri, "boxes/p", before);

    const priority = (key: string) => `[data-priority="${key}"]`;
    await chosen(session, priority("scheduling"), "nice");
    await says(uri, "boxes/p/priority", { nice: 5 });
    await typed(session, priority("nice"), "-5");
    await says(uri, "boxes/p/priority", { nice: -5 });
    await chosen(session, priority("scheduling"), "realtime");
    await says(uri, "boxes/p/priority", { realtime: 50 });
    await typed(session, priority("realtime"), "100"); // more than there is
    await typed(session, priority("cpus"), "2, x");
    await settled();
    await says(uri, "boxes/p/priority", { realtime: 50 });
    await typed(session, priority("realtime"), "80");
    await says(uri, "boxes/p/priority", { realtime: 80 });
    await typed(session, priority("cpus"), "2, 3");
    await says(uri, "boxes/p/priority", { realtime: 80, cpus: [2, 3] });
    await session.probe({ action: "click", selector: priority("lock_memory") });
    await says(uri, "boxes/p/priority", { realtime: 80, cpus: [2, 3], lock_memory: true });
    await noErrors(uri, session);
    await chosen(session, priority("scheduling"), "normal");
    await says(uri, "boxes/p/priority", { cpus: [2, 3], lock_memory: true });
    await typed(session, priority("cpus"), "");
    await says(uri, "boxes/p/priority", { lock_memory: true });
    await session.probe({ action: "click", selector: priority("lock_memory") });
    await says(uri, "boxes/p", before);
  });

  const SETTINGS =
    HEAD +
    "      e: { device: Encoder }\n      a: { algorithm: Arm }\n      g: { algorithm: fw/Gate, init: { when: true } }\n" +
    "edges:\n  - e.angle -> [a.joint, g.in]\n  - a.out -> e.cmd\n";

  test("a block's own settings are in its details: a device's period and actuate, threads, op, and restarts", async () => {
    const { uri, session } = await open(SETTINGS);
    await paletteReady(session);
    const at = (block: string) => `boxes/main/blocks/${block}`;
    const select = async (block: string) => {
      await session.probe({ action: "click", selector: node(block) });
      await openDetails(session);
      await until(
        `${block}'s details`,
        () => session.probe({ action: "text", selector: "#details .details-title" }),
        (t) => String(t).startsWith(`${block} `),
      );
    };
    await select("e");
    // Its PERIOD until the file says another
    assert.equal(await session.probe({ action: "value", selector: setting("e/period") }), "5");
    await typed(session, setting("e/period"), "20");
    await says(uri, `${at("e")}/period`, "20ms");
    await session.probe({ action: "click", selector: setting("e/actuate") });
    await says(uri, `${at("e")}/actuate`, true);
    await noErrors(uri, session);
    await takenOut(session, "e/period");
    await session.probe({ action: "click", selector: setting("e/actuate") });
    await says(uri, at("e"), { device: "Encoder" });

    await select("a");
    assert.equal(await count(session, setting("a/period")), 0, "an algorithm's period is in its code");
    await typed(session, setting("a/threads"), "3");
    await says(uri, `${at("a")}/threads`, 3);
    session.ask = async () => "1s";
    await chosen(session, "#details-on-error", "restart");
    await typed(session, setting("a/max_restarts"), "2");
    await says(uri, `${at("a")}/max_restarts`, 2);
    await typed(session, setting("a/restart_window"), "30");
    await says(uri, `${at("a")}/restart_window`, "30s");
    await noErrors(uri, session);
    await chosen(session, "#details-on-error", "report");
    await says(uri, at("a"), { algorithm: "Arm", threads: 3 });

    const compared = await open(HEAD + "      c: { algorithm: fw/Compare, op: gt }\n");
    await paletteReady(compared.session);
    await compared.session.probe({ action: "click", selector: node("c") });
    await openDetails(compared.session);
    await chosen(compared.session, setting("c/op"), "le");
    await says(compared.uri, `${at("c")}/op`, "le");
    assert.equal(await count(compared.session, '[data-setting-default="c/op"]'), 0, "it has to have one");
  });

  test("an input's settings are under it: a watchdog, a limit of waiting, what a gate starts with", async () => {
    const { uri, session } = await open(SETTINGS);
    await paletteReady(session);
    const at = (block: string) => `boxes/main/blocks/${block}`;
    await session.probe({ action: "click", selector: node("a") });
    await openDetails(session);
    // The WATCHDOG of its code; off is a choice, and another time
    await until(
      "its watchdog",
      () => session.probe({ action: "value", selector: setting("a.joint/watchdog") }),
      (v) => v === "250",
    );
    await chosen(session, `[data-setting-unit="a.joint/watchdog"]`, "0");
    await says(uri, `${at("a")}/watchdog`, { joint: 0 });
    assert.equal(await count(session, setting("a.joint/watchdog")), 0, "off: no time to give");
    await noErrors(uri, session);
    await chosen(session, `[data-setting-unit="a.joint/watchdog"]`, "ms");
    await typed(session, setting("a.joint/watchdog"), "100");
    await says(uri, `${at("a")}/watchdog`, { joint: "100ms" });
    await takenOut(session, "a.joint/watchdog");
    await says(uri, at("a"), { algorithm: "Arm" });
    assert.equal(await count(session, setting("a.estop/watchdog")), 0, "its emergency input takes no command");

    // The others are a click away, until the file has one
    const more = '[data-more="a.joint"]';
    assert.equal(await count(session, `${more}:not([open])`), 1);
    await session.probe({ action: "click", selector: `${more} summary` });
    await typed(session, setting("a.joint/input_timeout"), "2");
    await says(uri, `${at("a")}/input_timeout`, { joint: "2s" });
    await until(
      "seen at once",
      () => count(session, `${more} ${setting("a.joint/input_timeout")}`),
      (n) => n === 0,
    );
    await chosen(session, `[data-setting-unit="a.joint/max_wait"]`, "unbounded");
    await says(uri, `${at("a")}/max_wait`, { joint: "unbounded" });
    await noErrors(uri, session);
    await takenOut(session, "a.joint/max_wait");
    await takenOut(session, "a.joint/input_timeout");
    await says(uri, at("a"), { algorithm: "Arm" });

    await session.probe({ action: "click", selector: node("g") });
    await chosen(session, setting("g.when/init"), "false");
    await says(uri, `${at("g")}/init`, { when: false });
    await noErrors(uri, session);
    await takenOut(session, "g.when/init");
    await says(uri, at("g"), { algorithm: "fw/Gate" });
  });

  test("in a group a block's threads and a device's period are greyed, with the reason", async () => {
    const { session } = await open(LOOP + "groups:\n  loop: { period: 2ms, blocks: [e, a] }\n");
    await paletteReady(session);
    await until(
      "its node",
      () => count(session, loop),
      (n) => n === 1,
    );
    await openTab(session);
    for (const [block, key] of [
      ["e", "period"],
      ["a", "threads"],
    ]) {
      await session.probe({ action: "click", selector: node(block!) }, "loop");
      await openDetails(session, "loop");
      await until(
        `${block}'s ${key} greyed`,
        () => inTab(session, `${setting(`${block}/${key}`)}:disabled`),
        (n) => n === 1,
      );
      assert.match(
        String(await session.probe({ action: "text", selector: "#details-settings .stat-note" }, "loop")),
        /loop/,
      );
    }
  });

  test("a connection's link is chosen for all that share its subscription", async () => {
    const { uri, session } = await open(`version: 1
ros_distro: humble
boxes:
  p:
    blocks:
      e: { device: Encoder }
  q:
    blocks:
      a: { algorithm: Arm }
      b: { algorithm: Arm }
      s: { algorithm: scale }
edges:
  - e.angle -> [a.joint, b.joint, s.gain]
`);
    await paletteReady(session);
    await session.probe({ action: "click", selector: node("e") });
    await openDetails(session);
    const link = (to: string) => `[data-edge-link="e.angle -> ${to}"]`;
    await until(
      "fw check said which input keeps only the latest",
      () => session.probe({ action: "text", selector: `[data-edge-qos="e.angle -> s.gain"]` }),
      (t) => /depth 1/.test(String(t)),
    );
    await chosen(session, link("a.joint"), "shm");
    const links = async () =>
      Object.fromEntries(
        await Promise.all(
          ["a.joint", "b.joint", "s.gain"].map(async (to) => [
            to,
            await session.probe({ action: "value", selector: link(to) }),
          ]),
        ),
      ) as Record<string, string>;
    await until("both triggers, not the latest one", links, (v) =>
      isDeepStrictEqual(v, { "a.joint": "shm", "b.joint": "shm", "s.gain": "" }),
    );
    await chosen(session, link("s.gain"), "ros");
    await until("the latest one alone", links, (v) =>
      isDeepStrictEqual(v, { "a.joint": "shm", "b.joint": "shm", "s.gain": "ros" }),
    );
    await chosen(session, link("b.joint"), "");
    await chosen(session, link("s.gain"), "");
    await until("the run's again", links, (v) => isDeepStrictEqual(v, { "a.joint": "", "b.joint": "", "s.gain": "" }));
    assert.ok(!(await textOf(uri)).includes("link"), await textOf(uri));
  });

  test("what goes into a file has a queue, which writes queue: and goes back", async () => {
    const into = "e.angle -> out://angle.mcap";
    const { uri, session } = await open(`${HEAD}      e: { device: Encoder }\nedges:\n  - ${into}\n`);
    await paletteReady(session);
    await session.probe({ action: "click", selector: node("e") });
    await openDetails(session);
    await until(
      "what there is without one",
      () => session.probe({ action: "value", selector: `[data-queue-depth="${into}"]` }),
      (v) => v === "1024",
    );
    const edge = async () =>
      ((await yamlOf(uri))["edges"] as unknown as unknown[]).find((e) => JSON.stringify(e).includes("out://")) as
        string | { queue?: unknown };
    await typed(session, `[data-queue-depth="${into}"]`, "16");
    await until("its depth", edge, (e) => typeof e !== "string" && e.queue === 16);
    await chosen(session, `[data-queue-policy="${into}"]`, "drop_oldest");
    await until("its policy", edge, (e) =>
      isDeepStrictEqual(typeof e !== "string" && e.queue, { depth: 16, policy: "drop_oldest" }),
    );
    await pressed(session, `[data-queue-default="${into}"]`);
    await until("out of the file", edge, (e) => typeof e === "string" || e.queue === undefined);
    assert.equal(await count(session, `[data-queue-default="${into}"]`), 0);
  });

  test("the graph's cores and distribution, and how often a tap samples, are in the details", async () => {
    const { uri, session } = await open(
      HEAD +
        "      a: { algorithm: fw/Not }\n    resources:\n      r: { type: fw/int }\n" +
        "taps:\n  - { resource: r, period: 1s, publish: true }\n",
    );
    await paletteReady(session);
    await openDetails(session); // nothing is selected: the graph's
    await typed(session, setting("graph/cores"), "8");
    await says(uri, "cores", 8);
    await takenOut(session, "graph/cores");
    await says(uri, "cores", undefined);
    assert.equal(await session.probe({ action: "value", selector: "#graph-distro" }), "humble");
    await replaceAll(
      await vscode.workspace.openTextDocument(uri),
      (await textOf(uri)).replace("ros_distro: humble", "ros_distro: noetic"),
    );
    await until(
      "one that fw does not know",
      () => session.probe({ action: "text", selector: "#graph-distro option:checked" }),
      (t) => t === "noetic (not known)",
    );
    await chosen(session, "#graph-distro", "humble");
    await says(uri, "ros_distro", "humble");

    await session.probe({ action: "click", selector: node("r") });
    await typed(session, setting("tap/r/period"), "5");
    await says(uri, "taps", [{ resource: "r", period: "5s", publish: true }]);
    assert.equal(await count(session, '[data-setting-default="tap/r/period"]'), 0, "a resource's tap needs one");

    // What it holds: one of the types that a block uses
    let offered: string[] = [];
    session.pick = async (_title, choices) => {
      offered = choices.map((c) => c.label);
      return choices[0]?.value;
    };
    await pressed(session, '[data-resource-option="type"]');
    await until("the types", () => offered.length > 0 && !offered.includes("fw/File"));
    await says(uri, "boxes/main/resources/r/type", offered[0]);
  });

  test("a config:// node's details are the form of its file: every kind of field, a refusal, and out of the file", async () => {
    const field = (key: string, type: string, more: object = {}) => ({
      ...{ key, group: "", type, default: null, min: null, max: null, desc: "", unit: "" },
      ...more,
    });
    const gains = "form_pkg::Gains";
    const given = installPackage(
      extraPrefix,
      "form_pkg",
      [
        manifestBlock("form_block", "algorithm", {
          inputs: [{ name: "gains", type: gains, trigger: "latest", params: gains }],
        }),
      ],
      [
        {
          type: gains,
          hardware: false,
          groups: [
            { name: "", persist: "ask" },
            { name: "filter", persist: "ask" },
          ],
          fields: [
            field("kp", "float64", { default: "0.5", min: 0, max: 10, desc: "how hard it pulls" }),
            field("steps", "int32"),
            field("name", "string", { default: '"base"' }),
            field("limits", "float64[2]", { default: "[0, 1]" }),
            field("on", "bool", { default: "true", group: "filter" }),
          ],
        },
      ],
    );
    const file = path.join(root, "config", "form.yaml");
    fs.rmSync(file, { force: true });
    try {
      const { session } = await open(
        HEAD + "      n: { algorithm: form_block }\nedges:\n  - config://form.yaml -> n.gains\n",
      );
      const at = (key: string) => `[data-config="/${key}"]`;
      const said = (want: object) =>
        until(
          `the file says ${JSON.stringify(want)}`,
          () => (fs.existsSync(file) ? (parseYaml(fs.readFileSync(file, "utf8")) as unknown) : null),
          (v) => isDeepStrictEqual(v, want),
        );
      await nodesReady(session, 2);
      await session.probe({ action: "click", selector: node("config://form.yaml") });
      await openDetails(session);
      await until(
        "its fields",
        () => session.probe({ action: "attrs", selector: "[data-config]", name: "data-config" }),
        (keys) => isDeepStrictEqual(keys, ["/kp", "/steps", "/name", "/limits", "/on"]),
      );
      assert.equal(await session.probe({ action: "value", selector: at("kp") }), "0.5", "its DEFAULT");
      assert.match(
        String(await session.probe({ action: "text", selector: '[data-config-problem="/steps"]' })),
        /given/,
      );

      // There is no such file yet: the first value makes it
      await typed(session, at("steps"), "4");
      await said({ steps: 4 });
      await until(
        "no problem left",
        () => count(session, "[data-config-problem]"),
        (n) => n === 0,
      );
      // Written by someone else, with a comment: seen at once, and the comment stays
      fs.writeFileSync(file, "steps: 4   # of the plan\nkp: 20\nold: 1\n");
      await until(
        "what fw refuses",
        () => session.probe({ action: "text", selector: '[data-config-problem="/kp"]' }),
        (t) => /0 to 10/.test(String(t)),
      );
      assert.match(
        String(await session.probe({ action: "text", selector: "[data-config-unknown]" })),
        /^The file has old, /,
      );
      await typed(session, at("kp"), "11"); // outside its RANGE: the field goes back
      await until(
        "what the file has",
        () => session.probe({ action: "value", selector: at("kp") }),
        (v) => v === "20",
      );
      await settled();
      assert.match(fs.readFileSync(file, "utf8"), /kp: 20/);
      await typed(session, at("kp"), "2.5", "blur");
      await said({ steps: 4, kp: 2.5, old: 1 });
      await typed(session, at("name"), "no");
      await typed(session, at("limits"), "[3, 4]");
      await chosen(session, at("on"), "false");
      await said({ steps: 4, kp: 2.5, old: 1, name: "no", limits: [3, 4], on: false });
      assert.match(fs.readFileSync(file, "utf8"), /^steps: 4 {3}# of the plan$/m);
      // The DEFAULT, chosen or by its button, is not written
      await chosen(session, at("on"), "true");
      for (const key of ["kp", "name", "limits"]) await pressed(session, `[data-config-default="/${key}"]`);
      await said({ steps: 4, old: 1 });
      assert.equal(await count(session, "[data-config-default]"), 0, "steps has none");
      await pressed(session, '[data-config-unknown="/old"] button');
      await said({ steps: 4 });
      await until(
        "nothing more that is no field",
        () => count(session, "[data-config-unknown]"),
        (n) => n === 0,
      );

      // Open in VS Code with changes that are not saved: it changes there, and they stay the user's to save
      const doc = await vscode.workspace.openTextDocument(vscode.Uri.file(file));
      await replaceAll(doc, "steps: 5\n");
      await until(
        "the text as it is there",
        () => session.probe({ action: "value", selector: at("steps") }),
        (v) => v === "5",
      );
      await typed(session, at("kp"), "3");
      await until(
        "in the open file",
        () => parseYaml(doc.getText()) as unknown,
        (v) => isDeepStrictEqual(v, { steps: 5, kp: 3 }),
      );
      assert.ok(doc.isDirty && !fs.readFileSync(file, "utf8").includes("steps: 5"));
      await doc.save();
      await typed(session, at("kp"), "4");
      await said({ steps: 5, kp: 4 });
    } finally {
      given.remove();
      fs.rmSync(file, { force: true });
    }
  });

  test("a group, the robot and a sub-graph's port are renamed where they are", async () => {
    const { uri, session } = await open(
      LOOP.replace("boxes:\n", "robots: { rover: { kind: rover } }\nboxes:\n") +
        "groups:\n  loop: { period: 2ms, blocks: [e, a] }\n",
    );
    await paletteReady(session);
    const rename = async (name: string, field: string, to: string, group?: string) => {
      await session.probe({ action: "dblclick", selector: name }, group);
      await until(
        "its field",
        () => session.probe({ action: "count", selector: field }, group) as Promise<number>,
        (n) => n === 1,
      );
      await session.probe({ action: "type", selector: field, text: to, end: "Enter" }, group);
    };
    const world = ".react-flow__node-world";
    await rename(`${world} .block-name`, `${world} .name-input`, "turtle");
    await says(uri, "robots", { turtle: { kind: "rover" } });

    // On its folded node, where it stays
    await intoView(session, "loop:loop");
    await session.probe({ action: "dragBy", from: loop, dx: 40, dy: 60 });
    await until("its place is kept", () => fs.existsSync(layoutOf(uri)));
    const spot = JSON.parse(fs.readFileSync(layoutOf(uri), "utf8")).nodes["loop:loop"];
    await openTab(session); // its tab stays open, as the new name's
    await rename(`${loop} .block-name`, `${loop} .name-input`, "drive");
    await says(uri, "groups", { drive: { period: "2ms", blocks: ["e", "a"] } });
    await until(
      "its place, by its new name",
      () => JSON.parse(fs.readFileSync(layoutOf(uri), "utf8")).nodes["loop:drive"],
      (at) => isDeepStrictEqual(at, spot),
    );
    await until(
      "its tab shows it",
      () => session.probe({ action: "count", selector: node("e") }, "drive") as Promise<number>,
      (n) => n === 1,
    );
    // In its tab, on its frame
    await rename(".group-frame .group-name", ".group-frame .name-input", "wheels", "drive");
    await says(uri, "groups", { wheels: { period: "2ms", blocks: ["e", "a"] } });
    await until(
      "its tab again",
      () => session.probe({ action: "count", selector: node("a") }, "wheels") as Promise<number>,
      (n) => n === 1,
    );
  });

  test("a sub-graph file: its description, a device's port as a sim port, and a port renamed in place", async () => {
    const dir = path.join(root, "graphs", "subgraphs");
    fs.mkdirSync(dir, { recursive: true });
    const file = path.join(dir, `s${++counter}.subgraph.yaml`);
    const user = path.join(root, "graphs", `u${counter}.graph.yaml`);
    fs.writeFileSync(file, "version: 1\nblocks:\n  e: { device: Encoder }\n");
    fs.writeFileSync(
      user,
      `${HEAD}      left: { subgraph: subgraphs/${path.basename(file)} }\n      n: { algorithm: Arm }\n` +
        "edges:\n  - left.angle -> n.joint\n",
    );
    const uri = vscode.Uri.file(file);
    try {
      await vscode.commands.executeCommand("vscode.openWith", uri, "fw.graph");
      const api = await editorApi();
      const session = (await until("the session", () => api.session(uri)))!;
      await paletteReady(session);
      await openDetails(session);
      await typed(session, "#subgraph-description", "Two wheels\nand their encoder", "blur");
      await says(uri, "description", "Two wheels\nand their encoder");
      assert.equal(await count(session, ".box-threads"), 0, "its box is that of the graph that places it");

      let as = "data";
      session.pick = async (_title, choices) => choices.find((c) => c.value === as)?.value;
      session.ask = async (_prompt, _hint, _problem, value) => value;
      await session.exposePort("e", "angle", "out");
      await says(uri, "ports", { outputs: { angle: { from: "e.angle" } } });
      as = "sim";
      session.ask = async () => "wheel";
      await session.exposePort("e", "angle", "out");
      await says(uri, "ports", { outputs: { angle: { from: "e.angle" } }, sim: { wheel: { bind: "e.angle" } } });

      const port = node("port://angle");
      await until(
        "its port",
        () => count(session, `${port} .port-name`),
        (n) => n === 1,
      );
      let told = "";
      session.tell = (m) => void (told = m);
      await session.probe({ action: "dblclick", selector: `${port} .port-name` });
      await typed(session, `${port} .name-input`, "turn");
      await says(uri, "ports", { outputs: { turn: { from: "e.angle" } }, sim: { wheel: { bind: "e.angle" } } });
      await until(
        "who still names it",
        () => told,
        (t) => t.includes(`${path.basename(user)} still names the port angle`),
      );
    } finally {
      for (const f of [file, user, layoutOf(uri)]) fs.rmSync(f, { force: true });
    }
  });

  test("a new box, its new name, and deleting it with all that is in it", async () => {
    const { uri, session } = await open(TWO_BOXES);
    await until(
      "the frames",
      () => count(session, ".box-frame"),
      (n) => n === 2,
    );
    session.ask = async () => "plan";
    await session.probe({ action: "click", selector: "#new-box" });
    await editedTo(uri, (t) => t.includes("  plan:\n    blocks: {}\n"));
    await until(
      "its frame",
      () => count(session, frame("plan")),
      (n) => n === 1,
    );
    assert.equal(await count(session, `${frame("plan")} .box-empty`), 1);

    await session.probe({ action: "dblclick", selector: `${frame("plan")} .box-name` });
    await until(
      "the field",
      () => count(session, `${frame("plan")} .name-input`),
      (n) => n === 1,
    );
    await session.probe({ action: "type", selector: `${frame("plan")} .name-input`, text: "planning", end: "Enter" });
    await editedTo(uri, (t) => t.includes("  planning:\n    blocks: {}\n"));

    await session.probe({ action: "click", selector: `${frame("q")} .box-threads` });
    await until(
      "selected",
      () => count(session, `.react-flow__node-box.selected ${frame("q")}`),
      (n) => n === 1,
    );
    await session.probe({ action: "key", key: "Delete" });
    await editedTo(uri, (t) => !t.includes("  q:"));
    const after = await textOf(uri);
    assert.ok(!after.includes("c:") && !after.includes("d:") && !after.includes("b.out -> c.a"), after);
    assert.ok(after.includes("a.out -> b.a"), after);
    await until(
      "its frame goes",
      () => count(session, frame("q")),
      (n) => n === 0,
    );
  });

  test("what fw check says shows on the blocks and edges, in a list, and with the thread budget", async () => {
    const { session } = await open(CYCLE);
    await until(
      "the marks",
      () => count(session, ".block.mark-error"),
      (n) => n === 2,
    );
    await until(
      "the edges",
      () => count(session, ".react-flow__edge.mark-error"),
      (n) => n === 2,
    );
    assert.match(
      String(await session.probe({ action: "attr", selector: ".block.mark-error .badge", name: "title" })),
      /R1: cycle/,
    );
    await session.probe({ action: "hover", selector: ".react-flow__edge.mark-error" });
    await until(
      "the edge says why",
      () => session.probe({ action: "text", selector: "#edge-hint" }),
      (t) => /R1: cycle/.test(String(t)),
    );

    await until(
      "the button",
      () => session.probe({ action: "text", selector: "#problems-button" }),
      (t) => /1 error/.test(String(t)),
    );
    await session.probe({ action: "click", selector: "#problems-button" });
    await until(
      "the list",
      () => count(session, "#problems-list .problem-error"),
      (n) => n === 1,
    );
    // A long one is on more lines: on one, its row and what is lit of it end at the list's own width
    assert.equal(
      await session.probe({ action: "style", selector: "#problems-list .problem-error", property: "white-space" }),
      "normal",
    );
    // Why it is a problem and how to fix it, as fw explain has it: read without going to what it is about
    const why = '#problems-list [data-problem-why="R1"]';
    await session.probe({ action: "click", selector: `${why} summary` });
    assert.match(String(await session.probe({ action: "text", selector: why })), /Make one input on the cycle latest/);
    assert.equal(await count(session, ".react-flow__node.selected"), 0);
    await session.probe({ action: "click", selector: "#problems-list .problem-error" });
    await until(
      "selected",
      () => count(session, ".react-flow__node.selected"),
      (n) => n === 2,
    );
    await until(
      "its edges too",
      () => count(session, ".react-flow__edge.selected"),
      (n) => n === 2,
    );

    // A problem with one edge marks that edge only (fw/bool has no .msg form to cross boxes with), and the graph
    // still says how many threads it needs
    const fine = await open(TWO_BOXES);
    await until(
      "the budget",
      () => fine.session.probe({ action: "text", selector: "#budget" }),
      (t) => /\/ \d+ cores \(this machine\)/.test(String(t)),
    );
    await until(
      "a box's threads",
      () => fine.session.probe({ action: "text", selector: `${frame("p")} .box-threads` }),
      (t) => /^\d+ threads?$/.test(String(t)),
    );
    await until(
      "the edge",
      () => count(fine.session, ".react-flow__edge.mark-error"),
      (c) => c === 1,
    );
    assert.equal(await count(fine.session, ".block.mark-error"), 0);
    const declared = await open(TWO_BOXES.replace("ros_distro: humble\n", "ros_distro: humble\ncores: 1\n"));
    await until(
      "over",
      () => count(declared.session, "#budget.budget-over"),
      (n) => n === 1,
    );
  });

  test("a port with a problem is marked; a block selected shows its handlers", async () => {
    const { session } = await open(TWO_BOXES);
    await paletteReady(session);
    await until(
      "the unconnected port",
      () => count(session, '[data-port="a.a"].mark-warning'),
      (n) => n === 1,
    );
    assert.match(
      String(await session.probe({ action: "attr", selector: '[data-port="a.a"]', name: "title" })),
      /not connected/,
    );
    const bar = () => session.probe({ action: "text", selector: "#details-toggle .details-toggle-name" });
    assert.equal(await bar(), "Graph", "nothing selected");
    await until(
      "measured",
      () => session.probe({ action: "rect", selector: node("a") }) as Promise<Rect>,
      (r) => r.width > 0,
    );
    assert.ok(await session.probe({ action: "dragBy", from: node("a"), dx: 40, dy: 60 }));
    await settled();
    assert.equal(await count(session, ".react-flow__node.selected"), 0, "a drag selects nothing");
    assert.equal(await bar(), "Graph", "a drag opens no details");
    await session.probe({ action: "click", selector: node("a") });
    await openDetails(session);
    await until(
      "the details",
      () => session.probe({ action: "text", selector: "#details" }),
      (t) => /on_a/.test(String(t)) && /EMITS out/.test(String(t)),
    );
    const driver = await open(HEAD + "      t: { driver: ticker }\n");
    await paletteReady(driver.session);
    await until(
      "the node",
      () => count(driver.session, node("t")),
      (n) => n === 1,
    );
    // A double-click opens the source: its first click selects, and opens no details
    await driver.session.probe({ action: "click", selector: node("t") });
    await openDetails(driver.session); // opened: they stay open for what is selected next
    await driver.session.probe({ action: "dblclick", selector: node("t") });
    await new Promise((r) => setTimeout(r, 600));
    assert.equal(await count(driver.session, ".react-flow__node.selected"), 1);
    assert.equal(await count(driver.session, "#details-toggle"), 0, "a double-click opens no details");
    await driver.session.probe({ action: "click", selector: node("t") });
    await until(
      "a driver has none",
      () => driver.session.probe({ action: "text", selector: "#details" }),
      (t) => /A driver/.test(String(t)),
    );
    // Two quick presses the system does not count as one double-click are two clicks: the details show
    await driver.session.probe({ action: "click", selector: ".react-flow__pane" });
    await until(
      "no details",
      () => count(driver.session, "#details"),
      (n) => n === 0,
    );
    await driver.session.probe({ action: "click", selector: node("t") });
    await driver.session.probe({ action: "click", selector: node("t") });
    await until(
      "the details",
      () => count(driver.session, "#details"),
      (n) => n === 1,
    );
  });

  test("a file with no box gets one called main", async () => {
    const { uri, session } = await open("version: 1\nros_distro: humble\n");
    await paletteReady(session);
    await session.probe({ action: "paletteDrop", item: '.palette-item[data-item="fw/Not"]', dx: 300, dy: 200 });
    await editedTo(
      uri,
      (t) => t === "version: 1\nros_distro: humble\nboxes:\n  main:\n    blocks:\n      not_1: { algorithm: fw/Not }\n",
    );
  });

  test("ports come from the manifest, with their types; what it lacks is marked", async () => {
    const { session } = await open(
      HEAD +
        `      g: { algorithm: fw/Gate }
      p: { algorithm: Planner }
      gone: { algorithm: not_built }
edges:
  - g.nope -> p.goal
  - p.path -> gone.x
`,
    );
    await nodesReady(session, 3);
    await until(
      "every port of Gate",
      () => count(session, `${node("g")} [data-port]`),
      (n) => n === 4,
    ); // in, when, out and nope
    assert.equal(await count(session, '[data-port="g.nope"].port-unknown'), 1);
    assert.equal(await count(session, '[data-port="p.reset"].port-serve'), 1);
    assert.equal(await count(session, '[data-port="p.plan"].port-call'), 1);
    assert.match(
      (await session.probe({ action: "attr", selector: '[data-port="p.path"]', name: "title" })) as string,
      /sample\/Path/,
    );
    assert.equal(await count(session, `${node("gone")} .block-missing`), 1);
    assert.equal(
      await count(session, '[data-port="gone.x"].port-unknown'),
      0,
      "a block not in the manifest has no list to compare with",
    );
    await until(
      "the edges",
      () => count(session, EDGE_LINES),
      (n) => n === 2,
    );
  });

  test("a wire writes an edge; types that differ are refused and say why", async () => {
    const { uri, session } = await open(
      HEAD +
        `      t: { driver: ticker }
      s: { algorithm: scale }
      n: { algorithm: fw/Not }
      g: { algorithm: fw/Gate }
edges: []
`,
    );
    await nodesReady(session, 4);
    await until(
      "the ports",
      () => count(session, handle("n.a")),
      (n) => n === 1,
    );
    await settled();
    await intoView(session, "t", "s", "n", "g");

    assert.ok(await session.probe({ action: "drag", from: handle("t.tick"), to: handle("s.x") }));
    await editedTo(uri, (t) => t.includes("edges:\n  - t.tick -> s.x\n"));
    await until(
      "the edge",
      () => count(session, EDGE_LINES),
      (n) => n === 1,
    );

    // fw/float64 into fw/bool
    const before = await textOf(uri);
    assert.ok(await session.probe({ action: "drag", from: handle("s.y"), to: handle("n.a") }));
    const hint = await until("the hint", () => session.probe({ action: "text", selector: "#wire-hint" }));
    assert.match(hint as string, /s\.y is fw\/float64, n\.a is fw\/bool/);
    await new Promise((r) => setTimeout(r, 300));
    assert.equal(await textOf(uri), before);

    // T takes anything
    assert.ok(await session.probe({ action: "drag", from: handle("s.y"), to: handle("g.in") }));
    await editedTo(uri, (t) => t.includes("  - s.y -> g.in\n"));

    // Backwards is the same wire
    assert.ok(await session.probe({ action: "drag", from: handle("g.when"), to: handle("n.out") }));
    await editedTo(uri, (t) => t.includes("  - n.out -> g.when\n"));
  });

  test("Delete takes the edge or the block out of the text, and undo brings it back to its place", async () => {
    const TEXT =
      HEAD +
      `      a: { algorithm: fw/Not }  # first
      b: { algorithm: fw/Not }
      c: { algorithm: fw/Not }
edges:
  - a.out -> [b.a, c.a]   # both
  - b.out -> c.b
taps:
  - { output: a.out, record: true }
  - { output: b.out, record: true }
`;
    const { uri, session } = await open(TEXT);
    await until(
      "the edges",
      () => count(session, EDGE_LINES),
      (n) => n === 3,
    );

    await session.probe({ action: "click", selector: '.react-flow__edge[data-id="a.out -> c.a"]' });
    await until(
      "selected",
      () => count(session, ".react-flow__edge.selected"),
      (n) => n === 1,
    );
    await session.probe({ action: "key", key: "Delete" });
    await editedTo(uri, (t) => t.includes("  - a.out -> [b.a]   # both\n"));
    await until(
      "the edge gone",
      () => count(session, EDGE_LINES),
      (n) => n === 2,
    );

    assert.ok(await session.probe({ action: "dragBy", from: node("a"), dx: 40, dy: 60 }));
    const movedTo = await until(
      "the layout file",
      () => fs.existsSync(layoutOf(uri)) && JSON.parse(fs.readFileSync(layoutOf(uri), "utf8")).nodes.a,
    );
    await session.probe({ action: "click", selector: node("a") });
    await until(
      "selected",
      () => count(session, ".react-flow__node.selected"),
      (n) => n === 1,
    );
    await session.probe({ action: "key", key: "Backspace" });
    await editedTo(uri, (t) => !t.includes("a: {"));
    const left = await textOf(uri);
    assert.ok(!left.includes("a.out"), left);
    assert.ok(
      left.includes("      b: { algorithm: fw/Not }\n") &&
        left.includes("  - b.out -> c.b\n") &&
        left.includes("  - { output: b.out, record: true }\n"),
    );
    await until(
      "the node gone",
      () => count(session, node("a")),
      (n) => n === 0,
    );

    if (await undoIfFocused()) {
      await until(
        "back",
        () => count(session, node("a")),
        (n) => n === 1,
      );
      await until(
        "in its place",
        () => place(session, "a"),
        (p) => p === `${movedTo.x},${movedTo.y}`,
      );
      if (await undoIfFocused("redo"))
        await until(
          "gone again",
          () => count(session, node("a")),
          (n) => n === 0,
        );
      else
        await session
          .probe({ action: "click", selector: node("a") })
          .then(() => session.probe({ action: "key", key: "Delete" }));
    }

    // Only saving takes a name out of the layout file
    await until(
      "gone",
      () => count(session, node("a")),
      (n) => n === 0,
    );
    assert.ok(JSON.parse(fs.readFileSync(layoutOf(uri), "utf8")).nodes.a);
    await (await vscode.workspace.openTextDocument(uri)).save();
    await until("pruned", () => JSON.parse(fs.readFileSync(layoutOf(uri), "utf8")).nodes.a === undefined);
  });

  test("renaming follows the edges and taps, keeps the place, and refuses what cannot be", async () => {
    const { uri, session } = await open(
      HEAD +
        `      a: { algorithm: fw/Not }
      aa: { algorithm: fw/Not }
edges:
  - a.out -> aa.a
  - config://a.yaml -> a.b
  - { from: aa.out, to: [a.a] }
taps:
  - { output: a.out, record: true }
`,
    );
    await nodesReady(session, 3);
    await until("the first place", () => place(session, "a"));
    assert.ok(await session.probe({ action: "dragBy", from: node("a"), dx: 50, dy: 70 }));
    const where = await until(
      "the layout file",
      () => fs.existsSync(layoutOf(uri)) && JSON.parse(fs.readFileSync(layoutOf(uri), "utf8")).nodes.a,
    );

    const rename = async (text: string) => {
      await session.probe({ action: "dblclick", selector: `${node("a")} .block-name` });
      await until(
        "the input",
        () => count(session, ".name-input"),
        (n) => n === 1,
      );
      await session.probe({ action: "type", selector: ".name-input", text, end: "Enter" });
    };
    await rename("aa");
    await until(
      "taken",
      () => session.probe({ action: "text", selector: "#edit-error" }),
      (t) => /'aa' is already/.test(String(t)),
    );
    await rename("1x");
    await until(
      "not a name",
      () => session.probe({ action: "text", selector: "#edit-error" }),
      (t) => /cannot be a name/.test(String(t)),
    );

    await session.probe({ action: "dblclick", selector: `${node("a")} .block-name` });
    await until(
      "the input",
      () => count(session, ".name-input"),
      (n) => n === 1,
    );
    await session.probe({ action: "type", selector: ".name-input", text: "ignored", end: "Escape" });
    await until(
      "the input gone",
      () => count(session, ".name-input"),
      (n) => n === 0,
    );
    assert.ok(!(await textOf(uri)).includes("ignored"));

    await rename("first");
    const text = await editedTo(uri, (t) => t.includes("first: {"));
    assert.ok(text.includes("  - first.out -> aa.a\n"));
    assert.ok(text.includes("  - config://a.yaml -> first.b\n"), "a URI is not the block");
    assert.ok(text.includes("  - { from: aa.out, to: [first.a] }\n"));
    assert.ok(text.includes("  - { output: first.out, record: true }\n"));
    assert.ok(text.includes("      aa: {"));
    await until(
      "the new node",
      () => count(session, node("first")),
      (n) => n === 1,
    );
    await until(
      "in its place",
      () => place(session, "first"),
      (p) => p === `${where.x},${where.y}`,
    );
    await until(
      "no banner",
      () => count(session, "#edit-error"),
      (n) => n === 0,
    );
  });

  test("a resource from the palette, wired to a block's resource port, passes the check", async () => {
    const { uri, session } = await open(
      HEAD + "      t: { driver: ticker }\n      c: { algorithm: tally }\nedges:\n  - t.tick -> c.x\n",
    );
    await paletteReady(session);
    await nodesReady(session, 2);
    await until(
      "the unconnected resource port",
      () => errorsOf(uri).filter((d) => d.message.includes("counts")),
      (d) => d.length > 0,
    );
    await session.probe({
      action: "paletteDropOn",
      item: '.palette-item[data-item="sample/Counts"]',
      on: frame("main"),
    });
    await editedTo(uri, (t) => t.includes("    resources:\n      counts_1: { type: sample/Counts }\n"));
    await until(
      "the node",
      () => count(session, `${node("counts_1")} .resource`),
      (n) => n === 1,
    );
    await intoView(session, "counts_1", "c");
    assert.ok(
      await session.probe({
        action: "drag",
        from: `${node("counts_1")} .block-head .react-flow__handle`,
        to: handle("c.counts"),
      }),
    );
    await editedTo(uri, (t) => t.includes("  - counts_1 -> c.counts\n"));
    await until(
      "the edge",
      () => count(session, EDGE_LINES),
      (n) => n === 2,
    );
    await until(
      "the check is happy",
      () => errorsOf(uri),
      (d) => d.length === 0,
    );
  });

  test("a resource of the wrong type is refused, and its version is a port", async () => {
    const { uri, session } = await open(`version: 1
ros_distro: humble
boxes:
  main:
    resources:
      other: { type: sample/Path }
      counts: { type: sample/Counts }
    blocks:
      c: { algorithm: tally }
      g: { algorithm: fw/Gate }
edges:
  - counts -> c.counts
  - counts.version -> g.in
`);
    await nodesReady(session, 4);
    await until(
      "the edges",
      () => count(session, EDGE_LINES),
      (n) => n === 2,
    );
    const before = await textOf(uri);
    assert.ok(
      await session.probe({
        action: "drag",
        from: `${node("other")} .block-head .react-flow__handle`,
        to: handle("c.counts"),
      }),
    );
    await until(
      "the hint",
      () => session.probe({ action: "text", selector: "#wire-hint" }),
      (t) => /sample\/Path/.test(String(t)),
    );
    assert.equal(await textOf(uri), before);
    await session.probe({ action: "click", selector: node("counts") });
    await until(
      "selected",
      () => count(session, ".react-flow__node.selected"),
      (n) => n === 1,
    );
    await session.probe({ action: "key", key: "Delete" });
    const text = await editedTo(uri, (t) => !t.includes("counts:"));
    assert.ok(!text.includes("counts ->") && !text.includes("counts.version"), text);
    assert.ok(text.includes("      other: { type: sample/Path }\n"));
  });

  test("a file resource asks where the file is", async () => {
    const { uri, session } = await open(GOOD);
    await paletteReady(session);
    session.ask = async () => "data://maps/site.db";
    session.addFromPalette({ group: "x", section: "resource", key: "resource", name: "fw/File" }, "main", 10, 20);
    const text = await editedTo(uri, (t) => t.includes("file_1"));
    assert.ok(text.includes('      file_1: { plugin: "data://maps/site.db" }\n'), text);
  });

  // What is offered fits the port, as fw check has it: a config file for parameters, a plugin's file for its type, state://
  // and out:// for what has a .msg form; for the rest, why no URI goes there
  test("a port's context menu connects a URI of its type, which then has its node", async () => {
    const io = (name: string, type: string) => ({ name, type, trigger: "latest" });
    const installed = installPackage(
      extraPrefix,
      "uri_pkg",
      [
        manifestBlock("plan", "algorithm", {
          inputs: [
            io("pose", "uri_pkg/Pose"),
            io("gains", "uri_pkg::Gains"),
            io("gains2", "uri_pkg::Gains"),
            io("table", "uri_pkg/Table"),
            io("hw", "uri_pkg::Wheels"),
            io("on", "fw/bool"),
          ].map((p) => (p.type.includes("::") ? { ...p, params: p.type } : p)),
          outputs: [
            { name: "out", type: "uri_pkg/Pose" },
            { name: "tuned", type: "uri_pkg::Gains" },
            { name: "row", type: "uri_pkg/Rows" },
            { name: "done", type: "fw/bool" },
          ],
        }),
        manifestBlock("tables", "fs_plugin", {
          prefix: "csv",
          inputs: [io("row", "uri_pkg/Rows")],
          outputs: [io("rows", "uri_pkg/Rows"), io("table", "uri_pkg/Table")],
        }),
      ],
      [
        { type: "uri_pkg::Gains", hardware: false, groups: [], fields: [] },
        { type: "uri_pkg::Wheels", hardware: true, groups: [], fields: [] },
      ],
      [
        { name: "uri_pkg/Pose", wire: "geometry_msgs/msg/Pose", stamped: false, enum: null },
        { name: "uri_pkg/Table", wire: null, stamped: false, enum: null },
        { name: "fw/bool", wire: null, stamped: false, enum: null },
      ],
    );
    const files = ["config/gains.yaml", "config/notes.txt", "state/last", "csv/a/log.csv"];
    for (const f of files) {
      fs.mkdirSync(path.dirname(path.join(root, f)), { recursive: true });
      fs.writeFileSync(path.join(root, f), "");
    }
    const inPackage = path.join(extraPrefix, "share", "uri_pkg", "csv");
    fs.mkdirSync(inPackage, { recursive: true });
    fs.writeFileSync(path.join(inPackage, "given.csv"), "");
    try {
      const { uri, session } = await open(HEAD + "      n: { algorithm: plan }\nedges: []\n");
      await nodesReady(session, 1);
      assert.deepEqual(
        JSON.parse(
          (await session.probe({
            action: "attr",
            selector: '[data-port="n.pose"]',
            name: "data-vscode-context",
          })) as string,
        ),
        {
          webviewSection: "port",
          node: "n",
          port: "pose",
          side: "in",
          type: "uri_pkg/Pose",
          preventDefaultContextMenuItems: true,
        },
      );
      type Offer = { uris: string[]; files: string[]; fresh: string[] };
      let offered: Offer[] = [];
      const answers = (pick: (o: Offer) => string | undefined) => {
        offered = [];
        session.pickUri = async (_title, uris, files, fresh) => {
          const o = { uris, files, fresh: fresh.map((s) => s.prefix) };
          offered.push(o);
          return pick(o);
        };
      };
      const connect = (port: string, side: "in" | "out") =>
        vscode.commands.executeCommand("fw.connectUri", { node: "n", port, side });
      const notTyped = async () => {
        throw new Error("a URI that is there is not typed again");
      };

      // Parameters: config/'s .yaml files, and a new one
      session.ask = notTyped;
      answers((o) => o.files.find((f) => f === "config://gains.yaml"));
      await connect("gains", "in");
      await editedTo(uri, (t) => t.includes("  - config://gains.yaml -> n.gains\n"));
      assert.ok(offered[0]!.files.every((f) => f.startsWith("config://") && f.endsWith(".yaml")));
      assert.deepEqual([offered[0]!.uris, offered[0]!.fresh], [[], ["config://"]]);
      await until(
        "the URI node",
        () => count(session, ".uri"),
        (n) => n === 1,
      );
      // What the graph has comes first, and once: a second line from the one node
      answers((o) => o.uris[0]);
      await connect("gains2", "in");
      await editedTo(uri, (t) => t.includes("  - config://gains.yaml -> n.gains2\n"));
      assert.deepEqual(offered[0]!.uris, ["config://gains.yaml"]);
      assert.ok(!offered[0]!.files.includes("config://gains.yaml"));
      assert.equal(await count(session, ".uri"), 1);

      // A plugin's type: the files of its folder in the project, with the output that gives the type. The package's own are
      // read by its sub-graphs alone
      answers((o) => o.files[0]);
      await connect("table", "in");
      await editedTo(uri, (t) => t.includes("csv://a/log.csv:table -> n.table"));
      assert.deepEqual(offered, [{ uris: [], files: ["csv://a/log.csv:table"], fresh: ["csv://"] }]);

      // A .msg form: state:// goes both ways, out:// only out; a new one starts as the scheme chosen
      const asked: unknown[][] = [];
      session.ask = async (...args) => (asked.push(args), "out://logs/n.mcap");
      answers(() => "out://");
      await connect("out", "out");
      await editedTo(uri, (t) => t.includes("  - n.out -> out://logs/n.mcap\n"));
      assert.deepEqual(offered, [{ uris: [], files: [], fresh: ["out://", "state://"] }]);
      assert.equal(asked[0]![3], "out://", "the field starts with it");
      assert.match(String((asked[0]![2] as (v: string) => string | null)("out://")), /name after out:/);
      session.ask = async () => "state://kept";
      answers(() => "state://");
      await connect("out", "out");
      await editedTo(uri, (t) => t.includes("state://kept"));
      session.ask = async () => "not a uri";
      answers(() => "state://");
      await connect("pose", "in");
      await until(
        "refused",
        () => session.probe({ action: "text", selector: "#edit-error" }),
        (t) => /not a URI/.test(String(t)),
      );
      assert.deepEqual(offered, [{ uris: ["state://kept"], files: ["state://last"], fresh: ["state://"] }]);

      // What a plugin writes: its prefix alone, so nothing is chosen and the name is typed
      answers(() => assert.fail("nothing to choose"));
      session.ask = async (...args) => (asked.push(args), "csv://b.csv");
      await connect("row", "out");
      await editedTo(uri, (t) => t.includes("  - n.row -> csv://b.csv\n"));
      assert.equal(asked.at(-1)![3], "csv://");

      // Proposed parameters: the config files the graph reads
      session.ask = notTyped;
      answers((o) => o.uris[0]);
      await connect("tuned", "out");
      await editedTo(uri, (t) => t.includes("n.tuned -> config://gains.yaml"));

      // Nothing a file could give: said, with what does
      answers(() => assert.fail("nothing to choose"));
      for (const [port, side, why] of [
        ["on", "in", /No URI goes to n\.on: no file gives a fw\/bool/],
        ["done", "out", /No URI goes to n\.done: .*fw\/bool has none/],
        ["hw", "in", /No URI goes to n\.hw: .*Add robot…/],
      ] as const) {
        await connect(port, side);
        await until(
          `why none goes to ${port}`,
          () => session.probe({ action: "text", selector: "#edit-error" }),
          (t) => why.test(String(t)),
        );
      }
    } finally {
      installed.remove();
      for (const f of files) fs.rmSync(path.join(root, f), { force: true });
    }
  });

  test("Replace lists what fits first and what does not with its reason, and changes only the block's type", async () => {
    const { uri, session } = await open(
      HEAD + "      t: { driver: ticker }  # keep me\n      s: { algorithm: scale }\nedges:\n  - t.tick -> s.x\n",
    );
    await nodesReady(session, 2);
    assert.deepEqual(
      JSON.parse((await session.probe({ action: "attr", selector: ".block", name: "data-vscode-context" })) as string),
      {
        webviewSection: "block",
        node: "t",
        missing: false,
        editable: true,
        ros: false,
        nodes: ["t"],
        plays: false,
        subgraphView: false,
        preventDefaultContextMenuItems: true,
      },
    );
    await until(
      "the manifest's ports",
      () => count(session, '[data-port="s.gain"]'),
      (n) => n === 1,
    );
    let offered: ReplaceCandidate[] = [];
    let title = "";
    session.pickBlock = async (t, candidates) => {
      title = t;
      offered = candidates;
      return undefined; // Escape
    };
    const before = (await vscode.workspace.openTextDocument(uri)).getText();
    await vscode.commands.executeCommand("fw.replaceBlock", { node: "s" });
    assert.equal(title, "Replace s");
    assert.equal(
      offered.find((c) => c.name === "scale"),
      undefined,
      "not itself",
    );
    assert.match(offered.find((c) => c.name === "ticker")!.why!, /no input 'x'/);
    assert.equal(offered.find((c) => c.name === "tally")!.why, null, "tally takes the same x");
    assert.equal(
      offered.some((c) => c.name === "sample/Counts"),
      false,
      "resource types are not blocks",
    );
    assert.equal((await vscode.workspace.openTextDocument(uri)).getText(), before, "Escape changes nothing");

    session.pickBlock = async (_, candidates) => candidates.find((c) => c.name === "tally");
    await vscode.commands.executeCommand("fw.replaceBlock", { node: "s" });
    const after = await editedTo(uri, (t) => t.includes("      s: { algorithm: tally }\n"));
    assert.ok(after.includes("      t: { driver: ticker }  # keep me\n") && after.includes("  - t.tick -> s.x\n"));

    // One that does not fit changes nothing, whatever hands it over
    session.pickBlock = async (_, candidates) => candidates.find((c) => c.name === "ticker");
    await vscode.commands.executeCommand("fw.replaceBlock", { node: "s" });
    assert.ok((await vscode.workspace.openTextDocument(uri)).getText().includes("algorithm: tally"));
  });

  test("the real list stays open on a row that does not fit, and takes one that does", async () => {
    const { uri, session } = await open(
      HEAD + "      t: { driver: ticker }\n      s: { algorithm: scale }\nedges:\n  - t.tick -> s.x\n",
    );
    await nodesReady(session, 2);
    await until(
      "the manifest's ports",
      () => count(session, '[data-port="s.gain"]'),
      (n) => n === 1,
    );
    let finished = false;
    const replacing = session.replaceNode("s").then(() => {
      finished = true;
    });
    await new Promise((r) => setTimeout(r, 500));
    await vscode.commands.executeCommand("workbench.action.quickOpenSelectPrevious"); // wraps to the last: one that does not fit
    await new Promise((r) => setTimeout(r, 200));
    await vscode.commands.executeCommand("workbench.action.acceptSelectedQuickOpenItem");
    await new Promise((r) => setTimeout(r, 500));
    assert.equal(finished, false, "still open");
    assert.ok((await vscode.workspace.openTextDocument(uri)).getText().includes("algorithm: scale"));
    await vscode.commands.executeCommand("workbench.action.quickOpenSelectNext"); // wraps to the first: one that fits
    await new Promise((r) => setTimeout(r, 200));
    await vscode.commands.executeCommand("workbench.action.acceptSelectedQuickOpenItem");
    await until("the list closes", () => finished);
    await replacing;
    assert.ok(!(await vscode.workspace.openTextDocument(uri)).getText().includes("algorithm: scale"));
  });

  test("New block's list has every kind fw writes, each said in a few words, and gives the one chosen", async () => {
    const { session } = await open(GOOD);
    await nodesReady(session, 2);
    await paletteReady(session);
    const rows = (await session.kindRows(["from the world"])).filter(
      (r) => r.kind !== vscode.QuickPickItemKind.Separator,
    );
    const schema = JSON.parse(
      execFileSync(path.join(process.env.FW_BIN_DIR!, "fw"), ["spec", "schema", "--json"], { encoding: "utf8" }),
    );
    const kinds: string[] = schema.$defs.spec.properties.kind.enum;
    assert.deepEqual(
      rows.map((r) => r.label).sort(),
      [...kinds.filter((k) => !k.startsWith("bt_")), "tree", "from the world"].sort(),
    );
    assert.deepEqual(
      rows.filter((r) => !r.description).map((r) => r.label),
      [],
    );
    // In VS Code's own list the headings are passed over
    const labels = rows.map((r) => r.label);
    const chosen = session.pickKind();
    await new Promise((r) => setTimeout(r, 500));
    for (let i = 0; i < labels.indexOf("ros_input"); i++) {
      await vscode.commands.executeCommand("workbench.action.quickOpenSelectNext");
      await new Promise((r) => setTimeout(r, 50));
    }
    await vscode.commands.executeCommand("workbench.action.acceptSelectedQuickOpenItem");
    assert.equal(await chosen, "ros_input");
  });

  test("Export writes the launch file next to the graph, asks before saving, and says why when it cannot", async () => {
    const { uri, session } = await open(GOOD);
    const launch = uri.fsPath.replace(/\.graph\.yaml$/, ".launch.py");
    const told: string[] = [];
    session.tell = (m) => told.push(m);
    await nodesReady(session, 2);
    await vscode.commands.executeCommand("fw.exportLaunch");
    await until(
      "the message",
      () => told.length,
      (n) => n === 1,
    );
    assert.match(told[0]!, /^fw launch: wrote /);
    assert.match(fs.readFileSync(launch, "utf8"), /fw_container/);
    fs.rmSync(launch);

    const doc = await vscode.workspace.openTextDocument(uri);
    await replaceAll(doc, GOOD + "# changed\n");
    let asked = "";
    session.confirmSave = async (action) => {
      asked = action ?? "";
      return false;
    };
    await vscode.commands.executeCommand("fw.exportLaunch");
    assert.equal(asked, "Save and export");
    assert.equal(fs.existsSync(launch), false, "no means nothing is written");
    assert.equal(doc.isDirty, true);
    session.confirmSave = async () => true;
    await vscode.commands.executeCommand("fw.exportLaunch");
    await until(
      "the second message",
      () => told.length,
      (n) => n === 2,
    );
    assert.equal(doc.isDirty, false);
    assert.ok(fs.existsSync(launch));
    fs.rmSync(launch);

    await replaceAll(doc, CYCLE);
    await doc.save();
    await vscode.commands.executeCommand("fw.exportLaunch");
    await until(
      "why",
      () => session.probe({ action: "text", selector: "#edit-error" }),
      (t) => /The launch file was not written: .*cycle/i.test(String(t)),
    );
    assert.equal(fs.existsSync(launch), false);
    assert.equal(told.length, 2);
  });

  test("New block of the kind parameters or type writes a header by questions, and the next block can choose it", async () => {
    const { session } = await open(GOOD);
    const api = await editorApi();
    await nodesReady(session, 2);
    const opened: string[] = [];
    session.openFile = async (f) => {
      opened.push(f);
      return undefined as never;
    };
    const told: string[] = [];
    session.tell = (m) => void told.push(m);
    session.confirmBuild = async () => {
      throw new Error("a header is not built");
    };
    const xml = path.join(root, "package.xml");
    const xmlBefore = fs.readFileSync(xml, "utf8");
    fs.writeFileSync(xml, "<package><name>fresh_pkg</name></package>\n");
    const params = path.join(root, "params", "filter_params.hpp"),
      type = path.join(root, "types", "goal.hpp");
    const openSpecFromCanvas = async (kind: string) => {
      const prev = api.specEditor!.lastSession;
      session.pickKind = async () => kind;
      assert.equal(await session.probe({ action: "click", selector: "#new-block" }), true);
      const sp = (await until(
        "spec editor opened",
        () => api.specEditor!.lastSession,
        (s) => s !== null && s !== prev,
      ))!;
      await until("spec editor ready", () => sp.isReady);
      await until(
        "name input ready",
        () => sp.probe({ action: "count", selector: '[data-testid="name-input"]' }),
        (n) => n === 1,
      );
      return sp;
    };
    const waitCreateReady = async (sp: NonNullable<typeof api.specEditor>["lastSession"], needle: string) => {
      await until(
        `preview has ${needle}`,
        async () => ({
          preview: await sp!.probe({ action: "text", selector: '[data-testid="preview-code"]' }),
          disabled: await sp!.probe({ action: "disabled", selector: '[data-testid="btn-create"]' }),
        }),
        (s) => typeof s.preview === "string" && s.preview.includes(needle) && s.disabled === false,
      );
    };
    try {
      // 1) params -> opens Type Editor
      const spParams = await openSpecFromCanvas("params");
      try {
        await spParams.probe({ action: "input", selector: '[data-testid="name-input"]', value: "FilterParams" });
        await spParams.probe({ action: "input", selector: '[data-testid="cell-fields-0-default"]', value: "0.5" });
        await waitCreateReady(spParams, "FW_PARAMS(fresh_pkg::FilterParams");
        await spParams.probe({ action: "click", selector: '[data-testid="btn-create"]' });
        await until(
          "the file opens",
          () => opened.length,
          (n) => n === 1,
        );
        assert.equal(fs.realpathSync(opened[0]!), fs.realpathSync(params));
        assert.match(
          fs.readFileSync(params, "utf8"),
          /struct FilterParams \{\n    double gain = 0\.5;\n\};[^]*FW_PARAMS\(fresh_pkg::FilterParams,\n          FIELD\(gain, DEFAULT\(0\.5\)\)\)/,
        );
        await until(
          "told",
          () => told.length,
          (n) => n === 1,
        );
        assert.match(told[0]!, /fresh_pkg::FilterParams is written/);
      } finally {
        spParams.panel.dispose();
      }

      // 2) type -> opens Type Editor
      const spType = await openSpecFromCanvas("type");
      try {
        await spType.probe({ action: "input", selector: '[data-testid="name-input"]', value: "Goal" });
        await waitCreateReady(spType, 'FW_REGISTER_TYPE(fresh_pkg::Goal, "fresh_pkg/Goal")');
        await spType.probe({ action: "click", selector: '[data-testid="btn-create"]' });
        await until(
          "the file opens",
          () => opened.length,
          (n) => n === 2,
        );
        assert.match(fs.readFileSync(type, "utf8"), /FW_REGISTER_TYPE\(fresh_pkg::Goal, "fresh_pkg\/Goal"\)/);
      } finally {
        spType.panel.dispose();
      }

      // Nothing is built, and both freshly created structs appear in Symbol Editor's type picker!
      const spAlg = await openSpecFromCanvas("algorithm");
      try {
        await spAlg.probe({ action: "click", selector: '[data-testid="add-input"]' });
        await until(
          "type select shown",
          () => spAlg.probe({ action: "count", selector: '[data-testid="prop-input-type-select"]' }),
          (n) => n === 1,
        );
        await spAlg.probe({ action: "click", selector: '[data-testid="prop-input-type-select"] .se-combo-trigger' });
        await until(
          "fresh types in searchable type picker",
          async () =>
            (await spAlg.probe({
              action: "attrs",
              selector: ".se-combo-menu .se-combo-opt",
              name: "data-value",
            })) as string[],
          (opts) => Array.isArray(opts) && opts.includes("fresh_pkg::FilterParams") && opts.includes("fresh_pkg/Goal"),
        );
      } finally {
        spAlg.panel.dispose();
      }

      // One there is stays as it is: Type Editor catches duplicate live via fw spec check and disables Create!
      const spDup = await openSpecFromCanvas("type");
      try {
        await spDup.probe({ action: "input", selector: '[data-testid="name-input"]', value: "Goal" });
        await spDup.probe({ action: "click", selector: '[data-testid="tab-problems"]' });
        await until(
          "duplicate Goal reported as error and Create disabled",
          async () => ({
            text: await spDup.probe({ action: "text", selector: '[data-testid="problems-list"]' }),
            disabled: await spDup.probe({ action: "disabled", selector: '[data-testid="btn-create"]' }),
          }),
          (s) => /there is a fresh_pkg\/Goal already/.test(String(s.text)) && s.disabled === true,
        );
      } finally {
        spDup.panel.dispose();
      }
    } finally {
      fs.writeFileSync(xml, xmlBefore);
      fs.rmSync(params, { force: true });
      fs.rmSync(type, { force: true });
    }
  });

  test("New block opens Symbol Editor, writes a file that builds, builds it when asked and places it", async () => {
    const { uri, session } = await open(GOOD);
    const api = await editorApi();
    await nodesReady(session, 2);
    await paletteReady(session);
    const opened: string[] = [];
    session.openFile = async (f) => {
      opened.push(f);
      return undefined as never;
    };
    const told: string[] = [];
    session.tell = (m) => void told.push(m);
    // Placed where the canvas's middle was; with the robot node below the box (every graph has one), the middle may be
    // outside it, and then the box is asked for
    session.pickBox = async () => "main";
    const offered: string[] = [];
    session.confirmBuild = async (m) => {
      offered.push(m);
      return "Build now";
    };
    const xml = path.join(root, "package.xml");
    const xmlBefore = fs.readFileSync(xml, "utf8");
    fs.writeFileSync(xml, "<package><name>fresh_pkg</name></package>\n");
    const built: string[][] = [];
    let buildFails = false;
    const blocks = [manifestBlock("my_filter", "algorithm")];
    session.build = async (project, workspace) => {
      built.push([project, workspace]);
      if (buildFails) return { kind: "ended", code: 2, signal: null, stdout: "", stderr: "Failed   <<< fresh_pkg" };
      installPackage(extraPrefix, "fresh_pkg", blocks);
      return { kind: "ended", code: 0, signal: null, stdout: "Summary: 1 package finished\n", stderr: "" };
    };
    const openBlockEditor = async (kind: string) => {
      const prev = api.specEditor!.lastSession;
      session.pickKind = async () => kind;
      assert.equal(await session.probe({ action: "click", selector: "#new-block" }), true);
      const sp = (await until(
        "symbol editor opened",
        () => api.specEditor!.lastSession,
        (s) => s !== null && s !== prev,
      ))!;
      await until("symbol editor ready", () => sp.isReady);
      await until(
        "name input ready",
        () => sp.probe({ action: "count", selector: '[data-testid="name-input"]' }),
        (n) => n === 1,
      );
      return sp;
    };
    const waitCreateReady = async (sp: NonNullable<typeof api.specEditor>["lastSession"], needle: string) => {
      await until(
        `preview has ${needle}`,
        async () => ({
          preview: await sp!.probe({ action: "text", selector: '[data-testid="preview-code"]' }),
          disabled: await sp!.probe({ action: "disabled", selector: '[data-testid="btn-create"]' }),
        }),
        (s) => typeof s.preview === "string" && s.preview.includes(needle) && s.disabled === false,
      );
    };
    try {
      // Create via Symbol Editor, build when asked, placed on the canvas!
      const sp1 = await openBlockEditor("algorithm");
      try {
        await sp1.probe({ action: "input", selector: '[data-testid="name-input"]', value: "my_filter" });
        await sp1.probe({ action: "click", selector: '[data-testid="add-input"]' });
        await sp1.probe({ action: "input", selector: '[data-testid="prop-input-name"]', value: "x" });
        await sp1.probe({ action: "select", selector: '[data-testid="prop-input-type-select"]', value: "fw/int32" });
        await sp1.probe({ action: "click", selector: '[data-testid="add-output"]' });
        await sp1.probe({ action: "input", selector: '[data-testid="prop-output-name"]', value: "y" });
        await sp1.probe({ action: "select", selector: '[data-testid="prop-output-type-select"]', value: "fw/float64" });
        await waitCreateReady(sp1, 'INPUTS(("x", std::int32_t, trigger))');
        await sp1.probe({ action: "click", selector: '[data-testid="btn-create"]' });
        const file = path.join(root, "algorithms", "my_filter", "my_filter.cpp");
        await until(
          "the file opens",
          () => opened.length,
          (n) => n === 1,
        );
        assert.equal(fs.realpathSync(opened[0]!), fs.realpathSync(file));
        const text = fs.readFileSync(file, "utf8");
        assert.match(text, /INPUTS\(\("x", std::int32_t, trigger\)\),\s+OUTPUTS\(\("y", double\)\)/);
        assert.doesNotMatch(text, /TODO_/);
        await editedTo(uri, (t) => /my_filter_1: \{ algorithm: my_filter \}/.test(t));
        assert.deepEqual(built, [[root, root]]);
        assert.match(offered[0]!, /my_filter is written\. Build fresh_pkg now\?/);
        await until(
          "placed in graph",
          () => count(session, node("my_filter_1")),
          (n) => n === 1,
        );
      } finally {
        sp1.panel.dispose();
      }
      await until(
        "on the canvas",
        () => session.probe({ action: "onCanvas", selector: node("my_filter_1") }),
        (v) => v === true,
      );

      // A type it cannot name leaves a TODO_: warning allows Create, no build is offered
      const sp2 = await openBlockEditor("algorithm");
      try {
        await sp2.probe({ action: "input", selector: '[data-testid="name-input"]', value: "my_other" });
        await sp2.probe({ action: "click", selector: '[data-testid="add-input"]' });
        await sp2.probe({ action: "input", selector: '[data-testid="prop-input-name"]', value: "x" });
        await sp2.probe({
          action: "select",
          selector: '[data-testid="prop-input-type-select"]',
          value: "demo/Unknown",
        });
        await sp2.probe({ action: "click", selector: '[data-testid="form-class"]' });
        await waitCreateReady(sp2, "TODO_demo_Unknown");
        await sp2.probe({ action: "click", selector: '[data-testid="btn-create"]' });
        await until(
          "told",
          () => told.length,
          (n) => n === 1,
        );
        assert.match(told[0]!, /my_other: fill in its TODO_ names/);
        assert.match(
          fs.readFileSync(path.join(root, "algorithms", "my_other", "my_other.cpp"), "utf8"),
          /TODO_demo_Unknown/,
        );
        assert.equal(offered.length, 1);
      } finally {
        sp2.panel.dispose();
      }

      // A file that exists stays untouched: fw spec check disables Create with error!
      const file = path.join(root, "algorithms", "my_filter", "my_filter.cpp");
      const before = fs.readFileSync(file, "utf8");
      fs.mkdirSync(path.join(root, "algorithms", "my_filter2"), { recursive: true });
      fs.writeFileSync(path.join(root, "algorithms", "my_filter2", "my_filter2.cpp"), "mine\n");
      const sp3 = await openBlockEditor("algorithm");
      try {
        await sp3.probe({ action: "input", selector: '[data-testid="name-input"]', value: "my_filter2" });
        await sp3.probe({ action: "click", selector: '[data-testid="add-input"]' });
        await sp3.probe({ action: "click", selector: '[data-testid="tab-problems"]' });
        await until(
          "existing file refused by check",
          async () => ({
            text: await sp3.probe({ action: "text", selector: '[data-testid="problems-list"]' }),
            disabled: await sp3.probe({ action: "disabled", selector: '[data-testid="btn-create"]' }),
          }),
          (s) => /exists/.test(String(s.text)) && s.disabled === true,
        );
        assert.equal(fs.readFileSync(path.join(root, "algorithms", "my_filter2", "my_filter2.cpp"), "utf8"), "mine\n");
        assert.equal(fs.readFileSync(file, "utf8"), before);
      } finally {
        sp3.panel.dispose();
      }

      // A driver: outputs + loop_period hint; a build that fails reports it
      buildFails = true;
      const sp4 = await openBlockEditor("driver");
      try {
        await sp4.probe({ action: "input", selector: '[data-testid="name-input"]', value: "my_source" });
        await sp4.probe({ action: "click", selector: '[data-testid="pin-out-0"]' });
        await sp4.probe({ action: "input", selector: '[data-testid="prop-output-name"]', value: "n" });
        await sp4.probe({ action: "select", selector: '[data-testid="prop-output-type-select"]', value: "fw/int32" });
        await sp4.probe({ action: "click", selector: '[data-testid="symbol-header"]' });
        await sp4.probe({
          action: "input",
          selector: '[data-testid="prop-block-hints-loop_period-amount"]',
          value: "250",
        });
        await sp4.probe({
          action: "select",
          selector: '[data-testid="prop-block-hints-loop_period-unit"]',
          value: "us",
        });
        await waitCreateReady(sp4, "std::chrono::microseconds(250)");
        await sp4.probe({ action: "click", selector: '[data-testid="btn-create"]' });
        await until(
          "the build's failure",
          () => session.probe({ action: "text", selector: "#edit-error" }),
          (t) => /fresh_pkg did not build: .*Failed/.test(String(t)),
        );
        assert.match(
          fs.readFileSync(path.join(root, "drivers", "my_source", "my_source.cpp"), "utf8"),
          /ctx\.sleep_period\(std::chrono::microseconds\(250\)\)[\s\S]*FW_REGISTER_DRIVER\(my_source,\s+OUTPUTS\(\("n", std::int32_t\)\)\)/,
        );
        assert.equal(built.length, 2);
      } finally {
        sp4.panel.dispose();
      }

      // The toolbar's Build is the same build, of the project's package, with nothing asked first
      const asked = offered.length;
      await session.probe({ action: "click", selector: "#build" });
      await until(
        "it failing too",
        () => built.length,
        (n) => n === 3,
      );
      await until(
        "the build's failure",
        () => session.probe({ action: "text", selector: "#edit-error" }),
        (t) => /fresh_pkg did not build/.test(String(t)),
      );
      buildFails = false;
      assert.equal(await session.buildNow(), true);
      assert.deepEqual(
        built.slice(2).map((b) => b[0]),
        [root, root],
      );
      assert.equal(await count(session, "#edit-error"), 0, "a build that worked takes the failure away");
      assert.equal(offered.length, asked);

      // A kind that a graph file writes under another key is placed as the others are, bound as when it is dropped; one
      // that no graph places says where it goes
      const scan = { name: "out", type: "std_msgs/msg/Bool" };
      const played = { name: "params", type: "fw::ros::McapPlay", params: "fw::ros::McapPlay", role: "latest" };
      const ros = { mode: "topic", topics: [] };
      for (const [kind, name, block, wants] of [
        ["ros_input", "bool_in", manifestBlock("bool_in", "ros_input", { outputs: [scan], ros }), /\{ ros: bool_in\b/],
        [
          "mcap_driver",
          "bool_bag",
          manifestBlock("bool_bag", "driver", { inputs: [played], outputs: [scan] }),
          /\{ driver: bool_bag\b/,
        ],
        ["fs_plugin", "bool_files", manifestBlock("bool_files", "fs_plugin", { prefix: "bools" }), null],
      ] as const) {
        blocks.push(block);
        session.ask = async (_prompt, _placeHolder, _problem, value) => value ?? "";
        session.pick = async (_title, choices) => choices.find((c) => c.label === "Not yet")?.value;
        const before = told.length;
        const sp = await openBlockEditor(kind);
        try {
          await sp.probe({ action: "input", selector: '[data-testid="name-input"]', value: name });
          await waitCreateReady(sp, name);
          await sp.probe({ action: "click", selector: '[data-testid="btn-create"]' });
          if (wants) await editedTo(uri, (t) => wants.test(t));
          else
            await until(
              "where it goes",
              () => told.slice(before).join("\n"),
              (t) => t.includes(`${name} is built: `),
            );
          assert.doesNotMatch(told.slice(before).join("\n"), /its manifest has no/);
        } finally {
          sp.panel.dispose();
        }
      }

      // A project never built has no setup script yet: its first build starts from ROS's own, or says why it cannot
      const ran: (string | undefined)[][] = [];
      const fails: string[] = [];
      const steps: BuildSteps = {
        root,
        setupScript: path.join(root, "never", "install", "setup.bash"),
        env: async () => "the setup script does not exist",
        firstEnv: async () => ({ ROS_DISTRO: "humble" }),
        output: { appendLine() {}, append() {}, show() {} } as never,
        confirmBuild: async () => undefined,
        build: async (project, workspace, env) => {
          ran.push([project, workspace, env.ROS_DISTRO]);
          return { kind: "ended", code: 0, signal: null, stdout: "", stderr: "" };
        },
        tell() {},
        openFile: async () => {},
        fail: (e) => void fails.push(e),
      };
      assert.equal(await buildProject(steps), true);
      assert.deepEqual(ran, [[root, path.join(root, "never"), "humble"]]);
      steps.firstEnv = async () => "the project was never built, and this window has no ROS_DISTRO";
      assert.equal(await buildProject(steps), false);
      assert.match(
        fails[0]!,
        /fresh_pkg was not built: the project was never built, and this window has no ROS_DISTRO/,
      );
      assert.equal(ran.length, 1);
    } finally {
      fs.writeFileSync(xml, xmlBefore);
      fs.rmSync(path.join(extraPrefix, "share"), { recursive: true, force: true });
      for (const d of [
        "algorithms/my_filter",
        "algorithms/my_other",
        "algorithms/my_filter2",
        "algorithms/bool_in",
        "drivers/my_source",
        "drivers/bool_bag",
        "filesystem/plugins/bool_files",
      ])
        fs.rmSync(path.join(root, d), { recursive: true, force: true });
    }
  });

  test("a block not in the manifest opens Symbol Editor prefilled from its connections", async () => {
    const { session } = await open(
      HEAD +
        "      t: { driver: ticker }\n      m: { algorithm: wanted }\n      s: { algorithm: scale }\n      r: { ros: gone_ros }\nedges:\n  - t.tick -> m.x\n  - m.y -> s.x\n  - config://w.yaml -> m.k\n",
    );
    const api = await editorApi();
    await nodesReady(session, 5);
    await until(
      "marked",
      () => count(session, ".block-missing"),
      (n) => n === 2,
    );
    assert.equal(
      JSON.parse(
        (await session.probe({ action: "attr", selector: ".block-missing", name: "data-vscode-context" })) as string,
      ).missing,
      true,
    );
    const opened: string[] = [];
    session.openFile = async (f) => {
      opened.push(f);
      return undefined as never;
    };
    session.confirmBuild = async () => undefined;
    const prev = api.specEditor!.lastSession;
    await vscode.commands.executeCommand("fw.scaffoldBlock", { node: "m" });
    const sp = (await until(
      "symbol editor opened for wanted",
      () => api.specEditor!.lastSession,
      (s) => s !== null && s !== prev,
    ))!;
    try {
      await until("symbol editor ready", () => sp.isReady);
      await until(
        "prefilled preview ready",
        async () => ({
          preview: await sp.probe({ action: "text", selector: '[data-testid="preview-code"]' }),
          disabled: await sp.probe({ action: "disabled", selector: '[data-testid="btn-create"]' }),
        }),
        (s) =>
          typeof s.preview === "string" &&
          s.preview.includes('("x", std::int32_t, TODO_trigger_or_latest)') &&
          s.disabled === false,
      );
      await sp.probe({ action: "click", selector: '[data-testid="btn-create"]' });
      await until(
        "the file opens",
        () => opened.length,
        (n) => n === 1,
      );
      const text = fs.readFileSync(path.join(root, "algorithms", "wanted", "wanted.cpp"), "utf8");
      assert.match(text, /\("x", std::int32_t, TODO_trigger_or_latest\)/);
      assert.match(text, /\("k", TODO_type, TODO_trigger_or_latest\)/);
      assert.match(text, /\("y", std::int32_t\)/);
    } finally {
      sp.panel.dispose();
      fs.rmSync(path.join(root, "algorithms", "wanted"), { recursive: true, force: true });
    }
    await until("graph active again", () => session.hasActivePanel);
    await vscode.commands.executeCommand("fw.scaffoldBlock", { node: "r" });
    await until(
      "refused",
      () => session.probe({ action: "text", selector: "#edit-error" }),
      (t) => /only an algorithm, a driver or a device/.test(String(t)),
    );
  });

  test("the layout file places the nodes; a bad one or a change from outside is no error", async () => {
    const uri = vscode.Uri.file(path.join(root, "graphs", `t${++counter}.graph.yaml`));
    fs.writeFileSync(
      layoutOf(uri),
      JSON.stringify({ version: 1, nodes: { a: { x: 700, y: 410 }, gone: { x: 1, y: 1 } } }),
    );
    fs.writeFileSync(uri.fsPath, GOOD);
    await vscode.commands.executeCommand("vscode.openWith", uri, "fw.graph");
    const api = await editorApi();
    const session = (await until("the session", () => api.session(uri)))!;
    await nodesReady(session, 2);
    await until(
      "from the file",
      () => place(session, "a"),
      (p) => p === "700,410",
    );
    assert.ok(await place(session, "b"), "the file does not place b: it is placed anyway");

    fs.writeFileSync(layoutOf(uri), JSON.stringify({ version: 1, nodes: { a: { x: 30, y: 40 } } }));
    await until(
      "the outside change",
      () => place(session, "a"),
      (p) => p === "30,40",
    );

    fs.writeFileSync(layoutOf(uri), "{ not json");
    await until(
      "placed automatically",
      () => place(session, "a"),
      (p) => p === "0,0",
    );
    assert.equal(errorsOf(uri).length, 0);

    fs.writeFileSync(layoutOf(uri), JSON.stringify({ version: 1, nodes: { a: { x: 500, y: 600 } } }));
    await until(
      "placed",
      () => place(session, "a"),
      (p) => p === "500,600",
    );
    await session.probe({ action: "click", selector: "#auto-layout" });
    await until(
      "laid out again",
      () => place(session, "a"),
      (p) => p === "0,0",
    );
    await until("and written", () => JSON.parse(fs.readFileSync(layoutOf(uri), "utf8")).nodes.a.x === 0);
    assert.equal((await vscode.workspace.openTextDocument(uri)).isDirty, false, "moving nothing in the graph file");
  });

  test("a build is noticed without the setup script changing; a bad manifest says why", async () => {
    const { session } = await open(GOOD);
    await paletteReady(session);
    assert.equal(await count(session, '.palette-item[data-item="fresh_block"]'), 0);
    const install = () => installPackage(extraPrefix, "fresh_pkg", [manifestBlock("fresh_block", "driver")]);
    try {
      const { manifest } = install();
      await until(
        "the new block",
        () => count(session, '.palette-item[data-item="fresh_block"]'),
        (n) => n === 1,
      );
      fs.writeFileSync(manifest, "{ broken");
      await until(
        "the reason",
        () => session.probe({ action: "text", selector: "#manifest-status" }),
        (t) => /fw manifest failed/.test(String(t)),
      );
      await until(
        "nodes anyway",
        () => count(session, NODES),
        (n) => n === 2,
      );
      install();
      await until(
        "the reason gone",
        () => count(session, "#manifest-status"),
        (n) => n === 0,
      );
    } finally {
      fs.rmSync(path.join(extraPrefix, "share"), { recursive: true, force: true });
    }
  });

  test("wiring leaves the nodes where they are; a text edit places them again", async () => {
    const { uri, session } = await open(
      HEAD + "      t: { driver: ticker }\n      s: { algorithm: scale }\nedges: []\n",
    );
    await nodesReady(session, 2);
    await until(
      "the ports",
      () => count(session, handle("s.x")),
      (n) => n === 1,
    );
    await settled();
    const before = await place(session, "s");
    await replaceAll(
      await vscode.workspace.openTextDocument(uri),
      HEAD + "      t: { driver: ticker }\n      s: { algorithm: scale }\nedges:\n  - t.tick -> s.x\n",
    );
    await until(
      "moved by the text",
      () => place(session, "s"),
      (p) => p !== before,
    );
    assert.ok(!fs.existsSync(layoutOf(uri)));
    await replaceAll(
      await vscode.workspace.openTextDocument(uri),
      HEAD + "      t: { driver: ticker }\n      s: { algorithm: scale }\nedges: []\n",
    );
    await until(
      "back",
      () => place(session, "s"),
      (p) => p === before,
    );
    await settled();
    assert.ok(await session.probe({ action: "drag", from: handle("t.tick"), to: handle("s.x") }));
    await editedTo(uri, (t) => t.includes("t.tick -> s.x"));
    await settled();
    assert.equal(await place(session, "s"), before);
    assert.equal(JSON.parse(fs.readFileSync(layoutOf(uri), "utf8")).nodes.s.x, 0);
  });

  test("New project asks where and how, creates it with fw and opens it", async () => {
    const api = await editorApi();
    const project = api.newProject!;
    const parent = fs.mkdtempSync(path.join(process.env.FW_TEST_SCRATCH!, "new-"));
    const opened: string[] = [];
    const told: string[] = [];
    project.pickParent = async () => parent;
    project.askName = async () => "made_here";
    project.openFolder = async (f) => void opened.push(f);
    project.tell = (m) => void told.push(m);
    const saved = process.env.PATH;
    process.env.PATH = `${process.env.FW_BIN_DIR}:${saved}`;
    try {
      await vscode.commands.executeCommand("fw.newProject");
      assert.deepEqual(told, []);
      assert.deepEqual(opened, [path.join(parent, "made_here")]);
      assert.match(
        fs.readFileSync(path.join(parent, "made_here", ".devcontainer", "Dockerfile"), "utf8"),
        /^FROM \$\{FW_IMAGE:-\S+\/fw-humble:/m,
      );

      // The folder is taken now: nothing opens, and it says why
      await vscode.commands.executeCommand("fw.newProject");
      assert.equal(opened.length, 1);
      assert.match(told[0]!, /New project: .*nothing was written/);

      // Cancelling either question does nothing
      project.askName = async () => undefined;
      await vscode.commands.executeCommand("fw.newProject");
      project.pickParent = async () => undefined;
      await vscode.commands.executeCommand("fw.newProject");
      assert.equal(told.length, 1);
    } finally {
      process.env.PATH = saved;
    }
  });

  test("clangd is offered once to a project whose dev container does not install it, as a C++ file is shown", async () => {
    const completion = (await editorApi()).cppCompletion!;
    const dir = path.join(root, ".devcontainer");
    const file = path.join(dir, "devcontainer.json");
    const list = (ids: string[]) =>
      `{\n  // the robot's own\n  "customizations": { "vscode": {\n    "extensions": [\n` +
      `${ids.map((id) => `      "${id}"`).join(",\n")}\n    ] } }\n}\n`;
    const fws = ["/usr/local/share/fw/fw-editor.vsix", "/usr/local/share/fw/fw-viewer.vsix"];
    const source = (name: string) => {
      const cpp = path.join(root, `${name}.cpp`);
      fs.writeFileSync(cpp, "int main() {}\n");
      return vscode.window.showTextDocument(vscode.Uri.file(cpp));
    };
    const said: string[] = [];
    const installs: string[] = [];
    let here = true;
    const own = { say: completion.say, installed: completion.installed, install: completion.install };
    completion.say = async (m, ...actions) => (said.push(m), actions[0]);
    completion.installed = (id) => here && id === "ms-vscode.cpptools";
    completion.install = async (id) => void installs.push(id);
    try {
      fs.mkdirSync(dir, { recursive: true });
      fs.writeFileSync(file, list([...fws, "anthropic.claude-code"]));
      await source("first");
      await new Promise((r) => setTimeout(r, 300));
      assert.deepEqual(said, [], "another extension completes C++ already");
      here = false;
      await source("second");
      await until(
        "it is installed",
        () => said.length,
        (n) => n === 2,
      );
      assert.match(said[0]!, /C\+\+ completion .*\/devcontainer\.json and install it here/);
      const clangd = "llvm-vs-code-extensions.vscode-clangd";
      assert.deepEqual(installs, [clangd]);
      assert.equal(fs.readFileSync(file, "utf8"), list([...fws, clangd, "anthropic.claude-code"]));
      fs.writeFileSync(file, list(fws));
      await source("third");
      await new Promise((r) => setTimeout(r, 300));
      assert.equal(said.length, 2, "asked once in a workspace");
    } finally {
      Object.assign(completion, own);
      await closeAll();
      fs.rmSync(dir, { recursive: true });
      for (const name of ["first", "second", "third"]) fs.rmSync(path.join(root, `${name}.cpp`), { force: true });
    }
  });

  test("the graph opens as text from its canvas", async () => {
    const { uri } = await open(GOOD);
    await vscode.commands.executeCommand("fw.openAsText");
    const text = await until("the text editor", () => vscode.window.activeTextEditor);
    assert.equal(text!.document.uri.toString(), uri.toString());
  });
});
