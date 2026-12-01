// Real VS Code integration tests for block editor 2a (fw.library TreeView and spec_client against real fw).
import assert from "node:assert/strict";
import * as fs from "node:fs";
import * as path from "node:path";
import * as vscode from "vscode";
import type { GraphEditor } from "../../src/graph_editor";
import type { LibraryNode } from "../../src/library_view";
import type { SpecEditorSession } from "../../src/spec_editor";

const root = vscode.workspace.workspaceFolders![0].uri.fsPath;
const setupScript = path.join(root, "install/setup.bash");

async function until<T>(what: string, get: () => T | Promise<T>, ok: (v: T) => boolean = Boolean, ms = 15_000): Promise<T> {
  const end = Date.now() + ms;
  let last = await get();
  while (!ok(last)) {
    if (Date.now() > end) assert.fail(`${what}: still ${JSON.stringify(last)}`);
    await new Promise((r) => setTimeout(r, 60));
    last = await get();
  }
  return last;
}

function writeSetup() {
  fs.mkdirSync(path.dirname(setupScript), { recursive: true });
  const prefixes = [process.env.FW_TEST_SAMPLE].filter(Boolean).join(":");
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
    fs.writeFileSync(pkgPath, "<package format=\"3\"><name>ws_pkg</name></package>\n");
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

    const groups = await api.library.getChildren();
    assert.equal(groups.length, 4, `expected 4 top-level groups, got ${JSON.stringify(groups)}`);
    const byId = new Map<string, Extract<LibraryNode, { nodeKind: "group" }>>();
    for (const g of groups) {
      assert.equal(g.nodeKind, "group");
      byId.set(g.group.id, g);
    }
    assert.deepEqual([...byId.keys()], ["blocks", "types", "params", "hardware"]);

    const blockNodes = await api.library.getChildren(byId.get("blocks")!);
    const libAlg = blockNodes.find((n) => n.nodeKind === "item" && n.item.name === "LibAlg");
    assert.ok(libAlg && libAlg.nodeKind === "item", `LibAlg listed in Blocks: ${JSON.stringify(blockNodes)}`);
    assert.equal(libAlg.item.built, false);
    assert.match(libAlg.item.description, /\(not built\)/);

    const typeNodes = await api.library.getChildren(byId.get("types")!);
    const typeNames = typeNodes.filter((n) => n.nodeKind === "item").map((n) => n.item.name);
    assert.ok(typeNames.includes("LibPose") && typeNames.includes("LibSrv"), `Types lists struct and service: ${typeNames}`);

    const paramNodes = await api.library.getChildren(byId.get("params")!);
    assert.ok(paramNodes.some((n) => n.nodeKind === "item" && n.item.name === "LibParams"), "Parameters lists LibParams");

    const hwNodes = await api.library.getChildren(byId.get("hardware")!);
    assert.ok(hwNodes.some((n) => n.nodeKind === "item" && n.item.name === "LibHw"), "Hardware lists LibHw");

    // Clicking an item opens its source file at the registration line
    await vscode.commands.executeCommand("fw.library.openItem", libAlg.item);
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
      await until("created banner shown", () => session.probe({ action: "count", selector: '[data-testid="created-banner"]' }), (n) => n === 1);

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
      await until("created banner shown", () => session.probe({ action: "count", selector: '[data-testid="created-banner"]' }), (n) => n === 1);
      const written = path.join(root, "algorithms/MotorAct/MotorAct.cpp");
      createdFiles.push(path.join(root, "algorithms/MotorAct"));
      assert.ok(fs.existsSync(written));
      assert.match(fs.readFileSync(written, "utf8"), /FW_REGISTER_ALGORITHM_CLASS\(MotorAct/);
      assert.equal(session.cspViolations.length, 0);
    } finally {
      session.panel.dispose();
    }
  });

  test("Symbol Editor switches block kinds (ros_service_in, fs_plugin) and respects BE12 warning vs error Create gating", async () => {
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

      // BE12: invalid name disables Create (error); unrecognized .msg gives warning only and allows Create!
      await session.probe({ action: "select", selector: '[data-testid="kind-select"]', value: "algorithm" });
      await session.probe({ action: "input", selector: '[data-testid="name-input"]', value: "123invalid" });
      await until(
        "Create disabled on error",
        () => session.probe({ action: "disabled", selector: '[data-testid="btn-create"]' }),
        (d) => d === true,
      );

      await session.probe({ action: "input", selector: '[data-testid="name-input"]', value: "WarnAlg" });
      await session.probe({ action: "click", selector: '[data-testid="add-input"]' });
      await session.probe({ action: "select", selector: '[data-testid="prop-input-type-select"]', value: "__custom__" });
      await session.probe({ action: "input", selector: '[data-testid="prop-input-type-custom-id"]', value: "ghost_pkg/msg/UnknownMsg" });

      await until(
        "warning reported with 0 errors and Create remains enabled (BE12)",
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
});
