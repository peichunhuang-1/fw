"""The world's side of a reset in lockstep (sim-protocol.md, reset and start), with the mock world tools/fw_sim_mock.py and
two boxes played by this test: reset tells what the world had sent; the world starts the next epoch once both are ready
and what they sent each other and the world has arrived, by their newest ready; a box that does not tell its links (an
older fw) is not waited for; what never arrives holds the start for --reset-timeout and then no step.

usage: check_sim_mock_reset.py <scratch dir> <source dir>
"""

import json
import os
import shutil
import subprocess
import sys
import time

import rclpy
from checks import check, finish
from rclpy.qos import DurabilityPolicy, QoSProfile
from sensor_msgs.msg import JointState
from std_msgs.msg import String

scratch, source = sys.argv[1:3]
shutil.rmtree(scratch, ignore_errors=True)
os.makedirs(scratch)
log = os.path.join(scratch, "world.log")
world = subprocess.Popen(
    [
        sys.executable,
        os.path.join(source, "tools", "fw_sim_mock.py"),
        "--mode",
        "lockstep",
        "--reset-timeout",
        "2",
        "--robot",
        os.path.join(source, "tests", "fixtures", "sim", "rover", "robot.yaml") + ":r1",
    ],
    stdin=subprocess.PIPE,
    stdout=open(log, "w"),
    stderr=subprocess.STDOUT,
    text=True,
)

rclpy.init()
node = rclpy.create_node("two_boxes")
heard = []  # what the world says on /fw_sim/step and /fw_sim/control, in order
latched = QoSProfile(depth=100, durability=DurabilityPolicy.TRANSIENT_LOCAL)
for topic, qos in (
    ("/fw_sim/step", QoSProfile(depth=1, durability=DurabilityPolicy.TRANSIENT_LOCAL)),
    ("/fw_sim/control", 10),
):
    node.create_subscription(String, topic, lambda m: heard.append(json.loads(m.data)), qos)
pubs = {
    t: node.create_publisher(String, f"/fw_sim/{t}", latched if t == "hello" else 100)
    for t in ("hello", "done", "status")
}
wheels = node.create_publisher(JointState, "/r1/wheels/cmd", 10)
node.create_subscription(JointState, "/r1/joints", lambda m: None, 10)
LINK = "/_fw/a/x/out>b"


def spin_until(pred, seconds):
    end = time.time() + seconds
    while time.time() < end and not pred():
        rclpy.spin_once(node, timeout_sec=0.01)
    return pred()


def say(topic, box, op, **fields):
    pubs[topic].publish(String(data=json.dumps({"proto": 1, "op": op, "launch": "test", "box": box, **fields})))


def newest(op):
    return next((m for m in reversed(heard) if m["op"] == op), None)


def do_steps(until):
    """Both boxes answer every step, until step `until` of the epoch that runs."""
    epoch = newest("start")["epoch"] if newest("start") else 0
    answered = None

    def answer():
        nonlocal answered
        s = newest("step")
        if s["epoch"] != epoch:  # its step 0 has not come yet
            return False
        if s["k"] != answered and s["k"] < until:
            answered = s["k"]
            for b in ("a", "b"):
                say("done", b, "done", epoch=epoch, k=s["k"], links=links(b), cmds={}, next_ns=None, ins=[])
        return s["k"] >= until

    check(spin_until(answer, 20), f"step {until}: {newest('step')}")


sent, received = 0, 0


def links(box):
    return {LINK: [sent, None] if box == "a" else [None, received]}


def started(epoch):
    s = newest("start")
    return s is not None and s["epoch"] == epoch


try:
    everyone = list(pubs.values()) + [wheels]
    check(
        spin_until(lambda: all(p.get_subscription_count() for p in everyone) and newest("step"), 20), "the world is up"
    )
    for b in ("a", "b"):
        say("hello", b, "hello", boxes=["a", "b"], node="/two_boxes", ns="r1", mode="lockstep", ros_distro="humble")

    def reset():
        do_steps(5)
        world.stdin.write("reset\n")
        world.stdin.flush()
        before = newest("reset")
        check(spin_until(lambda: newest("reset") is not before, 10), "the world resets")
        return newest("reset")["epoch"]

    # 1. A message from a to b, and a command to the world, sent just before they stopped, are on their way
    epoch = reset()
    r = newest("reset")
    check(r.get("sent", {}).get("/r1/joints") == newest("step")["sent"]["/r1/joints"] > 0, f"what it had sent: {r}")
    sent = 1
    say("status", "a", "ready", epoch=epoch, links=links("a"), cmds={"/r1/wheels/cmd": 1})
    say("status", "b", "ready", epoch=epoch, links=links("b"), cmds={})
    check(not spin_until(lambda: started(epoch), 0.5), "it waits for the message and the command")
    received = 1
    say("status", "b", "ready", epoch=epoch, links=links("b"), cmds={})  # the message came: ready again
    check(not spin_until(lambda: started(epoch), 0.5), "it waits for the command")
    wheels.publish(JointState(name=["fl"], velocity=[1.0]))
    check(spin_until(lambda: started(epoch), 1), "it starts once both have arrived")

    # 2. Boxes that do not tell their links
    epoch = reset()
    for b in ("a", "b"):
        say("status", b, "ready", epoch=epoch, cmds={})
    check(spin_until(lambda: started(epoch), 1), "it starts at once with boxes that tell no links")

    # 3. A message that never arrives: the start waits for the timeout, the steps after it do not
    epoch = reset()
    sent = 2
    t0 = time.time()
    for b in ("a", "b"):
        say("status", b, "ready", epoch=epoch, links=links(b), cmds={})
    check(spin_until(lambda: started(epoch), 10) and time.time() - t0 > 1.5, f"it starts after 2 s: {time.time() - t0}")
    t0 = time.time()
    do_steps(5)
    check(time.time() - t0 < 1.5, f"the lost message holds no step: {time.time() - t0} s")
finally:
    world.stdin.write("quit\n")
    world.stdin.flush()
    try:
        world.wait(timeout=10)
    except subprocess.TimeoutExpired:
        world.kill()
text = open(log).read()
check(
    f"reset: lost: link {LINK}: 2 sent, 1 received; starting anyway" in text, f"the world says what was lost:\n{text}"
)
node.destroy_node()
rclpy.shutdown()
finish()
