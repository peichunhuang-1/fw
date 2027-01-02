// What Connect a URI… offers by a port's type: what fw check takes there, and why nothing goes where nothing does
import assert from "node:assert/strict";
import { test } from "node:test";
import { readManifest } from "../src/manifest";
import type { UriPort } from "../src/uri_choices";
import { uriChoices, uriFits, withPort } from "../src/uri_choices";

const port = (name: string, type: string) => ({ name, type, trigger: "latest" });
const plugin = (name: string, prefix: string, inputs: object[], outputs: object[]) => ({
  name,
  kind: "fs_plugin",
  source: null,
  prefix,
  inputs,
  outputs,
  calls: [],
  resources: [],
  serves: [],
  handlers: [],
  options: {},
});
const read = readManifest(
  JSON.stringify({
    fw_manifest: 2,
    builtin: [],
    packages: [
      {
        package: "p",
        prefix: "/p",
        libraries: [],
        types: [
          { name: "p/Pose", wire: "geometry_msgs/msg/Pose" },
          { name: "p/Map", wire: null },
          { name: "p/Row", wire: null },
        ],
        params: [
          { type: "p::Gains", hardware: false, groups: [], fields: [] },
          { type: "p::Wheels", hardware: true, groups: [], fields: [] },
        ],
        blocks: [
          plugin("Vocabulary", "voc", [], [port("voc", "p/Voc")]),
          plugin("Maps", "map", [], [port("snapshot", "p/Map"), port("pose", "p/Pose")]),
          plugin("Rows", "row", [port("row", "p/Row")], []),
          plugin("Tables", "table", [port("a", "p/Row"), port("b", "p/Map")], [port("all", "p/Row")]),
        ],
      },
    ],
  }),
);
assert.ok(typeof read !== "string", String(read));

const of = (type: string | null, side: "in" | "out" = "in", more: Partial<UriPort> = {}, robot: string | null = null) =>
  uriChoices({ side, type, generic: false, config: false, source: null, ...more }, read, robot);
const shown = (c: ReturnType<typeof of>) => c.schemes.map((s) => s.prefix + s.suffix);

test("an input is offered what gives its type", () => {
  assert.deepEqual(shown(of("p::Gains")), ["config://"]);
  assert.deepEqual(shown(of("p/Voc")), ["voc://"]);
  // A plugin with several outputs: the URI names the one
  assert.deepEqual(shown(of("p/Map")), ["map://:snapshot"]);
  // A .msg form is kept as state, next to a plugin that gives the type
  assert.deepEqual(shown(of("p/Pose")), ["map://:pose", "state://"]);
  assert.ok(of("p::Gains").schemes[0]!.files.test("a.yaml"));
  assert.ok(!of("p::Gains").schemes[0]!.files.test("a.txt"));
});

test("an output is offered what takes its type", () => {
  assert.deepEqual(shown(of("p/Pose", "out")), ["out://", "state://"]);
  assert.deepEqual(shown(of("p::Gains", "out")), ["config://"]);
  // A plugin's write ports; one with a single port is not named
  assert.deepEqual(shown(of("p/Row", "out")), ["row://", "table://:a"]);
  assert.deepEqual(shown(of("p/Map", "out")), ["table://:b"]);
  // Which plugin, and where its files are
  assert.deepEqual(
    of("p/Row", "out").schemes.map((s) => s.note),
    ["a file Rows writes, in row/", "a file Tables writes, in table/"],
  );
  assert.equal(of("p/Voc").schemes[0]!.note, "a file Vocabulary reads, in voc/");
});

test("where no URI goes, why", () => {
  assert.match(of("fw/bool").why ?? "", /no file gives a fw\/bool/);
  assert.match(of("fw/bool", "out").why ?? "", /fw\/bool has none/);
  assert.match(of("p::Wheels", "out").why ?? "", /p::Wheels has none/);
  // Hardware is the robot's: with one in the graph, its URI whole
  assert.match(of("p::Wheels").why ?? "", /Add robot…/);
  const robot = of("p::Wheels", "in", {}, "base");
  assert.deepEqual([robot.schemes, robot.exact, robot.why], [[], ["robot://base/hardware"], null]);
  assert.notEqual(of("fw::TfBuffer").why, null);
});

test("a type that is not settled is offered everything, and a config pin the config files", () => {
  const all = ["config://", "state://", "voc://", "map://", "table://"];
  assert.deepEqual(shown(of(null)), all);
  assert.deepEqual(shown(of("T", "in", { generic: true })), all);
  assert.deepEqual(shown(of(null, "out")), ["out://", "state://", "config://", "row://", "table://"]);
  assert.deepEqual(shown(of(null, "in", { config: true })), ["config://"]);
  // Nothing is known of the blocks yet: what fw gives by itself
  const none = uriChoices({ side: "in", type: "p/Voc", generic: false, config: false, source: null }, null, null);
  assert.deepEqual(shown(none), ["config://", "state://"]);
});

test("a URI of the graph fits by its scheme and the port it names; a new one gets the port", () => {
  const map = of("p/Map");
  assert.ok(uriFits("map://site.bin:snapshot", map));
  assert.ok(!uriFits("map://site.bin:pose", map));
  assert.ok(!uriFits("map://site.bin", map), "which of its outputs is not said");
  assert.ok(!uriFits("state://x", map));
  // One port on that side: named or not, but not one of the other side
  const row = of("p/Row", "out");
  assert.ok(uriFits("row://a.csv", row) && uriFits("row://a.csv:row", row));
  assert.ok(!uriFits("table://a.csv:all", row));
  assert.ok(uriFits("robot://base/hardware", of("p::Wheels", "in", {}, "base")));
  assert.equal(withPort("map://site.bin", map), "map://site.bin:snapshot");
  assert.equal(withPort("map://site.bin:pose", map), "map://site.bin:pose", "what was typed stays");
  assert.equal(withPort("voc://a.bin", of("p/Voc")), "voc://a.bin");
  assert.equal(withPort("other://a", map), "other://a");
});
