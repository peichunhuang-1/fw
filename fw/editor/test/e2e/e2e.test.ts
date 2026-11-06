import assert from "node:assert/strict";
import { execFileSync, spawn } from "node:child_process";
import * as fs from "node:fs";
import * as path from "node:path";
import * as vscode from "vscode";
import type { GraphEditor, GraphSession } from "../../src/graph_editor";

const root = vscode.workspace.workspaceFolders![0].uri.fsPath;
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
let counter = 0;

async function until<T>(what: string, get: () => T | Promise<T>, ok: (v: T) => boolean = Boolean, ms = 60_000): Promise<T> {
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
  const ext = vscode.extensions.all.find((e) => e.packageJSON.name === "fw-editor")!;
  const api = (await ext.activate()) as GraphEditor;
  const session = await until("the session", () => api.session(uri));
  return { uri, session: session!, api };
}

const count = (s: GraphSession, selector: string) => s.probe({ action: "count", selector }) as Promise<number>;
const runState = (s: GraphSession) => s.probe({ action: "text", selector: "#run-state" });
const clickWhenThere = async (s: GraphSession, id: string) => {
  await until(id, () => count(s, `${id}:not(:disabled)`), (n) => n === 1);
  await s.probe({ action: "click", selector: id });
};
function containers(): string[] {
  try {
    return execFileSync("pgrep", ["-a", "fw_container"], { encoding: "utf8" }).trim().split("\n");
  } catch {
    return [];  // pgrep: nothing found
  }
}

suite("the real fw launch", () => {
  suiteSetup(() => {
    fs.mkdirSync(path.dirname(setupScript), { recursive: true });
    fs.writeFileSync(setupScript, `export PATH="${process.env.FW_BIN_DIR}:$PATH"\nexport AMENT_PREFIX_PATH="${process.env.FW_TEST_SAMPLE}:$AMENT_PREFIX_PATH"\n`);
  });
  teardown(async () => {
    await vscode.commands.executeCommand("workbench.action.closeAllEditors");
    await until("nothing left running", containers, (c) => c.length === 0, 30_000);
  });

  test("Run starts every box, its output reaches the terminal, and Stop ends them all", async () => {
    const { uri, session, api } = await open();
    await clickWhenThere(session, "#run");
    await until(`running, with fw check saying ${JSON.stringify(vscode.languages.getDiagnostics(uri).map((d) => d.message))}`, () => runState(session), (t) => t === "Running");
    const file = fs.realpathSync(uri.fsPath);
    const boxes = await until("both boxes", () => api.boxesOf(file), (b) => b.length === 2);
    assert.ok(boxes.every((b) => b.launch_pid === session.run.child?.pid), `reported by each: ${JSON.stringify(boxes)}`);
    assert.equal(await count(session, "#run-stale"), 0, "the same hash as the text");
    await until("the terminal has their output", () => session.run.recent, (t) => t.length > 0);
    assert.equal(containers().length >= 2, true, "real processes");

    await clickWhenThere(session, "#stop");
    await until("stopped", () => session.run.childAlive, (a) => !a);
    await until("Run again", () => count(session, "#run:not(:disabled)"), (n) => n === 1);
    assert.equal(await count(session, "#run-exit"), 0, `no failure: ${session.run.recent.slice(-2000)}`);
    await until("no process left", containers, (c) => c.length === 0);
    assert.deepEqual(api.crashesOf(file), [], "a stop asked for is no crash");
  });

  test("kill -9 leaves a record of that box alone, and Stop adds none", async () => {
    const { uri, session, api } = await open();
    await clickWhenThere(session, "#run");
    const file = fs.realpathSync(uri.fsPath);
    const boxes = await until("both boxes", () => api.boxesOf(file), (b) => b.length === 2);
    await until("active", () => count(session, ".box-state-active"), (n) => n === 2);
    process.kill(boxes[0].pid, "SIGKILL");
    await until("listed", () => session.probe({ action: "text", selector: "#crashes-button" }), (t) => t === "1 crash");
    await session.probe({ action: "click", selector: "#crashes-button" });
    const row = String(await session.probe({ action: "text", selector: ".crash" }));
    assert.ok(row.includes(boxes[0].box) && row.includes(`pid ${boxes[0].pid}`), row);

    await clickWhenThere(session, "#stop");
    await until("no process left", containers, (c) => c.length === 0);
    await until("stopped", () => session.run.childAlive, (a) => !a);
    assert.deepEqual(api.crashesOf(file).map((c) => c.pid), [boxes[0].pid], `the other one stopped as asked: ${session.run.recent.slice(-2000)}`);
    assert.equal(await session.probe({ action: "text", selector: "#crashes-button" }), "1 crash");
  });

  test("the real numbers: state, health, a rate, and a tap that is refused or takes effect", async () => {
    const { uri, session } = await open(GRAPH.replace("      s2: { algorithm: scale }\n", "      s2: { algorithm: scale }\n      burst: { driver: pose_burst }\n"));
    await clickWhenThere(session, "#run");
    await until(`active, with fw check saying ${JSON.stringify(vscode.languages.getDiagnostics(uri).map((d) => d.message))}`, () => count(session, ".box-state-active"), (n) => n === 2);
    await until("healthy", () => count(session, '.react-flow__node[data-id="s"] [data-health="ok"]'), (n) => n === 1);
    await session.probe({ action: "hover", selector: ".react-flow__edge" });
    await until("a rate", () => session.probe({ action: "text", selector: "#edge-hint" }), (t) => /^[1-9]\d* \/s/.test(String(t)));
    await session.probe({ action: "unhover", selector: ".react-flow__edge" });

    // An int has no .msg form: Container::set_tap's own words
    await session.probe({ action: "click", selector: '.react-flow__node[data-id="t"]' });
    const tick = '[data-tap="t.tick/publish"]';
    await clickWhenThere(session, tick);
    await until("refused", () => count(session, `${tick}:disabled`), (n) => n === 1);
    assert.match(String(await session.probe({ action: "text", selector: ".tap-refused" })), /in-process type/);

    await session.probe({ action: "click", selector: ".react-flow__pane" });
    await session.probe({ action: "click", selector: '.react-flow__node[data-id="burst"]' });
    const pose = '[data-tap="burst.pose/publish"]';
    await clickWhenThere(session, pose);
    // The switch shows what was asked for until the statistics agree, so it alone would prove nothing
    await until("the box says it is on", () => session.liveBoxes.some((b) => b.stats.taps.some((t) => t.block === "burst" && t.port === "pose" && t.publish)), Boolean);
    assert.equal(await count(session, `${pose}:checked`), 1);
    assert.equal(await count(session, `${pose}:disabled`), 0);

    await clickWhenThere(session, "#stop");
    await until("no process left", containers, (c) => c.length === 0);
    await until("none of it stays", () => count(session, ".box-state"), (n) => n === 0);
  });

  test("a graph started outside this window is stopped by the number it reports", async () => {
    const { uri, session, api } = await open();
    await until("connected", () => api.agent.connected);
    await until("the environment is good", () => count(session, "#run:not(:disabled)"), (n) => n === 1);
    const log = fs.openSync(path.join(root, "outside.log"), "w");
    const env = (await api.env.get(setupScript)).env!;
    const outside = spawn("fw", ["launch", uri.fsPath], { env, detached: true, stdio: ["ignore", log, log] });
    fs.closeSync(log);
    await until("running", () => runState(session), (t) => t === "Running");
    const boxes = await until("both boxes", () => api.boxesOf(fs.realpathSync(uri.fsPath)), (b) => b.length === 2);
    assert.ok(boxes.every((b) => b.launch_pid === outside.pid), JSON.stringify(boxes));
    await clickWhenThere(session, "#stop");
    await until("ended", () => outside.exitCode ?? outside.signalCode, (c) => c !== null);
    await until("no process left", containers, (c) => c.length === 0);
    await until("Run again", () => count(session, "#run:not(:disabled)"), (n) => n === 1);
  });

  test("a change made with fw params while it runs is on the panel, and commit puts it in the file", async () => {
    const file = path.join(root, "config", "e2e_offset.yaml");
    fs.mkdirSync(path.dirname(file), { recursive: true });
    fs.writeFileSync(file, "dz: 1  # kept\n");
    const { session } = await open(PARAMS_GRAPH);
    await clickWhenThere(session, "#run");
    await until("running", () => runState(session), (t) => t === "Running");
    const env = { ...process.env, PATH: `${process.env.FW_BIN_DIR}:${process.env.PATH}` };
    await until("the box takes it", () => {
      try {
        execFileSync("fw", ["params", "set", "config://e2e_offset.yaml#/dz", "2.5"], { cwd: root, env, stdio: "ignore" });
        return true;
      } catch {
        return false;
      }
    });
    await until("listed", () => session.probe({ action: "text", selector: "#params-button" }), (t) => t === "1 unsaved param");
    assert.equal(fs.readFileSync(file, "utf8"), "dz: 1  # kept\n", "applied, not written");
    await session.probe({ action: "click", selector: "#params-button" });
    await until("the group", () => count(session, ".params-group input"), (n) => n === 1);
    await session.probe({ action: "click", selector: ".params-group input" });
    await clickWhenThere(session, "#params-commit");
    await until("written", () => fs.readFileSync(file, "utf8"), (t) => t === "dz: 2.5  # kept\n");
    await clickWhenThere(session, "#stop");
    await until("no process left", containers, (c) => c.length === 0);
  });

  test("a graph with an error ends by itself and says so", async () => {
    const { uri, session } = await open();
    const doc = await vscode.workspace.openTextDocument(uri);
    const edit = new vscode.WorkspaceEdit();
    edit.replace(uri, new vscode.Range(0, 0, doc.lineCount, 0), GRAPH.replace("algorithm: scale", "algorithm: no_such_block"));
    await vscode.workspace.applyEdit(edit);
    await doc.save();
    await clickWhenThere(session, "#run");
    await until("why", () => session.probe({ action: "text", selector: "#run-exit" }), (t) => /exit code/.test(String(t)));
    await until("the terminal", () => session.run.recent, (t) => /no_such_block/.test(t));
    await until("Run again", () => count(session, "#run:not(:disabled)"), (n) => n === 1);
  });
});
