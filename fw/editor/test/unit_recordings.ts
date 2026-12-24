// The recordings an mcap driver can play: finding them, naming them in a graph, copying one into bags/, their topics
import assert from "node:assert/strict";
import * as fs from "node:fs";
import * as os from "node:os";
import * as path from "node:path";
import test from "node:test";
import { bagFile, bagUri, copyToBags, listRecordings, playable, readTopics, sizeText } from "../src/recordings";

function project(t: { after(fn: () => void): void }): { root: string; write(rel: string, text: string): string } {
  const root = fs.mkdtempSync(path.join(os.tmpdir(), "fw-recordings-"));
  t.after(() => fs.rmSync(root, { recursive: true, force: true }));
  let time = Date.now() / 1000 - 1000;
  return {
    root,
    write(rel, text) {
      const file = path.join(root, rel);
      fs.mkdirSync(path.dirname(file), { recursive: true });
      fs.writeFileSync(file, text);
      fs.utimesSync(file, ++time, time); // each newer than the one before
      return file;
    },
  };
}

test("the project's recordings: bags/ and what its runs left, the newest first, unfinished ones not", (t) => {
  const { root, write } = project(t);
  assert.deepEqual(listRecordings(root), { bags: [], runs: [] }, "neither folder there yet");
  const old = write("bags/drive.mcap", "12345");
  const later = write("bags/2026/drive.mcap", "1");
  write("bags/README.md", "x");
  const run = write("out/runs/20261224-0900_nav/sense-ab.mcap", "123");
  write("out/runs/20261224-0900_nav/est-ab.mcap.partial", "123");
  write("out/traj/x.mcap", "1");
  const { bags, runs } = listRecordings(root);
  assert.deepEqual(
    bags.map((r) => [r.file, r.size]),
    [
      [later, 1],
      [old, 5],
    ],
  );
  assert.deepEqual(
    runs.map((r) => r.file),
    [run],
  );
  write("bags/sense-ab.mcap", "123");
  assert.deepEqual(listRecordings(root).runs, [], "copied into bags/ already: listed there only");
});

test("a graph names a recording only when it is in bags/", () => {
  assert.equal(bagUri("/p", "/p/bags/drive.mcap"), "bags://drive.mcap");
  assert.equal(bagUri("/p", "/p/bags/2026/drive.mcap"), "bags://2026/drive.mcap");
  for (const file of ["/p/out/runs/a/drive.mcap", "/p/bags", "/p/bags2/drive.mcap", "/drive.mcap"])
    assert.equal(bagUri("/p", file), null, file);
  assert.equal(bagFile("/p", "bags://2026/drive.mcap"), "/p/bags/2026/drive.mcap");
});

test("a recording from elsewhere is copied into bags/ once: the same one again is used, another of its name goes beside it", async (t) => {
  const { root, write } = project(t);
  const run = write("out/runs/a/sense.mcap", "first");
  const first = await copyToBags(root, run);
  assert.equal(first, path.join(root, "bags", "sense.mcap"));
  assert.equal(fs.readFileSync(first, "utf8"), "first");
  assert.equal(await copyToBags(root, run), first);
  const second = await copyToBags(root, write("out/runs/b/sense.mcap", "the second"));
  assert.equal(second, path.join(root, "bags", "sense_2.mcap"));
  assert.equal(fs.readFileSync(first, "utf8"), "first");
  await assert.rejects(copyToBags(root, path.join(root, "nothing.mcap")));
  assert.deepEqual(fs.readdirSync(path.join(root, "bags")).sort(), ["sense.mcap", "sense_2.mcap"], "nothing half done");
});

test("an output plays the topics of its own type, then fw's envelopes, and none that fw cannot play", () => {
  const topic = (name: string, type: string, more: object = {}) => ({
    topic: name,
    type,
    messages: 1,
    envelope: false,
    unplayable: null,
    ...more,
  });
  const files = [
    {
      file: "a.mcap",
      error: null,
      topics: [
        topic("/box", "fw_msgs/msg/Envelope", { envelope: true }),
        topic("/imu", "sensor_msgs/msg/Imu"),
        topic("/scan", "sensor_msgs/msg/LaserScan"),
      ],
    },
    {
      file: "b.mcap",
      error: null,
      topics: [
        topic("/imu_json", "sensor_msgs/msg/Imu", { unplayable: "is json, not cdr" }),
        topic("/imu_2", "sensor_msgs/msg/Imu"),
      ],
    },
  ];
  const all = readTopics(JSON.stringify(files))!;
  assert.equal(all.length, 5);
  assert.deepEqual(
    playable(all, "sensor_msgs/msg/Imu").map((x) => x.topic),
    ["/imu", "/imu_2", "/box"],
  );
  assert.deepEqual(
    playable(all, "nav_msgs/msg/Odometry").map((x) => x.topic),
    ["/box"],
  );
  assert.equal(readTopics("unknown command"), null);
  assert.equal(readTopics("{}"), null);
});

test("a size is read at a glance", () => {
  assert.deepEqual([0, 1023, 1536, 5 * 1024 ** 2, 3 * 1024 ** 4].map(sizeText), [
    "0 B",
    "1023 B",
    "1.5 KB",
    "5.0 MB",
    "3.0 TB",
  ]);
});
