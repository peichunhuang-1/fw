"""fw graph: every operation of fw graph edit, in both ways of asking for it, and new, extract and operations.

- fixtures/graph_edits.yaml: a text, operations, and what becomes of the text, as a diff. Each goes through --json, as the
  editor sends it, and through the command line where one operation can be written there; both give the same file.
  Every operation and every parameter must be in a case. After a change that is meant: --update, then read the diff.
- comments: no edit loses a comment but of what it takes out (the rules in tools/fw/yaml_text.hpp), on files with
  comments everywhere a graph file can have them.
- what the command does with its arguments, files and errors, and that a refused edit leaves the file as it was.
- fixtures/graph_operations.json, which the editor's tests compare with what the canvas sends, is what fw has.

usage: check_fw_graph.py <fw> <build dir> <source dir> <scratch dir> [--update]
"""

import difflib
import json
import os
import pathlib
import re
import shutil
import subprocess
import sys
from collections import Counter

import yaml
from checks import check, finish

fw, build_dir, source, scratch = sys.argv[1:5]
update = "--update" in sys.argv[5:]
shutil.rmtree(scratch, ignore_errors=True)
here = pathlib.Path(scratch)
here.mkdir(parents=True)
CASES = pathlib.Path(source, "tests", "fixtures", "graph_edits.yaml")


def run(*args, stdin="", cwd=scratch, env=None):
    return subprocess.run([fw, "graph", *map(str, args)], input=stdin.encode(), capture_output=True, cwd=cwd, env=env)


def asked(args, stdin):
    r = run(*args, "--json", stdin=json.dumps(stdin))
    check(r.returncode == 0 and not r.stderr, f"{args}: {r.returncode} {r.stderr.decode()}")
    return json.loads(r.stdout)


def edited(text, ops, subgraph=False):
    return asked(["edit", "a.subgraph.yaml" if subgraph else "a.graph.yaml"], {"text": text, "ops": ops})


def read(path):
    return path.read_bytes().decode()


def write(path, text):
    path.write_bytes(text.encode())
    return path


OPERATIONS = {o["op"]: o for o in json.loads(run("operations", "--json").stdout)}
KINDS = {name: {p["name"]: p["kind"] for p in o["parameters"]} for name, o in OPERATIONS.items()}


# ---- The cases ----


def changes(before, after):
    return "\n".join(difflib.unified_diff(before.split("\n"), after.split("\n"), "", "", "", "", 0, ""))


def answer(case, text):
    subgraph = case.get("subgraph", False)
    if "extract" in case:
        return asked(["extract", "a.subgraph.yaml" if subgraph else "a.graph.yaml"], {"text": text, **case["extract"]})
    return edited(text, case["ops"], subgraph)


def outcome(case, text):
    out = answer(case, text)
    if "error" in out:
        return {"error": out["error"]}
    new = {"file": out["subgraph"]} if "extract" in case else {}
    return {"changes": changes(text, out["text"]), **new}


def written(kind, v):
    """A value as the command line takes it; None: it cannot say this one"""
    if v is None:
        return ""
    if kind == "flag":
        return "true" if v else "false"
    parts = []
    if kind == "list":
        parts = v
        out = ",".join(v)
    elif kind == "map":
        parts = [x for pair in v.items() for x in pair]
        out = ",".join(f"{a}={b}" for a, b in v.items())
    elif kind == "edges":
        parts = [e[k] for e in v for k in ("from", "to")]
        out = ",".join(f"{e['from']}->{e['to']}" for e in v)
    else:
        return str(v) if str(v) != "" else None
    return None if not parts or any("," in p or p == "" for p in parts) else out


class Lines(yaml.SafeDumper):
    pass


Lines.add_representer(
    str, lambda d, s: d.represent_scalar("tag:yaml.org,2002:str", s, style="|" if "\n" in s else None)
)
Lines.add_representer(dict, lambda d, v: d.represent_mapping("tag:yaml.org,2002:map", v.items()))


def tall(text):
    """The same file, with every text that is a value on its line written under a >-, and the comment after it there"""
    out = []
    for line in text.split("\n"):
        m = re.fullmatch(r"(( *)(?:- )?(?:[\w./]+: )?)([A-Za-z/~][^\"'{}\[\]#]*?)( +#.*)?", line)
        if (
            m
            and (m[1].endswith(": ") or m[1].endswith("- "))
            and ": " not in m[3]
            and isinstance(yaml.safe_load(m[3]), str)
        ):
            out += [f"{m[1]}>-{m[4] or ''}", f"{m[2]}    {m[3]}"]
        else:
            out.append(line)
    return "\n".join(out)


groups = yaml.safe_load(CASES.read_text())
seen = {name: set() for name in OPERATIONS}
typed = restyled = 0
for group in groups:
    for case in group["cases"]:
        now = outcome(case, group["text"])
        if update:
            for k in ("error", "changes", "file"):
                case.pop(k, None)
            case.update(now)
        asked_for = case["ops"] if "ops" in case else case["extract"]
        what = f"{group['about']}: {json.dumps(asked_for)}"
        want = {k: case[k] for k in ("error", "changes", "file") if k in case}
        check(now == want, f"{what}\n--- wanted\n{want}\n--- got\n{now}")
        if (other := tall(group["text"])) != group["text"]:
            restyled += 1
            one, two = (answer(case, t) for t in (group["text"], other))
            same = one.get("error") == two.get("error") and all(
                yaml.safe_load(one.get(k, "")) == yaml.safe_load(two.get(k, "")) for k in ("text", "subgraph")
            )
            check(same, f"{what}: with its texts under >-\n{other}\n--- wanted\n{one}\n--- got\n{two}")
        for op in case.get("ops", []):
            seen[op["op"]] |= op.keys() - {"op"}
        if len(case.get("ops", [])) != 1:
            continue
        # The same on the command line, on a file
        (op,) = case["ops"]
        args = {k: written(KINDS[op["op"]][k], v) for k, v in op.items() if k != "op"}
        if None in args.values():
            continue
        typed += 1
        file = write(here / ("t.subgraph.yaml" if case.get("subgraph") else "t.graph.yaml"), group["text"])
        r = run("edit", file, op["op"], *(f"{k}={v}" for k, v in args.items()))
        if "error" in now:
            check(r.returncode == 1 and now["error"] in r.stderr.decode(), f"{what}: on the command line: {r}")
            check(read(file) == group["text"], f"{what}: refused, and the file changed")
        else:
            check(r.returncode == 0, f"{what}: on the command line: {r}")
            check(changes(group["text"], read(file)) == now["changes"], f"{what}: on the command line:\n{read(file)}")
if update:
    head = CASES.read_text().split("\n- about:")[0]
    CASES.write_text(head + "\n" + yaml.dump(groups, Dumper=Lines, sort_keys=False, width=1 << 30, allow_unicode=True))
for name, kinds in KINDS.items():
    check(not kinds.keys() - seen[name], f"{name}: no case gives {sorted(kinds.keys() - seen[name])}")
print(
    f"{sum(len(g['cases']) for g in groups)} cases, {typed} of them on the command line too, {restyled} with texts under >- too"
)


# ---- Comments ----
# Each comment says what owns it (#@<names>): an edit may lose it only if it takes out one of those names

LINES = """#@file
version: 1
ros_distro: humble
robots:
  rover: { kind: rover, path: ../rover }   #@rover
sim: { mode: lockstep }   #@sim
boxes:
  #@sense
  sense:   #@sense
    workers: 2   #@sense
    blocks:
      #@file a header, no item's

      #@cam
      cam:   { driver: Stereo }   #@cam
      gate:
        algorithm: fw/Gate   #@gate
        #@gate
        init: { when: true }
        queue:   #@gate,queue
          #@gate,queued-in
          in: 4   #@gate,queued-in
          d:   #@gate,queued-d
            depth: 8   #@gate,queued-d
            policy: drop_newest   #@gate,queued-d
      wheels: { device: WheelBus, sim: { speeds: joints } }   #@wheels
      goal: { ros: goal_in, topics: { goal: /goal } }   #@goal
      scans:
        ros: scans_in   #@scans
        topics:   #@scans
          #@scans
          front:   #@scans
            topic: /front   #@scans
            stamp: receive   #@scans,stamp
            #@scans,qos
            qos:   #@scans,qos
              reliability: best_effort   #@scans,qos,reliability
              depth: 5   #@scans,qos,depth
          back: /back   #@scans
      reset:
        ros: reset_in   #@reset
        service:   #@reset
          name: /reset   #@reset
          timeout: 2s   #@reset
          #@reset,inflight
          max_inflight: 4   #@reset,inflight
      tf:
        ros: tf_out   #@tf
        topics:   #@tf,static
          base:   #@tf,static
            static: true   #@tf,static
    resources:
      #@map
      map: { type: sample/Counts }   #@map
  act:
    blocks:
      motor:
        driver: Motor   #@motor
      pid: { algorithm: Pid, hardware: { max_speed: max_wheel } }   #@pid
  io:
    blocks: { out: { algorithm: fw/Not } }
groups:
  #@loop
  loop: { period: 2ms, blocks: [gate, cam] }   #@loop
edges:
  #@cam>gate
  - cam.left -> gate.in   #@cam>gate
  - gate.out -> [motor.x, pid.x]   #@gate>motor,pid
  - from: cam.right   #@cam>gate
    to:
      - gate.d   #@cam>gate
  - map -> gate.counts
taps:
  - { output: gate.out, record: true }   #@tap,gate
probes:
  chain: [gate.out, cam]   #@chain
ports:
  inputs:
    cmd: { to: motor.cmd }   #@cmd
  outputs:
    o: { from: gate.out }
"""
# The same in { } over lines, a comment inside them
FLOW = """version: 1   #@file
ros_distro: humble
robots: { rover: { kind: rover, path: ../rover } }   #@rover
sim: { mode: lockstep }
boxes:
  sense: { workers: 2,   #@sense
    blocks: { cam: { driver: Stereo },   #@cam
      gate: { algorithm: fw/Gate,   #@gate
        init: { when: true },   #@gate
        queue: { in: 4,   #@gate,queued-in
          d: { depth: 8, policy: drop_newest } } },   #@gate
      wheels: { device: WheelBus, sim: { speeds: joints } },
      goal: { ros: goal_in, topics: { goal: /goal } },
      scans: { ros: scans_in, topics: { front: { topic: /front,   #@scans
          stamp: receive,   #@scans,stamp
          qos: { reliability: best_effort,   #@scans,qos,reliability
            depth: 5 } },   #@scans
        back: /back } },   #@scans
      reset: { ros: reset_in, service: { name: /reset, timeout: 2s,   #@reset
          max_inflight: 4 } },   #@reset
      tf: { ros: tf_out, topics: { base: { static: true } } } },
    resources: { map: { type: sample/Counts } } }   #@sense
  act:
    blocks: { motor: { driver: Motor },   #@motor
      pid: { algorithm: Pid, hardware: { max_speed: max_wheel } } }
  io: { blocks: { out: { algorithm: fw/Not } } }
groups: { loop: { period: 2ms, blocks: [gate, cam] } }   #@loop
edges: [ cam.left -> gate.in,   #@cam>gate
  "gate.out -> [motor.x, pid.x]",   #@gate>motor,pid
  map -> gate.counts ]
taps: [ { output: gate.out, record: true } ]   #@tap,gate
probes: { chain: [gate.out, cam] }   #@chain
ports: { inputs: { cmd: { to: motor.cmd } },   #@cmd
  outputs: { o: { from: gate.out } } }
"""


def op(name, /, **args):
    return {"op": name, **args}


def edge(text):
    a, b = text.split(" -> ")
    return {"from": a, "to": b}


# [the operations, the names they take out]
COMMENT_CASES = [
    ([op("add_block", box="sense", name="lidar", kind="driver", type="Lidar")], []),
    ([op("add_block", box="io", name="x2", kind="algorithm", type="fw/Not")], []),
    ([op("add_block", box="fresh", name="x3", kind="algorithm", type="fw/Not", new_box=True)], []),
    ([op("add_box", name="extra")], []),
    ([op("rename_box", **{"from": "act", "to": "drive"})], []),
    ([op("remove", nodes=["gate"])], ["gate", "chain", "tap"]),
    ([op("remove", nodes=["cam"])], ["cam", "chain"]),
    ([op("remove", nodes=["motor"])], ["motor", "cmd"]),
    ([op("remove", nodes=["pid"])], ["pid"]),
    ([op("remove", nodes=["map"])], ["map"]),
    ([op("remove", edges=[edge("cam.left -> gate.in")])], ["cam>gate"]),
    ([op("remove", edges=[edge("gate.out -> pid.x")])], []),
    ([op("remove", boxes=["act"])], ["motor", "pid", "cmd"]),
    ([op("remove", groups=["loop"])], ["loop"]),
    ([op("move_to_box", nodes=["gate"], box="io")], []),
    ([op("move_to_box", nodes=["gate"], box="act")], []),
    ([op("move_to_box", nodes=["motor"], box="sense")], []),
    ([op("move_to_box", nodes=["pid"], box="io")], []),
    ([op("move_to_box", nodes=["cam"], box="io")], []),
    ([op("move_to_box", nodes=["cam", "gate", "map"], box="act")], ["loop"]),
    ([op("rename", **{"from": "gate", "to": "gate2"})], []),
    ([op("rename", **{"from": "motor", "to": "motor2"})], []),
    ([op("rename", **{"from": "map", "to": "grid"})], []),
    ([op("replace_block", block="gate", kind="driver", type="X")], []),
    ([op("connect", **edge("cam.left -> motor.x"))], []),
    ([op("set_edge_qos", **edge("cam.left -> gate.in"), reliability="reliable", depth=8)], []),
    ([op("set_edge_qos", **edge("gate.out -> pid.x"), reliability="reliable", depth=None)], []),
    ([op("set_edge_qos", **edge("cam.right -> gate.d"), reliability=None, depth=4)], []),
    (
        [
            op("set_edge_qos", **edge("cam.right -> gate.d"), reliability="best_effort", depth=4),
            op("set_edge_qos", **edge("cam.right -> gate.d"), reliability=None, depth=None),
        ],
        [],
    ),
    ([op("set_tap", kind="output", ref="gate.out", switch="publish", on=True)], []),
    ([op("set_tap", kind="output", ref="gate.out", switch="record", on=False)], ["tap"]),
    ([op("set_on_error", block="gate", value="restart", backoff="1s")], []),
    ([op("set_on_error", block="cam", value="report")], []),
    ([op("set_targets", block="cam", targets=["real"])], []),
    ([op("set_targets", block="wheels", targets=None)], []),
    ([op("add_resource", box="act", name="r", type="x/Y")], []),
    ([op("set_resource", resource="map", key="type", value="x/Z")], []),
    ([op("add_group", name="g2", blocks=["motor"], period="1ms")], []),
    ([op("set_group_blocks", group="loop", blocks=["gate"])], []),
    ([op("set_group", group="loop", key="period", value="4ms")], []),
    ([op("set_box", box="sense", key="workers", value="3")], []),
    ([op("set_box", box="sense", key="workers", value=None)], ["sense"]),
    ([op("set_sim", key="step_timeout", value="1s")], []),
    ([op("set_ros", block="goal", map="topics", key="goal", value="/g")], []),
    ([op("set_topic_options", block="scans", port="back", stamp="receive", depth=2)], []),
    ([op("set_topic_options", block="scans", port="front", stamp="header", depth=2)], []),
    ([op("set_topic_options", block="scans", port="front", durability="transient_local")], []),
    ([op("set_topic_options", block="scans", port="front", stamp=None)], ["stamp"]),
    ([op("set_topic_options", block="scans", port="front", depth=None)], ["depth"]),
    (
        [op("set_topic_options", block="scans", port="front", reliability=None, depth=None, durability=None)],
        ["qos", "reliability", "depth"],
    ),
    ([op("set_topic_options", block="tf", port="base", static=None)], ["static"]),
    ([op("set_service_option", block="reset", key="timeout", value="1s")], []),
    ([op("set_service_option", block="reset", key="max_inflight", value=None)], ["inflight"]),
    ([op("add_robot", name="rover", kind="rover", path="../rover")], []),
    ([op("replace_robot", kind="crawler", path="../crawler")], []),
    ([op("set_instance", instance="r1")], []),
    ([op("bind_sim", block="wheels", port="speeds", resource=None)], []),
    ([op("map_hardware", block="pid", field="max_speed", entry="max_motor")], []),
    ([op("add_sim_block", box="sense", name="truth", port="pose", resource="truth/base_link")], []),
    ([op("set_sim_time", on=True)], []),
    ([op("set_sim_time", on=True), op("set_sim_time", on=False)], []),
    ([op("set_queue", block="pid", port="x", depth=4, policy="drop_newest")], []),
    ([op("set_queue", block="gate", port="e", depth=4)], []),
    ([op("set_queue", block="gate", port="in", depth=2)], []),
    ([op("set_queue", block="gate", port="in", depth=4, policy="drop_newest")], []),
    ([op("set_queue", block="gate", port="d", depth=2, policy="drop_oldest")], []),
    ([op("set_queue", block="gate", port="d", depth=8, policy=None)], ["queued-d"]),
    ([op("set_queue", block="gate", port="d", depth=None)], ["queued-d"]),
    (
        [op("set_queue", block="gate", port="d", depth=None), op("set_queue", block="gate", port="in", depth=None)],
        ["queue", "queued-d", "queued-in"],
    ),
    ([op("set_files", block="cam", files=["a.mcap"])], []),
    ([op("add_probe", probe="chain", entries=["pid"])], []),
    ([op("drop_probe", probe="chain", entry="cam")], []),
    ([op("drop_probe", probe="chain")], ["chain"]),
    ([op("rename_probe", **{"from": "chain", "to": "all"})], []),
    ([op("add_port", side="inputs", name="goal2", end="pid.goal")], []),
    ([op("connect", **edge("port://cmd -> pid.x"))], []),
    ([op("remove", nodes=["port://cmd"])], ["cmd"]),
]


def without_comments(text):
    text = re.sub(r"(?m)^ *#@.*\n", "", text)
    return re.sub(r" *#@.*", "", text)


def owners(tag):
    return [tag[2:], *(n.split(".")[0] for n in re.split("[,>]", tag[2:]))]


TALL = tall(LINES)
for text in (LINES, FLOW, TALL):
    check(yaml.safe_load(text) == yaml.safe_load(without_comments(text)), "the files mean the same without comments")
check(yaml.safe_load(TALL) == yaml.safe_load(LINES) and TALL.count(">-   #@") > 10, TALL)
for ops, takes_out in COMMENT_CASES:
    worked = 0
    for text in (LINES, FLOW, TALL):
        for eol in ("\n", "\r\n"):
            what = f"comments: {json.dumps(ops)}"
            got, bare = edited(text.replace("\n", eol), ops), edited(without_comments(text), ops)
            check(("error" in got) == ("error" in bare), f"{what}: works or fails as without comments: {got} {bare}")
            if "error" in got or "error" in bare:
                continue
            worked += 1
            now = got["text"]
            check(now.count("\n") == now.count(eol), f"{what}: lines end as the file's do")
            now = now.replace("\r\n", "\n")
            check(yaml.safe_load(now) == yaml.safe_load(bare["text"]), f"{what}: means what it means without\n{now}")
            lost = Counter(re.findall(r"#@\S+", text)) - Counter(re.findall(r"#@\S+", now))
            for tag in lost:
                check(
                    any(o in takes_out for o in owners(tag)),
                    f"{what}: {tag} is gone, and nothing that owns it was taken out\n{now}",
                )
    check(worked > 0, f"comments: {json.dumps(ops)}: it worked on neither file: {edited(LINES, ops)}")
commented = {o["op"] for ops, _ in COMMENT_CASES for o in ops}
check(commented == KINDS.keys(), f"no comment case for {sorted(KINDS.keys() - commented)}")


# ---- The command ----

PLAIN = "version: 1\nboxes:\n  main:\n    blocks:\n      a: { algorithm: x }\n      b: { algorithm: y }\nedges: []\n"
file = write(here / "g.graph.yaml", PLAIN)
CONNECT = {"op": "connect", "from": "a.o", "to": "b.i"}

# Several operations: each on what the one before left, or nothing of them
r = run(
    "edit", file, "--ops", "-", stdin=json.dumps([op("rename", **{"from": "a", "to": "c"}), op("remove", nodes=["c"])])
)
check(r.returncode == 0 and r.stdout.decode() == f"{file}: changed\n", f"--ops -: {r}")
check(yaml.safe_load(read(file))["boxes"]["main"]["blocks"] == {"b": {"algorithm": "y"}}, read(file))
write(file, PLAIN)
ops = write(here / "ops.json", json.dumps([CONNECT, op("rename", **{"from": "nope", "to": "c"})]))
r = run("edit", file, "--ops", ops)
check(
    r.returncode == 1 and "operation 2 of 2: " in r.stderr.decode() and "'nope'" in r.stderr.decode(),
    f"the second refused: {r}",
)
check(read(file) == PLAIN, "the first of two is not written when the second is refused")
write(ops, json.dumps([CONNECT]))
before = file.stat().st_ino, file.stat().st_mode
r = run("edit", file, "--ops", ops)
check(r.returncode == 0 and "a.o -> b.i" in read(file), f"--ops <file>: {r}")
check(file.stat().st_mode == before[1], "the file keeps its mode")
when = file.stat().st_mtime_ns
r = run("edit", file, "set_targets", "block=a", "targets=")
check(r.returncode == 0 and "nothing to change" in r.stdout.decode(), f"nothing to change: {r}")
check(file.stat().st_mtime_ns == when, "a file with nothing to change is not written")

# --json reads and writes no file
r = run("edit", "not/there.graph.yaml", "--json", stdin=json.dumps({"text": PLAIN, "ops": [CONNECT]}))
check(json.loads(r.stdout)["text"] == PLAIN.replace("edges: []", "edges:\n  - a.o -> b.i"), f"--json: {r}")
check(edited(PLAIN, []) == {"text": PLAIN}, "no operations: the text as it is")

# A byte order mark and an empty file
check(edited("\ufeff" + PLAIN, [CONNECT])["text"].startswith("\ufeffversion: 1\n"), "the byte order mark stays")
check(
    yaml.safe_load(edited("", [op("add_box", name="m")])["text"]) == {"boxes": {"m": {"blocks": {}}}}, "an empty file"
)
# Not only ASCII, before the place that changes and at it
wide = PLAIN.replace("version: 1", "version: 1   # 註解 — é 🚗").replace("a: {", "a: { description: 輪子,")
check(
    edited(wide, [op("rename", **{"from": "b", "to": "c"})])["text"] == wide.replace("      b:", "      c:"),
    "places are found behind characters of several bytes",
)

for args, says in [
    ([], "the graph file"),
    (["edit"], "the graph file"),
    (["edit", file], "one operation"),
    (["edit", file, "connect", "from=a.o", "to=b.i", "--ops", ops], "one operation"),
    (["edit", file, "--json", "connect"], "stdin"),
    (["edit", file, "--nope"], "--nope"),
    (["edit", file, "--ops"], "--ops"),
    (["nope"], "nope"),
    (["operations", "x"], "x"),
    (["new"], "the graph file"),
    (["new", "a.yaml"], ".graph.yaml"),
    (["new", here / "n.graph.yaml", "more"], "more"),
    (["extract", file], "--blocks"),
    (["extract", file, "--blocks", "a"], "--name"),
]:
    r = run(*args)
    check(r.returncode == 2 and (args == [] or says in r.stderr.decode()), f"{args}: a usage error about {says}: {r}")
for args, says in [
    (["edit", file, "fly"], "fw graph operations"),
    (["edit", file, "connect", "from=a.o"], "'to'"),
    (["edit", file, "connect", "from=a.o", "to=b.i", "via=c"], "'via=c'"),
    (["edit", file, "connect", "a.o"], "a.o"),
    (["edit", file, "set_queue", "block=b", "port=i", "depth=many"], "whole number"),
    (["edit", file, "set_sim_time", "on=maybe"], "on"),
    (["edit", file, "remove", "edges=a.o"], "a.o"),
    (["edit", here / "no.graph.yaml", "add_box", "name=x"], "cannot read"),
    (["edit", file, "--ops", here / "no.json"], "cannot read"),
    (["edit", file, "--ops", file], "not JSON"),
]:
    was = read(file)
    r = run(*args)
    check(r.returncode == 1 and says in r.stderr.decode(), f"{args}: an error about {says}: {r}")
    check(read(file) == was, f"{args}: the file is as it was")
for stdin, says in [
    ("", "stdin"),
    ("{", "stdin"),
    (json.dumps({"ops": []}), "stdin"),
    (json.dumps({"text": PLAIN, "ops": {}}), "op"),
    (json.dumps({"text": PLAIN, "ops": [{"op": "fly"}]}), "fly"),
    (json.dumps({"text": PLAIN, "ops": [{}]}), "op"),
    (json.dumps({"text": PLAIN, "ops": [{**CONNECT, "to": 3}]}), "to"),
    (json.dumps({"text": PLAIN, "ops": [{**CONNECT, "via": "c"}]}), "via"),
    (json.dumps({"text": PLAIN, "ops": [op("set_queue", block="b", port="i", depth="NaN")]}), "whole number"),
    (json.dumps({"text": "a: [", "ops": [CONNECT]}), "not valid YAML"),
    (json.dumps({"text": "- a\n", "ops": [CONNECT]}), "map"),
]:
    r = run("edit", "a.graph.yaml", "--json", stdin=stdin)
    check(r.returncode == 0 and says in json.loads(r.stdout).get("error", ""), f"--json {stdin}: {says}: {r}")

# new
made = here / "graphs" / "made.graph.yaml"
made.parent.mkdir()
r = run("new", made, "--ros-distro", "jazzy")
check(
    r.returncode == 0
    and yaml.safe_load(read(made))
    == {
        "version": 1,
        "ros_distro": "jazzy",
        "boxes": {"main": {"blocks": {}}},
        "edges": [],
    },
    f"new: {r}",
)
r = run("new", made, "--ros-distro", "jazzy")
check(r.returncode == 1 and "is there already" in r.stderr.decode(), f"new over a file: {r}")
env = {k: v for k, v in os.environ.items() if k != "ROS_DISTRO"}
r = run("new", here / "graphs" / "d.graph.yaml", env={**env, "ROS_DISTRO": "humble"})
check(r.returncode == 0 and "ros_distro: humble\n" in read(here / "graphs" / "d.graph.yaml"), f"new, $ROS_DISTRO: {r}")
r = run("new", here / "graphs" / "e.graph.yaml", env=env)
check(r.returncode == 2 and "--ros-distro" in r.stderr.decode(), f"new, no distribution: {r}")

# extract: which ports are resources, calls and serves comes from the packages
prefix = here / "install"
r = subprocess.run(
    ["cmake", "--install", build_dir, "--component", "fw_sample_ros", "--prefix", prefix],
    capture_output=True,
    text=True,
)
check(r.returncode == 0, f"install: {r.stderr}")
env = {**os.environ, "AMENT_PREFIX_PATH": f"{prefix}:{os.environ.get('AMENT_PREFIX_PATH', '')}"}
project = here / "project"
(project / "graphs").mkdir(parents=True)
(project / "package.xml").write_text("<package><name>p</name></package>")
TAKEN = """version: 1
ros_distro: humble
boxes:
  main:
    blocks:
      pin: { ros: pose_in, topics: { pose: /in } }
      # marks where it is
      mark: { algorithm: pose_mark }
    resources:
      spot: { type: sample/Pose2 }
edges:
  - pin.pose -> mark.pose
  - spot -> mark.spot
"""
graph = write(project / "graphs" / "g.graph.yaml", TAKEN)
r = run("extract", graph, "--blocks", "mark", "--name", "marker", "--description", "Marks", env=env)
inner = project / "graphs" / "subgraphs" / "marker.subgraph.yaml"
check(r.returncode == 0 and inner.exists(), f"extract: {r}")
if inner.exists():
    got = yaml.safe_load(read(inner))
    check(got["blocks"] == {"mark": {"algorithm": "pose_mark"}} and got["description"] == "Marks", read(inner))
    check("# marks where it is" in read(inner), read(inner))
    check(
        got["ports"] == {"inputs": {"pose": {"to": "mark.pose"}}, "resources": {"spot": {"to": "mark.spot"}}},
        read(inner),
    )
    got = yaml.safe_load(read(graph))
    check(got["boxes"]["main"]["blocks"]["marker"] == {"subgraph": "subgraphs/marker.subgraph.yaml"}, read(graph))
    check(sorted(got["edges"]) == ["pin.pose -> marker.pose", "spot -> marker.spot"], read(graph))
was = read(graph)
r = run("extract", graph, "--blocks", "pin", "--name", "marker", env=env)
check(r.returncode == 1 and "is there already" in r.stderr.decode() and read(graph) == was, f"extract over a file: {r}")
r = run("extract", graph, "--blocks", "pin", "--name", "pins", env=env)
check(r.returncode == 1 and "ROS boundary" in r.stderr.decode() and read(graph) == was, f"extract a boundary: {r}")
check(not (inner.parent / "pins.subgraph.yaml").exists(), "nothing is written when it is refused")
# One level down, out of the sub-graph it is in, whose own ports name it: refused until they do not
r = run("extract", inner, "--blocks", "mark", "--name", "deep", env=env)
check(r.returncode == 1 and "port 'pose'" in r.stderr.decode(), f"extract what a port names: {r}")
free = write(inner.parent / "free.subgraph.yaml", "version: 1\nblocks:\n  mark: { algorithm: pose_mark }\n")
r = run("extract", free, "--blocks", "mark", "--name", "deep", env=env)
check(r.returncode == 0, f"extract in a sub-graph: {r}")
check(yaml.safe_load(read(free))["blocks"] == {"deep": {"subgraph": "subgraphs/deep.subgraph.yaml"}}, read(free))

# operations: each with what it takes
shown = run("operations").stdout.decode()
for name, o in OPERATIONS.items():
    check(name in shown and o["about"] in shown, f"fw graph operations shows {name}")
    for p in o["parameters"]:
        check(p["name"] in shown, f"fw graph operations shows {name} {p['name']}")

# The editor's own list is compared with this file (editor/test/unit_graph_operations.ts), as its tests have no fw
LIST = pathlib.Path(source, "tests", "fixtures", "graph_operations.json")
if update:
    LIST.write_text(json.dumps(list(OPERATIONS.values()), indent=1) + "\n")
check(json.loads(LIST.read_text()) == list(OPERATIONS.values()), f"{LIST.name} is not what fw says: --update writes it")

finish()
