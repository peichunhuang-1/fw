// The tree editor (§4.13, M8 S6b): a tree file on its own canvas
import assert from "node:assert/strict";
import * as crypto from "node:crypto";
import * as fs from "node:fs";
import * as path from "node:path";
import * as vscode from "vscode";
import type { ReplaceCandidate } from "../../src/block_ports";
import type { GraphEditor } from "../../src/graph_editor";
import type { LiveSample } from "../../src/live_stats";
import type { TreeStatsJson } from "../../src/tree_live";
import type { TreeSession } from "../../src/tree_editor";

const root = vscode.workspace.workspaceFolders![0].uri.fsPath;
const setupScript = path.join(root, "install/setup.bash");
let counter = 0;

const TREE = `version: 1
inputs:
  x: { type: fw/int32, mode: trigger, queue: { depth: 1 } }
root:
  Sequence:
    children:
      - AlwaysSuccess: {}
      - positive: { x: "{x}" }
      - Repeat: { num_cycles: 2, child: { AlwaysSuccess: {} } }
`;

async function until<T>(what: string, get: () => T | Promise<T>, ok: (v: T) => boolean = Boolean, ms = 20_000): Promise<T> {
  const end = Date.now() + ms;
  let last = await get();
  while (!ok(last)) {
    if (Date.now() > end) assert.fail(`${what}: still ${JSON.stringify(last)}`);
    await new Promise((r) => setTimeout(r, 50));
    last = await get();
  }
  return last;
}

function writeSetup() {
  fs.mkdirSync(path.dirname(setupScript), { recursive: true });
  const prefixes = [process.env.FW_TEST_SAMPLE, path.join(root, "install")].filter(Boolean).join(":");
  fs.writeFileSync(setupScript, `export PATH="${process.env.FW_BIN_DIR}:$PATH"\nexport AMENT_PREFIX_PATH="${prefixes}"\n`);
}

async function api(): Promise<GraphEditor> {
  const ext = vscode.extensions.all.find((e) => e.packageJSON.name === "fw-editor")!;
  return (await ext.activate()) as GraphEditor;
}

function treeFile(text: string, name = `t${++counter}`): vscode.Uri {
  const file = path.join(root, "graphs", "trees", `${name}.tree.yaml`);
  fs.mkdirSync(path.dirname(file), { recursive: true });
  fs.writeFileSync(file, text);
  return vscode.Uri.file(file);
}

async function openTree(text: string): Promise<{ uri: vscode.Uri; session: TreeSession }> {
  const uri = treeFile(text);
  await vscode.commands.executeCommand("vscode.openWith", uri, "fw.tree");
  const a = await api();
  const session = await until("the session", () => a.trees!.session(uri));
  return { uri, session: session! };
}

const card = (id: string) => `.react-flow__node-card[data-id="${id}"]`;
const count = (s: TreeSession, selector: string) => s.probe({ action: "count", selector }) as Promise<number>;
const textOf = async (uri: vscode.Uri) => (await vscode.workspace.openTextDocument(uri)).getText();
const editedTo = (uri: vscode.Uri, want: (t: string) => boolean) => until("the edit", () => textOf(uri), want, 5_000);
const named = (s: TreeSession) => until("names from fw check", () => s.probe({ action: "texts", selector: ".tree-name" }),
  (t) => Array.isArray(t) && t.length > 0 && !t.includes("…")) as Promise<string[]>;
const paletteReady = (s: TreeSession) => until("the palette", () => count(s, ".palette-item"), (c) => c > 0);
const settled = () => new Promise((r) => setTimeout(r, 300));

async function undoIfFocused(): Promise<boolean> {
  if (!vscode.window.state.focused) {
    console.log("    (this window has no focus: undo not tested)");
    return false;
  }
  await vscode.commands.executeCommand("undo");
  return true;
}

suite("tree editor", () => {
  setup(() => writeSetup());
  teardown(async () => {
    await vscode.commands.executeCommand("workbench.action.revertAndCloseActiveEditor").then(undefined, () => {});
    await vscode.commands.executeCommand("workbench.action.closeAllEditors");
  });

  test("a tree file opens in the tree editor: cards top to bottom, named as fw check names them", async () => {
    const uri = treeFile(TREE);
    await vscode.commands.executeCommand("vscode.open", uri);
    const input = await until("the tab", () => vscode.window.tabGroups.activeTabGroup.activeTab?.input);
    assert.ok(input instanceof vscode.TabInputCustom && input.viewType === "fw.tree", "the tree editor's tab");
    const session = await until("the session", async () => (await api()).trees!.session(uri));
    await until("the cards", () => count(session!, ".tree-card"), (n) => n === 5);
    assert.deepEqual(await named(session!), ["Sequence", "AlwaysSuccess", "positive", "Repeat", "AlwaysSuccess_2"]);
    assert.equal(await count(session!, ".react-flow__edge"), 4, "an edge to each child");
    const top = async (id: string) => ((await session!.probe({ action: "rect", selector: card(id) })) as { y: number }).y;
    assert.ok((await top("")) < (await top("0")) && (await top("2")) < (await top("2.0")), "children under their parent");
    assert.match(String(await session!.probe({ action: "text", selector: card("1") })), /x ← "\{x\}"/, "a leaf's ports, from the manifest");
    assert.deepEqual(session!.cspViolations, []);
  });

  test("a behavior block on the graph opens its tree file", async () => {
    const tree = treeFile(TREE, "from_graph");
    const graph = vscode.Uri.file(path.join(root, "graphs", `g${++counter}.graph.yaml`));
    fs.writeFileSync(graph.fsPath, "version: 1\nros_distro: humble\nboxes:\n  main:\n    blocks:\n      nav: { tree: trees/from_graph.tree.yaml }\n");
    await vscode.commands.executeCommand("vscode.openWith", graph, "fw.graph");
    const a = await api();
    const gs = await until("the graph session", () => a.session(graph));
    await until("the block", () => gs!.probe({ action: "count", selector: '.react-flow__node[data-id="nav"]' }), (n) => n === 1);
    assert.equal(await gs!.probe({ action: "dblclick", selector: '.react-flow__node[data-id="nav"] .block' }), true);
    await until("the tree's tab", () => a.trees!.session(tree));
  });

  test("the palette has the built-in nodes and the BT algorithms; the graph's has no BT algorithm", async () => {
    const { session } = await openTree(TREE);
    await paletteReady(session);
    const items = await session.probe({ action: "texts", selector: ".palette-item" }) as string[];
    for (const k of ["Sequence", "Repeat", "SubTree", "AlwaysSuccess", "positive"]) assert.ok(items.includes(k), k);
    const graph = vscode.Uri.file(path.join(root, "graphs", `g${++counter}.graph.yaml`));
    fs.writeFileSync(graph.fsPath, "version: 1\nros_distro: humble\nboxes:\n  main:\n    blocks: {}\n");
    await vscode.commands.executeCommand("vscode.openWith", graph, "fw.graph");
    const gs = await until("the graph session", async () => (await api()).session(graph));
    await until("its palette", () => gs!.probe({ action: "count", selector: ".palette-item" }), (n) => (n as number) > 0);
    const graphItems = await gs!.probe({ action: "texts", selector: ".palette-item" }) as string[];
    assert.ok(graphItems.includes("tally") && !graphItems.includes("positive"), "BT algorithms only go in trees");
  });

  test("a drop writes the node with its name before the card it lands on; Delete takes it out with its children", async () => {
    const { uri, session } = await openTree(TREE);
    await paletteReady(session);
    await named(session);
    await session.probe({ action: "paletteDropOn", item: '.palette-item[data-item="AlwaysSuccess"]', on: card("1") });
    let text = await editedTo(uri, (t) => t.includes("AlwaysSuccess_3"));
    assert.equal(text, TREE.replace('      - positive:', "      - AlwaysSuccess: { name: AlwaysSuccess_3 }\n      - positive:"));
    await until("the new card", () => count(session, ".tree-card"), (n) => n === 6);
    // Its children go with it
    await named(session);
    assert.equal(await session.probe({ action: "click", selector: card("3") }), true);
    await settled();
    await session.probe({ action: "key", key: "Delete" });
    text = await editedTo(uri, (t) => !t.includes("Repeat"));
    assert.equal(text, TREE.replace('      - positive:', "      - AlwaysSuccess: { name: AlwaysSuccess_3 }\n      - positive:")
      .replace("      - Repeat: { num_cycles: 2, child: { AlwaysSuccess: {} } }\n", ""));
    if (await undoIfFocused()) await editedTo(uri, (t) => t.includes("Repeat"));
  });

  test("dragging a card moves it, its text kept; the properties panel sets a parameter", async () => {
    const { uri, session } = await openTree(TREE);
    await named(session);
    await session.probe({ action: "click", selector: ".react-flow__controls-fitview" });
    await settled();
    assert.equal(await session.probe({ action: "drag", from: card("2"), to: card("0") }), true);
    await editedTo(uri, (t) => t.indexOf("Repeat") < t.indexOf("- AlwaysSuccess: {}"));
    assert.equal(await textOf(uri), TREE.replace("      - AlwaysSuccess: {}\n", "")
      .replace("      - Repeat: { num_cycles: 2, child: { AlwaysSuccess: {} } }\n", "")
      .replace("    children:\n", "    children:\n      - Repeat: { num_cycles: 2, child: { AlwaysSuccess: {} } }\n      - AlwaysSuccess: {}\n"));
    await until("the moved card", () => session.probe({ action: "text", selector: `${card("0")} .tree-kind` }), (t) => t === "Repeat");
    // A built-in opens nothing on a double-click: a click shows its details with no wait for one
    const pressed = Date.now();
    assert.equal(await session.probe({ action: "click", selector: card("0") }), true);
    await until("its panel", () => count(session, "#field-num_cycles"), (n) => n === 1);
    assert.ok(Date.now() - pressed < 150, `a built-in's details waited ${Date.now() - pressed} ms`);
    await session.probe({ action: "type", selector: "#field-num_cycles", text: "5", end: "Enter" });
    await editedTo(uri, (t) => t.includes("num_cycles: 5"));
  });

  test("a SubTree opens its tree file and a BT algorithm its source; a parse error keeps the last tree", async () => {
    treeFile("version: 1\nroot:\n  AlwaysSuccess: {}\n", "leafy");
    const { uri, session } = await openTree(TREE.replace("      - AlwaysSuccess: {}\n", "      - SubTree: { tree: trees/leafy.tree.yaml }\n"));
    await until("the cards", () => count(session, ".tree-card"), (n) => n === 5);
    assert.equal(await session.probe({ action: "dblclick", selector: card("0") }), true);
    const a = await api();
    await until("the SubTree's tab", () => a.trees!.session(vscode.Uri.file(path.join(root, "graphs", "trees", "leafy.tree.yaml"))));
    const told: string[] = [];
    session.tell = (m) => void told.push(m);
    await vscode.commands.executeCommand("vscode.openWith", uri, "fw.tree");  // back to it: a tab behind does not answer
    await until("the cards again", () => count(session, ".tree-card"), (n) => n === 5);
    // A double-click opens the source: its first click selects, and opens no details
    assert.equal(await session.probe({ action: "click", selector: card("1") }), true);
    assert.equal(await session.probe({ action: "dblclick", selector: card("1") }), true);
    await new Promise((r) => setTimeout(r, 600));
    assert.equal(await count(session, `${card("1")}.selected`), 1);
    assert.equal(await count(session, "#tree-details"), 0, "a double-click opens no details");
    // Its source, where the manifest says: here, outside this workspace, so it says so
    await until("the source", () => vscode.window.visibleTextEditors.some((e) => e.document.fileName.endsWith("positive.cpp")) ? "open" : told.join(),
                (v) => v === "open" || v.includes(path.join("algorithms", "positive", "positive.cpp")));
    await vscode.commands.executeCommand("vscode.openWith", uri, "fw.tree");
    // A YAML error: the banner, the last tree still drawn
    const doc = await vscode.workspace.openTextDocument(uri);
    const edit = new vscode.WorkspaceEdit();
    edit.insert(uri, new vscode.Position(doc.lineCount, 0), "  bad: [\n");
    await vscode.workspace.applyEdit(edit);
    await until("the banner", () => count(session, "#parse-error"), (n) => n === 1);
    assert.equal(await count(session, ".tree-card"), 5);
  });

  test("what fw check says of a node marks its card", async () => {
    const { session } = await openTree(TREE.replace("      - AlwaysSuccess: {}\n", "      - Repeat: { child: { AlwaysSuccess: {} } }\n"));
    await until("the mark", () => count(session, ".tree-marked"), (n) => n >= 1);
    assert.match(String(await session.probe({ action: "text", selector: "#tree-problems" })), /error/);
    // The list says each one; choosing a row selects the card it names
    assert.equal(await count(session, "#tree-problems-list"), 0);
    assert.equal(await session.probe({ action: "click", selector: "#tree-problems" }), true);
    const rows = await count(session, "#tree-problems-list .problem");
    assert.ok(rows >= 1, `rows: ${rows}`);
    assert.equal(await count(session, ".react-flow__node.selected"), 0);
    assert.equal(await session.probe({ action: "click", selector: "#tree-problems-list .problem" }), true);
    await until("the named card selected", () => count(session, ".react-flow__node.selected .tree-marked"), (n) => n >= 1);
  });

  // ---- The data view (S6c) ----

  const DATA_TREE = `version: 1
inputs:
  x: { type: fw/int32, mode: trigger, queue: { depth: 1 } }
blackboard:
  flag: { type: fw/bool, init: false }
root:
  Sequence:
    children:
      - positive: { x: "{x}" }
      - positive: { name: p2 }
`;
  const node = (id: string) => `.react-flow__node[data-id="${id}"]`;
  const handle = (id: string, h: string) => `${node(id)} .react-flow__handle[data-handleid="${h}"]`;
  async function dataView(text: string) {
    const opened = await openTree(text);
    await paletteReady(opened.session);
    await named(opened.session);
    assert.equal(await opened.session.probe({ action: "click", selector: "#view-data" }), true);
    await until("the data view", () => count(opened.session, "#data-view .data-card"), (n) => n === 2);
    return opened;
  }

  test("the data view draws the leaves, the keys and their wires; the selection goes along when the view changes", async () => {
    const { session } = await openTree(DATA_TREE);
    await paletteReady(session);
    await named(session);
    assert.equal(await session.probe({ action: "click", selector: card("0") }), true);
    await settled();
    assert.equal(await session.probe({ action: "click", selector: "#view-data" }), true);
    await until("the data view", () => count(session, "#data-view .data-card"), (n) => n === 2);
    assert.deepEqual(await session.probe({ action: "texts", selector: ".data-key-name" }), ["▶ x", "flag"]);
    assert.equal(await count(session, "#data-view .react-flow__edge"), 1, "x is read by the first positive");
    assert.equal(await count(session, `${node("0")}.selected`), 1, "selected in the control view, selected here");
    assert.equal(await count(session, "#tree-details"), 1);
    assert.deepEqual(session.cspViolations, []);
  });

  test("a port let go over empty space gets a key of its name; one of another type is refused", async () => {
    const { uri, session } = await dataView(DATA_TREE.replace("inputs:\n  x: { type: fw/int32, mode: trigger, queue: { depth: 1 } }\n", "")
      .replace('positive: { x: "{x}" }', "positive: {}"));
    // A wire to a key of another type does not take
    assert.equal(await session.probe({ action: "drag", from: handle("0", "in:x"), to: handle("key:flag", "r") }), true);
    await settled();
    assert.ok((await textOf(uri)).includes("positive: {}"), "the text is as it was");
    // Over empty space: the key x, written as the port's connection, placed where it was let go
    assert.equal(await session.probe({ action: "dragBy", from: handle("0", "in:x"), dx: -260, dy: 0 }), true);
    await editedTo(uri, (t) => t.includes('positive: { x: "{x}" }'));
    await until("the new key", () => count(session, node("key:x")), (n) => n === 1);
    const layout = path.join(path.dirname(uri.fsPath), path.basename(uri.fsPath).replace(/\.yaml$/, ".layout.json"));
    await until("the layout file", () => (fs.existsSync(layout) ? JSON.parse(fs.readFileSync(layout, "utf8")).nodes["key:x"] ?? null : null));
  });

  test("a key's panel renames it everywhere; Delete takes a key with its wires", async () => {
    const { uri, session } = await dataView(DATA_TREE.replace("positive: { name: p2 }", 'positive: { name: p2, x: "{flag}" }'));
    assert.equal(await session.probe({ action: "click", selector: node("key:flag") }), true);
    await until("its panel", () => count(session, "#field-key-name"), (n) => n === 1);
    await session.probe({ action: "type", selector: "#field-key-name", text: "ready", end: "Enter" });
    await editedTo(uri, (t) => t.includes("  ready: { type: fw/bool") && t.includes('x: "{ready}"') && !t.includes("flag"));
    // An input is the tree's interface: asked first
    const asked: string[] = [];
    session.confirm = async (m) => (asked.push(m), true);
    assert.equal(await session.probe({ action: "click", selector: node("key:x") }), true);
    await until("its panel", () => session.probe({ action: "text", selector: "#key-details .tree-details-class" }), (t) => t === "inputs");
    await session.probe({ action: "type", selector: "#field-key-name", text: "goal", end: "Enter" });
    await editedTo(uri, (t) => t.includes("  goal: { type: fw/int32") && t.includes('x: "{goal}"'));
    assert.match(asked.join(), /interface/);
    await until("the renamed key", () => count(session, node("key:ready")), (n) => n === 1);
    assert.equal(await session.probe({ action: "click", selector: node("key:ready") }), true);
    await settled();
    await session.probe({ action: "key", key: "Delete" });
    await editedTo(uri, (t) => !t.includes("ready"));
    assert.ok((await textOf(uri)).includes("blackboard: {}"), "the last key leaves an empty map");
  });

  test("an input with no wire takes a value in the panel", async () => {
    const { uri, session } = await dataView(DATA_TREE);
    assert.equal(await session.probe({ action: "click", selector: node("1") }), true);
    await until("its panel", () => count(session, "#field-port-x"), (n) => n === 1);
    await session.probe({ action: "type", selector: "#field-port-x", text: "3", end: "Enter" });
    await editedTo(uri, (t) => t.includes("positive: { name: p2, x: 3 }"));
    await until("the value on the card", () => session.probe({ action: "text", selector: node("1") }), (t) => String(t).includes("x = 3"));
  });

  // ---- What runs (S6d): the samples come as a box sends them, once in a while; no agent needed for that ----

  const SUB = `version: 1
inputs:
  x: { type: fw/int32 }
root:
  positive: { x: "{x}" }
`;
  const sha = (t: string) => crypto.createHash("sha256").update(t).digest("hex");
  const PID = 4242;

  // A graph running the tree as nav, the tree running SUB as the SubTree s
  async function running() {
    const n = ++counter;
    const subRel = `trees/sub${n}.tree.yaml`;
    const rootRel = `trees/root${n}.tree.yaml`;
    const rootText = `version: 1
inputs:
  x: { type: fw/int32, mode: trigger, queue: { depth: 1 } }
root:
  Sequence:
    children:
      - positive: { x: "{x}" }
      - SubTree: { tree: ${subRel}, name: s, x: "{x}" }
`;
    treeFile(SUB, `sub${n}`);
    const rootUri = treeFile(rootText, `root${n}`);
    const graph = vscode.Uri.file(path.join(root, "graphs", `g${n}.graph.yaml`));
    fs.writeFileSync(graph.fsPath, `version: 1\nros_distro: humble\nboxes:\n  main:\n    blocks:\n      nav: { tree: ${rootRel} }\n`);
    await vscode.commands.executeCommand("vscode.openWith", graph, "fw.graph");
    const a = await api();
    const gs = (await until("the graph session", () => a.session(graph)))!;
    await until("the block", () => gs.probe({ action: "count", selector: '.react-flow__node[data-id="nav"]' }), (c) => c === 1);
    const stats = (at: number): LiveSample => {
      const tree: TreeStatsJson = {
        block: "nav", tree: rootRel, sha256: sha(rootText), files: [{ path: rootRel, sha256: sha(rootText) }, { path: subRel, sha256: sha(SUB) }],
        tick_seq: 5, root: 1, root_running_ns: 2e9, snapshot_tick: 5,
        nodes: [
          { path: "Sequence", kind: "Sequence", status: 1, last_result: 1, last_tick: 5, ticks: 5, success: 0, failure: 0, running: 5, skipped: 0, missing_input: 0, bad_status: 0, exceptions: 0, exec_total_ns: 0, exec_max_ns: 0 },
          { path: "positive", kind: "positive", status: 2, last_result: 2, last_tick: 4, ticks: 4, success: 4, failure: 0, running: 0, skipped: 0, missing_input: 0, bad_status: 0, exceptions: 0, exec_total_ns: 4000, exec_max_ns: 2000 },
          { path: "s", kind: "SubTree", status: 1, last_result: 1, last_tick: 5, ticks: 5, success: 0, failure: 0, running: 5, skipped: 0, missing_input: 0, bad_status: 0, exceptions: 0, exec_total_ns: 0, exec_max_ns: 0 },
          { path: "s/positive", kind: "positive", status: 3, last_result: 3, last_tick: 5, ticks: 5, success: 0, failure: 5, running: 0, skipped: 0, missing_input: 0, bad_status: 0, exceptions: 0, exec_total_ns: 5000, exec_max_ns: 3000 },
        ],
        keys: [{ name: "x", aliases: ["s/x"], type: "fw/int32", writes: 7, has_value: true, stamp: 1_500_000_000, value: "12" }],
      };
      return { box: "main", pid: PID, state: "active", at, stats: { ports: [], remote_in: [], remote_out: [], outputs: [], handlers: [], calls: [], health: [],
               taps: [], resources: [], trees: [tree] } };
    };
    // Sent until stopped, as a box does: the agent's own idea of what runs may take one away meanwhile
    const timer = setInterval(() => gs.liveSample(stats(Date.now())), 200);
    return { a, gs, graph, rootUri, subUri: vscode.Uri.file(path.join(root, "graphs", subRel)), stop: () => clearInterval(timer) };
  }

  const status = (s: TreeSession, id: string) => s.probe({ action: "attr", selector: `${card(id)} .tree-card`, name: "data-status" });

  test("a tab opened from the graph shows that instance running; a SubTree's tab its SubTree; it all goes when the box does", async () => {
    const r = await running();
    try {
      // The block on the graph: the root's colour and how long it runs (S6e E3)
      await until("the root on the graph", () => r.gs.probe({ action: "attr", selector: '.react-flow__node[data-id="nav"] .block', name: "data-root" }), (v) => v === "running");
      assert.equal(await r.gs.probe({ action: "text", selector: "#running-nav" }), "RUNNING 2.0 s");
      assert.equal(await r.gs.probe({ action: "attr", selector: '.react-flow__node[data-id="nav"] .root-dot', name: "data-last" }), "running", "what the root returned last");
      assert.equal(await r.gs.probe({ action: "count", selector: '.react-flow__node[data-id="nav"] .tree-icon' }), 1);
      assert.equal(await r.gs.probe({ action: "dblclick", selector: '.react-flow__node[data-id="nav"] .block' }), true);
      const tree = (await until("the tree's tab", () => r.a.trees!.session(r.rootUri)))!;
      await until("bound", () => tree.bound, (b) => b?.instance === "nav" && b.graph === r.graph.fsPath);
      await until("its colours", () => status(tree, ""), (v) => v === "running");
      assert.equal(await status(tree, "0"), "success");
      assert.equal(await count(tree, `${card("0")} .live-faded`), 1, "not ticked by the last tick: faded");
      assert.equal(await count(tree, `${card("")} .live-faded`), 0);
      assert.equal(await count(tree, '.live-dot[data-last="success"]'), 1);
      assert.match(String(await tree.probe({ action: "text", selector: "#tree-binding" })), /nav/);
      const title = `${path.basename(r.rootUri.fsPath)} — nav`;
      assert.ok(vscode.window.tabGroups.all.flatMap((g) => g.tabs).some((t) => t.label === title), `a tab titled ${title}`);
      await until("the key table", () => tree.probe({ action: "text", selector: '[data-key-row="x"]' }), (t) => /12/.test(String(t)) && /7/.test(String(t)));
      assert.equal(await count(tree, "#live-stale"), 0);
      // The numbers of a node, in its panel
      assert.equal(await tree.probe({ action: "click", selector: card("0") }), true);
      await until("its numbers", () => tree.probe({ action: "text", selector: "#node-live" }), (t) => /success 4/.test(String(t)));
      // This text is not what runs
      const doc = await vscode.workspace.openTextDocument(r.rootUri);
      const edit = new vscode.WorkspaceEdit();
      edit.insert(r.rootUri, new vscode.Position(doc.lineCount, 0), "# changed\n");
      await vscode.workspace.applyEdit(edit);
      await until("the banner", () => count(tree, "#live-stale"), (n) => n === 1);
      // The SubTree's tab: bound to nav/s, once the graph's check names that instance
      await vscode.commands.executeCommand("vscode.openWith", r.rootUri, "fw.tree");
      assert.equal(await tree.probe({ action: "dblclick", selector: card("1") }), true);
      const sub = (await until("the SubTree's tab", () => r.a.trees!.session(r.subUri)))!;
      await until("bound to it", () => sub.bound?.instance, (i) => i === "nav/s");
      await until("its colours", () => status(sub, ""), (v) => v === "failure");
      assert.equal(sub.liveView()?.keys.x?.slot, "x", "its x is the parent's x");
      // The box ends: nothing that runs is shown
      r.stop();
      r.gs.keepLive([]);
      await until("gone", () => count(sub, "[data-status]"), (n) => n === 0);
      await vscode.commands.executeCommand("vscode.openWith", r.rootUri, "fw.tree");
      await until("gone here too", () => count(tree, "[data-status]"), (n) => n === 0);
      assert.equal(await count(tree, "#key-table"), 0);
      await vscode.commands.executeCommand("vscode.openWith", r.graph, "fw.graph");
      await until("and on the graph", () => r.gs.probe({ action: "count", selector: '.react-flow__node[data-id="nav"] .block[data-root]' }), (n) => n === 0);
    } finally {
      r.stop();
    }
  });

  test("taps of what runs: a key's in the data view, the trace on the graph; a refusal stays with its reason", async () => {
    const r = await running();
    const sent: Record<string, unknown>[] = [];
    const original = r.a.agent.request;
    r.a.agent.request = async (m) => {
      sent.push(m);
      return m.record ? { ok: false, error: "box 'main' has no tap_record" } : { ok: true };
    };
    try {
      // The trace, on the graph's panel of the behavior block
      // Once: a click again before the details show waits them out anew (a double-click asks for no details)
      await until("the click", () => r.gs.probe({ action: "click", selector: '.react-flow__node[data-id="nav"]' }), (v) => v !== null);
      await until("live on the graph", () => r.gs.probe({ action: "count", selector: '[data-tap="nav._trace/publish"]' }), (n) => n === 1);
      await r.gs.probe({ action: "click", selector: '[data-tap="nav._trace/publish"]' });
      await until("asked", () => sent.find((m) => m.trace === "nav"), (m) => m !== undefined && m.publish === true && m.pid === PID);
      // A key, in the SubTree's data view: it runs as the parent's x
      assert.equal(await r.gs.probe({ action: "dblclick", selector: '.react-flow__node[data-id="nav"] .block' }), true);
      const tree = (await until("the tree's tab", () => r.a.trees!.session(r.rootUri)))!;
      await until("bound", () => tree.bound?.instance, (i) => i === "nav");
      await until("the page", () => count(tree, ".tree-card"), (n) => n === 3);
      assert.equal(await tree.probe({ action: "click", selector: "#view-data" }), true);
      await until("the key's value", () => tree.probe({ action: "text", selector: '[data-key-live="x"]' }), (t) => /12/.test(String(t)));
      assert.equal(await tree.probe({ action: "click", selector: '.react-flow__node[data-id="key:x"]' }), true);
      await until("its switches", () => count(tree, '[data-tap="x/publish"]'), (n) => n === 1);
      await tree.probe({ action: "click", selector: '[data-tap="x/publish"]' });
      await until("asked", () => sent.find((m) => m.key === "nav/x"), (m) => m !== undefined && m.publish === true && m.record === false);
      await tree.probe({ action: "click", selector: '[data-tap="x/record"]' });
      await until("why not", () => tree.probe({ action: "text", selector: "#key-tap .tap-refused" }), (t) => /tap_record/.test(String(t)));
      assert.equal(await tree.probe({ action: "attr", selector: '[data-tap="x/record"]', name: "disabled" }), "", "off until the box next starts");
    } finally {
      r.a.agent.request = original;
      r.stop();
    }
  });
  // ---- The graph's side (S6e) ----

  const GRAPH_HEAD = "version: 1\nros_distro: humble\nboxes:\n  main:\n    blocks:\n";
  async function openGraph(text: string): Promise<{ graph: vscode.Uri; gs: NonNullable<ReturnType<GraphEditor["session"]>>; a: GraphEditor }> {
    const graph = vscode.Uri.file(path.join(root, "graphs", `g${++counter}.graph.yaml`));
    fs.writeFileSync(graph.fsPath, text);
    await vscode.commands.executeCommand("vscode.openWith", graph, "fw.graph");
    const a = await api();
    return { graph, gs: (await until("the graph session", () => a.session(graph)))!, a };
  }
  const graphCount = (gs: { probe: TreeSession["probe"] }, selector: string) => gs.probe({ action: "count", selector }) as Promise<number>;

  test("the graph's palette lists the tree files; a drop writes a behavior block, whose ports from its tree take an edge", async () => {
    const n = ++counter;
    const rel = `trees/pal${n}.tree.yaml`;
    treeFile(TREE, `pal${n}`);
    const { graph, gs } = await openGraph(GRAPH_HEAD + "      t: { driver: ticker }\n");
    await until("the tree in the palette", () => graphCount(gs, `.palette-item[data-item="${rel}"]`), (c) => c === 1);
    await gs.probe({ action: "paletteDropOn", item: `.palette-item[data-item="${rel}"]`, on: '.box-frame[data-box="main"]' });
    await editedTo(graph, (t) => t.includes(`      pal${n}: { tree: ${rel} }\n`));
    await until("its ports, from fw check", () => graphCount(gs, `[data-port="pal${n}.x"]`), (c) => c === 1);
    assert.equal(await graphCount(gs, `[data-port="pal${n}.status"]`), 1, "the built-in status");
    assert.equal(await graphCount(gs, `.react-flow__node[data-id="pal${n}"] .tree-icon`), 1);
    assert.ok(await gs.probe({ action: "drag", from: '[data-port="t.tick"] .react-flow__handle', to: `[data-port="pal${n}.x"] .react-flow__handle` }));
    await editedTo(graph, (t) => t.includes(`  - t.tick -> pal${n}.x\n`));
    // A second drop of the same file: the name is taken
    await gs.probe({ action: "paletteDropOn", item: `.palette-item[data-item="${rel}"]`, on: '.box-frame[data-box="main"]' });
    await editedTo(graph, (t) => t.includes(`      pal${n}_1: { tree: ${rel} }\n`));
    // A tree file made meanwhile shows without a build
    treeFile(TREE, `late${n}`);
    await until("the new file", () => graphCount(gs, `.palette-item[data-item="trees/late${n}.tree.yaml"]`), (c) => c === 1);
    fs.rmSync(path.join(root, "graphs", "trees", `late${n}.tree.yaml`));
    await until("and gone", () => graphCount(gs, `.palette-item[data-item="trees/late${n}.tree.yaml"]`), (c) => c === 0);
  });

  test("Replace offers the tree files by their interface, and a behavior block can be replaced", async () => {
    const n = ++counter;
    const rel = `trees/rep${n}.tree.yaml`;
    treeFile(TREE, `rep${n}`);
    treeFile(TREE.replace("fw/int32", "fw/bool"), `other${n}`);
    treeFile("version: 1\nroot: [\n", `broken${n}`);
    const { graph, gs } = await openGraph(GRAPH_HEAD + "      t: { driver: ticker }\n      s: { algorithm: scale }\nedges:\n  - t.tick -> s.x\n");
    await until("the manifest's ports", () => graphCount(gs, '[data-port="s.gain"]'), (c) => c === 1);
    let offered: ReplaceCandidate[] = [];
    gs.pickBlock = async (_, candidates) => {
      offered = candidates;
      return candidates.find((c) => c.name === rel);
    };
    await vscode.commands.executeCommand("fw.replaceBlock", { node: "s" });
    assert.equal(offered.find((c) => c.name === rel)?.why, null, "the same x");
    assert.equal(offered.find((c) => c.name === rel)?.key, "tree");
    assert.match(offered.find((c) => c.name === `trees/other${n}.tree.yaml`)!.why!, /'x' is fw\/bool on it, and carries fw\/int32 here/);
    assert.match(offered.find((c) => c.name === `trees/broken${n}.tree.yaml`)!.why!, /fw check could not read it/);
    await editedTo(graph, (t) => t.includes(`      s: { tree: ${rel} }\n`));
    // And back: the tree's x is what is wired
    await until("the tree's ports", () => graphCount(gs, '[data-port="s.status"]'), (c) => c === 1);
    gs.pickBlock = async (_, candidates) => {
      offered = candidates;
      return candidates.find((c) => c.name === "tally");
    };
    await vscode.commands.executeCommand("fw.replaceBlock", { node: "s" });
    assert.equal(offered.some((c) => c.name === rel), false, "not itself");
    await editedTo(graph, (t) => t.includes("      s: { algorithm: tally }\n"));
  });

  test("the graph's New block makes an empty tree file and opens it; the tree's writes a BT algorithm", async () => {
    const graph = vscode.Uri.file(path.join(root, "graphs", `g${++counter}.graph.yaml`));
    fs.writeFileSync(graph.fsPath, "version: 1\nros_distro: humble\n");
    await vscode.commands.executeCommand("vscode.openWith", graph, "fw.graph");
    const a = await api();
    const gs = (await until("the graph session", () => a.session(graph)))!;
    await until("the button", () => gs.probe({ action: "count", selector: "#new-block" }), (n) => n === 1);
    gs.pickKind = async () => "tree";
    gs.ask = async () => "fresh";
    assert.equal(await gs.probe({ action: "click", selector: "#new-block" }), true);
    const file = vscode.Uri.file(path.join(root, "graphs", "trees", "fresh.tree.yaml"));
    const ts = (await until("its tab", () => a.trees!.session(file)))!;
    assert.equal(fs.readFileSync(file.fsPath, "utf8"), "version: 1\n");
    await until("an empty tree", () => count(ts, "#tree-empty"), (n) => n === 1);
    await vscode.commands.executeCommand("vscode.openWith", graph, "fw.graph");
    await until("the graph again", () => gs.probe({ action: "count", selector: "#new-block" }), (n) => n === 1);
    await gs.probe({ action: "click", selector: "#new-block" });
    await until("refused", () => gs.probe({ action: "text", selector: "#edit-error" }), (t) => /was not written: it exists/.test(String(t)));
    gs.ask = async () => "no/slash";
    await gs.probe({ action: "click", selector: "#new-block" });
    await until("refused", () => gs.probe({ action: "text", selector: "#edit-error" }), (t) => /cannot be a tree file's name/.test(String(t)));

    const { session } = await openTree(TREE);
    await paletteReady(session);
    const opened: string[] = [];
    session.openFile = async (f) => void opened.push(f);
    session.pickLeafKind = async () => "bt_condition";
    session.ask = async () => "is_clear";
    assert.equal(await session.probe({ action: "click", selector: "#new-block" }), true);
    const leaf = path.join(root, "algorithms", "is_clear", "is_clear.cpp");
    await until("the file opens", () => opened.length, (n) => n === 1);
    assert.equal(fs.realpathSync(opened[0]), fs.realpathSync(leaf));
    assert.match(fs.readFileSync(leaf, "utf8"), /FW_REGISTER_BT_CONDITION\(is_clear\);/);
    await session.probe({ action: "click", selector: "#new-block" });
    await until("refused", () => session.probe({ action: "text", selector: "#edit-error" }), (t) => /was not written: .*exists/.test(String(t)));
    session.pickLeafKind = async () => "bt_action";
    session.ask = async () => "positive";  // in the manifest: a second one would stop the build
    await session.probe({ action: "click", selector: "#new-block" });
    await until("refused", () => session.probe({ action: "text", selector: "#edit-error" }), (t) => /a block 'positive' already/.test(String(t)));
    assert.equal(opened.length, 1);
  });

  test("Export as BehaviorTree.CPP XML saves first and writes the file; Import asks before it overwrites", async () => {
    const { uri, session } = await openTree(TREE);
    const a = await api();
    const bt = a.btXml!;
    const n = counter;
    const told: string[] = [];
    const confirmed: string[] = [];
    let answer = true;
    let defaultPath = "";
    const out = path.join(root, `out${n}.xml`);
    bt.notify = async (m) => { told.push(m); return undefined; };
    bt.fail = async (m) => { told.push(`failed: ${m}`); };
    bt.confirm = async (m) => { confirmed.push(m); return answer; };
    bt.pickSave = async (d) => { defaultPath = d; return out; };
    await named(session);
    const edit = new vscode.WorkspaceEdit();
    edit.insert(uri, new vscode.Position(0, 0), "# unsaved\n");
    await vscode.workspace.applyEdit(edit);
    await vscode.commands.executeCommand("fw.exportBtXml");
    await until("written", () => told.length, (c) => c === 1);
    assert.deepEqual(told, [`Wrote ${out}.`]);
    assert.match(confirmed[0], /unsaved changes/);
    assert.equal((await vscode.workspace.openTextDocument(uri)).isDirty, false, "saved first");
    assert.equal(defaultPath, uri.fsPath.replace(/\.tree\.yaml$/, ".xml"));
    assert.match(fs.readFileSync(out, "utf8"), /<BehaviorTree ID="t\d+"/);

    // Into a folder of graphs/, from the tree tab's project
    const dir = path.join(root, "graphs", `imp${n}`);
    fs.mkdirSync(dir, { recursive: true });
    let folders: string[] = [];
    bt.pickXml = async () => out;
    bt.pickFolder = async (list) => { folders = list; return `graphs/imp${n}`; };
    told.length = 0;
    confirmed.length = 0;
    await vscode.commands.executeCommand("fw.importBtXml");
    await until("imported", () => told.length, (c) => c === 1);
    assert.ok(folders.includes("graphs") && folders.includes(`graphs/imp${n}`) && folders.includes("graphs/trees"), JSON.stringify(folders));
    assert.equal(told[0], `Imported 1 tree file into graphs/imp${n}.`);
    const imported = path.join(dir, `${path.basename(uri.fsPath)}`);
    assert.ok(fs.existsSync(imported), imported);
    fs.writeFileSync(imported, "mine\n");
    // It is there: asked, and No leaves it
    answer = false;
    await vscode.commands.executeCommand("fw.importBtXml");
    await until("asked", () => confirmed.length, (c) => c === 1);
    assert.match(confirmed[0], new RegExp(`Overwrite this tree file\\? imp${n}/`));
    await settled();
    assert.equal(fs.readFileSync(imported, "utf8"), "mine\n");
    assert.equal(told.length, 1, "nothing more said");
    answer = true;
    await vscode.commands.executeCommand("fw.importBtXml");
    await until("overwritten", () => told.length, (c) => c === 2);
    assert.match(fs.readFileSync(imported, "utf8"), /positive/);
  });
});
