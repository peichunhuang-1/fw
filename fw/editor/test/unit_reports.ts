// What the editor reads of fw doctor --json and fw data backups --json
import assert from "node:assert/strict";
import test from "node:test";
import { dataFileOf } from "../shared/resource_options";
import { backupRows, readBackups } from "../src/data_backups";
import { doctorSummary } from "../src/doctor_summary";

test("fw doctor in a line: nothing missing, or the first of what is, errors before warnings", () => {
  const of = (warnings: string[], errors: string[]) =>
    doctorSummary(JSON.stringify({ fw_doctor: 1, fw_version: "0.4.0", warnings, errors }));
  assert.deepEqual(of([], []), { level: "ok", text: "Nothing is missing (fw 0.4.0)" });
  assert.deepEqual(of(["no doxygen"], []), { level: "warning", text: "no doxygen" });
  assert.deepEqual(of(["no doxygen", "no docs"], ["a bad manifest"]), {
    level: "error",
    text: "a bad manifest (and 2 more)",
  });
  assert.equal(doctorSummary("fw doctor (fw 0.4.0)"), null);
  assert.equal(doctorSummary('{"fw_doctor":2}'), null, "a version this editor does not know");
});

test("the backups of a data:// file, each by when it was made, with the number fw data restore takes", () => {
  const listed = readBackups(
    '{"fw_data_backups":1,"file":"/p/data/a.txt","backups":[{"name":"20261231-093000-after_crash-2.txt","clean":false},{"name":"mine.txt","clean":true}]}',
  )!;
  assert.deepEqual(
    backupRows(listed).map((r) => [r.value, r.label, r.description]),
    [
      ["0", "2026-12-31 09:30:00", "after a crash: it was not closed properly"],
      ["1", "mine.txt", "closed properly"],
    ],
  );
  assert.equal(readBackups("no backups of /p/data/a.txt"), null);
});

test("the data:// file a resource is kept in", () => {
  assert.equal(dataFileOf({ options: { store: "data://graph/graph.txt" } }), "data://graph/graph.txt");
  assert.equal(dataFileOf({ plugin: "data://db/run.txt" }), "data://db/run.txt");
  assert.equal(dataFileOf({ plugin: "pkg://maps/site.db" }), null);
  assert.equal(dataFileOf({}), null);
});
