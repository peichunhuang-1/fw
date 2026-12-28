// A running graph's live window in VS Code, against a fake fw_agent on this test's socket: the Live
// view lists the graph, its traces are watched as it opens, the cursor follows the newest until moved by hand, a
// panel's topic is streamed when asked, and nobody watching any more is told to the agent
import assert from "node:assert/strict";
import * as fs from "node:fs";
import * as net from "node:net";
import * as path from "node:path";
import * as vscode from "vscode";
import { agentSocketPath } from "../../../shared/agent_socket";
import type { ViewerApi } from "../../src/api";
import { FrameParser } from "../../src/core/agent_stream";
import { decompressReady } from "../../src/core/decompress";
import { plotSeries } from "../../src/core/frames";
import { McapFile } from "../../src/core/mcap";
import type { TestHooks } from "../../src/extension";
import type { ReplayPanel } from "../../src/panel";

const workspace = process.env.FW_TEST_WORKSPACE!;
const recording = path.join(workspace, "out/runs/20251111-120000_demo/front-0a1b2c3d.mcap");
const graph = path.join(workspace, "graphs/front.graph.yaml");
const PID = 4242;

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

function frame(channel: number, logTime: bigint, data: Uint8Array): Buffer {
  const b = Buffer.alloc(17 + data.length);
  b.writeUInt32LE(12 + data.length, 1);
  b.writeUInt32LE(channel, 5);
  b.writeBigInt64LE(logTime, 9);
  Buffer.from(data).copy(b, 17);
  return b;
}

// The fake agent: one box of the graph; what it streams comes from the fixture, a stream's messages in two halves
class FakeAgent {
  server!: net.Server;
  requests: Record<string, unknown>[] = [];
  #socket: net.Socket | undefined;
  #streams = new Map<string, { topics: string[]; sent: number }>();
  #ids = new Map<string, number>();
  #messages: { topic: string; logTime: bigint; data: Uint8Array }[] = [];
  #infos = new Map<string, { type: string; schema: string }>();

  async start() {
    await decompressReady();
    const f = await McapFile.open(recording);
    const all: { order: [number, number]; c: number; p: number }[] = [];
    for (const c of f.channels.values()) {
      this.#infos.set(c.topic, { type: c.schemaName, schema: c.schemaData });
      for (let p = 0; p < (f.index.get(c.id)?.length ?? 0); p++) all.push({ order: f.fileOrder(c.id, p), c: c.id, p });
    }
    all.sort((a, b) => a.order[0] - b.order[0] || a.order[1] - b.order[1]);
    for (const x of all) {
      const m = await f.message(x.c, x.p);
      this.#messages.push({ topic: f.channels.get(x.c)!.topic, logTime: m.logTime, data: m.data });
    }
    await f.close();
    const file = agentSocketPath();
    fs.mkdirSync(path.dirname(file), { recursive: true });
    fs.rmSync(file, { force: true });
    this.server = net.createServer((s) => this.#serve(s));
    await new Promise<void>((r) => this.server.listen(file, r));
  }

  #send(o: unknown) {
    this.#socket?.write(`${JSON.stringify(o)}\n`);
  }

  #serve(s: net.Socket) {
    this.#socket = s;
    const p = new FrameParser();
    s.on("data", (d: Buffer) =>
      p.push(
        d,
        (line) => this.#request(JSON.parse(line)),
        () => {},
      ),
    );
    s.on("error", () => {});
  }

  #request(m: Record<string, unknown>) {
    this.requests.push(m);
    if (m.op === "subscribe") {
      const tappable = [
        { kind: "trace", name: "nav", topic: "/fw/tap/front/nav/_trace", type: "fw_msgs/msg/BtTrace" },
        {
          kind: "output",
          name: "odom.out",
          topic: "/fw/tap/front/odom/out",
          type: this.#infos.get("/fw/tap/front/odom/out")!.type,
        },
      ];
      this.#send({
        ok: true,
        boxes: [{ box: "front", pid: PID, graph, sha256: "", launch_pid: null, tappable }],
        crashes: [],
      });
    } else if (m.op === "stream") {
      this.#send({ ok: true });
      const key = `${m.kind}:${m.name}`;
      if (!m.on) this.#streams.delete(key);
      else
        this.#streams.set(key, {
          topics:
            m.kind === "trace"
              ? ["_tree_info", "_checkpoint", "_trace"].map((x) => `/fw/tap/front/nav/${x}`)
              : ["/fw/tap/front/odom/out"],
          sent: 0,
        });
      if (m.on) this.more(key, 0.5);
    } else this.#send({ ok: true });
  }

  // The stream's messages up to this share of them
  more(key: string, upTo: number) {
    const st = this.#streams.get(key);
    if (!st) return;
    const ms = this.#messages.filter((x) => st.topics.includes(x.topic));
    const to = Math.ceil(ms.length * upTo);
    for (const x of ms.slice(st.sent, to)) {
      let id = this.#ids.get(x.topic);
      if (id === undefined) {
        this.#ids.set(x.topic, (id = this.#ids.size + 1));
        const port = x.topic.split("/").pop()!;
        this.#send({
          op: "channel",
          id,
          box: "front",
          pid: PID,
          kind: key.split(":")[0],
          name: key.slice(key.indexOf(":") + 1),
          trace: port.startsWith("_"),
          block: x.topic.split("/")[4],
          port,
          topic: x.topic,
          ...this.#infos.get(x.topic)!,
          encoding: "cdr",
        });
      }
      this.#socket?.write(frame(id, x.logTime, x.data));
    }
    st.sent = to;
  }

  // The fixture's messages of a topic
  count(topic: string) {
    return this.#messages.filter((x) => x.topic === topic).length;
  }

  stop() {
    this.#socket?.destroy();
    this.server.close();
  }
}

suite("live", () => {
  const agent = new FakeAgent();
  suiteSetup(async () => {
    await agent.start();
  });
  suiteTeardown(() => agent.stop());

  test("a running graph is watched live: its trace at once, the cursor at the newest until moved, a panel's topic", async () => {
    const v = await api();
    assert.equal(v.__test.stream.connected, false); // nobody needs it yet: fw_agent may end when idle
    const top = await v.__test.recordings.getChildren();
    const live = top.find((i) => v.__test.recordings.getTreeItem(i).label === "Live")!;
    await v.__test.recordings.getChildren(live); // expanded
    await until("the agent", () => v.__test.stream.connected && v.__test.stream.boxes().length === 1);
    const graphs = (await v.__test.recordings.getChildren(live)).map((i) => v.__test.recordings.getTreeItem(i));
    assert.deepEqual(
      graphs.map((g) => g.label),
      ["front.graph.yaml"],
    );
    await vscode.commands.executeCommand(graphs[0]!.command!.command, ...(graphs[0]!.command!.arguments ?? []));
    const p: ReplayPanel = await until("the live panel", () => v.__test.panels().find((x) => x.live?.graph === graph));
    await p.ready;
    const r = p.replay!;
    await until("the trace", () => r.blocks.some((b) => b.id === "front/nav"));
    assert.ok(agent.requests.some((m) => m.op === "stream" && m.kind === "trace" && m.name === "nav" && m.on === true));
    assert.equal(r.cursor, r.end);

    // Through the API, as the editor's tree tab sees it
    const h = v.replays().find((x) => x.live)!;
    assert.equal(h.graph, graph);
    assert.ok(h.blocks().some((b) => b.id === "front/nav" && b.tree));

    // Moved by hand: it stays there while more comes; back to live
    p.receive({ op: "seek", t: 0 });
    assert.equal(p.follow, false);
    const end = r.end;
    agent.more("trace:nav", 1);
    await until("more of the trace", () => r.end > end);
    assert.equal(r.cursor, r.start);
    p.receive({ op: "follow", on: true });
    assert.equal(r.cursor, r.end);

    // A message panel of an output: streamed when asked, drawn once it comes
    p.receive({ op: "watch", pid: PID, kind: "output", name: "odom.out", on: true });
    await until("the output's channel", () => r.topicType("/fw/tap/front/odom/out"));
    p.receive({ op: "addPanel", kind: "message", topic: "/fw/tap/front/odom/out" });
    const id = await until("the panel", () => p.panels!.specs.find((s) => s.topic === "/fw/tap/front/odom/out")?.id);
    await until("it drawn", () => p.panels!.drawn.get(id));
    assert.ok(p.liveView()!.tappables.every((t) => t.watched));

    // A curve of it, kept on the page from updates of what came: what reading it whole gives, without being sent whole again
    p.receive({ op: "addPanel", kind: "plot", topic: "/fw/tap/front/odom/out", field: "data" });
    const plot = await until("the plot", () => p.panels!.specs.find((s) => s.kind === "plot")?.id);
    const half = (await plotSeries(r, [{ topic: "/fw/tap/front/odom/out", field: "data" }]))[0];
    await until("its first half drawn", () => p.panels!.drawn.get(plot)?.kept === half!.x.length);
    agent.more("output:odom.out", 1);
    const all = agent.count("/fw/tap/front/odom/out");
    await until("the rest streamed", () =>
      r.channels().some((c) => c.info.topic === "/fw/tap/front/odom/out" && c.info.count === all),
    );
    const w = (await plotSeries(r, [{ topic: "/fw/tap/front/odom/out", field: "data" }]))[0];
    await until("the rest drawn", () => p.panels!.drawn.get(plot)?.kept === w!.x.length);
    const d = p.panels!.drawn.get(plot)!;
    assert.ok(w!.x.length > half!.x.length);
    assert.ok(
      Math.abs(Number(d.x0) - w!.x[0]!) < 1e-9 && Math.abs(Number(d.x1) - w!.x[w!.x.length - 1]!) < 1e-9,
      JSON.stringify(d),
    );
    assert.equal(p.panels!.resyncs, 0);

    // Streamed by hand: kept while its panels close; streamed for its panels: it ends with the last of them
    const offs = () =>
      agent.requests.filter((m) => m.op === "stream" && m.name === "odom.out" && m.on === false).length;
    p.receive({ op: "closePanel", id: plot });
    await new Promise((r) => setTimeout(r, 300));
    assert.equal(offs(), 0, "checked by hand: still streamed");
    p.receive({ op: "watch", pid: PID, kind: "output", name: "odom.out", on: false });
    await until("unchecked", () => offs() === 1);
    p.receive({ op: "addPanel", kind: "plot", topic: "/fw/tap/front/odom/out", field: "data" });
    await until(
      "streamed again for the new plot",
      () => agent.requests.filter((m) => m.op === "stream" && m.name === "odom.out" && m.on === true).length === 2,
    );
    const plot2 = await until("the plot", () => p.panels!.specs.find((s) => s.kind === "plot")?.id);
    p.receive({ op: "closePanel", id: id }); // the message panel: the plot still shows it
    await new Promise((r) => setTimeout(r, 300));
    assert.equal(offs(), 1, "a panel of it is still open");
    p.receive({ op: "closePanel", id: plot2 });
    await until("its stream ended with its last panel", () => offs() === 2);

    // Closed: nobody watches; the Live node collapsed too: the connection goes
    p.dispose();
    await until(
      "the streams off",
      () => agent.requests.filter((m) => m.op === "stream" && m.on === false).length === 3,
    ); // and the trace's
    v.__test.recordings.liveCollapsed();
    await until("the connection closed", () => !v.__test.stream.connected);
  });
});
