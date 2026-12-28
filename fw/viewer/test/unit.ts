// The core without VS Code: reading, indexing and the rebuild, against the fixture that
// fw/tests/gen_viewer_fixture.cpp wrote and what fw bt trace --json said of it
import assert from "node:assert/strict";
import * as fs from "node:fs";
import * as os from "node:os";
import * as path from "node:path";
import { test } from "node:test";
import type { LiveBox, Tappable } from "../src/core/agent_stream";
import { type AgentStream, FrameParser, type StreamChannel } from "../src/core/agent_stream";
import {
  BtBlock,
  type BtEvent,
  type BtEventStore,
  FAILURE,
  IDLE,
  RUNNING,
  SKIPPED,
  stateJson,
  SUCCESS,
} from "../src/core/bt";
import { type Cloud, cloudPoints, packCloud, unpackCloud } from "../src/core/cloud";
import { decompressReady } from "../src/core/decompress";
import { downsample, getPath, parsePath, shown } from "../src/core/fields";
import type { SentCurve } from "../src/core/frames";
import { frameAt, kindsFor, LivePlots, plotSeries } from "../src/core/frames";
import { fwOnPath, placeLabel, placesOf, type RecList, type RecSession } from "../src/core/fw_rec";
import { compressedImage, imagePixels, imageScale, imageToRgba, pixelsToRgba } from "../src/core/image";
import { LiveFile, LiveSession, RING_MIN } from "../src/core/live";
import { McapFile, readSummary } from "../src/core/mcap";
import { Replay } from "../src/core/replay";
import { mergeSeries } from "../src/core/series";
import { listRecordings } from "../src/core/sessions";
import type { Series } from "../src/protocol";
import { PlayClock } from "../webview/clock";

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
    assert.deepEqual(
      f.attachments.map((a) => a.name),
      ["graph/demo.graph.yaml", "trees/trees/t.tree.yaml"],
    );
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
        const a = await p.message(id, i),
          b = await f.message(fid, i);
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
    assert.deepEqual(
      nav.bt.segments.map((s) => [s.index, s.start, s.end]),
      [
        [1, ms(100), ms(1000)],
        [2, ms(1600), ms(1900)],
      ],
    );
    assert.deepEqual(
      nav.bt.gaps.map((g) => [g.after, g.from, g.to]),
      [[6n, ms(800), ms(900)]],
    );
    assert.deepEqual(
      nav.bt.completions.map((c) => [c.tick_seq, c.result]),
      [
        [4n, SUCCESS],
        [3n, SUCCESS],
        [5n, FAILURE],
      ],
    ); // tick 8 falls in the gap: unknown
    assert.deepEqual(
      nav.bt.ticks.filter((t) => t.clockBack).map((t) => [t.segment, t.tick_seq]),
      [[2, 3n]],
    );
    assert.equal(dock.bt.ticks[0]!.known, false); // before its tap-on checkpoint: unknown, not a gap
    assert.equal(dock.bt.gaps.length, 0);
    // Steps follow the file order
    assert.equal(nav.bt.stepFrom(ms(100), 1), ms(200));
    assert.equal(nav.bt.stepFrom(ms(200), -1), ms(100));
    assert.equal(nav.bt.stepFrom(ms(1000), 1), ms(1600));
    assert.equal(nav.bt.stepFrom(ms(1900), 1), undefined);
    assert.equal(nav.bt.nextChange(2, ms(300)), ms(400));
    assert.equal(nav.bt.nextChange(2, ms(400)), ms(1600));
    // The cursor, and a key's value at a time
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
    const d = r.density(
      r.files[0]!,
      [...r.files[0]!.channels.values()].find((c) => c.topic.endsWith("odom/out"))!.id,
      4,
    );
    assert.equal(
      d.reduce((a, b) => a + b, 0),
      41,
    );
  } finally {
    await r.close();
  }
});

test("recordings of a project: sessions, and files outside them", async () => {
  const root = fs.mkdtempSync(path.join(fs.realpathSync(os.tmpdir()), "fw-viewer-"));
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
    assert.deepEqual(
      list.sessions.map((x) => x.id),
      ["20251111-120000_demo"],
    );
    const ses = list.sessions[0];
    assert.equal(ses!.graph, "demo");
    assert.equal(ses!.notes, "first try");
    assert.deepEqual(
      ses!.files.map((f) => [path.basename(f.path), f.state]),
      [
        ["back-11111111.mcap.partial", "unfinished"],
        ["front-0a1b2c3d.mcap", "complete"],
      ],
    );
    assert.deepEqual(
      list.unsessioned.map((f) => path.relative(root, f.path)),
      ["out/old/x.mcap"],
    );
    const sum = await readSummary(path.join(s, "back-11111111.mcap.partial"));
    assert.equal(sum.summary, false);
    assert.equal(sum.run?.session, "20251111-120000_demo");
  } finally {
    fs.rmSync(root, { recursive: true, force: true });
  }
});

test("a renamed session keeps the graph and start its first name told (session.yaml)", async () => {
  const root = fs.mkdtempSync(path.join(fs.realpathSync(os.tmpdir()), "fw-viewer-"));
  try {
    const s = path.join(root, "out/runs/tuned");
    fs.mkdirSync(s, { recursive: true });
    fs.writeFileSync(path.join(s, "session.yaml"), "# kept by fw rec mv\ngraph: nav_live\nstart: 1762862400\n");
    fs.writeFileSync(path.join(s, "notes.md"), "- 2025-11-11 12:05 x\n");
    const ses = (await listRecordings(root)).sessions[0];
    assert.deepEqual([ses!.id, ses!.graph, ses!.start], ["tuned", "nav_live", 1762862400 * 1000]);
  } finally {
    fs.rmSync(root, { recursive: true, force: true });
  }
});

// The places fw rec finds, grouped for the view
test("the recordings' places: the project's of each folder, then those elsewhere that have any", () => {
  const ses = (dir: string, location: string, kind: RecSession["location_kind"]): RecSession => ({
    session: path.basename(dir),
    dir,
    location,
    location_kind: kind,
    start: "2026-01-01T00:00:00",
    graph: "g",
    boxes: {},
    length_s: 0,
    size: 0,
    git: "",
    state: "done",
    changed: false,
    note: "",
  });
  const home = "/home/u/.local/share/fw";
  const list = (folder: string, pkg: string, sessions: RecSession[]): RecList => ({
    sessions,
    unsessioned: [],
    locations: [
      { path: folder, kind: "project", runs: `${folder}/out/runs` },
      { path: "/rt", kind: "env", runs: "/rt/out/runs" },
      { path: `${home}/${pkg}`, kind: "installed", runs: `${home}/${pkg}/out/runs` },
    ],
  });
  const places = placesOf([
    {
      folder: "/w/a",
      list: list("/w/a", "a", [
        ses("/w/a/out/runs/1_g", "/w/a", "project"),
        ses(`${home}/a/out/runs/2_g`, `${home}/a`, "installed"),
      ]),
    },
    { folder: "/w/b", list: list("/w/b", "b", []) },
  ]);
  // b's own place stays though empty; FW_RUNTIME_DIR's and b's package folder have nothing, so they are not shown
  assert.deepEqual(
    places.map((p) => [p.location, p.kind, p.sessions.length, p.root]),
    [
      ["/w/a", "project", 1, "/w/a"],
      ["/w/b", "project", 0, "/w/b"],
      [`${home}/a`, "installed", 1, "/w/a"],
    ],
  );
  assert.equal(placeLabel(places[0]!, "/home/u"), "a");
  assert.equal(placeLabel(places[2]!, "/home/u"), "~/.local/share/fw/a");
  assert.equal(placeLabel({ ...places[0]!, kind: "env", folder: null }, "/home/u"), "FW_RUNTIME_DIR");
  // the same session listed by two folders' fw rec is one
  const twice = placesOf([
    { folder: "/w/a", list: list("/w/a", "a", [ses(`${home}/a/out/runs/2_g`, `${home}/a`, "installed")]) },
    { folder: "/w/c", list: { ...list("/w/c", "a", [ses(`${home}/a/out/runs/2_g`, `${home}/a`, "installed")]) } },
  ]);
  assert.equal(twice.find((p) => p.kind === "installed")!.sessions.length, 1);
});

test("fw on a PATH", () => {
  const dir = fs.mkdtempSync(path.join(fs.realpathSync(os.tmpdir()), "fw-path-"));
  try {
    assert.equal(fwOnPath({ PATH: `/nowhere${path.delimiter}${dir}` }), null);
    fs.writeFileSync(path.join(dir, "fw"), "#!/bin/sh\n", { mode: 0o755 });
    assert.equal(fwOnPath({ PATH: `/nowhere${path.delimiter}${dir}` }), path.join(dir, "fw"));
    assert.equal(fwOnPath({}), null);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

// ---- the panels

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
  const big = shown({
    data: new Uint8Array(1000),
    list: Array.from({ length: 60 }, (_, i) => i),
    floats: new Float32Array(3),
    n: 2n ** 70n,
    s: 3n,
  });
  assert.deepEqual(big, {
    data: { $bytes: 1000 },
    list: { $array: Array.from({ length: 50 }, (_, i) => i), $more: 10 },
    floats: { $array: [0, 0, 0], $more: 0, $typed: "Float32Array" },
    n: { $big: (2n ** 70n).toString() },
    s: 3,
  });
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
  for (let i = 1; i < d.x.length; i++) assert.ok(d.x[i]! > d.x[i - 1]!);
  assert.equal(downsample(x.subarray(0, 10), y.subarray(0, 10), 1000).x.length, 10); // under the limit: as it is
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
  const m16 = img("mono16", [0x10, 0x00, 0x20, 0x00]); // 16, 32: scaled by the frame's own min / max
  assert.deepEqual(px(m16), [0, 0, 0, 255, 255, 255, 255, 255]);
  assert.deepEqual(m16.kind === "rgba" && m16.range, [16, 32]);
  const u16 = imageToRgba({
    height: 1,
    width: 2,
    encoding: "16UC1",
    is_bigendian: 1,
    step: 4,
    data: Uint8Array.from([0, 1, 0, 3]),
  });
  assert.deepEqual(u16.kind === "rgba" && u16.range, [1, 3]);
  const f32 = img("32FC1", [...new Uint8Array(Float32Array.from([0.5, NaN, 2.5]).buffer)], 3);
  assert.deepEqual(px(f32), [0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 255, 255]);
  assert.deepEqual(f32.kind === "rgba" && f32.range, [0.5, 2.5]);
  // A row's padding (step) is skipped
  assert.deepEqual(
    px(
      imageToRgba({
        height: 2,
        width: 1,
        encoding: "mono8",
        is_bigendian: 0,
        step: 4,
        data: Uint8Array.from([1, 0, 0, 0, 2]),
      }),
    ),
    [1, 1, 1, 255, 2, 2, 2, 255],
  );
  assert.match((img("yuv422", [1, 2, 3, 4]) as { error: string }).error, /encoding 'yuv422' is not shown/);
  assert.match((img("rgb8", [1, 2, 3]) as { error: string }).error, /do not hold/);
  assert.equal(compressedImage({ format: "rgb8; jpeg compressed bgr8", data: new Uint8Array() }).kind, "compressed");
  assert.match((compressedImage({ format: "tiff", data: new Uint8Array() }) as { error: string }).error, /'tiff'/);
});

test("two reads of one chunk at once count its bytes once", async () => {
  await decompressReady();
  const one = await McapFile.open(full, { cacheBytes: 1 << 30 });
  const two = await McapFile.open(full, { cacheBytes: 1 << 30 });
  try {
    const c = [...one.channels.values()].find((x) => x.topic.endsWith("odom/out"))!;
    await one.message(c.id, 3);
    await Promise.all([two.message(c.id, 3), two.message(c.id, 3)]);
    assert.ok(one.cachedBytes > 0);
    assert.equal(two.cachedBytes, one.cachedBytes);
  } finally {
    await one.close();
    await two.close();
  }
});

test("a point cloud's fields, and even sampling above the limit", () => {
  const n = 10;
  const data = new Uint8Array(n * 16);
  const v = new DataView(data.buffer);
  for (let i = 0; i < n; i++) [i, 0 - i, 2 * i, 100 + i].forEach((x, k) => v.setFloat32(i * 16 + k * 4, x, true));
  const f = (name: string, offset: number, datatype = 7) => ({ name, offset, datatype, count: 1 });
  const c: Cloud = {
    height: 1,
    width: n,
    fields: [f("x", 0), f("y", 4), f("z", 8), f("intensity", 12)],
    is_bigendian: false,
    point_step: 16,
    row_step: 160,
    data,
  };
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
  assert.deepEqual([...some.color!], [0, 4, 10, 14]); // points 0, 2, 5, 7
  assert.equal((cloudPoints(c, "") as { color?: unknown }).color, undefined);
  assert.match((cloudPoints({ ...c, is_bigendian: true }) as { error: string }).error, /big-endian/);
  assert.match(
    (cloudPoints({ ...c, fields: [f("x", 0, 5), f("y", 4), f("z", 8)] }) as { error: string }).error,
    /x is INT32/,
  );
  assert.match((cloudPoints({ ...c, fields: [f("x", 0)] }) as { error: string }).error, /no y, z field/);
  // A field past its point's end is told, not a RangeError on the last points
  assert.match(
    (cloudPoints({ ...c, fields: [f("x", 0), f("y", 4), f("z", 14)] }) as { error: string }).error,
    /z at byte 14 does not fit in a point of 16 bytes/,
  );
});

test("the panels' frames from sensors.mcap: images, clouds, the tree, json, curves", async () => {
  const r = await Replay.open([sensors]);
  try {
    assert.deepEqual(kindsFor("sensor_msgs/msg/Image"), ["message", "image"]);
    assert.deepEqual(kindsFor("sensor_msgs/PointCloud2"), ["message", "cloud"]);
    // A raw image comes in its own channels; as the page makes it RGBA
    const rgb = (await frameAt(r, "image", "/cam/rgb", ms(600))).frame;
    assert.ok(rgb.kind === "image" && rgb.image?.kind === "pixels" && rgb.image.channels === 3);
    const rgba = pixelsToRgba(rgb.image);
    assert.ok(rgba.kind === "rgba");
    assert.deepEqual([rgba.width, rgba.height, rgb.frameId, rgb.at, rgb.stamp], [4, 3, "cam", 500e6, 500e6]);
    assert.deepEqual([...rgba.rgba.slice(4 * 5, 4 * 6)], [80, 100, 255, 255]); // x 1, y 1 of frame 1
    const depth = (await frameAt(r, "image", "/cam/depth", ms(0))).frame;
    assert.ok(depth.kind === "image" && depth.image?.kind === "pixels" && depth.image.channels === 1);
    assert.deepEqual(depth.image.range, [1000, 2100]);
    const png = (await frameAt(r, "image", "/cam/png", ms(0))).frame;
    assert.ok(png.kind === "image" && png.image?.kind === "compressed");
    assert.equal(png.image.mime, "image/png");
    for (const topic of ["/lidar/points", "/lidar/points64"]) {
      const c = (await frameAt(r, "cloud", topic, ms(999))).frame;
      assert.ok(c.kind === "cloud" && c.cloud?.kind === "points", topic);
      assert.deepEqual(
        [c.cloud.count, c.cloud.colorField, c.cloud.range, [...c.cloud.xyz.slice(3, 6)]],
        [20, "intensity", [0, 19], [1, 0.5, 1]],
        topic,
      );
    }
    // The same message again: the same key (nothing to send)
    const a = await frameAt(r, "message", "/pose", ms(120)),
      b = await frameAt(r, "message", "/pose", ms(149));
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
    assert.match(odd.kind === "message" ? (odd.error ?? "") : "", /no definition of odd_msgs\/msg\/Thing/);
    assert.equal(
      (await frameAt(r, "message", "/pose", ms(-5))).frame.kind === "message" &&
        (await frameAt(r, "message", "/pose", ms(-5))).key,
      "none",
    );
    // Curves: a topic decoded once for several fields; json fields too; what is not a number says so
    const s = await plotSeries(r, [
      { topic: "/pose", field: "pose.pose.position.x" },
      { topic: "/pose", field: "pose.covariance[35]" },
      { topic: "/stats", field: "blocks.nav.ticks" },
      { topic: "/pose", field: "header.frame_id" },
      { topic: "/pose", field: "pose.nope" },
      { topic: "/odd", field: "x" },
    ]);
    assert.equal(s[0]!.total, 21);
    assert.deepEqual([s[0]!.x[2], s[0]!.y[2], s[1]!.y[20]], [0.1, 0.2, -20]);
    assert.deepEqual([...s[2]!.y.slice(0, 3)], [0, 10, 20]);
    assert.match(s[3]!.error ?? "", /header.frame_id is not a number/);
    assert.match(s[4]!.error ?? "", /pose.nope: not in any message of \/pose/);
    assert.match(s[5]!.error ?? "", /no definition/);
  } finally {
    await r.close();
  }
});

// ---- live ----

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
  const wire = Buffer.concat([
    Buffer.from('{"op":"a"}\n'),
    frameBytes(3, -5n, new Uint8Array([1, 2, 3])),
    Buffer.from('{"op":"b"}\n'),
  ]);
  for (const cut of [1, 5, 12, 20, wire.length - 1]) {
    const p = new FrameParser();
    const lines: string[] = [];
    const frames: { channel: number; logTime: bigint; data: number[] }[] = [];
    for (const part of [wire.subarray(0, cut), wire.subarray(cut)])
      p.push(
        Buffer.from(part),
        (l) => lines.push(l),
        (f) => frames.push({ channel: f.channel, logTime: f.logTime, data: [...f.data] }),
      );
    assert.deepEqual(lines, ['{"op":"a"}', '{"op":"b"}'], `cut at ${cut}`);
    assert.deepEqual(frames, [{ channel: 3, logTime: -5n, data: [1, 2, 3] }]);
  }
});

test("a frame whose length cannot be is said, not waited for", () => {
  const none = () => assert.fail("nothing can be read of it");
  const short = Buffer.from([0, 3, 0, 0, 0, 1, 2, 3]); // less than a frame's own header
  const huge = Buffer.from([0, 0xff, 0xff, 0xff, 0xff]);
  assert.equal(new FrameParser().push(short, none, none), false);
  assert.equal(new FrameParser().push(huge, none, none), false);
  const p = new FrameParser(); // also when it comes behind something whole, in pieces
  const lines: string[] = [];
  assert.equal(
    p.push(Buffer.from('{"op":"a"}\n\0'), (l) => lines.push(l), none),
    true,
  );
  assert.equal(
    p.push(short.subarray(1), (l) => lines.push(l), none),
    false,
  );
  assert.deepEqual(lines, ['{"op":"a"}']);
});

test("a message that comes in many pieces is whole once, with what follows it", () => {
  const big = new Uint8Array(5000).map((_, i) => i % 251);
  const wire = Buffer.concat([
    frameBytes(7, 9n, big),
    Buffer.from('{"op":"long ' + "x".repeat(300) + '"}\n'),
    frameBytes(8, 10n, new Uint8Array([4])),
    Buffer.from('{"op":"end"}\n'),
  ]);
  for (const step of [1, 3, 64, 4999, 5017]) {
    const p = new FrameParser();
    const got: string[] = [];
    for (let off = 0; off < wire.length; off += step)
      p.push(
        Buffer.from(wire.subarray(off, off + step)),
        (l) => got.push(l.length > 20 ? `line ${l.length}` : l),
        (f) => got.push(`frame ${f.channel} ${f.logTime} ${f.data.length} ${f.data[f.data.length - 1]}`),
      );
    assert.deepEqual(got, ["frame 7 9 5000 230", "line 314", "frame 8 10 1 4", '{"op":"end"}'], `pieces of ${step}`);
  }
});

test("a frame made of pieces is its own buffer, its data only, as one that came whole", () => {
  const big = new Uint8Array(70_000).map((_, i) => (i * 7) % 253);
  const wire = Buffer.concat([frameBytes(2, 42n, big), frameBytes(3, 43n, new Uint8Array([9, 8]))]);
  for (const step of [5, 17, 18, 4096, 65536, 70_016, 70_017]) {
    const p = new FrameParser();
    const got: { channel: number; logTime: bigint; data: Uint8Array }[] = [];
    for (let off = 0; off < wire.length; off += step)
      p.push(
        Buffer.from(wire.subarray(off, off + step)),
        () => {},
        (f) => got.push(f),
      );
    assert.equal(got.length, 2, `pieces of ${step}`);
    assert.deepEqual(
      [got[0]!.channel, got[0]!.logTime, got[1]!.channel, got[1]!.logTime, [...got[1]!.data]],
      [2, 42n, 3, 43n, [9, 8]],
    );
    assert.ok(Buffer.from(got[0]!.data).equals(Buffer.from(big)), `pieces of ${step}`);
    // Not a view of something larger: kept in the window, it holds no more than itself
    assert.deepEqual([got[0]!.data.byteOffset, got[0]!.data.buffer.byteLength], [0, big.length]);
  }
});

test("frames are written where they are kept as they come, nothing kept of what was read (one buffer, read into again)", () => {
  const big = new Uint8Array(100_000).map((_, i) => (i * 13) % 251);
  const wire = Buffer.concat([
    Buffer.from('{"op":"channel","id":5}\n'),
    frameBytes(5, 1n, big),
    frameBytes(6, 2n, new Uint8Array(0)),
    Buffer.from('{"op":"' + "y".repeat(5000) + '"}\n'),
    frameBytes(5, 3n, new Uint8Array([7, 7, 7])),
    Buffer.from("x\n"),
  ]);
  for (const step of [1, 2, 7, 16, 17, 4096, 65536, wire.length]) {
    const kept = new Map<number, Uint8Array>(),
      asked: string[] = [];
    const p = new FrameParser((channel, n) => {
      asked.push(`${channel}:${n}`);
      if (channel !== 5) return undefined;
      const d = new Uint8Array(n);
      kept.set(d.length, d);
      return d;
    });
    const read = Buffer.alloc(step),
      got: string[] = [];
    for (let off = 0; off < wire.length; off += step) {
      const n = wire.copy(read, 0, off, off + step); // the same buffer every time, as the socket reads into it
      assert.equal(
        p.push(
          read.subarray(0, n),
          (l) => got.push(l.length > 30 ? `line ${l.length}` : l),
          (f) => got.push(`frame ${f.channel} ${f.logTime} ${f.data.length} ${f.data === kept.get(f.data.length)}`),
        ),
        true,
      );
      read.fill(0xee); // what was read is gone
    }
    assert.deepEqual(
      got,
      ['{"op":"channel","id":5}', "frame 5 1 100000 true", "frame 6 2 0 false", "line 5009", "frame 5 3 3 true", "x"],
      `reads of ${step}`,
    );
    assert.deepEqual(asked, ["5:100000", "6:0", "5:3"]);
    assert.ok(Buffer.from(kept.get(100_000)!).equals(Buffer.from(big)), `reads of ${step}`);
  }
});

test("a large-message channel keeps its messages in a ring of its budget: aligned, the oldest written over first", async () => {
  const budget = 256 * 1024;
  const file = new LiveFile("live:ring", { channel: budget, total: 4 * budget });
  const chan = (id: number, topic: string, trace = false): StreamChannel => ({
    id,
    box: "b",
    pid: 1,
    kind: trace ? "trace" : "output",
    name: topic,
    trace,
    block: "cam",
    port: trace ? "_trace" : topic.split("/").pop()!,
    topic,
    type: "sensor_msgs/msg/Image",
    schema: "",
    encoding: "cdr",
  });
  const cam = file.addChannel(chan(1, "/fw/tap/b/cam/left"));
  // Not in a ring: a trace's, and small ones
  assert.equal(file.slot(file.addChannel(chan(2, "/fw/tap/b/cam/_trace", true)), RING_MIN), undefined);
  assert.equal(file.slot(cam, RING_MIN - 1), undefined);
  assert.equal(file.slot(cam, budget + 1), undefined); // more than its budget: not kept anyway
  // Sizes that do not divide the ring, nor 8: it goes round many times
  const sizes = [40_001, 70_000, 33_333, 90_007, 65_536, 50_000];
  const kept: { t: bigint; size: number }[] = [];
  for (let k = 0; k < 60; k++) {
    const size = sizes[k % sizes.length];
    const d = file.slot(cam, size!)!;
    assert.ok(d && d.length === size && d.buffer === cam.ring && d.byteOffset % 8 === 0, `message ${k}`);
    d.fill(k + 1);
    file.append(cam, { channel: 1, logTime: BigInt(k), data: d });
    kept.push({ t: BigInt(k), size });
    // What is kept: the newest, intact, within the budget; what went is the oldest
    let bytes = 0;
    for (let p = 0; p < cam.length; p++) {
      const m = await file.message(cam.info.id, p);
      assert.ok(
        m.data.every((x) => x === Number(m.logTime) + 1),
        `message ${m.logTime} intact after ${k}`,
      );
      bytes += m.data.length;
    }
    assert.ok(bytes <= budget);
    assert.equal(cam.timeAt(cam.length - 1), BigInt(k));
    assert.equal(cam.timeAt(0), BigInt(k - cam.length + 1), "the oldest went first");
    assert.equal(file.messages + file.dropped, k + 1);
    assert.equal(file.start, cam.timeAt(0));
  }
  assert.ok(cam.length >= 3 && file.dropped > 40);
  // Rings no more than the total budget in all: past it, arrays of their own
  for (let id = 3; id < 6; id++) assert.ok(file.slot(file.addChannel(chan(id, `/fw/tap/b/cam/c${id}`)), RING_MIN));
  assert.equal(file.slot(file.addChannel(chan(6, "/fw/tap/b/cam/c6")), RING_MIN), undefined);
});

test("a compressed image goes to the page in a buffer of its own, not the one it is a view of", () => {
  const ring = new Uint8Array(1000);
  const f = compressedImage({ format: "png", data: ring.subarray(100, 300) });
  assert.ok(f.kind === "compressed");
  assert.deepEqual([f.data.byteOffset, f.data.byteLength, f.data.buffer.byteLength], [0, 200, 200]);
  const own = new Uint8Array(50);
  assert.equal((compressedImage({ format: "jpeg", data: own }) as { data: Uint8Array }).data, own);
});

test("a panel's topic is streamed again from a box that restarted (another pid)", async () => {
  const { EventEmitter } = await import("node:events");
  const tappable = [
    { kind: "output" as const, name: "cam.left", topic: "/fw/tap/main/cam/left", type: "sensor_msgs/msg/Image" },
  ];
  const box = (pid: number) => ({ box: "main", pid, graph: "g.graph.yaml", sha256: "", launch_pid: null, tappable });
  const watched: string[] = [];
  const stream = new (class extends EventEmitter {
    list: ReturnType<typeof box>[] = [];
    connected = true;
    boxes() {
      return this.list;
    }
    want() {}
    addSlot() {
      return { dispose() {} };
    }
    async watch(pid: number, kind: string, name: string) {
      watched.push(`${pid} ${kind} ${name}`);
      return undefined;
    }
    unwatch() {}
    up(pids: number[]) {
      this.list = pids.map(box);
      this.emit("boxes", this.list);
    }
  })();
  const live = new LiveSession(stream as unknown as AgentStream, "g.graph.yaml", { channel: 1 << 20, total: 1 << 20 });
  // Asked for before any box streams it: watched once one does
  assert.match((await live.watchTopic("/fw/tap/main/cam/left"))!, /no running box/);
  stream.up([100]);
  stream.up([]); // the box ended, then came again
  stream.up([200]);
  await new Promise((r) => setImmediate(r));
  assert.deepEqual(watched, ["100 output cam.left", "200 output cam.left"]);
  // No panel shows it any more: a box that comes after does not stream it
  live.releaseTopic("/fw/tap/main/cam/left");
  stream.up([300]);
  await new Promise((r) => setImmediate(r));
  assert.deepEqual(watched, ["100 output cam.left", "200 output cam.left"]);
  live.dispose();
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
      const port = parts[parts.length - 1]!;
      const sc: StreamChannel = {
        id: x.c,
        box: parts[3]!,
        pid: 1,
        kind: "output",
        name: info.topic,
        trace: /^_(trace|checkpoint|tree_info)$/.test(port),
        block: parts[parts.length - 2]!,
        port,
        topic: info.topic,
        type: info.schemaName,
        schema: info.schemaData,
        encoding: "cdr",
      };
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
  const traceBytes = [...whole.channels.values()]
    .filter((c) => /_(trace|checkpoint)$/.test(c.topic))
    .reduce((a, c) => a + c.count, 0);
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
    if (b.bt.events.length === all.block(b.id)!.bt.events.length) continue; // within its budget: as it came
    trimmed++;
    // What is left starts at a checkpoint, and still knows the tree
    const first = b.bt.events.find((e) => e.kind !== "info");
    assert.equal(first?.kind, "checkpoint", b.id);
    assert.ok(
      b.bt.events.some((e) => e.kind === "info"),
      b.id,
    );
    assert.ok(b.bt.stateAt(undefined).tree, b.id);
  }
  assert.ok(trimmed > 0);
  const tiny = await streamed(full, { channel: 1 << 30, total: 300 });
  assert.ok(tiny.size <= 300 || tiny.messages <= [...tiny.channels.values()].length * 2);
});

// Two blocks say the same of everything asked of them
function sameBlock(a: BtBlock, x: BtBlock, at: string) {
  assert.deepEqual(
    a.events.map((e) => [e.kind, e.stamp]),
    x.events.map((e) => [e.kind, e.stamp]),
    at,
  );
  assert.ok(
    a.events.every((e, i) => e.msg === x.events[i]!.msg),
    at,
  );
  assert.equal(a.origin, x.origin, at);
  assert.deepEqual(a.segments, x.segments, at);
  assert.deepEqual(a.gaps, x.gaps, at);
  assert.deepEqual(a.completions, x.completions, at);
  const shown = (t: { tick_seq: bigint; stamp: bigint; segment: number; known: boolean; clockBack: boolean }) => [
    t.tick_seq,
    t.stamp,
    t.segment,
    t.known,
    t.clockBack,
  ];
  assert.deepEqual(a.ticks.map(shown), x.ticks.map(shown), at);
  const times = new Set<bigint | undefined>([undefined, a.origin - 1n]);
  for (const t of a.ticks) times.add(t.stamp).add(t.stamp + 1n);
  for (const s of a.segments)
    times
      .add(s.start)
      .add(s.end)
      .add(s.start - 1n);
  for (const t of times) {
    assert.deepEqual(a.stateAt(t), x.stateAt(t), `${at} at ${t}`);
    if (t === undefined) continue;
    assert.equal(a.tickAt(t), x.tickAt(t), `${at} at ${t}`);
    assert.deepEqual([a.stepFrom(t, 1), a.stepFrom(t, -1)], [x.stepFrom(t, 1), x.stepFrom(t, -1)], `${at} at ${t}`);
    assert.deepEqual(
      [a.nextChange(0, t, 1), a.nextChange(0, t, -1)],
      [x.nextChange(0, t, 1), x.nextChange(0, t, -1)],
      `${at} at ${t}`,
    );
  }
}

// Made-up traces of a 3-node tree, as a window that drops them as LiveFile does: gaps, checkpoints that agree or
// not, activates, a clock that goes back, tree infos, traces that cannot be applied
test("a block kept up while its events come and go is the block made of what is left", () => {
  let seed = 12345;
  const rnd = (n: number) => {
    // mulberry32
    seed = (seed + 0x6d2b79f5) | 0;
    let t = Math.imul(seed ^ (seed >>> 15), 1 | seed);
    t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t;
    return Math.floor((((t ^ (t >>> 14)) >>> 0) / 4294967296) * n);
  };
  let kept = 0,
    made = 0,
    drops = 0;
  for (let run = 0; run < 60; run++) {
    const cur: BtEvent[] = []; // what is in the window
    const slots: BtEvent[] = []; // by number
    let first = 0,
      seq = 0n,
      stamp = 1000n;
    const store: BtEventStore = {
      get first() {
        return first;
      },
      get end() {
        return slots.length;
      },
      at: (n) => slots[n]!,
    };
    const status = () => [rnd(4), rnd(4), rnd(4)];
    const add = () => {
      const k = rnd(20);
      stamp += k === 0 ? -BigInt(rnd(30)) : BigInt(1 + rnd(10));
      let e: BtEvent;
      if (k === 1) {
        e = {
          kind: "info",
          stamp,
          msg: {
            block: "b",
            tree: `t${rnd(3)}`,
            sha256: "",
            path: ["a", "b", "c"],
            kind: ["x", "y", "z"],
            parent: [-1, 0, 0],
          },
        };
      } else if (k < 6) {
        const activate = rnd(12) === 0;
        if (activate) seq = 0n;
        const same = rnd(3) > 0; // agrees with nothing in particular: compared and counted either way
        e = {
          kind: "checkpoint",
          stamp,
          msg: {
            tick_seq: same ? seq : seq + 1n,
            stamp,
            reason: activate ? 0 : 1 + rnd(2),
            status: status(),
            result: status(),
            last_tick: [seq, 0n, seq],
            root_since: BigInt(rnd(2)),
          },
        };
      } else {
        seq += rnd(15) === 0 ? 2n : rnd(15) === 0 ? 0n : 1n; // a trace lost, one said twice
        const node = rnd(25) === 0 ? [7] : [0, 1, 2].filter(() => rnd(2));
        e = {
          kind: "trace",
          stamp,
          msg: {
            tick_seq: seq,
            stamp,
            node,
            status: node.map(() => rnd(4)),
            ticked: [0, 1, 2].filter(() => rnd(3) > 0),
          },
        };
      }
      cur.push(e);
      slots.push(e);
    };
    // The oldest goes, then what is before the next checkpoint; the only tree info left stays (LiveFile's #dropFrom)
    const dropOne = (): BtEvent | undefined => {
      const only = cur[0]?.kind === "info" && cur.filter((e) => e.kind === "info").length === 1;
      if (only && cur.length < 2) return undefined;
      const [gone] = cur.splice(only ? 1 : 0, 1);
      if (only) slots[first + 1] = slots[first]!;
      first++;
      return gone;
    };
    const oldest = () =>
      cur[0]?.kind === "info" && cur.filter((e) => e.kind === "info").length === 1 ? cur[1] : cur[0];
    const drop = () => {
      if (!dropOne()) return;
      while (oldest() && oldest()!.kind !== "checkpoint") dropOne();
    };
    let bt: BtBlock | undefined;
    for (let stepNo = 0; stepNo < 80; stepNo++) {
      for (let k = rnd(6); k > 0; k--) add();
      if (cur.length > 25) for (let k = rnd(3); k > 0; k--, drops++) drop();
      if (rnd(8) === 0)
        // nearly all of it at once: what is left begins at its last checkpoints
        for (let n = cur.length + 1; cur.length > 2 + rnd(3) && cur.length < n; drops++) {
          n = cur.length;
          drop();
        }
      if (!cur.length) continue;
      if (bt?.sync(store)) kept++;
      else {
        bt = new BtBlock("x", "b", store);
        made++;
      }
      sameBlock(bt, new BtBlock("x", "b", [...cur]), `run ${run}, step ${stepNo}`);
    }
  }
  assert.ok(kept > made * 5 && drops > 500, `${kept} kept, ${made} made, ${drops} drops`);
});

// The window read with nothing kept: every block made anew from its channels
function unkept(live: LiveFile): LiveFile {
  return new Proxy(live, {
    get: (t, k) => {
      if (k === "btEvents") return undefined;
      const v = Reflect.get(t, k, t);
      return typeof v === "function" ? v.bind(t) : v;
    },
  });
}

test("a live window's blocks kept up as it moves are what reading it again gives", async () => {
  const f = await McapFile.open(full);
  const all: { order: [number, number]; c: number; p: number }[] = [];
  for (const c of f.channels.values()) {
    const n = f.index.get(c.id)?.length ?? 0;
    for (let p = 0; p < n; p++) all.push({ order: f.fileOrder(c.id, p), c: c.id, p });
  }
  all.sort((a, b) => a.order[0] - b.order[0] || a.order[1] - b.order[1]);
  const msgs: { c: number; logTime: bigint; data: Uint8Array }[] = [];
  for (const x of all) {
    const m = await f.message(x.c, x.p);
    msgs.push({ c: x.c, logTime: m.logTime, data: m.data });
  }
  let kept = 0,
    compared = 0,
    dropped = 0;
  for (const channel of [300, 700, 2000, 1 << 30])
    for (const every of [1, 3, 7]) {
      const live = new LiveFile("live:test", { channel, total: 1 << 30 });
      const chans = new Map<number, ReturnType<LiveFile["addChannel"]>>();
      let r: Replay | undefined;
      let before = new Map<string, unknown>();
      let n = 0;
      for (let round = 0; round < 3; round++)
        // the recording three times over: its activates again, its clock back
        for (const m of msgs) {
          let ch = chans.get(m.c);
          if (!ch) {
            const info = f.channels.get(m.c)!;
            const parts = info.topic.split("/");
            const port = parts[parts.length - 1]!;
            const sc: StreamChannel = {
              id: m.c,
              box: parts[3]!,
              pid: 1,
              kind: "output",
              name: info.topic,
              trace: /^_(trace|checkpoint|tree_info)$/.test(port),
              block: parts[parts.length - 2]!,
              port,
              topic: info.topic,
              type: info.schemaName,
              schema: info.schemaData,
              encoding: "cdr",
            };
            chans.set(m.c, (ch = live.addChannel(sc)));
          }
          live.append(ch, { channel: m.c, logTime: m.logTime, data: m.data });
          if (++n % every) continue;
          if (!r) r = await Replay.fromFiles([live]);
          else await r.refresh();
          const ref = await Replay.fromFiles([unkept(live)]);
          const where = `budget ${channel}, every ${every}, message ${n}`;
          assert.deepEqual(
            r.blocks.map((b) => b.id),
            ref.blocks.map((b) => b.id),
            where,
          );
          assert.deepEqual([r.start, r.end], [ref.start, ref.end], where);
          for (const b of r.blocks) {
            const a = b.bt,
              x = ref.block(b.id)!.bt;
            if (before.get(b.id) === a) kept++;
            sameBlock(a, x, `${where}, ${b.id}`);
            compared++;
          }
          before = new Map(r.blocks.map((b) => [b.id, b.bt]));
        }
      dropped += live.dropped;
    }
  await f.close();
  // It was kept up (not made again each time), also while the window dropped
  assert.ok(compared > 100 && kept > compared / 2 && dropped > 0, `${kept} of ${compared}, ${dropped} dropped`);
});

// What fw_agent and a box really send (fw/tests/fixtures/agent_messages.json, written by fw/tests/test_agent.cpp)
// against the types written here by hand. Record<keyof T, ...> makes each list below the type's own fields: a field
// added to a type must be added here (npm run typecheck says so), and then be in what C++ sends.
type Shape = string | Shape[] | { [key: string]: Shape };
const agentMessages = JSON.parse(
  fs.readFileSync(path.resolve(__dirname, "../../../tests/fixtures/agent_messages.json"), "utf8"),
) as Record<string, Shape>;
const kindOf = (s: Shape | undefined) =>
  s === undefined ? "missing" : typeof s === "string" ? s : Array.isArray(s) ? "array" : "object";
function at(where: string): Shape {
  let s: Shape | undefined = agentMessages;
  for (const step of where.split("/"))
    s = step === "[]" ? (s as Shape[] | undefined)?.[0] : (s as { [key: string]: Shape } | undefined)?.[step];
  assert.ok(
    s !== undefined,
    `${where}: not in agent_messages.json (an empty list there has no item to compare: fw/tests/test_agent.cpp makes the messages)`,
  );
  return s;
}
function sentAs(type: string, declared: Record<string, string>, where: string) {
  const sent = at(where) as { [key: string]: Shape };
  for (const [field, kind] of Object.entries(declared))
    assert.equal(
      kindOf(sent[field]),
      kind,
      `${type}.${field} is ${kind} here, but ${where} of what fw_agent sends has it as ${kindOf(sent[field])}: ` +
        "one of the two changed (C++: fw/tools/fw_agent.cpp, fw/src/agent.cpp, fw/src/stats_json.cpp)",
    );
}

test("the agent's messages are what the viewer's types say", () => {
  // period: only a resource has it, and the fixture's graph has none
  const tappable: Record<Exclude<keyof Tappable, "period">, string> = {
    kind: "string",
    name: "string",
    topic: "string",
    type: "string",
  };
  sentAs("Tappable", tappable, "tappable/items/[]");
  sentAs("Tappable", tappable, "subscribe (reply)/boxes/[]/tappable/[]");
  const box: Record<keyof LiveBox, string> = {
    box: "string",
    pid: "number",
    graph: "string",
    sha256: "string",
    launch_pid: "number",
    session: "string",
    tappable: "array",
  };
  sentAs("LiveBox", box, "box_up/info");
  sentAs("LiveBox", box, "subscribe (reply)/boxes/[]");
  const channel: Record<keyof StreamChannel, string> = {
    id: "number",
    box: "string",
    pid: "number",
    kind: "string",
    name: "string",
    trace: "boolean",
    block: "string",
    port: "string",
    topic: "string",
    type: "string",
    schema: "string",
    encoding: "string",
  };
  sentAs("StreamChannel", channel, "channel");
});

// A live window's curves kept up refresh after refresh (LivePlots) and its quick density are what reading the whole
// window again gives, also once messages leave it (its budget) and with a field that is not a number
test("a live window's curves and density kept up as it moves are what reading it again gives", async () => {
  const f = await McapFile.open(sensors);
  const pose = [...f.channels.values()].find((c) => c.topic === "/pose")!;
  const msgs = [];
  for (let p = 0; p < pose.count; p++) msgs.push(await f.message(pose.id, p));
  await f.close();
  const per = msgs.reduce((a, m) => Math.max(a, m.data.length), 0);
  const live = new LiveFile("live:test", { channel: per * 15, total: 1 << 30 }); // keeps about 15
  const sc = (topic: string): StreamChannel => ({
    id: 1,
    box: "b",
    pid: 1,
    kind: "output",
    name: topic,
    trace: false,
    block: "x",
    port: "pose",
    topic,
    type: pose.schemaName,
    schema: pose.schemaData,
    encoding: "cdr",
  });
  const a = live.addChannel(sc("/fw/tap/b/x/pose")),
    b = live.addChannel(sc("/fw/tap/b/y/pose"));
  const r = await Replay.fromFiles([live]);
  const plots = new LivePlots(r);
  const want = [
    { topic: "/fw/tap/b/x/pose", field: "pose.pose.position.x" },
    { topic: "/fw/tap/b/x/pose", field: "header.frame_id" },
    { topic: "/fw/tap/b/y/pose", field: "pose.pose.orientation.w" },
    { topic: "/fw/tap/b/none", field: "x" },
  ];
  let t = 1762862400n * 1000000000n;
  for (let round = 0; round < 12; round++) {
    for (let k = 0; k < 1 + (round % 4); k++) {
      // a few each refresh, b less often
      const m = msgs[(round * 3 + k) % msgs.length];
      t += 7000000n + BigInt(k) * 1000n;
      live.append(a, { channel: 1, logTime: t, data: m!.data });
      if (k % 2 === 0) live.append(b, { channel: 1, logTime: t + 3n, data: m!.data });
    }
    await r.refresh();
    const got = await plots.series(want),
      expected = await plotSeries(r, want);
    for (let i = 0; i < want.length; i++) {
      assert.deepEqual(
        { ...got[i], x: [...got[i]!.x], y: [...got[i]!.y] },
        { ...expected[i], x: [...expected[i]!.x], y: [...expected[i]!.y] },
        `round ${round}: ${want[i]!.topic} ${want[i]!.field}`,
      );
    }
    for (const c of r.channels()) {
      const quick = r.density(c.file, c.info.id, 600);
      const slow = Replay.prototype.density.call(
        { start: r.start, end: r.end },
        { index: c.file.index } as never,
        c.info.id,
        600,
      );
      assert.deepEqual(quick, slow, `round ${round}: density of ${c.info.topic}`);
    }
  }
  assert.ok(live.dropped > 0, "messages left the window");
});

test("an image made smaller for its panel: each k × k pixels their mean, the edge's of what is there", () => {
  // 3 × 3 rgb8, k = 2: blocks of 4, 2, 2 and 1 pixels
  const bytes: number[] = [];
  for (let i = 0; i < 9; i++) bytes.push(i * 10, 100 + i, 200);
  const f = imageToRgba(
    { height: 3, width: 3, encoding: "rgb8", is_bigendian: 0, step: 9, data: Uint8Array.from(bytes) },
    2,
  );
  assert.ok(f.kind === "rgba");
  assert.deepEqual([f.width, f.height, f.of], [2, 2, [3, 3]]);
  const px = (i: number) => [i * 10, 100 + i, 200];
  const mean = (...is: number[]) => [0, 1, 2].map((c) => Math.round(is.reduce((a, i) => a + px(i)[c]!, 0) / is.length));
  const got = [...f.rgba];
  for (const [o, is] of [
    [0, [0, 1, 3, 4]],
    [1, [2, 5]],
    [2, [6, 7]],
    [3, [8]],
  ] as const) {
    assert.deepEqual(
      got.slice(o * 4, o * 4 + 3).map((x, c) => Math.abs(x - mean(...is)[c]!) <= 1),
      [true, true, true],
      `block ${o}`,
    );
    assert.equal(got[o * 4 + 3], 255);
  }
  // A 16-bit one: the means scaled by their own range; a float one's NaN left out of its block's mean
  const m16 = imageToRgba(
    {
      height: 1,
      width: 4,
      encoding: "mono16",
      is_bigendian: 0,
      step: 8,
      data: new Uint8Array(Uint16Array.from([10, 20, 30, 50]).buffer),
    },
    2,
  );
  assert.deepEqual(m16.kind === "rgba" && [m16.width, m16.range], [2, [15, 40]]);
  const f32 = imageToRgba(
    {
      height: 1,
      width: 4,
      encoding: "32FC1",
      is_bigendian: 0,
      step: 16,
      data: new Uint8Array(Float32Array.from([1, NaN, NaN, NaN]).buffer),
    },
    2,
  );
  assert.deepEqual(f32.kind === "rgba" && [f32.range, [...f32.rgba.slice(4, 8)]], [
    [1, 1],
    [0, 0, 0, 255],
  ]);
  // k = 1 is the image as it is
  const one = imageToRgba(
    { height: 3, width: 3, encoding: "rgb8", is_bigendian: 0, step: 9, data: Uint8Array.from(bytes) },
    1,
  );
  assert.ok(one.kind === "rgba" && one.width === 3 && one.of === undefined);
  // As large as the panel shows it or larger; zoomed in or not told, as it is
  assert.equal(imageScale(1920, 1080, { width: 800, height: 450 }), 2);
  assert.equal(imageScale(1920, 1080, { width: 400, height: 900 }), 4); // the width decides: 1920 / 400
  assert.equal(imageScale(640, 480, { width: 1000, height: 800 }), 1);
  assert.equal(imageScale(1920, 1080, { width: 400, height: 200, full: true }), 1);
  assert.equal(imageScale(1920, 1080, undefined), 1);
});

test("a cloud packed for the page is its points again within a step, without those that are not finite", () => {
  const n = 1000;
  const xyz = new Float32Array(n * 3),
    color = new Float32Array(n);
  for (let i = 0; i < n; i++) {
    xyz.set([Math.sin(i) * 80, Math.cos(i) * 60, (i % 37) * 0.1], i * 3);
    color[i] = i % 255;
  }
  xyz[5 * 3] = NaN;
  xyz[9 * 3 + 2] = Infinity;
  color[3] = NaN;
  const c = {
    kind: "points" as const,
    xyz,
    color,
    colorField: "intensity",
    fields: ["intensity"],
    count: n,
    total: 5000,
    range: [0, 254] as [number, number],
  };
  const packed = packCloud(c);
  assert.ok(packed.kind === "packed" && packed.q && !packed.xyz);
  assert.ok(packed.q.byteLength + packed.color!.byteLength <= (n * 16) / 2);
  const back = unpackCloud(packed);
  assert.ok(back.kind === "points");
  assert.deepEqual([back.count, back.total, back.colorField, back.range], [n - 2, 5000, "intensity", [0, 254]]);
  const kept = [...Array(n).keys()].filter((i) => i !== 5 && i !== 9);
  kept.forEach((i, j) => {
    for (let a = 0; a < 3; a++)
      assert.ok(Math.abs(back.xyz[j * 3 + a]! - xyz[i * 3 + a]!) <= packed.step[a]!, `point ${i} axis ${a}`);
    if (Number.isFinite(color[i])) assert.ok(Math.abs(back.color![j]! - color[i]!) <= packed.colorStep, `colour ${i}`);
  });
  // Wider than steps of 1 cm keep: the positions as they are
  const wide = packCloud({
    ...c,
    xyz: Float32Array.from([0, 0, 0, 2000, 1, 1]),
    color: undefined,
    count: 2,
    range: undefined,
  });
  assert.ok(wide.kind === "packed" && wide.xyz && !wide.q);
  const wb = unpackCloud(wide);
  assert.deepEqual(wb.kind === "points" && [...wb.xyz], [0, 0, 0, 2000, 1, 1]);
});

test("a live curve kept on the page from its updates is what reading it whole gives", async () => {
  const f = await McapFile.open(sensors);
  const pose = [...f.channels.values()].find((c) => c.topic === "/pose")!;
  const msgs = [];
  for (let p = 0; p < pose.count; p++) msgs.push(await f.message(pose.id, p));
  await f.close();
  const per = msgs.reduce((a, m) => Math.max(a, m.data.length), 0);
  const live = new LiveFile("live:test", { channel: per * 15, total: 1 << 30 });
  const sc = (topic: string): StreamChannel => ({
    id: 1,
    box: "b",
    pid: 1,
    kind: "output",
    name: topic,
    trace: false,
    block: "x",
    port: "pose",
    topic,
    type: pose.schemaName,
    schema: pose.schemaData,
    encoding: "cdr",
  });
  const a = live.addChannel(sc("/fw/tap/b/x/pose"));
  const r = await Replay.fromFiles([live]);
  const plots = new LivePlots(r);
  let want = [{ topic: "/fw/tap/b/x/pose", field: "pose.pose.position.x" }];
  const sent = new Map<string, SentCurve>();
  let page: Series[] = [];
  let t = 1762862400n * 1000000000n,
    updates = 0,
    wholes = 0;
  for (let round = 0; round < 14; round++) {
    for (let k = 0; k < 1 + (round % 4); k++) {
      t += 7000000n;
      live.append(a, { channel: 1, logTime: t, data: msgs[(round * 3 + k) % msgs.length]!.data });
    }
    if (round === 6) want = [...want, { topic: "/fw/tap/b/x/pose", field: "pose.pose.position.y" }]; // a line added: kept anew
    if (round === 10) page = []; // the page reloaded: the host is told to send it whole
    if (round === 10) sent.clear();
    await r.refresh();
    const got = await plots.updates(want, sent);
    updates += got.filter((s) => s.at !== undefined).length;
    wholes += got.filter((s) => s.at === undefined).length;
    page = got.map((s, i) => mergeSeries(page[i], s)!);
    const expected = await plotSeries(r, want);
    for (let i = 0; i < want.length; i++) {
      assert.ok(page[i], `round ${round}: merged`);
      assert.equal(page[i]!.x.length, expected[i]!.x.length, `round ${round}: points of ${want[i]!.field}`);
      page[i]!.x.forEach((v, j) =>
        assert.ok(Math.abs(v - expected[i]!.x[j]!) < 1e-9, `round ${round}: x[${j}] of ${want[i]!.field}`),
      );
      assert.deepEqual([...page[i]!.y], [...expected[i]!.y], `round ${round}: y of ${want[i]!.field}`);
      assert.equal(page[i]!.total, expected[i]!.total);
    }
  }
  assert.ok(live.dropped > 0, "points left the window");
  assert.ok(updates >= 10 && wholes >= 4, `${updates} updates, ${wholes} whole`);
  // An update that does not follow what the page has is not merged
  const x = Float64Array.of(1),
    y = Float64Array.of(2);
  const kept: Series = {
    topic: "t",
    field: "f",
    x: Float64Array.of(0, 1),
    y: Float64Array.of(0, 1),
    total: 2,
    start: 10,
  };
  assert.equal(mergeSeries(kept, { topic: "t", field: "f", x, y, total: 3, start: 10, at: 13 }), undefined); // a gap
  assert.equal(mergeSeries(undefined, { topic: "t", field: "f", x, y, total: 1, start: 0, at: 0 }), undefined);
  assert.deepEqual([...mergeSeries(kept, { topic: "t", field: "f", x, y, total: 2, start: 11, at: 12 })!.x], [1, 1]);
});

test("a raw image is sent in its own channels, a byte each, its rows without their padding", () => {
  const w = 5,
    h = 3;
  const of = (encoding: string, b: number, step = w * b) => {
    const data = new Uint8Array(step * h).map((_, i) => (i * 7) & 255);
    return { height: h, width: w, encoding, is_bigendian: 0, step, data };
  };
  for (const [enc, b, channels, bgr] of [
    ["rgb8", 3, 3, false],
    ["bgr8", 3, 3, true],
    ["bgra8", 4, 4, true],
    ["mono8", 1, 1, false],
    ["mono16", 2, 1, false],
    ["16UC1", 2, 1, false],
    ["32FC1", 4, 1, false],
  ] as const) {
    for (const step of [w * b, w * b + 3]) {
      // padded rows too
      const m = of(enc, b, step);
      const px = imagePixels(m);
      assert.ok(px.kind === "pixels", enc);
      assert.deepEqual([px.channels, px.bgr, px.data.length], [channels, bgr, w * h * channels], `${enc} step ${step}`);
      // What the page draws is what RGBA made here would be
      assert.deepEqual(pixelsToRgba(px), imageToRgba(m), `${enc} step ${step}`);
      if (b === 1 || b === 3)
        for (let y = 0; y < h; y++)
          assert.deepEqual(
            [...px.data.subarray(y * w * b, (y + 1) * w * b)],
            [...m.data.subarray(y * step, y * step + w * b)],
          );
    }
  }
  // A 1280×720 bgr8 frame: 2.8 MB, a quarter of that at k = 2 (RGBA was 3.7 MB)
  const big = {
    height: 720,
    width: 1280,
    encoding: "bgr8",
    is_bigendian: 0,
    step: 3840,
    data: new Uint8Array(3840 * 720),
  };
  const half = imagePixels(big, imageScale(1280, 720, { width: 640, height: 400 }));
  assert.ok(half.kind === "pixels");
  assert.deepEqual([half.width, half.height, half.data.length, half.of], [640, 360, 640 * 360 * 3, [1280, 720]]);
});

test("a SKIPPED entry in a trace: what the node returned, its status unchanged", () => {
  const info: BtEvent = {
    kind: "info",
    stamp: 0n,
    msg: {
      block: "nav",
      tree: "t",
      sha256: "",
      path: ["s", "s/f", "s/b"],
      kind: ["Sequence", "ForceSuccess", "b"],
      parent: [-1, 0, 0],
    },
  };
  const cp = (tick: bigint, status: number[], result: number[], last: bigint[], reason: number): BtEvent => ({
    kind: "checkpoint",
    stamp: 100n + tick,
    msg: { tick_seq: tick, stamp: 100n + tick, reason, status, result, last_tick: last, root_since: 0n },
  });
  const tr = (tick: bigint, changes: [number, number][], ticked: number[]): BtEvent => ({
    kind: "trace",
    stamp: 100n + tick,
    msg: {
      tick_seq: tick,
      stamp: 100n + tick,
      node: changes.map((c) => c[0]),
      status: changes.map((c) => c[1]),
      ticked,
    },
  });
  const b = new BtBlock("box", "nav", [
    info,
    cp(0n, [IDLE, IDLE, IDLE], [IDLE, IDLE, IDLE], [0n, 0n, 0n], 0),
    tr(
      1n,
      [
        [0, RUNNING],
        [1, RUNNING],
        [1, SKIPPED],
        [2, SUCCESS],
        [0, SUCCESS],
        [0, IDLE],
        [1, IDLE],
        [2, IDLE],
      ],
      [0, 1, 2],
    ),
    cp(1n, [IDLE, IDLE, IDLE], [SUCCESS, SKIPPED, SUCCESS], [1n, 1n, 1n], 1),
    tr(
      2n,
      [
        [1, RUNNING],
        [1, SKIPPED],
      ],
      [0, 1],
    ),
  ]);
  let s = b.stateAt(101n);
  assert.equal(s.mismatched, 0);
  assert.equal(s.checked, 1);
  assert.deepEqual(s.result, [SUCCESS, SKIPPED, SUCCESS]);
  s = b.stateAt();
  assert.deepEqual(s.status, [IDLE, RUNNING, IDLE]);
  assert.equal(s.result[1], SKIPPED);
  assert.equal(b.nextChange(1, 100n), 101n);
});

// Playing for `seconds` from `from` ms, the host's messages 40 ms apart and each `delay` late (in order, as TCP has
// them); what the page draws every 33 ms: [when, the cursor in ms]
function played(
  delay: (sentAt: number) => number,
  seconds: number,
  speed = 1,
  end = 1e15,
  stop = Infinity,
): [number, number][] {
  const clock = new PlayClock(),
    came: { at: number; t: number }[] = [];
  let free = 0;
  for (let h = 0; h < Math.min(stop, seconds * 1000); h += 40)
    came.push({ at: (free = Math.max(free, h + delay(h))), t: h * speed * 1e6 });
  const out: [number, number][] = [];
  for (let now = 0, i = 0; now < seconds * 1000; now += 33) {
    for (; i < came.length && came[i]!.at <= now; i++)
      clock.receive({ t: came[i]!.t, playing: true, speed, run: 1 }, came[i]!.at);
    if (i) out.push([now, clock.at(now, end) / 1e6]);
  }
  return out;
}
const steps = (xs: [number, number][]) => xs.slice(1).map((x, i) => x[1] - xs[i]![1]);

test("playing over a connection that stalls: the page's cursor goes on evenly", () => {
  let n = 7;
  const rand = () => (n = (n * 48271) % 2147483647) / 2147483647;
  // 30 ms of jitter, and every 3 s nothing for half a second
  const stalls = (h: number) => 20 + 30 * rand() + (h % 3000 < 500 ? 500 - (h % 3000) : 0);
  for (const speed of [0.25, 1, 8]) {
    const drawn = played((h) => stalls(h + 2000), 30, speed);
    const s = steps(drawn).map((x) => x / speed);
    assert.ok(
      Math.min(...s) > 29 && Math.max(...s) < 37,
      `${speed}x: steps of ${Math.min(...s)} to ${Math.max(...s)} ms for 33 ms`,
    );
    const [at, t] = drawn[drawn.length - 1]!;
    assert.ok(Math.abs(at - 20 - t / speed) < 25, `${speed}x: ${at - t / speed} ms behind the host`);
  }
});

test("the page's cursor: latency that grew, a lost connection, the end, moves by hand", () => {
  // From 5 s on every message is 200 ms later: followed within some seconds, and never backwards
  const later = played((h) => (h < 5000 ? 20 : 220), 20);
  assert.ok(Math.min(...steps(later)) > 0);
  const [at, t] = later[later.length - 1]!;
  assert.ok(Math.abs(at - 220 - t) < 5, `${at - t} ms behind the host`);
  // Nothing more from 1 s on: it waits, 2 s later
  const lost = played(() => 20, 10, 1, 1e15, 1000);
  assert.ok(lost[lost.length - 1]![1] < 3000);
  // Back after 6 s: there at once
  const back = played((h) => (h > 1000 && h < 7000 ? 7000 - h : 20), 9);
  assert.ok(back.filter(([x]) => x > 7100).every(([x, y]) => Math.abs(x - 20 - y) < 45));
  // Not past the end
  assert.equal(Math.max(...played(() => 20, 5, 1, 2e9).map((x) => x[1])), 2000);
  const c = new PlayClock();
  c.receive({ t: 5e9, playing: true, speed: 1, run: 1 }, 0);
  c.receive({ t: 5.04e9, playing: true, speed: 1, run: 1 }, 40);
  c.receive({ t: 4.9e9, playing: true, speed: 1, run: 2 }, 50); // a small move back is no late message
  assert.equal(c.at(50, 1e12), 4.9e9);
  c.receive({ t: 4.95e9, playing: false, speed: 1, run: 2 }, 100); // paused: where the host says
  assert.equal(c.at(900, 1e12), 4.95e9);
});
