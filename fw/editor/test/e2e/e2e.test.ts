import assert from "node:assert/strict";
import { execFileSync, spawn } from "node:child_process";
import * as fs from "node:fs";
import * as os from "node:os";
import * as path from "node:path";
import * as vscode from "vscode";
import type { GraphEditor, GraphSession } from "../../src/graph_editor";
import type { TreeSession } from "../../src/tree_editor";

const root = vscode.workspace.workspaceFolders![0]!.uri.fsPath;
const setupScript = path.join(root, "install/setup.bash");
const GRAPH = `version: 1
ros_distro: humble
boxes:
  first:
    blocks:
      t: { driver: ticker }
      s: { algorithm: scale }
  second:
    blocks:
      t2: { driver: ticker }
      s2: { algorithm: scale }
edges:
  - t.tick -> s.x
  - t2.tick -> s2.x
`;
const PARAMS_GRAPH = `version: 1
ros_distro: humble
boxes:
  tuned:
    blocks:
      pin: { ros: pose_in, topics: { pose: /e2e_params/in } }
      c: { algorithm: pose_offset }
      pout: { ros: pose_out, topics: { pose: /e2e_params/out } }
edges:
  - pin.pose -> c.pose
  - c.out -> pout.pose
  - config://e2e_offset.yaml -> c.offset
`;
// A behavior block: the poses of pose_burst tick it, and its key is a type a tap can publish
const BT_TREE = `version: 1
inputs:
  pose: { type: geometry_msgs/msg/PoseStamped, mode: trigger, queue: { depth: 32 } }
root:
  Sequence:
    children:
      - pose_ok: { pose: "{pose}" }
      - SubTree: { tree: trees/e2e_check.tree.yaml, name: check, pose: "{pose}" }
`;
// Its SubTree: its numbers run under nav/check
const BT_SUB = `version: 1
inputs:
  pose: { type: geometry_msgs/msg/PoseStamped }
root:
  pose_ok: { pose: "{pose}" }
`;
const BT_GRAPH = `version: 1
ros_distro: humble
boxes:
  bt:
    blocks:
      burst: { driver: pose_burst }
      nav: { tree: trees/e2e_nav.tree.yaml }
edges:
  - burst.pose -> nav.pose
`;
let counter = 0;

async function until<T>(
  what: string,
  get: () => T | Promise<T>,
  ok: (v: T) => boolean = Boolean,
  ms = 60_000,
): Promise<T> {
  const end = Date.now() + ms;
  let last = await get();
  while (!ok(last)) {
    if (Date.now() > end) assert.fail(`${what}: still ${JSON.stringify(last)}`);
    await new Promise((r) => setTimeout(r, 100));
    last = await get();
  }
  return last;
}

async function open(text = GRAPH): Promise<{ uri: vscode.Uri; session: GraphSession; api: GraphEditor }> {
  const uri = vscode.Uri.file(path.join(root, "graphs", `e${++counter}.graph.yaml`));
  fs.writeFileSync(uri.fsPath, text);
  await vscode.commands.executeCommand("vscode.openWith", uri, "fw.graph");
  const ext = vscode.extensions.all.find((e) => e.packageJSON.name === "fw-graph-editor")!;
  const api = (await ext.activate()) as GraphEditor;
  const session = await until("the session", () => api.session(uri));
  return { uri, session: session!, api };
}

type Page = Pick<GraphSession | TreeSession, "probe">;
const count = (s: Page, selector: string) => s.probe({ action: "count", selector }) as Promise<number>;
// The details open folded (details_fold.tsx): their bar names what is selected, or the graph, and opened they stay open
async function openDetails(s: Page) {
  await until(
    "the details bar",
    () => count(s, "#details-toggle"),
    (n) => n === 1,
  );
  await s.probe({ action: "click", selector: '#details-toggle[aria-expanded="false"]' });
}
const runState = (s: GraphSession) => s.probe({ action: "text", selector: "#run-state" });
const clickWhenThere = async (s: Page, id: string) => {
  await until(
    id,
    () => count(s, `${id}:not(:disabled)`),
    (n) => n === 1,
  );
  await s.probe({ action: "click", selector: id });
};
function containers(): string[] {
  try {
    return execFileSync("pgrep", ["-a", "fw_container"], { encoding: "utf8" }).trim().split("\n");
  } catch {
    return []; // pgrep: nothing found
  }
}

suite("the real fw launch", () => {
  suiteSetup(() => {
    fs.mkdirSync(path.dirname(setupScript), { recursive: true });
    fs.writeFileSync(
      setupScript,
      `export PATH="${process.env.FW_BIN_DIR}:$PATH"\nexport AMENT_PREFIX_PATH="${process.env.FW_TEST_SAMPLE}:$AMENT_PREFIX_PATH"\n`,
    );
  });
  teardown(async () => {
    await vscode.commands.executeCommand("workbench.action.closeAllEditors");
    await until("nothing left running", containers, (c) => c.length === 0, 30_000);
  });

  test("Run starts every box, its output reaches the terminal, and Stop ends them all", async () => {
    const { uri, session, api } = await open();
    await clickWhenThere(session, "#run");
    await until(
      `running, with fw check saying ${JSON.stringify(vscode.languages.getDiagnostics(uri).map((d) => d.message))}`,
      () => runState(session),
      (t) => t === "Running",
    );
    const file = fs.realpathSync(uri.fsPath);
    const boxes = await until(
      "both boxes",
      () => api.boxesOf(file),
      (b) => b.length === 2,
    );
    assert.ok(
      boxes.every((b) => b.launch_pid === session.run.child?.pid),
      `reported by each: ${JSON.stringify(boxes)}`,
    );
    assert.equal(await count(session, "#run-stale"), 0, "the same hash as the text");
    await until(
      "the terminal has their output",
      () => session.run.recent,
      (t) => t.length > 0,
    );
    assert.equal(containers().length >= 2, true, "real processes");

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
    assert.equal(await count(session, "#run-exit"), 0, `no failure: ${session.run.recent.slice(-2000)}`);
    await until("no process left", containers, (c) => c.length === 0);
    assert.deepEqual(api.crashesOf(file), [], "a stop asked for is no crash");
  });

  test("kill -9 leaves a record of that box alone, and Stop adds none", async () => {
    const { uri, session, api } = await open();
    await clickWhenThere(session, "#run");
    const file = fs.realpathSync(uri.fsPath);
    const boxes = await until(
      "both boxes",
      () => api.boxesOf(file),
      (b) => b.length === 2,
    );
    await until(
      "active",
      () => count(session, ".box-state-active"),
      (n) => n === 2,
    );
    process.kill(boxes[0]!.pid, "SIGKILL");
    await until(
      "listed",
      () => session.probe({ action: "text", selector: "#crashes-button" }),
      (t) => t === "1 crash",
    );
    await session.probe({ action: "click", selector: "#crashes-button" });
    const row = String(await session.probe({ action: "text", selector: ".crash" }));
    assert.ok(row.includes(boxes[0]!.box) && row.includes(`pid ${boxes[0]!.pid}`), row);

    await clickWhenThere(session, "#stop");
    await until("no process left", containers, (c) => c.length === 0);
    await until(
      "stopped",
      () => session.run.childAlive,
      (a) => !a,
    );
    assert.deepEqual(
      api.crashesOf(file).map((c) => c.pid),
      [boxes[0]!.pid],
      `the other one stopped as asked: ${session.run.recent.slice(-2000)}`,
    );
    assert.equal(await session.probe({ action: "text", selector: "#crashes-button" }), "1 crash");
  });

  test("the real numbers: state, health, a rate, and a tap that is refused or takes effect", async () => {
    const { uri, session } = await open(
      GRAPH.replace(
        "      s2: { algorithm: scale }\n",
        "      s2: { algorithm: scale }\n      burst: { driver: pose_burst }\n",
      ),
    );
    await clickWhenThere(session, "#run");
    await until(
      `active, with fw check saying ${JSON.stringify(vscode.languages.getDiagnostics(uri).map((d) => d.message))}`,
      () => count(session, ".box-state-active"),
      (n) => n === 2,
    );
    await until(
      "healthy",
      () => count(session, '.react-flow__node[data-id="s"] [data-health="ok"]'),
      (n) => n === 1,
    );
    await session.probe({ action: "hover", selector: ".react-flow__edge" });
    await until(
      "a rate",
      () => session.probe({ action: "text", selector: "#edge-hint" }),
      (t) => /^[1-9]\d* \/s/.test(String(t)),
    );
    await session.probe({ action: "unhover", selector: ".react-flow__edge" });

    // An int has no .msg form: Container::set_tap's own words
    await session.probe({ action: "click", selector: '.react-flow__node[data-id="t"]' });
    await openDetails(session);
    const tick = '[data-tap="t.tick/publish"]';
    await clickWhenThere(session, tick);
    await until(
      "refused",
      () => count(session, `${tick}:disabled`),
      (n) => n === 1,
    );
    assert.match(String(await session.probe({ action: "text", selector: ".tap-refused" })), /in-process type/);

    await session.probe({ action: "click", selector: ".react-flow__pane" });
    await session.probe({ action: "click", selector: '.react-flow__node[data-id="burst"]' });
    const pose = '[data-tap="burst.pose/publish"]';
    await clickWhenThere(session, pose);
    // The switch shows what was asked for until the statistics agree, so it alone would prove nothing
    await until(
      "the box says it is on",
      () =>
        session.liveBoxes.some((b) => b.stats.taps.some((t) => t.block === "burst" && t.port === "pose" && t.publish)),
      Boolean,
    );
    assert.equal(await count(session, `${pose}:checked`), 1);
    assert.equal(await count(session, `${pose}:disabled`), 0);

    await clickWhenThere(session, "#stop");
    await until("no process left", containers, (c) => c.length === 0);
    await until(
      "none of it stays",
      () => count(session, ".box-state"),
      (n) => n === 0,
    );
  });

  test("a graph started outside this window is stopped by the number it reports", async () => {
    const { uri, session, api } = await open();
    await until("connected", () => api.agent.connected);
    await until(
      "the environment is good",
      () => count(session, "#run:not(:disabled)"),
      (n) => n === 1,
    );
    const log = fs.openSync(path.join(root, "outside.log"), "w");
    const env = (await api.env.get(setupScript)).env!;
    const outside = spawn("fw", ["launch", uri.fsPath], { env, detached: true, stdio: ["ignore", log, log] });
    fs.closeSync(log);
    await until(
      "running",
      () => runState(session),
      (t) => t === "Running",
    );
    const boxes = await until(
      "both boxes",
      () => api.boxesOf(fs.realpathSync(uri.fsPath)),
      (b) => b.length === 2,
    );
    assert.ok(
      boxes.every((b) => b.launch_pid === outside.pid),
      JSON.stringify(boxes),
    );
    await clickWhenThere(session, "#stop");
    await until(
      "ended",
      () => outside.exitCode ?? outside.signalCode,
      (c) => c !== null,
    );
    await until("no process left", containers, (c) => c.length === 0);
    await until(
      "Run again",
      () => count(session, "#run:not(:disabled)"),
      (n) => n === 1,
    );
  });

  test("a change made with fw params while it runs is on the panel, and commit puts it in the file", async () => {
    const file = path.join(root, "config", "e2e_offset.yaml");
    fs.mkdirSync(path.dirname(file), { recursive: true });
    fs.writeFileSync(file, "dz: 1  # kept\n");
    const { session } = await open(PARAMS_GRAPH);
    await clickWhenThere(session, "#run");
    await until(
      "running",
      () => runState(session),
      (t) => t === "Running",
    );
    const env = { ...process.env, PATH: `${process.env.FW_BIN_DIR}:${process.env.PATH}` };
    await until("the box takes it", () => {
      try {
        execFileSync("fw", ["params", "set", "config://e2e_offset.yaml#/dz", "2.5"], {
          cwd: root,
          env,
          stdio: "ignore",
        });
        return true;
      } catch {
        return false;
      }
    });
    await until(
      "listed",
      () => session.probe({ action: "text", selector: "#params-button" }),
      (t) => t === "1 unsaved param",
    );
    assert.equal(fs.readFileSync(file, "utf8"), "dz: 1  # kept\n", "applied, not written");
    await session.probe({ action: "click", selector: "#params-button" });
    await until(
      "the group",
      () => count(session, ".params-group input"),
      (n) => n === 1,
    );
    await session.probe({ action: "click", selector: ".params-group input" });
    await clickWhenThere(session, "#params-commit");
    await until(
      "written",
      () => fs.readFileSync(file, "utf8"),
      (t) => t === "dz: 2.5  # kept\n",
    );

    // The same from the form of the file's node: what runs takes it, and the file keeps what it has
    const field = '[data-config="/dz"]';
    const note = () => session.probe({ action: "text", selector: '[data-config-tried="/dz"]' });
    await session.probe({ action: "click", selector: '.react-flow__node[data-id="config://e2e_offset.yaml"]' });
    await openDetails(session);
    await until(
      "what was committed",
      () => session.probe({ action: "value", selector: field }),
      (v) => v === "2.5",
    );
    await session.probe({ action: "type", selector: field, text: "3.5", end: "Enter" });
    await until("in this run", note, (t) => String(t).startsWith("In this run only: the file has 2.5."));
    await until(
      "what runs has",
      () => session.probe({ action: "value", selector: field }),
      (v) => v === "3.5",
    );
    assert.equal(fs.readFileSync(file, "utf8"), "dz: 2.5  # kept\n", "applied, not written");
    await clickWhenThere(session, "#stop");
    await until("no process left", containers, (c) => c.length === 0);
    // With nothing that runs it is the file that changes
    await until("what was tried is told", note, (t) => String(t).startsWith("3.5 was tried in a run"));
    await until(
      "what the file has",
      () => session.probe({ action: "value", selector: field }),
      (v) => v === "2.5",
    );
    await session.probe({ action: "type", selector: field, text: "4", end: "Enter" });
    await until(
      "written by the form",
      () => fs.readFileSync(file, "utf8"),
      (t) => t === "dz: 4  # kept\n",
    );
  });

  test("a backup of a resource's file put back from its details", async () => {
    const data = path.join(root, "data");
    const file = path.join(data, "site.txt");
    const kept = `${file}.backups`;
    fs.rmSync(data, { recursive: true, force: true });
    fs.mkdirSync(kept, { recursive: true });
    fs.writeFileSync(file, "now");
    try {
      const { session } = await open(
        `version: 1\nros_distro: humble\nboxes:\n  main:\n    resources:\n      site: { plugin: "data://site.txt", create_if_missing: true }\n    blocks: {}\n`,
      );
      const told: string[] = [];
      const offered: string[] = [];
      const asked: string[] = [];
      let sure = false;
      session.tell = (m) => void told.push(m);
      session.pick = async (_title, rows) => {
        offered.splice(0, offered.length, ...rows.map((r) => `${r.label}: ${r.description}`));
        return rows[1]!.value;
      };
      session.confirmFiles = async (q) => (asked.push(`${q.message} ${q.detail}`), sure);
      await until(
        "the resource",
        () => count(session, '.react-flow__node[data-id="site"]'),
        (n) => n === 1,
      );
      await session.probe({ action: "click", selector: '.react-flow__node[data-id="site"]' });
      await openDetails(session);
      await clickWhenThere(session, "#resource-restore");
      await until(
        "none yet",
        () => told.join(),
        (t) => /^data:\/\/site.txt has no backups yet/.test(t),
      );

      fs.writeFileSync(path.join(kept, "20261230-081500-clean.txt"), "good");
      fs.writeFileSync(path.join(kept, "20261231-093000-after_crash.txt"), "cut off");
      told.length = 0;
      await clickWhenThere(session, "#resource-restore");
      await until(
        "the question",
        () => asked.length,
        (n) => n === 1,
      );
      assert.deepEqual(offered, [
        "2026-12-31 09:30:00: after a crash: it was not closed properly",
        "2026-12-30 08:15:00: closed properly",
      ]);
      assert.match(
        asked[0]!,
        /^Put the backup of 2026-12-30 08:15:00 in place of data:\/\/site.txt\? The file as it is now/,
      );
      assert.equal(fs.readFileSync(file, "utf8"), "now", "no means nothing is changed");
      sure = true;
      await clickWhenThere(session, "#resource-restore");
      await until(
        "put back",
        () => told.join(),
        (t) => /restored 20261230-081500-clean\.txt$/.test(t),
      );
      assert.equal(fs.readFileSync(file, "utf8"), "good");
      const now = fs.readdirSync(kept).find((n) => !/^2026123[01]-/.test(n) && n.endsWith(".txt"))!;
      assert.equal(fs.readFileSync(path.join(kept, now), "utf8"), "now", "what it was is a backup itself");
    } finally {
      fs.rmSync(data, { recursive: true, force: true });
    }
  });

  test("fw doctor, the project's Claude Code skill, and the documentation, by their commands", async () => {
    await open();
    const said = await vscode.commands.executeCommand<string>("fw.doctor", root);
    assert.match(said, /^fw doctor: \S/);
    assert.doesNotMatch(said, /gave no result|not on the PATH/);
    const skill = path.join(root, ".claude", "skills", "fw", "SKILL.md");
    const before = fs.existsSync(skill) ? fs.readFileSync(skill) : null;
    fs.rmSync(skill, { force: true });
    try {
      assert.match(
        await vscode.commands.executeCommand<string>("fw.updateSkill", root),
        /^fw skill: wrote .*SKILL\.md/,
      );
      assert.match(fs.readFileSync(skill, "utf8"), /^---\nname: fw/);
      assert.match(await vscode.commands.executeCommand<string>("fw.updateSkill", root), /is up to date/);
    } finally {
      if (before) fs.writeFileSync(skill, before);
      else fs.rmSync(skill, { force: true });
    }

    const shown = (name: RegExp) =>
      until("its preview", () => vscode.window.tabGroups.all.some((g) => g.tabs.some((t) => name.test(t.label))));
    const page = await vscode.commands.executeCommand<string>("fw.openDocs", root);
    assert.match(page, /\/en\/README\.md$/);
    assert.ok(fs.existsSync(page), page);
    await shown(/README/);
    const own = await vscode.commands.executeCommand<string>("fw.generateDocs", root);
    assert.equal(own, path.join(root, ".fw", "docs", "index.md"));
    assert.ok(fs.existsSync(own));
    await shown(/index/);
  });

  test("a graph with an error ends by itself and says so", async () => {
    const { uri, session } = await open();
    const doc = await vscode.workspace.openTextDocument(uri);
    const edit = new vscode.WorkspaceEdit();
    edit.replace(
      uri,
      new vscode.Range(0, 0, doc.lineCount, 0),
      GRAPH.replace("algorithm: scale", "algorithm: no_such_block"),
    );
    await vscode.workspace.applyEdit(edit);
    await doc.save();
    await clickWhenThere(session, "#run");
    await until(
      "why",
      () => session.probe({ action: "text", selector: "#run-exit" }),
      (t) => /exit code/.test(String(t)),
    );
    await until(
      "the terminal",
      () => session.run.recent,
      (t) => /no_such_block/.test(t),
    );
    await until(
      "Run again",
      () => count(session, "#run:not(:disabled)"),
      (n) => n === 1,
    );
  });
  test("a behavior block runs: its colours on both tabs, its key's value, and the trace and key taps through the agent", async () => {
    const tree = path.join(root, "graphs", "trees", "e2e_nav.tree.yaml");
    fs.mkdirSync(path.dirname(tree), { recursive: true });
    fs.writeFileSync(tree, BT_TREE);
    const sub = path.join(root, "graphs", "trees", "e2e_check.tree.yaml");
    fs.writeFileSync(sub, BT_SUB);
    const { uri, session, api } = await open(BT_GRAPH);
    await clickWhenThere(session, "#run");
    await until(
      `active, with fw check saying ${JSON.stringify(vscode.languages.getDiagnostics(uri).map((d) => d.message))}`,
      () => count(session, ".box-state-active"),
      (n) => n === 1,
    );
    const nav = '.react-flow__node[data-id="nav"]';
    await until(
      "its ports, from the tree file",
      () => count(session, '[data-port="nav.status"]'),
      (n) => n === 1,
    );
    // The last pose has x = 20: the root succeeded, and is IDLE again until the next tick
    const trees = () => JSON.stringify(session.liveBoxes.map((b) => b.stats.trees)).slice(0, 3000);
    await until(
      "its tree's numbers",
      () => trees(),
      (t) => t.includes('"block":"nav"'),
    );
    await until(
      `the root's last result, with ${trees()}`,
      () => session.probe({ action: "attr", selector: `${nav} .root-dot`, name: "data-last" }),
      (v) => v === "success",
    );
    assert.equal(await session.probe({ action: "attr", selector: `${nav} .block`, name: "data-root" }), "idle");
    const tapped = (port: string) =>
      session.liveBoxes.some((b) => b.stats.taps.some((t) => t.block === "nav" && t.port === port && t.publish));

    // The trace, from the graph's details panel
    await until(
      "the click",
      () => session.probe({ action: "click", selector: nav }),
      (v) => v !== null,
    );
    await openDetails(session);
    await clickWhenThere(session, '[data-tap="nav._trace/publish"]');
    await until("the box says the trace is on", () => tapped("_trace"));

    // The tree's tab, bound to the instance that runs
    assert.equal(await session.probe({ action: "dblclick", selector: `${nav} .block` }), true);
    const tab = (await until("the tree's tab", () => api.trees!.session(vscode.Uri.file(tree))))!;
    await until(
      "bound",
      () => tab.bound?.instance,
      (i) => i === "nav",
    );
    await until(
      "its colours",
      () =>
        tab.probe({ action: "attr", selector: '.react-flow__node-card[data-id=""] .tree-card', name: "data-status" }),
      (v) => v === "idle",
    );
    assert.ok((await count(tab, '.live-dot[data-last="success"]')) >= 2, "the root and pose_ok returned success last");
    await until(
      "the key table",
      () => tab.probe({ action: "text", selector: '[data-key-row="pose"]' }),
      (t) => /20/.test(String(t)),
    );
    assert.equal(await count(tab, "#live-stale"), 0, "the file that runs");
    assert.equal(await tab.probe({ action: "click", selector: "#view-data" }), true);
    await until(
      "the key's value",
      () => tab.probe({ action: "text", selector: '[data-key-live="pose"]' }),
      (t) => /20/.test(String(t)),
    );
    assert.equal(await tab.probe({ action: "click", selector: '.react-flow__node[data-id="key:pose"]' }), true);
    await openDetails(tab);
    await clickWhenThere(tab, '[data-tap="pose/publish"]');
    await until("the box says the key's tap is on", () => tapped("_key/pose"));

    // The SubTree's tab, from its card: bound to nav/check, with its own numbers
    assert.equal(await tab.probe({ action: "click", selector: "#view-control" }), true);
    await until(
      "the SubTree's card",
      () => count(tab, '.react-flow__node-card[data-id="1"]'),
      (n) => n === 1,
    );
    assert.equal(await tab.probe({ action: "dblclick", selector: '.react-flow__node-card[data-id="1"]' }), true);
    const subTab = (await until("the SubTree's tab", () => api.trees!.session(vscode.Uri.file(sub))))!;
    await until(
      "bound to it",
      () => subTab.bound?.instance,
      (i) => i === "nav/check",
    );
    await until(
      `its numbers, with ${JSON.stringify(subTab.bindingOptions())} and ${trees()}`,
      () => subTab.liveView()?.nodes ?? null,
      (n) => n !== null && Object.keys(n).length > 0,
    );
    await until(
      "its root's colour",
      () =>
        subTab.probe({
          action: "attr",
          selector: '.react-flow__node-card[data-id=""] .tree-card',
          name: "data-status",
        }),
      (v) => typeof v === "string" && v !== "",
    );
    assert.ok((await count(subTab, '.live-dot[data-last="success"]')) >= 1, "pose_ok returned success last");

    await vscode.commands.executeCommand("vscode.openWith", uri, "fw.graph");
    await clickWhenThere(session, "#stop");
    await until("no process left", containers, (c) => c.length === 0);
  });
});

// The simulated world on the canvas: the world node from the robot's robot.yaml as fw check read it,
// a port bound by a line to its resource, a line that would not stand refused with why, the details' binding, and the
// real / sim switch
const ROBOT = `fw_robot: 1
name: rover
sensors:
  imu:    { kind: imu, frame: imu_link, rate: 200 }
  joints: { kind: joint_state, joints: [fl, fr, rl, rr] }
actuators:
  wheels: { kind: joint_velocity, joints: [fl, fr, rl, rr] }
truth: [base_link]
`;
const SIM_GRAPH = `version: 1
ros_distro: humble
robots:
  rover: { kind: rover, path: ../robots/rover }
boxes:
  ctl:
    blocks:
      act:    { algorithm: JsCmd }
      wheels: { device: WheelJs }
      imu:    { driver: imu_serial, sim: { imu: imu } }
edges:
  - act.out -> wheels.cmd
`;

suite("the simulated world on the canvas", () => {
  suiteSetup(() => {
    fs.mkdirSync(path.dirname(setupScript), { recursive: true });
    fs.writeFileSync(
      setupScript,
      `export PATH="${process.env.FW_BIN_DIR}:$PATH"\nexport AMENT_PREFIX_PATH="${process.env.FW_TEST_SAMPLE}:$AMENT_PREFIX_PATH"\n`,
    );
    fs.mkdirSync(path.join(root, "robots", "rover"), { recursive: true });
    fs.writeFileSync(path.join(root, "robots", "rover", "robot.yaml"), ROBOT);
  });
  teardown(() => vscode.commands.executeCommand("workbench.action.closeAllEditors"));

  test("the world node, a binding drawn, one refused, one picked, and real again", async () => {
    const { uri, session } = await open(SIM_GRAPH);
    const doc = () => vscode.workspace.textDocuments.find((d) => d.uri.toString() === uri.toString())!.getText();
    // The switch is in the tab's title bar: its commands, once the tab is the active one
    await until(
      "the sim target",
      async () => {
        await vscode.commands.executeCommand("fw.targetSim");
        return count(session, ".world");
      },
      (n) => n > 0,
    );
    // and on the canvas beside Run: Real | Sim, the one on Sim now
    await until(
      "Sim on beside Run",
      () => count(session, "#target-switch-sim.target-on"),
      (n) => n === 1,
    );
    // imu, joints, wheels, truth/base_link: once fw check read the robot
    await until(
      "the world's resources",
      () => count(session, ".world .world-row"),
      (n) => n === 4,
    );
    // No world runs here: the node says so, with where it looked
    const said = await until(
      "the running world",
      () => session.probe({ action: "text", selector: "#world-live" }),
      (t) => String(t).includes("no world running"),
    );
    assert.match(String(said), /ROS_DOMAIN_ID/);
    await until(
      "the imu's binding",
      () => count(session, ".react-flow__edge.edge-sim"),
      (n) => n === 1,
    );
    assert.equal(await count(session, ".block-bound"), 1);

    // A device's output to a sensor of its type
    await until(
      "its ports",
      () => count(session, '[data-port="wheels.speeds"] .react-flow__handle'),
      (n) => n === 1,
    );
    await until(
      "the world in view",
      () => session.probe({ action: "onCanvas", selector: '[data-resource="joints"] .react-flow__handle' }),
      (v) => v === true,
    );
    await session.probe({
      action: "drag",
      from: '[data-port="wheels.speeds"] .react-flow__handle',
      to: '[data-resource="joints"] .react-flow__handle',
    });
    await until("the binding in the file", doc, (t) =>
      t.includes("wheels: { device: WheelJs, sim: { speeds: joints } }"),
    );
    await until(
      "its line",
      () => count(session, ".react-flow__edge.edge-sim"),
      (n) => n === 2,
    );

    // An IMU is no joint state: not drawn, and the hint says why
    const before = doc();
    await session.probe({
      action: "drag",
      from: '[data-port="imu.imu"] .react-flow__handle',
      to: '[data-resource="joints"] .react-flow__handle',
    });
    const hint = await until(
      "why not",
      () => session.probe({ action: "text", selector: ".wire-hint" }),
      (t) => typeof t === "string" && t.length > 0,
    );
    assert.match(String(hint), /imu\.imu is sensor_msgs\/msg\/Imu, and joints is sensor_msgs\/msg\/JointState/);
    assert.equal(doc(), before);

    // The details: the written input to the actuator, from what fits
    await session.probe({ action: "click", selector: '.react-flow__node[data-id="wheels"] .block-name' });
    await openDetails(session);
    await until(
      "the binding's choice",
      () => count(session, '#details-sim select[data-sim-port="cmd"]'),
      (n) => n === 1,
    );
    assert.deepEqual(
      await session.probe({ action: "texts", selector: '#details-sim select[data-sim-port="cmd"] option' }),
      ["— not bound", "wheels"],
    );
    await session.probe({ action: "select", selector: '#details-sim select[data-sim-port="cmd"]', value: "wheels" });
    await until("both in the file", doc, (t) => t.includes("sim: { speeds: joints, cmd: wheels }"));

    // New block from the world: a block only in the world, bound to the sensor picked
    let kinds: string[] = [];
    session.pickKind = async (more: string[] = []) => {
      kinds = more;
      return more[0];
    };
    session.pick = async () => "truth/base_link" as never;
    session.ask = async (_prompt, _hint, _problem, value) => value; // the output's name: the resource's, as offered
    await clickWhenThere(session, "#new-block");
    await until("the world's block in the file", doc, (t) =>
      /base_link(_\d+)?: \{ sim: \{ base_link: truth\/base_link \}, targets: \[sim\] \}/.test(t),
    );
    assert.deepEqual(kinds, ["from the world (sim only)"]);

    // Where a block exists, from the toggle on it: Both -> Real only -> Sim only -> Both
    const toggle = '.react-flow__node[data-id="act"] .targets-toggle';
    const state = () => session.probe({ action: "attr", selector: toggle, name: "data-targets" });
    await until("the toggle", state, (v) => v === "real+sim");
    await session.probe({ action: "click", selector: toggle });
    await until("real only in the file", doc, (t) => t.includes("act:    { algorithm: JsCmd, targets: [real] }"));
    await until("its state", state, (v) => v === "real");
    assert.ok((await count(session, '.react-flow__node[data-id="act"] .block-elsewhere')) === 1, "faint under sim");
    await session.probe({ action: "click", selector: toggle });
    await until("sim only in the file", doc, (t) => t.includes("act:    { algorithm: JsCmd, targets: [sim] }"));
    await until("its state", state, (v) => v === "sim");
    await session.probe({ action: "click", selector: toggle });
    await until("both again", doc, (t) => t.includes("act:    { algorithm: JsCmd }"));
    assert.equal(
      await count(session, '.react-flow__node[data-id^="base_link"] button.targets-toggle'),
      0,
      "a block only in the world has no toggle",
    );
    assert.equal(
      await count(session, '.react-flow__node[data-id^="base_link"] .targets-fixed[data-targets="sim"]'),
      1,
      "only its fixed sim chip",
    );

    // Real, by the canvas's switch: the robot with its hardware, not the world's resources; no bindings drawn
    await session.probe({ action: "click", selector: "#target-switch-real" });
    await until(
      "the world's rows gone",
      () => count(session, ".world .world-row"),
      (n) => n === 0,
    );
    assert.equal(await count(session, ".world-real"), 1);
    assert.equal(await count(session, ".react-flow__edge.edge-sim"), 0);
    assert.equal(await session.probe({ action: "text", selector: "#run" }), "Run · real");
  });

  // A block only in the world is its bindings: its last line taken away takes it (its tap too); a sensor
  // dragged from the robot node to where there is nothing makes it again, bound. And a file with an error in it keeps
  // the robot node as the last check that read it said, its resources and lines
  test("a block only in the world goes with its last binding and comes back from a sensor dragged out; an error in the file leaves the robot node", async () => {
    const { uri, session } = await open(
      SIM_GRAPH.replace("edges:", "      truth:  { sim: { pose: truth/base_link }, targets: [sim] }\nedges:") +
        "taps:\n  - { output: truth.pose, publish: true }\n",
    );
    const doc = () => vscode.workspace.textDocuments.find((d) => d.uri.toString() === uri.toString())!.getText();
    await until(
      "the sim target",
      async () => {
        await vscode.commands.executeCommand("fw.targetSim");
        return count(session, "#target-switch-sim.target-on");
      },
      (n) => n === 1,
    );
    await until(
      "the world's resources",
      () => count(session, ".world .world-row"),
      (n) => n === 4,
    );
    await until(
      "the imu's and the truth's lines",
      () => count(session, ".react-flow__edge.edge-sim"),
      (n) => n === 2,
    );
    await session.probe({ action: "click", selector: '.react-flow__edge[data-id="sim:truth.pose"]' });
    await until(
      "selected",
      () => count(session, ".react-flow__edge.selected"),
      (n) => n === 1,
    );
    await session.probe({ action: "key", key: "Delete" });
    await until(
      "the block and its tap out of the file",
      doc,
      (t) => !t.includes("truth:") && !t.includes("truth.pose"),
    );
    await until(
      "its node gone",
      () => count(session, '.react-flow__node[data-id="truth"]'),
      (n) => n === 0,
    );
    assert.equal(await count(session, ".world .world-row"), 4, "the robot node as it was");
    assert.equal(await count(session, ".react-flow__edge.edge-sim"), 1);

    // Made again in one move: the sensor dragged out of the robot node to empty canvas, a block bound to it, its
    // output named as asked (the tutorial's pose, not the resource's base_link)
    let asked = "";
    session.ask = async (prompt) => {
      asked = prompt;
      return "pose";
    };
    await session.probe({
      action: "dragBy",
      from: '[data-resource="truth/base_link"] .react-flow__handle',
      dx: -300,
      dy: 200,
    });
    await until("the world's block in the file", doc, (t) =>
      /base_link(_\d+)?: \{ sim: \{ pose: truth\/base_link \}, targets: \[sim\] \}/.test(t),
    );
    assert.ok(asked.includes("truth/base_link"), asked);
    await until(
      "its line",
      () => count(session, ".react-flow__edge.edge-sim"),
      (n) => n === 2,
    );

    // Another output of it: a sensor dropped on it, or chosen in its details; one taken out there
    const made = /(base_link(?:_\d+)?): \{ sim:/.exec(doc())![1]!;
    session.ask = async (prompt, _hint, check) => {
      asked = prompt;
      assert.match(String(await check?.("pose")), /has an output 'pose' already/);
      return "acc";
    };
    await clickWhenThere(session, ".react-flow__controls-fitview"); // out from under the palette
    await until(
      "the block and the sensor on the canvas",
      async () =>
        (await session.probe({ action: "onCanvas", selector: `.react-flow__node[data-id="${made}"]` })) &&
        session.probe({ action: "onCanvas", selector: '[data-resource="imu"] .react-flow__handle' }),
      (all) => all === true,
    );
    await session.probe({
      action: "drag",
      from: '[data-resource="imu"] .react-flow__handle',
      to: `.react-flow__node[data-id="${made}"]`,
    });
    await until("the output added by the drop", doc, (t) =>
      t.includes(`${made}: { sim: { pose: truth/base_link, acc: imu }, targets: [sim] }`),
    );
    assert.ok(asked.includes("imu"), asked);
    await session.probe({ action: "click", selector: `.react-flow__node[data-id="${made}"]` });
    await openDetails(session);
    await until(
      "its two outputs in the details",
      () => session.probe({ action: "attrs", selector: "#details-sim [data-sim-port]", name: "data-sim-port" }),
      (now) => JSON.stringify(now) === '["pose","acc"]',
    );
    await session.probe({ action: "select", selector: '[data-sim-port="acc"]', value: "" });
    await until("the output taken out", doc, (t) =>
      t.includes(`${made}: { sim: { pose: truth/base_link }, targets: [sim] }`),
    );
    await session.probe({ action: "select", selector: "#sim-add-output", value: "imu" });
    await until("the output added in the details", doc, (t) => t.includes("acc: imu"));
    await until(
      "both shown",
      () => count(session, "#details-sim [data-sim-port]"),
      (n) => n === 2,
    );
    await session.probe({ action: "select", selector: '[data-sim-port="acc"]', value: "" });
    await until("taken out again", doc, (t) => !t.includes("acc: imu"));

    // An error in the file (a block that names no kind): fw check does not read it, and the robot node stays
    const edit = new vscode.WorkspaceEdit();
    const live = vscode.workspace.textDocuments.find((d) => d.uri.toString() === uri.toString())!;
    const written = /sim: \{ pose: truth\/base_link \}, /.exec(live.getText())!;
    edit.delete(
      uri,
      new vscode.Range(live.positionAt(written.index), live.positionAt(written.index + written[0].length)),
    );
    await vscode.workspace.applyEdit(edit);
    await until(
      "fw check's error",
      () => vscode.languages.getDiagnostics(uri).filter((d) => d.message.includes("names its kind once")).length,
      (n) => n > 0,
    );
    assert.equal(await count(session, ".world .world-row"), 4);
    assert.equal(await count(session, ".world-note"), 0, "not 'once fw check has read its robot.yaml'");
    assert.equal(await count(session, ".react-flow__edge.edge-sim"), 1, "the imu's line stays");
  });

  // Problems follow Real | Sim; what only the other target finds is counted on its side of the switch
  test("Problems show the current target's; what only the other finds is counted on the switch", async () => {
    // lone runs only on the robot: its inputs fed by nothing is what only the real target finds
    const { uri, session } = await open(
      SIM_GRAPH.replace("edges:", "      lone:   { algorithm: fw/Not, targets: [real] }\nedges:"),
    );
    const lone = () => vscode.languages.getDiagnostics(uri).filter((d) => d.message.includes("'lone"));
    await until(
      "real's warnings in Problems",
      () => lone().length,
      (n) => n > 0,
    );
    assert.ok(
      lone().every((d) => !d.message.startsWith("real target: ")),
      "which target is not in the text",
    );
    await until(
      "no count on the side that is on",
      () => count(session, "#target-switch-real .target-elsewhere"),
      (n) => n === 0,
    );
    await until(
      "the sim target",
      async () => {
        await vscode.commands.executeCommand("fw.targetSim");
        return count(session, "#target-switch-sim.target-on");
      },
      (n) => n === 1,
    );
    await until(
      "real's gone from Problems",
      () => lone().length,
      (n) => n === 0,
    );
    const badge = await until(
      "counted on Real",
      () => session.probe({ action: "text", selector: "#target-switch-real .target-elsewhere" }),
      (t) => typeof t === "string" && /⚠\d+/.test(t),
    );
    assert.match(String(badge), /⚠\d+/);
    assert.equal(await count(session, '.react-flow__node[data-id="lone"] .badge'), 0, "and not marked on the canvas");
    await session.probe({ action: "click", selector: "#target-switch-real" });
    await until(
      "back under real",
      () => lone().length,
      (n) => n > 0,
    );
    await until(
      "no count on Real",
      () => count(session, "#target-switch-real .target-elsewhere"),
      (n) => n === 0,
    );
  });

  // The world's mode (sim-protocol.md): chosen on the robot node, with lockstep's step timeout, never by text
  test("the world's mode on the robot node: lockstep, its step timeout, a wrong one refused, and realtime again", async () => {
    const { uri, session } = await open(SIM_GRAPH);
    const doc = () => vscode.workspace.textDocuments.find((d) => d.uri.toString() === uri.toString())!.getText();
    await until(
      "the sim target",
      async () => {
        await vscode.commands.executeCommand("fw.targetSim");
        return count(session, ".world");
      },
      (n) => n > 0,
    );
    const mode = () => session.probe({ action: "text", selector: "#world-mode option:checked" });
    await until("realtime, as nothing is written", mode, (t) => t === "realtime");
    assert.equal(await count(session, "#step-timeout"), 0); // realtime has none

    // lockstep: a sim: after robots:, as the guide writes it
    await session.probe({ action: "select", selector: "#world-mode", value: "lockstep" });
    await until("lockstep in the file", doc, (t) =>
      t.includes("  rover: { kind: rover, path: ../robots/rover }\nsim: { mode: lockstep }\nboxes:"),
    );
    await until("lockstep on the node", mode, (t) => t === "lockstep");
    await until(
      "its step timeout, the default",
      () => session.probe({ action: "text", selector: "#step-timeout" }),
      (t) => t === "step timeout: 2s",
    );

    // The step timeout: asked, with nothing written yet; what fw would not read is refused, and not written
    const asked: { prompt: string; value: string | undefined }[] = [];
    let problem: ((v: string) => string | null) | undefined;
    const answers = ["2 s", "500ms"];
    session.ask = async (prompt, _hint, p, value) => {
      asked.push({ prompt, value });
      problem = p;
      return answers.shift();
    };
    const before = doc();
    await clickWhenThere(session, "#step-timeout");
    await until(
      "asked",
      () => asked.length,
      (n) => n === 1,
    );
    assert.match(asked[0]!.prompt, /how long a box waits for a step's data/);
    assert.equal(asked[0]!.value, undefined);
    assert.match(String(problem!("2 s")), /a duration with a unit/);
    assert.match(String(problem!("0s")), /greater than 0/);
    assert.equal(problem!(""), null); // empty: the default
    await new Promise((r) => setTimeout(r, 500));
    assert.equal(doc(), before);
    await clickWhenThere(session, "#step-timeout");
    await until("the step timeout in the file", doc, (t) => t.includes("sim: { mode: lockstep, step_timeout: 500ms }"));
    await until(
      "on the node",
      () => session.probe({ action: "text", selector: "#step-timeout" }),
      (t) => t === "step timeout: 500ms",
    );

    // realtime again: mode goes, the step timeout stays for lockstep later, and the node has none to show
    await session.probe({ action: "select", selector: "#world-mode", value: "realtime" });
    await until(
      "realtime in the file",
      doc,
      (t) => t.includes("\nsim: { step_timeout: 500ms }\n") && !t.includes("mode:"),
    );
    await until("realtime on the node", mode, (t) => t === "realtime");
    await until(
      "no step timeout",
      () => count(session, "#step-timeout"),
      (n) => n === 0,
    );
  });

  // A device in a group: the graph's tab folds the group into one node and a group's tab
  // has no robot node, so under Sim the node shows what of its device the world binds; from there it is bound, and drawn
  test("a group's device: its ports on the group's node under Sim, bound from there", async () => {
    const { uri, session } = await open(SIM_GRAPH + "groups:\n  loop: { period: 10ms, blocks: [wheels, act] }\n");
    const doc = () => vscode.workspace.textDocuments.find((d) => d.uri.toString() === uri.toString())!.getText();
    const pin = (port: string) =>
      `.react-flow__node[data-id="loop:loop"] [data-port="wheels.${port}"] .react-flow__handle`;
    // Real: act.out -> wheels.cmd is inside the group, so the node shows neither
    await until(
      "the group's node",
      () => count(session, '.react-flow__node[data-id="loop:loop"]'),
      (n) => n === 1,
    );
    await until(
      "its blocks' ports known",
      () => count(session, '.react-flow__node[data-id="imu"] [data-port="imu.imu"]'),
      (n) => n === 1,
    );
    assert.deepEqual([await count(session, pin("speeds")), await count(session, pin("cmd"))], [0, 0]);
    await until(
      "the sim target",
      async () => {
        await vscode.commands.executeCommand("fw.targetSim");
        return count(session, ".world");
      },
      (n) => n > 0,
    );
    await until(
      "the world's resources",
      () => count(session, ".world .world-row"),
      (n) => n === 4,
    );
    // Sim: both, and they cannot be hidden
    await until(
      "its device's pins",
      async () => [await count(session, pin("speeds")), await count(session, pin("cmd"))],
      (v) => v[0] === 1 && v[1] === 1,
    );
    // The canvas fits the world into view a render after the pins come (fitView is queued): a drag before that ends
    // where the sensor was, and finds no handle there. So: in view, and where it was at the last look.
    const sensor = '[data-resource="imu"] .react-flow__handle';
    let last = "";
    await until(
      "the world in view, at rest",
      async () => {
        await new Promise((r) => setTimeout(r, 200));
        const was = last;
        last = JSON.stringify(await session.probe({ action: "rect", selector: sensor }));
        return last === was && (await session.probe({ action: "onCanvas", selector: sensor }));
      },
      (v) => v === true,
    );
    // To a sensor of another type: refused from the node as from the block, with why (the rules read the group's block)
    const before = doc();
    await session.probe({ action: "drag", from: pin("speeds"), to: sensor });
    const hint = await until(
      "why not",
      () => session.probe({ action: "text", selector: ".wire-hint" }),
      (t) => typeof t === "string" && t.length > 0,
    );
    assert.match(String(hint), /^wheels\.speeds is sensor_msgs\/msg\/JointState, and imu is sensor_msgs\/msg\/Imu/);
    assert.equal(doc(), before);
    // and on a canvas made narrower while it shows (another editor beside it), it wraps to stay within the sides
    const width = async () =>
      ((await session.probe({ action: "rect", selector: ".react-flow" })) as { width: number }).width;
    const wide = await width();
    const beside = path.join(root, "robots", "rover", "robot.yaml");
    await vscode.window.showTextDocument(await vscode.workspace.openTextDocument(beside), {
      viewColumn: vscode.ViewColumn.Beside,
      preserveFocus: true,
    });
    const narrow = await until("a narrower canvas", width, (w) => w < wide * 0.6);
    const [hintAt, canvasAt] = [
      await session.probe({ action: "rect", selector: ".wire-hint" }),
      await session.probe({ action: "rect", selector: ".react-flow" }),
    ];
    assert.equal(
      await session.probe({ action: "onCanvas", selector: ".wire-hint" }),
      true,
      `the why within the canvas (${wide} wide before): ${JSON.stringify(hintAt)} on ${JSON.stringify(canvasAt)}`,
    );
    const tab = vscode.window.tabGroups.all
      .flatMap((g) => g.tabs)
      .find((x) => x.input instanceof vscode.TabInputText && x.input.uri.fsPath === beside);
    await vscode.window.tabGroups.close(tab!);
    await until("the canvas as wide again", width, (w) => w > narrow * 1.4);
    // From the node to the world: the binding is written, and its line drawn from the node
    await session.probe({ action: "drag", from: pin("speeds"), to: '[data-resource="joints"] .react-flow__handle' });
    await until("the binding in the file", doc, (t) =>
      t.includes("wheels: { device: WheelJs, sim: { speeds: joints } }"),
    );
    await until(
      "its line, beside the imu's",
      () => count(session, ".react-flow__edge.edge-sim"),
      (n) => n === 2,
    );
    // Real again: the pins go, the binding stays in the file
    await session.probe({ action: "click", selector: "#target-switch-real" });
    await until(
      "the pins gone",
      async () => [await count(session, pin("speeds")), await count(session, pin("cmd"))],
      (v) => v[0] === 0 && v[1] === 0,
    );
    assert.ok(doc().includes("sim: { speeds: joints }"));
  });

  // The robot's hardware: the robot node in the real target, its one hardware port dragged to a
  // FW_HARDWARE input, a line to another input refused with why, and Add robot… from the robots root
  test("the robot's hardware: a line from its port, one refused, and Add robot", async () => {
    const robots = path.join(root, "robots_root");
    fs.mkdirSync(path.join(robots, "rover"), { recursive: true });
    fs.writeFileSync(
      path.join(robots, "rover", "robot.yaml"),
      ROBOT +
        `hardware:
  wheel_radius: { value: 60, unit: mm }
  track:        { value: 0.34, unit: m }
  max_wheel:    { value: 30, unit: rad/s }
`,
    );
    const { uri, session } = await open(`version: 1
ros_distro: humble
robots:
  rover: { kind: rover, path: ../robots_root/rover }
boxes:
  ctl:
    blocks:
      go:  { algorithm: GoAhead }
      act: { algorithm: JsCmd }
`);
    const doc = () => vscode.workspace.textDocuments.find((d) => d.uri.toString() === uri.toString())!.getText();
    // Under the real target too: the robot, its hardware as fw check read its robot.yaml
    await until(
      "the robot's hardware",
      () => count(session, "[data-hardware-entry]"),
      (n) => n === 3,
    );
    await until(
      "its ports",
      () => count(session, '[data-port="go.hw"] .react-flow__handle'),
      (n) => n === 1,
    );
    await clickWhenThere(session, ".react-flow__controls-fitview"); // the robot's rows came after the first fit
    await until(
      "both ends in view",
      async () =>
        (await session.probe({ action: "onCanvas", selector: '[data-port="go.hw"] .react-flow__handle' })) &&
        session.probe({ action: "onCanvas", selector: '[data-hardware="rover"] .react-flow__handle' }),
      (v) => v === true,
    );
    await session.probe({
      action: "drag",
      from: '[data-hardware="rover"] .react-flow__handle',
      to: '[data-port="go.hw"] .react-flow__handle',
    });
    await new Promise((r) => setTimeout(r, 1500));
    if (!doc().includes("robot://rover/hardware -> go.hw"))
      // what the canvas said, for the failure below
      console.log(
        "hardware drag: hint",
        await session.probe({ action: "text", selector: ".wire-hint" }),
        "edit-error",
        await session.probe({ action: "text", selector: "#edit-error" }),
        "from",
        JSON.stringify(
          await session.probe({ action: "rect", selector: '[data-hardware="rover"] .react-flow__handle' }),
        ),
        "to",
        JSON.stringify(await session.probe({ action: "rect", selector: '[data-port="go.hw"] .react-flow__handle' })),
        "canvas",
        JSON.stringify(await session.probe({ action: "rect", selector: ".react-flow" })),
        "handles",
        await count(session, '[data-hardware="rover"] .react-flow__handle'),
        "ports",
        await session.probe({ action: "texts", selector: '[data-port^="go."]' }),
      );
    await until("the line in the file", doc, (t) => t.includes("robot://rover/hardware -> go.hw"));
    // Into an input that is no FW_HARDWARE: not drawn, and why
    const before = doc();
    await session.probe({
      action: "drag",
      from: '[data-hardware="rover"] .react-flow__handle',
      to: '[data-port="act.cmd"] .react-flow__handle',
    });
    const hint = await until(
      "why not",
      () => session.probe({ action: "text", selector: ".wire-hint" }),
      (t) => typeof t === "string" && t.length > 0,
    );
    assert.match(String(hint), /act\.cmd is sensor_msgs\/msg\/JointState, not hardware/);
    assert.equal(doc(), before);

    // A graph with no robot: the robot node says so. New block's block from the world picks the robot first (Add
    // robot…: the robots root's robots, written into robots:), then one of its sensors as fw check read them.
    const second = await open(`version: 1
ros_distro: humble
boxes:
  ctl:
    blocks:
      go: { algorithm: GoAhead }
`);
    const doc2 = () =>
      vscode.workspace.textDocuments.find((d) => d.uri.toString() === second.uri.toString())!.getText();
    second.session.robotsRoot = robots;
    await until(
      "no robot yet",
      () => count(second.session, ".world-none #add-robot"),
      (n) => n === 1,
    );
    assert.equal(await second.session.probe({ action: "text", selector: "#add-robot" }), "Add robot…");
    const offered: string[][] = [];
    second.session.pick = async (_title: string, choices: { value: string }[]) => {
      offered.push(choices.map((c) => c.value));
      return (choices.find((c) => c.value === "root:rover") ?? choices[0]!).value as never;
    };
    // The robot's list shows at once and takes the running world's robots below it as they come: here, with all of it
    second.session.pickSoon = async (title, now, later) => second.session.pick(title, [...now, ...(await later)]);
    second.session.pickKind = async (more: string[] = []) => more[0];
    second.session.ask = async (_prompt, _hint, _problem, value) => value; // the output's name: the resource's
    await clickWhenThere(second.session, "#new-block");
    await until("robots: in the file", doc2, (t) =>
      t.includes(`rover: { kind: rover, path: ${path.join(robots, "rover")} }`),
    );
    assert.deepEqual(offered[0], ["own:robots/rover", "root:rover", "\0file"]);
    await until("the sim block", doc2, (t) => /\{ sim: \{ \w+: [\w/]+ \}, targets: \[sim\] \}/.test(t));
    assert.ok(
      offered[1]!.includes("imu") && !offered[1]!.includes("wheels"),
      `the robot's sensors, not its actuators: ${offered[1]}`,
    );
    await until(
      "the robot node",
      () => count(second.session, ".world-real #add-robot"),
      (n) => n === 1,
    );
    assert.equal(await second.session.probe({ action: "text", selector: "#add-robot" }), "Change robot…");
    // A robot.yaml…: the file dialog starts in the project's robots/ (where a project keeps its own), else the graph's folder
    const starts: string[] = [];
    second.session.pickSoon = async () => "\0file" as never;
    second.session.pickRobot = async (from: string) => (starts.push(from), undefined);
    const robotsHere = path.join(root, "robots"),
      had = fs.existsSync(robotsHere);
    if (had) fs.renameSync(robotsHere, robotsHere + ".away");
    try {
      await second.session.addRobot();
      fs.mkdirSync(robotsHere);
      await second.session.addRobot();
    } finally {
      fs.rmSync(robotsHere, { recursive: true, force: true });
      if (had) fs.renameSync(robotsHere + ".away", robotsHere);
    }
    assert.deepEqual(starts, [path.join(root, "graphs"), robotsHere]);
  });

  // The project's own robot and the shared one of its name: chosen in Add robot…, the difference on the node and in its
  // details, the problem that leads there, and one copied over the other, each way, only once it is agreed to
  test("the shared robot: where the graph's differs, and the two made the same", async () => {
    const assets = path.join(process.env.FW_TEST_SCRATCH!, "assets"); // outside the workspace, as it is for everyone
    const own = path.join(root, "robots", "syncer"),
      shared = path.join(assets, "robots", "syncer");
    const robotYaml = (rate: number) =>
      `fw_robot: 1\nname: syncer\nsensors:\n  imu: { kind: imu, frame: imu_link, rate: ${rate} }\n`;
    fs.mkdirSync(own, { recursive: true });
    fs.mkdirSync(shared, { recursive: true });
    fs.writeFileSync(path.join(own, "robot.yaml"), robotYaml(200));
    fs.writeFileSync(path.join(shared, "robot.yaml"), robotYaml(100));
    const setup = fs.readFileSync(setupScript, "utf8");
    fs.writeFileSync(setupScript, `${setup}export FW_ASSETS_DIR="${assets}"\n`);
    try {
      const { uri, session } = await open(`version: 1
ros_distro: humble
boxes:
  ctl:
    blocks:
      imu: { driver: imu_serial, sim: { imu: imu } }
`);
      const doc = () => vscode.workspace.textDocuments.find((d) => d.uri.toString() === uri.toString())!.getText();
      // Add robot… has the project's own, at once, and what it is to the shared one when fw has said it
      let rows: { value: string; description?: string }[] = [];
      session.pickSoon = async (_title, now, ...later) => {
        rows = [...now, ...(await Promise.all(later)).flat()];
        return "own:robots/syncer" as never;
      };
      await until(
        "the project's environment",
        async () => {
          await session.addRobot();
          return rows.filter((r) => r.value === "own:robots/syncer").map((r) => r.description);
        },
        (d) => d.length === 2,
      );
      assert.deepEqual(
        rows.filter((r) => r.value === "own:robots/syncer").map((r) => r.description),
        ["robots/syncer: this project's", "robots/syncer: this project's, 1 difference from the shared robot"],
      );
      await until("robots: in the file", doc, (t) => t.includes("syncer: { kind: syncer, path: ../robots/syncer }"));

      // On Sim the node says it; a click on that opens the details, with the difference
      await clickWhenThere(session, "#target-switch-sim");
      const state = () =>
        count(session, "#robot-shared").then((n) =>
          n === 1 ? session.probe({ action: "text", selector: "#robot-shared" }) : "",
        );
      await until("the difference on the node", state, (t) => t === "1 difference from the shared robot");
      // Its problem leads to the robot's details, folded until then, with each difference
      const row = '[data-difference="sensors.imu.rate"]';
      assert.equal(await count(session, row), 0);
      await clickWhenThere(session, "#problems-button");
      await clickWhenThere(session, "#problems-list .problem-warning");
      await until(
        "the difference in the details",
        () => count(session, row),
        (n) => n === 1,
      );
      assert.match(String(await session.probe({ action: "text", selector: row })), /this project200shared100$/);

      // Refused: nothing is written
      const asked: { message: string; detail: string }[] = [];
      session.confirmFiles = async (q) => (asked.push(q), false);
      await clickWhenThere(session, "#robot-to-shared");
      await until(
        "the question",
        () => asked.length,
        (n) => n === 1,
      );
      assert.match(asked[0]!.message, /^Copy 1 file of this project's syncer over the shared one\?$/);
      assert.match(asked[0]!.detail, /robot\.yaml/);
      assert.equal(fs.readFileSync(path.join(shared, "robot.yaml"), "utf8"), robotYaml(100));

      // Agreed to, and again for what is committed nowhere: written, and the node says so
      asked.length = 0;
      session.confirmFiles = async (q) => (asked.push(q), true);
      const said: string[] = [];
      session.tell = (m) => void said.push(m);
      await until("the sync", () => session.syncRobot("shared"));
      assert.equal(asked.length, 2);
      assert.match(asked[1]!.message, /would be lost/);
      assert.equal(fs.readFileSync(path.join(shared, "robot.yaml"), "utf8"), robotYaml(200));
      assert.match(said.at(-1)!, /Copied 1 file/);
      await until("the same now", state, (t) => t === "same as the shared robot");

      // The shared one changes outside the editor (fw sim): seen, and taken over the project's
      fs.writeFileSync(path.join(shared, "robot.yaml"), robotYaml(50));
      await until("seen again", state, (t) => t === "1 difference from the shared robot");
      assert.ok(await session.syncRobot("project"));
      assert.equal(fs.readFileSync(path.join(own, "robot.yaml"), "utf8"), robotYaml(50));
      await until("the same again", state, (t) => t === "same as the shared robot");

      // A robot.yaml saved in VS Code, and one with changes that are not saved: nothing is copied from under it
      const yaml = await vscode.workspace.openTextDocument(path.join(own, "robot.yaml"));
      const write = async (rate: number) => {
        const e = new vscode.WorkspaceEdit();
        e.replace(yaml.uri, new vscode.Range(0, 0, yaml.lineCount, 0), robotYaml(rate));
        await vscode.workspace.applyEdit(e);
      };
      await write(25);
      await yaml.save();
      await until("the saved robot.yaml checked", state, (t) => t === "1 difference from the shared robot");
      await write(30);
      assert.equal(await session.syncRobot("shared"), false);
      await yaml.save();
      assert.equal(fs.readFileSync(path.join(shared, "robot.yaml"), "utf8"), robotYaml(50));
    } finally {
      fs.writeFileSync(setupScript, setup);
    }
  });

  // A robot the shared folder does not have yet, shared from its details; and a graph on the shared robot itself, which
  // is copied into a project that has none of that name
  test("the shared robot: one not shared yet, and the shared one copied into the project", async () => {
    const assets = path.join(process.env.FW_TEST_SCRATCH!, "assets_new");
    const shared = path.join(assets, "robots", "newbie"),
      own = path.join(root, "robots", "newbie");
    fs.mkdirSync(path.join(assets, "robots"), { recursive: true });
    fs.mkdirSync(own, { recursive: true });
    fs.writeFileSync(path.join(own, "robot.yaml"), "fw_robot: 1\nname: newbie\n");
    const setup = fs.readFileSync(setupScript, "utf8");
    fs.writeFileSync(setupScript, `${setup}export FW_ASSETS_DIR="${assets}"\n`);
    const graph = (folder: string) =>
      `version: 1\nros_distro: humble\nrobots:\n  newbie: { kind: newbie, path: ${folder} }\n` +
      "boxes:\n  ctl:\n    blocks:\n      go: { algorithm: GoAhead }\n";
    const robotDetails = async (session: GraphSession, state: string) => {
      await openDetails(session);
      await until("the robot node", async () => {
        await session.probe({ action: "click", selector: ".world .block-name" });
        return count(session, `#details-shared-robot[data-shared="${state}"]`);
      });
    };
    try {
      const first = await open(graph("../robots/newbie"));
      await robotDetails(first.session, "not_shared");
      assert.equal(await count(first.session, "#robot-from-shared:disabled"), 1);
      const asked: string[] = [];
      first.session.confirmFiles = async (q) => (asked.push(q.message), true);
      await clickWhenThere(first.session, "#robot-to-shared");
      await until(
        "the same once shared",
        () => count(first.session, '#details-shared-robot[data-shared="same"]'),
        (n) => n === 1,
      );
      assert.deepEqual(asked, ["Copy this project's newbie (1 file) into the shared robots?"]);
      assert.ok(fs.existsSync(path.join(shared, ".git")));

      fs.renameSync(own, path.join(assets, "away")); // out of robots/: the project has none of that name
      const second = await open(graph(shared));
      await robotDetails(second.session, "shared");
      assert.equal(await count(second.session, "#robot-to-shared"), 0);
      asked.length = 0;
      second.session.confirmFiles = async (q) => (asked.push(q.message), true);
      await clickWhenThere(second.session, "#robot-from-shared");
      await until("the project's own", () => fs.existsSync(path.join(own, "robot.yaml")));
      assert.deepEqual(asked, ["Copy the shared newbie (1 file) into this project?"]);
      assert.ok(!fs.existsSync(path.join(own, ".git")));
    } finally {
      fs.writeFileSync(setupScript, setup);
    }
  });

  // The robot's hardware mapped on the canvas, not in the text: a field whose name the robot
  // has not, fixed by its problem's button with the entry near it; in the block's details each field's choices, the
  // entries that fit it with the value each gives; another entry, and the field's own name again
  test("the robot's hardware mapped: the problem's fix, the details' choices, and a field's own name again", async () => {
    const robots = path.join(root, "robots_map");
    fs.mkdirSync(path.join(robots, "rover"), { recursive: true });
    fs.writeFileSync(
      path.join(robots, "rover", "robot.yaml"),
      ROBOT +
        `hardware:
  wheel_radius: { value: 60, unit: mm }
  tracks:       { value: 0.34, unit: m }
  max_wheel:    { value: 30, unit: rad/s }
`,
    );
    const { uri, session } = await open(`version: 1
ros_distro: humble
robots:
  rover: { kind: rover, path: ../robots_map/rover }
boxes:
  ctl:
    blocks:
      go: { algorithm: GoAhead }
edges:
  - robot://rover/hardware -> go.hw
`);
    const doc = () => vscode.workspace.textDocuments.find((d) => d.uri.toString() === uri.toString())!.getText();
    // The robot calls track tracks: fw check says so, and its problem offers that entry
    await clickWhenThere(session, "#problems-button");
    const fix = '[data-problem-fix="go.track"]';
    await until(
      "the fix on its problem",
      () => session.probe({ action: "text", selector: fix }),
      (t) => t === "Map track to tracks",
    );
    await session.probe({ action: "click", selector: fix });
    await until("hardware: in the file", doc, (t) =>
      t.includes("go: { algorithm: GoAhead, hardware: { track: tracks } }"),
    );
    await until(
      "the problem fixed",
      () => count(session, fix),
      (n) => n === 0,
    );
    await session.probe({ action: "click", selector: "#problems-button" }); // the list closed
    // The details: each field and the entries that fit it, with the value each gives in the field's unit
    await session.probe({ action: "click", selector: '.react-flow__node[data-id="go"] .block-name' });
    await openDetails(session);
    const choice = (f: string) => `#details-hardware select[data-hardware-select="hw.${f}"]`;
    await until(
      "the fields' choices",
      () => count(session, `${choice("track")}, ${choice("wheel_radius")}`),
      (n) => n === 2,
    );
    assert.deepEqual(await session.probe({ action: "texts", selector: `${choice("track")} option` }), [
      "tracks = 0.34 m",
      "wheel_radius = 0.06 m (60 mm)",
    ]);
    assert.equal(
      await session.probe({ action: "text", selector: `${choice("track")} option:checked` }),
      "tracks = 0.34 m",
    );
    assert.equal(
      await session.probe({ action: "text", selector: `${choice("wheel_radius")} option:checked` }),
      "wheel_radius = 0.06 m (60 mm)",
    );
    // Another entry for a field, then its own name again: in hardware:, then out of it
    await session.probe({ action: "select", selector: choice("wheel_radius"), value: "tracks" });
    await until("mapped", doc, (t) =>
      t.includes("go: { algorithm: GoAhead, hardware: { track: tracks, wheel_radius: tracks } }"),
    );
    await until(
      "chosen",
      () => session.probe({ action: "text", selector: `${choice("wheel_radius")} option:checked` }),
      (t) => t === "tracks = 0.34 m",
    );
    await session.probe({ action: "select", selector: choice("wheel_radius"), value: "wheel_radius" });
    await until("its own name again", doc, (t) =>
      t.includes("go: { algorithm: GoAhead, hardware: { track: tracks } }"),
    );
  });

  // A FW_HARDWARE input in a group: only the robot's hardware feeds it and a group's tab has no robot
  // node, so it is on the group's node (under Real too), and the line from the robot's hardware port goes to it there
  test("a group's FW_HARDWARE input: on the group's node, a line to it from the robot's hardware, one from a block refused", async () => {
    const robots = path.join(root, "robots_group");
    fs.mkdirSync(path.join(robots, "rover"), { recursive: true });
    fs.writeFileSync(
      path.join(robots, "rover", "robot.yaml"),
      ROBOT +
        `hardware:
  wheel_radius: { value: 60, unit: mm }
  track:        { value: 0.34, unit: m }
`,
    );
    const { uri, session } = await open(`version: 1
ros_distro: humble
robots:
  rover: { kind: rover, path: ../robots_group/rover }
boxes:
  ctl:
    blocks:
      act:    { algorithm: JsCmd }
      wheels: { device: WheelJs }
      go:     { algorithm: GoAhead }
edges:
  - act.out -> wheels.cmd
groups:
  loop: { period: 10ms, blocks: [wheels, go] }
`);
    const doc = () => vscode.workspace.textDocuments.find((d) => d.uri.toString() === uri.toString())!.getText();
    const pin = '.react-flow__node[data-id="loop:loop"] [data-port="go.hw"] .react-flow__handle';
    const hardware = '[data-hardware="rover"] .react-flow__handle';
    await until(
      "the robot's hardware",
      () => count(session, "[data-hardware-entry]"),
      (n) => n === 2,
    );
    await until(
      "its pin on the group's node",
      () => count(session, pin),
      (n) => n === 1,
    );
    await clickWhenThere(session, ".react-flow__controls-fitview"); // the robot's rows came after the first fit
    await until(
      "both ends in view",
      async () =>
        (await session.probe({ action: "onCanvas", selector: pin })) &&
        session.probe({ action: "onCanvas", selector: hardware }),
      (v) => v === true,
    );
    // From a block's output: not drawn, and why, of the group's block
    const before = doc();
    await session.probe({ action: "drag", from: '[data-port="act.out"] .react-flow__handle', to: pin });
    const hint = await until(
      "why not",
      () => session.probe({ action: "text", selector: ".wire-hint" }),
      (t) => typeof t === "string" && t.length > 0,
    );
    assert.match(String(hint), /^go\.hw is hardware \(FW_HARDWARE RoverGeometry\): it takes only the robot's hardware/);
    assert.equal(doc(), before);
    // From the robot's hardware port: the line, to the group's block
    await session.probe({ action: "drag", from: hardware, to: pin });
    await until("the line in the file", doc, (t) => t.includes("robot://rover/hardware -> go.hw"));
  });

  // The example as it is (ekf_nav's nav_live, its robot:// lines and all, no layout file): the title bar's Real | Sim,
  // the robot node, and New block's block from the world. Its robot under a robots root of the test's own.
  // The robot node's New struct… and New block's hardware open Type Editor with robot.yaml entries
  // (including numeric lists!), plus Graph/Tree New block, Create this block's source file, and Write a TypeAdapter…
  test("a FW_HARDWARE struct from the robot's entries: the robot node's New struct…, and New block's kind hardware", async () => {
    const robots = path.join(root, "robots_new_hw");
    fs.mkdirSync(path.join(robots, "rover"), { recursive: true });
    fs.writeFileSync(
      path.join(robots, "rover", "robot.yaml"),
      ROBOT +
        `hardware:
  wheel_radius: { value: 60, unit: mm, doc: "to the tread" }
  track:        { value: 0.34, unit: m }
  has_brake:    { value: true }
  gears:        { value: [1, 3.5], unit: "1" }
`,
    );
    const xml = path.join(root, "package.xml");
    const xmlBefore = fs.readFileSync(xml, "utf8");
    fs.writeFileSync(xml, "<package><name>hw_pkg</name></package>\n");
    const chassis = path.join(root, "params", "chassis.hpp"),
      bare = path.join(root, "params", "bare_hw.hpp");
    try {
      const { session, api } = await open(`version: 1
ros_distro: humble
robots:
  rover: { kind: rover, path: ../robots_new_hw/rover }
boxes:
  ctl:
    blocks:
      go: { algorithm: GoAhead }
`);
      await until(
        "the robot's hardware",
        () => count(session, "[data-hardware-entry]"),
        (n) => n === 4,
      );
      const opened: string[] = [],
        told: string[] = [];
      session.openFile = async (f) => {
        opened.push(f);
        return undefined as never;
      };
      session.tell = (m) => void told.push(m);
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

      // 1) Robot node #new-hardware -> opens Type Editor preloaded with robot.yaml entries (incl. numeric list gears!)
      const prev1 = api.specEditor!.lastSession;
      await clickWhenThere(session, "#new-hardware");
      const sp1 = (await until(
        "hardware Type Editor opened",
        () => api.specEditor!.lastSession,
        (s) => s !== null && s !== prev1,
      ))!;
      try {
        await until("type editor ready", () => sp1.isReady);
        await until(
          "robot hardware chips rendered",
          () => sp1.probe({ action: "count", selector: '[data-testid="robot-hw-gears"]' }),
          (n) => n === 1,
        );
        await sp1.probe({ action: "input", selector: '[data-testid="name-input"]', value: "Chassis" });
        // The example field gives way to robot.yaml's, whose wheel_radius is in mm
        await sp1.probe({ action: "click", selector: '[data-testid="robot-hw-wheel_radius"]' });
        await until(
          "robot.yaml's wheel_radius alone",
          async () => ({
            rows: await sp1.probe({ action: "count", selector: '[data-testid^="row-fields-"]' }),
            unit: String(
              await sp1.probe({ action: "text", selector: '[data-testid="cell-fields-0-unit"] .se-combo-trigger' }),
            ),
          }),
          (s) => s.rows === 1 && s.unit.startsWith("mm"),
        );
        await sp1.probe({ action: "click", selector: '[data-testid="robot-hw-has_brake"]' });
        await sp1.probe({ action: "click", selector: '[data-testid="robot-hw-gears"]' });
        await waitCreateReady(sp1, "std::vector<double> gears");
        await sp1.probe({ action: "click", selector: '[data-testid="btn-create"]' });
        await until(
          "the file opens",
          () => opened.length,
          (n) => n === 1,
        );
        assert.equal(fs.realpathSync(opened[0]!), fs.realpathSync(chassis));
        assert.match(
          fs.readFileSync(chassis, "utf8"),
          /double wheel_radius = 0;.*bool has_brake = false;.*std::vector<double> gears;[^]*FW_HARDWARE\(hw_pkg::Chassis/s,
        );
        await until(
          "told",
          () => told.length,
          (n) => n === 1,
        );
        assert.match(told[0]!, /hw_pkg::Chassis is written: .*an input of it takes robot:\/\/rover\/hardware/);
        assert.equal(sp1.cspViolations.length, 0);
      } finally {
        sp1.panel.dispose();
      }

      // 2) New block's kind hardware -> opens Type Editor and creates BareHw; duplicate Chassis is refused by check
      const prev2 = api.specEditor!.lastSession;
      session.pickKind = async () => "hardware";
      await clickWhenThere(session, "#new-block");
      const sp2 = (await until(
        "hardware Type Editor opened from New block",
        () => api.specEditor!.lastSession,
        (s) => s !== null && s !== prev2,
      ))!;
      try {
        await until("type editor ready", () => sp2.isReady);
        await until(
          "name input ready",
          () => sp2.probe({ action: "count", selector: '[data-testid="name-input"]' }),
          (n) => n === 1,
        );
        await sp2.probe({ action: "input", selector: '[data-testid="name-input"]', value: "BareHw" });
        await sp2.probe({
          action: "click",
          selector: '[data-testid="row-fields-0"] td.se-table-act button:last-child',
        });
        await waitCreateReady(sp2, "FW_HARDWARE(hw_pkg::BareHw)");
        await sp2.probe({ action: "click", selector: '[data-testid="btn-create"]' });
        await until(
          "the file opens",
          () => opened.length,
          (n) => n === 2,
        );
        assert.match(fs.readFileSync(bare, "utf8"), /FW_HARDWARE\(hw_pkg::BareHw\)/);

        // Duplicate name shows live error and disables Create
        await sp2.probe({ action: "input", selector: '[data-testid="name-input"]', value: "Chassis" });
        await sp2.probe({ action: "click", selector: '[data-testid="tab-problems"]' });
        await until(
          "duplicate Chassis refused",
          async () => ({
            text: await sp2.probe({ action: "text", selector: '[data-testid="problems-list"]' }),
            disabled: await sp2.probe({ action: "disabled", selector: '[data-testid="btn-create"]' }),
          }),
          (s) => /there is a hw_pkg::Chassis already/.test(String(s.text)) && s.disabled === true,
        );
      } finally {
        sp2.panel.dispose();
      }
    } finally {
      fs.writeFileSync(xml, xmlBefore);
      fs.rmSync(chassis, { force: true });
      fs.rmSync(bare, { force: true });
    }
  });

  // The other ways into the block and type editors, with the real fw:
  // Graph New block (algorithm), Tree New block (bt_condition), Create this block's source file (device: true prefill),
  // and canvas Write a TypeAdapter….
  test("BE15 entry points in real VS Code: Graph/Tree New block, Create source file with device prefill, and Write a TypeAdapter", async () => {
    const xml = path.join(root, "package.xml");
    const xmlBefore = fs.readFileSync(xml, "utf8");
    fs.writeFileSync(xml, "<package><name>be15_pkg</name></package>\n");
    const cmake = path.join(root, "CMakeLists.txt");
    const hadCmake = fs.existsSync(cmake);
    if (!hadCmake) fs.writeFileSync(cmake, "cmake_minimum_required(VERSION 3.16)\nproject(be15_pkg)\n");
    const customHdr = path.join(root, "types", "my_custom.hpp");
    fs.mkdirSync(path.dirname(customHdr), { recursive: true });
    fs.writeFileSync(
      customHdr,
      '#pragma once\n#include "fw/fw.hpp"\nnamespace be15_pkg { struct MyCustom { double x = 0; }; }\nFW_REGISTER_TYPE(be15_pkg::MyCustom, "be15_pkg/MyCustom")\n',
    );
    const createdDirs = [
      path.join(root, "algorithms", "E2eAlg"),
      path.join(root, "algorithms", "E2eWired"),
      path.join(root, "algorithms", "E2eLeaf"),
      customHdr,
      path.join(root, "types", "my_custom_ros.hpp"),
    ];
    try {
      const { uri, session, api } = await open(`version: 1
ros_distro: humble
boxes:
  ctl:
    blocks:
      act:    { algorithm: E2eWired }
      wheels: { device: WheelJs }
      t:      { driver: ticker }
edges:
  - t.tick -> act.cmd
  - act.out -> wheels.cmd
`);
      session.confirmBuild = async () => undefined;
      session.tell = () => {};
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

      // 1) Graph #new-block -> algorithm opens Symbol Editor and writes E2eAlg
      const prev1 = api.specEditor!.lastSession;
      session.pickKind = async () => "algorithm";
      await clickWhenThere(session, "#new-block");
      const sp1 = (await until(
        "graph New block Symbol Editor",
        () => api.specEditor!.lastSession,
        (s) => s !== null && s !== prev1,
      ))!;
      try {
        await until("sp1 ready", () => sp1.isReady);
        await sp1.probe({ action: "input", selector: '[data-testid="name-input"]', value: "E2eAlg" });
        await sp1.probe({ action: "click", selector: '[data-testid="add-input"]' });
        await waitCreateReady(sp1, "FW_REGISTER_ALGORITHM(E2eAlg");
        await sp1.probe({ action: "click", selector: '[data-testid="btn-create"]' });
        await until("E2eAlg written", () => fs.existsSync(path.join(root, "algorithms", "E2eAlg", "E2eAlg.cpp")));
        assert.equal(sp1.cspViolations.length, 0);
      } finally {
        sp1.panel.dispose();
      }

      // 2) Create this block's source file (fw.scaffoldBlock) prefills wired cmd & device: true out -> SAFE_STOP!
      await vscode.commands.executeCommand("vscode.openWith", uri, "fw.graph");
      await until("graph active", () => session.hasActivePanel);
      await until(
        "missing E2eWired marked",
        () => count(session, ".block-missing"),
        (n) => n >= 1,
      );
      const prev2 = api.specEditor!.lastSession;
      await vscode.commands.executeCommand("fw.scaffoldBlock", { node: "act" });
      const sp2 = (await until(
        "scaffoldBlock Symbol Editor",
        () => api.specEditor!.lastSession,
        (s) => s !== null && s !== prev2,
      ))!;
      try {
        await until("sp2 ready", () => sp2.isReady);
        await waitCreateReady(sp2, "SAFE_STOP");
        assert.equal(await sp2.probe({ action: "count", selector: '[data-testid="actuator-badge"]' }), 1);
        await sp2.probe({ action: "click", selector: '[data-testid="btn-create"]' });
        await until("E2eWired written", () => fs.existsSync(path.join(root, "algorithms", "E2eWired", "E2eWired.cpp")));
        assert.match(
          fs.readFileSync(path.join(root, "algorithms", "E2eWired", "E2eWired.cpp"), "utf8"),
          /FW_REGISTER_ALGORITHM_CLASS\(E2eWired[\s\S]*SAFE_STOP/,
        );
      } finally {
        sp2.panel.dispose();
      }

      // 3) Tree #new-block -> bt_condition opens Symbol Editor on bt_condition and writes E2eLeaf
      const treePath = path.join(root, "graphs", "trees", "be15_e2e.tree.yaml");
      fs.mkdirSync(path.dirname(treePath), { recursive: true });
      fs.writeFileSync(treePath, BT_TREE);
      await vscode.commands.executeCommand("vscode.openWith", vscode.Uri.file(treePath), "fw.tree");
      const ts = (await until("tree session", () => api.trees!.session(vscode.Uri.file(treePath))))!;
      ts.confirmBuild = async () => undefined;
      ts.tell = () => {};
      const prev3 = api.specEditor!.lastSession;
      ts.pickLeafKind = async () => "bt_condition";
      await clickWhenThere(ts, "#new-block");
      const sp3 = (await until(
        "tree New block Symbol Editor",
        () => api.specEditor!.lastSession,
        (s) => s !== null && s !== prev3,
      ))!;
      try {
        await until("sp3 ready", () => sp3.isReady);
        await sp3.probe({ action: "input", selector: '[data-testid="name-input"]', value: "E2eLeaf" });
        await waitCreateReady(sp3, "FW_REGISTER_BT_CONDITION(E2eLeaf");
        await sp3.probe({ action: "click", selector: '[data-testid="btn-create"]' });
        await until("E2eLeaf written", () => fs.existsSync(path.join(root, "algorithms", "E2eLeaf", "E2eLeaf.cpp")));
      } finally {
        sp3.panel.dispose();
      }

      // 4) Canvas Write a TypeAdapter… (kept working in 2a until 2b.3 moves it to fw spec apply)
      await session.writeAdapter("be15_pkg/MyCustom", "std_msgs/msg/Float64");
      assert.ok(fs.existsSync(path.join(root, "types", "my_custom_ros.hpp")), "TypeAdapter header written");
      assert.match(fs.readFileSync(customHdr, "utf8"), /my_custom_ros\.hpp/);
    } finally {
      fs.writeFileSync(xml, xmlBefore);
      if (!hadCmake) fs.rmSync(cmake, { force: true });
      for (const p of createdDirs) fs.rmSync(p, { recursive: true, force: true });
    }
  });

  test("ekf_nav's nav_live: Real | Sim, the robot node, and New block from the world", async () => {
    const ext = vscode.extensions.all.find((e) => e.packageJSON.name === "fw-graph-editor")!;
    const example = path.resolve(ext.extensionPath, "..", "tests", "fixtures", "ekf_nav");
    const project = path.join(root, "ekf_nav_example");
    fs.rmSync(project, { recursive: true, force: true });
    fs.cpSync(example, project, { recursive: true, filter: (src) => !/[\\/](build|install|log)$/.test(src) });
    fs.rmSync(path.join(project, "graphs", "nav_live.graph.layout.json"), { force: true });
    const robots = path.join(root, "robots_ekf");
    fs.mkdirSync(path.join(robots, "rover"), { recursive: true });
    fs.copyFileSync(
      path.resolve(ext.extensionPath, "..", "tests", "fixtures", "sim", "rover", "robot.yaml"),
      path.join(robots, "rover", "robot.yaml"),
    );
    const file = path.join(project, "graphs", "nav_live.graph.yaml");
    const text = fs.readFileSync(file, "utf8");
    assert.ok(
      text.includes("path: /robots/rover") && /robot:\/\/rover\/hardware/.test(text),
      "the example as this test knows it",
    );
    const uri = vscode.Uri.file(file);
    await vscode.commands.executeCommand("vscode.openWith", uri, "fw.graph");
    const api = (await ext.activate()) as GraphEditor;
    const session = (await until("the session", () => api.session(uri)))!;

    // As it is, where /robots is not mounted: the robot node says so, with Update .devcontainer…, and a warning once
    if (!fs.existsSync("/robots")) {
      await until(
        "not mounted on the robot node",
        () => count(session, "#robots-unmounted"),
        (n) => n === 1,
      );
      assert.match(String(await session.probe({ action: "text", selector: '[data-hardware="rover"]' })), /not mounted/);
      assert.equal(session.unmountedWarned, true);
      let migrated = "";
      session.confirmBuild = async (message: string) => {
        migrated = message;
        return undefined;
      };
      await clickWhenThere(session, "#migrate-robots-root");
      await until(
        "Update .devcontainer… runs fw robots migrate",
        () => migrated,
        (m) => /fw robots migrate/.test(m),
      );
    }
    // Mounted: here, a robots root of the test's own
    const edit = new vscode.WorkspaceEdit();
    const live = vscode.workspace.textDocuments.find((d) => d.uri.toString() === uri.toString())!;
    const at = live.getText().indexOf("path: /robots/rover");
    edit.replace(
      uri,
      new vscode.Range(live.positionAt(at), live.positionAt(at + "path: /robots/rover".length)),
      `path: ${path.join(robots, "rover")}`,
    );
    await vscode.workspace.applyEdit(edit);
    await live.save();
    await until(
      "no longer not mounted",
      () => count(session, "#robots-unmounted"),
      (n) => n === 0,
    );

    // It parsed, with its robot: Real | Sim beside Run, on Real
    await until(
      "Real | Sim beside Run",
      () => count(session, "#target-switch-real.target-on"),
      (n) => n === 1,
    );
    await until(
      "its blocks",
      () => count(session, '.react-flow__node[data-id="ekf"]'),
      (n) => n === 1,
    );
    // The robot node under the real target, its hardware as fw check read the robot.yaml
    await until(
      "the robot node",
      () => count(session, ".world"),
      (n) => n === 1,
    );
    await until(
      "the robot's hardware",
      () => count(session, "[data-hardware-entry]"),
      (n) => n === 3,
    );
    // New block: a block from the world is one of the kinds
    let kinds: string[] | null = null;
    session.pickKind = async (more: string[] = []) => {
      kinds = more;
      return undefined;
    };
    await clickWhenThere(session, "#new-block");
    await until(
      "the kinds offered",
      () => kinds,
      (k) => k !== null,
    );
    assert.deepEqual(kinds, ["from the world (sim only)"]);
    // Sim: the world's resources on the robot node
    await vscode.commands.executeCommand("fw.targetSim");
    await until(
      "the world's resources",
      () => count(session, ".world .world-row"),
      (n) => n > 0,
    );
    await vscode.commands.executeCommand("fw.targetReal");
  });

  // Edit an existing built block and rebuild it with colcon, rename a port across files
  // (.cpp + *.graph.yaml + *.graph.layout.json) + rebuild + fw check, a listed edit's todo jump and the
  // body it keeps, and a refused structural change.
  test("modify an existing built block, rebuild, rename a port across files, a listed edit and a refused one", async () => {
    const tmpBase = fs.mkdtempSync(path.join(os.tmpdir(), "fw-e2e-2b6-"));
    const fwPrefix = path.join(tmpBase, "fw_install");
    const proj = path.join(tmpBase, "e2e_edit_pkg");
    const fwCfg = vscode.workspace.getConfiguration("fw");
    const prevSetupInspected = fwCfg.inspect<string>("setupScript");
    const prevSetupGlobal = prevSetupInspected?.globalValue;

    try {
      // Install fw from FW_BIN_DIR so colcon build finds fw::fw and FwBlocks.cmake cleanly
      execFileSync(
        "cmake",
        ["--install", process.env.FW_BIN_DIR!, "--component", "Unspecified", "--prefix", fwPrefix],
        {
          stdio: "pipe",
        },
      );

      fs.mkdirSync(path.join(proj, "drivers", "Src"), { recursive: true });
      fs.mkdirSync(path.join(proj, "algorithms", "Filter"), { recursive: true });
      fs.mkdirSync(path.join(proj, "graphs"), { recursive: true });

      fs.writeFileSync(
        path.join(proj, "package.xml"),
        [
          '<?xml version="1.0"?>',
          '<package format="3">',
          "  <name>e2e_edit_pkg</name>",
          "  <version>0.1.0</version>",
          "  <description>2b.6 e2e package</description>",
          '  <maintainer email="dev@example.com">dev</maintainer>',
          "  <license>MIT</license>",
          "  <buildtool_depend>ament_cmake</buildtool_depend>",
          "  <export><build_type>ament_cmake</build_type></export>",
          "</package>",
          "",
        ].join("\n"),
        "utf8",
      );
      fs.writeFileSync(
        path.join(proj, "CMakeLists.txt"),
        [
          "cmake_minimum_required(VERSION 3.16)",
          "project(e2e_edit_pkg LANGUAGES CXX)",
          "set(CMAKE_CXX_STANDARD 17)",
          "set(CMAKE_CXX_STANDARD_REQUIRED ON)",
          "find_package(ament_cmake REQUIRED)",
          "find_package(fw REQUIRED)",
          "fw_add_blocks()",
          "ament_package()",
          "",
        ].join("\n"),
        "utf8",
      );
      fs.writeFileSync(
        path.join(proj, "drivers", "Src", "Src.cpp"),
        [
          '#include "fw/fw.hpp"',
          "namespace {",
          "void Src(fw::DriverContext& ctx) {",
          "    (void)ctx;",
          "}",
          "}  // namespace",
          'FW_REGISTER_DRIVER(Src, OUTPUTS(("tick", double)));',
          "",
        ].join("\n"),
        "utf8",
      );
      const filterPath = path.join(proj, "algorithms", "Filter", "Filter.cpp");
      fs.writeFileSync(
        filterPath,
        [
          '#include "fw/fw.hpp"',
          "namespace {",
          "class Filter {",
          "public:",
          "    void on_raw(const double& r, const double& b, double& clean) {",
          "        // 保留既有演算法本體與中文註解",
          "        clean = r + b;",
          "    }",
          "};",
          "}  // namespace",
          "FW_REGISTER_ALGORITHM_CLASS(",
          "    Filter,",
          '    INPUTS(("bias", double, latest)),',
          '    OUTPUTS(("clean", double)),',
          '    ON(("raw", double, trigger), &Filter::on_raw, USES("bias"), EMITS("clean"))',
          ");",
          "",
        ].join("\n"),
        "utf8",
      );
      const graphPath = path.join(proj, "graphs", "main.graph.yaml");
      fs.writeFileSync(
        graphPath,
        [
          "version: 1",
          "ros_distro: humble",
          "boxes:",
          "  main:",
          "    blocks:",
          "      src: { driver: Src }",
          "      filt: { algorithm: Filter, queue: { raw: { depth: 8 } } }",
          "edges:",
          "  - src.tick -> filt.raw",
          "",
        ].join("\n"),
        "utf8",
      );
      const layoutPath = path.join(proj, "graphs", "main.graph.layout.json");
      fs.writeFileSync(
        layoutPath,
        JSON.stringify(
          {
            version: 1,
            nodes: { src: { x: 0, y: 0 }, filt: { x: 320, y: 0 } },
            edges: {
              "src.tick -> filt.raw": [
                [120, 40],
                [260, 40],
              ],
            },
          },
          null,
          2,
        ) + "\n",
        "utf8",
      );

      // Initial real colcon build so e2e_edit_pkg has real .so, fw_manifest.json, and install/setup.bash
      execFileSync(
        "bash",
        [
          "-c",
          'set -eo pipefail; source /opt/ros/humble/setup.bash; source "$1/setup.bash"; cd "$2"; colcon build --base-paths . --cmake-args -GNinja',
          "_",
          fwPrefix,
          proj,
        ],
        { stdio: "pipe" },
      );

      const projSetup = path.join(proj, "install", "setup.bash");
      const runFwCheck = () =>
        execFileSync(
          "bash",
          [
            "-c",
            'set -eo pipefail; source /opt/ros/humble/setup.bash; source "$1"; fw check "$2"',
            "_",
            projSetup,
            graphPath,
          ],
          { encoding: "utf8", stdio: "pipe" },
        );
      runFwCheck();

      await fwCfg.update("setupScript", projSetup, vscode.ConfigurationTarget.Global);

      // Open main.graph.yaml in real Graph Editor and confirm built ports appear
      const graphUri = vscode.Uri.file(graphPath);
      await vscode.commands.executeCommand("vscode.openWith", graphUri, "fw.graph");
      const ext = vscode.extensions.all.find((e) => e.packageJSON.name === "fw-graph-editor")!;
      const api = (await ext.activate()) as GraphEditor;
      const gSession = (await until("graph session", () => api.session(graphUri)))!;
      await until(
        "built filt.raw pin rendered on graph canvas",
        () => count(gSession, '[data-port="filt.raw"]'),
        (n) => n === 1,
      );

      // Open existing built block via canvas `Edit block…` (fw.editBlock)
      const prevSp = api.specEditor!.lastSession;
      await vscode.commands.executeCommand("fw.editBlock", { node: "filt" });
      const sp = (await until(
        "Symbol Editor opened in edit mode",
        () => api.specEditor!.lastSession,
        (s) => s !== null && s !== prevSp,
      ))!;
      try {
        await until("edit session ready", () => sp.isReady);
        assert.equal(await sp.probe({ action: "attr", selector: ".se-root", name: "data-editmode" }), "true");
        assert.equal(await sp.probe({ action: "attr", selector: ".se-root", name: "data-readonly" }), "false");
        assert.equal(await sp.probe({ action: "text", selector: '[data-testid="name-text"]' }), "Filter");

        // 1) Modify existing built block (add latest input `scale`, bind in Handler Matrix) and run real `Apply & Build` (colcon build)
        await sp.probe({ action: "click", selector: '[data-testid="add-input"]' });
        await until(
          "new input prop controls ready",
          () => sp.probe({ action: "count", selector: '[data-testid="prop-input-role"]' }),
          (n) => Number(n) === 1,
        );
        await sp.probe({ action: "select", selector: '[data-testid="prop-input-role"]', value: "latest" });
        await sp.probe({ action: "input", selector: '[data-testid="prop-input-name"]', value: "scale" });
        await until(
          "Handler Matrix cell for on_raw uses scale ready",
          () => sp.probe({ action: "count", selector: '[data-testid="cell-on_raw-scale-uses"]' }),
          (n) => Number(n) === 1,
        );
        await sp.probe({ action: "click", selector: '[data-testid="cell-on_raw-scale-uses"]' });
        await until(
          "Apply & Build enabled for adding scale",
          () => sp.probe({ action: "disabled", selector: '[data-testid="btn-apply-build"]' }),
          (d) => d === false,
        );
        await sp.probe({ action: "click", selector: '[data-testid="btn-apply-build"]' });
        await until(
          "applied banner shown after adding scale",
          () => sp.probe({ action: "count", selector: '[data-testid="applied-banner"]' }),
          (n) => Number(n) === 1,
        );
        const afterAdd = fs.readFileSync(filterPath, "utf8");
        assert.ok(
          afterAdd.includes('("scale", double, latest)') && afterAdd.includes('USES("bias", "scale")'),
          `expected scale added & used:\n${afterAdd}`,
        );
        assert.ok(afterAdd.includes("const double& scale"), `expected the handler's signature updated:\n${afterAdd}`);
        assert.ok(
          afterAdd.includes("// 保留既有演算法本體與中文註解") && afterAdd.includes("clean = r + b;"),
          `body preserved:\n${afterAdd}`,
        );

        // Real colcon rebuild updates manifest and live graph canvas shows the new `filt.scale` port!
        await until(
          "rebuilt manifest exposes filt.scale on graph canvas",
          () => count(gSession, '[data-port="filt.scale"]'),
          (n) => n === 1,
          90_000,
        );
        runFwCheck();

        // 2) Cross-file port rename (`raw` -> `sample`) updating .cpp, *.graph.yaml, and *.graph.layout.json + rebuild
        await sp.probe({ action: "click", selector: '[data-testid="pin-in-2"]' });
        await until(
          "raw input selected",
          () => sp.probe({ action: "value", selector: '[data-testid="prop-input-name"]' }),
          (v) => v === "raw",
        );
        await sp.probe({ action: "input", selector: '[data-testid="prop-input-name"]', value: "sample" });
        await sp.probe({ action: "click", selector: '[data-testid="tab-diff"]' });
        await until(
          "Diff previews cross-file rename across .cpp, .graph.yaml, and .graph.layout.json",
          async () => ({
            strip: String((await sp.probe({ action: "text", selector: '[data-testid="rename-strip"]' })) ?? ""),
            pane: String((await sp.probe({ action: "text", selector: '[data-testid="diff-pane"]' })) ?? ""),
            disabled: await sp.probe({ action: "disabled", selector: '[data-testid="btn-apply-build"]' }),
          }),
          (s) =>
            s.strip.includes("raw") &&
            s.strip.includes("sample") &&
            s.pane.includes("Filter.cpp") &&
            s.pane.includes("graphs/main.graph.yaml") &&
            s.pane.includes("graphs/main.graph.layout.json") &&
            s.disabled === false,
        );
        await sp.probe({ action: "click", selector: '[data-testid="btn-apply-build"]' });
        await until(
          "rebuilt manifest replaces filt.raw with filt.sample on graph canvas",
          async () => ({
            raw: await count(gSession, '[data-port="filt.raw"]'),
            sample: await count(gSession, '[data-port="filt.sample"]'),
          }),
          (s) => s.raw === 0 && s.sample === 1,
          90_000,
        );
        const afterRenameCpp = fs.readFileSync(filterPath, "utf8");
        const afterRenameGraph = fs.readFileSync(graphPath, "utf8");
        const afterRenameLayout = JSON.parse(fs.readFileSync(layoutPath, "utf8")) as { edges: Record<string, unknown> };
        assert.ok(afterRenameCpp.includes('ON(("sample", double, trigger), &Filter::on_raw'), afterRenameCpp);
        assert.ok(
          afterRenameCpp.includes("const double& r") && afterRenameCpp.includes("// 保留既有演算法本體與中文註解"),
          afterRenameCpp,
        );
        assert.ok(
          afterRenameGraph.includes("src.tick -> filt.sample") &&
            afterRenameGraph.includes("queue: { sample: { depth: 8 } }"),
          afterRenameGraph,
        );
        assert.ok(
          "src.tick -> filt.sample" in afterRenameLayout.edges && !("src.tick -> filt.raw" in afterRenameLayout.edges),
          JSON.stringify(afterRenameLayout.edges),
        );
        runFwCheck();

        // 3) `listed` edit (remove `bias` input): banner + todo jump + body preserved on Apply
        await sp.probe({ action: "click", selector: '[data-testid="remove-input-0"]' });
        await until(
          "listed banner and Apply ready",
          async () => ({
            listed: Number(await sp.probe({ action: "count", selector: '[data-testid="level-listed-banner"]' })),
            todo: Number(await sp.probe({ action: "count", selector: '[data-testid="todo-jump-0"]' })),
            disabled: await sp.probe({ action: "disabled", selector: '[data-testid="btn-apply"]' }),
          }),
          (s) => s.listed === 1 && s.todo === 1 && s.disabled === false,
        );
        let jumpedFile = "";
        let jumpedLine = 0;
        sp.openFile = async (f, line) => {
          jumpedFile = f;
          jumpedLine = line ?? 0;
        };
        await sp.probe({ action: "click", selector: '[data-testid="todo-jump-0"]' });
        await until("todo jump navigated to Filter.cpp", () => jumpedFile.endsWith("Filter.cpp") && jumpedLine >= 1);

        await sp.probe({ action: "click", selector: '[data-testid="btn-apply"]' });
        await until(
          "bias removed from Filter.cpp while method body preserved",
          () => !fs.readFileSync(filterPath, "utf8").includes('"bias"'),
        );
        const afterRemove = fs.readFileSync(filterPath, "utf8");
        assert.ok(
          afterRemove.includes("// 保留既有演算法本體與中文註解") && afterRemove.includes("clean = r + b;"),
          `an edit must never delete method body:\n${afterRemove}`,
        );

        // 4) `refused` edit (without its trigger nothing starts it): red banner, Apply disabled, file untouched
        const beforeRefused = fs.readFileSync(filterPath, "utf8");
        await until(
          "the edit is over: scale and sample are left",
          () =>
            sp.probe({ action: "texts", selector: '[data-testid^="pin-in-"] .se-pin-name-line > span:not([class])' }),
          (t) => /^scale,sample$/.test(String(t)),
        );
        await sp.probe({ action: "click", selector: '[data-testid="remove-input-1"]' });
        await until(
          "refused banner shown",
          () => sp.probe({ action: "count", selector: '[data-testid="level-refused-banner"]' }),
          (n) => Number(n) === 1,
        );
        assert.equal(await sp.probe({ action: "disabled", selector: '[data-testid="btn-apply"]' }), true);
        assert.equal(await sp.probe({ action: "disabled", selector: '[data-testid="btn-apply-build"]' }), true);
        assert.equal(fs.readFileSync(filterPath, "utf8"), beforeRefused);
        assert.equal(sp.cspViolations.length, 0);
      } finally {
        sp.panel.dispose();
      }
    } finally {
      await fwCfg.update("setupScript", prevSetupGlobal, vscode.ConfigurationTarget.Global);
      await vscode.commands.executeCommand("workbench.action.closeAllEditors");
      fs.rmSync(tmpBase, { recursive: true, force: true });
    }
  });
});
