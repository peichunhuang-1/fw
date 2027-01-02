// The viewer against the real fw, on Linux with ROS (docker/test_editor.sh): a graph run by fw launch,
// its fw_container and fw_agent. The Live view lists it, its live window draws the tree's lane and streams an output,
// and once stopped its recording is in the session list and replays
import assert from "node:assert/strict";
import { type ChildProcess, execFileSync, spawn } from "node:child_process";
import * as fs from "node:fs";
import * as path from "node:path";
import * as vscode from "vscode";
import type { ViewerApi } from "../../src/api";
import type { TestHooks } from "../../src/extension";
import type { ReplayPanel } from "../../src/panel";

const root = vscode.workspace.workspaceFolders![0]!.uri.fsPath;
const graph = path.join(root, "graphs/live.graph.yaml");
// Not a job: the box stays up after the poses end, until fw launch is stopped
const GRAPH = `version: 1
ros_distro: humble
boxes:
  front:
    tap_record: true
    blocks:
      drip: { driver: pose_drip }
      nav:  { tree: trees/live.tree.yaml }
edges:
  - drip.pose -> nav.pose
taps:
  - { trace: nav, record: true, checkpoint: 1s }
  - { output: drip.pose, record: true }
`;
const TREE = `version: 1
inputs:
  pose: { type: geometry_msgs/msg/PoseStamped, mode: trigger, queue: { depth: 32, policy: drop_oldest } }
root:
  pose_ok: { pose: "{pose}" }
`;

async function api(): Promise<ViewerApi & { __test: TestHooks }> {
  return vscode.extensions.getExtension<ViewerApi & { __test: TestHooks }>("fw.fw-recording-viewer")!.activate();
}

async function until<T>(
  what: string,
  f: () => T | undefined | false | Promise<T | undefined | false>,
  wait = 60_000,
): Promise<T> {
  const end = Date.now() + wait;
  for (;;) {
    const v = await f();
    if (v) return v;
    if (Date.now() > end) throw new Error(`timed out waiting for ${what}`);
    await new Promise((r) => setTimeout(r, 100));
  }
}

suite("the viewer on the real fw", () => {
  let launch: ChildProcess | undefined;
  let log = "";
  suiteSetup(() => {
    fs.mkdirSync(path.join(root, "graphs/trees"), { recursive: true });
    fs.writeFileSync(graph, GRAPH);
    fs.writeFileSync(path.join(root, "graphs/trees/live.tree.yaml"), TREE);
  });
  suiteTeardown(() => {
    launch?.kill("SIGKILL");
  });

  test("a running graph live, then its recording replayed", async () => {
    const v = await api();
    const view = v.__test.recordings;
    const top = await view.getChildren();
    const live = top.find((i) => view.getTreeItem(i).label === "Live")!;
    await view.getChildren(live); // expanded: it connects once fw_agent is there

    launch = spawn("fw", ["launch", graph], { cwd: root, env: process.env, stdio: ["ignore", "pipe", "pipe"] });
    launch.stdout!.on("data", (d) => (log += d));
    launch.stderr!.on("data", (d) => (log += d));
    const box = await until(`the box in the Live view (fw launch: ${log.slice(-2000)})`, () =>
      v.__test.stream
        .boxes()
        .find((b) => [graph, fs.realpathSync(graph)].includes(b.graph) && b.tappable.some((t) => t.kind === "trace")),
    );
    const graphs = (await view.getChildren(live)).map((i) => view.getTreeItem(i));
    const item = graphs.find((g) => g.label === "live.graph.yaml")!;
    assert.ok(item, `listed: ${JSON.stringify(graphs.map((g) => g.label))}`);
    await vscode.commands.executeCommand(item.command!.command, ...(item.command!.arguments ?? []));
    const p: ReplayPanel = await until("the live window", () => v.__test.panels().find((x) => x.live !== undefined));
    await p.ready;
    const r = p.replay!;

    // The tree's lane: its trace was streamed as the window opened, from its tree info and checkpoint on
    await until("the tree's lane", () => r.blocks.some((b) => b.id === "front/nav"));
    const lane = v
      .replays()
      .find((x) => x.live)!
      .blocks()
      .find((b) => b.id === "front/nav")!;
    assert.ok(lane.tree.endsWith("live.tree.yaml"), lane.tree);
    assert.equal(p.follow, true);

    // An output of a ROS type, streamed when asked: its schema comes with it, and it decodes
    p.receive({ op: "watch", pid: box.pid, kind: "output", name: "drip.pose", on: true });
    const topic = "/fw/tap/front/drip/pose";
    await until("the output's channel", () => r.topicType(topic));
    assert.equal(r.topicType(topic), "geometry_msgs/msg/PoseStamped");
    p.receive({ op: "addPanel", kind: "message", topic });
    const id = await until("the message panel", () => p.panels!.specs.find((s) => s.topic === topic)?.id);
    await until("it drawn", () => p.panels!.drawn.get(id));

    // Stopped: the recording is in the session list, done, and replays with the same block
    p.dispose();
    launch.kill("SIGINT");
    await until("fw launch to end", () => launch!.exitCode !== null || launch!.signalCode !== null, 30_000);
    v.__test.recordings.liveCollapsed();
    await until("the connection closed", () => !v.__test.stream.connected);
    const files = await until("the session's recording", async () => {
      const sessions = (await view.getChildren()).filter((i) => i.kind === "recSession"); // listed by fw rec
      for (const s of sessions) {
        const f = (await view.getChildren(s)).map((i) => view.getTreeItem(i));
        if (f.some((x) => String(x.label).endsWith(".mcap"))) return f;
      }
      return undefined;
    });
    const rec = files.find((x) => String(x.label).startsWith("front-") && String(x.label).endsWith(".mcap"))!;
    assert.ok(rec, `the files: ${JSON.stringify(files.map((x) => x.label))}`);
    await vscode.commands.executeCommand(rec.command!.command, ...(rec.command!.arguments ?? []));
    const h = await until("the replay", () => v.replays().find((x) => !x.live && x.files[0]?.includes("front-")));
    assert.ok(h.blocks().some((b) => b.id === "front/nav" && b.tree.endsWith("live.tree.yaml")));
    const last = await h.readChannel(topic, h.end); // the last pose; at the cursor (the start) there is none yet
    assert.ok(last, "the pose output was recorded");
    const x = (last.value as { pose: { position: { x: number } } }).pose.position.x;
    assert.ok(Number.isInteger(x) && x >= 1 && x <= 80, `the last pose decoded: x = ${x}`); // stopped wherever it was
    assert.equal(launch.exitCode === 0 || launch.signalCode === null, true, `fw launch: ${log.slice(-2000)}`);
  });

  test("old recordings removed: what would go is asked first, and only that goes", async () => {
    const v = await api();
    const view = v.__test.recordings;
    const runs = path.join(root, "out/runs");
    const real = fs.readdirSync(runs).sort(); // the fixture's, and the run of the test before
    const recorded = path.join(
      runs,
      real.find((n) => n.endsWith("_live"))!,
    );
    // Older ones, of the same graph and of another: the start and the graph are those of their session.yaml
    const old = { a: "live", b: "other", c: "other" };
    for (const [i, [name, of]] of Object.entries(old).entries()) {
      fs.cpSync(recorded, path.join(runs, name), { recursive: true });
      const start = Date.UTC(2020, 0, 1 + i) / 1000;
      fs.writeFileSync(path.join(runs, name, "session.yaml"), `graph: ${of}\nstart: ${start}\n`);
    }
    view.refresh();
    const there = () => fs.readdirSync(runs).sort();
    const everything = there();

    const told: string[] = [];
    const said: string[] = [];
    let answers: string[] = [];
    let asked = { message: "", detail: "" };
    let sure = false;
    view.tell = (m) => void told.push(m);
    view.say = (m) => void said.push(m);
    view.choose = async (_title, rows) => {
      const want = answers.shift();
      const row = rows.find((r) => r.label === want);
      assert.ok(row, `${want} in ${JSON.stringify(rows.map((r) => r.label))}`);
      return row.value;
    };
    view.ask = async () => answers.shift();
    view.confirm = async (message, _yes, detail = "") => ((asked = { message, detail }), sure);
    const prune = async (...given: string[]) => {
      answers = given;
      asked = { message: "", detail: "" };
      await vscode.commands.executeCommand("fw.viewer.pruneRecordings");
      assert.deepEqual(answers, [], "every answer was asked for");
    };

    await prune("other", "All but the newest…", "1");
    assert.match(asked.message, /^Delete 1 recording \(.*\) of .*\? They are removed for good/);
    assert.match(asked.detail, /^b /);
    assert.deepEqual(there(), everything, "no means nothing removed");
    sure = true;
    await prune("other", "All but the newest…", "1");
    assert.deepEqual(
      there(),
      everything.filter((n) => n !== "b"),
    );
    await prune("Every graph", "The older ones…", "2020-06-01");
    assert.match(asked.message, /^Delete 2 recordings/);
    assert.deepEqual(there(), real);
    assert.deepEqual([told, said], [[], []]);

    await prune("live", "All but the newest…", "3");
    assert.deepEqual(said, ["Nothing to remove"]);
    await prune("live", "All but the newest…", "many");
    await prune("live", "The older ones…", "a while");
    assert.match(told.join("\n"), /^'many' is no number of recordings\nfw rec: cannot read the time 'a while'/);
    assert.deepEqual(there(), real);
  });

  // The view manages the recordings with fw rec, and what it shows is what fw rec list says
  test("a session renamed, noted and deleted from the recordings view, as fw rec list sees it", async () => {
    const v = await api();
    const view = v.__test.recordings;
    view.refresh();
    const top = await view.getChildren();
    const first = top.find((i) => i.kind === "recSession");
    assert.ok(
      first && first.kind === "recSession",
      `fw rec lists the session: ${JSON.stringify(top.map((i) => i.kind))}`,
    );
    assert.equal(first.rec.location_kind, "project");
    assert.equal(view.getTreeItem(first).contextValue, "fw.session.managed");
    const told: string[] = [];
    view.tell = (m) => void told.push(m);
    const fwList = () =>
      JSON.parse(
        execFileSync("fw", ["rec", "list", "--json", "--root", root], {
          encoding: "utf8",
        }),
      ) as { sessions: { session: string; note: string }[] };

    view.ask = async () => "renamed_live";
    await view.rename(first);
    assert.deepEqual(told, []);
    const renamed = await until("the new name", async () =>
      (await view.getChildren()).find((i) => i.kind === "recSession" && i.rec.session === "renamed_live"),
    );
    assert.ok(
      fwList().sessions.some((s) => s.session === "renamed_live"),
      "fw rec list has it too",
    );

    view.ask = async () => "the live run";
    await view.note(renamed);
    await until("its note", async () =>
      (await view.getChildren()).find(
        (i) => i.kind === "recSession" && i.rec.session === "renamed_live" && i.rec.note === "the live run",
      ),
    );

    let asked = "";
    view.confirm = async (m) => ((asked = m), false);
    await view.delete([renamed]);
    assert.match(asked, /Delete renamed_live\? It is removed for good/);
    assert.ok(fs.existsSync(path.join(root, "out/runs/renamed_live")), "no means nothing removed");
    view.confirm = async () => true;
    await view.delete([renamed]);
    assert.deepEqual(told, []);
    assert.ok(!fs.existsSync(path.join(root, "out/runs/renamed_live")));
    await until(
      "gone from the view",
      async () => !(await view.getChildren()).some((i) => i.kind === "recSession" && i.rec.session === "renamed_live"),
    );
    assert.ok(!fwList().sessions.some((s) => s.session === "renamed_live"));
  });
});
