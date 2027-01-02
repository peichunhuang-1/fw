"""fw graph: every operation of fw graph edit, in both ways of asking for it (edit_checks.py), and new and extract.

The cases are in fixtures/graph_edits.yaml, and the operations as the editor knows them in
fixtures/graph_operations.json.

usage: check_fw_graph.py <fw> <build dir> <source dir> <scratch dir> [--update]
"""

import os
import subprocess
import sys

import yaml
from checks import check, finish
from edit_checks import EditCheck, op, read, tall, write

fw, build_dir, source, scratch = sys.argv[1:5]
graphs = EditCheck("graph", fw, source, scratch, "--update" in sys.argv[5:])
here, run, edited = graphs.here, graphs.run, graphs.edited


def file_of(case):
    return "a.subgraph.yaml" if case.get("subgraph") else "a.graph.yaml"


graphs.cases(lambda case, text: graphs.asked(["extract", file_of(case)], {"text": text, **case["extract"]}), file_of)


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
  - pid.cmd -> robot://rover/speed   #@pid,rover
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
  map -> gate.counts,
  { from: pid.cmd, to: robot://rover/speed } ]   #@pid,rover
taps: [ { output: gate.out, record: true } ]   #@tap,gate
probes: { chain: [gate.out, cam] }   #@chain
ports: { inputs: { cmd: { to: motor.cmd } },   #@cmd
  outputs: { o: { from: gate.out } } }
"""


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
    ([op("set_edge_link", **edge("cam.left -> gate.in"), link="ros")], []),
    ([op("set_edge_link", **edge("gate.out -> pid.x"), link="shm")], []),
    ([op("set_edge_queue", **edge("cam.left -> gate.in"), depth=8, policy="drop_newest")], []),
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
    (
        [
            op("set_tap", kind="trace", ref="gate", switch="record", on=True),
            op("set_tap_option", kind="trace", ref="gate", key="checkpoint", value="5s"),
        ],
        [],
    ),
    ([op("set_tap", kind="output", ref="gate.out", switch="record", on=False)], ["tap"]),
    ([op("set_on_error", block="gate", value="restart", backoff="1s")], []),
    ([op("set_on_error", block="cam", value="report")], []),
    ([op("set_block", block="gate", key="threads", value="2")], []),
    ([op("set_block", block="cam", key="threads", value="2")], []),
    ([op("set_input", block="gate", port="in", key="max_wait", value="10ms")], []),
    ([op("set_input", block="gate", port="when", key="init", value="false")], []),
    ([op("set_targets", block="cam", targets=["real"])], []),
    ([op("set_targets", block="wheels", targets=None)], []),
    ([op("add_resource", box="act", name="r", type="x/Y")], []),
    ([op("set_resource", resource="map", key="type", value="x/Z")], []),
    ([op("add_group", name="g2", blocks=["motor"], period="1ms")], []),
    ([op("set_group_blocks", group="loop", blocks=["gate"])], []),
    ([op("set_group", group="loop", key="period", value="4ms")], []),
    ([op("set_box", box="sense", key="workers", value="3")], []),
    ([op("set_box", box="sense", key="workers", value=None)], ["sense"]),
    ([op("set_on_crash", box="sense", value="restart", backoff="1s")], []),
    ([op("set_priority", box="sense", realtime=50, cpus=["2"], lock_memory=True)], []),
    (
        [op("set_priority", box="act", nice=5), op("set_priority", box="act", nice=None)],
        [],
    ),
    ([op("rename_group", **{"from": "loop", "to": "fast"})], []),
    ([op("rename_robot", name="mini")], []),
    ([op("rename_port", **{"from": "cmd", "to": "order"})], []),
    ([op("set_description", value="What it does")], []),
    ([op("set_graph", key="cores", value="4")], []),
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
    ([op("set_graph", key="mode", value="job")], []),
    ([op("set_graph", key="mode", value="job"), op("set_graph", key="mode", value="service")], []),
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


TALL = tall(LINES)
check(yaml.safe_load(TALL) == yaml.safe_load(LINES) and TALL.count(">-   #@") > 10, TALL)
graphs.comments((LINES, FLOW, TALL), COMMENT_CASES)
graphs.keys()


# ---- The command ----

PLAIN = "version: 1\nboxes:\n  main:\n    blocks:\n      a: { algorithm: x }\n      b: { algorithm: y }\nedges: []\n"
CONNECT = {"op": "connect", "from": "a.o", "to": "b.i"}
graphs.command(
    PLAIN,
    CONNECT,
    PLAIN.replace("edges: []", "edges:\n  - a.o -> b.i"),
    op("rename", **{"from": "a", "to": "c"}),
    op("rename", **{"from": "c", "to": "d"}),
)
file = write(here / "g.graph.yaml", PLAIN)
when = file.stat().st_mtime_ns
r = run("edit", file, "set_targets", "block=a", "targets=")
check(r.returncode == 0 and "nothing to change" in r.stdout.decode(), f"what is so already: {r}")
check(file.stat().st_mtime_ns == when, "a file with nothing to change is not written")
check(
    yaml.safe_load(edited("", [op("add_box", name="m")])["text"]) == {"boxes": {"m": {"blocks": {}}}}, "an empty file"
)
# Not only ASCII, before the place that changes and at it
wide = PLAIN.replace("version: 1", "version: 1   # 註解 — é 🚗").replace("a: {", "a: { description: 輪子,")
check(
    edited(wide, [op("rename", **{"from": "b", "to": "c"})])["text"] == wide.replace("      b:", "      c:"),
    "places are found behind characters of several bytes",
)
for args in (["extract", file], ["extract", file, "--blocks", "a"]):
    r = run(*args)
    says = "--name" if "--blocks" in args else "--blocks"
    check(r.returncode == 2 and says in r.stderr.decode(), f"{args}: a usage error about {says}: {r}")
for args, says in [
    (["connect", "from=a.o"], "'to'"),
    (["connect", "a.o"], "a.o"),
    (["set_queue", "block=b", "port=i", "depth=many"], "whole number"),
    (["set_sim_time", "on=maybe"], "on"),
    (["set_graph", "key=mode", "value=jobs"], "service or job"),
    (["set_graph", "key=robots", "value=x"], "not 'robots'"),
    (["remove", "edges=a.o"], "a.o"),
]:
    r = run("edit", file, *args)
    check(r.returncode == 1 and says in r.stderr.decode(), f"{args}: an error about {says}: {r}")
    check(read(file) == PLAIN, f"{args}: the file is as it was")
check("whole number" in edited(PLAIN, [op("set_queue", block="b", port="i", depth="NaN")]).get("error", ""), "NaN")

# new
check(
    yaml.safe_load(graphs.new("--ros-distro", "jazzy"))
    == {"version": 1, "ros_distro": "jazzy", "boxes": {"main": {"blocks": {}}}, "edges": []},
    "a new graph",
)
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

graphs.listed()
finish()
