// Real VS Code integration tests for block editor 2a (fw.library TreeView and spec_client against real fw).
import assert from "node:assert/strict";
import * as fs from "node:fs";
import * as path from "node:path";
import * as vscode from "vscode";
import type { GraphEditor } from "../../src/graph_editor";
import type { LibraryNode } from "../../src/library_view";

const root = vscode.workspace.workspaceFolders![0].uri.fsPath;
const setupScript = path.join(root, "install/setup.bash");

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
