// What the viewer keeps of boxes that ended (docs/plans/issues/2026-12-27-viewer-dead-pid-state.md), and fw runs that a
// process they started keeps open
import assert from "node:assert/strict";
import * as fs from "node:fs";
import * as net from "node:net";
import * as os from "node:os";
import * as path from "node:path";
import { test } from "node:test";
import { AgentStream, type LiveBox } from "../src/core/agent_stream";
import { recList } from "../src/core/fw_rec";
import { LiveSession } from "../src/core/live";

function tick(ms = 20): Promise<void> {
  return new Promise((r) => setTimeout(r, ms));
}

test("dead box PIDs are pruned and not re-requested after reconnect", async () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "fw-viewer-dead-pid-"));
  const sock = path.join(dir, "agent.sock");
  const prevRetry = AgentStream.RETRY_MS;
  AgentStream.RETRY_MS = 25;

  let connCount = 0;
  const sockets: net.Socket[] = [];
  const receivedAfterReconnect: Record<string, unknown>[] = [];
  const receivedInitial: Record<string, unknown>[] = [];

  const server = net.createServer((s) => {
    connCount++;
    const myConn = connCount;
    sockets.push(s);
    let buf = "";
    s.setEncoding("utf8").on("data", (chunk) => {
      buf += chunk;
      let nl: number;
      while ((nl = buf.indexOf("\n")) >= 0) {
        const line = buf.slice(0, nl);
        buf = buf.slice(nl + 1);
        if (!line) continue;
        const msg = JSON.parse(line) as Record<string, unknown>;
        if (myConn === 1) receivedInitial.push(msg);
        else receivedAfterReconnect.push(msg);
        if (msg.op === "subscribe") {
          s.write(`${JSON.stringify({ ok: true, boxes: [] })}\n`);
        } else if (msg.op === "stream") {
          s.write(`${JSON.stringify({ ok: true })}\n`);
        }
      }
    });
  });

  await new Promise<void>((resolve) => server.listen(sock, resolve));
  const stream = new AgentStream(sock);
  const session = new LiveSession(stream, "/proj/demo.graph.yaml", { channel: 1 << 20, total: 4 << 20 });

  try {
    for (let i = 0; i < 40 && sockets.length === 0; i++) await tick(15);
    assert.equal(sockets.length, 1, "mock agent accepted connection 1");
    await tick(40);

    const totalCycles = 25;
    for (let pid = 1001; pid <= 1000 + totalCycles; pid++) {
      const box: LiveBox = {
        box: "main",
        pid,
        graph: "/proj/demo.graph.yaml",
        sha256: "",
        launch_pid: null,
        tappable: [
          {
            kind: "trace",
            name: "bt",
            topic: "/fw/tap/main/bt/_trace",
            type: "fw_msgs/msg/BtTrace",
          },
        ],
      };
      sockets[0]!.write(`${JSON.stringify({ op: "box_up", info: box })}\n`);
      await tick(8);
      sockets[0]!.write(`${JSON.stringify({ op: "box_down", pid })}\n`);
      await tick(5);
    }
    await tick(60);

    const initialStreams = receivedInitial.filter((m) => m.op === "stream" && m.on === true);
    assert.equal(initialStreams.length, totalCycles, "all 25 boxes were auto-watched while alive");

    sockets[0]!.destroy();
    for (let i = 0; i < 60 && sockets.length < 2; i++) await tick(20);
    assert.equal(sockets.length, 2, "AgentStream reconnected");
    await tick(80);

    const replayedDeadStreams = receivedAfterReconnect.filter((m) => m.op === "stream" && m.on === true);
    assert.equal(
      replayedDeadStreams.length,
      0,
      `leaked ${replayedDeadStreams.length} dead-PID stream requests on reconnect (expected 0)`,
    );
  } finally {
    session.dispose();
    stream.close();
    for (const s of sockets) s.destroy();
    await new Promise<void>((resolve) => server.close(() => resolve()));
    AgentStream.RETRY_MS = prevRetry;
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("fw_rec recList does not hang past timeout when a grandchild keeps stdout open", async () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "fw-rec-timeout-"));
  const fakeFw = path.join(dir, "fake_fw.sh");
  // Child spawns a grandchild sleeping 3s holding stdout open, then waits until killed at 350ms
  fs.writeFileSync(fakeFw, "#!/bin/sh\nsleep 3 &\nwait\n", { mode: 0o755 });
  const t0 = Date.now();
  try {
    const res = await recList({ fw: fakeFw, env: process.env }, dir, 350);
    const elapsedMs = Date.now() - t0;
    assert.equal(typeof res, "string");
    assert.ok(elapsedMs < 1500, `recList hung for ${elapsedMs} ms waiting on grandchild stdout pipe`);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});
