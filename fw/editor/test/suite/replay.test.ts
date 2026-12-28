// A recording replayed in the tree tab, through the fw viewer loaded next to this extension: the
// binding list, colours at the cursor, the keys' recorded values, a SubTree's tab, a tree file that changed since
import assert from "node:assert/strict";
import * as fs from "node:fs";
import * as path from "node:path";
import * as vscode from "vscode";
import type { GraphEditor } from "../../src/graph_editor";
import type { TreeSession } from "../../src/tree_editor";
import type { ReplayHandle } from "../../src/viewer_link";

const root = vscode.workspace.workspaceFolders![0]!.uri.fsPath;
const fixtures = process.env.FW_TEST_VIEWER ?? "";
const setupScript = path.join(root, "install/setup.bash");
const ms = (n: number) => 1762862400n * 1000000000n + BigInt(n) * 1000000n;
const card = (id: string) => `.react-flow__node-card[data-id="${id}"]`;

async function until<T>(
  what: string,
  get: () => T | Promise<T>,
  ok: (v: T) => boolean = Boolean,
  wait = 20_000,
): Promise<T> {
  const end = Date.now() + wait;
  let last = await get();
  while (!ok(last)) {
    if (Date.now() > end) assert.fail(`${what}: still ${JSON.stringify(last)}`);
    await new Promise((r) => setTimeout(r, 50));
    last = await get();
  }
  return last;
}

async function editorApi(): Promise<GraphEditor> {
  const ext = vscode.extensions.all.find((e) => e.packageJSON.name === "fw-graph-editor")!;
  return (await ext.activate()) as GraphEditor;
}

async function viewerApi(): Promise<{ openReplay(files: string[]): Promise<ReplayHandle | undefined> }> {
  return vscode.extensions.getExtension("fw.fw-recording-viewer")!.activate();
}

const status = (s: TreeSession, id: string) =>
  s.probe({ action: "attr", selector: `${card(id)} .tree-card`, name: "data-status" });
const count = (s: TreeSession, selector: string) => s.probe({ action: "count", selector }) as Promise<number>;
const text = (s: TreeSession, selector: string) => s.probe({ action: "text", selector }).then(String);

(fixtures ? suite : suite.skip)("tree tab replay", () => {
  const trees = path.join(root, "graphs", "trees");
  const rootTree = vscode.Uri.file(path.join(trees, "replay_root.tree.yaml"));
  const subTree = vscode.Uri.file(path.join(trees, "replay_sub.tree.yaml"));
  const recording = path.join(root, "out", "runs", "20251111-130000_replay", "main-ffeeddcc.mcap");

  suiteSetup(() => {
    fs.mkdirSync(path.dirname(setupScript), { recursive: true });
    const prefixes = [process.env.FW_TEST_SAMPLE, path.join(root, "install"), path.join(root, "opt")]
      .filter(Boolean)
      .join(":");
    fs.writeFileSync(
      setupScript,
      `export PATH="${process.env.FW_BIN_DIR}:$PATH"\nexport AMENT_PREFIX_PATH="${prefixes}"\n`,
    );
    fs.mkdirSync(trees, { recursive: true });
    fs.copyFileSync(path.join(fixtures, "replay_root.tree.yaml"), rootTree.fsPath);
    fs.copyFileSync(path.join(fixtures, "replay_sub.tree.yaml"), subTree.fsPath);
    fs.mkdirSync(path.dirname(recording), { recursive: true });
    fs.copyFileSync(path.join(fixtures, "replay.mcap"), recording);
  });
  teardown(() => vscode.commands.executeCommand("workbench.action.closeAllEditors"));

  async function bound(): Promise<{ a: GraphEditor; h: ReplayHandle; tab: TreeSession }> {
    const a = await editorApi();
    const h = (await (await viewerApi()).openReplay([recording]))!;
    assert.ok(h, "the viewer opened the recording");
    await vscode.commands.executeCommand("vscode.openWith", rootTree, "fw.tree");
    const tab = (await until("the tree's tab", () => a.trees!.session(rootTree)))!;
    // The replay is offered for this file, and chosen as a page would choose it
    await until(
      "the replay offered",
      () => tab.bindingOptions(),
      (o) => o.some((x) => x.replay === h.id && x.block === "main/nav" && !x.disabled),
    );
    tab.bind({ graph: "", instance: "nav", replay: h.id, block: "main/nav" });
    return { a, h, tab };
  }

  test("bound to a replay: colours, the keys' recorded values and the controls follow the viewer's cursor; nothing is edited", async () => {
    const { h, tab } = await bound();
    assert.deepEqual(tab.replayBound, { replay: h.id, block: "main/nav", instance: "nav" });
    h.setCursor(ms(250));
    await until(
      "the root running",
      () => status(tab, ""),
      (v) => v === "running",
    );
    assert.equal(await status(tab, "0"), "success");
    assert.equal(await count(tab, `${card("0")} .live-faded`), 1, "ok was not ticked by tick 2");
    assert.equal(await count(tab, `${card("1")} .live-faded`), 0);
    await until(
      "the key's value",
      () => text(tab, '[data-key-row="goal"]'),
      (t) => /goal7/.test(t),
    );
    assert.match(await text(tab, "#replay-time"), /tick 2 · activate 1 of 1 · root RUNNING since tick 1/);
    // Read-only: no palette, an edit refused
    assert.equal(await count(tab, "#palette"), 0);
    assert.equal(tab.readOnly, true);
    // The tab's controls move the one cursor
    assert.equal(await tab.probe({ action: "click", selector: '[data-act="next"]' }), true);
    await until(
      "the next tick",
      () => h.cursor(),
      (t) => t === ms(300),
    );
    await until(
      "the root done",
      () => tab.probe({ action: "attr", selector: `${card("")} .live-dot`, name: "data-last" }),
      (v) => v === "failure",
    );
    assert.equal(await tab.probe({ action: "click", selector: '[data-act="root-prev"]' }), true); // none before tick 3's
    assert.equal(h.cursor(), ms(300));
    // The selected node's next change: s, at tick 7 (tick 5 changes main and ok only)
    assert.equal(await tab.probe({ action: "click", selector: card("1") }), true);
    await until(
      "the change buttons",
      () => tab.probe({ action: "attr", selector: '[data-act="change-next"]', name: "disabled" }),
      (v) => v === null,
    );
    assert.equal(await tab.probe({ action: "click", selector: '[data-act="change-next"]' }), true);
    await until(
      "s's next change",
      () => h.cursor(),
      (t) => t === ms(700),
    );
    await tab.probe({ action: "click", selector: '#details-toggle[aria-expanded="false"]' });
    await until(
      "its details",
      () => text(tab, "#node-live"),
      (t) => /running/.test(t) && /tick 7/.test(t) && /not recorded/.test(t),
    );
    // The lost tick 4: unknown until tick 6's checkpoint
    h.setCursor(ms(550));
    await until(
      "the gap",
      () => count(tab, "#replay-gap"),
      (c) => c === 1,
    );
    assert.match(await text(tab, "#replay-gap"), /after tick 3/);
    h.setCursor(ms(650));
    await until(
      "known again",
      () => count(tab, "#replay-gap"),
      (c) => c === 0,
    );
    // Choosing nothing ends it, and edits are taken again
    tab.bind(null);
    assert.equal(tab.replayBound, null);
    assert.equal(tab.readOnly, false);
    await until(
      "the bar gone",
      () => count(tab, "#replay-bar"),
      (c) => c === 0,
    );
  });

  test("a SubTree's tab follows the same replay; its interface key is the parent's recorded key", async () => {
    const { a, h, tab } = await bound();
    h.setCursor(ms(250));
    await until(
      "the root running",
      () => status(tab, ""),
      (v) => v === "running",
    );
    assert.equal(await tab.probe({ action: "dblclick", selector: card("1") }), true);
    const sub = (await until("the SubTree's tab", () => a.trees!.session(subTree)))!;
    await until(
      "bound to nav/s",
      () => sub.replayBound,
      (b) => b?.instance === "nav/s" && b.replay === h.id,
    );
    await until(
      "inner running",
      () => status(sub, ""),
      (v) => v === "running",
    );
    await until(
      "x as goal",
      () => text(sub, '[data-key-row="x"]'),
      (t) => /^x7/.test(t),
    );
    assert.ok(
      vscode.window.tabGroups.all.flatMap((g) => g.tabs).some((t) => t.label === "replay_sub.tree.yaml — replay nav/s"),
    );
  });

  test("a file that changed since: a banner, and the recorded version opened read-only on the button", async () => {
    const { a, h, tab } = await bound();
    h.setCursor(ms(250));
    await until(
      "the root running",
      () => status(tab, ""),
      (v) => v === "running",
    );
    const doc = await vscode.workspace.openTextDocument(rootTree);
    const edit = new vscode.WorkspaceEdit();
    edit.insert(rootTree, new vscode.Position(0, 0), "# changed\n");
    await vscode.workspace.applyEdit(edit);
    await until(
      "the banner",
      () => count(tab, "#replay-mismatch"),
      (c) => c === 1,
    );
    assert.equal(await count(tab, ".live"), 0, "nothing matched by name");
    assert.equal(await tab.probe({ action: "click", selector: "#open-recorded" }), true);
    const recorded = (await until("the recorded version", () => a.trees!.sessionsNow().find((s) => s.isRecorded)))!;
    assert.equal(recorded.readOnly, true);
    await until(
      "bound",
      () => recorded.replayBound,
      (b) => b?.instance === "nav",
    );
    await until(
      "its colours",
      () => status(recorded, ""),
      (v) => v === "running",
    );
    assert.ok(
      vscode.window.tabGroups.all
        .flatMap((g) => g.tabs)
        .some((t) => t.label === "replay_root.tree.yaml (recorded) — replay nav"),
    );
    // Back to the text it ran: shown again (its tab in front, where a page answers)
    await vscode.commands.executeCommand("vscode.openWith", rootTree, "fw.tree");
    const undo = new vscode.WorkspaceEdit();
    undo.delete(rootTree, new vscode.Range(0, 0, 1, 0));
    await vscode.workspace.applyEdit(undo);
    await doc.save();
    await until(
      "the banner gone",
      () => count(tab, "#replay-mismatch"),
      (c) => c === 0,
    );
    await until(
      "colours again",
      () => status(tab, ""),
      (v) => v === "running",
    );
  });

  test("the viewer's Open tree: the command binds the tab; closing the replay unbinds it", async () => {
    const a = await editorApi();
    const h = (await (await viewerApi()).openReplay([recording]))!;
    await vscode.commands.executeCommand("fw.tree.openReplay", { replay: h.id, block: "main/nav" });
    const tab = (await until("the tree's tab", () => a.trees!.session(rootTree)))!;
    await until(
      "bound",
      () => tab.replayBound,
      (b) => b?.replay === h.id && b.instance === "nav",
    );
    // The viewer's panel closes: so does the binding
    for (const g of vscode.window.tabGroups.all)
      for (const t of g.tabs)
        if (t.input instanceof vscode.TabInputWebview || String(t.label).includes("main-ffeeddcc"))
          await vscode.window.tabGroups.close(t);
    await until(
      "unbound",
      () => tab.replayBound,
      (b) => b === null,
    );
  });

  // A block of an installed sub-graph runs a tree of its package: the recording names it pkg://<pkg>/<rel>
  test("the viewer's Open tree on an installed package's tree: its file, its SubTree's, and the recorded copy without it", async () => {
    const a = await editorApi();
    const real = (await (await viewerApi()).openReplay([recording]))!;
    // The same recording, made by a block whose trees are installed (graphs/trees/ is installed as share/<pkg>/trees/)
    const pkg = "pkg://replay_pkg/";
    const h = new Proxy(real, {
      get: (t, k) => {
        if (k === "blocks") return () => t.blocks().map((b) => ({ ...b, tree: b.tree.replace(/^trees\//, pkg) }));
        if (k === "attachments")
          return async () =>
            (await t.attachments()).map((x) => ({ ...x, name: x.name.replace(/^trees\/trees\//, `trees/${pkg}`) }));
        const v = Reflect.get(t, k, t) as unknown;
        return typeof v === "function" ? v.bind(t) : v;
      },
    });
    const share = path.join(root, "opt", "share", "replay_pkg");
    fs.mkdirSync(path.join(share, "trees"), { recursive: true });
    for (const f of ["replay_root.tree.yaml", "replay_sub.tree.yaml"])
      fs.copyFileSync(path.join(fixtures, f), path.join(share, "trees", f));
    const link = a.trees!.viewer;
    const replays = link.replays;
    link.replays = () => [h];
    (link as unknown as { trees: Map<string, unknown> }).trees.delete(real.id); // read again, with these names
    try {
      const open = () => vscode.commands.executeCommand("fw.tree.openReplay", { replay: h.id, block: "main/nav" });
      await open();
      const tab = (await until("the installed tree's tab", () =>
        a.trees!.session(vscode.Uri.file(path.join(share, "trees", "replay_root.tree.yaml"))),
      ))!;
      assert.equal(tab.rel, `${pkg}replay_root.tree.yaml`);
      h.setCursor(ms(250));
      await until(
        "the root running",
        () => status(tab, ""),
        (v) => v === "running",
      );
      assert.equal(await tab.probe({ action: "dblclick", selector: card("1") }), true);
      const sub = (await until("its SubTree's tab", () =>
        a.trees!.session(vscode.Uri.file(path.join(share, "trees", "replay_sub.tree.yaml"))),
      ))!;
      assert.equal(sub.replayBound?.instance, "nav/s");
      // Not installed here (someone else's recording): the recorded copy, still named as fw names it
      await vscode.commands.executeCommand("workbench.action.closeAllEditors");
      await until(
        "closed",
        () => a.trees!.sessionsNow().length,
        (n) => n === 0,
      );
      fs.rmSync(share, { recursive: true, force: true });
      await open();
      const copy = (await until("the recorded copy", () => a.trees!.sessionsNow()[0]))!;
      assert.ok(copy.isRecorded);
      assert.equal(copy.rel, `${pkg}replay_root.tree.yaml`);
      await until(
        "its cards",
        () => count(copy, ".tree-card"),
        (n) => n > 0,
      );
    } finally {
      link.replays = replays;
      fs.rmSync(share, { recursive: true, force: true });
    }
  });
});
