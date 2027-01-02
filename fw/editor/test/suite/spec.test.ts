// Real VS Code integration tests for block editor 2a (fw.library TreeView and spec_client against real fw).
import assert from "node:assert/strict";
import * as fs from "node:fs";
import * as os from "node:os";
import * as path from "node:path";
import * as vscode from "vscode";
import { fieldShapes, fitField, formatFieldType, newField } from "../../shared/spec_fields";
import type { GraphEditor } from "../../src/graph_editor";
import type { LibraryNode } from "../../src/library_view";
import { SpecClient } from "../../src/spec_client";
import type { SpecEditorSession } from "../../src/spec_editor";
import { applySpecPlan, snapshotOpenProjectDocs } from "../../src/spec_workspace_edit";
import { installPackage, manifestBlock } from "./package";

const root = vscode.workspace.workspaceFolders![0]!.uri.fsPath;
const setupScript = path.join(root, "install/setup.bash");

async function until<T>(
  what: string,
  get: () => T | Promise<T>,
  ok: (v: T) => boolean = Boolean,
  ms = 15_000,
): Promise<T> {
  const end = Date.now() + ms;
  let last = await get();
  while (!ok(last)) {
    if (Date.now() > end) assert.fail(`${what}: still ${JSON.stringify(last)}`);
    await new Promise((r) => setTimeout(r, 60));
    last = await get();
  }
  return last;
}

const settled = () => new Promise((r) => setTimeout(r, 400)); // longer than a change waits before fw is asked

function writeSetup(more: string[] = []) {
  fs.mkdirSync(path.dirname(setupScript), { recursive: true });
  const prefixes = [process.env.FW_TEST_SAMPLE, ...more].filter(Boolean).join(":");
  fs.writeFileSync(
    setupScript,
    `export PATH="${process.env.FW_BIN_DIR}:$PATH"\nexport AMENT_PREFIX_PATH="${prefixes}"\n`,
  );
}

async function editorApi(): Promise<GraphEditor> {
  const ext = vscode.extensions.all.find((e) => e.packageJSON.name === "fw-graph-editor")!;
  return (await ext.activate()) as GraphEditor;
}

suite("fw Library & spec_client (2a.2)", () => {
  const created: string[] = [];
  let origPackageXml: string | null = null;

  suiteSetup(() => {
    writeSetup();
    const pkgPath = path.join(root, "package.xml");
    if (fs.existsSync(pkgPath)) origPackageXml = fs.readFileSync(pkgPath, "utf8");
    fs.writeFileSync(pkgPath, '<package format="3"><name>ws_pkg</name></package>\n');
    const files: Record<string, string> = {
      "algorithms/LibAlg/LibAlg.cpp": `#include "fw/fw.hpp"
namespace { void LibAlg(const double& a, double& o) { o = a; } }
FW_REGISTER_ALGORITHM(LibAlg, INPUTS(("a", double, trigger)), OUTPUTS(("o", double)));
`,
      "types/lib_pose.hpp": `#pragma once
#include "fw/fw.hpp"
namespace ws_pkg { struct LibPose { double x = 0; }; }
FW_REGISTER_TYPE(ws_pkg::LibPose, "ws_pkg/LibPose")
`,
      "types/lib_srv.hpp": `#pragma once
#include "fw/fw.hpp"
namespace ws_pkg { struct LibSrv { struct Request { int a = 0; }; struct Response { int b = 0; }; }; }
FW_REGISTER_TYPE(ws_pkg::LibSrv::Request, "ws_pkg/LibSrv_Request")
FW_REGISTER_TYPE(ws_pkg::LibSrv::Response, "ws_pkg/LibSrv_Response")
`,
      "params/lib_params.hpp": `#pragma once
#include "fw/fw.hpp"
namespace ws_pkg { struct LibParams { double gain = 1.0; }; }
FW_PARAMS(ws_pkg::LibParams, FIELD(gain, DEFAULT(1.0)))
`,
      "params/lib_hw.hpp": `#pragma once
#include "fw/fw.hpp"
namespace ws_pkg { struct LibHw { double wheel = 0; }; }
FW_HARDWARE(ws_pkg::LibHw, FIELD(wheel, UNIT("m")))
`,
    };
    for (const [rel, text] of Object.entries(files)) {
      const full = path.join(root, rel);
      fs.mkdirSync(path.dirname(full), { recursive: true });
      fs.writeFileSync(full, text);
      created.push(full);
    }
  });

  suiteTeardown(async () => {
    await vscode.commands.executeCommand("workbench.action.closeAllEditors");
    for (const f of created) {
      try {
        fs.unlinkSync(f);
      } catch {
        // already removed
      }
    }
    if (origPackageXml !== null) {
      fs.writeFileSync(path.join(root, "package.xml"), origPackageXml);
    }
  });

  test("fw.library lists Blocks, Types, Parameters, Hardware and jumps to source on click", async () => {
    const api = await editorApi();
    assert.ok(api.library, "LibraryView is registered on GraphEditor");
    api.library.refresh();

    // The four of the project's source, then its Sub-graphs and Trees, then the Installed Packages (library_view.ts)
    const top = await api.library.getChildren();
    assert.deepEqual(
      top.map((n) => (n.nodeKind === "group" ? n.group.id : n.nodeKind === "assets" ? n.label : n.nodeKind)),
      ["blocks", "types", "params", "hardware", "Sub-graphs", "Trees", "installed"],
    );
    const byId = new Map<string, Extract<LibraryNode, { nodeKind: "group" }>>();
    for (const g of top) if (g.nodeKind === "group") byId.set(g.group.id, g);

    const blockNodes = await api.library.getChildren(byId.get("blocks")!);
    const libAlg = blockNodes.find((n) => n.nodeKind === "item" && n.item.name === "LibAlg");
    assert.ok(libAlg && libAlg.nodeKind === "item", `LibAlg listed in Blocks: ${JSON.stringify(blockNodes)}`);
    assert.equal(libAlg.item.built, false);
    assert.match(libAlg.item.description, /\(not built\)/);

    const typeNodes = await api.library.getChildren(byId.get("types")!);
    const typeNames = typeNodes.filter((n) => n.nodeKind === "item").map((n) => n.item.name);
    assert.ok(
      typeNames.includes("LibPose") && typeNames.includes("LibSrv"),
      `Types lists struct and service: ${typeNames}`,
    );

    const paramNodes = await api.library.getChildren(byId.get("params")!);
    assert.ok(
      paramNodes.some((n) => n.nodeKind === "item" && n.item.name === "LibParams"),
      "Parameters lists LibParams",
    );

    const hwNodes = await api.library.getChildren(byId.get("hardware")!);
    assert.ok(
      hwNodes.some((n) => n.nodeKind === "item" && n.item.name === "LibHw"),
      "Hardware lists LibHw",
    );

    // Clicking an item opens it in the Block Editor, and `fw.library.openSource` jumps straight to source
    await vscode.commands.executeCommand("fw.library.openItem", libAlg.item);
    const editSession = api.specEditor!.lastSession;
    assert.ok(editSession, "clicking library item opened Block Editor session");
    await until("library edit session ready", () => editSession!.isReady);
    assert.equal(await editSession!.probe({ action: "attr", selector: ".se-root", name: "data-editmode" }), "true");
    assert.equal(await editSession!.probe({ action: "text", selector: '[data-testid="name-text"]' }), "LibAlg");
    editSession!.panel.dispose();

    await vscode.commands.executeCommand("fw.library.openSource", libAlg.item);
    const active = vscode.window.activeTextEditor;
    assert.ok(active, "source file opened in editor");
    assert.equal(path.resolve(active.document.uri.fsPath), path.resolve(root, "algorithms/LibAlg/LibAlg.cpp"));
    assert.equal(active.selection.active.line + 1, libAlg.item.line);
  });
});

suite("Symbol Editor WebviewPanel (2a.3)", () => {
  const createdFiles: string[] = [];
  let origPackageXml: string | null = null;
  let origCmake: string | null = null;

  suiteSetup(() => {
    writeSetup();
    const pkgPath = path.join(root, "package.xml");
    if (fs.existsSync(pkgPath)) origPackageXml = fs.readFileSync(pkgPath, "utf8");
    fs.writeFileSync(
      pkgPath,
      `<package format="3"><name>ws_pkg</name><version>0.1.0</version><description>t</description><maintainer email="a@b.c">t</maintainer><license>MIT</license><buildtool_depend>ament_cmake</buildtool_depend></package>\n`,
    );
    const cmakePath = path.join(root, "CMakeLists.txt");
    if (fs.existsSync(cmakePath)) origCmake = fs.readFileSync(cmakePath, "utf8");
    else fs.writeFileSync(cmakePath, "cmake_minimum_required(VERSION 3.16)\nproject(ws_pkg)\n");
  });

  suiteTeardown(async () => {
    await vscode.commands.executeCommand("workbench.action.closeAllEditors");
    for (const f of createdFiles) {
      try {
        fs.rmSync(f, { recursive: true, force: true });
      } catch {
        // already cleaned
      }
    }
    if (origPackageXml !== null) fs.writeFileSync(path.join(root, "package.xml"), origPackageXml);
    if (origCmake !== null) fs.writeFileSync(path.join(root, "CMakeLists.txt"), origCmake);
    else {
      try {
        fs.unlinkSync(path.join(root, "CMakeLists.txt"));
      } catch {
        // ignore
      }
    }
  });

  async function openSymbolEditor(api: GraphEditor): Promise<SpecEditorSession> {
    assert.ok(api.specEditor, "SpecEditorManager registered on GraphEditor");
    const session = api.specEditor.openNewBlock(root);
    session.confirmBuild = async () => undefined; // do not trigger colcon build during unit-level suite tests
    session.tell = () => {};
    await until("spec editor initialized", () => session.isReady);
    await until(
      "kind select rendered",
      () => session.probe({ action: "count", selector: '[data-testid="kind-select"]' }),
      (n) => n === 1,
    );
    return session;
  }

  // The window with nothing beside the page to come, whatever the tests before it left open
  async function emptyWindow() {
    for (const what of ["closeAllEditors", "closeSidebar", "closeAuxiliaryBar"])
      await vscode.commands.executeCommand(`workbench.action.${what}`);
  }

  test("a page that fails to draw says why, tells the log, and draws again", async () => {
    const session = await openSymbolEditor(await editorApi());
    const count = (selector: string) => session.probe({ action: "count", selector });
    try {
      const page = session as unknown as { post(m: unknown): void };
      // Problems that are no list: reading them throws as the form is drawn
      page.post({ type: "checked", seq: 0, result: { problems: 1 }, error: null });
      await until(
        "the message",
        () => count("#page-error"),
        (n) => n === 1,
      );
      assert.match(
        String(await session.probe({ action: "text", selector: "#page-error" })),
        /could not be drawn: .+ No file was changed/,
      );
      await until(
        "told",
        () => session.pageErrors,
        (e) => e.some((m) => m.startsWith("drawing failed: ")),
      );
      assert.equal(await session.probe({ action: "click", selector: "#page-retry" }), true);
      await until(
        "the form again",
        () => count('[data-testid="kind-select"]'),
        (n) => n === 1,
      );
      assert.equal(await count("#page-error"), 0);
    } finally {
      session.panel.dispose();
    }
  });

  test("Symbol Editor enforces strict CSP, previews live code, and creates an algorithm block", async () => {
    const api = await editorApi();
    const session = await openSymbolEditor(api);
    try {
      // Security: 0 CSP violations during normal render, and breakPolicy triggers CSP violation
      assert.equal(session.cspViolations.length, 0, `unexpected CSP violations: ${session.cspViolations.join("; ")}`);
      await session.probe({ action: "breakPolicy" });
      await until("CSP monitor catches injected style", () => session.cspViolations.length > 0);
      session.cspViolations.length = 0;

      // Rename block to GainFilter and add 1 input + 1 output
      await session.probe({ action: "input", selector: '[data-testid="name-input"]', value: "GainFilter" });
      await session.probe({ action: "click", selector: '[data-testid="add-input"]' });
      await session.probe({ action: "click", selector: '[data-testid="add-output"]' });

      // Live preview updates via fw spec check
      const preview = await until(
        "live preview shows GainFilter registration",
        () => session.probe({ action: "text", selector: '[data-testid="preview-code"]' }),
        (t) => typeof t === "string" && t.includes("FW_REGISTER_ALGORITHM(GainFilter"),
      );
      assert.equal(typeof preview, "string");
      assert.equal(await session.probe({ action: "disabled", selector: '[data-testid="btn-create"]' }), false);

      // Click Create -> writes algorithms/GainFilter/GainFilter.cpp on disk
      await session.probe({ action: "click", selector: '[data-testid="btn-create"]' });
      await until(
        "created banner shown",
        () => session.probe({ action: "count", selector: '[data-testid="created-banner"]' }),
        (n) => n === 1,
      );

      const written = path.join(root, "algorithms/GainFilter/GainFilter.cpp");
      createdFiles.push(path.join(root, "algorithms/GainFilter"));
      assert.ok(fs.existsSync(written), "GainFilter.cpp written on disk");
      assert.equal(fs.readFileSync(written, "utf8"), preview, "written file matches live preview byte-for-byte");
      assert.equal(session.cspViolations.length, 0);
    } finally {
      session.panel.dispose();
    }
  });

  test("Symbol Editor enforces forced class on device output and drives Handler Matrix from derived.matrix (BE6)", async () => {
    const api = await editorApi();
    const session = await openSymbolEditor(api);
    try {
      await session.probe({ action: "input", selector: '[data-testid="name-input"]', value: "MotorAct" });
      // Add trigger input "in" and latest input "in1"
      await session.probe({ action: "click", selector: '[data-testid="add-input"]' });
      await session.probe({ action: "click", selector: '[data-testid="add-input"]' });
      await session.probe({ action: "select", selector: '[data-testid="prop-input-role"]', value: "latest" });
      // Add output "out" and mark it device: true
      await session.probe({ action: "click", selector: '[data-testid="add-output"]' });
      await session.probe({ action: "click", selector: '[data-testid="prop-output-device"]' });

      // Forced class + actuator badge + function button disabled + Handler Matrix visible
      await until(
        "forced class badge shown",
        () => session.probe({ action: "count", selector: '[data-testid="forced-by-badge"]' }),
        (n) => n === 1,
      );
      assert.equal(await session.probe({ action: "count", selector: '[data-testid="actuator-badge"]' }), 1);
      assert.equal(await session.probe({ action: "disabled", selector: '[data-testid="form-function"]' }), true);
      await until(
        "handler matrix shows safe_stop and on_in uses checkbox",
        () => session.probe({ action: "count", selector: '[data-testid="cell-on_in-in1-uses"]' }),
        (n) => n === 1,
      );

      // Verify initial preview includes USES("in1") on on_in, then uncheck it via Handler Matrix -> preview updates!
      await until(
        "initial preview includes on_in USES(in1)",
        () => session.probe({ action: "text", selector: '[data-testid="preview-code"]' }),
        (t) => typeof t === "string" && t.includes('&MotorAct::on_in, USES("in1"), EMITS("out")'),
      );
      assert.equal(await session.probe({ action: "checked", selector: '[data-testid="cell-on_in-in1-uses"]' }), true);
      await session.probe({ action: "click", selector: '[data-testid="cell-on_in-in1-uses"]' });
      await until(
        "matrix uncheck updates live preview and re-enables Create",
        async () => ({
          preview: await session.probe({ action: "text", selector: '[data-testid="preview-code"]' }),
          disabled: await session.probe({ action: "disabled", selector: '[data-testid="btn-create"]' }),
        }),
        (s) =>
          typeof s.preview === "string" &&
          s.preview.includes("FW_REGISTER_ALGORITHM_CLASS(MotorAct") &&
          s.preview.includes("SAFE_STOP") &&
          s.preview.includes('&MotorAct::on_in, EMITS("out")') &&
          s.disabled === false,
      );

      // Create writes actuator file
      await session.probe({ action: "click", selector: '[data-testid="btn-create"]' });
      await until(
        "created banner shown",
        () => session.probe({ action: "count", selector: '[data-testid="created-banner"]' }),
        (n) => n === 1,
      );
      const written = path.join(root, "algorithms/MotorAct/MotorAct.cpp");
      createdFiles.push(path.join(root, "algorithms/MotorAct"));
      assert.ok(fs.existsSync(written));
      assert.match(fs.readFileSync(written, "utf8"), /FW_REGISTER_ALGORITHM_CLASS\(MotorAct/);
      assert.equal(session.cspViolations.length, 0);
    } finally {
      session.panel.dispose();
    }
  });

  test("Symbol Editor switches block kinds (ros_service_in, fs_plugin) and takes Create away for an error, not for a warning", async () => {
    const api = await editorApi();
    const session = await openSymbolEditor(api);
    try {
      // Switch to ros_service_in -> live preview updates
      await session.probe({ action: "select", selector: '[data-testid="kind-select"]', value: "ros_service_in" });
      await until(
        "ros_service_in preview generated",
        () => session.probe({ action: "text", selector: '[data-testid="preview-code"]' }),
        (t) => typeof t === "string" && t.includes("FW_REGISTER_ROS_SERVICE_IN("),
      );

      // Switch to fs_plugin -> schema-driven prefix field present and live preview shows FW_REGISTER_FS_PLUGIN
      await session.probe({ action: "select", selector: '[data-testid="kind-select"]', value: "fs_plugin" });
      await until(
        "fs_plugin prefix property rendered",
        () => session.probe({ action: "count", selector: '[data-testid="prop-block-prefix"]' }),
        (n) => n === 1,
      );
      await until(
        "fs_plugin preview generated",
        () => session.probe({ action: "text", selector: '[data-testid="preview-code"]' }),
        (t) => typeof t === "string" && t.includes("FW_REGISTER_FS_PLUGIN("),
      );

      // Invalid name disables Create (error); unrecognized .msg gives warning only and allows Create!
      await session.probe({ action: "select", selector: '[data-testid="kind-select"]', value: "algorithm" });
      await session.probe({ action: "input", selector: '[data-testid="name-input"]', value: "123invalid" });
      await until(
        "Create disabled on error",
        () => session.probe({ action: "disabled", selector: '[data-testid="btn-create"]' }),
        (d) => d === true,
      );

      await session.probe({ action: "input", selector: '[data-testid="name-input"]', value: "WarnAlg" });
      await session.probe({ action: "click", selector: '[data-testid="add-input"]' });
      await session.probe({
        action: "select",
        selector: '[data-testid="prop-input-type-select"]',
        value: "ghost_pkg/msg/UnknownMsg",
      });

      await until(
        "warning reported with 0 errors and Create remains enabled",
        async () => ({
          counts: await session.probe({ action: "text", selector: '[data-testid="problems-count"]' }),
          disabled: await session.probe({ action: "disabled", selector: '[data-testid="btn-create"]' }),
        }),
        (s) => s.counts === "0E / 1W" && s.disabled === false,
      );
      assert.equal(session.cspViolations.length, 0);
    } finally {
      session.panel.dispose();
    }
  });

  test("Symbol Editor hides fs_plugin-only port options on algorithm, and a new call port is used from the start", async () => {
    const api = await editorApi();
    const session = await openSymbolEditor(api);
    try {
      await session.probe({ action: "input", selector: '[data-testid="name-input"]', value: "CallerAlg" });
      assert.equal(await session.probe({ action: "count", selector: '[data-testid="prop-block-file"]' }), 0);
      await session.probe({ action: "click", selector: '[data-testid="add-input"]' });
      assert.equal(await session.probe({ action: "count", selector: '[data-testid="prop-input-coalesce"]' }), 0);
      await session.probe({ action: "click", selector: '[data-testid="add-output"]' });
      assert.equal(await session.probe({ action: "count", selector: '[data-testid="prop-output-guaranteed"]' }), 0);

      // A new call port is no error: the handler that the input starts uses it
      const uses = '[data-testid="cell-on_in-call-uses"]';
      const state = async () => ({
        used: await session.probe({ action: "checked", selector: uses }),
        problems: await session.probe({ action: "text", selector: '[data-testid="problems-count"]' }),
        hint: await session.probe({ action: "text", selector: '[data-testid="unused-call"]' }),
        disabled: await session.probe({ action: "disabled", selector: '[data-testid="btn-create"]' }),
        preview: String(await session.probe({ action: "text", selector: '[data-testid="preview-code"]' })),
      });
      const inUse = (s: Awaited<ReturnType<typeof state>>) =>
        s.used === true &&
        s.problems === "0E / 0W" &&
        s.hint === null &&
        s.disabled === false &&
        s.preview.includes("fw::Context& ctx") &&
        s.preview.includes("CALLS(");
      await session.probe({ action: "click", selector: '[data-testid="add-call"]' });
      await until("the call port is used by on_in", state, inUse);

      // Unticked, no handler calls it: an error that says where to tick it, and its box is still there
      await session.probe({ action: "click", selector: uses });
      await until(
        "the unused call port",
        state,
        (s) =>
          s.used === false &&
          s.problems === "1E / 0W" &&
          /tick U in the row of the handler that calls it/.test(String(s.hint)) &&
          s.disabled === true,
      );
      await session.probe({ action: "click", selector: uses });
      await until("used again", state, inUse);
      assert.equal(session.cspViolations.length, 0);
    } finally {
      session.panel.dispose();
    }
  });

  test("a block with no handler says so; its one handler is operator() again unless it has a name of its own", async () => {
    const session = await openSymbolEditor(await editorApi());
    const at = (testId: string) => `[data-testid="${testId}"]`;
    const click = (testId: string) => session.probe({ action: "click", selector: at(testId) });
    const input = (testId: string, value: string) => session.probe({ action: "input", selector: at(testId), value });
    const text = (selector: string) => session.probe({ action: "text", selector });
    const head = `${at("handler-matrix")} .se-section-head > span`;
    const rows = () => session.probe({ action: "texts", selector: ".se-handler-method" }) as Promise<string[]>;
    const code = async () => String(await text(at("preview-code")));
    const role = (value: string) => session.probe({ action: "select", selector: at("prop-input-role"), value });
    const until1 = (what: string, want: string[]) =>
      until(what, rows, (r) => JSON.stringify(r) === JSON.stringify(want));
    try {
      await input("name-input", "One");
      await until1("a function that nothing starts yet", ["One"]);
      await click("form-class");
      await until(
        "no handler in a class",
        () => text(head),
        (t) => t === "Handlers (0)",
      );
      assert.match(String(await text(at("no-handlers"))), /add a trigger or sync input/);
      await settled();
      assert.equal(await text(head), "Handlers (0)", "fw's answer is an error, which brings no row back");

      // A period, and none again: the section stays
      await input("prop-block-period-period-amount", "50");
      await until1("the period starts it", ["operator()"]);
      await input("prop-block-period-period-amount", "");
      await until(
        "no handler again",
        () => text(head),
        (t) => t === "Handlers (0)",
      );

      // A sync input alone is an error that fw finds before it gets to the handlers, to the trigger input's beside it too
      await click("add-input");
      await until1("one input", ["operator()"]);
      await role("sync");
      await click("add-input");
      await settled();
      assert.equal(await text(head), "Handlers (0)");
      assert.match(String(await text(at("no-handlers"))), /once the errors under Problems are fixed/);

      // Two inputs: each handler can be named. With one left, a name of the user's own stays until it is taken away.
      await click("pin-in-0");
      await role("trigger");
      await until1("two inputs", ["on_in", "on_in1"]);
      await click("handler-row-0");
      await input("prop-handler-method", "take");
      await until1("named", ["take", "on_in1"]);
      await click("remove-input-1");
      await until1("the name stays", ["take"]);
      const hint = await until("what to do for operator()", () => text(at("handler-hint-0")));
      assert.match(String(hint), /clear its name and it is operator\(\)/);
      await until("registered", code, (c) => c.includes("&One::take"));
      await click("handler-row-0");
      await input("prop-handler-method", "");
      await settled();
      assert.equal(await session.probe({ action: "count", selector: at("prop-handler-method") }), 1, "still typing");
      await session.probe({ action: "leave", selector: at("prop-handler-method") });
      await until1("without a name", ["operator()"]);
      await until("written so", code, (c) => /void operator\(\)\(/.test(c) && !c.includes("ON("));

      // One the user did not name goes back by itself
      await click("add-input");
      await click("add-output");
      await until1("two inputs again", ["on_in", "on_in1"]);
      await click("cell-on_in-out-emits");
      await click("cell-on_in-out-emits");
      await click("remove-input-1");
      await until1("one left", ["operator()"]);
      assert.equal(await session.probe({ action: "count", selector: at("handler-hint-0") }), 0);
      assert.equal(session.cspViolations.length, 0);
    } finally {
      session.panel.dispose();
    }
  });

  test("what fw does not take is greyed with its reason, a file is among the types, and an input says its queue", async () => {
    const session = await openSymbolEditor(await editorApi());
    const at = (testId: string) => `[data-testid="${testId}"]`;
    const click = (selector: string) => session.probe({ action: "click", selector });
    const select = (testId: string, value: string) => session.probe({ action: "select", selector: at(testId), value });
    const text = async (selector: string) => String(await session.probe({ action: "text", selector }));
    const disabled = (selector: string) => session.probe({ action: "disabled", selector });
    const option = (value: string) => `.se-combo-menu [data-value="${value}"]`;
    const greyed = async (value: string) => {
      const attr = await session.probe({ action: "attr", selector: option(value), name: "aria-disabled" });
      return [attr === "true", await disabled(option(value))]; // disabled, a press on it would take the keys off the menu
    };
    const openMenu = (testId: string) => click(`${at(testId)} .se-combo-trigger`);
    const good = (what: string, code: RegExp) =>
      until(
        what,
        async () => ({ problems: await text(at("problems-count")), code: await text(at("preview-code")) }),
        (s) => s.problems === "0E / 0W" && code.test(s.code),
      );
    try {
      await session.probe({ action: "input", selector: at("name-input"), value: "Paired" });
      for (const index of [0, 1]) {
        await click(at("add-input"));
        await click(at(`pin-in-${index}`));
        assert.match(await text(at("prop-input-queue-default")), /: depth 1, only the newest value is kept; n when/);
        await select("prop-input-role", "sync");
        assert.match(await text(at("prop-input-queue-default")), /: depth 10, drop_oldest; n when/);
      }
      await click(at("prop-input-queue"));
      assert.equal(await session.probe({ action: "count", selector: at("prop-input-queue-default") }), 0);
      await good("its own queue", /QUEUE\(16, drop_oldest\)/);

      // A slop, which goes with sync_exact, and is greyed beside it
      const slop = "prop-block-options-sync_slop";
      await click(at("symbol-header"));
      await session.probe({ action: "input", selector: at(`${slop}-amount`), value: "5" });
      await good("a slop", /SYNC_SLOP\(std::chrono::milliseconds\(5\)\)/);
      await click(at("prop-block-options-sync_exact"));
      await until("greyed", () => disabled(at(`${slop}-off`)), Boolean);
      assert.match(await text(`.se-field:has(> ${at(`${slop}-off`)})`), /pairs equal times only/);
      const exact = await good("equal times only", /SYNC_EXACT/);
      assert.ok(!exact.code.includes("SYNC_SLOP"), exact.code);

      // A shared resource is read or write, a file read or read_write
      await click(at("add-resource"));
      await openMenu("prop-resource-access");
      assert.match(await text(option("read_write")), /for a fw\/File only/);
      await click(option("read_write"));
      assert.equal(await session.probe({ action: "value", selector: at("prop-resource-access") }), "read");
      assert.deepEqual(
        [await greyed("read_write"), await greyed("write")],
        [
          [true, false],
          [false, false],
        ],
      );
      await click(option("write"));
      await openMenu("prop-resource-type-select");
      assert.match(await text(option("fw/File")), /a file that a library reads and writes itself/);
      await click(option("fw/File"));
      await until(
        "a file is not written alone",
        () => session.probe({ action: "value", selector: at("prop-resource-access") }),
        (v) => v === "read",
      );
      await openMenu("prop-resource-access");
      assert.deepEqual(
        [await greyed("read_write"), await greyed("write")],
        [
          [false, false],
          [true, false],
        ],
      );
      await click(option("read_write"));
      await good("the file", /fw::File/);
      assert.equal(session.cspViolations.length, 0);
    } finally {
      session.panel.dispose();
    }
  });

  test("an input that no block feeds is marked with what gives it, and one that a file can give says so", async () => {
    const plugin = { prefix: "notes", outputs: [{ name: "count", type: "fw/int32" }] };
    const prefix = path.join(root, "install");
    const given = installPackage(prefix, "given_pkg", [manifestBlock("Notes", "fs_plugin", plugin)]);
    writeSetup([prefix]);
    const structs = path.join(root, "params/given.hpp");
    fs.mkdirSync(path.dirname(structs), { recursive: true });
    fs.writeFileSync(
      structs,
      `#pragma once
#include "fw/fw.hpp"
namespace ws_pkg {
struct GivenGains { double p = 1.0; };
struct GivenWheels { double radius = 0; };
}
FW_PARAMS(ws_pkg::GivenGains, FIELD(p, DEFAULT(1.0)))
FW_HARDWARE(ws_pkg::GivenWheels, FIELD(radius, UNIT("m")))
`,
    );
    const session = await openSymbolEditor(await editorApi());
    const at = (testId: string) => `[data-testid="${testId}"]`;
    const probe = (action: "click" | "text", testId: string) => session.probe({ action, selector: at(testId) });
    const select = (testId: string, value: string) => session.probe({ action: "select", selector: at(testId), value });
    const count = (selector: string) => session.probe({ action: "count", selector });
    const note = (words: RegExp) =>
      until(
        String(words),
        () => session.probe({ action: "text", selector: ".se-props .se-props-note" }),
        (t) => words.test(String(t)),
      );
    const add = async (index: number) => {
      await probe("click", "add-input");
      await probe("click", `pin-in-${index}`);
      await select("prop-input-role", "latest");
    };
    try {
      for (const [index, [id, source, words]] of (
        [
          ["ws_pkg::GivenGains", "params", /a config file gives them/],
          ["ws_pkg::GivenWheels", "hardware", /robot:\/\//],
        ] as const
      ).entries()) {
        await add(index);
        await select("prop-input-type-select", id);
        await note(words);
        assert.equal(await count(`${at(`pin-in-${index}`)} [data-source="${source}"]`), 1);
        assert.equal(await count(`${at(`pin-in-${index}`)} .se-tag-label`), 0, "one mark, not two");
      }
      await add(2);
      await select("prop-input-type-select", "__cpp__"); // the menu's "C++ as written"
      await session.probe({ action: "input", selector: at("prop-input-type-cpp"), value: "fw::TfBuffer" });
      await note(/tf_buffer/);
      assert.equal(await count(`${at("pin-in-2")} [data-source="tf"]`), 1);

      // A plugin reads notes://<file> into a fw/int32
      await add(3);
      await select("prop-input-type-select", "fw/int32");
      await note(/notes:\/\/<file>/);
      assert.equal(await count(`${at("pin-in-3")} .source-mark`), 0, "a block can give it as well");
      await select("prop-input-role", "trigger");
      await until(
        "a trigger input waits for data, not for a file",
        () => count(".se-props .se-props-note"),
        (n) => n === 0,
      );
      assert.equal(session.cspViolations.length, 0);
    } finally {
      session.panel.dispose();
      given.remove();
      fs.rmSync(structs, { force: true });
      writeSetup();
    }
  });

  test("a tab closed with what no file has asks first: kept, it is there as it was; discarded or created, it is gone", async () => {
    const api = await editorApi();
    const manager = api.specEditor!;
    const { discards } = manager;
    const asked: string[] = [];
    let answer = false;
    manager.discards = async (what, detail) => {
      asked.push(`${what}. ${detail}`);
      return answer;
    };
    const at = (testId: string) => `[data-testid="${testId}"]`;
    const shows = (
      session: SpecEditorSession,
      what: string,
      testId: string,
      want: unknown,
      action: "value" | "count",
    ) =>
      until(
        what,
        () => session.probe({ action, selector: at(testId) }),
        (v) => v === want,
      );
    const name = (session: SpecEditorSession, value: string) =>
      session.probe({ action: "input", selector: at("name-input"), value });
    try {
      const untouched = await openSymbolEditor(api);
      untouched.panel.dispose();
      await settled();
      assert.deepEqual(asked, [], "nothing was changed");

      const first = await openSymbolEditor(api);
      await name(first, "Halfway");
      await first.probe({ action: "click", selector: at("add-input") });
      await first.probe({ action: "select", selector: at("prop-input-type-select"), value: "__new__" });
      await shows(first, "the New type page", "subview-bar", 1, "count");
      assert.equal(first.unsaved?.newType, undefined, "it is as it started");
      await name(first, "HalfPose");
      await until("known at once", () => first.unsaved?.newType?.spec.name === "HalfPose");
      first.panel.dispose();
      const again = (await until(
        "open again",
        () => manager.lastSession,
        (s) => s !== null && s !== first,
      ))!;
      assert.deepEqual(asked, ["the new algorithm 'Halfway'. It is not created: no file has it."]);
      assert.equal(again.tell, first.tell, "it tells who opened the first");
      await shows(again, "the New type page, as it was", "name-input", "HalfPose", "value");
      await again.probe({ action: "click", selector: at("btn-subview-back") });
      await shows(again, "the block under it", "name-input", "Halfway", "value");
      assert.equal(await again.probe({ action: "count", selector: at("pin-in-0") }), 1);
      await until(
        "fw's answer for it",
        () => again.probe({ action: "text", selector: at("preview-code") }),
        (t) => /FW_REGISTER_ALGORITHM\(Halfway/.test(String(t)),
      );
      answer = true;
      again.panel.dispose();
      await until("asked again", () => asked.length === 2);
      await settled();
      assert.equal(manager.lastSession, null, "gone");

      const whole = await openSymbolEditor(api);
      await name(whole, "WholeBlock");
      await whole.probe({ action: "click", selector: at("add-input") });
      await until(
        "it can be created",
        () => whole.probe({ action: "text", selector: at("preview-code") }),
        (t) => /FW_REGISTER_ALGORITHM\(WholeBlock,\s*INPUTS/.test(String(t)),
      );
      createdFiles.push(path.join(root, "algorithms/WholeBlock"));
      await whole.probe({ action: "click", selector: at("btn-create") });
      await shows(whole, "created", "created-banner", 1, "count");
      await until("a file has it", () => whole.unsaved === null);
      assert.equal(whole.kept.options.editTarget, "algorithms/WholeBlock/WholeBlock.cpp#WholeBlock");
      whole.panel.dispose();
      await settled();
      assert.equal(asked.length, 2, "nothing to ask");
    } finally {
      manager.discards = discards;
    }
  });

  // The table is the spec over fw's last answer, the code is fw's alone: they agree after every step, in any order
  test("another kind says what it leaves out, and the kind that has it brings it back", async () => {
    const session = await openSymbolEditor(await editorApi());
    const at = (id: string) => `[data-testid="${id}"]`;
    const click = (id: string) => session.probe({ action: "click", selector: at(id) });
    const choose = (id: string, value: string) => session.probe({ action: "select", selector: at(id), value });
    const count = (selector: string) => session.probe({ action: "count", selector });
    const left = (what: string, lines: string[]) =>
      until(
        what,
        () => session.probe({ action: "texts", selector: `${at("left-by-kind")} .se-todo-item` }),
        (t) => JSON.stringify(t) === JSON.stringify(lines),
      );
    try {
      await choose("kind-select", "bt_action");
      await session.probe({ action: "input", selector: at("name-input"), value: "Dock" });
      await click("add-output");
      await click("add-input");
      await until(
        "the input's roles",
        () => count(at("prop-input-role")),
        (n) => n === 1,
      );
      await choose("prop-input-role", "inout");
      await left("nothing is left out", []);

      await choose("kind-select", "bt_condition");
      await left("a condition sends nothing", ["outputs: out", "role inout (now latest): in"]);
      assert.equal(await count(at("pin-out-0")), 0);
      await until(
        "a condition that fw takes",
        () => session.probe({ action: "text", selector: at("preview-code") }),
        (t) => String(t).includes("FW_REGISTER_BT_CONDITION(Dock"),
      );
      await click("left-by-kind-dismiss");
      await left("dismissed", []);

      await choose("kind-select", "bt_action");
      await until(
        "the action is as it was",
        () => session.probe({ action: "text", selector: at("preview-code") }),
        (t) => /FW_REGISTER_BT_ACTION\(Dock[^;]*inout[^;]*OUTPUTS\(\("out"/.test(String(t)),
      );
      await left("it has all of it", []);
      assert.equal(session.cspViolations.length, 0);
    } finally {
      session.panel.dispose();
    }
  });

  test("a menu of types has those of the files as they are when it is opened", async () => {
    const session = await openSymbolEditor(await editorApi());
    const file = path.join(root, "types/late_type.hpp");
    const menu = '[data-testid="prop-input-type-select"] .se-combo-trigger';
    const offered = () =>
      session.probe({ action: "attrs", selector: ".se-combo-list .se-combo-opt", name: "data-value" });
    createdFiles.push(file);
    try {
      await session.probe({ action: "click", selector: '[data-testid="add-input"]' });
      await until(
        "the input's type",
        () => session.probe({ action: "count", selector: menu }),
        (n) => n === 1,
      );
      await session.probe({ action: "click", selector: menu });
      const before = (await until("the types", offered, (v) => (v as string[]).includes("fw/float64"))) as string[];
      assert.ok(!before.includes("ws_pkg/LateType"));
      await session.probe({ action: "click", selector: menu }); // closed
      fs.mkdirSync(path.dirname(file), { recursive: true });
      fs.writeFileSync(
        file,
        `#pragma once
#include "fw/fw.hpp"
namespace ws_pkg { struct LateType { double x = 0; }; }
FW_REGISTER_TYPE(ws_pkg::LateType, "ws_pkg/LateType")
`,
      );
      await session.probe({ action: "click", selector: menu });
      await until("the new one", offered, (v) => (v as string[]).includes("ws_pkg/LateType"));
    } finally {
      session.panel.dispose();
    }
  });

  test("what the right panel has is as wide as it", async () => {
    await emptyWindow();
    const session = await openSymbolEditor(await editorApi());
    const wider = () => session.probe({ action: "overflow", selector: ".se-props-body" });
    const count = (selector: string) => session.probe({ action: "count", selector });
    try {
      await session.probe({ action: "click", selector: '[data-testid="add-input"]' });
      await until(
        "the input's MAX_WAIT",
        () => count('[data-testid="prop-input-max_wait-unit"]'),
        (n) => n === 1,
      );
      assert.equal(await wider(), 0, "an input");
      await session.probe({ action: "click", selector: '[data-testid="symbol-header"]' });
      for (const kind of ["algorithm", "bt_action", "bt_stateful", "device", "driver", "fs_plugin", "ros_service_in"]) {
        await session.probe({ action: "select", selector: '[data-testid="kind-select"]', value: kind });
        await until(
          kind,
          () => session.probe({ action: "text", selector: ".se-props-head" }),
          (t) => String(t).startsWith(kind),
        );
        assert.equal(await wider(), 0, kind);
      }
    } finally {
      session.panel.dispose();
    }
  });

  test("a page of any width cuts nothing: the properties are under a narrow one's block, the code beside a wide one's", async () => {
    await emptyWindow();
    const session = await openSymbolEditor(await editorApi());
    const width = (selector: string) => session.probe({ action: "width", selector }) as Promise<number>;
    const add = (list: string) => session.probe({ action: "click", selector: `[data-testid="add-${list}"]` });
    const settings = vscode.workspace.getConfiguration("window");
    const wide = async () => ({
      page: await width(".se-main"),
      stage: await width(".se-stage"),
      drawer: await width(".se-bottom"),
      properties: await width(".se-props"),
    });
    type Wide = Awaited<ReturnType<typeof wide>>;
    const under = (w: Wide) => w.stage === w.page && w.properties === w.page && w.drawer === w.page;
    // How many editors there are side by side, the window's zoom, which makes the page as wide as on another screen, and
    // where things are then
    const pages: [string, number, number, (w: Wide) => boolean][] = [
      ["as narrow as VS Code makes an editor", 3, 5, (w) => w.page < 250 && under(w)],
      ["very narrow", 1, 5, (w) => w.page > 250 && w.page < 500 && under(w)],
      ["narrow", 1, 3, (w) => w.page > 500 && under(w)],
      ["of a usual width", 1, 0, (w) => w.stage + w.properties === w.page && w.drawer === w.stage],
      ["wide", 1, -4, (w) => Math.abs(w.stage + w.drawer + w.properties - w.page) < 2],
    ];
    const sideBySide = (editors: number) =>
      vscode.commands.executeCommand("vscode.setEditorLayout", { orientation: 0, groups: Array(editors).fill({}) });
    try {
      for (const list of ["input", "input", "input", "output", "resource"]) await add(list);
      await until(
        "the ports",
        () => session.probe({ action: "count", selector: "[data-testid^=pin-]" }),
        (n) => n === 4,
      );
      for (const [name, editors, zoom, placed] of pages) {
        await sideBySide(editors);
        await settings.update("zoomLevel", zoom, vscode.ConfigurationTarget.Global);
        await until(`a page that is ${name}`, wide, placed);
        for (const box of [
          ".se-topbar",
          ".se-stage",
          ".se-pin-col-in",
          ".se-pin-col-out",
          ".se-tabs",
          ".se-props-body",
        ])
          assert.equal(await session.probe({ action: "overflow", selector: box }), 0, `${box}, ${name}`);
      }
    } finally {
      session.panel.dispose();
      await sideBySide(1);
      await settings.update("zoomLevel", undefined, vscode.ConfigurationTarget.Global);
    }
  });

  test("on a narrow page a type's fields have the height that its few properties leave", async () => {
    await emptyWindow();
    const session = (await editorApi()).specEditor!.openNewType(root, { initialKind: "type" });
    const settings = vscode.workspace.getConfiguration("window");
    const size = (action: "width" | "height", selector: string) =>
      session.probe({ action, selector }) as Promise<number>;
    try {
      await until("the page", () => session.isReady);
      await settings.update("zoomLevel", 3, vscode.ConfigurationTarget.Global);
      await until(
        "the properties under the fields",
        async () => (await size("width", ".se-props")) - (await size("width", ".se-main")),
        (by) => by === 0,
      );
      const [page, stage] = [await size("height", ".se-main"), await size("height", ".se-stage")];
      assert.ok(stage > 0.44 * page, `${stage} of ${page}`);
    } finally {
      session.panel.dispose();
      await settings.update("zoomLevel", undefined, vscode.ConfigurationTarget.Global);
    }
  });

  test("sync inputs in two groups: each has a handler, a timeout of its own and its way to pair", async () => {
    const session = await openSymbolEditor(await editorApi());
    const at = (testId: string) => `[data-testid="${testId}"]`;
    const click = (testId: string) => session.probe({ action: "click", selector: at(testId) });
    const input = (testId: string, value: string) => session.probe({ action: "input", selector: at(testId), value });
    const select = (testId: string, value: string) => session.probe({ action: "select", selector: at(testId), value });
    const rows = () => session.probe({ action: "texts", selector: ".se-handler-method" }) as Promise<string[]>;
    const code = async () => String(await session.probe({ action: "text", selector: at("preview-code") }));
    const problems = () => session.probe({ action: "text", selector: at("problems-count") });
    const agree = (what: string, want: string[]) =>
      until(
        what,
        async () => ({ rows: await rows(), problems: await problems() }),
        (s) => JSON.stringify(s.rows) === JSON.stringify(want) && s.problems === "0E / 0W",
      );
    try {
      await input("name-input", "Cameras");
      for (const name of ["left", "right", "color", "depth"]) {
        await click("add-input");
        await input("prop-input-name", name);
        await select("prop-input-role", "sync");
      }
      await click("add-output");
      await agree("one group of four", ["Cameras"]);

      await click("pin-in-2");
      await select("prop-input-sync-group", "new");
      await until("color waits for another", problems, (p) => p === "1E / 0W");
      await click("pin-in-3");
      await select("prop-input-sync-group", "1");
      await agree("two groups", ["on_left_right", "on_color_depth"]);
      const pins = () => session.probe({ action: "texts", selector: ".se-pin-type" }) as Promise<string[]>;
      assert.match((await pins())[0]!, /sync · with right/);

      await select("add-handler", "sync_timeout:color,depth");
      await agree("a timeout for the second", ["on_left_right", "on_color_depth", "on_color_depth_timeout"]);
      await click("handler-row-0");
      await click("prop-handler-sync_exact");
      const written = await until("the first by equal stamps", code, (c) => c.includes("SYNC_EXACT"));
      const text = written.replace(/\s+/g, " ");
      assert.match(
        text,
        /ON_SYNC\(\(\("left", double\), \("right", double\)\), &Cameras::on_left_right,[^&]* SYNC_EXACT\)/,
      );
      assert.match(
        text,
        /&Cameras::on_color_depth, EMITS\("out"\)\), SYNC_TIMEOUT\([^)]*100\), &Cameras::on_color_depth_timeout/,
      );

      await until(
        "created",
        async () => (await session.probe({ action: "disabled", selector: at("btn-create") })) === false,
      );
      await click("btn-create");
      createdFiles.push(path.join(root, "algorithms/Cameras"));
      await until("the banner", () => session.probe({ action: "count", selector: at("created-banner") }));
      const file = fs.readFileSync(path.join(root, "algorithms/Cameras/Cameras.cpp"), "utf8");
      assert.equal(file.match(/ON_SYNC\(/g)?.length, 2);
      assert.equal(session.cspViolations.length, 0);
    } finally {
      session.panel.dispose();
    }
  });

  test("the Handlers table says what the code registers, whatever is added, removed and renamed", async () => {
    const session = await openSymbolEditor(await editorApi());
    const at = (testId: string) => `[data-testid="${testId}"]`;
    const click = (selector: string) => session.probe({ action: "click", selector });
    const input = (testId: string, value: string) => session.probe({ action: "input", selector: at(testId), value });
    const select = (testId: string, value: string) => session.probe({ action: "select", selector: at(testId), value });
    const texts = async (selector: string) => ((await session.probe({ action: "texts", selector })) as string[]).sort();
    const shown = async () => {
      const code = String(await session.probe({ action: "text", selector: at("preview-code") }));
      const registered = [...code.matchAll(/&\w+::(\w+)((?:,\s*(?:USES|EMITS)\([^)]*\))*)/g)];
      const ticks = `${at("handler-matrix")} input:checked`;
      return {
        rows: await texts(".se-handler-method"),
        ticked: ((await session.probe({ action: "attrs", selector: ticks, name: "data-testid" })) as string[]).sort(),
        methods: registered.map(([, method]) => method!).sort(),
        marked: registered
          .flatMap(([, method, marks]) =>
            [...marks!.matchAll(/(USES|EMITS)\(([^)]*)\)/g)].flatMap(([, mark, ports]) =>
              [...ports!.matchAll(/"(\w+)"/g)].map(([, port]) => `cell-${method}-${port}-${mark!.toLowerCase()}`),
            ),
          )
          .sort(),
        problems: await session.probe({ action: "text", selector: at("problems-count") }),
      };
    };
    const agree = (what: string, methods: string[], more: (ticked: string[]) => boolean = () => true) =>
      until(what, shown, (s) => {
        const same = (a: string[], b: string[]) => JSON.stringify(a) === JSON.stringify(b);
        return (
          same(s.rows, [...methods].sort()) &&
          same(s.methods, s.rows) &&
          same(s.ticked, s.marked) &&
          s.problems === "0E / 0W" &&
          more(s.ticked)
        );
      });
    const pins = () => texts('[data-testid^="pin-in-"] .se-pin-name-line > span:not([class])');
    try {
      await input("name-input", "Table");
      await click(at("add-call"));
      await click(at("add-input"));
      await agree("a call, then an input", ["on_in", "on_call_reply"]);
      await click(at("add-input"));
      await click(at("add-output"));
      await agree("another input, and an output", ["on_in", "on_in1", "on_call_reply"]);

      // A tick makes the handler the spec's own; the ports added later still bring theirs
      await click(at("cell-on_in1-out-emits"));
      await agree(
        "one sends nothing",
        ["on_in", "on_in1", "on_call_reply"],
        (t) => !t.includes("cell-on_in1-out-emits"),
      );
      await click(at("add-input"));
      await agree("a third input", ["on_in", "on_in1", "on_in2", "on_call_reply"]);
      await click(`${at("periph-call-0")} button`);
      await agree("the call taken away", ["on_in", "on_in1", "on_in2"], (t) => !t.some((c) => c.includes("-call-")));

      // Typed over a name that another input has: only the whole new name reaches the block
      await click(at("pin-in-2"));
      await input("prop-input-name", "in1");
      await settled();
      assert.deepEqual(await pins(), ["in", "in1", "in2"]);
      await input("prop-input-name", "in10");
      await agree("in2 is in10", ["on_in", "on_in1", "on_in10"]);
      assert.deepEqual(await pins(), ["in", "in1", "in10"]);

      // The period's handler is there as soon as there is a period, and it is the block's: one place sets it
      await click(at("symbol-header"));
      await input("prop-block-period-period-amount", "50");
      await agree("a period", ["on_in", "on_in1", "on_in10", "on_period"]);

      // What the user adds is theirs to remove, and stays away; the others go with what brings them
      await select("add-handler", "configure");
      await agree("on_configure", ["on_in", "on_in1", "on_in10", "on_period", "on_configure"]);
      assert.equal(await session.probe({ action: "count", selector: '[aria-label="Remove handler"]' }), 1);
      await click('[aria-label="Remove handler"]');
      await agree("without it", ["on_in", "on_in1", "on_in10", "on_period"]);
      for (const left of [["on_in1", "on_in10"], ["on_in10"]]) {
        await click(at("remove-input-0"));
        await agree(`${left.length} inputs left`, [...left, "on_period"]);
      }
      await click(at("remove-input-0"));
      await until(
        "the period alone starts it: one function, which needs no name",
        async () => ({
          ...(await shown()),
          code: await session.probe({ action: "text", selector: at("preview-code") }),
        }),
        (s) => String(s.rows) === "operator()" && /void operator\(\)\(/.test(String(s.code)) && s.methods.length === 0,
      );

      // A device's open and close are taken away for good, one after the other
      await select("kind-select", "device");
      await until(
        "the device",
        () => texts(".se-handler-method"),
        (rows) => ["open", "close"].every((m) => rows.includes(m)),
      );
      for (const left of [1, 0]) {
        await click('[aria-label="Remove handler"]');
        await until(
          `${left} of the two left`,
          () => session.probe({ action: "count", selector: '[aria-label="Remove handler"]' }),
          (n) => n === left,
        );
      }
      await settled();
      assert.deepEqual(
        (await texts(".se-handler-method")).filter((m) => m === "open" || m === "close"),
        [],
      );
      assert.equal(session.cspViolations.length, 0);
    } finally {
      session.panel.dispose();
    }
  });
});

suite("Type Editor & Pin New-Type Sub-View (2a.4)", () => {
  const at = (id: string) => `[data-testid="${id}"]`;
  const createdFiles: string[] = [];
  let origPackageXml: string | null = null;
  let origCmake: string | null = null;

  suiteSetup(() => {
    writeSetup();
    const pkgPath = path.join(root, "package.xml");
    if (fs.existsSync(pkgPath)) origPackageXml = fs.readFileSync(pkgPath, "utf8");
    fs.writeFileSync(
      pkgPath,
      `<package format="3"><name>ws_pkg</name><version>0.1.0</version><description>t</description><maintainer email="a@b.c">t</maintainer><license>MIT</license><buildtool_depend>ament_cmake</buildtool_depend></package>\n`,
    );
    const cmakePath = path.join(root, "CMakeLists.txt");
    if (fs.existsSync(cmakePath)) origCmake = fs.readFileSync(cmakePath, "utf8");
    else fs.writeFileSync(cmakePath, "cmake_minimum_required(VERSION 3.16)\nproject(ws_pkg)\n");
  });

  suiteTeardown(async () => {
    await vscode.commands.executeCommand("workbench.action.closeAllEditors");
    for (const f of createdFiles) {
      try {
        fs.rmSync(f, { recursive: true, force: true });
      } catch {
        // already cleaned
      }
    }
    if (origPackageXml !== null) fs.writeFileSync(path.join(root, "package.xml"), origPackageXml);
    if (origCmake !== null) fs.writeFileSync(path.join(root, "CMakeLists.txt"), origCmake);
    else {
      try {
        fs.unlinkSync(path.join(root, "CMakeLists.txt"));
      } catch {
        // ignore
      }
    }
  });

  test("Type Editor creates all 7 non-block kinds, D2 params YAML, and imports robot.yaml hardware lists", async () => {
    const api = await editorApi();
    assert.ok(api.specEditor);
    const session = api.specEditor.openNewType(root, {
      initialKind: "params",
      robotHardware: [
        { key: "wheel_radius", value: "0.08", unit: "m" },
        { key: "imu_rpy", value: "[0.0, 0.0, 1.57]", unit: "rad", isList: true },
      ],
    });
    session.confirmBuild = async () => undefined;
    session.tell = () => {};
    try {
      await until("type editor ready", () => session.isReady);
      await until(
        "kind select ready",
        () => session.probe({ action: "count", selector: '[data-testid="kind-select"]' }),
        (n) => n === 1,
      );

      const waitReadyCreate = async (expectedSubstring: string) => {
        await until(
          `preview includes ${expectedSubstring}`,
          async () => ({
            preview: await session.probe({ action: "text", selector: '[data-testid="preview-code"]' }),
            disabled: await session.probe({ action: "disabled", selector: '[data-testid="btn-create"]' }),
          }),
          (s) => typeof s.preview === "string" && s.preview.includes(expectedSubstring) && s.disabled === false,
        );
      };

      // 1) params + group + config/<name>.yaml
      await session.probe({ action: "input", selector: '[data-testid="name-input"]', value: "FilterParams" });
      await session.probe({ action: "click", selector: '[data-testid="add-group"]' });
      await session.probe({ action: "select", selector: '[data-testid="cell-fields-0-group"]', value: "tuning" });
      await waitReadyCreate('GROUP("tuning"');
      await session.probe({ action: "click", selector: '[data-testid="btn-create"]' });
      await until(
        "params created",
        () => session.probe({ action: "count", selector: '[data-testid="btn-create-params-yaml"]' }),
        (n) => n === 1,
      );
      createdFiles.push(path.join(root, "params/filter_params.hpp"));
      assert.ok(fs.existsSync(path.join(root, "params/filter_params.hpp")));

      await session.probe({ action: "click", selector: '[data-testid="btn-create-params-yaml"]' });
      await until("params yaml created", () => fs.existsSync(path.join(root, "config/filter_params.yaml")));
      createdFiles.push(path.join(root, "config/filter_params.yaml"));
      assert.match(fs.readFileSync(path.join(root, "config/filter_params.yaml"), "utf8"), /gain: 1/);

      // 2) hardware + robot.yaml one-click import including numeric list
      await session.probe({ action: "select", selector: '[data-testid="kind-select"]', value: "hardware" });
      await session.probe({ action: "input", selector: '[data-testid="name-input"]', value: "BotGeom" });
      await until(
        "robot hardware import bar shown",
        () => session.probe({ action: "count", selector: '[data-testid="import-all-robot-hw"]' }),
        (n) => n === 1,
      );
      await session.probe({ action: "click", selector: '[data-testid="import-all-robot-hw"]' });
      await waitReadyCreate("std::vector<double> imu_rpy");
      await session.probe({ action: "click", selector: '[data-testid="btn-create"]' });
      await until("hardware written", () => fs.existsSync(path.join(root, "params/bot_geom.hpp")));
      createdFiles.push(path.join(root, "params/bot_geom.hpp"));
      assert.match(fs.readFileSync(path.join(root, "params/bot_geom.hpp"), "utf8"), /FW_HARDWARE\(ws_pkg::BotGeom/);

      // 3) type with cow + store (switch from enum so fields don't carry vector imu_rpy which FW_COW_TYPE rejects!)
      await session.probe({ action: "select", selector: '[data-testid="kind-select"]', value: "enum" });
      await session.probe({ action: "input", selector: '[data-testid="name-input"]', value: "NavMode" });
      await waitReadyCreate("FW_ENUM(ws_pkg::NavMode");
      await session.probe({ action: "click", selector: '[data-testid="btn-create"]' });
      await until("enum written", () => fs.existsSync(path.join(root, "types/nav_mode.hpp")));
      createdFiles.push(path.join(root, "types/nav_mode.hpp"));

      await session.probe({ action: "select", selector: '[data-testid="kind-select"]', value: "type" });
      await session.probe({ action: "input", selector: '[data-testid="name-input"]', value: "TrackState" });
      await session.probe({ action: "click", selector: '[data-testid="type-cow"]' });
      await session.probe({ action: "click", selector: '[data-testid="type-store"]' });
      await waitReadyCreate("FW_COW_TYPE(ws_pkg::TrackState");
      await session.probe({ action: "click", selector: '[data-testid="btn-create"]' });
      await until(
        "type hpp & cpp written",
        () =>
          fs.existsSync(path.join(root, "types/track_state.hpp")) &&
          fs.existsSync(path.join(root, "types/track_state.cpp")),
      );
      createdFiles.push(path.join(root, "types/track_state.hpp"), path.join(root, "types/track_state.cpp"));

      // 5) msg with constant
      await session.probe({ action: "select", selector: '[data-testid="kind-select"]', value: "msg" });
      await session.probe({ action: "input", selector: '[data-testid="name-input"]', value: "EkfState" });
      await session.probe({ action: "click", selector: '[data-testid="add-constant"]' });
      await waitReadyCreate("uint8 MODE=0");
      await session.probe({ action: "click", selector: '[data-testid="btn-create"]' });
      await until("msg written", () => fs.existsSync(path.join(root, "msg/EkfState.msg")));
      createdFiles.push(path.join(root, "msg/EkfState.msg"));

      // 6) service (fw_spec 1.3)
      await session.probe({ action: "select", selector: '[data-testid="kind-select"]', value: "service" });
      await session.probe({ action: "input", selector: '[data-testid="name-input"]', value: "ComputePath" });
      await waitReadyCreate("struct Request");
      await session.probe({ action: "click", selector: '[data-testid="btn-create"]' });
      await until("service written", () => fs.existsSync(path.join(root, "types/compute_path.hpp")));
      createdFiles.push(path.join(root, "types/compute_path.hpp"));
      assert.match(
        fs.readFileSync(path.join(root, "types/compute_path.hpp"), "utf8"),
        /FW_REGISTER_TYPE\(ws_pkg::ComputePath::Response/,
      );

      // 7) file_validator
      await session.probe({ action: "select", selector: '[data-testid="kind-select"]', value: "file_validator" });
      await session.probe({ action: "input", selector: '[data-testid="name-input"]', value: "sqlite_fmt" });
      await waitReadyCreate('FW_REGISTER_FILE_VALIDATOR("sqlite_fmt"');
      await session.probe({ action: "click", selector: '[data-testid="btn-create"]' });
      await until("validator written", () => fs.existsSync(path.join(root, "types/sqlite_fmt_validator.cpp")));
      createdFiles.push(path.join(root, "types/sqlite_fmt_validator.cpp"));

      assert.equal(session.cspViolations.length, 0);
    } finally {
      session.panel.dispose();
    }
  });

  test("a choice is there once, the default one too; and a problem is marked where it is, and goes there", async () => {
    writeSetup(["/opt/ros/humble"]); // for a .msg to choose
    const session = (await editorApi()).specEditor!.openNewType(root, { initialKind: "type" });
    const choose = (id: string, value: string) => session.probe({ action: "select", selector: at(id), value });
    const click = (selector: string) => session.probe({ action: "click", selector });
    const texts = (selector: string) => session.probe({ action: "texts", selector });
    const code = (what: string, ok: (t: string) => boolean) =>
      until(
        what,
        () => session.probe({ action: "text", selector: at("preview-code") }),
        (t) => ok(String(t)),
      );
    const there = (selector: string, n = 1) =>
      until(
        selector,
        () => session.probe({ action: "count", selector }),
        (m) => m === n,
      );
    try {
      await until("type editor ready", () => session.isReady);
      await there(at("leaves-wire"));
      const message = '[data-path="/wire"]';
      await click(at("leaves-wire"));
      await there(`${message}.se-field-error`);
      assert.match(String(await session.probe({ action: "text", selector: message })), /choose the \.msg it crosses/);
      await click(at("tab-problems"));
      await click(at("problem-item-0"));
      await until("the message's menu", () => session.probe({ action: "focused", selector: message }));
      await choose("leaves-msg-select", "geometry_msgs/msg/Pose");
      await there(`${message}.se-field-error`, 0);
      // A member's: the cell of the table that it is of
      const name = '[data-path="/fields/0/name"]';
      await session.probe({ action: "input", selector: at("cell-fields-0-name"), value: "2x" });
      await there(`${name}.se-field-error`);
      await click(at("tab-preview"));
      await until(
        "why nothing is previewed",
        () => session.probe({ action: "text", selector: at("preview-pane") }),
        (t) => t === "Fix the errors in Problems to preview the files",
      );
      await click(at("tab-problems"));
      await click(at("problem-item-0"));
      await until("the member's name", () => session.probe({ action: "focused", selector: name }));
      await session.probe({ action: "input", selector: at("cell-fields-0-name"), value: "x" });

      await click(at("tab-preview"));
      await choose("kind-select", "service");
      const ok = at("cell-response-0-init");
      await there(ok);
      assert.deepEqual(await texts(`${ok} option`), ["true", "false"]);
      assert.equal(await session.probe({ action: "value", selector: ok }), "false", "what it is without one");
      await choose("cell-response-0-init", "true");
      await code("it starts as true", (t) => /bool ok = true/.test(t));
      await choose("cell-response-0-init", "false");
      await code("and false", (t) => /bool ok = false/.test(t));

      await choose("kind-select", "params");
      await there(at("add-group"));
      await click(at("add-group"));
      await choose("cell-fields-0-group", "tuning");
      const persist = `${at("cell-group-0-persist")} .se-combo-trigger`;
      assert.equal(await session.probe({ action: "text", selector: persist }), "ask (default)");
      await click(persist);
      assert.deepEqual(await texts(".se-combo-list .se-combo-opt-label"), ["ask (default)", "never"]);
      await click(persist);
      await choose("cell-group-0-persist", "never");
      await code("never", (t) => t.includes("PERSIST(never)"));
      await choose("cell-group-0-persist", "ask");
      await code("ask, as without it", (t) => t.includes('GROUP("tuning"') && !t.includes("PERSIST"));
      assert.equal(session.cspViolations.length, 0);
    } finally {
      session.panel.dispose();
      writeSetup();
    }
  });

  // Which types a field can have is said in the editor (shared/spec_fields.ts): in fw's schema a field's type is a text
  test("fw takes every type the Type Editor offers for a field, the project's own unbuilt ones too", async () => {
    const own: Record<string, string> = {
      "types/offered_pose.hpp": `#pragma once
#include "fw/fw.hpp"
namespace ws_pkg { struct OfferedPose { double x = 0; }; }
FW_REGISTER_TYPE(ws_pkg::OfferedPose, "ws_pkg/OfferedPose")
`,
      "params/offered_params.hpp": `#pragma once
#include "fw/fw.hpp"
namespace ws_pkg { struct OfferedParams { double gain = 1.0; }; }
FW_PARAMS(ws_pkg::OfferedParams, FIELD(gain, DEFAULT(1.0)))
`,
      "msg/OfferedMsg.msg": "float64 x\n",
    };
    for (const [rel, text] of Object.entries(own)) {
      const file = path.join(root, rel);
      fs.mkdirSync(path.dirname(file), { recursive: true });
      fs.writeFileSync(file, text);
      createdFiles.push(file);
    }
    const ros = "/opt/ros/humble";
    writeSetup([ros]);
    const api = await editorApi();
    const session = api.specEditor!.openNewType(root, { initialKind: "params" });
    const env = {
      ...process.env,
      PATH: `${process.env.FW_BIN_DIR}:${process.env.PATH}`,
      AMENT_PREFIX_PATH: [process.env.FW_TEST_SAMPLE, ros].filter(Boolean).join(":"),
    };
    const client = new SpecClient();
    const { signal } = new AbortController();
    try {
      await until("type editor ready", () => session.isReady);
      for (const [kind, one] of [
        ["params", "ws_pkg::OfferedParams"],
        ["hardware", "bool"],
        ["type", "ws_pkg/OfferedPose"],
        ["service", "ws_pkg/OfferedPose"],
        ["msg", "OfferedMsg"],
        ["msg", "sensor_msgs/Imu"],
      ] as const) {
        await session.probe({ action: "select", selector: '[data-testid="kind-select"]', value: kind });
        const menu = `[data-testid="cell-${kind === "service" ? "request" : "fields"}-0-type"] .se-combo-trigger`;
        await until(
          `${kind}'s first field`,
          () => session.probe({ action: "count", selector: menu }),
          (n) => n === 1,
        );
        await session.probe({ action: "click", selector: menu });
        const listed = { action: "attrs", selector: ".se-combo-list .se-combo-opt", name: "data-value" } as const;
        const bases = (await until(
          `${kind} offers ${one}`,
          () => session.probe(listed),
          (v) => Array.isArray(v) && v.includes(one),
        )) as string[];
        await session.probe({ action: "click", selector: menu }); // closed again
        const fields = bases
          .flatMap((base) => fieldShapes(kind, base).map((shape) => formatFieldType({ base, shape, size: 3 })))
          .map((type, i) => fitField(kind, { ...newField(kind, `f${i}`), type }));
        const lists = kind === "service" ? { request: fields, response: fields } : { fields };
        const spec = { fw_spec: "1.3", kind, name: "Offered", ...lists };
        const checked = await client.check(root, env, spec, undefined, signal);
        assert.ok(checked.ok, JSON.stringify(checked).slice(0, 500));
        const wrong = checked.data.problems.map((p) => [fields[Number(p.path.split("/")[2])]?.type, p.message]);
        assert.deepEqual(wrong, [], `${kind}, of ${fields.length} fields`);
      }
      assert.equal(session.cspViolations.length, 0);
    } finally {
      session.panel.dispose();
      writeSetup();
    }
  });

  test("Symbol Editor pin 'New type…' pushes inline Type Editor sub-view and auto-fills pin upon creation (D3)", async () => {
    const api = await editorApi();
    assert.ok(api.specEditor);
    const session = api.specEditor.openNewBlock(root);
    session.confirmBuild = async () => undefined;
    session.tell = () => {};
    try {
      await until("symbol editor ready", () => session.isReady);
      await until(
        "name input ready",
        () => session.probe({ action: "count", selector: '[data-testid="name-input"]' }),
        (n) => n === 1,
      );

      await session.probe({ action: "input", selector: '[data-testid="name-input"]', value: "PoseFilter" });
      await session.probe({ action: "click", selector: '[data-testid="add-input"]' });
      await until(
        "input type picker ready",
        () => session.probe({ action: "count", selector: '[data-testid="prop-input-type-select"]' }),
        (n) => n === 1,
      );

      // Pick "+ New type…" -> enters inline sub-view in the same panel!
      await session.probe({ action: "select", selector: '[data-testid="prop-input-type-select"]', value: "__new__" });
      await until(
        "inline sub-view active",
        () => session.probe({ action: "count", selector: '[data-testid="subview-bar"]' }),
        (n) => n === 1,
      );

      await session.probe({ action: "input", selector: '[data-testid="name-input"]', value: "NavPose" });
      await until(
        "sub-view preview ready",
        async () => ({
          preview: await session.probe({ action: "text", selector: '[data-testid="preview-code"]' }),
          disabled: await session.probe({ action: "disabled", selector: '[data-testid="btn-subview-create"]' }),
        }),
        (s) =>
          typeof s.preview === "string" &&
          s.preview.includes("FW_REGISTER_TYPE(ws_pkg::NavPose") &&
          s.disabled === false,
      );

      // Click "Create & Use" -> writes types/nav_pose.hpp, pops back, and backfills PoseFilter's input pin!
      await session.probe({ action: "click", selector: '[data-testid="btn-subview-create"]' });
      await until(
        "returned from sub-view to Symbol Editor",
        () => session.probe({ action: "count", selector: '[data-testid="subview-bar"]' }),
        (n) => n === 0,
      );

      createdFiles.push(path.join(root, "types/nav_pose.hpp"));
      assert.ok(fs.existsSync(path.join(root, "types/nav_pose.hpp")));

      await until(
        "parent Symbol Editor backfilled ws_pkg/NavPose into pin and updated preview",
        () => session.probe({ action: "text", selector: '[data-testid="preview-code"]' }),
        (t) =>
          typeof t === "string" &&
          t.includes("PoseFilter") &&
          t.includes("ws_pkg::NavPose") &&
          t.includes('#include "types/nav_pose.hpp"'),
      );
      assert.equal(session.cspViolations.length, 0);
    } finally {
      session.panel.dispose();
    }
  });

  test("BE5 atomic WorkspaceEdit applies cross-file edits with Chinese UTF-8 columns, checks versions, and supports single Undo (2b.3)", async () => {
    const api = await editorApi();
    const cjkHdr = path.join(root, "params", "cjk_params.hpp");
    const extraFile = path.join(root, "types", "cjk_extra.hpp");
    const cmakePath = path.join(root, "CMakeLists.txt");
    const hadCmake = fs.existsSync(cmakePath);
    const origCmake = hadCmake ? fs.readFileSync(cmakePath, "utf8") : null;
    fs.mkdirSync(path.dirname(cjkHdr), { recursive: true });
    const origHdr = [
      "#pragma once",
      '#include "fw/fw.hpp"',
      "namespace ws_pkg {",
      "struct CjkParams {",
      "    /* 濾波係數 */ double alpha = 0.5;",
      "    bool enabled = true;  // 啟用",
      "};",
      "}  // namespace ws_pkg",
      "",
      "FW_PARAMS(ws_pkg::CjkParams,",
      "          FIELD(alpha, DEFAULT(0.5)),",
      "          FIELD(enabled, DEFAULT(true)))",
      "",
    ].join("\n");
    fs.writeFileSync(cjkHdr, origHdr, "utf8");
    if (!hadCmake) fs.writeFileSync(cmakePath, "cmake_minimum_required(VERSION 3.16)\nproject(ws_pkg)\n", "utf8");
    createdFiles.push(cjkHdr, extraFile);

    try {
      const hdrDoc = await vscode.workspace.openTextDocument(vscode.Uri.file(cjkHdr));
      await vscode.window.showTextDocument(hdrDoc);
      const cmakeDoc = await vscode.workspace.openTextDocument(vscode.Uri.file(cmakePath));

      // Snapshot open docs & compute real `fw spec apply --edits --json --stdin-files`
      const envRes = await api.env.get(setupScript);
      assert.ok(envRes.env, envRes.failure ?? "env failed");
      const snap = snapshotOpenProjectDocs(root);
      const showRes = await api.specClient.show(
        root,
        envRes.env!,
        "params/cjk_params.hpp#CjkParams",
        snap.unsaved,
        new AbortController().signal,
      );
      assert.equal(showRes.ok, true);
      if (!showRes.ok) return;
      const spec = structuredClone(showRes.data.items[0]!.spec!);
      (spec.fields as Record<string, unknown>[])[0]!.default = 0.25;
      const applyRes = await api.specClient.apply(
        root,
        envRes.env!,
        "params/cjk_params.hpp#CjkParams",
        spec,
        [],
        snap.unsaved,
        new AbortController().signal,
      );
      assert.equal(applyRes.ok, true);
      if (!applyRes.ok) return;

      // 1) Stale version check: simulate doc version mismatch -> MUST refuse with stale: true
      const staleVersions = new Map(snap.versions);
      staleVersions.set("params/cjk_params.hpp", (snap.versions.get("params/cjk_params.hpp") ?? 1) + 99);
      const staleOutcome = await applySpecPlan(root, applyRes.data, staleVersions, snap.dirtyBefore);
      assert.equal(staleOutcome.ok, false);
      if (!staleOutcome.ok) assert.equal(staleOutcome.stale, true);

      // 2) Cross-file atomic WorkspaceEdit: header edit (with CJK comment on same line!) + CMakeLists edit + create file
      const combinedPlan = {
        ...applyRes.data,
        edits: [
          ...applyRes.data.edits,
          {
            file: "CMakeLists.txt",
            start: { line: 1, col: 1 },
            end: { line: 1, col: 1 },
            text: "# BE5 cross-file marker\n",
          },
        ],
        creates: [{ file: "types/cjk_extra.hpp", text: "#pragma once\n// created atomically\n" }],
      };
      const applied = await applySpecPlan(root, combinedPlan, snap.versions, snap.dirtyBefore);
      assert.equal(applied.ok, true, applied.ok ? "" : applied.error);

      // Verify exact UTF-16 alignment (Chinese comment preserved, both member default & DEFAULT updated!)
      const hdrAfter = hdrDoc.getText();
      assert.ok(hdrAfter.includes("/* 濾波係數 */ double alpha = 0.25;"), `CJK line corrupted: ${hdrAfter}`);
      assert.ok(hdrAfter.includes("DEFAULT(0.25)"), `DEFAULT not updated: ${hdrAfter}`);
      assert.ok(hdrAfter.includes("bool enabled = true;  // 啟用"), `untouched CJK line lost: ${hdrAfter}`);
      assert.ok(cmakeDoc.getText().startsWith("# BE5 cross-file marker\n"), "CMakeLists.txt edit not applied");
      assert.ok(fs.existsSync(extraFile), "atomic createFile not written");

      // 3) Single Undo reverts the header edit in VS Code cleanly
      await vscode.window.showTextDocument(hdrDoc);
      await vscode.commands.executeCommand("undo");
      await until("header reverted by undo", () => hdrDoc.getText().includes("double alpha = 0.5;"));
      assert.ok(hdrDoc.getText().includes("DEFAULT(0.5)"));
    } finally {
      if (hadCmake && origCmake !== null) fs.writeFileSync(cmakePath, origCmake, "utf8");
      else if (!hadCmake) fs.rmSync(cmakePath, { force: true });
      fs.rmSync(extraFile, { force: true });
    }
  });

  test("a port rename via applySpecPlan atomically updates .cpp, *.graph.yaml, and *.graph.layout.json", async () => {
    const api = await editorApi();
    // Use an isolated project root so intentionally broken test graphs left by earlier suites do not block the rename
    const proj = fs.mkdtempSync(path.join(os.tmpdir(), "fw-be8-rename-"));
    try {
      const algDir = path.join(proj, "algorithms");
      const graphDir = path.join(proj, "graphs");
      const typesDir = path.join(proj, "types");
      fs.mkdirSync(algDir, { recursive: true });
      fs.mkdirSync(graphDir, { recursive: true });
      fs.mkdirSync(typesDir, { recursive: true });
      fs.writeFileSync(path.join(proj, "package.xml"), '<package format="3"><name>ws_pkg</name></package>\n', "utf8");

      const vecFile = path.join(typesDir, "ren_vec.hpp");
      const algoFile = path.join(algDir, "ren_algo.cpp");
      const graphFile = path.join(graphDir, "ren_test.graph.yaml");
      const layoutFile = path.join(graphDir, "ren_test.graph.layout.json");

      fs.writeFileSync(
        vecFile,
        '#pragma once\n#include <fw/fw.hpp>\nnamespace ws_pkg { struct RenVec { double v = 0; }; }\nFW_REGISTER_TYPE(ws_pkg::RenVec, "ws_pkg/RenVec");\n',
        "utf8",
      );
      fs.writeFileSync(
        algoFile,
        '#include <fw/fw.hpp>\n#include "types/ren_vec.hpp"\n' +
          "void RenAlgo(const ws_pkg::RenVec& in_sig, ws_pkg::RenVec& out_sig) { out_sig = in_sig; }\n" +
          'FW_REGISTER_ALGORITHM(RenAlgo, INPUTS(("in_sig", ws_pkg::RenVec, trigger)), OUTPUTS(("out_sig", ws_pkg::RenVec)));\n',
        "utf8",
      );
      fs.writeFileSync(
        graphFile,
        "version: 1\nros_distro: humble\nboxes:\n  main:\n    blocks:\n      r1: { algorithm: RenAlgo }\n      other: { algorithm: Unrelated }\n" +
          "edges:\n  - other.out_sig -> r1.in_sig\n  - r1.out_sig -> other.in_sig\n",
        "utf8",
      );
      fs.writeFileSync(
        layoutFile,
        JSON.stringify(
          {
            version: 1,
            nodes: { r1: { x: 10, y: 20 }, other: { x: 100, y: 20 } },
            exposed: { g1: ["other.in_sig", "r1.in_sig", "r1.out_sig"] },
            edges: {
              "other.out_sig -> r1.in_sig": [
                [10, 20],
                [100, 20],
              ],
              "r1.out_sig -> other.in_sig": [
                [20, 30],
                [110, 30],
              ],
            },
          },
          null,
          2,
        ) + "\n",
        "utf8",
      );

      const envRes = await api.env.get(setupScript);
      assert.ok(envRes.env, envRes.failure ?? "env failed");
      const snap = snapshotOpenProjectDocs(proj);
      const showRes = await api.specClient.show(
        proj,
        envRes.env!,
        "algorithms/ren_algo.cpp#RenAlgo",
        snap.unsaved,
        new AbortController().signal,
      );
      assert.equal(showRes.ok, true);
      if (!showRes.ok) return;

      const spec = structuredClone(showRes.data.items[0]!.spec!);
      (spec.inputs as Record<string, unknown>[])[0]!.name = "sig_in";
      (spec.outputs as Record<string, unknown>[])[0]!.name = "sig_out";

      const applyRes = await api.specClient.apply(
        proj,
        envRes.env!,
        "algorithms/ren_algo.cpp#RenAlgo",
        spec,
        [
          { from: "in_sig", to: "sig_in" },
          { from: "out_sig", to: "sig_out" },
        ],
        snap.unsaved,
        new AbortController().signal,
      );
      assert.equal(applyRes.ok, true, applyRes.ok ? "" : applyRes.error);
      if (!applyRes.ok) return;
      assert.equal(applyRes.data.level, "auto", JSON.stringify(applyRes.data.problems));
      assert.deepEqual(applyRes.data.renames.instances, { "graphs/ren_test.graph.yaml": ["r1"] });

      const outcome = await applySpecPlan(proj, applyRes.data, snap.versions, snap.dirtyBefore);
      assert.equal(outcome.ok, true, outcome.ok ? "" : outcome.error);

      const cppAfter = fs.readFileSync(algoFile, "utf8");
      const graphAfter = fs.readFileSync(graphFile, "utf8");
      const layoutAfter = JSON.parse(fs.readFileSync(layoutFile, "utf8")) as {
        edges: Record<string, unknown>;
        exposed: Record<string, string[]>;
      };
      assert.ok(cppAfter.includes('"sig_in"') && cppAfter.includes('"sig_out"'), cppAfter);
      assert.ok(graphAfter.includes("other.out_sig -> r1.sig_in"), graphAfter);
      assert.ok(graphAfter.includes("r1.sig_out -> other.in_sig"), graphAfter);
      assert.ok("other.out_sig -> r1.sig_in" in layoutAfter.edges, JSON.stringify(layoutAfter.edges));
      assert.ok("r1.sig_out -> other.in_sig" in layoutAfter.edges, JSON.stringify(layoutAfter.edges));
      assert.deepEqual(layoutAfter.exposed.g1, ["other.in_sig", "r1.sig_in", "r1.sig_out"]);
    } finally {
      await vscode.commands.executeCommand("workbench.action.closeAllEditors");
      fs.rmSync(proj, { recursive: true, force: true });
    }
  });
});

suite("Block Editor Modify Mode & Entry Points (2b.5)", () => {
  let proj = "";
  const setupScriptLocal = () => path.join(proj, "install/setup.bash");

  suiteSetup(() => {
    writeSetup();
    proj = fs.mkdtempSync(path.join(os.tmpdir(), "fw-2b5-"));
    fs.mkdirSync(path.join(proj, "install"), { recursive: true });
    fs.mkdirSync(path.join(proj, "algorithms"), { recursive: true });
    fs.mkdirSync(path.join(proj, "graphs"), { recursive: true });
    const prefixes = [process.env.FW_TEST_SAMPLE].filter(Boolean).join(":");
    fs.writeFileSync(
      setupScriptLocal(),
      `export PATH="${process.env.FW_BIN_DIR}:$PATH"\nexport AMENT_PREFIX_PATH="${prefixes}"\n`,
      "utf8",
    );
    fs.writeFileSync(
      path.join(proj, "package.xml"),
      '<package format="3"><name>edit_pkg</name><version>0.1.0</version><description>t</description><maintainer email="a@b.c">t</maintainer><license>MIT</license></package>\n',
      "utf8",
    );
    fs.writeFileSync(
      path.join(proj, "CMakeLists.txt"),
      "cmake_minimum_required(VERSION 3.16)\nproject(edit_pkg)\nfind_package(fw REQUIRED)\n",
      "utf8",
    );
  });

  suiteTeardown(async () => {
    await vscode.commands.executeCommand("workbench.action.closeAllEditors");
    if (proj) fs.rmSync(proj, { recursive: true, force: true });
  });

  test("CodeLens opens edit mode, where jumps to source, external change reloads, and the Diff preview and the banners work", async () => {
    const api = await editorApi();
    const algRel = "algorithms/gain.cpp";
    const algPath = path.join(proj, algRel);
    fs.writeFileSync(
      algPath,
      [
        "#include <fw/fw.hpp>",
        "void Gain(const double& in_x, double& out_y) { out_y = in_x * 2.0; }",
        'FW_REGISTER_ALGORITHM(Gain, INPUTS(("in_x", double, trigger)), OUTPUTS(("out_y", double)));',
        "",
      ].join("\n"),
      "utf8",
    );

    const doc = await vscode.workspace.openTextDocument(vscode.Uri.file(algPath));
    await vscode.window.showTextDocument(doc);

    // 1) CodeLens entry point above FW_REGISTER_ALGORITHM
    const lenses = await until(
      "CodeLens above FW_REGISTER_ALGORITHM",
      async () => await vscode.commands.executeCommand<vscode.CodeLens[]>("vscode.executeCodeLensProvider", doc.uri),
      (ls) => Array.isArray(ls) && ls.some((l) => l.command?.command === "fw.openSpecEditor"),
    );
    const lens = lenses!.find((l) => l.command?.command === "fw.openSpecEditor")!;
    assert.equal(lens.range.start.line, 2);

    await vscode.commands.executeCommand(lens.command!.command, ...(lens.command!.arguments ?? []));
    const session = api.specEditor!.lastSession;
    assert.ok(session, "CodeLens opened edit session");
    try {
      await until("edit session ready", () => session!.isReady);
      assert.equal(await session!.probe({ action: "attr", selector: ".se-root", name: "data-editmode" }), "true");
      assert.equal(await session!.probe({ action: "attr", selector: ".se-root", name: "data-readonly" }), "false");
      assert.equal(await session!.probe({ action: "text", selector: '[data-testid="name-text"]' }), "Gain");
      assert.equal(await session!.probe({ action: "count", selector: '[data-testid^="pin-in-"]' }), 1);

      // 2) `where` jump button opens source at the input's line
      await session!.probe({ action: "click", selector: '[data-testid="pin-in-0"]' });
      await until(
        "jump-where button visible",
        () => session!.probe({ action: "count", selector: '[data-testid="btn-jump-where"]' }),
        (n) => Number(n) === 1,
      );
      let jumpedLine = 0;
      session!.openFile = async (_f, line) => {
        jumpedLine = line ?? 0;
      };
      await session!.probe({ action: "click", selector: '[data-testid="btn-jump-where"]' });
      await until("where jumped to line 3", () => jumpedLine === 3);

      // 3) External edit in text editor auto-reloads `show` when webview is clean
      const wsEdit = new vscode.WorkspaceEdit();
      wsEdit.replace(
        doc.uri,
        new vscode.Range(new vscode.Position(1, 0), new vscode.Position(3, 0)),
        [
          "void Gain(const double& in_x, const double& bias, double& out_y) { out_y = in_x * 2.0 + bias; }",
          'FW_REGISTER_ALGORITHM(Gain, INPUTS(("in_x", double, trigger), ("bias", double, latest)), OUTPUTS(("out_y", double)));',
          "",
        ].join("\n"),
      );
      await vscode.workspace.applyEdit(wsEdit);
      await until(
        "external edit reflected as 2 inputs",
        () => session!.probe({ action: "count", selector: '[data-testid^="pin-in-"]' }),
        (n) => Number(n) === 2,
      );

      // 4) What fw spec apply does not change is text: the kind, the name, the form
      assert.equal(await session!.probe({ action: "text", selector: '[data-testid="kind-text"]' }), "algorithm");
      assert.equal(await session!.probe({ action: "text", selector: '[data-testid="form-text"]' }), "function");
      for (const id of ["kind-select", "name-input", "form-class"])
        assert.equal(await session!.probe({ action: "count", selector: `[data-testid="${id}"]` }), 0, id);

      // A second trigger needs a class: refused, until it is taken back
      await session!.probe({ action: "click", selector: '[data-testid="pin-in-1"]' });
      await until(
        "the second input's role",
        () => session!.probe({ action: "value", selector: '[data-testid="prop-input-role"]' }),
        (v) => v === "latest",
      );
      await session!.probe({ action: "select", selector: '[data-testid="prop-input-role"]', value: "trigger" });
      await until(
        "refused banner shown",
        () => session!.probe({ action: "count", selector: '[data-testid="level-refused-banner"]' }),
        (n) => Number(n) === 1,
      );
      assert.equal(await session!.probe({ action: "disabled", selector: '[data-testid="btn-apply"]' }), true);
      await session!.probe({ action: "select", selector: '[data-testid="prop-input-role"]', value: "latest" });
      await until(
        "refused banner gone",
        () => session!.probe({ action: "count", selector: '[data-testid="level-refused-banner"]' }),
        (n) => Number(n) === 0,
      );

      // Remove `bias` input -> listed banner + todo jump + Diff preview
      await session!.probe({ action: "click", selector: '[data-testid="remove-input-1"]' });
      await until(
        "listed banner shown",
        () => session!.probe({ action: "count", selector: '[data-testid="level-listed-banner"]' }),
        (n) => Number(n) === 1,
      );
      await until(
        "Diff tab shows diff for algorithms/gain.cpp",
        () => session!.probe({ action: "text", selector: '[data-testid="diff-code"]' }),
        (t) => typeof t === "string" && t.includes("bias"),
      );

      // Click todo jump button
      let todoLine = 0;
      session!.openFile = async (_f, line) => {
        todoLine = line ?? 0;
      };
      await session!.probe({ action: "click", selector: '[data-testid="todo-jump-0"]' });
      await until("todo jump fired", () => todoLine >= 1);

      // 5) Apply edits atomically via `btn-apply`
      await session!.probe({ action: "click", selector: '[data-testid="btn-apply"]' });
      await until(
        "applied banner shown",
        () => session!.probe({ action: "count", selector: '[data-testid="applied-banner"]' }),
        (n) => Number(n) === 1,
      );
      assert.ok(!doc.getText().includes('"bias"'), `expected bias removed:\n${doc.getText()}`);
      assert.equal(session!.cspViolations.length, 0);
    } finally {
      session!.panel.dispose();
    }
  });

  test("an input of a file that changes and is set back has its own handler again, and its replacement has one", async () => {
    const manager = (await editorApi()).specEditor!;
    const rel = "algorithms/two.cpp";
    fs.writeFileSync(
      path.join(proj, rel),
      `#include <fw/fw.hpp>
class Two {
public:
    void take(const double& a, fw::Optional<double>& out) { out = a; }
    void on_b(const double& b, fw::Optional<double>& out) { out = -b; }
};
FW_REGISTER_ALGORITHM_CLASS(Two,
    OUTPUTS(("out", double)),
    ON(("a", double, trigger), &Two::take, EMITS("out")),
    ON(("b", double, trigger), &Two::on_b, EMITS("out")));
`,
      "utf8",
    );
    const at = (testId: string) => `[data-testid="${testId}"]`;
    const session = manager.openEditTarget(proj, `${rel}#Two`);
    const click = (testId: string) => session.probe({ action: "click", selector: at(testId) });
    const shown = async () => ({
      rows: ((await session.probe({ action: "texts", selector: ".se-handler-method" })) as string[]).join(" "),
      level: await session.probe({ action: "attr", selector: ".se-root", name: "data-level" }),
      apply: await session.probe({ action: "text", selector: at("btn-apply") }),
      off: await session.probe({ action: "disabled", selector: at("btn-apply") }),
      problems: await session.probe({ action: "text", selector: at("problems-count") }),
    });
    const role = (value: string) =>
      session.probe({ action: "select", selector: at("prop-input-role"), value }).then(settled);
    const agree = (what: string, rows: string, apply: string) =>
      until(what, shown, (s) => s.rows === rows && s.apply === apply && s.problems === "0E / 0W");
    try {
      await until("ready", () => session.isReady);
      await agree("as the file has it", "take on_b", "No changes");
      await click("pin-in-0");
      await role("latest");
      // No handler reads it then, which fw has an error for
      await until("take goes with its trigger", shown, (s) => s.rows === "on_b" && s.problems === "1E / 0W");
      await role("trigger");
      await agree("set back", "take on_b", "No changes");

      // Neither of them: one input starts it, as the file writes what does
      await click("remove-input-0");
      await click("remove-input-0");
      await click("add-input");
      const other = await until("another input alone", shown, (s) => s.rows === "on_in" && s.off === false);
      assert.equal(other.problems, "0E / 0W");
      await click("btn-apply");
      await until("applied", () => session.probe({ action: "count", selector: at("applied-banner") }));
      const text = (await vscode.workspace.openTextDocument(vscode.Uri.file(path.join(proj, rel)))).getText();
      assert.match(text, /ON\(\("in", double, trigger\), &Two::on_in, EMITS\("out"\)\)/);
      assert.match(text, /void on_in\(const double& in, /);
      assert.equal(session.cspViolations.length, 0);
    } finally {
      session.panel.dispose();
      fs.rmSync(path.join(proj, rel));
    }
  });

  test("a file's sync input in another group: only what that changes is written, and its handlers keep their names", async () => {
    const manager = (await editorApi()).specEditor!;
    const rel = "algorithms/cameras.cpp";
    fs.writeFileSync(
      path.join(proj, rel),
      `#include <fw/fw.hpp>
class Cameras {
public:
    void stereo(const double& left, const double& right, const double& ir) { last_ = left + right + ir; }
    void rgbd(const double& color, const double& depth) { last_ = color * depth; }

private:
    double last_ = 0;
};
FW_REGISTER_ALGORITHM_CLASS(Cameras,
    ON_SYNC((("left", double), ("right", double), ("ir", double)), &Cameras::stereo, SYNC_EXACT),  // by the trigger
    ON_SYNC((("color", double), ("depth", double)), &Cameras::rgbd, SYNC_SLOP(20ms)));
`,
      "utf8",
    );
    const at = (testId: string) => `[data-testid="${testId}"]`;
    const session = manager.openEditTarget(proj, `${rel}#Cameras`);
    const click = (testId: string) => session.probe({ action: "click", selector: at(testId) });
    try {
      await until("ready", () => session.isReady);
      await until(
        "its two handlers",
        () => session.probe({ action: "texts", selector: ".se-handler-method" }) as Promise<string[]>,
        (r) => r.join(" ") === "stereo rgbd",
      );
      await click("pin-in-2");
      await session.probe({ action: "select", selector: at("prop-input-sync-group"), value: "1" });
      await until(
        "to apply",
        async () => (await session.probe({ action: "disabled", selector: at("btn-apply") })) === false,
      );
      await click("btn-apply");
      await until("applied", () => session.probe({ action: "count", selector: at("applied-banner") }));
      const text = (await vscode.workspace.openTextDocument(vscode.Uri.file(path.join(proj, rel)))).getText();
      assert.match(
        text,
        /ON_SYNC\(\(\("left", double\), \("right", double\)\), &Cameras::stereo, SYNC_EXACT\), +\/\/ by the trigger/,
      );
      assert.match(text, /&Cameras::rgbd, SYNC_SLOP\(20ms\)\)/);
      assert.match(text, /void stereo\(const double& left, const double& right\) \{ last_ = left \+ right \+ ir; \}/);
      assert.match(text, /void rgbd\(const double& ir, const double& color, const double& depth\)/);
      assert.equal(session.cspViolations.length, 0);
    } finally {
      session.panel.dispose();
      fs.rmSync(path.join(proj, rel));
    }
  });

  test("a closed edit that is not applied comes back with its renames, and says when its file has changed since", async () => {
    const manager = (await editorApi()).specEditor!;
    const { discards } = manager;
    const rel = "algorithms/offset.cpp";
    const inputs = ['("in_x", double, trigger)', '("bias", double, latest)'];
    const write = (registered: string) =>
      fs.writeFileSync(path.join(proj, rel), `#include <fw/fw.hpp>\n${registered}`, "utf8");
    const one = `void Offset(const double& in_x, double& out_y) { out_y = in_x; }
FW_REGISTER_ALGORITHM(Offset, INPUTS(${inputs[0]}), OUTPUTS(("out_y", double)));
`;
    const two = `void Offset(const double& in_x, const double& bias, double& out_y) { out_y = in_x + bias; }
FW_REGISTER_ALGORITHM(Offset, INPUTS(${inputs.join(", ")}), OUTPUTS(("out_y", double)));
`;
    const at = (testId: string) => `[data-testid="${testId}"]`;
    const asked: string[] = [];
    const told: string[] = [];
    // Closes the tab while its file is changed to `text`, and goes on with it
    const closeAndKeep = async (session: SpecEditorSession, text: string): Promise<SpecEditorSession> => {
      manager.discards = async (what, detail) => {
        asked.push(`${what}. ${detail}`);
        write(text);
        return false;
      };
      session.panel.dispose();
      const next = await until(
        "open again",
        () => manager.lastSession,
        (s) => s !== null && s !== session,
      );
      await until("ready", () => next!.isReady);
      return next!;
    };
    const renamed = (session: SpecEditorSession) =>
      until(
        "the rename, of what the file has",
        () => session.probe({ action: "text", selector: at("diff-code") }),
        (t) => /-.*in_x.*\+.*\braw\b/s.test(String(t)),
      );
    const changed = (session: SpecEditorSession) =>
      session.probe({ action: "count", selector: at("external-change-banner") });
    write(one);
    let session = manager.openEditTarget(proj, `${rel}#Offset`);
    session.tell = (m) => void told.push(m);
    try {
      await until("ready", () => session.isReady);
      await session.probe({ action: "click", selector: at("pin-in-0") });
      await session.probe({ action: "input", selector: at("prop-input-name"), value: "raw" });
      await renamed(session);

      session = await closeAndKeep(session, one);
      await renamed(session);
      assert.equal(await changed(session), 0, "the file is as it was");

      session = await closeAndKeep(session, two);
      await until(
        "the file is another",
        () => changed(session),
        (n) => n === 1,
      );
      assert.equal(await session.probe({ action: "text", selector: at("name-text") }), "Offset");
      await session.probe({ action: "click", selector: at("btn-reload-source") });
      await until(
        "the file's inputs",
        () => session.probe({ action: "count", selector: '[data-testid^="pin-in-"]' }),
        (n) => n === 2,
      );
      await until("nothing of its own", () => session.unsaved === null);

      // An edit that its file does not take any more
      await session.probe({ action: "click", selector: at("remove-input-1") });
      await until("a change", () => session.unsaved !== null);
      assert.deepEqual(told, []);
      session = await closeAndKeep(session, "#define PORTS INPUTS()\nFW_REGISTER_ALGORITHM(Offset, PORTS);\n");
      assert.match(told.join(), /^Cannot go on with the changes to 'Offset': .*PORTS/);
      assert.equal(session.unsaved, null);
      assert.equal(await session.probe({ action: "attr", selector: ".se-root", name: "data-readonly" }), "true");
      assert.deepEqual([...new Set(asked)], ["the changes to 'Offset'. They are not applied: no file has them."]);
    } finally {
      manager.discards = discards;
      session.panel.dispose();
      fs.rmSync(path.join(proj, rel));
    }
  });

  test("Unreadable registration and external manifest block open in read-only mode with banner and why", async () => {
    const api = await editorApi();
    const badPath = path.join(proj, "algorithms/macroed.cpp");
    fs.writeFileSync(
      badPath,
      "#include <fw/fw.hpp>\n#define MY_PORTS INPUTS()\nFW_REGISTER_ALGORITHM(Macroed, MY_PORTS);\n",
      "utf8",
    );
    const roSession = api.specEditor!.openEditTarget(proj, "algorithms/macroed.cpp#Macroed");
    try {
      await until("unreadable session ready", () => roSession.isReady);
      assert.equal(await roSession.probe({ action: "attr", selector: ".se-root", name: "data-readonly" }), "true");
      const banner = String(
        (await roSession.probe({ action: "text", selector: '[data-testid="readonly-banner"]' })) ?? "",
      );
      assert.match(banner, /Read-only/i);
      assert.match(banner, /MY_PORTS|macro/i);
      assert.equal(await roSession.probe({ action: "count", selector: '[data-testid="btn-apply"]' }), 0);
    } finally {
      roSession.panel.dispose();
    }

    // External manifest read-only fallback (e.g. canvas `Edit block…` on an external package block)
    const extSession = api.specEditor!.openReadOnlyManifest(
      proj,
      {
        name: "ExternalFilter",
        kind: "algorithm",
        package: "other_pkg",
        inputs: [{ name: "raw", type: "fw/float64", trigger: "trigger" }],
        outputs: [{ name: "clean", type: "fw/float64" }],
        resources: [],
        calls: [],
        serves: [],
      },
      "Block 'ExternalFilter' belongs to package 'other_pkg' outside this project (read-only).",
    );
    try {
      await until("external manifest session ready", () => extSession.isReady);
      assert.equal(await extSession.probe({ action: "attr", selector: ".se-root", name: "data-readonly" }), "true");
      const banner = String(
        (await extSession.probe({ action: "text", selector: '[data-testid="readonly-banner"]' })) ?? "",
      );
      assert.match(banner, /from manifest/i);
      assert.match(banner, /other_pkg/);
      assert.equal(await extSession.probe({ action: "count", selector: '[data-testid^="pin-in-"]' }), 1);
      assert.equal(await extSession.probe({ action: "count", selector: '[data-testid^="pin-out-"]' }), 1);
      assert.equal(extSession.cspViolations.length, 0);
    } finally {
      extSession.panel.dispose();
    }
  });

  test("Canvas Edit block… (fw.editBlock) opens project block in edit mode from an open graph", async () => {
    const api = await editorApi();
    const gPath = path.join(proj, "graphs/edit_entry.graph.yaml");
    fs.writeFileSync(
      gPath,
      [
        "version: 1",
        "ros_distro: humble",
        "boxes:",
        "  main:",
        "    blocks:",
        "      g1: { algorithm: Gain }",
        "edges: []",
        "",
      ].join("\n"),
      "utf8",
    );
    const uri = vscode.Uri.file(gPath);
    await vscode.commands.executeCommand("vscode.openWith", uri, "fw.graph");
    const graphSession = (await until("graph session opened", () => api.session(uri)))!;
    await until(
      "canvas rendered node g1",
      () => graphSession.probe({ action: "count", selector: '[data-id="g1"]' }),
      (n) => Number(n) >= 1,
    );

    await vscode.commands.executeCommand("fw.editBlock", { node: "g1" });
    const editSession = api.specEditor!.lastSession;
    assert.ok(editSession, "fw.editBlock opened Block Editor session");
    try {
      await until("canvas edit session ready", () => editSession!.isReady);
      assert.equal(await editSession!.probe({ action: "attr", selector: ".se-root", name: "data-editmode" }), "true");
      assert.equal(await editSession!.probe({ action: "text", selector: '[data-testid="name-text"]' }), "Gain");
      assert.equal(editSession!.cspViolations.length, 0);
    } finally {
      editSession!.panel.dispose();
    }
  });
});
