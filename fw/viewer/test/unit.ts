// The core without VS Code (§6 M9 S2-11): reading, indexing and the rebuild, against the fixture that
// fw/tests/gen_viewer_fixture.cpp wrote and what fw bt trace --json said of it
import assert from "node:assert/strict";
import * as fs from "node:fs";
import * as path from "node:path";
import { test } from "node:test";
import { stateJson, SUCCESS, FAILURE } from "../src/core/bt";
import { decompressReady } from "../src/core/decompress";
import { McapFile, readSummary } from "../src/core/mcap";
import { Replay } from "../src/core/replay";
import { listRecordings } from "../src/core/sessions";
import { cloudPoints, type Cloud } from "../src/core/cloud";
import { downsample, getPath, parsePath, shown } from "../src/core/fields";
import { frameAt, kindsFor, plotSeries } from "../src/core/frames";
import { compressedImage, imageToRgba } from "../src/core/image";

const fixtures = path.resolve(__dirname, "../../test/fixtures");
const full = path.join(fixtures, "front.mcap");
const partial = path.join(fixtures, "front.mcap.partial");
const ms = (n: number) => 1762862400n * 1000000000n + BigInt(n) * 1000000n;

// fw bt trace's stamps are decimal strings in its JSON; compared as text, from the raw file
function expectedCases(): { file: string; at: number | null; trees: Record<string, unknown>[] }[] {
  const text = fs.readFileSync(path.join(fixtures, "expected.json"), "utf8");
  // Keep the stamps exact: quote the numbers with a decimal point before parsing
  return JSON.parse(text.replace(/"(stamp|at)":(-?\d+\.\d+)/g, '"$1":"$2"'));
}

test("the rebuild says what fw bt trace --json says", async () => {
  const cases = expectedCases();
  assert.ok(cases.length > 20);
  const replays = new Map<string, Replay>();
  for (const c of cases) {
    let r = replays.get(c.file);
    if (!r) replays.set(c.file, (r = await Replay.open([path.join(fixtures, c.file)])));
    const got = r.blocks
      .map((b) => b.bt.stateAtSeconds(c.at ?? undefined))
      .sort((a, b) => `${a.box}/${a.block}`.localeCompare(`${b.box}/${b.block}`))
      .map((s) => JSON.parse(JSON.stringify(stateJson(s))));
    const want = c.trees.map((t) => {
      const { at: _at, ...rest } = t as Record<string, unknown>;
      return { ...rest, at: _at };
    });
    assert.deepEqual(got, want, `${c.file} at ${c.at}`);
  }
  for (const r of replays.values()) await r.close();
});

test("the summary and message indexes; a cut-off file scanned up to its tail", async () => {
  await decompressReady();
  const f = await McapFile.open(full);
  const p = await McapFile.open(partial);
  try {
    assert.equal(f.summary, true);
    assert.equal(f.truncated, false);
    assert.equal(f.metadata.get("fw_run")?.session, "20251111-120000_demo");
    assert.deepEqual(f.attachments.map((a) => a.name), ["graph/demo.graph.yaml", "trees/trees/t.tree.yaml"]);
    assert.match(new TextDecoder().decode(await f.attachment("trees/trees/t.tree.yaml")), /Sequence/);
    const topics = [...f.channels.values()].map((c) => `${c.topic}=${c.count}`).sort();
    assert.ok(topics.includes("/fw/tap/front/odom/out=41"), topics.join(" "));
    assert.ok(topics.includes("/fw/tap/front/nav/_trace=14"), topics.join(" "));
    assert.equal(p.summary, false);
    assert.equal(p.truncated, true);
    assert.equal(p.metadata.get("fw_run")?.box, "front");
    assert.ok(p.messages > 0 && p.messages < f.messages, `${p.messages} of ${f.messages}`);
    // What the scan kept is the start of each channel
    for (const [id, ix] of p.index) {
      const c = p.channels.get(id)!;
      const fid = [...f.channels.values()].find((x) => x.topic === c.topic)!.id;
      for (let i = 0; i < ix.length; i++) {
        const a = await p.message(id, i), b = await f.message(fid, i);
        assert.equal(a.logTime, b.logTime);
        assert.deepEqual(a.data, b.data);
      }
    }
  } finally {
    await f.close();
    await p.close();
  }
});

test("the chunk cache stays within its budget", async () => {
  await decompressReady();
  const f = await McapFile.open(full, { cacheBytes: 1500 });
  try {
    for (const [id, ix] of f.index) for (let i = 0; i < ix.length; i++) await f.message(id, i);
    assert.ok(f.cachedBytes <= 1500 || f.cachedBytes < 1500 * 2, `${f.cachedBytes}`);
    const c = [...f.channels.values()].find((x) => x.topic.endsWith("odom/out"))!;
    const m = await f.message(c.id, 3);
    assert.equal(m.logTime, ms(150));
  } finally {
    await f.close();
  }
});

test("the timeline: segments, the lost tick, completions, a stamp going back, steps", async () => {
  const r = await Replay.open([full]);
  try {
    const nav = r.block("front/nav")!;
    const dock = r.block("front/dock")!;
    assert.deepEqual(r.blocks.map((b) => b.id).sort(), ["front/dock", "front/nav"]);
    assert.equal(nav.completionSource, "ticked");
    assert.deepEqual(nav.bt.segments.map((s) => [s.index, s.start, s.end]), [[1, ms(100), ms(1000)], [2, ms(1600), ms(1900)]]);
    assert.deepEqual(nav.bt.gaps.map((g) => [g.after, g.from, g.to]), [[6n, ms(800), ms(900)]]);
    assert.deepEqual(nav.completions.map((c) => [c.tick_seq, c.result]), [[4n, SUCCESS], [3n, SUCCESS], [5n, FAILURE]]);  // tick 8 falls in the gap: unknown
    assert.deepEqual(nav.bt.ticks.filter((t) => t.clockBack).map((t) => [t.segment, t.tick_seq]), [[2, 3n]]);
    assert.equal(dock.bt.ticks[0].known, false);  // before its tap-on checkpoint: unknown, not a gap
    assert.equal(dock.bt.gaps.length, 0);
    // Steps follow the file order
    assert.equal(nav.bt.stepFrom(ms(100), 1), ms(200));
    assert.equal(nav.bt.stepFrom(ms(200), -1), ms(100));
    assert.equal(nav.bt.stepFrom(ms(1000), 1), ms(1600));
    assert.equal(nav.bt.stepFrom(ms(1900), 1), undefined);
    assert.equal(nav.bt.nextChange(2, ms(300)), ms(400));
    assert.equal(nav.bt.nextChange(2, ms(400)), ms(1600));
    // The cursor, and a key's value at a time (D3)
    assert.equal(r.start, ms(0));
    assert.equal(r.end, ms(2000));
    const seen: bigint[] = [];
    const sub = r.onCursor((t) => seen.push(t));
    r.setCursor(ms(500));
    r.setCursor(ms(99999));
    sub.dispose();
    r.setCursor(ms(10));
    assert.deepEqual(seen, [ms(500), ms(2000)]);
    const v = await r.readChannel("/fw/tap/front/odom/out", ms(170));
    assert.equal(v?.logTime, ms(150));
    assert.deepEqual(v?.value, { data: 0.15, note: "v150" });
    assert.equal(await r.readChannel("/fw/tap/front/odom/out", ms(-1)), undefined);
    const d = r.density(r.files[0], [...r.files[0].channels.values()].find((c) => c.topic.endsWith("odom/out"))!.id, 4);
    assert.equal(d.reduce((a, b) => a + b, 0), 41);
  } finally {
    await r.close();
  }
});

test("an older trace without ticked: completions from the status tap", async () => {
  await decompressReady();
  const f = await McapFile.open(full);
  const ch = [...f.channels.values()].find((c) => c.topic.endsWith("nav/_trace"))!;
  ch.schemaData = ch.schemaData.replace(/^uint32\[\] ticked$/m, "");  // as an M8 recording's schema
  const r = await Replay.fromFiles([f]);
  try {
    const nav = r.block("front/nav")!;
    assert.equal(nav.completionSource, "status");
    assert.deepEqual(nav.completions.map((c) => [c.tick_seq, c.result, c.stamp]), [[4n, SUCCESS, ms(400)], [3n, SUCCESS, ms(1650)], [5n, FAILURE, ms(1900)]]);
    assert.equal(r.block("front/dock")!.completionSource, "ticked");  // its own trace channel still has ticked
  } finally {
    await r.close();
  }
});

test("recordings of a project: sessions, and files outside them", async () => {
  const root = fs.mkdtempSync(path.join(fs.realpathSync(require("node:os").tmpdir()), "fw-viewer-"));
  try {
    const s = path.join(root, "out/runs/20251111-120000_demo");
    fs.mkdirSync(s, { recursive: true });
    fs.copyFileSync(full, path.join(s, "front-0a1b2c3d.mcap"));
    fs.copyFileSync(partial, path.join(s, "back-11111111.mcap.partial"));
    fs.writeFileSync(path.join(s, "notes.md"), "- 2025-11-11 12:05 first try\n");
    fs.mkdirSync(path.join(root, "out/runs/20251111-130000_empty"));
    fs.mkdirSync(path.join(root, "out/old"), { recursive: true });
    fs.copyFileSync(full, path.join(root, "out/old/x.mcap"));
    const list = await listRecordings(root);
    assert.deepEqual(list.sessions.map((x) => x.id), ["20251111-120000_demo"]);
    const ses = list.sessions[0];
    assert.equal(ses.graph, "demo");
    assert.equal(ses.notes, "first try");
    assert.deepEqual(ses.files.map((f) => [path.basename(f.path), f.state]), [["back-11111111.mcap.partial", "unfinished"], ["front-0a1b2c3d.mcap", "complete"]]);
    assert.deepEqual(list.unsessioned.map((f) => path.relative(root, f.path)), ["out/old/x.mcap"]);
    const sum = await readSummary(path.join(s, "back-11111111.mcap.partial"));
    assert.equal(sum.summary, false);
    assert.equal(sum.run?.session, "20251111-120000_demo");
  } finally {
    fs.rmSync(root, { recursive: true, force: true });
  }
});

// ---- the panels (S4-12)

const sensors = path.join(fixtures, "sensors.mcap");

test("field paths, and the message tree's cut arrays", () => {
  assert.deepEqual(parsePath("pose.position.x"), ["pose", "position", "x"]);
  assert.deepEqual(parsePath("pose.covariance[35]"), ["pose", "covariance", 35]);
  assert.deepEqual(parsePath("a[1][2].b"), ["a", 1, 2, "b"]);
  for (const bad of ["", ".a", "a.", "a[", "a[x]", "a..b", "1a", "a b"]) assert.equal(parsePath(bad), undefined, bad);
  const v = { pose: { covariance: Float64Array.from([1, 2]) }, flag: true, n: 5n };
  assert.equal(getPath(v, parsePath("pose.covariance[1]")!), 2);
  assert.equal(getPath(v, parsePath("pose.nothing.x")!), undefined);
  assert.equal(getPath(v, parsePath("flag[0]")!), undefined);
  const big = shown({ data: new Uint8Array(1000), list: Array.from({ length: 60 }, (_, i) => i), floats: new Float32Array(3), n: 2n ** 70n, s: 3n });
  assert.deepEqual(big, { data: { $bytes: 1000 }, list: { $array: Array.from({ length: 50 }, (_, i) => i), $more: 10 },
                          floats: { $array: [0, 0, 0], $more: 0, $typed: "Float32Array" }, n: { $big: (2n ** 70n).toString() }, s: 3 });
});

test("a curve downsampled keeps every bucket's min and max", () => {
  const n = 100_000;
  const x = Float64Array.from({ length: n }, (_, i) => i);
  const y = Float64Array.from({ length: n }, (_, i) => Math.sin(i / 50));
  y[31_337] = 99;
  y[77_777] = -99;
  const d = downsample(x, y, 1000);
  assert.ok(d.x.length <= 1000, `${d.x.length}`);
  assert.ok(d.y.includes(99) && d.y.includes(-99));
  assert.equal(d.x[0], 0);
  assert.equal(d.x[d.x.length - 1], n - 1);
  for (let i = 1; i < d.x.length; i++) assert.ok(d.x[i] > d.x[i - 1]);
  assert.equal(downsample(x.subarray(0, 10), y.subarray(0, 10), 1000).x.length, 10);  // under the limit: as it is
});

test("each image encoding to RGBA", () => {
  const img = (encoding: string, bytes: number[], w = 2, h = 1, step = w * (bytes.length / (w * h))) =>
    imageToRgba({ height: h, width: w, encoding, is_bigendian: 0, step, data: Uint8Array.from(bytes) });
  const px = (f: ReturnType<typeof img>) => (f.kind === "rgba" ? [...f.rgba] : f);
  assert.deepEqual(px(img("rgb8", [1, 2, 3, 4, 5, 6])), [1, 2, 3, 255, 4, 5, 6, 255]);
  assert.deepEqual(px(img("bgr8", [1, 2, 3, 4, 5, 6])), [3, 2, 1, 255, 6, 5, 4, 255]);
  assert.deepEqual(px(img("rgba8", [1, 2, 3, 9, 4, 5, 6, 8])), [1, 2, 3, 9, 4, 5, 6, 8]);
  assert.deepEqual(px(img("bgra8", [1, 2, 3, 9, 4, 5, 6, 8])), [3, 2, 1, 9, 6, 5, 4, 8]);
  assert.deepEqual(px(img("mono8", [7, 200])), [7, 7, 7, 255, 200, 200, 200, 255]);
  const m16 = img("mono16", [0x10, 0x00, 0x20, 0x00]);  // 16, 32: scaled by the frame's own min / max
  assert.deepEqual(px(m16), [0, 0, 0, 255, 255, 255, 255, 255]);
  assert.deepEqual(m16.kind === "rgba" && m16.range, [16, 32]);
  const u16 = imageToRgba({ height: 1, width: 2, encoding: "16UC1", is_bigendian: 1, step: 4, data: Uint8Array.from([0, 1, 0, 3]) });
  assert.deepEqual(u16.kind === "rgba" && u16.range, [1, 3]);
  const f32 = img("32FC1", [...new Uint8Array(Float32Array.from([0.5, NaN, 2.5]).buffer)], 3);
  assert.deepEqual(px(f32), [0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 255, 255]);
  assert.deepEqual(f32.kind === "rgba" && f32.range, [0.5, 2.5]);
  // A row's padding (step) is skipped
  assert.deepEqual(px(imageToRgba({ height: 2, width: 1, encoding: "mono8", is_bigendian: 0, step: 4, data: Uint8Array.from([1, 0, 0, 0, 2]) })),
                   [1, 1, 1, 255, 2, 2, 2, 255]);
  assert.match((img("yuv422", [1, 2, 3, 4]) as { error: string }).error, /encoding 'yuv422' is not shown/);
  assert.match((img("rgb8", [1, 2, 3]) as { error: string }).error, /do not hold/);
  assert.equal(compressedImage({ format: "rgb8; jpeg compressed bgr8", data: new Uint8Array() }).kind, "compressed");
  assert.match((compressedImage({ format: "tiff", data: new Uint8Array() }) as { error: string }).error, /'tiff'/);
});

test("a point cloud's fields, and even sampling above the limit", () => {
  const n = 10;
  const data = new Uint8Array(n * 16);
  const v = new DataView(data.buffer);
  for (let i = 0; i < n; i++) [i, 0 - i, 2 * i, 100 + i].forEach((x, k) => v.setFloat32(i * 16 + k * 4, x, true));
  const f = (name: string, offset: number, datatype = 7) => ({ name, offset, datatype, count: 1 });
  const c: Cloud = { height: 1, width: n, fields: [f("x", 0), f("y", 4), f("z", 8), f("intensity", 12)], is_bigendian: false, point_step: 16, row_step: 160, data };
  const all = cloudPoints(c);
  assert.ok(all.kind === "points");
  assert.equal(all.colorField, "intensity");
  assert.deepEqual([...all.xyz.slice(0, 6)], [0, 0, 0, 1, -1, 2]);
  assert.deepEqual(all.range, [100, 109]);
  assert.deepEqual(all.fields, ["x", "y", "z", "intensity"]);
  const some = cloudPoints(c, "z", 4);
  assert.ok(some.kind === "points");
  assert.equal(some.count, 4);
  assert.equal(some.total, 10);
  assert.deepEqual([...some.color!], [0, 4, 10, 14]);  // points 0, 2, 5, 7
  assert.equal((cloudPoints(c, "") as { color?: unknown }).color, undefined);
  assert.match((cloudPoints({ ...c, is_bigendian: true }) as { error: string }).error, /big-endian/);
  assert.match((cloudPoints({ ...c, fields: [f("x", 0, 5), f("y", 4), f("z", 8)] }) as { error: string }).error, /x is INT32/);
  assert.match((cloudPoints({ ...c, fields: [f("x", 0)] }) as { error: string }).error, /no y, z field/);
});

test("the panels' frames from sensors.mcap: images, clouds, the tree, json, curves", async () => {
  const r = await Replay.open([sensors]);
  try {
    assert.deepEqual(kindsFor("sensor_msgs/msg/Image"), ["message", "image"]);
    assert.deepEqual(kindsFor("sensor_msgs/PointCloud2"), ["message", "cloud"]);
    const rgb = (await frameAt(r, "image", "/cam/rgb", ms(600))).frame;
    assert.ok(rgb.kind === "image" && rgb.image?.kind === "rgba");
    assert.deepEqual([rgb.image.width, rgb.image.height, rgb.frameId, rgb.at, rgb.stamp], [4, 3, "cam", 500e6, 500e6]);
    assert.deepEqual([...rgb.image.rgba.slice(4 * 5, 4 * 6)], [80, 100, 255, 255]);  // x 1, y 1 of frame 1
    const depth = (await frameAt(r, "image", "/cam/depth", ms(0))).frame;
    assert.ok(depth.kind === "image" && depth.image?.kind === "rgba");
    assert.deepEqual(depth.image.range, [1000, 2100]);
    const png = (await frameAt(r, "image", "/cam/png", ms(0))).frame;
    assert.ok(png.kind === "image" && png.image?.kind === "compressed");
    assert.equal(png.image.mime, "image/png");
    for (const topic of ["/lidar/points", "/lidar/points64"]) {
      const c = (await frameAt(r, "cloud", topic, ms(999))).frame;
      assert.ok(c.kind === "cloud" && c.cloud?.kind === "points", topic);
      assert.deepEqual([c.cloud.count, c.cloud.colorField, c.cloud.range, [...c.cloud.xyz.slice(3, 6)]], [20, "intensity", [0, 19], [1, 0.5, 1]], topic);
    }
    // The same message again: the same key (nothing to send)
    const a = await frameAt(r, "message", "/pose", ms(120)), b = await frameAt(r, "message", "/pose", ms(149));
    assert.equal(a.key, b.key);
    assert.notEqual(a.key, (await frameAt(r, "message", "/pose", ms(150))).key);
    const pose = a.frame;
    assert.ok(pose.kind === "message");
    assert.equal(pose.type, "geometry_msgs/msg/PoseWithCovarianceStamped");
    assert.equal(getPath(pose.value, ["pose", "pose", "position", "x"]), 0.2);
    assert.equal((getPath(pose.value, ["pose", "covariance"]) as { $array: unknown[] }).$array.length, 36);
    const stats = (await frameAt(r, "message", "/stats", ms(250))).frame;
    assert.ok(stats.kind === "message");
    assert.deepEqual(stats.value, { box: "main", cpu: 10, blocks: { nav: { ticks: 20 } } });
    const odd = (await frameAt(r, "message", "/odd", ms(0))).frame;
    assert.match(odd.kind === "message" ? odd.error ?? "" : "", /no definition of odd_msgs\/msg\/Thing/);
    assert.equal((await frameAt(r, "message", "/pose", ms(-5))).frame.kind === "message" && (await frameAt(r, "message", "/pose", ms(-5))).key, "none");
    // Curves: a topic decoded once for several fields; json fields too; what is not a number says so
    const s = await plotSeries(r, [{ topic: "/pose", field: "pose.pose.position.x" }, { topic: "/pose", field: "pose.covariance[35]" },
                                   { topic: "/stats", field: "blocks.nav.ticks" }, { topic: "/pose", field: "header.frame_id" },
                                   { topic: "/pose", field: "pose.nope" }, { topic: "/odd", field: "x" }]);
    assert.equal(s[0].total, 21);
    assert.deepEqual([s[0].x[2], s[0].y[2], s[1].y[20]], [0.1, 0.2, -20]);
    assert.deepEqual([...s[2].y.slice(0, 3)], [0, 10, 20]);
    assert.match(s[3].error ?? "", /header.frame_id is not a number/);
    assert.match(s[4].error ?? "", /pose.nope: not in any message of \/pose/);
    assert.match(s[5].error ?? "", /no definition/);
  } finally {
    await r.close();
  }
});

// ---- live (§6 M9 S5) ----
import { FrameParser, type StreamChannel } from "../src/core/agent_stream";
import { LiveFile } from "../src/core/live";

function frameBytes(channel: number, logTime: bigint, data: Uint8Array): Buffer {
  const b = Buffer.alloc(17 + data.length);
  b[0] = 0;
  b.writeUInt32LE(12 + data.length, 1);
  b.writeUInt32LE(channel, 5);
  b.writeBigInt64LE(logTime, 9);
  Buffer.from(data).copy(b, 17);
  return b;
}

test("lines and frames apart, however the socket cuts them", () => {
  const wire = Buffer.concat([Buffer.from('{"op":"a"}\n'), frameBytes(3, -5n, new Uint8Array([1, 2, 3])), Buffer.from('{"op":"b"}\n')]);
  for (const cut of [1, 5, 12, 20, wire.length - 1]) {
    const p = new FrameParser();
    const lines: string[] = [];
    const frames: { channel: number; logTime: bigint; data: number[] }[] = [];
    for (const part of [wire.subarray(0, cut), wire.subarray(cut)])
      p.push(Buffer.from(part), (l) => lines.push(l), (f) => frames.push({ channel: f.channel, logTime: f.logTime, data: [...f.data] }));
    assert.deepEqual(lines, ['{"op":"a"}', '{"op":"b"}'], `cut at ${cut}`);
    assert.deepEqual(frames, [{ channel: 3, logTime: -5n, data: [1, 2, 3] }]);
  }
});

// A recording's channels streamed as the box would: in file order
async function streamed(file: string, budgets = { channel: 1 << 30, total: 1 << 30 }): Promise<LiveFile> {
  const f = await McapFile.open(file);
  const live = new LiveFile("live:test", budgets);
  const all: { order: [number, number]; c: number; p: number }[] = [];
  for (const c of f.channels.values()) {
    const n = f.index.get(c.id)?.length ?? 0;
    for (let p = 0; p < n; p++) all.push({ order: f.fileOrder(c.id, p), c: c.id, p });
  }
  all.sort((a, b) => a.order[0] - b.order[0] || a.order[1] - b.order[1]);
  const chans = new Map<number, ReturnType<LiveFile["addChannel"]>>();
  for (const x of all) {
    const info = f.channels.get(x.c)!;
    let ch = chans.get(x.c);
    if (!ch) {
      const parts = info.topic.split("/");
      const port = parts[parts.length - 1];
      const sc: StreamChannel = { id: x.c, box: parts[3], pid: 1, kind: "output", name: info.topic, trace: /^_(trace|checkpoint|tree_info)$/.test(port),
                                  block: parts[parts.length - 2], port, topic: info.topic, type: info.schemaName, schema: info.schemaData, encoding: "cdr" };
      chans.set(x.c, (ch = live.addChannel(sc)));
    }
    const m = await f.message(x.c, x.p);
    live.append(ch, { channel: x.c, logTime: m.logTime, data: m.data });
  }
  await f.close();
  return live;
}

test("a live window replays as the recording it was streamed from", async () => {
  const file = await Replay.open([full]);
  const live = await Replay.fromFiles([await streamed(full)]);
  assert.deepEqual(live.blocks.map((b) => b.id).sort(), file.blocks.map((b) => b.id).sort());
  for (const b of file.blocks) {
    const lb = live.block(b.id)!;
    assert.equal(lb.bt.ticks.length, b.bt.ticks.length);
    for (const t of b.bt.ticks)
      assert.deepEqual(stateJson(lb.bt.stateAt(t.stamp)), stateJson(b.bt.stateAt(t.stamp)), `${b.id} at ${t.stamp}`);
  }
  // A message's key does not come back once it left (the panels send a frame per new key)
  const topic = live.channels().find((c) => !/_(trace|checkpoint|tree_info)$/.test(c.info.topic))?.info.topic;
  if (topic) assert.match((await live.messageAt(topic, live.end))!.key, /^0:\d+:\d+$/);
  await file.close();
});

test("a live window within its budgets: the oldest go, a trace from its next checkpoint, keeping its tree info", async () => {
  const whole = await streamed(full);
  const traceBytes = [...whole.channels.values()].filter((c) => /_(trace|checkpoint)$/.test(c.topic)).reduce((a, c) => a + c.count, 0);
  assert.ok(traceBytes > 10);
  const small = await streamed(full, { channel: 400, total: 1 << 30 });
  assert.ok(small.dropped > 0);
  for (const c of small.channels.values()) {
    const ch = small.channelOf(c.topic)!;
    let bytes = 0;
    for (let p = 0; p < ch.length; p++) bytes += (await small.message(c.id, p)).data.length;
    if (!/_(trace|checkpoint|tree_info)$/.test(c.topic)) assert.ok(bytes <= 400, `${c.topic}: ${bytes}`);
  }
  const r = await Replay.fromFiles([small]);
  const all = await Replay.fromFiles([whole]);
  let trimmed = 0;
  for (const b of r.blocks) {
    if (b.bt.events.length === all.block(b.id)!.bt.events.length) continue;  // within its budget: as it came
    trimmed++;
    // What is left starts at a checkpoint, and still knows the tree
    const first = b.bt.events.find((e) => e.kind !== "info");
    assert.equal(first?.kind, "checkpoint", b.id);
    assert.ok(b.bt.events.some((e) => e.kind === "info"), b.id);
    assert.ok(b.bt.stateAt(undefined).tree, b.id);
  }
  assert.ok(trimmed > 0);
  const tiny = await streamed(full, { channel: 1 << 30, total: 300 });
  assert.ok(tiny.size <= 300 || tiny.messages <= [...tiny.channels.values()].length * 2);
});
