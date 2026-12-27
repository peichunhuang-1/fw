// The launch log with colors, and the editor's scanners of C++ registrations: comments, digit separators, raw strings
import assert from "node:assert/strict";
import test from "node:test";
import { findRegistrationMacros } from "../shared/spec_edit_model";
import { declaredParams } from "../shared/type_tags";
import { LaunchLog } from "../src/launch_log";

test("LaunchLog reads error and death lines colored by RCUTILS_COLORIZED_OUTPUT=1", () => {
  const log = new LaunchLog();
  const colorized = [
    "\x1b[31m[fw_container_main-1] [ERROR] [1700000000.123] [main]: configure: sensor not found\x1b[0m",
    "\x1b[31m[ERROR] [fw_container_main-1]: process has died [pid 1234, exit code 1, cmd 'fw_container'].\x1b[0m",
    "",
  ].join("\n");
  log.feed(colorized);
  assert.equal(log.failures.length, 1, "expected 1 failure from ANSI-colorized output");
  assert.equal(log.failures[0]?.box, "main");
  assert.equal(log.failures[0]?.code, 1);
  assert.equal(log.failures[0]?.reason, "sensor not found");
});

test("findRegistrationMacros ignores // and /* */ comments", () => {
  const src = [
    "// FW_REGISTER_DRIVER(CommentedLine)",
    "/*",
    "FW_PARAMS(CommentedBlock, FIELD(x))",
    "*/",
    "FW_REGISTER_DRIVER(RealDriver);",
  ].join("\n");
  const hits = findRegistrationMacros(src);
  assert.deepEqual(
    hits.map((h) => h.name),
    ["RealDriver"],
  );
});

test("findRegistrationMacros reads past C++14 digit separators on the same line", () => {
  const src = "static constexpr int k = 1'000; FW_REGISTER_DRIVER(AfterDigitSep);\n";
  const hits = findRegistrationMacros(src);
  assert.deepEqual(
    hits.map((h) => h.name),
    ["AfterDigitSep"],
    "single quote in 1'000 should not swallow FW_REGISTER_DRIVER(AfterDigitSep)",
  );
});

test("findRegistrationMacros ignores a macro in a one-line raw string", () => {
  const src = 'const char* doc = R"(FW_REGISTER_DRIVER(FakeInRawString))";\n';
  const hits = findRegistrationMacros(src);
  assert.deepEqual(
    hits.map((h) => h.name),
    [],
    'macro inside single-line R"(...)" raw string should not produce a CodeLens hit',
  );
});

test("findRegistrationMacros ignores macros inside a raw string of several lines", () => {
  const src = 'const char* doc = R"(\nFW_REGISTER_DRIVER(FakeInMultilineRaw)\n)";\n';
  const hits = findRegistrationMacros(src);
  assert.deepEqual(
    hits.map((h) => h.name),
    [],
    'macro inside multiline R"(...)" raw string should not produce a CodeLens hit',
  );
});

test("declaredParams ignores macros in block comments and raw strings and reads those at column 0", () => {
  const src = [
    "/*",
    "FW_PARAMS(GhostInComment, FIELD(a))",
    "*/",
    'const char* s = R"(',
    "FW_PARAMS(GhostInRaw, FIELD(a))",
    ')";',
    "FW_HARDWARE(RealHw, FIELD(b))",
  ].join("\n");
  const found = declaredParams(src);
  assert.equal(found.has("GhostInComment"), false, "commented-out FW_PARAMS should not be detected");
  assert.equal(found.has("GhostInRaw"), false, "raw-string FW_PARAMS should not be detected");
  assert.equal(found.get("RealHw"), "hardware", "real top-level FW_HARDWARE should be detected");
});
