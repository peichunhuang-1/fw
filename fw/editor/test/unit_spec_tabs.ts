// The block editor's tabs in the workspace's state: what is written when, and what is taken back from it. No VS Code: the
// state here is a map, copied as VS Code copies it.
import assert from "node:assert/strict";
import { afterEach, beforeEach, mock, test } from "node:test";
import type { SpecDraft } from "../shared/spec_protocol";
import { draftInWords, SpecTabs } from "../src/spec_tabs";

const OPTIONS = { root: "/ws", mode: "symbol", title: "New Block" } as const;
const draft = (name: string, more: object = {}): SpecDraft => ({
  spec: { fw_spec: "1.4", kind: "algorithm", name, ...more },
});
const WEEK = 7 * 24 * 60 * 60 * 1_000;

function memory() {
  const all = new Map<string, unknown>();
  const writes: string[] = [];
  return {
    all,
    writes,
    keys: () => [...all.keys()],
    get: <T>(key: string) => all.get(key) as T | undefined,
    update: async (key: string, value: unknown) => {
      writes.push(`${value === undefined ? "-" : "+"}${key}`);
      if (value === undefined) all.delete(key);
      else all.set(key, JSON.parse(JSON.stringify(value)));
    },
  };
}
const open = (state: ReturnType<typeof memory>) => new SpecTabs(state, assert.ifError);

beforeEach(() => mock.timers.enable({ apis: ["setTimeout", "Date"], now: 1_000_000 }));
afterEach(() => mock.timers.reset());

test("a tab is written once in a while, as it is then, and is there for the next window", () => {
  const state = memory();
  const tabs = open(state);
  for (const name of ["E", "Ek", "Ekf"]) tabs.keep("a", { options: OPTIONS, draft: draft(name) });
  assert.deepEqual(state.writes, [], "not at every key");
  assert.equal(tabs.get("a")?.draft?.spec.name, "Ekf", "this window has it at once");
  assert.deepEqual(tabs.ids(), ["a"]);

  // Who goes on typing does not put it off
  mock.timers.tick(900);
  tabs.keep("a", { options: OPTIONS, draft: draft("EkfNode") });
  mock.timers.tick(100);
  assert.deepEqual(state.writes, ["+fw.specTab.a"]);
  state.all.set("fw.other", 1);
  const next = open(state);
  assert.deepEqual(next.ids(), ["a"], "what is another's is not a tab");
  assert.deepEqual(next.get("a"), { options: OPTIONS, draft: draft("EkfNode"), at: 1_000_900 });

  tabs.keep("a", { options: OPTIONS, draft: null });
  mock.timers.tick(1_000);
  assert.equal(open(state).get("a")?.draft, null);
});

test("a tab that is closed is gone, and one that was waiting to be written does not come back", () => {
  const state = memory();
  const tabs = open(state);
  tabs.keep("a", { options: OPTIONS, draft: draft("Ekf") });
  mock.timers.tick(1_000);
  tabs.keep("a", { options: OPTIONS, draft: draft("Ekf2") });
  tabs.drop("a");
  assert.equal(tabs.get("a"), undefined);
  mock.timers.tick(5_000);
  assert.deepEqual([...state.all.keys()], []);
});

test("what another version of the editor wrote is told from what is not there", () => {
  const state = memory();
  const put = (id: string, tab: unknown) => state.all.set(`fw.specTab.${id}`, tab);
  const good = { options: OPTIONS, draft: draft("Ekf"), at: 5 };
  const target = { list: "inputs", index: 0, key: "type", label: "in", kinds: ["type"] };
  put("good", good);
  put("minor", { ...good, draft: draft("Ekf", { fw_spec: "1.99", later: true }) });
  put("page", { ...good, draft: { ...good.draft, newType: { target, spec: { kind: "type", name: "Pose" } } } });
  const unreadable: Record<string, unknown> = {
    major: { ...good, draft: draft("Ekf", { fw_spec: "2.0" }) },
    start: { ...good, options: { ...OPTIONS, initialSpec: { fw_spec: "2.0" } } },
    type: { ...good, draft: { ...good.draft, newType: { target, spec: { fw_spec: "2.0" } } } },
    root: { ...good, options: {} },
    age: { ...good, at: undefined },
    text: "Ekf",
    empty: null,
  };
  for (const [id, tab] of Object.entries(unreadable)) put(id, tab);
  const tabs = open(state);
  assert.deepEqual(tabs.get("good"), good);
  assert.ok(tabs.get("minor"), "a minor version only adds keys");
  assert.ok(tabs.get("page")?.draft?.newType);
  for (const id of Object.keys(unreadable)) assert.equal(tabs.get(id), null, id);
  assert.equal(tabs.get("none"), undefined);
});

test("of the tabs that did not come back, those are asked about that held something this week", () => {
  const state = memory();
  const put = (id: string, tab: unknown) => state.all.set(`fw.specTab.${id}`, tab);
  mock.timers.setTime(10 * WEEK);
  put("recent", { options: OPTIONS, draft: draft("Recent"), at: 9 * WEEK + 1 });
  put("old", { options: OPTIONS, draft: draft("Old"), at: 9 * WEEK });
  put("untouched", { options: OPTIONS, draft: null, at: 10 * WEEK });
  put("unreadable", { options: OPTIONS, draft: draft("Later", { fw_spec: "2.0" }), at: 10 * WEEK });
  put("open", { options: OPTIONS, draft: draft("Open"), at: 0 });
  const tabs = open(state);
  const lost = tabs.lost(["recent", "old", "untouched", "unreadable"]);
  assert.deepEqual(
    lost.map(({ id, draft }) => [id, draft.spec.name]),
    [["recent", "Recent"]],
  );
  assert.deepEqual(
    tabs.ids().sort(),
    ["open", "recent"],
    "the others are dropped; one that is open stays, however old",
  );
});

test("a draft is named as the page names it", () => {
  assert.equal(draftInWords(OPTIONS, draft("Ekf")), "the new algorithm 'Ekf'");
  assert.equal(draftInWords(OPTIONS, { spec: { kind: "params", name: "" } }), "the new params");
  assert.equal(draftInWords({ ...OPTIONS, editTarget: "a.cpp#Ekf" }, draft("Ekf")), "the changes to 'Ekf'");
});
