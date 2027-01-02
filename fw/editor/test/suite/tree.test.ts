// The tree editor: a tree file on its own canvas
import assert from "node:assert/strict";
import * as crypto from "node:crypto";
import * as fs from "node:fs";
import * as path from "node:path";
import * as vscode from "vscode";
import type { LiveSample } from "../../shared/live_stats";
import type { LinePoint } from "../../shared/protocol";
import type { TreeStatsJson } from "../../shared/tree_live";
import type { ReplaceCandidate } from "../../src/block_ports";
import type { GraphEditor } from "../../src/graph_editor";
import type { TreeSession } from "../../src/tree_editor";
import type { TreeOperation } from "../../src/tree_operations";
import { boxStats } from "../samples";
import { installPackage, manifestBlock } from "./package";

const root = vscode.workspace.workspaceFolders![0]!.uri.fsPath;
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

function writeSetup() {
  fs.mkdirSync(path.dirname(setupScript), { recursive: true });
  // opt: packages installed apart from this workspace's own build, as from apt
  const prefixes = [process.env.FW_TEST_SAMPLE, path.join(root, "install"), path.join(root, "opt")]
    .filter(Boolean)
    .join(":");
  fs.writeFileSync(
    setupScript,
    `export PATH="${process.env.FW_BIN_DIR}:$PATH"\nexport AMENT_PREFIX_PATH="${prefixes}"\n`,
  );
}

async function api(): Promise<GraphEditor> {
  const ext = vscode.extensions.all.find((e) => e.packageJSON.name === "fw-graph-editor")!;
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
const named = (s: TreeSession) =>
  until(
    "names from fw check",
    () => s.probe({ action: "texts", selector: ".tree-name" }),
    (t) => Array.isArray(t) && t.length > 0 && !t.includes("…"),
  ) as Promise<string[]>;
const paletteReady = (s: TreeSession) =>
  until(
    "the palette",
    () => count(s, ".palette-item"),
    (c) => c > 0,
  );
const settled = () => new Promise((r) => setTimeout(r, 300));
// The details open folded (details_fold.tsx): opened once, they stay open for what is selected next
const BAR = "#details-toggle";
const barText = (s: TreeSession) => s.probe({ action: "text", selector: `${BAR} .details-toggle-name` });
async function openDetails(s: TreeSession) {
  await until(
    "the details bar",
    () => count(s, BAR),
    (n) => n === 1,
  );
  await s.probe({ action: "click", selector: `${BAR}[aria-expanded="false"]` });
}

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
    await until(
      "the cards",
      () => count(session!, ".tree-card"),
      (n) => n === 5,
    );
    assert.deepEqual(await named(session!), ["Sequence", "AlwaysSuccess", "positive", "Repeat", "AlwaysSuccess_2"]);
    assert.equal(await count(session!, ".react-flow__edge"), 4, "an edge to each child");
    const top = async (id: string) =>
      ((await session!.probe({ action: "rect", selector: card(id) })) as { y: number }).y;
    assert.ok(
      (await top("")) < (await top("0")) && (await top("2")) < (await top("2.0")),
      "children under their parent",
    );
    assert.match(
      String(await session!.probe({ action: "text", selector: card("1") })),
      /x ← "\{x\}"/,
      "a leaf's ports, from the manifest",
    );
    assert.deepEqual(session!.cspViolations, []);
  });

  test("a behavior block on the graph opens its tree file", async () => {
    const tree = treeFile(TREE, "from_graph");
    const graph = vscode.Uri.file(path.join(root, "graphs", `g${++counter}.graph.yaml`));
    fs.writeFileSync(
      graph.fsPath,
      "version: 1\nros_distro: humble\nboxes:\n  main:\n    blocks:\n      nav: { tree: trees/from_graph.tree.yaml }\n",
    );
    await vscode.commands.executeCommand("vscode.openWith", graph, "fw.graph");
    const a = await api();
    const gs = await until("the graph session", () => a.session(graph));
    await until(
      "the block",
      () => gs!.probe({ action: "count", selector: '.react-flow__node[data-id="nav"]' }),
      (n) => n === 1,
    );
    assert.equal(await gs!.probe({ action: "dblclick", selector: '.react-flow__node[data-id="nav"] .block' }), true);
    await until("the tree's tab", () => a.trees!.session(tree));
  });

  test("the palette has the built-in nodes and the BT algorithms; the graph's has no BT algorithm", async () => {
    const { session } = await openTree(TREE);
    await paletteReady(session);
    const items = (await session.probe({ action: "texts", selector: ".palette-item" })) as string[];
    for (const k of ["Sequence", "Repeat", "SubTree", "AlwaysSuccess", "positive"]) assert.ok(items.includes(k), k);
    const graph = vscode.Uri.file(path.join(root, "graphs", `g${++counter}.graph.yaml`));
    fs.writeFileSync(graph.fsPath, "version: 1\nros_distro: humble\nboxes:\n  main:\n    blocks: {}\n");
    await vscode.commands.executeCommand("vscode.openWith", graph, "fw.graph");
    const gs = await until("the graph session", async () => (await api()).session(graph));
    await until(
      "its palette",
      () => gs!.probe({ action: "count", selector: ".palette-item" }),
      (n) => (n as number) > 0,
    );
    const graphItems = (await gs!.probe({ action: "texts", selector: ".palette-item" })) as string[];
    assert.ok(graphItems.includes("tally") && !graphItems.includes("positive"), "BT algorithms only go in trees");
  });

  test("a drop writes the node with its name before the card it lands on; Delete takes it out with its children", async () => {
    const { uri, session } = await openTree(TREE);
    await paletteReady(session);
    await named(session);
    await session.probe({ action: "paletteDropOn", item: '.palette-item[data-item="AlwaysSuccess"]', on: card("1") });
    let text = await editedTo(uri, (t) => t.includes("AlwaysSuccess_3"));
    assert.equal(
      text,
      TREE.replace("      - positive:", "      - AlwaysSuccess: { name: AlwaysSuccess_3 }\n      - positive:"),
    );
    await until(
      "the new card",
      () => count(session, ".tree-card"),
      (n) => n === 6,
    );
    // Its children go with it
    await named(session);
    assert.equal(await session.probe({ action: "click", selector: card("3") }), true);
    await settled();
    await session.probe({ action: "key", key: "Delete" });
    text = await editedTo(uri, (t) => !t.includes("Repeat"));
    assert.equal(
      text,
      TREE.replace("      - positive:", "      - AlwaysSuccess: { name: AlwaysSuccess_3 }\n      - positive:").replace(
        "      - Repeat: { num_cycles: 2, child: { AlwaysSuccess: {} } }\n",
        "",
      ),
    );
    if (await undoIfFocused()) await editedTo(uri, (t) => t.includes("Repeat"));
  });

  test("edits asked for at once, and typing while fw makes them: all of it is in the file", async () => {
    const text = TREE.replace("root:", "blackboard:\n  flag: { type: fw/int32, init: 0 }\nroot:");
    const { uri, session } = await openTree(text);
    const edit = (op: TreeOperation) =>
      (session as unknown as { edit(ops: TreeOperation[]): Promise<boolean> }).edit([op]);
    // Nothing waits for fw check to name the nodes: fw names the one it writes, and a place is that of the text the
    // edit before it made
    const asked: Promise<unknown>[] = [
      session.add("AlwaysSuccess", [], 0),
      session.add("AlwaysSuccess", [], 0),
      edit({ op: "set_node", node: "3", key: "name", value: "first" }),
      edit({ op: "connect", node: "first", port: "x", key: "flag" }),
      edit({ op: "rename_key", from: "x", to: "goal" }),
      edit({ op: "move_node", node: "4", parent: ".", index: 0 }),
      edit({ op: "remove_nodes", nodes: ["1", "3"] }),
      edit({ op: "set_node", node: "0.0", key: "name", value: "inner" }),
    ];
    for (let i = 0; i < 20; i++) {
      for (let done = false; !done;) {
        const typed = new vscode.WorkspaceEdit();
        typed.insert(uri, new vscode.Position(0, 0), `# typed ${i}\n`);
        done = await vscode.workspace.applyEdit(typed);
      }
      await new Promise((later) => setTimeout(later, i));
    }
    assert.deepEqual((await Promise.all(asked)).slice(2), Array(6).fill(true));
    assert.equal(
      await textOf(uri),
      [...Array(20).keys()].reduce((below, i) => `# typed ${i}\n${below}`, "") +
        text.slice(0, text.indexOf("      - ")).replace("  x:", "  goal:") +
        "      - Repeat: { num_cycles: 2, child: { AlwaysSuccess: { name: inner } } }\n" +
        "      - AlwaysSuccess: { name: AlwaysSuccess_3 }\n" +
        '      - positive: { x: "{flag}", name: first }\n',
    );
  });

  test("what fw refuses leaves the file as it is and says why on the canvas, until the next edit takes", async () => {
    const { uri, session } = await openTree(TREE);
    await named(session);
    const shown = () => session.probe({ action: "text", selector: "#edit-error" });
    await session.add("Sequence", [0], 0);
    await until("the reason", shown, (t) => String(t).includes("AlwaysSuccess is a leaf: it has no children"));
    assert.equal(await textOf(uri), TREE);
    await session.add("AlwaysFailure", [], 3);
    await until("no reason", shown, (t) => t === null);
    assert.equal(await textOf(uri), `${TREE}      - AlwaysFailure: { name: AlwaysFailure }\n`);
  });

  test("dragging a card moves it, its text kept; the properties panel sets a parameter", async () => {
    const { uri, session } = await openTree(TREE);
    await named(session);
    await session.probe({ action: "click", selector: ".react-flow__controls-fitview" });
    await settled();
    assert.equal(await session.probe({ action: "drag", from: card("2"), to: card("0") }), true);
    await editedTo(uri, (t) => t.indexOf("Repeat") < t.indexOf("- AlwaysSuccess: {}"));
    assert.equal(
      await textOf(uri),
      TREE.replace("      - AlwaysSuccess: {}\n", "")
        .replace("      - Repeat: { num_cycles: 2, child: { AlwaysSuccess: {} } }\n", "")
        .replace(
          "    children:\n",
          "    children:\n      - Repeat: { num_cycles: 2, child: { AlwaysSuccess: {} } }\n      - AlwaysSuccess: {}\n",
        ),
    );
    await until(
      "the moved card",
      () => session.probe({ action: "text", selector: `${card("0")} .tree-kind` }),
      (t) => t === "Repeat",
    );
    // A built-in opens nothing on a double-click: a click shows its details with no wait for one
    await openDetails(session);
    const pressed = Date.now();
    assert.equal(await session.probe({ action: "click", selector: card("0") }), true);
    await until(
      "its panel",
      () => count(session, "#field-num_cycles"),
      (n) => n === 1,
    );
    assert.ok(Date.now() - pressed < 150, `a built-in's details waited ${Date.now() - pressed} ms`);
    await session.probe({ action: "type", selector: "#field-num_cycles", text: "5", end: "Enter" });
    await editedTo(uri, (t) => t.includes("num_cycles: 5"));
  });

  test("the details are folded under a bar that says whose they are; opened, they stay open for what is selected next", async () => {
    const { session } = await openTree(TREE);
    await named(session);
    const says = (what: string) =>
      until(
        `the bar of ${what}`,
        () => barText(session),
        (t) => t === what,
      );
    const panels = () => count(session, "#tree-side .details");
    await says("tick and sync");
    assert.equal(await session.probe({ action: "click", selector: card("1") }), true);
    await says("positive");
    assert.equal(await panels(), 0, "a click covers nothing");
    await openDetails(session);
    await until(
      "its details",
      () => session.probe({ action: "text", selector: "#tree-details .tree-details-kind" }),
      (t) => String(t).startsWith("positive"),
    );
    assert.equal(await count(session, `${BAR} .details-toggle-name`), 0, "open, the panel says it");
    assert.equal(await session.probe({ action: "click", selector: card("2") }), true);
    await until(
      "the next one's",
      () => session.probe({ action: "text", selector: "#tree-details .tree-details-kind" }),
      (t) => String(t).startsWith("Repeat"),
    );
    await session.probe({ action: "click", selector: BAR });
    await says("Repeat");
    assert.equal(await panels(), 0);
    assert.equal(await count(session, `${card("2")}.selected`), 1, "folded, it is still selected");
  });

  test("a SubTree opens its tree file and a BT algorithm its source; a parse error keeps the last tree", async () => {
    treeFile("version: 1\nroot:\n  AlwaysSuccess: {}\n", "leafy");
    const { uri, session } = await openTree(
      TREE.replace("      - AlwaysSuccess: {}\n", "      - SubTree: { tree: trees/leafy.tree.yaml }\n"),
    );
    await until(
      "the cards",
      () => count(session, ".tree-card"),
      (n) => n === 5,
    );
    assert.equal(await session.probe({ action: "dblclick", selector: card("0") }), true);
    const a = await api();
    await until("the SubTree's tab", () =>
      a.trees!.session(vscode.Uri.file(path.join(root, "graphs", "trees", "leafy.tree.yaml"))),
    );
    const told: string[] = [];
    session.tell = (m) => void told.push(m);
    await vscode.commands.executeCommand("vscode.openWith", uri, "fw.tree"); // back to it: a tab behind does not answer
    await until(
      "the cards again",
      () => count(session, ".tree-card"),
      (n) => n === 5,
    );
    // A double-click opens the source: its first click selects, and opens no details
    await openDetails(session);
    assert.equal(await session.probe({ action: "click", selector: card("1") }), true);
    assert.equal(await session.probe({ action: "dblclick", selector: card("1") }), true);
    await new Promise((r) => setTimeout(r, 600));
    assert.equal(await count(session, `${card("1")}.selected`), 1);
    assert.equal(await count(session, "#tree-details"), 0, "a double-click opens no details");
    // A click on what a double-click opens does not wait for one either: its details come at once, every time
    for (const c of ["2", "1"]) {
      const pressed = Date.now();
      assert.equal(await session.probe({ action: "click", selector: card(c) }), true);
      await until(
        "its details",
        () => count(session, "#tree-details"),
        (n) => n === 1,
      );
      assert.ok(Date.now() - pressed < 150, `card ${c}'s details waited ${Date.now() - pressed} ms`);
    }
    // Its source, where the manifest says: here, outside this workspace, so it says so
    await until(
      "the source",
      () =>
        vscode.window.visibleTextEditors.some((e) => e.document.fileName.endsWith("positive.cpp"))
          ? "open"
          : told.join(),
      (v) => v === "open" || v.includes(path.join("algorithms", "positive", "positive.cpp")),
    );
    await vscode.commands.executeCommand("vscode.openWith", uri, "fw.tree");
    // A YAML error: the banner, the last tree still drawn
    const doc = await vscode.workspace.openTextDocument(uri);
    const edit = new vscode.WorkspaceEdit();
    edit.insert(uri, new vscode.Position(doc.lineCount, 0), "  bad: [\n");
    await vscode.workspace.applyEdit(edit);
    await until(
      "the banner",
      () => count(session, "#parse-error"),
      (n) => n === 1,
    );
    assert.equal(await count(session, ".tree-card"), 5);
  });

  test("what fw check says of a node marks its card", async () => {
    const { session } = await openTree(
      TREE.replace("      - AlwaysSuccess: {}\n", "      - Repeat: { child: { AlwaysSuccess: {} } }\n"),
    );
    await until(
      "the mark",
      () => count(session, ".tree-marked"),
      (n) => n >= 1,
    );
    assert.match(String(await session.probe({ action: "text", selector: "#tree-problems" })), /error/);
    // The list says each one; choosing a row selects the card it names
    assert.equal(await count(session, "#tree-problems-list"), 0);
    assert.equal(await session.probe({ action: "click", selector: "#tree-problems" }), true);
    const rows = await count(session, "#tree-problems-list .problem");
    assert.ok(rows >= 1, `rows: ${rows}`);
    assert.equal(await count(session, ".react-flow__node.selected"), 0);
    assert.equal(await session.probe({ action: "click", selector: "#tree-problems-list .problem" }), true);
    await until(
      "the named card selected",
      () => count(session, ".react-flow__node.selected .tree-marked"),
      (n) => n >= 1,
    );
  });

  // ---- The data view ----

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
    await until(
      "the data view",
      () => count(opened.session, "#data-view .data-card"),
      (n) => n === 2,
    );
    return opened;
  }

  test("the data view draws the leaves, the keys and their wires; the selection goes along when the view changes", async () => {
    const { session } = await openTree(DATA_TREE);
    await paletteReady(session);
    await named(session);
    assert.equal(await session.probe({ action: "click", selector: card("0") }), true);
    await settled();
    assert.equal(await session.probe({ action: "click", selector: "#view-data" }), true);
    await until(
      "the data view",
      () => count(session, "#data-view .data-card"),
      (n) => n === 2,
    );
    assert.deepEqual(await session.probe({ action: "texts", selector: ".data-key-name" }), ["▶ x", "flag"]);
    assert.equal(
      await count(session, "#data-view .react-flow__edge:not(.edge-lit):not(.edge-raised)"),
      1,
      "x is read by the first positive",
    );
    assert.equal(
      await count(session, "#data-view .react-flow__edge.edge-lit"),
      1,
      "the selected card's wire comes forward",
    );
    assert.equal(await count(session, `${node("0")}.selected`), 1, "selected in the control view, selected here");
    assert.equal(await barText(session), "positive");
    assert.deepEqual(session.cspViolations, []);
  });

  test("the wires of one key that lie on each other are selected in turn by clicks there, each named by its card", async () => {
    const { session } = await openTree(
      DATA_TREE.replace("name: p2 }", 'name: p2, x: "{x}" }\n      - positive: { name: p3, x: "{x}" }'),
    );
    await paletteReady(session);
    await named(session);
    assert.equal(await session.probe({ action: "click", selector: "#view-data" }), true);
    const lines = (await until(
      "the wires",
      () => session.probe({ action: "lines" }),
      (l) => Object.keys(l as object).length === 3,
    )) as Record<string, LinePoint[]>;
    await session.probe({ action: "click", selector: ".react-flow__controls-fitview" });
    await settled();
    // Just out of the key they go together
    const from = ((await session.probe({ action: "lines" })) as typeof lines)[Object.keys(lines)[0]!];
    const { x, y } = from!.find((p) => p.on !== null)!;
    const hint = () => session.probe({ action: "text", selector: "#edge-hint" });
    const seen = new Set<string>();
    for (let i = 1; i <= 3; i++) {
      assert.equal(await session.probe({ action: "mouse", x, y, click: true }), true);
      const text = String(
        await until("the hint", hint, (t) => String(t).includes(`${i} of 3 lines here: click again for the next`)),
      );
      seen.add(text.replace(/\d of 3 .*/, ""));
      assert.equal(await count(session, "#data-view .react-flow__edge.selected"), 1);
    }
    assert.deepEqual([...seen].sort(), ["x → p2.x", "x → p3.x", "x → positive.x"]);
  });

  test("a port let go over empty space gets a key of its name; one of another type is refused", async () => {
    const { uri, session } = await dataView(
      DATA_TREE.replace("inputs:\n  x: { type: fw/int32, mode: trigger, queue: { depth: 1 } }\n", "").replace(
        'positive: { x: "{x}" }',
        "positive: {}",
      ),
    );
    const kinds = answer(session, ["implicit"]);
    // A wire to a key of another type does not take
    assert.equal(await session.probe({ action: "drag", from: handle("0", "in:x"), to: handle("key:flag", "r") }), true);
    await settled();
    assert.ok((await textOf(uri)).includes("positive: {}"), "the text is as it was");
    // Over empty space: the key x, written as the port's connection, placed where it was let go
    assert.equal(await session.probe({ action: "dragBy", from: handle("0", "in:x"), dx: -260, dy: 0 }), true);
    await editedTo(uri, (t) => t.includes('positive: { x: "{x}" }'));
    await until(
      "the new key",
      () => count(session, node("key:x")),
      (n) => n === 1,
    );
    const layout = path.join(path.dirname(uri.fsPath), path.basename(uri.fsPath).replace(/\.yaml$/, ".layout.json"));
    await until("the layout file", () =>
      fs.existsSync(layout) ? (JSON.parse(fs.readFileSync(layout, "utf8")).nodes["key:x"] ?? null) : null,
    );
    assert.deepEqual(kinds, ["The new key 'x' for x"], "what kind of key: asked once (C6)");
  });

  // ---- The tree's interface ----

  // Answers the tab's questions in order, input boxes and pickers alike; what was asked is kept
  function answer(s: TreeSession, answers: (string | undefined)[]): string[] {
    const asked: string[] = [];
    const next = async (q: string) => (asked.push(q), answers.shift());
    s.askChecked = (prompt) => next(prompt);
    s.pick = ((title: string) => next(title)) as TreeSession["pick"];
    s.pickType = (title) => next(title);
    return asked;
  }

  test("+ input and + output write the header by questions (C1); an input's panel sets its mode, queue and init (C2)", async () => {
    const { uri, session } = await dataView(DATA_TREE);
    answer(session, ["goal", "fw/int32", "trigger", "4", "drop_oldest"]);
    assert.equal(await session.probe({ action: "click", selector: ".tree-toolbar .add-input" }), true);
    await editedTo(uri, (t) =>
      t.includes(
        "  x: { type: fw/int32, mode: trigger, queue: { depth: 1 } }\n" +
          "  goal: { type: fw/int32, mode: trigger, queue: { depth: 4, policy: drop_oldest } }\n",
      ),
    );
    await until(
      "its key card",
      () => session.probe({ action: "text", selector: node("key:goal") }),
      (t) => /▶ goal/.test(String(t)),
    );
    answer(session, ["cmd", "fw/bool"]);
    assert.equal(await session.probe({ action: "click", selector: ".tree-toolbar .add-output" }), true);
    await editedTo(uri, (t) => t.includes("outputs:\n  cmd: { type: fw/bool }\nroot:"));
    await until(
      "its key card",
      () => session.probe({ action: "text", selector: node("key:cmd") }),
      (t) => /◀ cmd/.test(String(t)),
    );
    // A name taken is refused in the input box; a cancel writes nothing
    const before = await textOf(uri);
    answer(session, [undefined]);
    assert.equal(await session.probe({ action: "click", selector: ".tree-toolbar .add-input" }), true);
    await settled();
    assert.equal(await textOf(uri), before);
    // The panel: latest takes the queue away, init is then set; wake asks for its queue and takes init away
    assert.equal(await session.probe({ action: "click", selector: node("key:x") }), true);
    await openDetails(session);
    await until(
      "its panel",
      () => count(session, "#field-key-mode"),
      (n) => n === 1,
    );
    assert.equal(await count(session, "#field-key-depth"), 1, "a trigger input shows its queue");
    await session.probe({ action: "select", selector: "#field-key-mode", value: "latest" });
    await editedTo(uri, (t) => t.includes("  x: { type: fw/int32, mode: latest }\n"));
    await until(
      "init in the panel",
      () => count(session, "#field-key-init"),
      (n) => n === 1,
    );
    await session.probe({ action: "type", selector: "#field-key-init", text: "5", end: "Enter" });
    await editedTo(uri, (t) => t.includes("  x: { type: fw/int32, mode: latest, init: 5 }\n"));
    const asked = answer(session, ["2", "drop_newest"]);
    await session.probe({ action: "select", selector: "#field-key-mode", value: "wake" });
    await editedTo(uri, (t) =>
      t.includes("  x: { type: fw/int32, mode: wake, queue: { depth: 2, policy: drop_newest } }\n"),
    );
    assert.equal(asked.length, 2, "the queue's depth and policy");
    await until(
      "the queue in the panel",
      () => count(session, "#field-key-depth"),
      (n) => n === 1,
    );
    await session.probe({ action: "type", selector: "#field-key-depth", text: "3", end: "Enter" });
    await editedTo(uri, (t) => t.includes("queue: { depth: 3, policy: drop_newest }"));
    await session.probe({ action: "type", selector: "#field-key-depth", text: "0", end: "Enter" });
    await until(
      "refused",
      () => session.probe({ action: "text", selector: "#edit-error" }),
      (t) => /1 or more/.test(String(t)),
    );
    // Its type, chosen from fw's types, is the tree's interface: asked first
    const confirmed: string[] = [];
    session.confirm = async (m) => (confirmed.push(m), true);
    const offered: unknown[] = [];
    session.pickType = async (title, _types, now) => (offered.push(title, now), "fw/int64");
    assert.equal(await session.probe({ action: "click", selector: "#field-key-type" }), true);
    await editedTo(uri, (t) => t.includes("  x: { type: fw/int64, mode: wake"));
    assert.deepEqual(offered, ["The type of key 'x'", "fw/int32"], "the list begins at the one it has");
    assert.match(confirmed.join(), /interface/);
    assert.deepEqual(session.cspViolations, []);
  });

  test("a key's role: blackboard to output and input to blackboard, asked first (C3); removing an output asks too (C4)", async () => {
    const { uri, session } = await dataView(DATA_TREE);
    const confirmed: string[] = [];
    let yes = true;
    session.confirm = async (m) => (confirmed.push(m), yes);
    answer(session, []);
    assert.equal(await session.probe({ action: "click", selector: node("key:flag") }), true);
    await openDetails(session);
    await until(
      "its panel",
      () => count(session, "#field-key-role"),
      (n) => n === 1,
    );
    await session.probe({ action: "select", selector: "#field-key-role", value: "outputs" });
    await editedTo(
      uri,
      (t) => t.includes("outputs:\n  flag: { type: fw/bool }\nroot:") && t.includes("blackboard: {}"),
    );
    assert.match(confirmed.pop()!, /becomes one of this tree's outputs/);
    assert.equal(await session.probe({ action: "click", selector: node("key:x") }), true);
    await until(
      "its panel",
      () => session.probe({ action: "text", selector: "#key-details .tree-details-class" }),
      (t) => t === "inputs",
    );
    await session.probe({ action: "select", selector: "#field-key-role", value: "blackboard" });
    await editedTo(uri, (t) => t.includes("inputs: {}") && t.includes("blackboard:\n  x: { type: fw/int32 }\n"));
    assert.match(confirmed.pop()!, /is one of this tree's inputs/);
    // Removing an output: asked; a no keeps it
    await until(
      "the output",
      () => count(session, node("key:flag")),
      (n) => n === 1,
    );
    assert.equal(await session.probe({ action: "click", selector: node("key:flag") }), true);
    await settled();
    yes = false;
    await session.probe({ action: "key", key: "Delete" });
    await until(
      "asked",
      () => confirmed.length,
      (n) => n === 1,
    );
    await settled();
    assert.ok((await textOf(uri)).includes("  flag: { type: fw/bool }"));
    yes = true;
    await session.probe({ action: "key", key: "Delete" });
    await editedTo(uri, (t) => !t.includes("flag"));
    assert.match(confirmed.join(), /removing it changes the tree's interface/);
  });

  test("a port let go over empty space can be a tree input: its questions, and sync: with the first sync input (C6, C5)", async () => {
    const { uri, session } = await dataView(
      DATA_TREE.replace("inputs:\n  x: { type: fw/int32, mode: trigger, queue: { depth: 1 } }\n", "").replace(
        'positive: { x: "{x}" }',
        "positive: {}",
      ),
    );
    const asked = answer(session, ["inputs", "sync", "slop", "10ms"]);
    assert.equal(await session.probe({ action: "dragBy", from: handle("0", "in:x"), dx: -260, dy: 0 }), true);
    await editedTo(
      uri,
      (t) =>
        t.includes("inputs:\n  x: { type: fw/int32, mode: sync }\n") &&
        t.includes('positive: { x: "{x}" }') &&
        t.includes("sync: { slop: 10ms }\nroot:"),
    );
    assert.equal(asked.length, 4, "the port's type is not asked");
    await until(
      "an input's key card",
      () => session.probe({ action: "text", selector: node("key:x") }),
      (t) => /▶ x/.test(String(t)),
    );
  });

  test("with nothing selected the details are the tree's tick and sync (C5); fw check's sync error opens them there", async () => {
    const { uri, session } = await openTree(`version: 1
inputs:
  a: { type: fw/int32, mode: sync }
  b: { type: fw/int32, mode: sync }
root:
  AlwaysSuccess: {}
`);
    await until(
      "the bar of the settings",
      () => barText(session),
      (t) => t === "tick and sync",
    );
    assert.equal(await count(session, "#tree-settings"), 0, "folded");
    await until(
      "fw check's error",
      () => count(session, "#tree-problems"),
      (n) => n === 1,
    );
    assert.equal(await session.probe({ action: "click", selector: "#tree-problems" }), true);
    await until(
      "the list",
      () => count(session, "#tree-problems-list .problem"),
      (n) => n > 0,
    );
    assert.equal(await session.probe({ action: "click", selector: "#tree-problems-list .problem" }), true);
    await until(
      "the setting lit",
      () => count(session, "#tree-settings .tree-setting-lit #field-sync-slop"),
      (n) => n === 1,
    );
    assert.equal(await count(session, "#sync-needed"), 1);
    await session.probe({ action: "type", selector: "#field-sync-slop", text: "10ms", end: "Enter" });
    await editedTo(uri, (t) => t.includes("sync: { slop: 10ms }\nroot:"));
    await until(
      "no error",
      () => count(session, "#tree-problems"),
      (n) => n === 0,
    );
    assert.equal(await session.probe({ action: "click", selector: "#field-sync-exact" }), true);
    await editedTo(uri, (t) => t.includes("sync: { exact: true }\n"));
    await session.probe({ action: "type", selector: "#field-tick-period", text: "100", end: "Enter" });
    await until(
      "refused",
      () => session.probe({ action: "text", selector: "#edit-error" }),
      (t) => /tick period: a duration/.test(String(t)),
    );
    await session.probe({ action: "type", selector: "#field-tick-period", text: "100ms", end: "Enter" });
    await editedTo(uri, (t) => t.includes("tick: { period: 100ms }\nroot:"));
    // The last sync input made latest: sync: goes with it
    await until("the key", () => session.probe({ action: "click", selector: "#view-data" }));
    await until(
      "the data view",
      () => count(session, node("key:a")),
      (n) => n === 1,
    );
    for (const k of ["a", "b"]) {
      assert.equal(await session.probe({ action: "click", selector: node(`key:${k}`) }), true);
      await until(
        "its panel",
        () => count(session, "#field-key-mode"),
        (n) => n === 1,
      );
      answer(session, [""]);
      await session.probe({ action: "select", selector: "#field-key-mode", value: "latest" });
      await editedTo(uri, (t) => t.includes(`  ${k}: { type: fw/int32, mode: latest }`));
    }
    await editedTo(uri, (t) => !t.includes("sync:"));
  });

  test("a key's panel renames it everywhere; Delete takes a key with its wires", async () => {
    const { uri, session } = await dataView(
      DATA_TREE.replace("positive: { name: p2 }", 'positive: { name: p2, x: "{flag}" }'),
    );
    assert.equal(await session.probe({ action: "click", selector: node("key:flag") }), true);
    await openDetails(session);
    await until(
      "its panel",
      () => count(session, "#field-key-name"),
      (n) => n === 1,
    );
    await session.probe({ action: "type", selector: "#field-key-name", text: "ready", end: "Enter" });
    await editedTo(
      uri,
      (t) => t.includes("  ready: { type: fw/bool") && t.includes('x: "{ready}"') && !t.includes("flag"),
    );
    // An input is the tree's interface: asked first
    const asked: string[] = [];
    session.confirm = async (m) => (asked.push(m), true);
    assert.equal(await session.probe({ action: "click", selector: node("key:x") }), true);
    await until(
      "its panel",
      () => session.probe({ action: "text", selector: "#key-details .tree-details-class" }),
      (t) => t === "inputs",
    );
    await session.probe({ action: "type", selector: "#field-key-name", text: "goal", end: "Enter" });
    await editedTo(uri, (t) => t.includes("  goal: { type: fw/int32") && t.includes('x: "{goal}"'));
    assert.match(asked.join(), /interface/);
    await until(
      "the renamed key",
      () => count(session, node("key:ready")),
      (n) => n === 1,
    );
    assert.equal(await session.probe({ action: "click", selector: node("key:ready") }), true);
    await settled();
    await session.probe({ action: "key", key: "Delete" });
    await editedTo(uri, (t) => !t.includes("ready"));
    assert.ok((await textOf(uri)).includes("blackboard: {}"), "the last key leaves an empty map");
  });

  test("a constant that can only be one of a few is chosen: an enum's names, true or false", async () => {
    const side = { name: "side", type: "side_pkg/Side" },
      on = { name: "on", type: "fw/bool" };
    const installed = installPackage(
      path.join(root, "opt"),
      "side_pkg",
      [manifestBlock("on_side", "algorithm", { bt_kind: "condition", inputs: [side, on] })],
      [],
      [{ name: "side_pkg/Side", wire: null, stamped: false, enum: ["ABOVE", "BELOW"] }],
    );
    try {
      const { uri, session } = await dataView(`version: 1
blackboard:
  flag: { type: fw/bool, init: false }
root:
  Sequence:
    children:
      - on_side: {}
      - on_side: { name: wrong, side: LEFT }
`);
      assert.equal(await session.probe({ action: "click", selector: node("0") }), true);
      await openDetails(session);
      const constant = async (port: string, offers: string[], value: string) => {
        await until(
          `${port}'s menu`,
          () => count(session, `#field-port-${port}`),
          (n) => n === 1,
        );
        await session.probe({ action: "select", selector: `#field-port-${port}`, value: "=" });
        await until(
          `the values of ${port}`,
          () => session.probe({ action: "texts", selector: `select#field-const-${port} option` }),
          (t) => JSON.stringify(t) === JSON.stringify(["(choose one)", ...offers]),
        );
        await session.probe({ action: "select", selector: `#field-const-${port}`, value });
        await editedTo(uri, (t) => t.includes(`${port}: ${value}`));
      };
      await constant("side", ["ABOVE", "BELOW"], "BELOW");
      await constant("on", ["true", "false"], "true");
      // What the file says stays shown, and says what is wrong with it
      await session.probe({ action: "click", selector: node("1") });
      await until(
        "a value the type does not have",
        () => session.probe({ action: "texts", selector: "#field-const-side option" }),
        (t) => String(t) === "(choose one),ABOVE,BELOW,LEFT: not a value of side_pkg/Side",
      );
      // A key's init
      await session.probe({ action: "click", selector: node("key:flag") });
      await until(
        "the init",
        () => session.probe({ action: "value", selector: "select#field-key-init" }),
        (v) => v === "false",
      );
      await session.probe({ action: "select", selector: "#field-key-init", value: "true" });
      await editedTo(uri, (t) => t.includes("flag: { type: fw/bool, init: true }"));
    } finally {
      installed.remove();
    }
  });

  test("a port's menu in its node's panel: a constant, a key, a new key; then + input makes that key an input", async () => {
    const { uri, session } = await dataView(DATA_TREE);
    assert.equal(await session.probe({ action: "click", selector: node("1") }), true);
    await openDetails(session);
    const menu = "#field-port-x";
    const choose = (value: string) => session.probe({ action: "select", selector: menu, value });
    const shows = (value: string) =>
      until(
        `the menu at '${value}'`,
        () => session.probe({ action: "value", selector: menu }),
        (v) => v === value,
      );
    await shows("");
    assert.deepEqual(await session.probe({ action: "texts", selector: `${menu} optgroup option` }), [
      "flag: fw/bool",
      "x: fw/int32",
    ]);
    const flag = (name: string) =>
      session.probe({ action: "attr", selector: `${menu} option[value="flag"]`, name }) as Promise<string | null>;
    assert.notEqual(await flag("disabled"), null, "a key of another type is greyed");
    assert.equal(await flag("title"), "x is fw/int32, key 'flag' is fw/bool");
    // A constant is typed under the menu: until then the file is as it was
    await choose("=");
    await until(
      "the constant's field",
      () => count(session, "#field-const-x"),
      (n) => n === 1,
    );
    assert.equal(await textOf(uri), DATA_TREE);
    await session.probe({ action: "type", selector: "#field-const-x", text: "3", end: "Enter" });
    await editedTo(uri, (t) => t.includes("positive: { name: p2, x: 3 }"));
    await until(
      "the value on the card",
      () => session.probe({ action: "text", selector: node("1") }),
      (t) => String(t).includes("x = 3"),
    );
    await shows("=");
    await choose("x");
    await editedTo(uri, (t) => t.includes('positive: { name: p2, x: "{x}" }'));
    await shows("x");
    assert.equal(await count(session, "#field-const-x"), 0);
    // A new key: its name is asked, then what kind it is. Not declared, it has the port's type
    const asked = answer(session, ["start", "implicit"]);
    await choose("+");
    await editedTo(uri, (t) => t.includes('positive: { name: p2, x: "{start}" }'));
    assert.deepEqual(asked, ["The name of the new key for x", "The new key 'start' for x"]);
    await until(
      "its key card",
      () => session.probe({ action: "text", selector: node("key:start") }),
      (t) => String(t).includes("fw/int32"),
    );
    // Offered as a new input, it becomes one by its name, with the type that it has
    const become = answer(session, ["start", "latest", ""]);
    assert.equal(await session.probe({ action: "click", selector: ".tree-toolbar .add-input" }), true);
    await editedTo(uri, (t) => t.includes("  start: { type: fw/int32, mode: latest }\n"));
    assert.equal(become.length, 3, "its name from a menu, its mode and its init; not its type");
    await shows("start");
    await choose("");
    await editedTo(uri, (t) => t.includes("positive: { name: p2 }"));
    assert.deepEqual(session.cspViolations, []);
  });

  test("a SubTree's panel connects its tree's inputs and resources: a resource of the port's name needs nothing written", async () => {
    const own = "resources:\n  grid: { type: fw/string }\n";
    treeFile(`version: 1\ninputs:\n  x: { type: fw/int32 }\n${own}root:\n  positive: { x: "{x}" }\n`, "ported");
    const { uri, session } = await openTree(
      DATA_TREE.replace("root:\n", `${own}  other: { type: fw/string }\n  count: { type: fw/int32 }\nroot:\n`).replace(
        "positive: { name: p2 }",
        "SubTree: { tree: trees/ported.tree.yaml, name: s }",
      ),
    );
    await paletteReady(session);
    await named(session);
    await openDetails(session);
    assert.equal(await session.probe({ action: "click", selector: card("1") }), true);
    await until(
      "its ports",
      () => session.probe({ action: "texts", selector: "#tree-details .palette-section" }),
      (t) => JSON.stringify(t) === '["inputs","resources"]',
    );
    const grid = "#field-port-grid";
    assert.deepEqual(await session.probe({ action: "texts", selector: `${grid} option` }), [
      "grid, by its name",
      "new resource…",
      "grid: fw/string",
      "other: fw/string",
      "count: fw/int32",
    ]);
    assert.notEqual(
      await session.probe({ action: "attr", selector: `${grid} option[value="count"]`, name: "disabled" }),
      null,
    );
    await session.probe({ action: "select", selector: grid, value: "other" });
    await editedTo(uri, (t) => t.includes('name: s, grid: "{other}" }'));
    const asked = answer(session, ["second"]);
    await session.probe({ action: "select", selector: grid, value: "+" });
    await editedTo(uri, (t) => t.includes("  second: { type: fw/string }\n") && t.includes('grid: "{second}"'));
    assert.deepEqual(asked, ["The name of the new resource for grid"]);
    await session.probe({ action: "select", selector: "#field-port-x", value: "x" });
    await editedTo(uri, (t) => t.includes('grid: "{second}", x: "{x}" }'));
  });

  test("a built-in node's key and its true or false are menus too; what is required has no way to none", async () => {
    const { uri, session } = await openTree(
      DATA_TREE.replace(
        "      - positive: { name: p2 }\n",
        "      - RunOnce: { child: { AlwaysSuccess: {} } }\n" +
          "      - SkipUnlessUpdated: { entry: x, child: { AlwaysSuccess: {} } }\n",
      ),
    );
    await paletteReady(session);
    await named(session);
    await openDetails(session);
    const value = (selector: string, is: string) =>
      until(
        `${selector} at '${is}'`,
        () => session.probe({ action: "value", selector }),
        (v) => v === is,
      );
    assert.equal(await session.probe({ action: "click", selector: card("1") }), true);
    await value("#field-then_skip", "true");
    await session.probe({ action: "select", selector: "#field-then_skip", value: "false" });
    await editedTo(uri, (t) => t.includes("then_skip: false"));
    await value("#field-then_skip", "false");
    await session.probe({ action: "select", selector: "#field-then_skip", value: "true" });
    await editedTo(uri, (t) => !t.includes("then_skip"));
    assert.equal(await session.probe({ action: "click", selector: card("2") }), true);
    await value("#field-port-entry", "x");
    assert.deepEqual(await session.probe({ action: "texts", selector: "#field-port-entry option" }), [
      "new key…",
      "flag: fw/bool",
      "x: fw/int32",
    ]);
    await session.probe({ action: "select", selector: "#field-port-entry", value: "flag" });
    await editedTo(uri, (t) => t.includes("SkipUnlessUpdated: { entry: flag,"));
  });

  // ---- What runs: the samples come as a box sends them, once in a while; no agent needed for that ----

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
    fs.writeFileSync(
      graph.fsPath,
      `version: 1\nros_distro: humble\nboxes:\n  main:\n    blocks:\n      nav: { tree: ${rootRel} }\n`,
    );
    await vscode.commands.executeCommand("vscode.openWith", graph, "fw.graph");
    const a = await api();
    const gs = (await until("the graph session", () => a.session(graph)))!;
    await until(
      "the block",
      () => gs.probe({ action: "count", selector: '.react-flow__node[data-id="nav"]' }),
      (c) => c === 1,
    );
    const stats = (at: number): LiveSample => {
      const tree: TreeStatsJson = {
        block: "nav",
        tree: rootRel,
        sha256: sha(rootText),
        files: [
          { path: rootRel, sha256: sha(rootText) },
          { path: subRel, sha256: sha(SUB) },
        ],
        tick_seq: 5,
        root: 1,
        root_running_ns: 2e9,
        snapshot_tick: 5,
        nodes: [
          {
            path: "Sequence",
            kind: "Sequence",
            status: 1,
            last_result: 1,
            last_tick: 5,
            ticks: 5,
            success: 0,
            failure: 0,
            running: 5,
            skipped: 0,
            missing_input: 0,
            bad_status: 0,
            exceptions: 0,
            exec_total_ns: 0,
            exec_max_ns: 0,
          },
          {
            path: "positive",
            kind: "positive",
            status: 2,
            last_result: 2,
            last_tick: 4,
            ticks: 4,
            success: 4,
            failure: 0,
            running: 0,
            skipped: 0,
            missing_input: 0,
            bad_status: 0,
            exceptions: 0,
            exec_total_ns: 4000,
            exec_max_ns: 2000,
          },
          {
            path: "s",
            kind: "SubTree",
            status: 1,
            last_result: 1,
            last_tick: 5,
            ticks: 5,
            success: 0,
            failure: 0,
            running: 5,
            skipped: 0,
            missing_input: 0,
            bad_status: 0,
            exceptions: 0,
            exec_total_ns: 0,
            exec_max_ns: 0,
          },
          {
            path: "s/positive",
            kind: "positive",
            status: 3,
            last_result: 3,
            last_tick: 5,
            ticks: 5,
            success: 0,
            failure: 5,
            running: 0,
            skipped: 0,
            missing_input: 0,
            bad_status: 0,
            exceptions: 0,
            exec_total_ns: 5000,
            exec_max_ns: 3000,
          },
        ],
        keys: [
          {
            name: "x",
            aliases: ["s/x"],
            type: "fw/int32",
            writes: 7,
            has_value: true,
            stamp: 1_500_000_000,
            value: "12",
          },
        ],
      };
      return { box: "main", pid: PID, state: "active", at, stats: boxStats({ trees: [tree] }) };
    };
    // Sent until stopped, as a box does: the agent's own idea of what runs may take one away meanwhile
    const timer = setInterval(() => gs.liveSample(stats(Date.now())), 200);
    return {
      a,
      gs,
      graph,
      rootUri,
      subUri: vscode.Uri.file(path.join(root, "graphs", subRel)),
      stop: () => clearInterval(timer),
    };
  }

  const status = (s: TreeSession, id: string) =>
    s.probe({ action: "attr", selector: `${card(id)} .tree-card`, name: "data-status" });

  test("a tab opened from the graph shows that instance running; a SubTree's tab its SubTree; it all goes when the box does", async () => {
    const r = await running();
    try {
      // The block on the graph: the root's colour and how long it runs
      await until(
        "the root on the graph",
        () => r.gs.probe({ action: "attr", selector: '.react-flow__node[data-id="nav"] .block', name: "data-root" }),
        (v) => v === "running",
      );
      assert.equal(await r.gs.probe({ action: "text", selector: "#running-nav" }), "RUNNING 2.0 s");
      assert.equal(
        await r.gs.probe({ action: "attr", selector: '.react-flow__node[data-id="nav"] .root-dot', name: "data-last" }),
        "running",
        "what the root returned last",
      );
      assert.equal(await r.gs.probe({ action: "count", selector: '.react-flow__node[data-id="nav"] .tree-icon' }), 1);
      assert.equal(await r.gs.probe({ action: "dblclick", selector: '.react-flow__node[data-id="nav"] .block' }), true);
      const tree = (await until("the tree's tab", () => r.a.trees!.session(r.rootUri)))!;
      await until(
        "bound",
        () => tree.bound,
        (b) => b?.instance === "nav" && b.graph === r.graph.fsPath,
      );
      await until(
        "its colours",
        () => status(tree, ""),
        (v) => v === "running",
      );
      assert.equal(await status(tree, "0"), "success");
      assert.equal(await count(tree, `${card("0")} .live-faded`), 1, "not ticked by the last tick: faded");
      assert.equal(await count(tree, `${card("")} .live-faded`), 0);
      assert.equal(await count(tree, '.live-dot[data-last="success"]'), 1);
      assert.match(String(await tree.probe({ action: "text", selector: "#tree-binding" })), /nav/);
      const title = `${path.basename(r.rootUri.fsPath)} — nav`;
      assert.ok(
        vscode.window.tabGroups.all.flatMap((g) => g.tabs).some((t) => t.label === title),
        `a tab titled ${title}`,
      );
      await until(
        "the key table",
        () => tree.probe({ action: "text", selector: '[data-key-row="x"]' }),
        (t) => /12/.test(String(t)) && /7/.test(String(t)),
      );
      assert.equal(await count(tree, "#live-stale"), 0);
      // The numbers of a node, in its panel
      assert.equal(await tree.probe({ action: "click", selector: card("0") }), true);
      await openDetails(tree);
      await until(
        "its numbers",
        () => tree.probe({ action: "text", selector: "#node-live" }),
        (t) => /success 4/.test(String(t)),
      );
      // This text is not what runs
      const doc = await vscode.workspace.openTextDocument(r.rootUri);
      const edit = new vscode.WorkspaceEdit();
      edit.insert(r.rootUri, new vscode.Position(doc.lineCount, 0), "# changed\n");
      await vscode.workspace.applyEdit(edit);
      await until(
        "the banner",
        () => count(tree, "#live-stale"),
        (n) => n === 1,
      );
      // The SubTree's tab: bound to nav/s, once the graph's check names that instance
      await vscode.commands.executeCommand("vscode.openWith", r.rootUri, "fw.tree");
      assert.equal(await tree.probe({ action: "dblclick", selector: card("1") }), true);
      const sub = (await until("the SubTree's tab", () => r.a.trees!.session(r.subUri)))!;
      await until(
        "bound to it",
        () => sub.bound?.instance,
        (i) => i === "nav/s",
      );
      await until(
        "its colours",
        () => status(sub, ""),
        (v) => v === "failure",
      );
      assert.equal(sub.liveView()?.keys.x?.slot, "x", "its x is the parent's x");
      // The box ends: nothing that runs is shown
      r.stop();
      r.gs.keepLive([]);
      await until(
        "gone",
        () => count(sub, "[data-status]"),
        (n) => n === 0,
      );
      await vscode.commands.executeCommand("vscode.openWith", r.rootUri, "fw.tree");
      await until(
        "gone here too",
        () => count(tree, "[data-status]"),
        (n) => n === 0,
      );
      assert.equal(await count(tree, "#key-table"), 0);
      await vscode.commands.executeCommand("vscode.openWith", r.graph, "fw.graph");
      await until(
        "and on the graph",
        () => r.gs.probe({ action: "count", selector: '.react-flow__node[data-id="nav"] .block[data-root]' }),
        (n) => n === 0,
      );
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
      // Once: two clicks in a row would be a double-click, which asks for no details. They open folded.
      await until(
        "the click",
        () => r.gs.probe({ action: "click", selector: '.react-flow__node[data-id="nav"]' }),
        (v) => v !== null,
      );
      await until(
        "the details bar",
        () => r.gs.probe({ action: "count", selector: "#details-toggle" }),
        (n) => n === 1,
      );
      await r.gs.probe({ action: "click", selector: '#details-toggle[aria-expanded="false"]' });
      await until(
        "live on the graph",
        () => r.gs.probe({ action: "count", selector: '[data-tap="nav._trace/publish"]' }),
        (n) => n === 1,
      );
      await r.gs.probe({ action: "click", selector: '[data-tap="nav._trace/publish"]' });
      await until(
        "asked",
        () => sent.find((m) => m.trace === "nav"),
        (m) => m !== undefined && m.publish === true && m.pid === PID,
      );
      // A key, in the SubTree's data view: it runs as the parent's x
      assert.equal(await r.gs.probe({ action: "dblclick", selector: '.react-flow__node[data-id="nav"] .block' }), true);
      const tree = (await until("the tree's tab", () => r.a.trees!.session(r.rootUri)))!;
      await until(
        "bound",
        () => tree.bound?.instance,
        (i) => i === "nav",
      );
      await until(
        "the page",
        () => count(tree, ".tree-card"),
        (n) => n === 3,
      );
      assert.equal(await tree.probe({ action: "click", selector: "#view-data" }), true);
      await until(
        "the key's value",
        () => tree.probe({ action: "text", selector: '[data-key-live="x"]' }),
        (t) => /12/.test(String(t)),
      );
      assert.equal(await tree.probe({ action: "click", selector: '.react-flow__node[data-id="key:x"]' }), true);
      await openDetails(tree);
      await until(
        "its switches",
        () => count(tree, '[data-tap="x/publish"]'),
        (n) => n === 1,
      );
      await tree.probe({ action: "click", selector: '[data-tap="x/publish"]' });
      await until(
        "asked",
        () => sent.find((m) => m.key === "nav/x"),
        (m) => m !== undefined && m.publish === true && m.record === false,
      );
      await tree.probe({ action: "click", selector: '[data-tap="x/record"]' });
      await until(
        "why not",
        () => tree.probe({ action: "text", selector: "#key-tap .tap-refused" }),
        (t) => /tap_record/.test(String(t)),
      );
      assert.equal(
        await tree.probe({ action: "attr", selector: '[data-tap="x/record"]', name: "disabled" }),
        "",
        "off until the box next starts",
      );
    } finally {
      r.a.agent.request = original;
      r.stop();
    }
  });
  // An installed package's sub-graph runs a tree of that package: opened from the instance it shows what that instance
  // runs, takes no edits, and what it records is written in the graph that places it
  test("an installed sub-graph's tree opens read-only from its instance, bound to what runs, its key taps written in the parent", async () => {
    const pkg = `bt_pkg${++counter}`;
    const share = path.join(root, "opt", "share", pkg);
    fs.mkdirSync(path.join(share, "subgraphs"), { recursive: true });
    fs.mkdirSync(path.join(share, "trees", "inner"), { recursive: true });
    fs.writeFileSync(path.join(share, "fw_manifest.json"), "{}");
    fs.writeFileSync(
      path.join(share, "subgraphs", "inst.subgraph.yaml"),
      "version: 1\nblocks:\n  t: { tree: trees/inner/t.tree.yaml }\nports:\n  inputs:\n    in: { to: t.x }\n",
    );
    // Its SubTree is named as its project names it, relative to graphs/: it is the package's too
    const INSTALLED = `version: 1
inputs:
  x: { type: fw/int32, mode: trigger, queue: { depth: 1 } }
root:
  Sequence:
    children:
      - positive: { x: "{x}" }
      - SubTree: { tree: trees/inner/leaf.tree.yaml, name: leaf, x: "{x}" }
`;
    const treePath = path.join(share, "trees", "inner", "t.tree.yaml");
    fs.writeFileSync(treePath, INSTALLED);
    const leafPath = path.join(share, "trees", "inner", "leaf.tree.yaml");
    fs.writeFileSync(leafPath, SUB);
    const treeUri = vscode.Uri.file(treePath);
    const graph = vscode.Uri.file(path.join(root, "graphs", `g${counter}.graph.yaml`));
    fs.writeFileSync(
      graph.fsPath,
      `version: 1\nros_distro: humble\nboxes:\n  main:\n    blocks:\n      slam: { subgraph: pkg://${pkg}/inst.subgraph.yaml }\n`,
    );
    const a = await api();
    const original = a.agent.request;
    const sent: Record<string, unknown>[] = [];
    a.agent.request = async (m) => {
      sent.push(m);
      return { ok: true };
    };
    let timer: ReturnType<typeof setInterval> | undefined;
    try {
      await vscode.commands.executeCommand("vscode.openWith", graph, "fw.graph");
      const gs = (await until("the graph session", () => a.session(graph)))!;
      await until(
        "the instance",
        () => gs.probe({ action: "count", selector: '.react-flow__node[data-id="slam"]' }),
        (c) => c === 1,
      );
      // Its sub-graph read: fw check names the behavior block inside it
      await until(
        "the instance's tree",
        () => gs.treeInstances.map((i) => i.instance),
        (i) => i.includes("slam__t"),
      );
      const node = (p: string, status: number) => ({
        path: p,
        kind: "X",
        status,
        last_result: status,
        last_tick: 3,
        ticks: 3,
        success: 0,
        failure: 0,
        running: 0,
        skipped: 0,
        missing_input: 0,
        bad_status: 0,
        exceptions: 0,
        exec_total_ns: 0,
        exec_max_ns: 0,
      });
      timer = setInterval(
        () =>
          gs.liveSample({
            box: "main",
            pid: 4343,
            state: "active",
            at: Date.now(),
            stats: boxStats({
              trees: [
                {
                  block: "slam__t",
                  tree: `pkg://${pkg}/inner/t.tree.yaml`,
                  sha256: sha(INSTALLED),
                  tick_seq: 3,
                  root: 1,
                  root_running_ns: 0,
                  snapshot_tick: 3,
                  files: [
                    { path: `pkg://${pkg}/inner/t.tree.yaml`, sha256: sha(INSTALLED) },
                    { path: `pkg://${pkg}/inner/leaf.tree.yaml`, sha256: sha(SUB) },
                  ],
                  nodes: [node("Sequence", 1), node("positive", 2), node("leaf", 1), node("leaf/positive", 3)],
                  keys: [
                    {
                      name: "x",
                      aliases: ["leaf/x"],
                      type: "fw/int32",
                      writes: 2,
                      has_value: true,
                      stamp: 1_000_000_000,
                      value: "5",
                    },
                  ],
                },
              ],
            }),
          }),
        200,
      );
      // The instance's view, then its behavior block
      assert.equal(await gs.probe({ action: "dblclick", selector: '.react-flow__node[data-id="slam"] .block' }), true);
      const sub = (await until("the instance's view", () =>
        a.session(vscode.Uri.file(path.join(share, "subgraphs", "inst.subgraph.yaml"))),
      ))!;
      await until(
        "its block",
        () => sub.probe({ action: "count", selector: '.react-flow__node[data-id="t"]' }),
        (c) => c === 1,
      );
      assert.equal(await sub.probe({ action: "dblclick", selector: '.react-flow__node[data-id="t"] .block' }), true);
      const ts = (await until("the tree's tab", () => a.trees!.session(treeUri)))!;
      assert.equal(ts.rel, `pkg://${pkg}/inner/t.tree.yaml`, "named as fw names it");
      assert.ok(ts.readOnly, "an installed tree takes no edits");
      await until(
        "bound to what runs",
        () => ts.bound,
        (b) => b?.graph === graph.fsPath && b.instance === "slam__t",
      );
      await until(
        "listed, from fw check",
        () => ts.bindingOptions(),
        (o) => o.some((x) => x.instance === "slam__t" && !x.missing),
      );
      await until(
        "the cards",
        () => count(ts, ".tree-card"),
        (n) => n === 3,
      );
      await until(
        "its colours",
        () => status(ts, "0"),
        (v) => v === "success",
      );
      assert.equal(await count(ts, ".palette-item"), 0, "no palette");
      // A key: tapped while it runs, and written in the graph that places it
      assert.equal(await ts.probe({ action: "click", selector: "#view-data" }), true);
      await until(
        "the key's value",
        () => ts.probe({ action: "text", selector: '[data-key-live="x"]' }),
        (t) => /5/.test(String(t)),
      );
      assert.equal(await ts.probe({ action: "click", selector: '.react-flow__node[data-id="key:x"]' }), true);
      await openDetails(ts);
      await until(
        "its switches",
        () => count(ts, '[data-tap="x/publish"]'),
        (n) => n === 1,
      );
      await ts.probe({ action: "click", selector: '[data-tap="x/publish"]' });
      await until(
        "asked",
        () => sent.find((m) => m.key === "slam__t/x"),
        (m) => m !== undefined && m.publish === true,
      );
      await until(
        "the graph's switches",
        () => count(ts, '[data-file-tap="x/record"]'),
        (n) => n === 1,
      );
      await ts.probe({ action: "click", selector: '[data-file-tap="x/record"]' });
      await editedTo(graph, (t) => t.includes("  - { key: slam/t/x, record: true }\n"));
      assert.equal(fs.readFileSync(treePath, "utf8"), INSTALLED, "the installed tree is as it was");
      assert.ok(!(await vscode.workspace.openTextDocument(treeUri)).isDirty);
      // Its SubTree: the package's file, read-only too, bound to the SubTree of what runs, with its numbers
      assert.equal(await ts.probe({ action: "click", selector: "#view-control" }), true);
      await until(
        "the SubTree's card",
        () => count(ts, card("1")),
        (n) => n === 1,
      );
      assert.equal(await ts.probe({ action: "dblclick", selector: card("1") }), true);
      const leaf = (await until("the SubTree's tab", () => a.trees!.session(vscode.Uri.file(leafPath))))!;
      assert.equal(leaf.rel, `pkg://${pkg}/inner/leaf.tree.yaml`);
      assert.ok(leaf.readOnly);
      await until(
        "bound to it",
        () => leaf.bound?.instance,
        (i) => i === "slam__t/leaf",
      );
      await until(
        "its colours",
        () => status(leaf, ""),
        (v) => v === "failure",
      );
      assert.equal(leaf.liveView()?.keys.x?.slot, "x", "its x is the parent's x");
      // Following nothing (or a replay, which has no graph): its names are still those the open graph's check read
      leaf.bind(null);
      await until(
        "its names",
        () => leaf.probe({ action: "texts", selector: ".tree-name" }),
        (t) => Array.isArray(t) && t.length > 0 && !t.includes("…"),
      );
    } finally {
      clearInterval(timer);
      a.agent.request = original;
      await vscode.commands.executeCommand("workbench.action.closeAllEditors");
      fs.rmSync(share, { recursive: true, force: true });
    }
  });

  // A page that cannot be drawn was black, with nothing said anywhere (the clean-room test of 0.3.0-rc.2)
  test("a page that fails to draw says why, tells the log, and draws again", async () => {
    const { session } = await openTree(TREE);
    await until(
      "the cards",
      () => count(session, ".tree-card"),
      (n) => n === 5,
    );
    const page = session as unknown as { post(m: unknown): void };
    page.post({ type: "live", live: { state: "active" } }); // no nodes: reading them throws as the cards are drawn
    await until(
      "the message",
      () => count(session, "#page-error"),
      (n) => n === 1,
    );
    assert.match(
      String(await session.probe({ action: "text", selector: "#page-error" })),
      /could not be drawn: .*undefined/,
    );
    await until(
      "told",
      () => session.pageErrors,
      (e) => e.some((m) => m.startsWith("drawing failed: ")),
    );
    assert.equal(await session.probe({ action: "click", selector: "#page-retry" }), true);
    await until(
      "the cards again",
      () => count(session, ".tree-card"),
      (n) => n === 5,
    );
    assert.equal(await count(session, "#page-error"), 0);
    // The graph's page, the same
    const { gs } = await openGraph(`${GRAPH_HEAD}      a: { algorithm: sample_double }\n`);
    await until(
      "the block",
      () => graphCount(gs, '.react-flow__node[data-id="a"]'),
      (n) => n === 1,
    );
    (gs as unknown as { post(m: unknown): void }).post({ type: "palette", items: null, failure: null, hint: null });
    await until(
      "the message",
      () => graphCount(gs, "#page-error"),
      (n) => n === 1,
    );
    assert.equal(await gs.probe({ action: "click", selector: "#page-retry" }), true);
    await until(
      "the block again",
      () => graphCount(gs, '.react-flow__node[data-id="a"]'),
      (n) => n === 1,
    );
  });

  // ---- The graph's side ----

  const GRAPH_HEAD = "version: 1\nros_distro: humble\nboxes:\n  main:\n    blocks:\n";
  async function openGraph(
    text: string,
  ): Promise<{ graph: vscode.Uri; gs: NonNullable<ReturnType<GraphEditor["session"]>>; a: GraphEditor }> {
    const graph = vscode.Uri.file(path.join(root, "graphs", `g${++counter}.graph.yaml`));
    fs.writeFileSync(graph.fsPath, text);
    await vscode.commands.executeCommand("vscode.openWith", graph, "fw.graph");
    const a = await api();
    return { graph, gs: (await until("the graph session", () => a.session(graph)))!, a };
  }
  const graphCount = (gs: { probe: TreeSession["probe"] }, selector: string) =>
    gs.probe({ action: "count", selector }) as Promise<number>;

  test("the graph's palette lists the tree files; a drop writes a behavior block, whose ports from its tree take an edge", async () => {
    const n = ++counter;
    const rel = `trees/pal${n}.tree.yaml`;
    treeFile(TREE, `pal${n}`);
    const { graph, gs } = await openGraph(GRAPH_HEAD + "      t: { driver: ticker }\n");
    await until(
      "the tree in the palette",
      () => graphCount(gs, `.palette-item[data-item="${rel}"]`),
      (c) => c === 1,
    );
    await gs.probe({
      action: "paletteDropOn",
      item: `.palette-item[data-item="${rel}"]`,
      on: '.box-frame[data-box="main"]',
    });
    await editedTo(graph, (t) => t.includes(`      pal${n}: { tree: ${rel} }\n`));
    await until(
      "its ports, from fw check",
      () => graphCount(gs, `[data-port="pal${n}.x"]`),
      (c) => c === 1,
    );
    assert.equal(await graphCount(gs, `[data-port="pal${n}.status"]`), 1, "the built-in status");
    assert.equal(await graphCount(gs, `.react-flow__node[data-id="pal${n}"] .tree-icon`), 1);
    assert.ok(
      await gs.probe({
        action: "drag",
        from: '[data-port="t.tick"] .react-flow__handle',
        to: `[data-port="pal${n}.x"] .react-flow__handle`,
      }),
    );
    await editedTo(graph, (t) => t.includes(`  - t.tick -> pal${n}.x\n`));
    // A second drop of the same file: the name is taken
    await gs.probe({
      action: "paletteDropOn",
      item: `.palette-item[data-item="${rel}"]`,
      on: '.box-frame[data-box="main"]',
    });
    await editedTo(graph, (t) => t.includes(`      pal${n}_1: { tree: ${rel} }\n`));
    // A tree file made meanwhile shows without a build
    treeFile(TREE, `late${n}`);
    await until(
      "the new file",
      () => graphCount(gs, `.palette-item[data-item="trees/late${n}.tree.yaml"]`),
      (c) => c === 1,
    );
    fs.rmSync(path.join(root, "graphs", "trees", `late${n}.tree.yaml`));
    await until(
      "and gone",
      () => graphCount(gs, `.palette-item[data-item="trees/late${n}.tree.yaml"]`),
      (c) => c === 0,
    );
  });

  test("an input added in the tree's tab is a port of its behavior block on the open graph, unsaved (C7)", async () => {
    const n = ++counter;
    const rel = `trees/iface${n}.tree.yaml`;
    const uri = treeFile(TREE, `iface${n}`);
    const { gs, a } = await openGraph(GRAPH_HEAD + `      t: { driver: ticker }\n      nav: { tree: ${rel} }\n`);
    await until(
      "its ports",
      () => graphCount(gs, '[data-port="nav.x"]'),
      (c) => c === 1,
    );
    assert.equal(await graphCount(gs, '[data-port="nav.y"]'), 0);
    await vscode.commands.executeCommand("vscode.openWith", uri, "fw.tree", vscode.ViewColumn.Beside);
    const session = (await until("the tree's session", () => a.trees!.session(uri)))!;
    await paletteReady(session);
    answer(session, ["y", "fw/int32", "latest", ""]);
    assert.equal(await session.probe({ action: "click", selector: ".tree-toolbar .add-input" }), true);
    await editedTo(uri, (t) => t.includes("  y: { type: fw/int32, mode: latest }\n"));
    await until(
      "the new port on the graph",
      () => graphCount(gs, '[data-port="nav.y"]'),
      (c) => c === 1,
    );
    answer(session, ["out", "fw/bool"]);
    assert.equal(await session.probe({ action: "click", selector: ".tree-toolbar .add-output" }), true);
    await until(
      "and the output",
      () => graphCount(gs, '[data-port="nav.out"]'),
      (c) => c === 1,
    );
    assert.ok((await vscode.workspace.openTextDocument(uri)).isDirty, "not saved: the graph reads the tab's text (K4)");
  });

  test("Replace offers the tree files by their interface, and a behavior block can be replaced", async () => {
    const n = ++counter;
    const rel = `trees/rep${n}.tree.yaml`;
    treeFile(TREE, `rep${n}`);
    treeFile(TREE.replace("fw/int32", "fw/bool"), `other${n}`);
    treeFile("version: 1\nroot: [\n", `broken${n}`);
    const { graph, gs } = await openGraph(
      GRAPH_HEAD + "      t: { driver: ticker }\n      s: { algorithm: scale }\nedges:\n  - t.tick -> s.x\n",
    );
    await until(
      "the manifest's ports",
      () => graphCount(gs, '[data-port="s.gain"]'),
      (c) => c === 1,
    );
    let offered: ReplaceCandidate[] = [];
    gs.pickBlock = async (_, candidates) => {
      offered = candidates;
      return candidates.find((c) => c.name === rel);
    };
    await vscode.commands.executeCommand("fw.replaceBlock", { node: "s" });
    assert.equal(offered.find((c) => c.name === rel)?.why, null, "the same x");
    assert.equal(offered.find((c) => c.name === rel)?.key, "tree");
    assert.match(
      offered.find((c) => c.name === `trees/other${n}.tree.yaml`)!.why!,
      /'x' is fw\/bool on it, and carries fw\/int32 here/,
    );
    assert.match(offered.find((c) => c.name === `trees/broken${n}.tree.yaml`)!.why!, /fw check could not read it/);
    await editedTo(graph, (t) => t.includes(`      s: { tree: ${rel} }\n`));
    // And back: the tree's x is what is wired
    await until(
      "the tree's ports",
      () => graphCount(gs, '[data-port="s.status"]'),
      (c) => c === 1,
    );
    gs.pickBlock = async (_, candidates) => {
      offered = candidates;
      return candidates.find((c) => c.name === "tally");
    };
    await vscode.commands.executeCommand("fw.replaceBlock", { node: "s" });
    assert.equal(
      offered.some((c) => c.name === rel),
      false,
      "not itself",
    );
    await editedTo(graph, (t) => t.includes("      s: { algorithm: tally }\n"));
  });

  test("the graph's New block makes an empty tree file and opens it; the tree's writes a BT algorithm", async () => {
    const graph = vscode.Uri.file(path.join(root, "graphs", `g${++counter}.graph.yaml`));
    fs.writeFileSync(graph.fsPath, "version: 1\nros_distro: humble\n");
    await vscode.commands.executeCommand("vscode.openWith", graph, "fw.graph");
    const a = await api();
    const gs = (await until("the graph session", () => a.session(graph)))!;
    await until(
      "the button",
      () => gs.probe({ action: "count", selector: "#new-block" }),
      (n) => n === 1,
    );
    gs.pickKind = async () => "tree";
    gs.ask = async () => "fresh";
    assert.equal(await gs.probe({ action: "click", selector: "#new-block" }), true);
    const file = vscode.Uri.file(path.join(root, "graphs", "trees", "fresh.tree.yaml"));
    const ts = (await until("its tab", () => a.trees!.session(file)))!;
    assert.equal(fs.readFileSync(file.fsPath, "utf8"), "version: 1\n");
    await until(
      "an empty tree",
      () => count(ts, "#tree-empty"),
      (n) => n === 1,
    );
    await vscode.commands.executeCommand("vscode.openWith", graph, "fw.graph");
    await until(
      "the graph again",
      () => gs.probe({ action: "count", selector: "#new-block" }),
      (n) => n === 1,
    );
    await gs.probe({ action: "click", selector: "#new-block" });
    await until(
      "refused",
      () => gs.probe({ action: "text", selector: "#edit-error" }),
      (t) => /The tree was not made: .*fresh\.tree\.yaml is there already/.test(String(t)),
    );
    assert.equal(fs.readFileSync(path.join(root, "graphs", "trees", "fresh.tree.yaml"), "utf8"), "version: 1\n");
    gs.ask = async () => "no/slash";
    await gs.probe({ action: "click", selector: "#new-block" });
    await until(
      "refused",
      () => gs.probe({ action: "text", selector: "#edit-error" }),
      (t) => /cannot be a tree file's name/.test(String(t)),
    );

    // The tree's New block opens the Symbol Editor on the chosen BT leaf kind; built when asked, then in the palette
    const { session } = await openTree(TREE);
    await paletteReady(session);
    const opened: string[] = [];
    session.openFile = async (f) => void opened.push(f);
    const told: string[] = [];
    session.tell = (m) => void told.push(m);
    const offered: string[] = [];
    session.confirmBuild = async (m) => {
      offered.push(m);
      return "Build now";
    };
    const xml = path.join(root, "package.xml");
    const xmlBefore = fs.readFileSync(xml, "utf8");
    fs.writeFileSync(xml, "<package><name>leaf_pkg</name></package>\n");
    const prefix = path.join(root, "install");
    const built: string[][] = [];
    let installed: ReturnType<typeof installPackage> | undefined;
    session.build = async (project, workspace) => {
      built.push([project, workspace]);
      installed = installPackage(prefix, "leaf_pkg", [
        manifestBlock("is_clear", "algorithm", { bt_kind: "condition" }),
      ]);
      return { kind: "ended", code: 0, signal: null, stdout: "", stderr: "" };
    };
    const leaf = path.join(root, "algorithms", "is_clear", "is_clear.cpp");
    const openLeafEditor = async (kind: "bt_action" | "bt_stateful" | "bt_condition") => {
      const prev = a.specEditor!.lastSession;
      session.pickLeafKind = async () => kind;
      assert.equal(await session.probe({ action: "click", selector: "#new-block" }), true);
      const sp = (await until(
        "the leaf's Symbol Editor",
        () => a.specEditor!.lastSession,
        (s) => s !== null && s !== prev,
      ))!;
      await until("its Symbol Editor ready", () => sp.isReady);
      await until(
        "its name input",
        () => sp.probe({ action: "count", selector: '[data-testid="name-input"]' }),
        (n) => n === 1,
      );
      return sp;
    };
    type Spec = NonNullable<NonNullable<typeof a.specEditor>["lastSession"]>;
    const createReady = async (sp: Spec, needle: string) => {
      await until(
        `the preview has ${needle}`,
        async () => ({
          preview: await sp.probe({ action: "text", selector: '[data-testid="preview-code"]' }),
          disabled: await sp.probe({ action: "disabled", selector: '[data-testid="btn-create"]' }),
        }),
        (s) => typeof s.preview === "string" && s.preview.includes(needle) && s.disabled === false,
      );
    };
    try {
      const sp1 = await openLeafEditor("bt_condition");
      try {
        await sp1.probe({ action: "input", selector: '[data-testid="name-input"]', value: "is_clear" });
        await sp1.probe({ action: "click", selector: '[data-testid="add-input"]' });
        await sp1.probe({ action: "input", selector: '[data-testid="prop-input-name"]', value: "range" });
        await createReady(sp1, '("range", double, latest)');
        await sp1.probe({ action: "click", selector: '[data-testid="btn-create"]' });
        await until(
          "the file opens",
          () => opened.length,
          (n) => n === 1,
        );
        assert.equal(fs.realpathSync(opened[0]!), fs.realpathSync(leaf));
        const text = fs.readFileSync(leaf, "utf8");
        assert.match(text, /FW_REGISTER_BT_CONDITION\(is_clear,\s+INPUTS\(\("range", double, latest\)\)\);/);
        assert.doesNotMatch(text, /TODO_/);
        await until(
          "built and told",
          () => told.length,
          (n) => n === 1,
        );
        assert.deepEqual(built, [[root, root]]);
        assert.match(offered[0]!, /is_clear is written\. Build leaf_pkg now\?/);
        assert.match(told[0]!, /is_clear is built: drag it from the palette/);
        await until(
          "in the palette",
          () => session.probe({ action: "count", selector: '[data-item="is_clear"]' }),
          (n) => Number(n) >= 1,
        );
      } finally {
        sp1.panel.dispose();
      }

      // An action with an inout, as a class: written as asked, not built when not asked
      session.confirmBuild = async (m) => {
        offered.push(m);
        return undefined;
      };
      const sp2 = await openLeafEditor("bt_action");
      try {
        await sp2.probe({ action: "input", selector: '[data-testid="name-input"]', value: "follow" });
        await sp2.probe({ action: "click", selector: '[data-testid="add-input"]' });
        await sp2.probe({ action: "input", selector: '[data-testid="prop-input-name"]', value: "path" });
        await sp2.probe({ action: "select", selector: '[data-testid="prop-input-type-select"]', value: "fw/int32" });
        await sp2.probe({ action: "select", selector: '[data-testid="prop-input-role"]', value: "inout" });
        await sp2.probe({ action: "click", selector: '[data-testid="form-class"]' });
        await createReady(sp2, "FW_REGISTER_BT_ACTION_CLASS(follow");
        await sp2.probe({ action: "click", selector: '[data-testid="btn-create"]' });
        await until(
          "the file opens",
          () => opened.length,
          (n) => n === 2,
        );
        assert.match(
          fs.readFileSync(path.join(root, "algorithms", "follow", "follow.cpp"), "utf8"),
          /fw::InOut<std::int32_t>& path[\s\S]*FW_REGISTER_BT_ACTION_CLASS\(follow,\s+INPUTS\(\("path", std::int32_t, inout\)\)/,
        );
      } finally {
        sp2.panel.dispose();
      }

      // The file exists the second time: fw spec check refuses it before anything is written
      const sp3 = await openLeafEditor("bt_action");
      try {
        await sp3.probe({ action: "input", selector: '[data-testid="name-input"]', value: "follow" });
        await sp3.probe({ action: "click", selector: '[data-testid="tab-problems"]' });
        await until(
          "refused",
          async () => ({
            text: await sp3.probe({ action: "text", selector: '[data-testid="problems-list"]' }),
            disabled: await sp3.probe({ action: "disabled", selector: '[data-testid="btn-create"]' }),
          }),
          (s) => /exists/.test(String(s.text)) && s.disabled === true,
        );
      } finally {
        sp3.panel.dispose();
      }
      assert.equal(opened.length, 2);
      assert.equal(offered.length, 2);
      assert.equal(built.length, 1, "follow was not built: not asked to");
    } finally {
      fs.writeFileSync(xml, xmlBefore);
      installed?.remove();
      for (const d of ["algorithms/is_clear", "algorithms/follow"])
        fs.rmSync(path.join(root, d), { recursive: true, force: true });
    }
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
    bt.notify = async (m) => {
      told.push(m);
      return undefined;
    };
    bt.fail = async (m) => {
      told.push(`failed: ${m}`);
    };
    bt.confirm = async (m) => {
      confirmed.push(m);
      return answer;
    };
    bt.pickSave = async (d) => {
      defaultPath = d;
      return out;
    };
    await named(session);
    const edit = new vscode.WorkspaceEdit();
    edit.insert(uri, new vscode.Position(0, 0), "# unsaved\n");
    await vscode.workspace.applyEdit(edit);
    await vscode.commands.executeCommand("fw.exportBtXml");
    await until(
      "written",
      () => told.length,
      (c) => c === 1,
    );
    assert.deepEqual(told, [`Wrote ${out}.`]);
    assert.match(confirmed[0]!, /unsaved changes/);
    assert.equal((await vscode.workspace.openTextDocument(uri)).isDirty, false, "saved first");
    assert.equal(defaultPath, uri.fsPath.replace(/\.tree\.yaml$/, ".xml"));
    assert.match(fs.readFileSync(out, "utf8"), /<BehaviorTree ID="t\d+"/);

    // Into a folder of graphs/, from the tree tab's project
    const dir = path.join(root, "graphs", `imp${n}`);
    fs.mkdirSync(dir, { recursive: true });
    let folders: string[] = [];
    bt.pickXml = async () => out;
    bt.pickFolder = async (list) => {
      folders = list;
      return `graphs/imp${n}`;
    };
    told.length = 0;
    confirmed.length = 0;
    await vscode.commands.executeCommand("fw.importBtXml");
    await until(
      "imported",
      () => told.length,
      (c) => c === 1,
    );
    assert.ok(
      folders.includes("graphs") && folders.includes(`graphs/imp${n}`) && folders.includes("graphs/trees"),
      JSON.stringify(folders),
    );
    assert.equal(told[0], `Imported 1 tree file into graphs/imp${n}.`);
    const imported = path.join(dir, `${path.basename(uri.fsPath)}`);
    assert.ok(fs.existsSync(imported), imported);
    fs.writeFileSync(imported, "mine\n");
    // It is there: asked, and No leaves it
    answer = false;
    await vscode.commands.executeCommand("fw.importBtXml");
    await until(
      "asked",
      () => confirmed.length,
      (c) => c === 1,
    );
    assert.match(confirmed[0]!, new RegExp(`Overwrite this tree file\\? imp${n}/`));
    await settled();
    assert.equal(fs.readFileSync(imported, "utf8"), "mine\n");
    assert.equal(told.length, 1, "nothing more said");
    answer = true;
    await vscode.commands.executeCommand("fw.importBtXml");
    await until(
      "overwritten",
      () => told.length,
      (c) => c === 2,
    );
    assert.match(fs.readFileSync(imported, "utf8"), /positive/);
  });
});
