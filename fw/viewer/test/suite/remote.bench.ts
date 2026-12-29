// What the panels do over a slow link (not run by npm test: FW_TEST_REMOTE=1 node dist/test/run.js): a recording of a
// camera (raw 1280×720 bgr8, 10 Hz) and a lidar (50 000 points, 10 Hz) played at 1×, with an image and a 3D panel
// open, the messages between host and page going over an emulated link (src/link.ts) as over Remote SSH. Per link
// and panel: frames drawn a second, the time from a frame sent to the page saying it drew it, how far the frame
// drawn is behind the cursor, and what went over the link.
import * as fs from "node:fs";
import * as os from "node:os";
import * as path from "node:path";
import { parse } from "@foxglove/rosmsg";
import { MessageWriter } from "@foxglove/rosmsg2-serialization";
import { McapWriter } from "@mcap/core";
import * as vscode from "vscode";
import type { ViewerApi } from "../../src/api";
import { McapFile } from "../../src/core/mcap";
import type { TestHooks } from "../../src/extension";
import type { ReplayPanel } from "../../src/panel";
import type { FromPage, ToPage } from "../../src/protocol";

const workspace = process.env.FW_TEST_WORKSPACE!;
const fixture = path.join(workspace, "data/sense-12345678.mcap");
const T0 = 1762862400n * 1000000000n;
const SECONDS = 12,
  PLAY_S = 8;
const LINKS = [
  undefined,
  { mbps: 50, rttMs: 20 },
  { mbps: 20, rttMs: 50 },
  { mbps: 5, rttMs: 100 },
  { mbps: 2, rttMs: 200 },
];

async function api(): Promise<ViewerApi & { __test: TestHooks }> {
  return vscode.extensions.getExtension<ViewerApi & { __test: TestHooks }>("fw.fw-recording-viewer")!.activate();
}

async function until<T>(what: string, f: () => T | undefined | false, wait = 60000): Promise<T> {
  const end = Date.now() + wait;
  for (;;) {
    const v = f();
    if (v) return v;
    if (Date.now() > end) throw new Error(`timed out waiting for ${what}`);
    await new Promise((r) => setTimeout(r, 20));
  }
}

// The recording: the fixture's Image and PointCloud2 types, at a camera's and a lidar's sizes and rates
async function record(file: string) {
  const src = await McapFile.open(fixture);
  const ch = (topic: string) => [...src.channels.values()].find((c) => c.topic === topic)!;
  const img = ch("/cam/rgb"),
    pc = ch("/lidar/points");
  await src.close();
  const fd = await fs.promises.open(file, "w");
  let pos = 0n;
  const w = new McapWriter({
    writable: {
      position: () => pos,
      write: async (b: Uint8Array) => {
        await fd.write(b);
        pos += BigInt(b.length);
      },
    },
    chunkSize: 4 << 20,
  });
  await w.start({ profile: "ros2", library: "remote.bench" });
  const channel = async (topic: string, c: typeof img) => {
    const schemaId = await w.registerSchema({
      name: c.schemaName,
      encoding: "ros2msg",
      data: new TextEncoder().encode(c.schemaData),
    });
    return w.registerChannel({ topic, schemaId, messageEncoding: "cdr", metadata: new Map() });
  };
  const cam = await channel("/cam/rgb", img),
    lidar = await channel("/lidar/points", pc);
  const iw = new MessageWriter(parse(img.schemaData, { ros2: true }));
  const pw = new MessageWriter(parse(pc.schemaData, { ros2: true }));
  const W = 1280,
    H = 720,
    N = 50_000;
  const pixels = new Uint8Array(W * H * 3);
  for (let i = 0; i < pixels.length; i++) pixels[i] = (i * 31) & 255;
  const points = new Uint8Array(N * 16),
    dv = new DataView(points.buffer);
  for (let i = 0; i < N; i++) {
    const a = (i / N) * Math.PI * 32,
      r = 2 + (i % 997) * 0.05;
    [Math.cos(a) * r, Math.sin(a) * r, (i % 64) * 0.05, i % 255].forEach((x, k) =>
      dv.setFloat32(i * 16 + k * 4, x, true),
    );
  }
  const fields = ["x", "y", "z", "intensity"].map((name, k) => ({ name, offset: k * 4, datatype: 7, count: 1 }));
  let seq = 0;
  for (let i = 0; i < SECONDS * 10; i++) {
    const t = T0 + BigInt(i) * 100_000_000n,
      stamp = { sec: Number(t / 1000000000n), nanosec: Number(t % 1000000000n) };
    pixels[0] = i; // each frame its own
    const image = iw.writeMessage({
      header: { stamp, frame_id: "cam" },
      height: H,
      width: W,
      encoding: "bgr8",
      is_bigendian: 0,
      step: W * 3,
      data: pixels,
    });
    await w.addMessage({ channelId: cam, sequence: seq++, logTime: t, publishTime: t, data: image });
    const cloud = pw.writeMessage({
      header: { stamp, frame_id: "lidar" },
      height: 1,
      width: N,
      fields,
      is_bigendian: false,
      point_step: 16,
      row_step: N * 16,
      data: points,
      is_dense: true,
    });
    await w.addMessage({ channelId: lidar, sequence: seq++, logTime: t + 1n, publishTime: t + 1n, data: cloud });
  }
  await w.end();
  await fd.close();
}

const pct = (xs: number[], p: number) => {
  if (!xs.length) return NaN;
  const s = [...xs].sort((a, b) => a - b);
  return s[Math.min(s.length - 1, Math.floor(p * s.length))];
};

suite("fw viewer over a slow link", () => {
  const file = path.join(fs.mkdtempSync(path.join(os.tmpdir(), "fw-remote-")), "remote.mcap");
  suiteSetup(async function () {
    this.timeout(300_000);
    await record(file);
  });
  suiteTeardown(() => fs.rmSync(path.dirname(file), { recursive: true, force: true }));

  test("frames a second, their round trip and how far behind the cursor, per link", async function () {
    this.timeout(900_000);
    const v = await api();
    const rows: string[] = [];
    for (const link of LINKS) {
      const sent = new Map<string, { at: number; t: number; bytes: number }>(); // panel:seq → the frame
      const drawnAt: { id: string; rtt: number; behind: number; t: number }[] = [];
      let toPage = 0;
      let p: ReplayPanel | undefined;
      v.__test.link(link, (dir, m, bytes, sentAt) => {
        if (dir === "toPage") {
          toPage += bytes;
          const f = m as ToPage;
          if (
            f.op === "frame" &&
            f.seq &&
            (f.frame.kind === "image" || f.frame.kind === "cloud") &&
            f.frame.at !== null
          )
            sent.set(`${f.id}:${f.seq}`, { at: f.frame.at, t: sentAt, bytes });
          return;
        }
        const d = m as FromPage;
        if (d.op !== "drawn" || !p?.replay) return;
        const s = sent.get(`${d.id}:${d.seq}`);
        if (!s) return;
        const now = performance.now();
        // Behind: the cursor when the page drew it (half the round trip before this arrived) less the frame's time
        const cursorThen = Number(p.replay.cursor - p.replay.start) / 1e6 - (link ? link.rttMs / 2 : 0);
        drawnAt.push({ id: d.id, rtt: now - s.t, behind: cursorThen - s.at / 1e6, t: now });
      });
      await vscode.commands.executeCommand("vscode.openWith", vscode.Uri.file(file), "fw.mcap");
      p = await until("the panel", () => v.__test.panels().find((x) => x.paths[0] === file));
      await p.ready;
      await until("the page", () => p!.rendered);
      const h = (await until("the replay", () => v.replays().find((r) => r.files[0] === file)))!;
      p.receive({ op: "seek", t: 200e6 }); // past the first of each
      const image = h.openPanel("image", "/cam/rgb")!,
        cloud = h.openPanel("cloud", "/lidar/points")!;
      await until(
        `both drawn (${JSON.stringify([...p.panels!.drawn])})`,
        () => p!.panels!.drawn.get(image)?.width && p!.panels!.drawn.get(cloud)?.points,
        120000,
      );
      const info = { image: { ...p.panels!.drawn.get(image) }, cloud: { ...p.panels!.drawn.get(cloud) } };
      // Played from the start at 1×
      p.receive({ op: "seek", t: 0 });
      await new Promise((r) => setTimeout(r, 1500 + (link ? link.rttMs * 4 : 0)));
      drawnAt.length = 0;
      toPage = 0;
      const t0 = performance.now();
      p.receive({ op: "play", speed: 1 });
      await new Promise((r) => setTimeout(r, PLAY_S * 1000));
      p.receive({ op: "pause" });
      const dt = (performance.now() - t0) / 1000;
      const name = link ? `${link.mbps} Mbit/s, ${link.rttMs} ms` : "local (no link)";
      for (const [kind, id] of [
        ["image", image],
        ["cloud", cloud],
      ] as const) {
        const ds = drawnAt.filter((d) => d.id === id && d.t <= t0 + dt * 1000);
        const shown =
          kind === "image"
            ? `${info.image.sentWidth ?? info.image.width}×${info.image.sentHeight ?? info.image.height} sent`
            : `${info.cloud.points} points`;
        rows.push(
          `${name.padEnd(18)} ${kind.padEnd(6)} ${(ds.length / dt).toFixed(1).padStart(5)} frames/s   round trip p50 ${pct(
            ds.map((d) => d.rtt),
            0.5,
          )!
            .toFixed(0)
            .padStart(5)} ms p95 ${pct(
            ds.map((d) => d.rtt),
            0.95,
          )!
            .toFixed(0)
            .padStart(5)} ms   behind the cursor p50 ${pct(
            ds.map((d) => d.behind),
            0.5,
          )!
            .toFixed(0)
            .padStart(5)} ms p95 ${pct(
            ds.map((d) => d.behind),
            0.95,
          )!
            .toFixed(0)
            .padStart(5)} ms   (${shown})`,
        );
      }
      rows.push(`${"".padEnd(18)} to the page ${(toPage / dt / 1e6).toFixed(2)} MB/s`);
      v.__test.link(undefined);
      // Not kept in this machine's layout for the next open
      p.receive({ op: "closePanel", id: image });
      p.receive({ op: "closePanel", id: cloud });
      await vscode.commands.executeCommand("workbench.action.closeAllEditors");
      await new Promise((r) => setTimeout(r, 500));
    }
    console.log(`\n${rows.join("\n")}\n`);
  });
});
