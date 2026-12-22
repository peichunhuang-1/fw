// What a live window costs the extension host (not a test): a graph like nav_live streamed into a LiveFile for a
// number of simulated seconds, then what the panel does every LIVE_REFRESH_MS (src/panel.ts #refreshLive) timed:
// Replay.refresh, the page's init, the states at the cursor, a plot over a whole channel, a 3D frame at the cursor.
// Also the ingest: what each streamed frame costs as it comes (LiveFile.append).
//
//   node esbuild.mjs && npx esbuild bench/live_bench.ts --bundle --platform=node '--external:*.wasm' \
//     --outfile=dist/bench/live_bench.js && cp dist/*.wasm dist/bench/ && node dist/bench/live_bench.js [seconds...]
import { parse } from "@foxglove/rosmsg";
import { MessageWriter } from "@foxglove/rosmsg2-serialization";
import { decompressReady } from "../src/core/decompress";
import { frameAt, LivePlots, plotSeries, type SentCurve } from "../src/core/frames";
import { LiveFile, MB } from "../src/core/live";
import { McapFile, type ChannelInfo } from "../src/core/mcap";
import { Replay } from "../src/core/replay";
import { decoderFor } from "../src/core/ros";
import type { StreamChannel } from "../src/core/agent_stream";
import { initView, stateViews } from "../src/views";

const fixtures = `${__dirname}/../../test/fixtures`;
const T0 = 1794617483n * 1000000000n;

function writerOf(c: ChannelInfo) {
  return new MessageWriter(parse(c.schemaData, { ros2: true }));
}

function stream(c: ChannelInfo, id: number, topic: string, block: string, port: string, trace: boolean): StreamChannel {
  return {
    id,
    box: "sense",
    pid: 1,
    kind: trace ? "trace" : "output",
    name: block,
    trace,
    block,
    port,
    topic,
    type: c.schemaName,
    schema: c.schemaData,
    encoding: "cdr",
  };
}

async function main() {
  await decompressReady();
  const front = await McapFile.open(`${fixtures}/front.mcap`);
  const sensors = await McapFile.open(`${fixtures}/sensors.mcap`);
  const ch = (f: McapFile, topic: string) => [...f.channels.values()].find((c) => c.topic === topic)!;
  const infoC = ch(front, "/fw/tap/front/nav/_tree_info"),
    cpC = ch(front, "/fw/tap/front/nav/_checkpoint"),
    trC = ch(front, "/fw/tap/front/nav/_trace");
  const poseC = ch(sensors, "/pose"),
    cloudC = ch(sensors, "/lidar/points");
  const info = (await front.message(infoC.id, 0)).data;
  const nodes = (decoderFor(infoC)(info) as { path: string[] }).path.length;
  const cpW = writerOf(cpC),
    trW = writerOf(trC),
    poseW = writerOf(poseC);
  const pose0 = decoderFor(poseC)((await sensors.message(poseC.id, 0)).data) as Record<string, any>;
  const cloud = (await sensors.message(cloudC.id, 0)).data;

  const seconds = process.argv
    .slice(2)
    .map(Number)
    .filter((x) => x > 0);
  for (const secs of seconds.length ? seconds : [10, 60, 300]) {
    const file = new LiveFile("live:bench", { channel: 16 * MB, total: 256 * MB });
    const live = {
      info: file.addChannel(stream(infoC, 1, "/fw/tap/mission/mission/_tree_info", "mission", "_tree_info", true)),
      cp: file.addChannel(stream(cpC, 2, "/fw/tap/mission/mission/_checkpoint", "mission", "_checkpoint", true)),
      tr: file.addChannel(stream(trC, 3, "/fw/tap/mission/mission/_trace", "mission", "_trace", true)),
      imu: file.addChannel(stream(poseC, 4, "/fw/tap/sense/imu/imu", "imu", "imu", false)),
      odom: file.addChannel(stream(poseC, 5, "/fw/tap/sense/wheel/odom", "wheel", "odom", false)),
      cloud: file.addChannel(stream(cloudC, 6, "/fw/tap/sense/lidar/cloud", "lidar", "cloud", false)),
    };
    // nav_live's rates: imu 164 Hz, odom 47 Hz, lidar 10 Hz, the tree 50 Hz with a checkpoint every 2 s
    const events: { t: bigint; what: keyof typeof live; tick?: number }[] = [];
    const every = (hz: number, what: keyof typeof live) => {
      for (let i = 0; i < (secs + 3) * hz; i++)
        events.push({ t: T0 + BigInt(Math.round((i * 1e9) / hz)), what, tick: i + 1 });
    };
    every(164, "imu");
    every(47, "odom");
    every(10, "cloud");
    every(50, "tr");
    every(0.5, "cp");
    events.sort((a, b) => (a.t < b.t ? -1 : a.t > b.t ? 1 : 0));
    const put = (e: (typeof events)[number]) => {
      let data: Uint8Array;
      const stamp = e.t;
      if (e.what === "tr") {
        tick = e.tick!;
        data = trW.writeMessage({
          tick_seq: BigInt(tick),
          stamp,
          node: [tick % nodes],
          status: [1 + (tick % 2)],
          ticked: [0, tick % nodes],
        });
      } else if (e.what === "cp") {
        data = cpW.writeMessage({
          tick_seq: BigInt(tick),
          stamp,
          reason: 1,
          status: new Uint8Array(nodes),
          result: new Uint8Array(nodes),
          last_tick: new BigUint64Array(nodes),
          root_since: 0n,
        });
      } else if (e.what === "cloud") {
        data = cloud;
      } else {
        const sec = Number(stamp / 1000000000n),
          nanosec = Number(stamp % 1000000000n);
        data = poseW.writeMessage({ ...pose0, header: { ...pose0.header, stamp: { sec, nanosec } } });
      }
      file.append(live[e.what], { channel: 0, logTime: e.t, data });
    };
    let tick = 0;
    const until = T0 + BigInt(secs) * 1000000000n;
    const first = events.filter((e) => e.t < until),
      rest = events.filter((e) => e.t >= until);
    const ingest0 = performance.now();
    file.append(live.info, { channel: 1, logTime: T0, data: info });
    for (const e of first) put(e);
    const ingest = performance.now() - ingest0;

    const r = await Replay.fromFiles([file]);
    const want = [{ topic: "/fw/tap/sense/imu/imu", field: "pose.pose.position.x" }];
    const plots = new LivePlots(r),
      sentPlots = new LivePlots(r);
    await plots.series(want);
    const sent = new Map<string, SentCurve>();
    await sentPlots.updates(want, sent);
    // What a refresh sends the page for the curve: whole (was), or only what came (now)
    const bytes = (ss: { x: Float64Array; y: Float64Array }[]) =>
      ss.reduce((a, x) => a + x.x.byteLength + x.y.byteLength, 0);
    let sentWhole = 0,
      sentNew = 0;
    // Each refresh: what came in 500 ms, then what #refreshLive does (a curve kept up by LivePlots, or read whole)
    const sums = new Map<string, number>();
    const add = async (what: string, f: () => unknown) => {
      const t0 = performance.now();
      await f();
      sums.set(what, (sums.get(what) ?? 0) + performance.now() - t0);
    };
    const slices = 6;
    for (let k = 0; k < slices; k++) {
      const lo = until + BigInt(k) * 500000000n,
        hi = lo + 500000000n;
      for (const e of rest) if (e.t >= lo && e.t < hi) put(e);
      await add("Replay.refresh", () => r.refresh());
      await add("initView", () => JSON.stringify(initView(r, ["live:bench"])));
      await add("stateViews", () => JSON.stringify(stateViews(r)));
      await add("plot, updates (now)", async () => (sentNew += bytes(await sentPlots.updates(want, sent))));
      await add("plot, kept up (was)", async () => (sentWhole += bytes(await plots.series(want))));
      await add("3D frame at cursor", () => frameAt(r, "cloud", "/fw/tap/sense/lidar/cloud", r.end));
    }
    const rows = [...sums].map(([what, ms]) => [what, ms / slices] as const);
    const now = rows.filter(([w]) => !w.includes("(was)")).reduce((a, [, ms]) => a + ms, 0);
    const was = rows.filter(([w]) => !w.includes("(now)")).reduce((a, [, ms]) => a + ms, 0);
    console.log(
      `\n${secs} s streamed: ${file.messages} messages in the window, ${(file.size / MB).toFixed(1)} MB, ${file.dropped} dropped`,
    );
    console.log(
      `  ingest                  ${((ingest / first.length) * 1000).toFixed(1)} µs per frame (${(ingest / secs).toFixed(1)} ms per streamed second)`,
    );
    for (const [what, ms] of rows) console.log(`  ${what.padEnd(24)} ${ms.toFixed(2).padStart(8)} ms`);
    console.log(
      `  curve sent per refresh   ${(sentWhole / slices / 1024).toFixed(1)} KB whole (was), ${(sentNew / slices / 1024).toFixed(2)} KB of what came (now)`,
    );
    console.log(
      `  one refresh, now        ${now.toFixed(1).padStart(8)} ms   (every 500 ms: ${(now / 5).toFixed(1)}% of a core)`,
    );
    console.log(
      `  one refresh, was        ${was.toFixed(1).padStart(8)} ms   (every 500 ms: ${(was / 5).toFixed(1)}% of a core)`,
    );
  }
}

void main();
