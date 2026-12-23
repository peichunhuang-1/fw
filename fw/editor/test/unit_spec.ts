// Unit tests for block editor 2a (spec_protocol, spec_client, library_model) — no VS Code required.
import assert from "node:assert/strict";
import * as fs from "node:fs";
import * as os from "node:os";
import * as path from "node:path";
import test from "node:test";
import {
  applyTextEditsInMemory,
  buildEditPlanDiffs,
  computeExplicitRenames,
  findRegistrationMacros,
  manifestBlockToSpec,
  ORIGIN_KEY,
  pruneHandlersOnPortRemove,
  stampOriginalNames,
  syncHandlersOnPortRename,
} from "../shared/spec_edit_model";
import {
  cleanupSpecForSend,
  createdTypeRef,
  decodeJsonPointer,
  defaultSpecForKind,
  fieldTypeCandidatesForKind,
  formatDurationValue,
  formatFieldValueInput,
  handlerEmitsPort,
  handlerUsesPort,
  hardwareFieldFromRobotEntry,
  kindApplies,
  materializeHandlers,
  moveItem,
  nextPortName,
  parseDurationText,
  parseFieldValueInput,
  problemsAtPath,
  schemaFieldsFor,
  selectionFromPointer,
  snakeCase,
  splitDurationNs,
  switchSpecKind,
  toggleHandlerMatrix,
  TYPE_EDITOR_KINDS,
  unknownOptionalSchemaFields,
} from "../shared/spec_model";
import type { SpecApplyResult, SpecListItem, SpecProblem, SpecSchema, SpecTypeRow } from "../shared/spec_protocol";
import {
  BLOCK_KINDS,
  checkSpecVersion,
  filterSpecBySchema,
  groupOfKind,
  isBlockKind,
  parseSpecVersion,
  SPEC_MAJOR,
  SPEC_MINOR,
} from "../shared/spec_protocol";
import { declaredParams, ownHeaders, tagTypes, typeTag } from "../shared/type_tags";
import { readLayoutExposed, readLayoutRoutes, readLayoutSim, readLayoutText, writeLayoutText } from "../src/layout";
import {
  buildLibraryGroups,
  discoverProjectRoots,
  installedAssets,
  installedTypes,
  otherPackages,
  packageTooltip,
  packCommand,
  projectAssets,
  readInstalledPackages,
} from "../src/library_model";
import type { ManifestBlock } from "../src/manifest";
import { amentPrefixes, manifestStamp } from "../src/manifest";
import { paramsConfigYamlFromSpec } from "../src/params_template";
import type { FwRunner } from "../src/spec_client";
import {
  collectUnsavedProjectFiles,
  isUnderProjectRoot,
  normalizeProjectRel,
  parseApplyOutput,
  parseCheckOutput,
  parseScaffoldOutput,
  parseSchemaOutput,
  parseTypesOutput,
  SpecClient,
} from "../src/spec_client";
import {
  renameLayoutText,
  snapshotProjectDocs,
  utf8ColToUtf16,
  validatePlanPaths,
  verifyDocumentVersions,
} from "../src/spec_edits_pure";
import { readTypeList, typeDocMarkdown } from "../src/type_doc_model";

const SAMPLE_SCHEMA: SpecSchema = {
  $schema: "https://json-schema.org/draft/2020-12/schema",
  "x-fw-version": `${SPEC_MAJOR}.${SPEC_MINOR}`,
  "x-fw-kinds": ["algorithm", "type", "service", "params", "hardware"],
  $defs: {
    spec: {
      type: "object",
      properties: {
        fw_spec: { type: "string", "x-fw-kinds": ["algorithm", "type", "service", "params", "hardware"] },
        kind: { type: "string", "x-fw-kinds": ["algorithm", "type", "service", "params", "hardware"] },
        name: { type: "string", "x-fw-kinds": ["algorithm", "type", "service", "params", "hardware"] },
        inputs: { type: "array", "x-fw-kinds": ["algorithm"] },
        fields: { type: "array", "x-fw-kinds": ["type", "params", "hardware"] },
        request: { type: "array", "x-fw-kinds": ["service"] },
        future_opt: { type: "boolean", "x-fw-kinds": ["algorithm"] },
        derived: { "x-fw-kinds": ["algorithm", "type", "service", "params", "hardware"] },
      },
      required: ["fw_spec", "kind", "name"],
    },
  },
};

test("BE11 version check accepts matching and newer minor, rejects different major or malformed", () => {
  assert.deepEqual(parseSpecVersion("1.3"), { major: 1, minor: 3 });
  assert.equal(parseSpecVersion("1.3.0"), null);
  assert.equal(parseSpecVersion("v1.3"), null);

  const exact = checkSpecVersion(`${SPEC_MAJOR}.${SPEC_MINOR}`);
  assert.equal(exact.ok, true);
  if (exact.ok) assert.equal(exact.newerMinor, false);

  const older = checkSpecVersion("1.0");
  assert.equal(older.ok, true);
  if (older.ok) assert.equal(older.newerMinor, false);

  const newer = checkSpecVersion(`${SPEC_MAJOR}.${SPEC_MINOR + 2}`);
  assert.equal(newer.ok, true);
  if (newer.ok) {
    assert.equal(newer.minor, SPEC_MINOR + 2);
    assert.equal(newer.newerMinor, true);
  }

  const wrongMajor = checkSpecVersion("2.0");
  assert.equal(wrongMajor.ok, false);
  if (!wrongMajor.ok) assert.match(wrongMajor.message, /speaks fw_spec 1\.x.*2\.0/);

  const zeroMajor = checkSpecVersion("0.9");
  assert.equal(zeroMajor.ok, false);

  const bogus = checkSpecVersion("invalid");
  assert.equal(bogus.ok, false);
});

test("BE11 filterSpecBySchema preserves newer-minor schema keys and strips derived/invalid/other-kind keys", () => {
  const raw = {
    fw_spec: "1.4",
    kind: "algorithm",
    name: "Filt",
    inputs: [{ name: "x" }],
    future_opt: true,
    fields: [{ name: "nope" }], // belongs to type/params, not algorithm
    unknown_key: 123,
    derived: { writes: ["algorithms/Filt/Filt.cpp"] },
  };
  const filtered = filterSpecBySchema(raw, SAMPLE_SCHEMA);
  assert.deepEqual(filtered, {
    fw_spec: "1.4",
    kind: "algorithm",
    name: "Filt",
    inputs: [{ name: "x" }],
    future_opt: true,
  });
});

test("path boundary checks reject traversal, absolute paths, null bytes, and sibling prefix bypasses", () => {
  const root = "/ws/my_pkg";
  assert.equal(isUnderProjectRoot(root, "types/pose.hpp"), true);
  assert.equal(isUnderProjectRoot(root, "algorithms/Ekf/Ekf.cpp"), true);
  assert.equal(isUnderProjectRoot(root, "msg/Status.msg"), true);

  // Security edge cases
  assert.equal(isUnderProjectRoot(root, ""), false);
  assert.equal(isUnderProjectRoot(root, "."), false);
  assert.equal(isUnderProjectRoot(root, ".."), false);
  assert.equal(isUnderProjectRoot(root, "../my_pkg_other/types/x.hpp"), false);
  assert.equal(isUnderProjectRoot(root, "types/../../etc/passwd"), false);
  assert.equal(isUnderProjectRoot(root, "/ws/my_pkg/types/x.hpp"), false);
  assert.equal(isUnderProjectRoot(root, "types/a\0.hpp"), false);

  assert.equal(normalizeProjectRel(root, "/ws/my_pkg/types/pose.hpp"), "types/pose.hpp");
  assert.equal(normalizeProjectRel(root, "/ws/my_pkg_other/types/pose.hpp"), null);
  assert.equal(normalizeProjectRel(root, "/ws/my_pkg"), null);
});

test("collectUnsavedProjectFiles selects only dirty source files inside project dirs", () => {
  const root = "/ws/demo";
  const doc = (fsPath: string, isDirty: boolean, text: string, scheme = "file") => ({
    uri: { scheme, fsPath },
    isDirty,
    getText: () => text,
  });
  const got = collectUnsavedProjectFiles(root, [
    doc("/ws/demo/types/pose.hpp", true, "// unsaved header"),
    doc("/ws/demo/msg/Status.msg", true, "float64 x\n"),
    doc("/ws/demo/algorithms/Ekf/Ekf.cpp", false, "// clean"),
    doc("/ws/demo/graphs/nav.graph.yaml", true, "version: 1"),
    doc("/ws/demo_other/types/escape.hpp", true, "// sibling prefix"),
    doc("/ws/demo/types/virtual.hpp", true, "// untitled", "untitled"),
  ]);
  assert.deepEqual(got, {
    "types/pose.hpp": "// unsaved header",
    "msg/Status.msg": "float64 x\n",
  });
});

test("SpecClient caches schema, disables on major mismatch, and guards unsaved paths", async () => {
  const calls: { args: string[]; stdin?: string }[] = [];
  let schemaVersion = "1.3";
  const runner: FwRunner = async (args, opts) => {
    calls.push({ args, stdin: opts.stdin });
    if (args[0] === "spec" && args[1] === "schema") {
      return {
        kind: "ended",
        code: 0,
        signal: null,
        stdout: JSON.stringify({ ...SAMPLE_SCHEMA, "x-fw-version": schemaVersion }),
        stderr: "",
      };
    }
    if (args[0] === "spec" && args[1] === "check") {
      return {
        kind: "ended",
        code: 1,
        signal: null,
        stdout: JSON.stringify({
          fw_spec_check: 1,
          problems: [{ severity: "error", path: "/name", message: "bad name" }],
          spec: null,
          derived: null,
        }),
        stderr: "",
      };
    }
    if (args[0] === "scaffold") {
      return {
        kind: "ended",
        code: 0,
        signal: null,
        stdout: JSON.stringify({ wrote: ["algorithms/A/A.cpp"], added: [], left: [] }),
        stderr: "",
      };
    }
    return { kind: "ended", code: 0, signal: null, stdout: "{}", stderr: "" };
  };

  const client = new SpecClient(runner);
  const ac = new AbortController();
  const s1 = await client.schema("/ws/p", { PATH: "/bin" }, ac.signal);
  const s2 = await client.schema("/ws/p", { PATH: "/bin" }, ac.signal);
  assert.equal(s1.ok, true);
  assert.equal(s2.ok, true);
  assert.equal(calls.length, 1, "schema is cached per PATH and root");

  // Major version mismatch disables editor and is not cached as ok
  client.clearCache();
  schemaVersion = "2.0";
  const bad = await client.schema("/ws/p", { PATH: "/bin" }, ac.signal);
  assert.equal(bad.ok, false);
  if (!bad.ok) assert.match(bad.error, /fw_spec 1\.x/);

  // check parses exit code 1 with structured problems
  const chk = await client.check(
    "/ws/p",
    {},
    { fw_spec: "1.3", kind: "algorithm", name: "9Bad" },
    undefined,
    ac.signal,
  );
  assert.equal(chk.ok, true);
  if (chk.ok) assert.equal(chk.data.problems[0].path, "/name");

  // Traversal in unsaved files rejected before spawning fw
  const beforeCalls = calls.length;
  const esc = await client.check(
    "/ws/p",
    {},
    { fw_spec: "1.3", kind: "algorithm", name: "A" },
    { "../p2/a.hpp": "" },
    ac.signal,
  );
  assert.equal(esc.ok, false);
  assert.equal(calls.length, beforeCalls, "fw must not be spawned for escaping unsaved path");

  const escShow = await client.show("/ws/p", {}, "../p2/a.hpp", undefined, ac.signal);
  assert.equal(escShow.ok, false);
  assert.equal(calls.length, beforeCalls, "fw must not be spawned for escaping show target");

  // scaffold --spec --json
  const sc = await client.scaffold("/ws/p", {}, { fw_spec: "1.3", kind: "algorithm", name: "A" }, ac.signal);
  assert.equal(sc.ok, true);
  if (sc.ok) assert.deepEqual(sc.data.wrote, ["algorithms/A/A.cpp"]);
});

test("JSON parsers handle valid and malformed outputs", () => {
  assert.equal(parseSchemaOutput("{").ok, false);
  assert.equal(parseCheckOutput('{"fw_spec_check":2,"problems":[]}').ok, false);
  assert.equal(parseScaffoldOutput('{"wrote":["a"],"added":[],"left":[]}').ok, true);
  assert.equal(parseScaffoldOutput('{"wrote":"bad"}').ok, false);
  const t = parseTypesOutput(
    JSON.stringify({
      fw_types: 1,
      types: [{ id: "fw/int32", source: "fw", group: "fw", wire: null, cpp: "std::int32_t", header: null, enum: null }],
      services: [
        {
          id: "std_srvs/srv/Trigger",
          source: "ros",
          group: "std_srvs",
          cpp: "std_srvs::srv::Trigger",
          header: "std_srvs/srv/trigger.hpp",
          request: "std_srvs/srv/Trigger_Request",
          response: "std_srvs/srv/Trigger_Response",
        },
      ],
      errors: [],
    }),
  );
  assert.equal(t.ok, true);
  if (t.ok) assert.equal(t.data.services.length, 1);
});

test("buildLibraryGroups merges spec list and manifest without duplicates and labels badges", () => {
  const specItems: SpecListItem[] = [
    {
      kind: "algorithm",
      name: "Ekf",
      file: "algorithms/Ekf/Ekf.cpp",
      line: 42,
      col: 1,
      readable: true,
      why: null,
      built: true,
    },
    {
      kind: "device",
      name: "WheelBus",
      file: "devices/WheelBus/WheelBus.cpp",
      line: 10,
      col: 1,
      readable: true,
      why: null,
      built: false,
    },
    {
      kind: "algorithm",
      name: "MacroAlg",
      file: "algorithms/MacroAlg/MacroAlg.cpp",
      line: 5,
      col: 1,
      readable: false,
      why: "custom macro",
      built: false,
    },
    { kind: "type", name: "Pose", file: "types/pose.hpp", line: 12, col: 1, readable: true, why: null },
    { kind: "service", name: "AddSrv", file: "types/add_srv.hpp", line: 18, col: 1, readable: true, why: null },
    { kind: "msg", name: "EkfStatus", file: "msg/EkfStatus.msg", line: 1, col: 1, readable: true, why: null },
    { kind: "enum", name: "Mode", file: "types/mode.hpp", line: 6, col: 1, readable: false, why: "explicit values" },
    {
      kind: "file_validator",
      name: "sqlite",
      file: "types/sqlite_validator.cpp",
      line: 9,
      col: 1,
      readable: true,
      why: null,
    },
    { kind: "params", name: "EkfParams", file: "params/ekf_params.hpp", line: 20, col: 1, readable: true, why: null },
    {
      kind: "hardware",
      name: "DriveGeometry",
      file: "params/drive_geometry.hpp",
      line: 15,
      col: 1,
      readable: true,
      why: null,
    },
  ];
  const mkBlock = (name: string, pkg: string, kind = "algorithm", bt_kind = "none"): ManifestBlock => ({
    name,
    kind,
    bt_kind,
    package: pkg,
    inputs: [],
    outputs: [],
    calls: [],
    serves: [],
    resources: [],
    source: { file: `algorithms/${name}/${name}.cpp`, line: 7 },
  });
  const manifestBlocks: ManifestBlock[] = [
    mkBlock("Ekf", "ekf_nav"), // duplicate with spec list -> deduplicated
    mkBlock("WheelBus", "ekf_nav", "device"), // manifest proves it is built -> overrides built:false
    mkBlock("HiddenGen", "ekf_nav", "algorithm", "action"), // only in manifest -> read-only bt_action
    mkBlock("OtherPkgBlock", "other_pkg"), // external package -> excluded from own project library
    mkBlock("fw/Not", "built-in"), // built-in -> excluded from own project library
  ];

  const groups = buildLibraryGroups(specItems, manifestBlocks, "ekf_nav", "/ws/ekf_nav");
  assert.deepEqual(
    groups.map((g) => g.id),
    ["blocks", "types", "params", "hardware"],
  );

  const blocks = groups[0].items;
  assert.deepEqual(
    blocks.map((b) => b.name),
    ["Ekf", "HiddenGen", "MacroAlg", "WheelBus"],
  );
  assert.equal(blocks[0].description, "algorithm");
  assert.equal(blocks[0].built, true);
  assert.equal(blocks[1].description, "bt_action (read-only)");
  assert.equal(blocks[1].manifestOnly, true);
  assert.equal(blocks[2].description, "algorithm (not built) (read-only)");
  assert.equal(blocks[2].built, false);
  assert.equal(blocks[3].description, "device");
  assert.equal(blocks[3].built, true);

  const types = groups[1].items;
  assert.deepEqual(
    types.map((t) => [t.name, t.kind, t.description]),
    [
      ["AddSrv", "service", "service"],
      ["EkfStatus", "msg", "msg"],
      ["Mode", "enum", "enum (read-only)"],
      ["Pose", "type", "type"],
      ["sqlite", "file_validator", "file_validator"],
    ],
  );
  assert.deepEqual(
    groups[2].items.map((p) => p.name),
    ["EkfParams"],
  );
  assert.deepEqual(
    groups[3].items.map((h) => h.name),
    ["DriveGeometry"],
  );
  assert.equal(isBlockKind("fs_plugin"), true);
  assert.equal(isBlockKind("service"), false);
  assert.equal(groupOfKind("service"), "types");
});

test("discoverProjectRoots finds single package and src/ subpackages", () => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "fw-lib-roots-"));
  try {
    const single = path.join(tmp, "dir_a");
    fs.mkdirSync(single, { recursive: true });
    fs.writeFileSync(path.join(single, "package.xml"), "<package><name>pkg_a</name></package>");
    assert.deepEqual(discoverProjectRoots([single]), [{ root: single, name: "pkg_a" }]);

    const ws = path.join(tmp, "ws");
    fs.mkdirSync(path.join(ws, "src", "p1"), { recursive: true });
    fs.mkdirSync(path.join(ws, "src", "p2"), { recursive: true });
    fs.writeFileSync(path.join(ws, "src", "p1", "package.xml"), "<package><name>p1</name></package>");
    fs.writeFileSync(path.join(ws, "src", "p2", "package.xml"), "<package><name>p2</name></package>");
    const found = discoverProjectRoots([ws])
      .map((x) => x.name)
      .sort();
    assert.deepEqual(found, ["p1", "p2"]);
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});

// ---- 2a.3 Symbol Editor model & security tests ----

function sampleSchema(version: string): SpecSchema {
  return { ...(JSON.parse(JSON.stringify(SAMPLE_SCHEMA)) as SpecSchema), "x-fw-version": version };
}

test("duration parsing and formatting convert units <-> ns cleanly and respect unbounded", () => {
  assert.equal(parseDurationText("20ms"), 20_000_000);
  assert.equal(parseDurationText("500us"), 500_000);
  assert.equal(parseDurationText("1.5s"), 1_500_000_000);
  assert.equal(parseDurationText("2min"), 120_000_000_000);
  assert.equal(parseDurationText("1h"), 3_600_000_000_000);
  assert.equal(parseDurationText("100"), 100);
  assert.equal(parseDurationText("0ms"), null);
  assert.equal(parseDurationText("-5ms"), null);
  assert.equal(parseDurationText("abc"), null);
  assert.equal(parseDurationText("unbounded", false), null);
  assert.equal(parseDurationText("unbounded", true), "unbounded");

  assert.deepEqual(splitDurationNs(20_000_000), { amount: 20, unit: "ms" });
  assert.deepEqual(splitDurationNs(1_000_000_000), { amount: 1, unit: "s" });
  assert.equal(formatDurationValue(500_000), "500us");
  assert.equal(formatDurationValue("unbounded"), "unbounded");
  assert.equal(formatDurationValue({ cpp: "kPeriod" }), "kPeriod");
});

test("schemaFieldsFor maps schema definitions to widgets and surfaces newer-minor optional fields (BE11)", () => {
  const schema = sampleSchema("1.5");
  schema.$defs.spec.properties!.future_flag = {
    type: "boolean",
    "x-fw-kinds": ["algorithm"],
    description: "added in 1.5",
  };
  schema.$defs.input = {
    type: "object",
    properties: {
      name: { type: "string" },
      type: { $ref: "#/$defs/type" },
      role: { enum: ["trigger", "latest", "sync", "inout"] },
      watchdog: { $ref: "#/$defs/duration" },
      queue: { $ref: "#/$defs/queue" },
      init: { $ref: "#/$defs/value" },
      optional: { type: "boolean" },
    },
    required: ["name"],
  };

  assert.equal(kindApplies(schema, "inputs", "algorithm"), true);
  assert.equal(kindApplies(schema, "inputs", "type"), false);

  const inputFields = schemaFieldsFor(schema, "input");
  const byName = new Map(inputFields.map((f) => [f.name, f.widget]));
  assert.equal(byName.get("type"), "type");
  assert.equal(byName.get("role"), "enum");
  assert.equal(byName.get("watchdog"), "duration");
  assert.equal(byName.get("queue"), "queue");
  assert.equal(byName.get("init"), "value");
  assert.equal(byName.get("optional"), "boolean");

  const unknown = unknownOptionalSchemaFields(
    schema,
    "spec",
    new Set(["fw_spec", "kind", "name", "inputs", "outputs", "fields", "future_opt"]),
    "algorithm",
  );
  assert.deepEqual(
    unknown.map((f) => [f.name, f.widget]),
    [["future_flag", "boolean"]],
  );
});

test("JSON pointer navigation maps problem paths to selection and prefix matches child errors", () => {
  assert.deepEqual(decodeJsonPointer("/inputs/0/queue/depth"), ["inputs", "0", "queue", "depth"]);
  assert.deepEqual(decodeJsonPointer("/a~1b/c~0d"), ["a/b", "c~d"]);

  const problems: SpecProblem[] = [
    { severity: "error", path: "/inputs/0/watchdog", message: "bad watchdog" },
    { severity: "warning", path: "/outputs/1/type", message: "unknown msg" },
    { severity: "error", path: "/handlers/2/method", message: "bad method" },
    { severity: "error", path: "/name", message: "bad name" },
  ];
  assert.equal(problemsAtPath(problems, "/inputs/0").length, 1);
  assert.equal(problemsAtPath(problems, "/inputs/1").length, 0);
  assert.equal(problemsAtPath(problems, "/inputs/0", true).length, 0);
  assert.equal(problemsAtPath(problems, "/inputs/0/watchdog", true).length, 1);

  assert.deepEqual(selectionFromPointer("/inputs/0/watchdog"), { kind: "input", index: 0 });
  assert.deepEqual(selectionFromPointer("/outputs/1/type"), { kind: "output", index: 1 });
  assert.deepEqual(selectionFromPointer("/handlers/2/method"), { kind: "handler", index: 2 });
  assert.deepEqual(selectionFromPointer("/calls/0/srv"), { kind: "call", index: 0 });
  assert.deepEqual(selectionFromPointer("/name"), { kind: "block" });
});

test("defaultSpecForKind covers all 13 block kinds and switchSpecKind preserves compatible fields", () => {
  const schema = sampleSchema("1.3");
  for (const kind of BLOCK_KINDS) {
    const s = defaultSpecForKind(kind, "my_pkg");
    assert.equal(s.kind, kind);
    assert.ok(typeof s.name === "string" && s.name.length > 0);
  }
  const cur = {
    fw_spec: "1.3",
    kind: "algorithm",
    name: "KeepMe",
    inputs: [{ name: "a", type: { id: "fw/float64" }, role: "trigger" }],
    outputs: [{ name: "o", type: { id: "fw/float64" } }],
    handlers: [{ kind: "eos", method: "on_eos" }],
  };
  const switched = switchSpecKind(cur, "type", schema, "my_pkg");
  assert.equal(switched.kind, "type");
  assert.equal(switched.name, "KeepMe");
  assert.equal(switched.inputs, undefined, "block-only inputs stripped when switching to type");
  assert.equal(switched.handlers, undefined, "stale handlers dropped on kind switch");
});

test("Handler Matrix helpers materialize checked handlers and toggle uses/optional/emits cleanly (BE6)", () => {
  const checkedSpec = {
    handlers: [
      { kind: "data", method: "on_cmd", triggers: ["cmd"], uses: [{ port: "cfg" }], emits: ["torque"] },
      { kind: "safe_stop", method: "safe_stop", uses: [{ port: "cfg", optional: true }] },
    ],
  };
  const handlers = materializeHandlers({ kind: "algorithm" }, checkedSpec);
  assert.equal(handlers.length, 2);
  assert.deepEqual(handlerUsesPort(handlers[0], "cfg"), { used: true, optional: false });
  assert.deepEqual(handlerUsesPort(handlers[1], "cfg"), { used: true, optional: true });
  assert.equal(handlerEmitsPort(handlers[0], "torque"), true);

  // Toggle optional on handler 0 cfg -> becomes optional: true
  const h1 = toggleHandlerMatrix(handlers, 0, "cfg", "optional");
  assert.deepEqual(handlerUsesPort(h1[0], "cfg"), { used: true, optional: true });

  // Toggle uses off on handler 0 cfg -> removes cfg from uses
  const h2 = toggleHandlerMatrix(h1, 0, "cfg", "uses");
  assert.deepEqual(handlerUsesPort(h2[0], "cfg"), { used: false, optional: false });

  // Toggle optional on an unused port -> adds it as optional: true
  const h3 = toggleHandlerMatrix(h2, 0, "cfg", "optional");
  assert.deepEqual(handlerUsesPort(h3[0], "cfg"), { used: true, optional: true });

  // Toggle emits off and back on
  const h4 = toggleHandlerMatrix(h3, 0, "torque", "emits");
  assert.equal(handlerEmitsPort(h4[0], "torque"), false);
  const h5 = toggleHandlerMatrix(h4, 0, "torque", "emits");
  assert.equal(handlerEmitsPort(h5[0], "torque"), true);

  assert.deepEqual(moveItem(["a", "b", "c"], 1, -1), ["b", "a", "c"]);
  assert.equal(nextPortName("in", ["in", "in1"]), "in2");
  const cleaned = cleanupSpecForSend(
    { fw_spec: "1.3", kind: "algorithm", name: "X", inputs: [], derived: { bad: 1 } },
    sampleSchema("1.3"),
  );
  assert.equal(cleaned.inputs, undefined);
  assert.equal(cleaned.derived, undefined);
});

test("security: spec editor webview sources contain zero unsafe DOM sinks or native popups", () => {
  const editorDir = path.resolve(__dirname, "../..");
  const webviewFiles = [
    "webview/spec_editor.tsx",
    "webview/spec_property_panel.tsx",
    "webview/spec_widgets.tsx",
    "webview/spec_type_view.tsx",
  ];
  const forbidden = [
    /dangerouslySetInnerHTML/,
    /\.innerHTML\b/,
    /\.outerHTML\b/,
    /document\.write\b/,
    /insertAdjacentHTML\b/,
    /\beval\s*\(/,
    /\balert\s*\(/,
    /\bconfirm\s*\(/,
    /\bprompt\s*\(/,
    /console\.log\s*\(/,
  ];
  for (const rel of webviewFiles) {
    const raw = fs.readFileSync(path.join(editorDir, rel), "utf8");
    const src = raw.replace(/\/\*[\s\S]*?\*\//g, "").replace(/\/\/.*$/gm, "");
    for (const pat of forbidden) {
      assert.equal(pat.test(src), false, `${rel} must not match forbidden pattern ${pat}`);
    }
  }
});

// ---- 2a.4 Type Editor & Pin Sub-View unit tests ----

test("hardwareFieldFromRobotEntry converts scalars, units, and numeric/bool lists from robot.yaml", () => {
  assert.deepEqual(hardwareFieldFromRobotEntry({ key: "wheel_radius", value: "0.08", unit: "m" }), {
    name: "wheel_radius",
    type: "float64",
    unit: "m",
  });
  assert.deepEqual(
    hardwareFieldFromRobotEntry({ key: "imu_rpy", value: "[0.0, 0.0, 1.57]", unit: "rad", isList: true }),
    { name: "imu_rpy", type: "float64[]", unit: "rad" },
  );
  assert.deepEqual(hardwareFieldFromRobotEntry({ key: "flags", value: "[true, false]" }), {
    name: "flags",
    type: "bool[]",
  });
  assert.deepEqual(hardwareFieldFromRobotEntry({ key: "has_lidar", value: "true" }), {
    name: "has_lidar",
    type: "bool",
  });
  assert.deepEqual(hardwareFieldFromRobotEntry({ key: "frame_id", value: "base_link" }), {
    name: "frame_id",
    type: "string",
  });
});

test("createdTypeRef computes exact backfill references for all 6 instantiable non-block kinds (D3)", () => {
  assert.deepEqual(createdTypeRef({ kind: "type", name: "Pose" }, "ekf_nav"), { id: "ekf_nav/Pose" });
  assert.deepEqual(createdTypeRef({ kind: "type", name: "Pose", id: "custom/Pose" }, "ekf_nav"), { id: "custom/Pose" });
  assert.deepEqual(createdTypeRef({ kind: "enum", name: "Mode" }, "ekf_nav"), { id: "ekf_nav/Mode" });
  assert.deepEqual(createdTypeRef({ kind: "params", name: "EkfParams" }, "ekf_nav"), { id: "ekf_nav::EkfParams" });
  assert.deepEqual(createdTypeRef({ kind: "hardware", name: "DriveGeom", namespace: "bot" }, "ekf_nav"), {
    id: "bot::DriveGeom",
  });
  assert.deepEqual(createdTypeRef({ kind: "msg", name: "Status" }, "ekf_nav"), { id: "ekf_nav/msg/Status" });
  assert.deepEqual(createdTypeRef({ kind: "service", name: "Compute" }, "ekf_nav"), { cpp: "ekf_nav::Compute" });
  assert.equal(createdTypeRef({ kind: "file_validator", name: "sqlite" }, "ekf_nav"), null);
});

test("field_value parsing/formatting and D2 paramsConfigYamlFromSpec generate valid config YAML", () => {
  assert.deepEqual(parseFieldValueInput("[1, 0, 0]"), [1, 0, 0]);
  assert.deepEqual(parseFieldValueInput("[[1, 0], [0, 1]]"), [
    [1, 0],
    [0, 1],
  ]);
  assert.equal(parseFieldValueInput("true"), true);
  assert.equal(parseFieldValueInput("2.5"), 2.5);
  assert.equal(formatFieldValueInput([1, 2]), "[1,2]");
  assert.equal(snakeCase("EkfParams"), "ekf_params");
  for (const k of TYPE_EDITOR_KINDS) {
    assert.equal(defaultSpecForKind(k, "ws_pkg").kind, k);
  }

  const out = paramsConfigYamlFromSpec(
    {
      kind: "params",
      name: "FilterParams",
      fields: [
        { name: "gain", type: "float64", default: 1.5, min: 0, max: 10, desc: "loop gain" },
        { name: "mode", type: "string", key: "run_mode", default: "fast" },
      ],
    },
    "ws_pkg",
  );
  assert.ok(out);
  assert.equal(out.rel, "config/filter_params.yaml");
  assert.match(out.text, /ws_pkg::FilterParams/);
  assert.match(out.text, /gain: 1\.5\s+# float64, 0 \.\. 10: loop gain/);
  assert.match(out.text, /run_mode: "fast"/);
  assert.equal(paramsConfigYamlFromSpec({ kind: "params", name: "../evil" }, "ws_pkg"), null);
});

test("schemaFieldsFor filters sub-object fields by x-fw-kinds (guaranteed/coalesce hidden on algorithm)", () => {
  const subSchema: SpecSchema = {
    $schema: "https://json-schema.org/draft/2020-12/schema",
    "x-fw-version": "1.3",
    "x-fw-kinds": ["algorithm", "fs_plugin"],
    $defs: {
      output: {
        properties: {
          name: { type: "string" },
          guaranteed: { type: "boolean", "x-fw-kinds": ["fs_plugin"] },
          device: { type: "boolean", "x-fw-kinds": ["algorithm"] },
        },
        required: ["name"],
      },
      input: {
        properties: {
          name: { type: "string" },
          coalesce: { type: "boolean", "x-fw-kinds": ["fs_plugin"] },
        },
        required: ["name"],
      },
    },
  };
  assert.deepEqual(
    schemaFieldsFor(subSchema, "output", "algorithm").map((f) => f.name),
    ["name", "device"],
  );
  assert.deepEqual(
    schemaFieldsFor(subSchema, "output", "fs_plugin").map((f) => f.name),
    ["name", "guaranteed"],
  );
  assert.deepEqual(
    schemaFieldsFor(subSchema, "input", "algorithm").map((f) => f.name),
    ["name"],
  );
  assert.deepEqual(
    schemaFieldsFor(subSchema, "input", "fs_plugin").map((f) => f.name),
    ["name", "coalesce"],
  );
});

test("fieldTypeCandidatesForKind excludes fw/* and ROS message types for params and hardware", () => {
  const sampleTypes = [
    { id: "fw/float64", source: "fw", wire: null, enum: null },
    { id: "fw/Float64MultiArray", source: "fw_messages", wire: "std_msgs/msg/Float64MultiArray", enum: null },
    { id: "std_msgs/msg/Float64MultiArray", source: "ros", wire: "std_msgs/msg/Float64MultiArray", enum: null },
    { id: "my_pkg/Pose", source: "package", wire: null, enum: null },
    { id: "my_pkg/Mode", source: "package", wire: null, enum: ["IDLE", "RUN"] },
    { id: "PidGains", source: "package", wire: null, enum: null },
  ];
  assert.deepEqual(fieldTypeCandidatesForKind(sampleTypes, "params"), {
    label: "Params Structs",
    ids: ["PidGains"],
  });
  assert.equal(fieldTypeCandidatesForKind(sampleTypes, "hardware"), null);
  assert.equal(fieldTypeCandidatesForKind(sampleTypes, "msg"), null);
  assert.deepEqual(fieldTypeCandidatesForKind(sampleTypes, "type"), {
    label: "Project / ROS Types",
    ids: ["fw/Float64MultiArray", "std_msgs/msg/Float64MultiArray", "my_pkg/Pose", "my_pkg/Mode", "PidGains"],
  });
});

test("SpecClient caches types results and deduplicates concurrent clean types fetches", async () => {
  let calls = 0;
  const client = new SpecClient(async (args) => {
    calls++;
    await new Promise((r) => setTimeout(r, 10));
    assert.equal(args[0], "types");
    return {
      kind: "ended",
      code: 0,
      signal: null,
      stdout: JSON.stringify({
        fw_types: 1,
        types: [{ id: "fw/float64", source: "fw", wire: null, enum: null }],
        services: [],
        errors: [],
      }),
      stderr: "",
    };
  });
  const env = { PATH: "/usr/bin" };
  assert.equal(client.cachedTypes("/ws/pkg", env), null);
  const [a, b] = await Promise.all([
    client.types("/ws/pkg", env, undefined, new AbortController().signal),
    client.types("/ws/pkg", env, undefined, new AbortController().signal),
  ]);
  assert.equal(calls, 1);
  assert.equal(a.ok, true);
  assert.equal(b.ok, true);
  assert.equal(client.cachedTypes("/ws/pkg", env)?.types.length, 1);
  client.clearCache();
  assert.equal(client.cachedTypes("/ws/pkg", env), null);
});

// ---- WorkspaceEdit helpers and SpecClient apply / scaffoldEdits ----

test("utf8ColToUtf16 converts 1-based UTF-8 byte columns to 0-based UTF-16 positions across CJK and emoji (D5)", () => {
  // Pure ASCII
  assert.equal(utf8ColToUtf16("double x = 0.5;", 1), 0);
  assert.equal(utf8ColToUtf16("double x = 0.5;", 8), 7);
  assert.equal(utf8ColToUtf16("double x = 0.5;", 999), 15);

  // Traditional Chinese (each CJK char = 3 UTF-8 bytes, 1 UTF-16 code unit)
  const cjkLine = "/* 濾波 */ double alpha = 0.5;";
  // "/* " = 3 bytes, "濾波" = 6 bytes, " */ " = 4 bytes -> "double" starts at byte 13 (1-based col 14)
  const doubleByteCol = Buffer.byteLength("/* 濾波 */ ", "utf8") + 1;
  assert.equal(doubleByteCol, 14);
  const doubleUtf16 = utf8ColToUtf16(cjkLine, doubleByteCol);
  assert.equal(cjkLine.slice(doubleUtf16, doubleUtf16 + 6), "double");

  // 4-byte astral emoji (4 UTF-8 bytes, 2 UTF-16 code units / surrogate pair)
  const emojiLine = "// 🚀 gain";
  const gainByteCol = Buffer.byteLength("// 🚀 ", "utf8") + 1;
  assert.equal(gainByteCol, 9);
  const gainUtf16 = utf8ColToUtf16(emojiLine, gainByteCol);
  assert.equal(emojiLine.slice(gainUtf16), "gain");
});

test("validatePlanPaths rejects escaping paths and verifyDocumentVersions catches stale buffers (BE5)", () => {
  const basePlan: SpecApplyResult = {
    fw_spec_apply: 1,
    level: "auto",
    edits: [{ file: "types/pose.hpp", start: { line: 1, col: 1 }, end: { line: 1, col: 1 }, text: "" }],
    creates: [{ file: "types/pose_ros.hpp", text: "#pragma once\n" }],
    renames: { ports: [], fields: [] },
    todo: [],
    added: [],
    unmodified_notes: [],
    problems: [],
  };
  assert.equal(validatePlanPaths("/ws/pkg", basePlan), null);
  assert.match(
    validatePlanPaths("/ws/pkg", { ...basePlan, edits: [{ ...basePlan.edits[0], file: "../other/pose.hpp" }] }) ?? "",
    /outside project root/,
  );
  assert.match(
    validatePlanPaths("/ws/pkg", { ...basePlan, creates: [{ file: "/etc/passwd", text: "" }] }) ?? "",
    /outside project root/,
  );

  // Version check: matching versions pass; bumped version or newly opened doc fails
  const exp = new Map([
    ["types/pose.hpp", 3],
    ["CMakeLists.txt", 1],
  ]);
  const curOk = new Map([
    ["types/pose.hpp", 3],
    ["CMakeLists.txt", 1],
  ]);
  assert.equal(verifyDocumentVersions(["types/pose.hpp", "CMakeLists.txt"], exp, curOk), null);
  const curBumped = new Map([
    ["types/pose.hpp", 4],
    ["CMakeLists.txt", 1],
  ]);
  assert.match(verifyDocumentVersions(["types/pose.hpp"], exp, curBumped) ?? "", /changed while computing edits/);
  const curOpened = new Map([
    ["types/pose.hpp", 3],
    ["CMakeLists.txt", 1],
    ["package.xml", 1],
  ]);
  assert.match(verifyDocumentVersions(["package.xml"], exp, curOpened) ?? "", /was opened/);
});

test("snapshotProjectDocs captures dirty CMakeLists.txt and package.xml alongside source files (BE5)", () => {
  const snap = snapshotProjectDocs("/ws/pkg", [
    {
      uri: { scheme: "file", fsPath: "/ws/pkg/CMakeLists.txt" },
      version: 2,
      isDirty: true,
      getText: () => "# dirty cmake",
    },
    { uri: { scheme: "file", fsPath: "/ws/pkg/package.xml" }, version: 5, isDirty: false, getText: () => "<package/>" },
    {
      uri: { scheme: "file", fsPath: "/ws/pkg/types/pose.hpp" },
      version: 7,
      isDirty: true,
      getText: () => "struct Pose {};",
    },
    {
      uri: { scheme: "file", fsPath: "/ws/pkg-other/types/evil.hpp" },
      version: 1,
      isDirty: true,
      getText: () => "nope",
    },
  ]);
  assert.deepEqual(snap.unsaved, {
    "CMakeLists.txt": "# dirty cmake",
    "types/pose.hpp": "struct Pose {};",
  });
  assert.equal(snap.versions.get("CMakeLists.txt"), 2);
  assert.equal(snap.versions.get("package.xml"), 5);
  assert.equal(snap.versions.get("types/pose.hpp"), 7);
  assert.equal(snap.versions.has("../pkg-other/types/evil.hpp"), false);
  assert.equal(snap.dirtyBefore.has("CMakeLists.txt"), true);
  assert.equal(snap.dirtyBefore.has("package.xml"), false);
});

test("parseApplyOutput and SpecClient.apply / scaffoldEdits enforce root bounds and parse BE5 responses", async () => {
  const sampleOut = JSON.stringify({
    fw_spec_apply: 1,
    level: "auto",
    edits: [{ file: "types/p.hpp", start: { line: 4, col: 1 }, end: { line: 4, col: 10 }, text: "ok" }],
    creates: [{ file: "types/p_ros.hpp", text: "#pragma once\n" }],
    renames: { ports: [], fields: [] },
    todo: [],
    added: ["CMakeLists.txt: added find_package(std_msgs REQUIRED)"],
    unmodified_notes: [],
    problems: [],
  });
  const parsed = parseApplyOutput(sampleOut);
  assert.equal(parsed.ok, true);
  if (parsed.ok) {
    assert.equal(parsed.data.creates.length, 1);
    assert.equal(parsed.data.added.length, 1);
  }
  assert.equal(parseApplyOutput("not json").ok, false);

  const calls: { args: string[]; stdin?: string }[] = [];
  const client = new SpecClient(async (args, opts) => {
    calls.push({ args, stdin: opts.stdin });
    return { kind: "ended", code: 0, signal: null, stdout: sampleOut, stderr: "" };
  });
  const bad = await client.apply("/ws/pkg", {}, "../escape.hpp#Foo", {}, [], {}, new AbortController().signal);
  assert.equal(bad.ok, false);
  assert.equal(calls.length, 0);

  const okApply = await client.apply(
    "/ws/pkg",
    {},
    "types/p.hpp#P",
    { fw_spec: "1.3", kind: "type", name: "P" },
    [],
    { "types/p.hpp": "struct P {};" },
    new AbortController().signal,
  );
  assert.equal(okApply.ok, true);
  assert.deepEqual(calls[0].args, [
    "spec",
    "apply",
    "types/p.hpp#P",
    "--edits",
    "--json",
    "--stdin-files",
    "--root",
    "/ws/pkg",
  ]);

  const okScaff = await client.scaffoldEdits(
    "/ws/pkg",
    {},
    { fw_spec: "1.3", kind: "algorithm", name: "A" },
    { "CMakeLists.txt": "# unsaved" },
    new AbortController().signal,
  );
  assert.equal(okScaff.ok, true);
  assert.deepEqual(calls[1].args, [
    "scaffold",
    "--spec",
    "-",
    "--edits",
    "--json",
    "--stdin-files",
    "--root",
    "/ws/pkg",
  ]);
});

test("renameLayoutText updates edges and exposed pins only for matching instances and fs_plugin prefix", () => {
  const layout = writeLayoutText(
    { proc: { x: 100, y: 200 }, other: { x: 300, y: 400 } },
    {
      "src.pose -> proc.imu": [
        [10, 20],
        [30, 40],
      ],
      "proc.pose -> sink.in": [
        [50, 60],
        [70, 80],
      ],
      "src.pose -> other.imu": [
        [1, 2],
        [3, 4],
      ],
      "other.pose -> sink.in": [
        [5, 6],
        [7, 8],
      ],
    },
    {
      nav_group: ["proc.imu", "proc.pose", "other.imu", "other.pose"],
    },
  );

  const updated = renameLayoutText(layout, new Set(["proc"]), [
    { from: "imu", to: "imu_raw" },
    { from: "pose", to: "pose_est" },
  ]);
  assert.notEqual(updated, null);
  assert.deepEqual(readLayoutText(updated!), { proc: { x: 100, y: 200 }, other: { x: 300, y: 400 } });
  const routes = readLayoutRoutes(updated!);
  assert.deepEqual(routes["src.pose -> proc.imu_raw"], [
    [10, 20],
    [30, 40],
  ]);
  assert.deepEqual(routes["proc.pose_est -> sink.in"], [
    [50, 60],
    [70, 80],
  ]);
  assert.equal(routes["src.pose -> proc.imu"], undefined);
  assert.equal(routes["proc.pose -> sink.in"], undefined);
  // Same-named ports on unrelated instance `other` MUST stay untouched!
  assert.deepEqual(routes["src.pose -> other.imu"], [
    [1, 2],
    [3, 4],
  ]);
  assert.deepEqual(routes["other.pose -> sink.in"], [
    [5, 6],
    [7, 8],
  ]);

  const exposed = readLayoutExposed(updated!);
  assert.deepEqual(exposed.nav_group, ["other.imu", "other.pose", "proc.imu_raw", "proc.pose_est"]);

  // fs_plugin prefix URI endpoints
  const fsLayout = writeLayoutText(
    { a: { x: 10, y: 20 } },
    {
      "map://site.db:snapshot -> a.in": [
        [0, 0],
        [10, 10],
      ],
      "a.out -> map://site.db#/layer:tile": [
        [10, 10],
        [20, 20],
      ],
      "other://site.db:snapshot -> a.other": [
        [1, 1],
        [2, 2],
      ],
    },
  );
  const fsUpdated = renameLayoutText(
    fsLayout,
    new Set(),
    [
      { from: "snapshot", to: "full_map" },
      { from: "tile", to: "patch" },
    ],
    "map",
  );
  assert.notEqual(fsUpdated, null);
  const fsRoutes = readLayoutRoutes(fsUpdated!);
  assert.deepEqual(fsRoutes["map://site.db:full_map -> a.in"], [
    [0, 0],
    [10, 10],
  ]);
  assert.deepEqual(fsRoutes["a.out -> map://site.db#/layer:patch"], [
    [10, 10],
    [20, 20],
  ]);
  assert.deepEqual(fsRoutes["other://site.db:snapshot -> a.other"], [
    [1, 1],
    [2, 2],
  ]);

  // The sim target's own lines are renamed too, also when only they have the port
  const line: [number, number][] = [
    [0, 0],
    [10, 10],
  ];
  const simOnly = writeLayoutText({ a: { x: 1, y: 2 } }, {}, {}, { nodes: {}, edges: { "proc.imu -> a.in": line } });
  const simUpdated = renameLayoutText(simOnly, new Set(["proc"]), [{ from: "imu", to: "imu_raw" }]);
  assert.deepEqual(readLayoutSim(simUpdated!)!.edges, { "proc.imu_raw -> a.in": line });

  // No-op when nothing matches or invalid JSON
  assert.equal(renameLayoutText(layout, new Set(["nobody"]), [{ from: "imu", to: "imu_raw" }]), null);
  assert.equal(renameLayoutText("{not json", new Set(["proc"]), [{ from: "imu", to: "imu_raw" }]), null);

  // parseApplyOutput retains instances and prefix metadata from fw spec apply
  const parsed = parseApplyOutput(
    JSON.stringify({
      fw_spec_apply: 1,
      level: "auto",
      edits: [],
      creates: [],
      renames: {
        ports: [{ from: "imu", to: "imu_raw" }],
        fields: [],
        instances: { "graphs/nav.graph.yaml": ["proc"] },
        prefix: "map",
      },
      todo: [],
      added: [],
      unmodified_notes: [],
      problems: [],
    }),
  );
  assert.equal(parsed.ok, true);
  if (parsed.ok) {
    assert.deepEqual(parsed.data.renames.instances, { "graphs/nav.graph.yaml": ["proc"] });
    assert.equal(parsed.data.renames.prefix, "map");
  }
});

test("2b.5 explicit rename tracking stamps origins, never guesses delete+add, syncs handlers, and strips origin keys", () => {
  const loaded: Record<string, unknown> = {
    fw_spec: "1.3",
    kind: "algorithm",
    name: "Ekf",
    form: "class",
    inputs: [
      { name: "imu", type: { id: "fw/float64" }, role: "trigger" },
      { name: "cfg", type: { id: "fw/float64" }, role: "latest" },
    ],
    outputs: [{ name: "pose", type: { id: "fw/float64" } }],
    handlers: [{ kind: "data", method: "on_imu", triggers: ["imu"], uses: ["cfg"], emits: ["pose"] }],
  };
  const stamped = stampOriginalNames(loaded);
  assert.deepEqual(computeExplicitRenames(stamped), []);

  // Rename `imu` -> `imu_raw` in place + sync handlers
  const inputs = [...(stamped.inputs as Record<string, unknown>[])];
  inputs[0] = { ...inputs[0], name: "imu_raw" };
  const renamed = syncHandlersOnPortRename({ ...stamped, inputs }, "imu", "imu_raw");
  assert.deepEqual(computeExplicitRenames(renamed), [{ from: "imu", to: "imu_raw" }]);
  assert.deepEqual((renamed.handlers as Record<string, unknown>[])[0].triggers, ["imu_raw"]);

  // Delete `cfg` and add a brand-new `cfg2` (no ORIGIN_KEY) -> MUST NOT guess a rename!
  const deletedAndAdded = {
    ...renamed,
    inputs: [inputs[0], { name: "cfg2", type: { id: "fw/float64" }, role: "latest" }],
  };
  assert.deepEqual(computeExplicitRenames(deletedAndAdded), [{ from: "imu", to: "imu_raw" }]);

  // cleanupSpecForSend strips private ORIGIN_KEY before sending to fw
  const cleaned = cleanupSpecForSend(deletedAndAdded, SAMPLE_SCHEMA);
  for (const inp of (cleaned.inputs as Record<string, unknown>[]) ?? []) {
    assert.equal(ORIGIN_KEY in inp, false);
  }

  // Removing a port prunes stale `uses`/`emits`/`triggers`/`call`/`serve` references cleanly
  const prunedUses = pruneHandlersOnPortRemove(renamed, "cfg");
  assert.equal("uses" in (prunedUses.handlers as Record<string, unknown>[])[0], false);
  const prunedTrig = pruneHandlersOnPortRemove(prunedUses, "imu_raw");
  assert.equal("handlers" in prunedTrig, false);

  // Service struct Request / Response field renames
  const srv = stampOriginalNames({
    fw_spec: "1.3",
    kind: "service",
    name: "Calib",
    request: [{ name: "mode", type: { id: "int32" } }],
    response: [{ name: "ok", type: { id: "bool" } }],
  });
  (srv.request as Record<string, unknown>[])[0].name = "calib_mode";
  (srv.response as Record<string, unknown>[])[0].name = "success";
  assert.deepEqual(computeExplicitRenames(srv), [
    { from: "Request.mode", to: "Request.calib_mode" },
    { from: "Response.ok", to: "Response.success" },
  ]);
});

test("2b.5 findRegistrationMacros finds registrations cleanly while skipping comments, strings, and #defines", () => {
  const src = [
    "// FW_REGISTER_ALGORITHM(CommentedOut, INPUTS())",
    "/* FW_PARAMS(BlockCommented, FIELD(x)) */",
    "#define MY_MACRO FW_REGISTER_ALGORITHM(InDefine, INPUTS())",
    'const char* s = "FW_REGISTER_ALGORITHM(InString, INPUTS())";',
    "FW_PARAMS(ekf_nav::EkfParams, FIELD(gain))",
    "FW_HARDWARE(ekf_nav::DriveGeom, FIELD(radius))",
    'FW_ENUM(ekf_nav::Mode, "ekf_nav/Mode", Idle, Run)',
    "FW_REGISTER_ALGORITHM_CLASS(Ekf,",
    '  INPUTS(("imu", double, trigger)));',
    'FW_REGISTER_TYPE(ekf_nav::Reset::Request, "ekf_nav/Reset_Request")',
    'FW_REGISTER_TYPE(ekf_nav::Reset::Response, "ekf_nav/Reset_Response")',
  ].join("\n");
  const hits = findRegistrationMacros(src);
  assert.deepEqual(hits, [
    { macro: "FW_PARAMS", name: "EkfParams", line: 4 },
    { macro: "FW_HARDWARE", name: "DriveGeom", line: 5 },
    { macro: "FW_ENUM", name: "Mode", line: 6 },
    { macro: "FW_REGISTER_ALGORITHM_CLASS", name: "Ekf", line: 7 },
    { macro: "FW_REGISTER_TYPE", name: "Reset", line: 9 },
  ]);
});

test("2b.5 manifestBlockToSpec and buildEditPlanDiffs handle manifest fallback and UTF-8 cross-file diffs", () => {
  const mspec = manifestBlockToSpec({
    name: "ExtAlg",
    kind: "algorithm",
    package: "other_pkg",
    inputs: [{ name: "x", type: "fw/float64", trigger: "trigger" }],
    outputs: [{ name: "y", type: "fw/float64" }],
    resources: [],
    calls: [],
    serves: [],
    handlers: [{ name: "on_x", kind: "data", triggers: ["x"], uses: [], emits: ["y"], calls: [], resources: [] }],
    options: { reentrant: true, threads: 2 },
  });
  assert.equal(mspec.kind, "algorithm");
  assert.equal(mspec.form, "class");
  assert.equal((mspec.inputs as unknown[]).length, 1);
  assert.equal((mspec.handlers as unknown[]).length, 1);

  const orig = "// 中文註解\ndouble gain = 1.0;\n";
  const byteCol = Buffer.byteLength("double ", "utf8") + 1;
  const patched = applyTextEditsInMemory(orig, [
    { file: "params/p.hpp", start: { line: 2, col: byteCol }, end: { line: 2, col: byteCol + 4 }, text: "k_gain" },
  ]);
  assert.equal(patched, "// 中文註解\ndouble k_gain = 1.0;\n");

  const diffs = buildEditPlanDiffs(
    {
      fw_spec_apply: 1,
      level: "auto",
      edits: [
        { file: "params/p.hpp", start: { line: 2, col: byteCol }, end: { line: 2, col: byteCol + 4 }, text: "k_gain" },
      ],
      creates: [{ file: "types/new.hpp", text: "#pragma once\nstruct N {};\n" }],
      renames: { ports: [], fields: [] },
      todo: [],
      added: [],
      unmodified_notes: [],
      problems: [],
    },
    (rel) => (rel === "params/p.hpp" ? orig : null),
    new Map([["graphs/g.graph.layout.json", { before: '{\n  "a": 1\n}\n', after: '{\n  "b": 1\n}\n' }]]),
  );
  assert.equal(diffs.length, 3);
  assert.equal(diffs[0].file, "types/new.hpp");
  assert.equal(diffs[0].kind, "create");
  assert.equal(diffs[1].file, "params/p.hpp");
  assert.equal(diffs[1].added, 1);
  assert.equal(diffs[1].removed, 1);
  assert.ok(diffs[1].lines.some((l) => l.kind === "add" && l.text.includes("k_gain")));
  assert.equal(diffs[2].file, "graphs/g.graph.layout.json");
});

// ---- Sub-graphs, trees and installed packages in fw Library ----

const PACKAGES_JSON = JSON.stringify({
  fw_packages: 1,
  abi: { version: 12, arch: "aarch64", compiler: "gcc" },
  prefixes: ["/ws/install", "/opt/ros/humble"],
  packages: [
    {
      package: "ekf_nav",
      version: "0.1.0",
      manifest_version: 2,
      prefix: "/ws/install",
      manifest: "m",
      abi_status: "ok",
      abi_detail: null,
      counts: { blocks: 5, types: 2, subgraphs: 0, trees: 1, graphs: 2, docs: 0 },
      subgraphs: [],
      trees: ["mission.tree.yaml"],
      graphs: [],
      docs_index: null,
      shadowed: [],
    },
    {
      package: "pkg_provider",
      version: "0.2.0",
      manifest_version: 2,
      prefix: "/opt/ros/humble",
      manifest: "m",
      abi_status: "mismatch",
      abi_detail: "abi 11, this fw 12",
      counts: { blocks: 3, types: 1, subgraphs: 2, trees: 1, graphs: 0, docs: 1 },
      subgraphs: ["drive/loop.subgraph.yaml", "arm.subgraph.yaml"],
      trees: ["patrol.tree.yaml"],
      graphs: [],
      docs_index: "/opt/ros/humble/share/pkg_provider/docs/docs_index.json",
      shadowed: [{ prefix: "/opt/fw", version: "0.1.0", abi_status: "ok", manifest: "m" }],
    },
  ],
  errors: [],
});

test("readInstalledPackages reads fw packages --json and refuses anything else", () => {
  const read = readInstalledPackages(PACKAGES_JSON);
  assert.ok(typeof read !== "string");
  assert.deepEqual(read.prefixes, ["/ws/install", "/opt/ros/humble"]);
  assert.equal(read.packages.length, 2);
  const p = read.packages[1];
  assert.equal(p.version, "0.2.0");
  assert.equal(p.abiStatus, "mismatch");
  assert.deepEqual(p.counts, { blocks: 3, types: 1, subgraphs: 2, trees: 1 });
  assert.deepEqual(p.shadowed, [{ prefix: "/opt/fw", version: "0.1.0", abiStatus: "ok" }]);
  assert.equal(p.docsIndex, "/opt/ros/humble/share/pkg_provider/docs/docs_index.json");
  assert.equal(read.packages[0].docsIndex, null);
  assert.equal(typeof readInstalledPackages("not json"), "string");
  assert.equal(typeof readInstalledPackages('{"packages":[]}'), "string");
});

test("otherPackages leaves out the project's own; installedAssets gives pkg:// references and files", () => {
  const read = readInstalledPackages(PACKAGES_JSON);
  assert.ok(typeof read !== "string");
  const others = otherPackages(read.packages, "ekf_nav");
  assert.deepEqual(
    others.map((p) => p.package),
    ["pkg_provider"],
  );
  const assets = installedAssets(others[0]);
  assert.deepEqual(
    assets.map((a) => [a.kind, a.name, a.ref]),
    [
      ["subgraph", "arm", "pkg://pkg_provider/arm.subgraph.yaml"],
      ["subgraph", "loop", "pkg://pkg_provider/drive/loop.subgraph.yaml"],
      ["tree", "patrol", "pkg://pkg_provider/patrol.tree.yaml"],
    ],
  );
  assert.equal(
    assets[1].file,
    path.join("/opt/ros/humble", "share", "pkg_provider", "subgraphs", "drive", "loop.subgraph.yaml"),
  );
  assert.ok(assets.every((a) => a.readOnly && a.package === "pkg_provider"));
  const tip = packageTooltip(others[0]);
  assert.match(tip, /from \/opt\/ros\/humble/);
  assert.match(tip, /ABI: mismatch \(abi 11, this fw 12\)/);
  assert.match(tip, /hides 0\.1\.0 in \/opt\/fw/);
});

test("projectAssets finds the project's sub-graphs and trees under graphs/", () => {
  const root = fs.mkdtempSync(path.join(os.tmpdir(), "fw-assets-"));
  try {
    fs.mkdirSync(path.join(root, "graphs", "subgraphs"), { recursive: true });
    fs.mkdirSync(path.join(root, "graphs", ".hidden"), { recursive: true });
    fs.writeFileSync(path.join(root, "graphs", "subgraphs", "double_scale.subgraph.yaml"), "blocks: {}\n");
    fs.writeFileSync(path.join(root, "graphs", "mission.tree.yaml"), "root: {}\n");
    fs.writeFileSync(path.join(root, "graphs", "nav.graph.yaml"), "boxes: {}\n");
    fs.writeFileSync(path.join(root, "graphs", ".hidden", "x.subgraph.yaml"), "\n");
    fs.writeFileSync(path.join(root, "top.subgraph.yaml"), "\n"); // outside graphs/: not listed
    const { subgraphs, trees } = projectAssets(root, "ekf_nav");
    assert.deepEqual(
      subgraphs.map((a) => [a.name, a.ref, a.readOnly]),
      [["double_scale", "graphs/subgraphs/double_scale.subgraph.yaml", false]],
    );
    assert.deepEqual(
      trees.map((a) => a.ref),
      ["graphs/mission.tree.yaml"],
    );
    assert.equal(trees[0].package, "ekf_nav");
    assert.deepEqual(projectAssets(path.join(root, "missing"), ""), { subgraphs: [], trees: [] });
  } finally {
    fs.rmSync(root, { recursive: true, force: true });
  }
});

test("manifestStamp also sees packages installed in other prefixes; amentPrefixes leaves the project's install out", () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "fw-stamp-"));
  try {
    const install = path.join(dir, "ws", "install");
    const opt = path.join(dir, "opt", "ros");
    fs.mkdirSync(path.join(install, "share", "ekf_nav"), { recursive: true });
    fs.writeFileSync(path.join(install, "share", "ekf_nav", "fw_manifest.json"), "{}");
    fs.mkdirSync(path.join(opt, "share", "rclcpp"), { recursive: true }); // not an fw package
    const prefixes = amentPrefixes(
      { AMENT_PREFIX_PATH: [install, path.join(install, "ekf_nav"), opt, opt, ""].join(":") },
      install,
    );
    assert.deepEqual(prefixes, [opt]);
    assert.deepEqual(amentPrefixes({}), []);
    const before = manifestStamp(install, prefixes);
    assert.equal(before, manifestStamp(install)); // nothing of fw's under opt yet
    fs.mkdirSync(path.join(opt, "share", "pkg_provider"), { recursive: true });
    fs.writeFileSync(path.join(opt, "share", "pkg_provider", "fw_manifest.json"), "{}"); // apt-get install
    const after = manifestStamp(install, prefixes);
    assert.notEqual(after, before);
    assert.equal(manifestStamp(install), before); // without the prefixes, as before
    fs.rmSync(path.join(opt, "share", "pkg_provider"), { recursive: true }); // apt-get remove
    assert.equal(manifestStamp(install, prefixes), before);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("Export Package runs fw pack for the project, in its environment once it has been built", () => {
  assert.equal(
    packCommand("/ws/src/ekf_nav", "/ws/install/setup.bash", true),
    "source '/ws/install/setup.bash' && fw pack --root '/ws/src/ekf_nav' -o '/ws/src/ekf_nav/dist' --verify",
  );
  assert.equal(
    packCommand("/ws/it's", "/ws/install/setup.bash", false),
    "fw pack --root '/ws/it'\\''s' -o '/ws/it'\\''s/dist' --verify",
  );
  assert.equal(packCommand("/p", null, false), "fw pack --root '/p' -o '/p/dist' --verify");
});

// The type wiki card, from what fw docs show --json --expand printed for fw/Pose2D
test("typeDocMarkdown lays out fw docs show --json as a card, and says why there is none", () => {
  const pose = {
    fw_docs: 1,
    type: {
      id: "fw/Pose2D",
      name: "Pose2D",
      package: "fw",
      group: "geometry",
      kind: "message",
      cpp: "fw::Pose2D",
      header: "fw/ros/msgs/geometry.hpp",
      cmake_target: "fw::ros",
      ros_package: "geometry_msgs",
      wire: "geometry_msgs/msg/Pose2D",
      view: null,
      stamped: false,
      cross_box: true,
      cow: false,
      tile: false,
      description: "A pose | in the plane.",
      fields: [
        {
          name: "x",
          cpp_type: "double",
          default: "0",
          ref_cpp: null,
          description: "",
          unit: "m",
          range: null,
          key: null,
          group: null,
          persist: null,
          apply_immediate: false,
        },
        {
          name: "theta",
          cpp_type: "double",
          default: null,
          ref_cpp: null,
          description: "heading,\ncounter-clockwise",
          unit: null,
          range: ["-3.14", "3.14"],
          key: null,
          group: null,
          persist: null,
          apply_immediate: false,
        },
      ],
      nested_enums: [
        {
          name: "Frame",
          cpp: "fw::Pose2D::Frame",
          underlying_type: "uint8_t",
          strong: true,
          description: "",
          values: [{ name: "kMap", value: "0", description: "the map" }],
        },
      ],
      nested_types: [],
      methods: [],
      param_groups: [],
      enum_values: [],
      used_by: ["nav/Planner"],
    },
    compact: "double x = 0\ndouble theta\n",
    expanded: "double x = 0\ndouble theta\n",
  };
  const card = typeDocMarkdown(JSON.stringify(pose));
  assert.ok(!("error" in card));
  if ("error" in card) return;
  assert.equal(card.id, "fw/Pose2D");
  const md = card.markdown;
  assert.ok(md.startsWith("# `fw/Pose2D`\n\nA pose | in the plane.\n"));
  assert.ok(md.includes('| **Header** | `#include "fw/ros/msgs/geometry.hpp"` |'));
  assert.ok(md.includes("| **ROS wire** | `geometry_msgs/msg/Pose2D` |"));
  assert.ok(md.includes("| **Cross-box** | yes |"));
  // A unit or range on any field adds their columns; a cell stays on one line, its | escaped
  assert.ok(md.includes("| Field | Type | Default | Unit | Range | Description |"));
  assert.ok(md.includes("| `x` | `double` | `0` | m | — |  |"));
  assert.ok(md.includes("| `theta` | `double` | — | — | -3.14 … 3.14 | heading, counter-clockwise |"));
  assert.ok(md.includes("## enum `Frame` : `uint8_t`"));
  assert.ok(md.includes("| `kMap` | 0 | the map |"));
  assert.ok(md.includes("## Definition\n\n```\ndouble x = 0\ndouble theta\n```"));
  assert.ok(md.includes("## Used by\n\n- `nav/Planner`"));
  assert.ok(!md.includes("\n\n\n"));

  assert.deepEqual(typeDocMarkdown('{"fw_docs":1,"error":"type not found: Nope"}'), { error: "type not found: Nope" });
  assert.deepEqual(typeDocMarkdown(""), { error: "fw docs show gave no result" });
  assert.ok("error" in typeDocMarkdown('{"fw_docs":2,"type":{}}'));
});

test("readTypeList reads fw docs list --types --json", () => {
  const out = JSON.stringify({
    fw_docs: 1,
    package: "",
    types: [
      { id: "fw/Pose2D", kind: "message", package: "fw", wire: "geometry_msgs/msg/Pose2D", description: "pose" },
      { id: "fw/int32", kind: "primitive", package: "fw", wire: null, description: "" },
      { kind: "broken" },
    ],
  });
  assert.deepEqual(readTypeList(out), [
    { id: "fw/Pose2D", kind: "message", package: "fw", wire: "geometry_msgs/msg/Pose2D", description: "pose" },
    { id: "fw/int32", kind: "primitive", package: "fw", wire: null, description: "" },
  ]);
  assert.equal(readTypeList("nope"), "fw docs list gave no result");
});

test("installedTypes lists an installed package's documented types, sorted, and says why there are none", () => {
  const read = readInstalledPackages(PACKAGES_JSON);
  assert.ok(typeof read !== "string");
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "fw-types-"));
  try {
    const index = path.join(dir, "docs_index.json");
    fs.writeFileSync(
      index,
      JSON.stringify({
        fw_docs: 1,
        package: "pkg_provider",
        types: [
          { id: "pkg_provider/Wheel", kind: "struct", package: "pkg_provider", wire: null, description: "a wheel" },
          {
            id: "pkg_provider/Arm",
            kind: "message",
            package: "pkg_provider",
            wire: "pkg_provider/msg/Arm",
            description: "",
          },
        ],
      }),
    );
    const pkg = { ...read.packages[1], docsIndex: index };
    assert.deepEqual(
      (installedTypes(pkg) as { id: string }[]).map((t) => t.id),
      ["pkg_provider/Arm", "pkg_provider/Wheel"],
    );
    assert.equal(installedTypes(read.packages[0]), "No type docs installed");
    assert.match(installedTypes({ ...pkg, docsIndex: path.join(dir, "missing.json") }) as string, /^Cannot read /);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

// The Symbol Editor colours a pin by its type's kind; the port takes them alike, and fw types does not say which
test("typeTag: hardware and params from their header, messages, enums, built-in values and registered types", () => {
  const row = (r: Partial<SpecTypeRow> & { id: string }): SpecTypeRow => ({
    source: "package",
    group: "pkg",
    wire: null,
    cpp: null,
    header: null,
    enum: null,
    ...r,
  });
  const header =
    '#pragma once\nFW_HARDWARE(pkg::Wheels,\n  FW_FIELD(radius, "m"))\nFW_PARAMS( pkg::Gains, FW_FIELD(kp))\n  FW_PARAMS(pkg::Indented)\n';
  const declared = declaredParams(header);
  assert.deepEqual(
    [...declared],
    [
      ["pkg::Wheels", "hardware"],
      ["pkg::Gains", "params"],
    ],
  );
  assert.equal(
    typeTag(row({ id: "pkg::Wheels", cpp: "pkg::Wheels", header: "params/robot.hpp" }), declared),
    "hardware",
  );
  assert.equal(typeTag(row({ id: "pkg::Gains", cpp: "pkg::Gains" }), declared), "params");
  assert.equal(typeTag(row({ id: "other::Limits", cpp: "other::Limits" }), declared), "params"); // another package's
  assert.equal(typeTag(row({ id: "pkg/Pose", wire: "pkg/msg/Pose" }), declared), "message");
  assert.equal(typeTag(row({ id: "geometry_msgs/msg/Twist", source: "ros" }), declared), "message");
  assert.equal(typeTag(row({ id: "pkg/Mode", enum: ["idle", "run"] }), declared), "enum");
  assert.equal(typeTag(row({ id: "fw/float64", source: "fw", wire: "", cpp: "double" }), declared), "value");
  assert.equal(typeTag(row({ id: "pkg/Grid" }), declared), "type");
  // Only the project's own headers are read, and only one there to read is a file to open
  const rows = [
    row({ id: "pkg::Gains", cpp: "pkg::Gains", header: "params/gains.hpp" }),
    row({ id: "a", header: "/abs/x.hpp" }),
    row({ id: "b", header: "../up.hpp" }),
    row({ id: "c", header: "pkg/msg/c.hpp" }),
  ];
  assert.deepEqual(ownHeaders(rows), ["params/gains.hpp", "pkg/msg/c.hpp"]);
  const tagged = tagTypes(rows, declared, new Set(["params/gains.hpp"]));
  assert.equal(tagged[0].file, "params/gains.hpp");
  assert.equal(tagged[0].tag, "params");
  assert.equal(tagged[3].file, undefined);
});

test("switchSpecKind sanitizes {cpp} field types when switching from type to params/hardware", () => {
  const schema = SAMPLE_SCHEMA;
  const typeSpec = {
    fw_spec: "1.3",
    kind: "type",
    name: "Pose",
    fields: [
      { name: "v", type: { cpp: "Eigen::Vector3d" }, init: { cpp: "Eigen::Vector3d::Zero()" } },
      { name: "a", type: { id: "int32", cpp: "int" } },
    ],
  };
  const asParams = switchSpecKind(typeSpec, "params", schema, "pkg");
  assert.deepEqual(asParams.fields, [
    { name: "v", type: "float64" },
    { name: "a", type: "int32" },
  ]);
  const asHw = switchSpecKind(typeSpec, "hardware", schema, "pkg");
  assert.deepEqual(asHw.fields, [
    { name: "v", type: "float64", unit: "1" },
    { name: "a", type: "int32", unit: "1" },
  ]);
});
