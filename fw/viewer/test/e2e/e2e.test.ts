// The viewer against the real fw (§6 M9 S6-7), on Linux with ROS (docker/test_editor.sh): a graph run by fw launch,
// its fw_container and fw_agent. The Live view lists it, its live window draws the tree's lane and streams an output,
// and once stopped its recording is in the session list and replays
import assert from "node:assert/strict";
import { type ChildProcess, spawn } from "node:child_process";
import * as fs from "node:fs";
import * as path from "node:path";
import * as vscode from "vscode";
import type { ViewerApi } from "../../src/api";
import type { TestHooks } from "../../src/extension";
import type { ReplayPanel } from "../../src/panel";

const root = vscode.workspace.workspaceFolders![0].uri.fsPath;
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

async function until<T>(what: string, f: () => T | undefined | false | Promise<T | undefined | false>, wait = 60_000): Promise<T> {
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
    await view.getChildren(live);  // expanded: it connects once fw_agent is there

    launch = spawn("fw", ["launch", graph], { cwd: root, env: process.env, stdio: ["ignore", "pipe", "pipe"] });
    launch.stdout!.on("data", (d) => (log += d));
    launch.stderr!.on("data", (d) => (log += d));
    const box = await until(`the box in the Live view (fw launch: ${log.slice(-2000)})`, () =>
      v.__test.stream.boxes().find((b) => [graph, fs.realpathSync(graph)].includes(b.graph) && b.tappable.some((t) => t.kind === "trace")));
    const graphs = (await view.getChildren(live)).map((i) => view.getTreeItem(i));
    const item = graphs.find((g) => g.label === "live.graph.yaml")!;
    assert.ok(item, `listed: ${JSON.stringify(graphs.map((g) => g.label))}`);
    await vscode.commands.executeCommand(item.command!.command, ...(item.command!.arguments ?? []));
    const p: ReplayPanel = await until("the live window", () => v.__test.panels().find((x) => x.live !== undefined));
    await p.ready;
    const r = p.replay!;

    // The tree's lane: its trace was streamed as the window opened, from its tree info and checkpoint on
    await until("the tree's lane", () => r.blocks.some((b) => b.id === "front/nav"));
    const lane = v.replays().find((x) => x.live)!.blocks().find((b) => b.id === "front/nav")!;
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
      const sessions = (await view.getChildren()).filter((i) => i.kind === "session");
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
    const last = await h.readChannel(topic, h.end);  // the last pose; at the cursor (the start) there is none yet
    assert.ok(last, "the pose output was recorded");
    const x = (last.value as { pose: { position: { x: number } } }).pose.position.x;
    assert.ok(Number.isInteger(x) && x >= 1 && x <= 80, `the last pose decoded: x = ${x}`);  // stopped wherever it was
    assert.equal(launch.exitCode === 0 || launch.signalCode === null, true, `fw launch: ${log.slice(-2000)}`);
  });
});
