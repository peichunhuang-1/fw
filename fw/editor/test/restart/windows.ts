// Tabs of the block editor with what no file has, through a window that reloads and a VS Code that is killed
import assert from "node:assert/strict";
import * as fs from "node:fs";
import * as path from "node:path";
import * as vscode from "vscode";
import type { SpecEditorManager, SpecEditorSession } from "../../src/spec_editor";

const WRITTEN_MS = 2_000; // longer than a change waits to be written
const at = (testId: string) => `[data-testid="${testId}"]`;
const root = () => vscode.workspace.workspaceFolders![0]!.uri.fsPath;

export const parts: ((manager: SpecEditorManager) => Promise<void>)[] = [leave, comeBack, comeBackKilled];

async function leave(manager: SpecEditorManager) {
  writeProject();
  // A new block, with the page of a new type on top of it
  const half = await shown(manager.openNewBlock(root()));
  await half.probe({ action: "input", selector: at("name-input"), value: "HalfMade" });
  await half.probe({ action: "click", selector: at("add-input") });
  await half.probe({ action: "select", selector: at("prop-input-type-select"), value: "__new__" });
  await shows(half, "subview-bar", /New type for/);
  await half.probe({ action: "input", selector: at("name-input"), value: "HalfPose" });
  await until("the type's page is kept", () => half.unsaved?.newType?.spec.name === "HalfPose");

  // One that is created
  const made = await shown(manager.openNewBlock(root()));
  made.openFile = async () => {};
  made.confirmBuild = async () => undefined;
  await made.probe({ action: "input", selector: at("name-input"), value: "Made" });
  await made.probe({ action: "click", selector: at("add-input") });
  await shows(made, "preview-code", /FW_REGISTER_ALGORITHM\(Made,\s*INPUTS/);
  await made.probe({ action: "click", selector: at("btn-create") });
  await shows(made, "created-banner", /^Created/);
  await until("its file has all of it", () => made.unsaved === null);

  // An edit that is not applied
  const edit = await shown(manager.openEditTarget(root(), "algorithms/gain.cpp#Gain"));
  await shows(edit, "name-text", "Gain");
  await edit.probe({ action: "click", selector: at("pin-in-0") });
  await edit.probe({ action: "input", selector: at("prop-input-name"), value: "raw" });
  await shows(edit, "diff-code", /-.*in_x.*\+.*\braw\b/s);

  // One where nothing was done, and one that VS Code did not write down
  await shown(manager.openNewType(root(), { initialKind: "params", title: "New Parameters" }));
  const params = { fw_spec: "1.3", kind: "params", name: "LostGains", fields: [] };
  const options = { root: root(), mode: "type", title: "New Parameters" } as const;
  manager["tabs"].keep("lost", { options, draft: { spec: params } });
  await new Promise((r) => setTimeout(r, WRITTEN_MS));
}

async function comeBack(manager: SpecEditorManager) {
  const asked = opensWhatIsLost(manager);
  assert.equal(tabs().length, 4, tabs().join(", "));

  const half = await tab(manager, 1);
  await shows(half, "name-input", "HalfPose");
  await half.probe({ action: "click", selector: at("btn-subview-back") });
  await shows(half, "name-input", "HalfMade");
  assert.equal(await half.probe({ action: "count", selector: at("pin-in-0") }), 1);
  await shows(half, "preview-code", /FW_REGISTER_ALGORITHM\(HalfMade/);
  assert.equal(half.panel.title, "New Block");

  const made = await tab(manager, 2);
  await shows(made, "name-text", "Made");
  assert.equal(made.panel.title, "Edit Made");
  assert.equal(made.unsaved, null);

  const edit = await tab(manager, 3);
  await shows(edit, "diff-code", /-.*in_x.*\+.*\braw\b/s);
  assert.equal(await edit.probe({ action: "count", selector: at("external-change-banner") }), 0);
  assert.deepEqual(asked, [], "one tab was not shown yet");

  const look = await tab(manager, 4);
  await shows(look, "kind-select", "params");
  assert.equal(look.unsaved, null);

  await until("the lost one", () => manager.sessions.length === 5);
  assert.deepEqual(asked, ["the new params 'LostGains' was created"]);
  await shows(manager.lastSession!, "name-input", "LostGains");

  // What this window changes before it is killed: a tab it got back, and one it opens
  await half.probe({ action: "input", selector: at("name-input"), value: "HalfDone" });
  await until("the change", () => half.unsaved?.spec.name === "HalfDone");
  const newest = await shown(manager.openNewBlock(root()));
  await newest.probe({ action: "input", selector: at("name-input"), value: "Newest" });
  await until("the newest", () => newest.unsaved?.spec.name === "Newest");
  await new Promise((r) => setTimeout(r, WRITTEN_MS));
}

// The last two tabs are there, or are asked about: VS Code writes down its tabs once in a while only
async function comeBackKilled(manager: SpecEditorManager) {
  opensWhatIsLost(manager);
  const there = tabs().length;
  assert.ok(there >= 4, tabs().join(", "));
  for (let i = 1; i <= there; i++) await shown(await tab(manager, i));
  await until("every tab", () => manager.sessions.length === 6);

  const names = async () => {
    const pages = manager.sessions.filter((s) => s.unsaved && !s.panel.title.startsWith("Edit"));
    return (await Promise.all(pages.map((s) => s.probe({ action: "value", selector: at("name-input") })))).sort();
  };
  await until("their names", names, (v) => String(v) === "HalfDone,LostGains,Newest");
  const edit = manager.sessions.find((s) => s.panel.title === "Edit Gain")!;
  await shows(edit, "diff-code", /-.*in_x.*\+.*\braw\b/s);
  assert.equal(manager.sessions.filter((s) => s.panel.title === "Edit Made" && !s.unsaved).length, 1);

  // Closed and discarded, none is kept for the next window
  for (const s of manager.sessions) s.panel.dispose();
  await until("closed", () => manager.sessions.length === 0);
  await until("forgotten", () => manager["tabs"].ids().length === 0);
}

function opensWhatIsLost(manager: SpecEditorManager): string[] {
  const asked: string[] = [];
  manager.opensLost = async (what) => {
    asked.push(what);
    return true;
  };
  return asked;
}

const tabs = () => vscode.window.tabGroups.all.flatMap((g) => g.tabs.map((t) => t.label));

// VS Code gives a tab back when it is first shown
async function tab(manager: SpecEditorManager, place: number): Promise<SpecEditorSession> {
  const shows = vscode.window.tabGroups.activeTabGroup.tabs.findIndex((t) => t.isActive) === place - 1;
  const other = shows ? undefined : manager.sessions.find((s) => s.panel.active);
  await vscode.commands.executeCommand(`workbench.action.openEditorAtIndex${place}`);
  const active = () => manager.sessions.find((s) => s.panel.active && s !== other) ?? null;
  return shown((await until(`tab ${place}`, active))!);
}

// Its page answers from then on
async function shown(session: SpecEditorSession): Promise<SpecEditorSession> {
  await until(`the page of '${session.panel.title}'`, () => session.isReady);
  return session;
}

async function until<T>(what: string, get: () => T | Promise<T>, ok: (v: T) => boolean = Boolean): Promise<T> {
  const end = Date.now() + 30_000;
  let last = await get();
  while (!ok(last)) {
    if (Date.now() > end) throw new Error(`${what}: still ${JSON.stringify(last)}`);
    await new Promise((r) => setTimeout(r, 60));
    last = await get();
  }
  return last;
}

async function shows(session: SpecEditorSession, testId: string, want: string | RegExp) {
  const read = async () =>
    String(
      (await session.probe({ action: "value", selector: at(testId) })) ??
        (await session.probe({ action: "text", selector: at(testId) })),
    );
  try {
    await until(`${testId}: ${want}`, read, (v) => (typeof want === "string" ? v === want : want.test(v)));
  } catch (e) {
    throw new Error(
      `${String(e)}, in a page that reads: ${String(await session.probe({ action: "text", selector: "#root" }))}`,
    );
  }
}

function writeProject() {
  const files: Record<string, string> = {
    "package.xml": '<package format="3"><name>ws_pkg</name></package>\n',
    "CMakeLists.txt": "cmake_minimum_required(VERSION 3.16)\nproject(ws_pkg)\nfind_package(fw REQUIRED)\n",
    "install/setup.bash": `export PATH="${process.env.FW_BIN_DIR}:$PATH"\nexport AMENT_PREFIX_PATH="${process.env.FW_TEST_SAMPLE}"\n`,
    "algorithms/gain.cpp": `#include <fw/fw.hpp>
void Gain(const double& in_x, double& out_y) { out_y = in_x * 2.0; }
FW_REGISTER_ALGORITHM(Gain, INPUTS(("in_x", double, trigger)), OUTPUTS(("out_y", double)));
`,
  };
  for (const [rel, text] of Object.entries(files)) {
    fs.mkdirSync(path.dirname(path.join(root(), rel)), { recursive: true });
    fs.writeFileSync(path.join(root(), rel), text);
  }
}
