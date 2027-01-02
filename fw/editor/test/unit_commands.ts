// What a person can do in the UI can be done with fw in a terminal, a script or by an agent too, and the other way
// round. Every message a page sends and every command of the three extensions is in a table here, with the fw command
// that does the same, or with why it needs none; so is every fw command, with where the UI does it. A new message that
// is in no table does not compile; a new command of either side that is in none fails.
import assert from "node:assert/strict";
import * as fs from "node:fs";
import * as path from "node:path";
import test from "node:test";
import type { FromPage } from "../../viewer/src/protocol";
import type { FromWebview } from "../shared/protocol";
import type { FromSpecWebview } from "../shared/spec_protocol";
import type { FromTreeWebview } from "../shared/tree_protocol";

type Way =
  | { fw: string } // the command, as the lines of docs/reference/commands.md start
  | { none: string } // changes nothing a terminal could want: why
  | { lacks: string }; // no command yet: what it changes

const fw = (command: string): Way => ({ fw: command });
const none = (why: string): Way => ({ none: why });
const GRAPH = fw("graph edit");
const TREE = fw("tree edit");
const HOST: Way = { lacks: "the fw images on the host, where there is no fw" };
const PAGE = none("the page telling its host of itself");
const LOOK = none("where things are on the screen, and what it shows");
const OPEN = none("opens a file, a folder or a tab");

const graphPage: Record<FromWebview["type"], Way> = {
  ready: PAGE,
  csp: PAGE,
  pageError: PAGE,
  answer: PAGE,
  add: GRAPH,
  connect: GRAPH,
  remove: GRAPH,
  openNode: OPEN,
  configPin: GRAPH,
  newBox: GRAPH,
  build: fw("build"),
  openLive: OPEN,
  newBlock: fw("scaffold"),
  renameBox: GRAPH,
  setBox: GRAPH,
  setOnCrash: GRAPH,
  setPriority: GRAPH,
  moveToBox: GRAPH,
  newGroup: GRAPH,
  groupMembers: GRAPH,
  openGroup: OPEN,
  expose: LOOK,
  setGroup: GRAPH,
  renameGroup: GRAPH,
  renameRobot: GRAPH,
  renamePort: GRAPH,
  rename: GRAPH,
  moved: LOOK,
  autoLayout: LOOK,
  run: fw("launch"),
  stop: fw("stop"),
  revealRecording: OPEN,
  setTarget: LOOK,
  bind: GRAPH,
  mapHardware: GRAPH,
  setTargets: GRAPH,
  addRobot: GRAPH,
  migrateRobotsRoot: fw("robots migrate"),
  syncRobot: fw("robots sync"),
  newHardware: fw("scaffold"),
  probeWorld: fw("sim world"),
  setInstance: GRAPH,
  setSimMode: GRAPH,
  setStepTimeout: GRAPH,
  newSimBlock: GRAPH,
  newSimOutput: GRAPH,
  writeAdapter: fw("scaffold"),
  clearCrashes: fw("crashes"),
  refreshParams: fw("params diff"),
  commitParams: fw("params commit"),
  discardParams: fw("params discard"),
  tap: fw("tap"),
  setFileTap: GRAPH,
  setTapOption: GRAPH,
  probeAdd: GRAPH,
  probeDrop: GRAPH,
  probeRename: GRAPH,
  setOnError: GRAPH,
  setBlock: GRAPH,
  setConfig: fw("params edit"), // fw params set, where what runs reads the file
  setInput: GRAPH,
  setEdgeQos: GRAPH,
  setEdgeLink: GRAPH,
  setEdgeQueue: GRAPH,
  setQueue: GRAPH,
  setSimTime: GRAPH,
  setGraph: GRAPH,
  setDescription: GRAPH,
  bindRos: GRAPH,
  setTopicOptions: GRAPH,
  setServiceOption: GRAPH,
  setResourceOption: GRAPH,
  restoreBackup: fw("data restore"),
};

const treePage: Record<FromTreeWebview["type"], Way> = {
  ready: PAGE,
  csp: PAGE,
  pageError: PAGE,
  answer: PAGE,
  add: TREE,
  move: TREE,
  remove: TREE,
  set: TREE,
  open: OPEN,
  newBlock: fw("scaffold"),
  connect: TREE,
  disconnect: TREE,
  newKey: TREE,
  renameKey: TREE,
  removeKey: TREE,
  removeResource: TREE,
  keyType: TREE,
  setInit: TREE,
  addPort: TREE,
  connectThrough: TREE,
  setPort: TREE,
  changeRole: TREE,
  setTree: TREE,
  moved: LOOK,
  autoLayout: LOOK,
  bind: LOOK,
  replayOp: LOOK,
  tap: fw("tap"),
  fileKeyTap: GRAPH,
};

const specPage: Record<FromSpecWebview["type"], Way> = {
  ready: PAGE,
  pageError: PAGE,
  cspViolation: PAGE,
  answer: PAGE,
  draft: PAGE,
  check: fw("spec check"),
  previewApply: fw("spec apply"),
  apply: fw("spec apply"),
  reloadFromSource: fw("spec show"),
  create: fw("scaffold"),
  createParamsYaml: none("writes the defaults that fw spec show lists into a config file"),
  refreshTypes: fw("types"),
  openFile: OPEN,
  openSource: OPEN,
};

const viewerPage: Record<FromPage["op"], Way> = {
  ready: PAGE,
  rendered: PAGE,
  pageError: PAGE,
  drawn: PAGE,
  resync: PAGE,
  seek: LOOK,
  step: LOOK,
  root: LOOK,
  play: LOOK,
  pause: LOOK,
  openTree: OPEN,
  addPanel: LOOK,
  panel: LOOK,
  closePanel: LOOK,
  movePanel: LOOK,
  saveLayout: LOOK,
  restoreProject: LOOK,
  view: LOOK,
  watch: none("the stream of a panel; a terminal has fw tap --publish on and ros2 topic echo"),
  follow: LOOK,
};

const commands: Record<"editor" | "viewer" | "host", Record<string, Way>> = {
  editor: {
    "fw.newProject": fw("new"),
    "fw.newGraph": fw("graph new"),
    "fw.openAsText": OPEN,
    "fw.targetSim": LOOK,
    "fw.targetReal": LOOK,
    "fw.addRobot": GRAPH,
    "fw.connectUri": GRAPH,
    "fw.replaceBlock": GRAPH,
    "fw.bindRos": GRAPH,
    "fw.bindRecording": GRAPH,
    "fw.scaffoldBlock": fw("scaffold"),
    "fw.editBlock": OPEN,
    "fw.openSpecEditor": OPEN,
    "fw.newGroup": GRAPH,
    "fw.extractSubgraph": fw("graph extract"),
    "fw.probeFromSelection": GRAPH,
    "fw.exportPackage": fw("pack"),
    "fw.doctor": fw("doctor"),
    "fw.updateSkill": fw("skill"),
    "fw.openDocs": fw("docs"),
    "fw.generateDocs": fw("docs generate"),
    "fw.exposePort": GRAPH,
    "fw.configOverrides": GRAPH,
    "fw.showTypeDoc": fw("docs show"),
    "fw.exportLaunch": fw("launch"),
    "fw.build": fw("build"),
    "fw.saveGraph": none("saves the open document"),
    "fw.importBtXml": fw("bt import"),
    "fw.exportBtXml": fw("bt export"),
    "fw.tree.openReplay": OPEN,
    "fw.library.refresh": fw("packages"),
    "fw.library.add": fw("scaffold"),
    "fw.library.openItem": OPEN,
    "fw.library.openAsset": OPEN,
    "fw.library.copyToProject": none("copies one file of an installed package"),
    "fw.library.openSource": OPEN,
  },
  viewer: {
    "fw.viewer.refreshRecordings": fw("rec list"),
    "fw.viewer.openSession": OPEN,
    "fw.viewer.openLive": OPEN,
    "fw.viewer.renameRecording": fw("rec mv"),
    "fw.viewer.deleteRecording": fw("rec rm"),
    "fw.viewer.pruneRecordings": fw("rec prune"),
    "fw.viewer.noteRecording": fw("rec note"),
    "fw.viewer.recoverRecording": fw("rec recover"),
    "fw.viewer.revealRecording": OPEN,
    "fw.viewer.copyRecordingPath": none("the clipboard"),
  },
  host: {
    "fwHost.newProject": fw("new"),
    "fwHost.manageVersions": HOST,
    "fwHost.upgradeProject": HOST,
  },
};

const FW = path.join(__dirname, "..", "..", ".."); // fw/editor/dist/test -> fw

test("every command of the extensions says how fw does it, and the table has no other", () => {
  for (const [extension, table] of Object.entries(commands)) {
    const manifest = JSON.parse(fs.readFileSync(path.join(FW, extension, "package.json"), "utf8")) as {
      contributes: { commands: { command: string }[] };
    };
    assert.deepEqual(
      Object.keys(table).sort(),
      manifest.contributes.commands.map((c) => c.command).sort(),
      `the commands of ${extension}/package.json`,
    );
  }
});

// Every command of the commands page, by its name and subcommand: "fw params diff | commit | discard" has three
const usage: string[] = (() => {
  const page = fs.readFileSync(path.join(FW, "editor", "../docs/en/reference/commands.md"), "utf8");
  const found = new Set<string>();
  for (const line of /```text\n([\s\S]*?)```/.exec(page)![1]!.split("\n")) {
    const at = /^fw ([a-z_]+)((?: ?\|? ?[a-z]+)*)(?= |$)/.exec(line.replace(/ {2,}.*$/, ""));
    if (!at) continue;
    const subs = at[2]!.split(/[\s|]+/).filter(Boolean);
    for (const c of subs.length > 0 ? subs.map((s) => `${at[1]} ${s}`) : [at[1]!]) found.add(c);
  }
  return [...found].sort();
})();

test("the fw commands the tables name are in the commands page", () => {
  const has = (command: string) => usage.some((u) => u === command || u.startsWith(`${command} `));
  assert.ok(has("launch") && has("params discard") && !has("params none") && !has("none"), "the check itself");
  const all = [graphPage, treePage, specPage, viewerPage, ...Object.values(commands)].flatMap((t) => Object.entries(t));
  for (const [what, way] of all) if ("fw" in way) assert.ok(has(way.fw), `${what}: fw ${way.fw} is not there`);
});

// Where the UI has what a command does, beside the messages and commands above that name it; or why it has nothing
const ON_SCREEN: Record<string, { ui: string } | { none: string }> = {
  "bt trace": { ui: "a recording's tree, opened from the viewer" },
  check: { ui: "runs at each change: the problems on the canvas and in Problems" },
  "completion bash": { none: "for a shell" },
  "completion zsh": { none: "for a shell" },
  "data backups": { ui: "the list that Restore… of a resource asks from" },
  "docs list": { ui: "the list that Show Type Doc… asks from, and the fw Library" },
  explain: { ui: "Why, and how to fix it, under a problem" },
  "graph operations": { none: "the list of what fw graph edit takes, for who writes one" },
  help: { none: "for a terminal" },
  manifest: { ui: "the palette" },
  "params set": { ui: "a field of a config:// node's details while the graph runs" },
  ps: { ui: "Live in the recordings view, and the state of Run" },
  "rec show": { ui: "a session's tooltip in the recordings view" },
  "rec topics": { ui: "the topics that Recording and topics… asks from" },
  "robots diff": { ui: "the robot node and its details" },
  "robots list": { ui: "the robots that Add robot… asks from" },
  "robots root": { ui: "the report of Check the Environment" },
  "spec list": { ui: "the fw Library" },
  "spec schema": { ui: "the kinds and fields of the block editor" },
  stats: { ui: "the numbers on the canvas while it runs" },
  "tree new": { ui: "New block… of kind tree" },
  "tree operations": { none: "the list of what fw tree edit takes, for who writes one" },
};

test("every fw command is somewhere in the UI, or it says why not", () => {
  const all = [graphPage, treePage, specPage, viewerPage, ...Object.values(commands)].flatMap((t) => Object.values(t));
  const named = new Set(all.flatMap((way) => ("fw" in way ? [way.fw] : [])));
  const missing = usage.filter((c) => !named.has(c) && !(c in ON_SCREEN));
  assert.deepEqual(missing, [], "neither in a table of the UI nor in ON_SCREEN");
  const stale = Object.keys(ON_SCREEN).filter((c) => named.has(c) || !usage.includes(c));
  assert.deepEqual(stale, [], "in ON_SCREEN, and named by a table of the UI or no command any more");
});
