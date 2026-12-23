"""A graph in a running simulated world (sim-protocol.md), in stages that follow what the world has built: for the first
runs on real Isaac Sim, where the world is started by hand (the fw_sim extension). Not part of ctest.

  s1  the world, its robot and its /clock: nothing bound; a PERIOD on the world's time
  s2  + the sensors: imu, joints (a block only in the world) and the ground truth of base_link
  s3  + the actuator: a wave of wheel speeds written to wheels through the device WheelJs, read back from joints
  s5  the closed loop, on its own: GoAhead drives the rover 1 m ahead from the ground truth, by the wheels (WheelJs);
      the truth must end within 0.1 m of the goal and stay still there. The rover must start at rest.
  s6  reset (realtime): s5's loop; while the rover drives the world is told to reset. The box stops (its stop value
      of 0 reaches the wheels before the next epoch's commands) and starts again, and the loop drives the rover 1 m
      from where the world put it.
  s7  lockstep: s5's loop under sim: mode: lockstep, two epochs (a reset between). Every truth step gets exactly one
      command, the one GoAhead computes from that step's truth (computed here too); the stop value at the reset
      arrives in the first epoch (rule 9); the two epochs are compared, the world's truth and fw's commands.
      The world must run in lockstep.

s6 and s7 tell the world to reset: --mock by the mock's stdin, else on the world's control channel --world-ctl
(host:port, default 127.0.0.1:47812, the fw_sim test world's): {"id": 1, "cmd": "reset"}, answered by its id.

Each stage: fw check --target sim, fw sim world (the world as the box will find it), then the box, and what reaches
the outputs. --mock starts tools/fw_sim_mock.py with the rover instead of looking for a world already running.

usage: check_fw_isaac.py --stage s1|s2|s3|s5|s6|s7 --fw <fw> --fw-container <fw_container> --prefix <fw_sample_ros install>
                         --robot <robot.yaml> --source <fw source dir> [--instance r1] [--seconds 10] [--mock]
"""

import argparse
import contextlib
import json
import math
import os
import pathlib
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time

GRAPHS = {
    "s1": """
      wave:      { algorithm: JsWave }
      wave_seen: { ros: js_out, topics: { js: /fw_isaac/wave } }
""",
    "s2": """
      imu:        { driver: imu_serial, sim: { imu: imu } }
      imu_seen:   { ros: imu_out, topics: { imu: /fw_isaac/imu } }
      joints:     { sim: { js: joints }, targets: [sim] }
      js_seen:    { ros: js_out, topics: { js: /fw_isaac/joints } }
      truth:      { sim: { pose: truth/base_link }, targets: [sim] }
      truth_seen: { ros: odom_out, topics: { odom: /fw_isaac/truth } }
""",
    "s3": """
      act:        { algorithm: JsCmd }
      wheels:     { device: WheelJs, sim: { speeds: joints, cmd: wheels } }
      speeds:     { ros: js_out, topics: { js: /fw_isaac/speeds } }
""",
    "s5": """
      truth:      { sim: { pose: truth/base_link }, targets: [sim] }
      truth_seen: { ros: odom_out, topics: { odom: /fw_isaac/truth } }
      go:         { algorithm: GoAhead }
      wheels:     { device: WheelJs, sim: { speeds: joints, cmd: wheels } }
      speeds:     { ros: js_out, topics: { js: /fw_isaac/speeds } }
""",
}
EDGES = {
    "s1": ["wave.out -> wave_seen.js"],
    "s2": ["imu.imu -> imu_seen.imu", "joints.js -> js_seen.js", "truth.pose -> truth_seen.odom"],
    "s3": ["wave.out -> act.cmd", "act.out -> wheels.cmd", "wheels.speeds -> speeds.js"],
    "s5": [
        "truth.pose -> truth_seen.odom",
        "truth.pose -> go.pose",
        "go.out -> wheels.cmd",
        "wheels.speeds -> speeds.js",
        "robot://rover/hardware -> go.hw",
    ],  # its wheel radius and track: the rover's
}
# What reaches each output, at least so often per second of the world's time (JsWave: 50/s; the rover's imu 200/s)
EXPECT = {
    "s1": {"/fw_isaac/wave": 25},
    "s2": {"/fw_isaac/imu": 50, "/fw_isaac/joints": 10, "/fw_isaac/truth": 10},
    "s3": {"/fw_isaac/speeds": 25},
    "s5": {"/fw_isaac/truth": 10, "/fw_isaac/speeds": 25},
}
GRAPHS["s6"] = GRAPHS["s7"] = GRAPHS["s5"]
EDGES["s6"] = EDGES["s7"] = EDGES["s5"]
EXPECT["s6"] = EXPECT["s7"] = EXPECT["s5"]
GOAL, NEAR, SIM_SECONDS = 1.0, 0.1, 12.0  # s5-s7: how far ahead, how near it must end, how long in the world's time
RESET_AT = 1.5  # s6: the world's time in the first epoch when it is told to reset, the rover on its way

a = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
a.add_argument("--stage", choices=["s1", "s2", "s3", "s5", "s6", "s7"], required=True)
a.add_argument("--world-ctl", default="127.0.0.1:47812", help="s6, s7: where the world takes its reset (host:port)")
a.add_argument("--fw", required=True)
a.add_argument("--fw-container", required=True)
a.add_argument("--prefix", required=True, help="where the fw_sample_ros component is installed")
a.add_argument("--robot", required=True, help="the robot.yaml the world built its robot from")
a.add_argument("--source", required=True, help="fw's source folder (for --mock)")
a.add_argument("--instance", help="the world's name for the robot, when it has several")
a.add_argument(
    "--seconds",
    type=float,
    default=10,
    help=f"how long the box runs (wall seconds; s5: at most, it runs {12.0:g} s of the world's time)",
)
a.add_argument("--mock", action="store_true", help="start the mock world instead of using a running one")
a.add_argument(
    "--reset-unseen",
    action="store_true",
    help="s7 with --mock: the reset reaches the box before the last step's truth, which then has no answer",
)
args = a.parse_args()

# s1-s3 each keep the stages before them; s5 is a graph of its own (its controller is the wheels' only writer)
LOOP = args.stage in ("s5", "s6", "s7")  # the closed loop: a graph of its own
EPOCHS = 2 if args.stage in ("s6", "s7") else 1
stages = [args.stage] if LOOP else ["s1", "s2", "s3"][: ["s1", "s2", "s3"].index(args.stage) + 1]
if LOOP and args.seconds == 10:
    args.seconds = 120 * EPOCHS
failures = []


def check(cond, what):
    print(("ok:   " if cond else "FAIL: ") + what, flush=True)
    if not cond:
        failures.append(what)


def yaw_of(m):
    q = m.pose.pose.orientation
    return math.atan2(2 * (q.w * q.z + q.x * q.y), 1 - 2 * (q.y * q.y + q.z * q.z))


def stamp(m):
    s = m.header.stamp if hasattr(m, "header") else None
    return s.sec + s.nanosec * 1e-9 if s else 0.0


def arrive(truth, tag):
    """The rover ends GOAL ahead of where it started, along its start heading, and stays there"""
    p0, yaw0 = truth[0].pose.pose.position, yaw_of(truth[0])

    def along(m):
        return (m.pose.pose.position.x - p0.x) * math.cos(yaw0) + (m.pose.pose.position.y - p0.y) * math.sin(yaw0)

    t_end = stamp(truth[-1])
    last = [m for m in truth if stamp(m) >= t_end - 1.0]  # the last second of the world's time
    reached = next((stamp(m) - stamp(truth[0]) for m in truth if abs(along(m) - GOAL) <= NEAR), None)
    check(
        abs(along(truth[-1]) - GOAL) <= NEAR,
        "{}: the rover ends {:.3f} m ahead (goal {:.1f} m, within {:.1f} m); {}".format(
            tag,
            along(truth[-1]),
            GOAL,
            NEAR,
            f"first within it after {reached:.1f} s of the world's time" if reached is not None else "never within it",
        ),
    )
    moved = max(along(m) for m in last) - min(along(m) for m in last)
    speed = max(abs(m.twist.twist.linear.x) for m in last)
    check(
        moved < 0.01,
        f"{tag}: it stays there: in the last second it moved {moved:.4f} m (the truth's twist says at most {speed:.3f} m/s)",
    )


def go_ahead(truth):
    """GoAhead (tests/sample_ros_pkg/devices/sim_rover.cpp) over one epoch's truth: the wheel speeds per step"""
    kGoal, kRadius, kTrack, kGain, kYawGain, kMax, kNear, kOff = 1.0, 0.06, 0.34, 1.0, 2.0, 0.3, 0.02, 0.08
    out, holding = [], False
    p0, yaw0 = truth[0].pose.pose.position, yaw_of(truth[0])
    for m in truth:
        p = m.pose.pose.position
        togo = kGoal - ((p.x - p0.x) * math.cos(yaw0) + (p.y - p0.y) * math.sin(yaw0))
        holding = abs(togo) <= kOff if holding else abs(togo) < kNear
        v = 0.0 if holding else max(-kMax, min(kMax, kGain * togo))
        w = 0.0 if v == 0.0 else kYawGain * math.remainder(yaw0 - yaw_of(m), 2 * math.pi)
        left, right = (v - w * kTrack / 2) / kRadius, (v + w * kTrack / 2) / kRadius
        out.append([left, right, left, right])
    return out


def epoch_parts(cmds):
    """The commands per epoch, by their stamps (the truth each answers; a stop has 0): an epoch starts where they go
    back by more than a second. Not at any step back: the stop value at the reset is stamped with the box's clock
    (SAFE_STOP at deactivate), which in lockstep can be a step behind the truth the last command answered: the
    world publishes a step's truth before its /clock"""
    split, cur = [], None
    for m in cmds:
        if stamp(m) == 0:
            continue
        if cur is None or stamp(m) < stamp(cur[-1]) - 1.0:
            cur = []
            split.append(cur)
        cur.append(m)
    return split


def lockstep_pairs(eps, cmds):
    """s7: each step's truth got exactly one command, GoAhead's answer to it; and the two epochs alike"""
    parts = epoch_parts(cmds)
    split = [[m for m in part if m.header.frame_id != "stop"] for part in parts]  # the answers to the truth
    check(len(split) >= 2, f"s7: commands in {len(split)} epoch(s)")
    if len(split) != len(eps):  # where the commands' stamps went back, as they arrived (stamp: speeds)
        k, cuts = 0, []
        for part in parts[:-1]:
            k = next(j for j in range(k, len(cmds)) if cmds[j] is part[-1]) + 1
            cuts.append(k)
        print(
            f"s7: {len(split)} parts of the commands for {len(eps)} epochs: {[f'{len(p)} ({stamp(p[0]):.3f}..{stamp(p[-1]):.3f})' for p in parts]}; about each cut: {[[f'{stamp(m):.3f}: {[round(v, 3) for v in m.velocity][:2]}' for m in cmds[max(0, c - 3) : c + 3]] for c in cuts]}",
            flush=True,
        )
    for i, (truth, mine) in enumerate(zip(eps, split)):
        by = {}
        for m in mine:
            by.setdefault(round(stamp(m), 6), []).append(m)
        steps = [round(stamp(m), 6) for m in truth]
        # An epoch's last step may have no answer: the box stops there, and what reaches it after it stopped is dropped
        # (docs/plans/issues/2026-12-23-isaac-s7-last-step-unanswered.md)
        missing = [t for t in steps[:-1] if t not in by]
        twice = [t for t, v in by.items() if len(v) > 1]
        check(
            not missing and not twice,
            f"s7: epoch {i}: one command per truth step ({len(steps)} steps; {len(missing)} without one, {missing[:3]}; {len(twice)} with several, {twice[:3]})",
        )
        if i == 0:
            if args.reset_unseen:
                check(steps[-1] not in by, f"s7: the last step before the reset ({steps[-1]:.3f}) has no answer")
            # One, of 0, after every answer; stamped with the last step or the one before it: the box's clock (epoch_parts)
            stops = [k for k, m in enumerate(parts[0]) if m.header.frame_id == "stop"]
            at_end = parts[0][-1]
            check(
                stops == [len(parts[0]) - 1] and not any(at_end.velocity) and round(stamp(at_end), 6) in steps[-2:],
                f"s7: the stop value at the reset arrives in the first epoch, once, at its end (rule 9) ({len(stops)}; the last command is of {stamp(at_end):.3f})",
            )
        want = go_ahead(truth)
        off = [
            (t, list(by[t][0].velocity), w)
            for t, w in zip(steps, want)
            if t in by and max(abs(a - b) for a, b in zip(by[t][0].velocity, w)) > 1e-6
        ]
        check(
            not off,
            f"s7: epoch {i}: every command is GoAhead's answer to that step's truth ({len(off)} differ; first {off[:1]})",
        )
    if len(eps) >= 2:
        n = min(len(eps[0]), len(eps[1]))

        def pose(m):
            return (stamp(m), m.pose.pose.position.x, m.pose.pose.position.y, m.pose.pose.orientation.z)

        same_world = [pose(m) for m in eps[0][:n]] == [pose(m) for m in eps[1][:n]]
        first = next((k for k in range(n) if pose(eps[0][k]) != pose(eps[1][k])), None)
        check(
            same_world,
            f"s7: the world's truth is the same in both epochs, step for step ({n} steps; {'all alike' if first is None else f'first differs at step {first}: {pose(eps[0][first])} vs {pose(eps[1][first])}'})",
        )
        if len(split) >= 2:
            a = [(round(stamp(m), 6), list(m.velocity)) for m in split[0]]
            b = [(round(stamp(m), 6), list(m.velocity)) for m in split[1]]
            k = min(len(a), len(b))
            check(a[:k] == b[:k], f"s7: fw's commands are the same in both epochs ({k} compared)")


scratch = tempfile.mkdtemp(prefix="fw-isaac-")
project = os.path.join(scratch, "project")
os.makedirs(os.path.join(project, "graphs"))
pathlib.Path(project, "package.xml").write_text("<package/>")
graph = os.path.join(project, "graphs", "isaac.graph.yaml")
blocks = "".join(GRAPHS[s] for s in stages)  # each stage keeps the ones before it
edges = [e for s in stages for e in EDGES[s]]
instance = (f", instance: {args.instance}") if args.instance else ""
# The graph runs in the world: s1 binds nothing to it, so sim: says so, as the editor leaves it (sim.md); without it
# the graph has no sim target (85fe765) and fw check --target sim refused s1
mode = "sim: { mode: lockstep }\n" if args.stage == "s7" else "sim: {}\n" if args.stage == "s1" else ""
# The robot is "rover" in the graph, as the edges name it (robot://rover/hardware); its kind is
# its robot.yaml's name
robot_yaml = os.path.abspath(args.robot)
if os.path.isdir(robot_yaml):
    robot_yaml = os.path.join(robot_yaml, "robot.yaml")
kind = re.search(r"^name:\s*([a-z0-9_]+)", pathlib.Path(robot_yaml).read_text(), re.M)
pathlib.Path(graph).write_text(
    "version: 1\nros_distro: humble\nrobots:\n  rover: {{ kind: {}, path: {}{} }}\n{}boxes:\n  ctl:\n    blocks:{}\nedges:\n{}\n".format(
        kind.group(1) if kind else "rover", robot_yaml, instance, mode, blocks, "\n".join("  - " + e for e in edges)
    )
)
print(f"the graph ({graph}):\n{pathlib.Path(graph).read_text()}", flush=True)

env = dict(os.environ)
env["AMENT_PREFIX_PATH"] = args.prefix + ":" + env.get("AMENT_PREFIX_PATH", "")
env["PATH"] = os.path.dirname(os.path.abspath(args.fw_container)) + ":" + env["PATH"]
env.setdefault("XDG_RUNTIME_DIR", os.path.join(scratch, "run"))
os.makedirs(env["XDG_RUNTIME_DIR"], exist_ok=True)
print(
    "ROS_DOMAIN_ID {}, RMW {}".format(
        env.get("ROS_DOMAIN_ID", "0 (not set)"), env.get("RMW_IMPLEMENTATION", "the default")
    ),
    flush=True,
)

r = subprocess.run([args.fw, "check", graph, "--target", "sim"], capture_output=True, text=True, env=env)
check(r.returncode == 0, "fw check --target sim" + ("" if r.returncode == 0 else ":\n" + r.stderr))

world = None
if args.mock:
    world = subprocess.Popen(
        [
            sys.executable,
            os.path.join(args.source, "tools", "fw_sim_mock.py"),
            "--robot",
            os.path.abspath(args.robot) + ":" + (args.instance or "r1"),
        ]
        + (["--diff-drive", "0.06,0.34"] if LOOP else [])
        + (["--mode", "lockstep"] if args.stage == "s7" else []),
        env=env,
        stdin=subprocess.PIPE,
        stdout=open(os.path.join(scratch, "world.log"), "w"),
        stderr=subprocess.STDOUT,
        text=True,
    )

box = None
try:
    r = subprocess.run([args.fw, "sim", "world", graph, "--timeout", "30"], capture_output=True, text=True, env=env)
    print(r.stdout + r.stderr, flush=True)
    check(r.returncode == 0, "fw sim world: the graph may run in the world, and the world serves every topic it binds")
    if r.returncode != 0:
        raise SystemExit

    import rclpy
    from nav_msgs.msg import Odometry
    from rclpy.qos import QoSProfile, ReliabilityPolicy
    from sensor_msgs.msg import Imu, JointState

    rclpy.init()
    node = rclpy.create_node("fw_isaac_check")
    got = {t: [] for s in stages for t in EXPECT[s]}
    types = {"/fw_isaac/imu": Imu, "/fw_isaac/truth": Odometry}
    for t in got:
        node.create_subscription(
            types.get(t, JointState), t, lambda m, t=t: got[t].append((time.monotonic(), m)), QoSProfile(depth=1000)
        )

    log = os.path.join(scratch, "ctl.log")
    box = subprocess.Popen(
        [args.fw_container, "--graph", graph, "--box", "ctl", "--autostart", "--target", "sim"],
        env=env,
        stdout=open(log, "w"),
        stderr=subprocess.STDOUT,
        text=True,
    )
    end = time.monotonic() + args.seconds
    ns = args.instance or "r1"
    epochs = [[]]  # the world's truth per epoch (its time starts over at a reset)
    cmds = []  # what the wheels were told, in order
    # s7: the world takes lockstep from the box's hello (sim-protocol.md, hello) and starts a new epoch from step 0;
    # its truth from before, in realtime, is not the run's
    lockstep_seen, started = [False], [args.stage != "s7"]
    if args.stage == "s7":
        from rclpy.qos import DurabilityPolicy
        from std_msgs.msg import String

        def on_world(m):
            with contextlib.suppress(ValueError):
                lockstep_seen[0] = lockstep_seen[0] or json.loads(m.data).get("mode") == "lockstep"

        node.create_subscription(
            String,
            "/fw_sim/world",
            on_world,
            QoSProfile(depth=1, reliability=ReliabilityPolicy.RELIABLE, durability=DurabilityPolicy.TRANSIENT_LOCAL),
        )
    if LOOP:

        def on_truth(m):
            if not started[0]:
                if not (lockstep_seen[0] and stamp(m) < 0.01):  # from the new epoch's first steps on
                    return
                started[0] = True
            if epochs[-1] and stamp(m) < stamp(epochs[-1][-1]):
                epochs.append([])
            epochs[-1].append(m)

        deep = QoSProfile(depth=10000, reliability=ReliabilityPolicy.RELIABLE)
        truth_topic = f"/{ns}/truth/base_link"
        node.create_subscription(Odometry, truth_topic, on_truth, deep)
        node.create_subscription(JointState, f"/{ns}/wheels/cmd", lambda m: cmds.append(m), deep)

    def sim_seconds():
        t = epochs[-1]
        return stamp(t[-1]) - stamp(t[0]) if len(t) > 1 else 0.0

    def reset_world():
        if world:
            world.stdin.write(f"late {truth_topic} 0.3\nreset unseen\n" if args.reset_unseen else "reset\n")
            world.stdin.flush()
            return "the mock: reset"
        import json
        import socket

        host, port = args.world_ctl.rsplit(":", 1)
        try:  # the world's control channel: one JSON request per line, answered by its id (fw_sim tests/world_ctl.py)
            with socket.create_connection((host, int(port)), timeout=60) as c:
                c.sendall((json.dumps({"id": 1, "cmd": "reset"}) + "\n").encode())
                for line in c.makefile():
                    r = json.loads(line)
                    if r.get("id") == 1:
                        return ("" if r.get("ok") else "FAILED: ") + json.dumps(r)
                return "FAILED: the world closed the channel"
        except (OSError, ValueError) as e:
            return f"FAILED: {e}"

    asked = 0  # resets asked for
    late = args.reset_unseen  # till the new epoch begins
    while time.monotonic() < end and box.poll() is None:
        rclpy.spin_once(node, timeout_sec=0.05)
        if late and len(epochs) > 1:
            late = False
            world.stdin.write(f"late {truth_topic} 0\n")
            world.stdin.flush()
        if (
            LOOP
            and len(epochs) > asked
            and sim_seconds() >= (RESET_AT if args.stage == "s6" and asked == 0 else SIM_SECONDS)
        ):
            if len(epochs) >= EPOCHS:
                break
            said = reset_world()
            asked += 1
            print(f"reset after {sim_seconds():.1f} s of the world's time: {said}", flush=True)
            check(not said.startswith("FAILED"), f"the world takes the reset at {args.world_ctl}: {said}")
            if said.startswith("FAILED"):
                break
    if args.stage == "s7" and epochs and box.poll() is None:
        # Read on until the last epoch's commands are all here but its last step's: in lockstep the world steps only
        # when the box is done, after its command, so they were sent; this node takes one message at a time, the two
        # topics in turn, and a command can still be queued behind the next step's truth
        # (docs/plans/issues/2026-12-21-isaac-s7-last-command-unread.md)
        def unread():
            parts = epoch_parts(cmds)  # the last epoch's commands, as lockstep_pairs splits them
            have = {round(stamp(m), 6) for m in (parts[-1] if parts else [])}
            return [t for t in (round(stamp(m), 6) for m in epochs[-1][:-1]) if t not in have]

        until = time.monotonic() + 5
        while unread() and time.monotonic() < until:
            rclpy.spin_once(node, timeout_sec=0.05)

    for t, rate in sorted({k: v for s in stages for k, v in EXPECT[s].items()}.items()):
        msgs = got[t]
        if len(msgs) < 2:
            check(False, f"{t}: {len(msgs)} message(s)")
            continue
        span = stamp(msgs[-1][1]) - stamp(msgs[0][1])  # the world's time, when the message is stamped
        if span <= 0:
            span = msgs[-1][0] - msgs[0][0]
        check(
            len(msgs) / span >= rate,
            f"{t}: {len(msgs)} messages in {span:.1f} s ({len(msgs) / span:.0f}/s, at least {rate}/s)",
        )
    if "s3" in stages:  # the wheels follow the wave (-0.3 .. 0.3, steps of 0.1): the world was written and read back
        seen = {round(m.velocity[0], 3) for _, m in got["/fw_isaac/speeds"] if m.velocity}
        check(
            len(seen & {-0.3, -0.2, -0.1, 0.1, 0.2, 0.3}) >= 4,
            f"the wheels' speeds follow the commands: {sorted(seen)}",
        )
    if LOOP:
        check(
            len(epochs) == EPOCHS,
            f"{len(epochs)} epoch(s) of the world seen ({', '.join(f'{stamp(e[-1]) - stamp(e[0]):.1f} s' for e in epochs if e)})",
        )
        for i, truth in enumerate(epochs[:EPOCHS]):
            if len(truth) > 1 and not (args.stage == "s6" and i == 0):  # s6's first epoch is cut short
                arrive(truth, f"epoch {i}" if EPOCHS > 1 else "s5")
    if args.stage == "s6" and len(epochs) >= 2:
        # The stop value at the reset (SAFE_STOP at deactivate): the last command before the next epoch's is 0, the
        # ones before it drove
        first_next = next(
            (k for k in range(1, len(cmds)) if stamp(cmds[k]) < stamp(cmds[k - 1]) and any(cmds[k].velocity)), None
        )

        def zero(m):
            return bool(m.velocity) and all(v == 0 for v in m.velocity)

        before = cmds[:first_next] if first_next else cmds
        check(
            len(before) >= 2 and zero(before[-1]) and any(not zero(m) for m in before[-50:]),
            f"s6: at the reset, while it drove, the wheels were told 0 before the next epoch's commands (last before: {[round(v, 3) for v in before[-1].velocity] if before else 'none'})",
        )
        k = first_next or len(cmds)
        print(
            "s6: the commands about the reset (stamp: speeds): "
            + ", ".join(
                f"{stamp(m):.3f}: {[round(v, 2) for v in m.velocity][:2]}" for m in cmds[max(0, k - 4) : k + 3]
            ),
            flush=True,
        )
        print(
            f"s6: zero commands: {[round(stamp(m), 3) for m in cmds if m.velocity and not any(m.velocity)][:10]}",
            flush=True,
        )
    if args.stage == "s7" and len(epochs) >= 2:
        lockstep_pairs(epochs[:2], cmds)
    node.destroy_node()
    rclpy.shutdown()
except SystemExit:
    pass
finally:
    if box and box.poll() is None:
        box.send_signal(signal.SIGINT)
        try:
            box.wait(timeout=30)
        except subprocess.TimeoutExpired:
            box.kill()
        check(box.returncode == 0, f"the box stops in order (exit {box.returncode})")
    if world:
        try:
            world.stdin.write("quit\n")
            world.stdin.flush()
            world.wait(timeout=10)
        except Exception:
            world.kill()

print("\n{}: {} (the files are in {})".format(args.stage, f"FAILED: {len(failures)}" if failures else "ok", scratch))
if not failures:
    shutil.rmtree(scratch, ignore_errors=True)
sys.exit(1 if failures else 0)
