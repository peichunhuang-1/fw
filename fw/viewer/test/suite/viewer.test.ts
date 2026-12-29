// The viewer in VS Code: the custom editor on a recording, the recordings view, a session's panel, the
// API that the fw editor replays through
import assert from "node:assert/strict";
import * as path from "node:path";
import * as vscode from "vscode";
import type { ViewerApi } from "../../src/api";
import type { TestHooks } from "../../src/extension";
import type { ReplayPanel } from "../../src/panel";

const workspace = process.env.FW_TEST_WORKSPACE!;
const session = path.join(workspace, "out/runs/20251111-120000_demo");
const front = path.join(session, "front-0a1b2c3d.mcap");
const ms = (n: number) => 1762862400n * 1000000000n + BigInt(n) * 1000000n;

async function api(): Promise<ViewerApi & { __test: TestHooks }> {
  const ext = vscode.extensions.getExtension<ViewerApi & { __test: TestHooks }>("fw.fw-recording-viewer")!;
  return ext.activate();
}

async function until<T>(what: string, f: () => T | undefined | false, ms = 20000): Promise<T> {
  const end = Date.now() + ms;
  for (;;) {
    const v = f();
    if (v) return v;
    if (Date.now() > end) throw new Error(`timed out waiting for ${what}`);
    await new Promise((r) => setTimeout(r, 50));
  }
}

suite("fw viewer", () => {
  teardown(async () => {
    await vscode.commands.executeCommand("workbench.action.closeAllEditors");
  });

  test("a recording opens in the custom editor: the page draws its blocks and channels", async () => {
    const v = await api();
    await vscode.commands.executeCommand("vscode.openWith", vscode.Uri.file(front), "fw.mcap");
    const p = await until("the panel", () => v.__test.panels().find((x) => x.paths[0] === front));
    await p.ready;
    const drawn = await until("the page to draw", () => p.rendered);
    assert.deepEqual(drawn, { blocks: 2, channels: 7 });
    const h = await until("the replay", () => v.replays().find((r) => r.files[0] === front));
    assert.deepEqual(
      h
        .blocks()
        .map((b) => [b.id, b.tree])
        .sort(),
      [
        ["front/dock", ""],
        ["front/nav", "trees/t.tree.yaml"],
      ],
    );
    assert.equal(h.start, ms(0));
    assert.equal(h.end, ms(2000));
  });

  test("a page that fails to draw says why, and draws again", async () => {
    const v = await api();
    await vscode.commands.executeCommand("vscode.openWith", vscode.Uri.file(front), "fw.mcap");
    const p: ReplayPanel = await until("the panel", () => v.__test.panels().find((x) => x.paths[0] === front));
    await p.ready;
    await until("the page to draw", () => p.rendered);
    assert.deepEqual(p.pageErrors, []);
    const toPage = p.panels!["post"];
    toPage({ op: "cursor", t: 0, playing: false, speed: 1, run: -1, states: null as never });
    await until("the page to say what failed", () => p.pageErrors.length > 0);
    assert.match(p.pageErrors[0]!, /^drawing failed: .*length/);
    // The page draws an init again only if its guard kept a page to press the button on
    p.rendered = undefined;
    toPage({ op: "redraw" });
    assert.deepEqual(await until("the page to draw again", () => p.rendered), { blocks: 2, channels: 7 });
    assert.equal(p.pageErrors.length, 1);
  });

  test("the cursor: steps, root completions, the API's reads", async () => {
    const v = await api();
    await vscode.commands.executeCommand("vscode.openWith", vscode.Uri.file(front), "fw.mcap");
    const p: ReplayPanel = await until("the panel", () => v.__test.panels().find((x) => x.paths[0] === front));
    await p.ready;
    const h = (await until("the replay", () => v.replays().find((r) => r.files[0] === front)))!;
    const seen: bigint[] = [];
    const sub = h.onCursor((t) => seen.push(t));
    h.setCursor(ms(100));
    p.receive({ op: "step", block: "front/nav", dir: 1 });
    assert.equal(h.cursor(), ms(200));
    p.receive({ op: "root", block: "front/nav", dir: 1 });
    assert.equal(h.cursor(), ms(400));
    assert.equal(h.treeState("front/nav")!.tick_seq, 4n);
    p.receive({ op: "seek", t: 850e6 }); // ns from the start
    const s = h.treeState("front/nav")!;
    assert.equal(s.known, false);
    assert.equal(s.gap_after, 6n);
    assert.equal(h.nextChange("front/nav", 2, ms(300)), ms(400));
    const odom = await h.readChannel("/fw/tap/front/odom/out");
    assert.deepEqual(odom?.value, { data: 0.85, note: "v850" });
    const att = await h.attachments();
    assert.deepEqual(
      att.map((a) => a.name),
      ["graph/demo.graph.yaml", "trees/trees/t.tree.yaml"],
    );
    assert.deepEqual(seen, [ms(100), ms(200), ms(400), ms(850)]);
    sub.dispose();
    // Play moves the cursor on, pause stops it
    p.receive({ op: "play", speed: 8 });
    await until("the cursor to move", () => h.cursor() > ms(850));
    p.receive({ op: "pause" });
    const stopped = h.cursor();
    await new Promise((r) => setTimeout(r, 200));
    assert.equal(h.cursor(), stopped);
  });

  test("the recordings view lists the session; opening it shows all its files in one replay", async () => {
    const v = await api();
    const top = await v.__test.recordings.getChildren();
    const items = top.map((i) => v.__test.recordings.getTreeItem(i));
    assert.deepEqual(
      items.map((i) => i.label),
      ["20251111-120000_demo", "Live"],
    );
    assert.match(String(items[0]!.description), /demo · front.*unfinished · first try/);
    const files = await v.__test.recordings.getChildren(top[0]);
    assert.deepEqual(
      files.map((i) => v.__test.recordings.getTreeItem(i).label),
      ["back-11111111.mcap.partial", "front-0a1b2c3d.mcap"],
    );
    await vscode.commands.executeCommand(items[0]!.command!.command, ...(items[0]!.command!.arguments ?? []));
    const p = await until("the session's panel", () => v.__test.panels().find((x) => x.paths.length === 2));
    const r = (await p.ready)!;
    await until("the page to draw", () => p.rendered);
    // The same block in two files (a restart, here a copy cut short): two lanes
    assert.deepEqual(r.blocks.map((b) => b.id).sort(), ["front/dock", "front/dock#2", "front/nav", "front/nav#2"]);
    assert.ok(
      r.errors.some((e) => e.includes("back-11111111.mcap.partial") && e.includes("cut off")),
      r.errors.join("\n"),
    );
  });

  test("the API's controls: steps, completions, changes either way, play, close", async () => {
    const v = await api();
    const h = (await v.openReplay([front]))!;
    assert.match(h.id, /^replay-\d+$/);
    const nav = h.blocks().find((b) => b.id === "front/nav")!;
    assert.equal(nav.completions, 3);
    assert.ok(h.topics().includes("/fw/tap/front/odom/out"));
    h.setCursor(ms(100));
    assert.equal(h.step("front/nav", 1), true);
    assert.equal(h.cursor(), ms(200));
    assert.equal(h.nextCompletion("front/nav", 1), true);
    assert.equal(h.cursor(), ms(400));
    assert.equal(h.nextCompletion("front/nav", -1), false, "none before tick 4's");
    assert.equal(h.nextChange("front/nav", 2, undefined, -1), ms(300));
    assert.equal(h.nextChange("front/nav", 2, ms(300), 1), ms(400));
    const states: boolean[] = [];
    const sub = h.onPlaying((p) => states.push(p.playing));
    h.play(4);
    assert.deepEqual(h.playing(), { playing: true, speed: 4 });
    h.pause();
    assert.deepEqual(states, [true, false]);
    sub.dispose();
    let closed = false;
    h.onDidClose(() => (closed = true));
    await vscode.commands.executeCommand("workbench.action.closeAllEditors");
    await until("closed", () => closed);
  });

  test("the API opens a replay of its own", async () => {
    const v = await api();
    assert.equal(v.apiVersion, 1);
    const changes: number[] = [];
    const sub = v.onDidChangeReplays(() => changes.push(v.replays().length));
    const h = await v.openReplay([front]);
    assert.ok(h);
    assert.equal(h!.treeState("front/nav", ms(1700))!.tick_seq, 3n); // tick 3 is stamped before tick 2
    await vscode.commands.executeCommand("workbench.action.closeAllEditors");
    await until("the replay to close", () => v.replays().length === 0 || undefined);
    sub.dispose();
    assert.ok(changes.length >= 2);
  });
});
