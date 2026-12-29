// The panels under the timeline in VS Code: each kind drawn by the page, following the cursor; a field
// into a plot; the layout kept on this machine, saved to the project and restored; the API's openPanel
import assert from "node:assert/strict";
import * as fs from "node:fs";
import * as path from "node:path";
import * as vscode from "vscode";
import type { ViewerApi } from "../../src/api";
import type { TestHooks } from "../../src/extension";
import type { ReplayPanel } from "../../src/panel";

const workspace = process.env.FW_TEST_WORKSPACE!;
const sensors = path.join(workspace, "data/sense-12345678.mcap");
const project = path.join(workspace, "graphs/sensors.viewer.json");
const ms = (n: number) => 1762862400n * 1000000000n + BigInt(n) * 1000000n;

async function api(): Promise<ViewerApi & { __test: TestHooks }> {
  return vscode.extensions.getExtension<ViewerApi & { __test: TestHooks }>("fw.fw-recording-viewer")!.activate();
}

async function until<T>(what: string, f: () => T | undefined | false, wait = 20000): Promise<T> {
  const end = Date.now() + wait;
  for (;;) {
    const v = f();
    if (v) return v;
    if (Date.now() > end) throw new Error(`timed out waiting for ${what}`);
    await new Promise((r) => setTimeout(r, 50));
  }
}

async function open(v: ViewerApi & { __test: TestHooks }): Promise<ReplayPanel> {
  await vscode.commands.executeCommand("vscode.openWith", vscode.Uri.file(sensors), "fw.mcap");
  const p = await until("the panel", () => v.__test.panels().find((x) => x.paths[0] === sensors));
  await p.ready;
  await until("the page to draw", () => p.rendered);
  return p;
}

const drawn = (p: ReplayPanel, id: string) => p.panels!.drawn.get(id);
const shape = (p: ReplayPanel) =>
  p.panels!.specs.map((s) => [s.kind, s.topic || s.series!.map((x) => x.field).join("+")]);

suite("fw viewer panels", () => {
  suiteSetup(() => fs.rmSync(project, { force: true }));
  teardown(async () => {
    await vscode.commands.executeCommand("workbench.action.closeAllEditors");
  });

  test("each kind drawn by the page, following the cursor; a field into a plot; openPanel refuses what does not fit", async () => {
    const v = await api();
    const p = await open(v);
    const h = (await until("the replay", () => v.replays().find((r) => r.files[0] === sensors)))!;
    const rgb = h.openPanel("image", "/cam/rgb")!,
      depth = h.openPanel("image", "/cam/depth")!,
      png = h.openPanel("image", "/cam/png")!;
    const cloud = h.openPanel("cloud", "/lidar/points")!,
      cloud64 = h.openPanel("cloud", "/lidar/points64")!;
    const pose = h.openPanel("message", "/pose")!,
      stats = h.openPanel("message", "/stats")!;
    const plot = h.openPanel("plot", "/pose", "pose.pose.position.x")!;
    assert.ok(rgb && depth && png && cloud && cloud64 && pose && stats && plot);
    assert.equal(h.openPanel("image", "/pose"), undefined);
    assert.equal(h.openPanel("cloud", "/cam/rgb"), undefined);
    assert.equal(h.openPanel("message", "/nothing"), undefined);
    assert.equal(h.openPanel("plot", "/pose"), undefined, "a plot needs a field");
    // The page's own numbers: pixels, points, the plot's points
    await until("rgb", () => drawn(p, rgb)?.width === 4 && drawn(p, rgb)?.height === 3);
    await until("depth", () => drawn(p, depth)?.width === 4);
    await until("png, decoded by the page", () => drawn(p, png)?.width === 4 && drawn(p, png)?.height === 2);
    await until("the cloud", () => drawn(p, cloud)?.points === 10);
    await until("the float64 cloud", () => drawn(p, cloud64)?.points === 10);
    await until("the tree", () => drawn(p, pose)?.at === 0);
    await until("the plot", () => drawn(p, plot)?.points === 21);
    // The cursor moves: the frames follow
    h.setCursor(ms(600));
    await until("the next cloud", () => drawn(p, cloud)?.points === 20);
    await until("the next pose", () => drawn(p, pose)?.at === 600e6);
    await until("stats", () => drawn(p, stats)?.at === 600e6);
    // A field of the tree into the open plot, as its menu sends it
    p.receive({ op: "addPanel", kind: "plot", topic: "/pose", field: "pose.covariance[0]", into: plot });
    await until("two lines", () => drawn(p, plot)?.series === 2);
    assert.deepEqual(shape(p).at(-1), ["plot", "pose.pose.position.x+pose.covariance[0]"]);
    // Reorder, resize, close
    p.receive({ op: "movePanel", id: plot, to: 0 });
    p.receive({ op: "panel", id: plot, height: 400 });
    p.receive({ op: "closePanel", id: stats });
    assert.deepEqual(shape(p).slice(0, 2), [
      ["plot", "pose.pose.position.x+pose.covariance[0]"],
      ["image", "/cam/rgb"],
    ]);
    assert.equal(p.panels!.specs[0]!.height, 400);
    assert.equal(p.panels!.specs.length, 7);
  });

  test("the layout: this machine's at the next open; saved to the project's file; restored from it", async () => {
    const v = await api();
    let p = await open(v);
    const before = shape(p);
    assert.equal(before.length, 7, "the last test's layout, kept on this machine");
    assert.equal(p.panels!.layoutView().source, "personal");
    assert.equal(p.panels!.layoutView().project, project);
    assert.equal(p.panels!.layoutView().projectExists, false);
    // Saved to the project: the file, of topics and no ids
    p.receive({ op: "saveLayout" });
    await until("the project's file", () => fs.existsSync(project));
    const saved = JSON.parse(fs.readFileSync(project, "utf8"));
    assert.equal(saved.version, 1);
    assert.deepEqual(
      saved.panels.map((x: { kind: string }) => x.kind),
      before.map((b) => b[0]),
    );
    assert.equal(saved.panels[0].id, undefined);
    await until("the project's", () => p.panels!.layoutView().source === "project");
    // Changed here, then back to the project's
    p.receive({ op: "closePanel", id: p.panels!.specs[0]!.id });
    assert.equal(p.panels!.layoutView().source, "personal");
    await vscode.commands.executeCommand("workbench.action.closeAllEditors");
    p = await open(v);
    assert.equal(shape(p).length, 6);
    p.receive({ op: "restoreProject" });
    await until("restored", () => p.panels!.specs.length === 7);
    assert.deepEqual(shape(p), before);
    // Its frames again
    const cloud = p.panels!.specs.find((s) => s.topic === "/lidar/points")!.id;
    await until("the cloud drawn", () => drawn(p, cloud)?.points === 10);
    // A topic this replay does not have: skipped, and kept in what is saved
    fs.writeFileSync(
      project,
      JSON.stringify({ version: 1, panels: [...saved.panels, { kind: "message", topic: "/gone", height: 200 }] }),
    );
    p.receive({ op: "restoreProject" });
    await until("skipped", () => p.panels!.layoutView().skipped === 1);
    assert.equal(p.panels!.specs.length, 7);
    p.receive({ op: "saveLayout" });
    await until("kept", () => JSON.parse(fs.readFileSync(project, "utf8")).panels.length === 8);
  });
});
