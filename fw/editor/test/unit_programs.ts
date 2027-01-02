// What the extension runs and talks to: fw check, builds, launches, the agent, docker
import assert from "node:assert/strict";
import * as fs from "node:fs";
import * as net from "node:net";
import * as os from "node:os";
import * as path from "node:path";
import test from "node:test";
import { agentSocketPath } from "../../shared/agent_socket";
import { fwRunProblem } from "../../shared/fw_process";
import { dockerNewArgs, packageNameProblem } from "../../shared/new_project";
import { recordingName } from "../../shared/recording";
import { beforeFirst } from "../../shared/text";
import type { BoxInfo } from "../src/agent_client";
import { AgentClient } from "../src/agent_client";
import { forTarget, readCheckOutput, runCheck } from "../src/check";
import { buildProgress } from "../src/fw_process";
import { recordersOf } from "../src/graph_reads";
import { LaunchLog, rotateLogs } from "../src/launch_log";
import { manifestStamp } from "../src/manifest";
import { baseImage, createProject } from "../src/project_create";
import { ProjectEnv } from "../src/project_env";
import { HOST_ASSETS_REL, readRobotsRoot, resolveRobotsRootDir, ROBOTS_ROOT } from "../src/robots_root";
import { isRobotFile, lostQuestion, readRobotsSync, readRobotStates, syncDone, syncQuestion } from "../src/robots_sync";
import { graphSha, runView } from "../src/run_state";

test("what a build leaves is noticed, merged or not, and nothing else counts", () => {
  const install = fs.mkdtempSync(path.join(os.tmpdir(), "fw-stamp-"));
  const write = (rel: string, text = "{}") => {
    fs.mkdirSync(path.dirname(path.join(install, rel)), { recursive: true });
    fs.writeFileSync(path.join(install, rel), text);
  };
  try {
    const empty = manifestStamp(install);
    assert.equal(empty, "");
    assert.equal(manifestStamp(path.join(install, "not_there")), "", "no install yet");
    write("share/ament_index/resource_index/x");
    write("setup.bash");
    write("share/other/package.xml");
    assert.equal(manifestStamp(install), "", "not a manifest");
    write("share/merged/fw_manifest.json");
    const merged = manifestStamp(install);
    assert.ok(merged.includes("share/merged/fw_manifest.json"));
    write("pkg/share/pkg/fw_manifest.json");
    const both = manifestStamp(install);
    assert.ok(both.includes("pkg/share/pkg/fw_manifest.json") && both.includes("share/merged"));
    write("pkg/share/pkg/fw_manifest.json", "{ longer }");
    assert.notEqual(manifestStamp(install), both, "rebuilt");
    fs.rmSync(path.join(install, "pkg"), { recursive: true });
    assert.equal(manifestStamp(install), merged, "removed");
  } finally {
    fs.rmSync(install, { recursive: true, force: true });
  }
});

test("Run and Stop: what the agent says and what we started", () => {
  const box = (launch_pid: number | null, sha256 = "s"): BoxInfo => ({
    box: "b",
    pid: 1,
    graph: "/g",
    sha256,
    launch_pid,
  });
  const view = (over: Partial<Parameters<typeof runView>[0]>) =>
    runView({
      childAlive: false,
      stopping: false,
      boxes: [],
      textSha: "s",
      exit: null,
      failure: null,
      agentFailure: null,
      crashes: [],
      ...over,
    });
  assert.deepEqual([view({}).state, view({}).canRun, view({}).canStop], ["idle", true, false]);
  const starting = view({ childAlive: true });
  assert.deepEqual(
    [starting.state, starting.canRun, starting.canStop],
    ["starting", false, true],
    "before its boxes appear it can still be stopped",
  );
  const running = view({ childAlive: true, boxes: [box(5)] });
  assert.deepEqual([running.state, running.canStop, running.stale], ["running", true, false]);
  assert.equal(view({ boxes: [box(5)] }).canStop, true, "after a reload, by the number it reported");
  const outside = view({ boxes: [box(null)] });
  assert.deepEqual([outside.state, outside.canRun, outside.canStop, outside.external], ["running", false, false, true]);
  const stopping = view({ stopping: true, boxes: [box(5)] });
  assert.deepEqual([stopping.state, stopping.canStop, stopping.canRun], ["stopping", false, false], "one signal only");
  assert.equal(view({ stopping: true, childAlive: true }).state, "stopping", "its boxes are gone, it is not");
  assert.equal(view({ stopping: true }).state, "idle");
  assert.equal(view({ boxes: [box(5, "other")] }).stale, true);
  // The box's sha256 (fw's GraphFile::sha256): the text's own; with sub-graphs, the text then each file and its sha256
  assert.equal(graphSha("version: 1\n", []), "09bfcc6a14b83e2192b8673677725c84883ee9cd0c70e45c9ec09daa8f2b2847");
  const sub = graphSha("version: 1\n", [{ file: "/p/graphs/subgraphs/c.subgraph.yaml", sha256: "abc" }]);
  assert.equal(sub, "3a6eec8697d95337bf736570f02ef3bcbbac69bd351b395cc071d0f371f5f95d");
  assert.equal(
    view({ boxes: [box(5, sub)], textSha: sub }).stale,
    false,
    "a graph with a sub-graph runs as it is written",
  );
  assert.equal(view({ exit: "e", childAlive: true }).exit, null, "only once it is over");
  assert.equal(view({ exit: "e" }).exit, "e");
  // Where it records: the session folder a box told, while it runs
  assert.equal(
    view({ boxes: [box(5), { ...box(5), session: "/p/out/runs/20260101-000000_g" }] }).recording,
    "/p/out/runs/20260101-000000_g",
  );
  assert.equal(view({ boxes: [box(5)] }).recording, null, "a box from before it said");
  assert.equal(view({}).recording, null);
  // Red only when a running box writes into it (tap_record: true, or a {session} path); else gray
  assert.equal(view({ boxes: [box(5)], recorders: [] }).records, false);
  assert.equal(view({ boxes: [box(5)], recorders: ["b"] }).records, true);
  assert.equal(view({ boxes: [box(5)] }).records, true, "not told: as before");
  assert.equal(view({ recorders: ["b"] }).records, false, "nothing runs");
  assert.deepEqual(
    recordersOf(
      "version: 1\nboxes:\n  a: { tap_record: true, blocks: {} }\n  b: { blocks: { l: { algorithm: L, path: 'out/{session}/x' } } }\n  c: { tap_record: false }\n",
    ),
    ["a", "b"],
  );
  assert.deepEqual(recordersOf("not: [yaml"), []);
});

test("only a fw launch gets the signal", () => {});

test("the agent's socket: where fw_agent puts it", () => {
  assert.equal(agentSocketPath({ XDG_RUNTIME_DIR: "/run/user/7" }, 7), "/run/user/7/fw/agent.sock");
  assert.equal(agentSocketPath({}, 7), "/tmp/fw-7/agent.sock");
  assert.equal(agentSocketPath({ XDG_RUNTIME_DIR: "" }, 7), "/tmp/fw-7/agent.sock");
});

// The viewer leaves the uid to the default. It once came from os.userInfo(), which throws for a uid with no
// /etc/passwd entry (a container started with -u <uid>): the viewer did not activate at all.
test("the agent's socket: the default uid is the process's, with no user lookup", () => {
  // eslint-disable-next-line @typescript-eslint/no-require-imports -- the module itself: an import cannot be assigned to
  const nodeOs = require("node:os") as { userInfo: unknown };
  const lookup = nodeOs.userInfo;
  nodeOs.userInfo = () => {
    throw new Error("uv_os_get_passwd returned ENOENT");
  };
  try {
    assert.equal(agentSocketPath({}), `/tmp/fw-${process.getuid!()}/agent.sock`);
  } finally {
    nodeOs.userInfo = lookup;
  }
});

test("a robot's sync: what fw robots sync --json and diff --json say, and the questions before files are written over", () => {
  const json = (more: object) =>
    JSON.stringify({
      fw_robots_sync: 1,
      name: "rover",
      from: "/p/robots/rover",
      to: "/robots/rover",
      dry_run: true,
      done: false,
      written: ["robot.yaml", "urdf/rover.urdf"],
      new: ["urdf/rover.urdf"],
      only_there: ["README.md"],
      lost: ["robot.yaml"],
      note: "",
      error: "",
      ...more,
    });
  const plan = readRobotsSync(json({}))!;
  assert.deepEqual(plan.fresh, ["urdf/rover.urdf"]);
  assert.deepEqual(plan.onlyThere, ["README.md"]);
  const q = syncQuestion(plan, true);
  assert.equal(q.message, "Copy 2 files of this project's rover over the shared one?");
  assert.equal(
    q.detail,
    "To /robots/rover:\n  robot.yaml\n  urdf/rover.urdf (new)\nOnly there, left as they are:\n  README.md\n" +
      "Every project and simulated world that uses this robot reads the shared one.",
  );
  const first = { ...plan, written: ["robot.yaml"], fresh: ["robot.yaml"], onlyThere: [], lost: [] };
  assert.equal(syncQuestion(first, false).message, "Copy the shared rover (1 file) into this project?");
  const many = { ...plan, written: Array.from({ length: 30 }, (_, i) => `m${i}.stl`), fresh: [], onlyThere: [] };
  assert.match(syncQuestion(many, false).detail, /m11\.stl\n {2}and 18 more$/);
  assert.match(lostQuestion(plan).message, /^What is in 1 file of \/robots\/rover now is not committed/);
  assert.match(syncDone({ ...plan, note: "x" }, true), /^Copied 2 files into \/robots\/rover\. Note: x\. .*reload it/);
  assert.doesNotMatch(syncDone(plan, false), /reload/);
  assert.equal(readRobotsSync(json({ fw_robots_sync: 2 })), null);
  assert.equal(readRobotsSync("fw robots sync: no"), null);

  const states = readRobotStates(
    JSON.stringify({
      fw_robots_diff: 1,
      robots: [
        { folder: "/p/robots/a", state: "same", differences: [] },
        { folder: "/p/robots/b", state: "different", differences: [{ path: "x", project: "1", shared: "2" }] },
        { folder: "/p/robots/c", state: "not_shared", differences: [] },
        { folder: "/p/robots/d", state: "unknown", differences: [], why: "not mounted" },
      ],
    }),
  );
  assert.deepEqual(
    [...states.values()],
    [
      "same as the shared robot",
      "1 difference from the shared robot",
      "not shared yet",
      "not compared with the shared robot",
    ],
  );
  assert.equal(readRobotStates("").size, 0);

  assert.ok(isRobotFile("/robots/rover", "/robots/rover/urdf/rover.urdf"));
  assert.ok(!isRobotFile("/robots/rover", "/robots/rover/.git/index"));
  assert.ok(!isRobotFile("/robots/rover", "/robots/rover_2/robot.yaml"));
});

test("the fixed robots root: fw robots root --json, and the same constants as fw's sim_protocol.hpp", () => {
  const json = (status: string, devcontainer = "fixed") =>
    JSON.stringify({
      fw_robots_root: 1,
      fixed: true,
      host: "~/.local/share/fw/assets/robots",
      target: "/robots",
      dir: "/robots",
      status,
      available: status !== "unmounted",
      in_container: true,
      devcontainer,
    });
  const parsed = readRobotsRoot(json("mounted_ro"));
  assert.ok(parsed);
  assert.equal(parsed.host, "~/.local/share/fw/assets/robots");
  assert.equal(parsed.target, "/robots");
  assert.equal(parsed.status, "mounted_ro");
  assert.equal(parsed.available, true);
  assert.equal(parsed.devcontainer, "fixed");
  assert.equal(readRobotsRoot(JSON.stringify({ fw_robots_root: 2, host: "/x", target: "/robots" })), null); // unknown version
  assert.equal(readRobotsRoot("robots root: /robots"), null);
  assert.equal(
    resolveRobotsRootDir({ FW_ASSETS_DIR: "/tmp/custom_assets" }),
    path.join("/tmp/custom_assets", "robots"),
  );
  const header = fs.readFileSync(path.join(path.resolve(__dirname, "../.."), "../include/fw/sim_protocol.hpp"), "utf8");
  assert.equal(header.match(/robots_root = "([^"]+)";/)?.[1], ROBOTS_ROOT);
  assert.equal(header.match(/host_assets_rel = "([^"]+)";/)?.[1], HOST_ASSETS_REL);
});

// The editor's folders: src/ runs in the extension host, webview/ in the pages, shared/ in both. Neither side imports
// the other, and shared/ imports only itself and yaml: no vscode, no node: module
test("the folders: src and webview do not import each other; shared imports only itself and yaml", () => {
  const root = path.resolve(__dirname, "../..");
  const imports = (dir: string) =>
    fs
      .readdirSync(path.join(root, dir), { recursive: true, encoding: "utf8" })
      .filter((f) => /\.tsx?$/.test(f))
      .flatMap((f) =>
        [...fs.readFileSync(path.join(root, dir, f), "utf8").matchAll(/(?:from |import\(|import )"([^"]+)"/g)].map(
          (m) => `${dir}/${f}: ${m[1]}`,
        ),
      );
  assert.ok(
    imports("shared").length > 0 &&
      imports("webview").some((i) => i.endsWith("graph/canvas.tsx: ../../shared/protocol")),
  );
  assert.deepEqual(
    imports("src").filter((i) => i.includes("../webview/")),
    [],
  );
  assert.deepEqual(
    imports("webview").filter((i) => i.includes("../src/")),
    [],
  );
  assert.deepEqual(
    imports("shared").filter((i) => !/: (\.\/\w+|yaml)$/.test(i)),
    [],
  );
});

test("the agent's connection: replies in order, pushes apart, and it comes back", async () => {
  const dir = fs.mkdtempSync("/tmp/fw-ac-");
  const file = path.join(dir, "fw", "agent.sock");
  fs.mkdirSync(path.dirname(file));
  const seen: string[] = [];
  const sockets: net.Socket[] = [];
  let boxesNow = [{ box: "a", pid: 1, graph: "/g", sha256: "s", launch_pid: null }];
  const listen = () =>
    net
      .createServer((s) => {
        sockets.push(s);
        s.setEncoding("utf8");
        let buffer = "";
        s.on("error", () => {});
        s.on("data", (d: string) => {
          buffer += d;
          for (let end = buffer.indexOf("\n"); end >= 0; end = buffer.indexOf("\n")) {
            const m = JSON.parse(buffer.slice(0, end));
            buffer = buffer.slice(end + 1);
            seen.push(m.op);
            // A push in the middle must not be taken for the reply; lines may come apart too
            if (m.op === "subscribe")
              s.write(
                JSON.stringify({ ok: true, boxes: boxesNow, crashes: [{ box: "old", pid: 7, graph: "/g", time: 1 }] }) +
                  "\n",
              );
            else {
              s.write('{"op":"stats","box":"a"}\n{"ok"');
              s.write(`:true,"said":${JSON.stringify(m.op)}}\n`);
            }
          }
        });
      })
      .listen(file);
  let server = listen();
  await new Promise((r) => server.once("listening", r));
  const pushes: unknown[] = [];
  const client = new AgentClient(
    async () => ({ XDG_RUNTIME_DIR: dir }),
    () => {},
    (m) => pushes.push(m.op),
  );
  const until = async (ok: () => boolean) => {
    for (const end = Date.now() + 5000; !ok();) {
      assert.ok(Date.now() < end, "in time");
      await new Promise((r) => setTimeout(r, 10));
    }
  };
  try {
    client.open();
    await until(() => client.boxes.length === 1);
    assert.deepEqual(
      await Promise.all([client.request({ op: "one" }), client.request({ op: "two" })]).then((r) =>
        r.map((x) => x.said),
      ),
      ["one", "two"],
    );
    assert.deepEqual(pushes, ["stats", "stats"]);
    sockets[0]!.write(
      JSON.stringify({ op: "box_up", info: { box: "b", pid: 2, graph: "/g", sha256: "s", launch_pid: 9 } }) + "\n",
    );
    await until(() => client.boxes.length === 2);
    assert.deepEqual(
      client.crashes.map((c) => c.box),
      ["old"],
      "from the reply",
    );
    sockets[0]!.write(
      JSON.stringify({
        op: "box_down",
        box: "a",
        pid: 1,
        crashed: true,
        crash: { box: "a", pid: 1, graph: "/g", time: 2 },
      }) + "\n",
    );
    await until(() => client.boxes.length === 1);
    assert.deepEqual(
      client.crashes.map((c) => c.box),
      ["old", "a"],
      "known before anyone is told that the boxes changed",
    );
    for (let pid = 10; pid < 60; ++pid)
      sockets[0]!.write(
        JSON.stringify({
          op: "box_down",
          box: "c",
          pid,
          crashed: true,
          crash: { box: "c", pid, graph: "/g", time: 3 },
        }) + "\n",
      );
    await until(() => client.crashes.at(-1)?.pid === 59);
    assert.deepEqual([client.crashes.length, client.crashes[0]!.pid], [50, 10], "as many as the agent keeps");
    sockets[0]!.write(
      JSON.stringify({
        op: "box_down",
        box: "d",
        pid: 60,
        crashed: true,
        crash: { box: "d", pid: 60, graph: "/other", time: 4 },
      }) + "\n",
    );
    await until(() => client.crashes.at(-1)?.pid === 60);
    sockets[0]!.write(JSON.stringify({ op: "crashes_cleared", graph: "/g" }) + "\n");
    await until(() => client.crashes.length === 1);
    assert.equal(client.crashes[0]!.graph, "/other", "only that graph's");

    // Gone: what is known stays until it is told otherwise, and a question fails at once
    const waiting = client.request({ op: "lost" });
    sockets[0]!.destroy();
    server.close();
    await waiting.catch(() => {});
    await until(() => !client.connected);
    assert.equal(client.boxes.length, 1);
    await assert.rejects(client.request({ op: "x" }), /not connected/);

    fs.rmSync(file, { force: true });
    boxesNow = [];
    server = listen();
    await until(() => client.connected && client.boxes.length === 0);
  } finally {
    client.close();
    server.close();
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("reading fw check's output", () => {
  assert.deepEqual(readCheckOutput('{"fw_check":1,"diagnostics":[]}'), {
    diagnostics: [],
    budget: null,
    trees: [],
    sim: null,
    robots: [],
    hardware: [],
    subgraphs: [],
    subFiles: [],
    instancePorts: [],
    connections: [],
    targetsChecked: [],
    graphRead: true,
  });
  const budget = { cores: 4, cores_declared: true, total: 2, boxes: [{ name: "p", workers: 2, threads: 2 }] };
  assert.deepEqual(readCheckOutput(JSON.stringify({ fw_check: 1, diagnostics: [], budget })), {
    diagnostics: [],
    budget,
    trees: [],
    sim: null,
    robots: [],
    hardware: [],
    subgraphs: [],
    subFiles: [],
    instancePorts: [],
    connections: [],
    targetsChecked: [],
    graphRead: true,
  });
  // The graph file did not read (an error in it): no sha256, and what fw says of the world is not the graph's
  assert.equal(
    (readCheckOutput('{"fw_check":1,"sha256":"","diagnostics":[],"sim":null}') as { graphRead: boolean }).graphRead,
    false,
  );
  // Each cross-box connection's QoS, as fw check resolved it
  const connections = [
    {
      from: "a.out",
      to: "b.in",
      from_box: "p",
      to_box: "q",
      link: null,
      reliability: "reliable",
      depth: 8,
      latest: false,
      override: { reliability: "reliable", depth: null },
      stream: null,
      job: false,
    },
  ];
  assert.deepEqual(
    (readCheckOutput(JSON.stringify({ fw_check: 1, diagnostics: [], connections })) as { connections: unknown })
      .connections,
    connections,
  );
  const subFiles = [{ file: "/p/graphs/subgraphs/c.subgraph.yaml", sha256: "abc" }];
  assert.deepEqual(
    (readCheckOutput(JSON.stringify({ fw_check: 1, diagnostics: [], sub_files: subFiles })) as { subFiles: unknown })
      .subFiles,
    subFiles,
  );
  assert.equal(
    (readCheckOutput('{"fw_check":1,"sha256":"ab12","diagnostics":[]}') as { graphRead: boolean }).graphRead,
    true,
  );
  // A top-level instance's config pin; a nested one has none (config: null)
  const files = [
    {
      key: "g.yaml",
      uri: "config://g.yaml",
      default_path: "/p/config/g.yaml",
      read_only: false,
      overridden_keys: ["/k"],
    },
  ];
  const read = readCheckOutput(
    JSON.stringify({
      fw_check: 1,
      diagnostics: [],
      subgraphs: [
        { name: "left", config: { overrides: "config://over.yaml#/left", files } },
        { name: "left__d", config: null },
      ],
    }),
  );
  assert.deepEqual(typeof read === "string" ? read : read.subgraphs, [
    { name: "left", overrides: "config://over.yaml#/left", files },
  ]);
  assert.match(readCheckOutput("nonsense") as string, /no result/);
  assert.match(readCheckOutput('{"fw_check":2,"diagnostics":[]}') as string, /format 1, fw gave 2/);
  const both = readCheckOutput(JSON.stringify({ fw_check: 1, diagnostics: [], targets_checked: ["real", "sim"] }));
  assert.deepEqual(typeof both === "string" ? both : both.targetsChecked, ["real", "sim"]);
});

// Problems and the canvas show the current target's; the other's only as a count on the switch
test("diagnostics under a target: what it found or both did; the other target's counted", () => {
  const d = (message: string, targets: string[] | undefined, severity: "error" | "warning" = "error") => ({
    severity,
    code: "",
    message,
    line: 1,
    column: 1,
    blocks: [],
    ports: [],
    edges: [],
    boxes: [],
    resources: [],
    targets,
  });
  const all = [
    d("both", ["real", "sim"]),
    d("real 1", ["real"]),
    d("real 2", ["real"], "warning"),
    d("sim", ["sim"]),
    d("old fw", undefined),
    d("parse", []),
  ];
  const sim = forTarget(all, ["real", "sim"], "sim");
  assert.deepEqual(
    sim.shown.map((x) => x.message),
    ["both", "sim", "old fw", "parse"],
  );
  assert.deepEqual(sim.elsewhere, { target: "real", errors: 1, warnings: 1 });
  const real = forTarget(all, ["real", "sim"], "real");
  assert.deepEqual(
    real.shown.map((x) => x.message),
    ["both", "real 1", "real 2", "old fw", "parse"],
  );
  assert.deepEqual(real.elsewhere, { target: "sim", errors: 1, warnings: 0 });
  assert.equal(
    forTarget([d("both", ["real", "sim"])], ["real", "sim"], "sim").elsewhere,
    null,
    "nothing only the other finds",
  );
  // Sim with no world yet: fw checked only real, and there is nothing to compare
  assert.deepEqual(forTarget(all, ["real"], "sim"), { shown: all, elsewhere: null });
});

const scratch = fs.mkdtempSync(path.join(os.tmpdir(), "fw-editor-unit-"));
process.on("exit", () => fs.rmSync(scratch, { recursive: true, force: true }));

function fakeFw(script: string): NodeJS.ProcessEnv {
  const bin = fs.mkdtempSync(path.join(scratch, "bin-"));
  fs.writeFileSync(path.join(bin, "fw"), "#!/bin/sh\n" + script + "\n", { mode: 0o755 });
  return { PATH: `${bin}:${process.env.PATH}` };
}

const check = (env: NodeJS.ProcessEnv, signal = new AbortController().signal, timeoutMs = 10_000) =>
  runCheck(path.join(scratch, "a.graph.yaml"), "text", env, signal, timeoutMs);

test("the check gets the unsaved text and the file's path", async () => {
  const env = fakeFw(`read -r line; printf '{"fw_check":1,"diagnostics":[{"message":"%s %s"}]}' "$line" "$4"; exit 1`);
  const r = await runCheck(path.join(scratch, "a.graph.yaml"), "unsaved\n", env, new AbortController().signal);
  assert.equal(r.diagnostics?.[0]!.message, `unsaved ${path.join(scratch, "a.graph.yaml")}`);
});

test("a check that hangs ends at its time limit, holding its pipes or not", async () => {
  const start = Date.now();
  const r = await check(fakeFw("sleep 30 & wait"), undefined, 100);
  assert.match(r.failure!, /did not finish within 0.1 s/);
  assert.ok(Date.now() - start < 5000);
});

test("a check that is not fw says what it printed", async () => {
  const r = await check(fakeFw("echo nope >&2; exit 3"));
  assert.match(r.failure!, /exit code 3\): nope/);
});

test("no fw is a clear failure", async () => {
  const r = await check({ PATH: scratch });
  assert.match(r.failure!, /not on the PATH/);
});

test("a stale check can be stopped", async () => {
  const abort = new AbortController();
  const pending = check(fakeFw("exec sleep 30"), abort.signal);
  abort.abort();
  await pending;
});

test("the setup script's variables, without what it prints, read again when it changes", async () => {
  const script = path.join(scratch, "setup.bash");
  const env = new ProjectEnv();
  fs.writeFileSync(script, 'echo FW_NOISE=printed\nexport FW_A="one\ntwo"\n');
  const first = await env.get(script);
  assert.equal(first.env?.FW_A, "one\ntwo");
  assert.equal(first.env?.FW_NOISE, undefined);
  assert.equal(await env.get(script), await env.get(script), "cached");
  fs.writeFileSync(script, "export FW_A=three\n");
  fs.utimesSync(script, new Date(), new Date(Date.now() + 5000));
  assert.equal((await env.get(script)).env?.FW_A, "three");
});

test("a setup script that fails, or is not there, says so", async () => {
  const script = path.join(scratch, "bad.bash");
  fs.writeFileSync(script, "echo broken >&2\nfalse\n");
  const bad = await new ProjectEnv().get(script);
  assert.match(bad.failure!, /failed \(exit code 1\): broken/);
  const none = await new ProjectEnv().get(path.join(scratch, "none.bash"));
  assert.match(none.failure!, /does not exist: build the project first \(Build on the canvas, or fw: Build\)/);
});

test("a project's name is a ROS package name, as fw new wants it", () => {
  for (const good of ["a", "demo_2"]) assert.equal(packageNameProblem(good), null);
  for (const bad of ["", "2a", "A", "a-b", "_a", "a b"]) assert.match(packageNameProblem(bad)!, /^Lowercase/);
  assert.match(packageNameProblem("assets")!, /taken/);
});

test("the base image follows the extension's version unless a setting names one", () => {
  assert.equal(baseImage("", "1.2.3"), "ghcr.io/peichunhuang-1/fw-humble:1.2.3");
  assert.equal(baseImage("  ", "1.2.3"), "ghcr.io/peichunhuang-1/fw-humble:1.2.3");
  assert.equal(baseImage("reg/x:1", "1.2.3"), "reg/x:1");
});

test("the extension and fw have one version, which names the image", () => {
  const root = path.resolve(__dirname, "../..");
  const cmake = fs.readFileSync(path.join(root, "../CMakeLists.txt"), "utf8").match(/^project\(fw VERSION ([0-9.]+)/m);
  assert.equal(JSON.parse(fs.readFileSync(path.join(root, "package.json"), "utf8")).version, cmake?.[1]);
});

test("docker creates a project as this user, in the chosen folder", () => {
  assert.deepEqual(dockerNewArgs("p", "/a b", "img", { uid: 5, gid: 6 }), [
    "run",
    "--rm",
    "--user",
    "5:6",
    "--volume",
    "/a b:/w",
    "--workdir",
    "/w",
    "img",
    "fw",
    "new",
    "p",
  ]);
  assert.deepEqual(dockerNewArgs("p", "/a", "img", null).slice(0, 3), ["run", "--rm", "--volume"]);
});

test("createProject uses fw if it is here, else docker, and says why not", async () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "fw-new-"));
  const bin = path.join(dir, "bin");
  fs.mkdirSync(bin);
  const parent = path.join(dir, "parent");
  fs.mkdirSync(parent);
  const tool = (name: string, body: string) =>
    fs.writeFileSync(path.join(bin, name), `#!/bin/sh\n${body}\n`, { mode: 0o755 });
  const saved = process.env.PATH;
  // Only what is in bin counts: a fw or docker of this machine must not answer. The tools are sh scripts, with absolute paths for the rest.
  process.env.PATH = bin;
  try {
    assert.deepEqual(await createProject("p", parent, "img"), { error: "neither fw nor docker was found on the PATH" });

    tool("docker", 'echo "$@" > "${0%/*}/docker_args"; echo "Unable to find image" >&2; exit 125');
    assert.deepEqual(await createProject("p", parent, "img"), { error: "docker run img: Unable to find image" });
    assert.match(fs.readFileSync(path.join(bin, "docker_args"), "utf8").trim(), /^run --rm .*img fw new p$/);

    tool("docker", "exit 0");
    assert.deepEqual(await createProject("p", parent, "img"), { folder: path.join(parent, "p") });

    tool("fw", 'echo "fw new: p exists" >&2; exit 1');
    assert.deepEqual(await createProject("p", parent, "img"), { error: "fw new: p exists" });

    tool("fw", 'echo "$@" > "${0%/*}/fw_args"');
    assert.deepEqual(await createProject("p", parent, "img"), { folder: path.join(parent, "p") });
    assert.equal(fs.readFileSync(path.join(bin, "fw_args"), "utf8").trim(), `new p --path ${parent}`);
  } finally {
    process.env.PATH = saved;
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

// The toolbar's Build shows the build's last step while colcon says nothing
test("a build's progress: the last step of make's or ninja's output", () => {
  assert.equal(buildProgress("-- Configuring done\n-- Generating done\n"), null);
  assert.deepEqual(
    buildProgress(
      [
        "[ 25%] Building CXX object CMakeFiles/demo_fw_blocks.dir/drivers/example_count/example_count.cpp.o",
        "[ 50%] Building CXX object CMakeFiles/demo_fw_blocks.dir/drivers/example_pulse/example_pulse.cpp.o",
        "",
      ].join("\n"),
    ),
    { line: "Compiling example_pulse.cpp", percent: 50 },
  );
  assert.deepEqual(
    buildProgress("[100%] Linking CXX shared module libdemo_fw_blocks.so\n-- Installing: /x/package.xml\n"),
    { line: "Linking libdemo_fw_blocks.so", percent: 100 },
  );
  assert.deepEqual(buildProgress("[3/12] Building CXX object CMakeFiles/b.dir/algorithms/a.cpp.o\n"), {
    line: "Compiling a.cpp",
    percent: 25,
  });
});

test("fw launch's output: a box that did not start and why, one that ended later, and what is no failure", () => {
  // From a real run whose world has another wheel radius than the project's robot.yaml
  const why =
    "robot 'diffbot': the world's hardware is not /w/robots/diffbot/robot.yaml's: 'wheel_radius' is 50 mm in the file, 60 mm in the world";
  const out = [
    "[INFO] [fw_container_control-1]: process started with pid [8237]",
    `[fw_container_drive-2] [ERROR] [1797941172.116511396] [r1.drive]: plugin 'robot://diffbot/hardware#pid/hw' (robot:diffbot_fw::DriveHardware): configure: ${why}`,
    `[fw_container_drive-2] [ERROR] [1797941172.116580395] [r1.drive]: block 'robot://diffbot/hardware#pid/hw' reports error (lifecycle): configure: ${why}`,
    "[fw_container_drive-2] error: box 'drive' did not start (see the log above)",
    "[ERROR] [fw_container_drive-2]: process has died [pid 8239, exit code 1, cmd '/opt/fw/bin/fw_container --box drive'].",
    "[fw_container_control-1] [fw:control] lockstep: not connected yet: drive (/_fw/control/flow)",
    "[INFO] [fw_container_control-1]: process has finished cleanly [pid 8237]",
    "",
  ].join("\n");
  const drive = { box: "drive", started: false, code: 1, reason: why };
  const whole = new LaunchLog();
  assert.equal(whole.feed(out), true);
  assert.deepEqual(whole.failures, [drive]);
  const parts = new LaunchLog(); // as a file being written is read
  let told = 0;
  for (let i = 0; i < out.length; i += 7) told += parts.feed(out.slice(i, i + 7)) ? 1 : 0;
  assert.deepEqual([parts.failures, told], [[drive], 1]);

  const later = new LaunchLog();
  later.feed(
    "[fw_container_my-box-12] [ERROR] [1.5] [ns.my]: block 'a': first\n[fw_container_my-box-12] [ERROR] [2.5] [ns.my]: the last one\n",
  );
  assert.deepEqual(later.failures, [], "an error in the log alone is no failure of the box");
  later.feed("[ERROR] [fw_container_my-box-12]: process has died [pid 1, exit code 2, cmd 'x'].\n");
  later.feed("[ERROR] [fw_container_io-3]: process has died [pid 2, exit code -11, cmd 'x'].\n");
  assert.deepEqual(
    later.failures,
    [{ box: "my-box", started: true, code: 2, reason: "the last one" }],
    "a signal is a crash, shown as one",
  );
});

test("the output of the last runs is kept, the newest under the name the docs give", () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "fw-logs-"));
  const log = path.join(dir, "a.graph.yaml-1234.log");
  for (let run = 1; run <= 5; run++) {
    rotateLogs(log, 2);
    fs.writeFileSync(log, `run ${run}`);
  }
  assert.deepEqual(fs.readdirSync(dir).sort(), [
    "a.graph.yaml-1234.1.log",
    "a.graph.yaml-1234.2.log",
    "a.graph.yaml-1234.log",
  ]);
  assert.deepEqual(
    ["", ".1", ".2"].map((n) => fs.readFileSync(log.replace(/\.log$/, `${n}.log`), "utf8")),
    ["run 5", "run 4", "run 3"],
  );
  fs.rmSync(dir, { recursive: true });
});

test("why a run of fw failed: its one error, the first of several, else the last line it wrote", () => {
  const ended = (code: number, stderr: string) => ({ kind: "ended" as const, code, signal: null, stdout: "", stderr });
  assert.equal(fwRunProblem(["check"], ended(0, "error: not counted")), null);
  assert.equal(fwRunProblem(["check"], ended(1, "warning: w\nerror: one\n")), "one");
  assert.equal(
    fwRunProblem(["check"], ended(1, "error: one\nerror: two\nerror: three")),
    "one (and 2 more: see Problems)",
  );
  assert.equal(fwRunProblem(["check"], ended(2, "first\nlast\n")), "last");
  assert.equal(fwRunProblem(["check"], { kind: "timeout" }), "fw check did not finish in time");
});

test("text the editor and the viewer share: what is before a separator, a recording's name", () => {
  assert.equal(beforeFirst("a.b.c", "."), "a");
  assert.equal(beforeFirst("abc", "."), "abc");
  assert.equal(beforeFirst(".b", "."), "");
  assert.equal(recordingName(["/rec/s1/a.mcap"]), "a.mcap");
  assert.equal(recordingName(["/rec/s1/a.mcap", "/rec/s1/b.mcap"]), "s1", "several: their session folder");
  assert.equal(recordingName([]), ".");
});
