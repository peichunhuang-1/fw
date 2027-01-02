// What a person can do in the UI can be done with fw in a terminal, a script or by an agent too. Every message a page
// sends and every command of the three extensions is in a table here, with the fw command that does the same, or with
// why it needs none. A new message that is in no table does not compile; a new command that is in none fails.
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
  setBoxWorkers: GRAPH,
  moveToBox: GRAPH,
  newGroup: GRAPH,
  groupMembers: GRAPH,
  openGroup: OPEN,
  expose: LOOK,
  setGroup: GRAPH,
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
  writeAdapter: fw("scaffold"),
  clearCrashes: fw("crashes"),
  refreshParams: fw("params diff"),
  commitParams: fw("params commit"),
  discardParams: fw("params discard"),
  tap: fw("tap"),
  setFileTap: GRAPH,
  probeAdd: GRAPH,
  probeDrop: GRAPH,
  probeRename: GRAPH,
  setOnError: GRAPH,
  setEdgeQos: GRAPH,
  setQueue: GRAPH,
  setSimTime: GRAPH,
  setGraph: GRAPH,
  bindRos: GRAPH,
  setTopicOptions: GRAPH,
  setServiceOption: GRAPH,
  setResourceOption: GRAPH,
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

test("the fw commands the tables name are in the commands page", () => {
  const page = fs.readFileSync(path.join(FW, "docs", "en", "reference", "commands.md"), "utf8");
  const usage = /```text\n([\s\S]*?)```/.exec(page)![1]!.split("\n");
  // "fw params diff | commit | discard" has all three
  const has = (command: string) => {
    const [name, sub] = command.split(" ");
    return usage.some((line) => {
      const words = line.split(/[\s|]+/);
      return words[0] === "fw" && words[1] === name && (sub === undefined || words.includes(sub));
    });
  };
  assert.ok(has("launch") && has("params discard") && !has("params none") && !has("none"), "the check itself");
  const all = [graphPage, treePage, specPage, viewerPage, ...Object.values(commands)].flatMap((t) => Object.entries(t));
  for (const [what, way] of all) if ("fw" in way) assert.ok(has(way.fw), `${what}: fw ${way.fw} is not there`);
});
