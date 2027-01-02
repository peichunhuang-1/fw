#!/usr/bin/env python3
"""fw_sim_mock: a test world that speaks the fw simulator protocol.

It stands in for the simulator side described in docs/reference/sim-protocol.md, so the
fw side can be built and tested without Isaac Sim. It places one or more robots from their
robot.yaml, moves them with a kinematic model (a base that follows base_twist, joints that
follow joint commands), publishes their sensors with synthetic data, and runs either
realtime or lockstep, including reset.

    fw_sim_mock.py --robot tests/fixtures/sim/rover/robot.yaml:r1 [--robot other.yaml:r2]
                   [--mode realtime|lockstep] [--dt 0.002] [--rtf 1.0]
                   [--reset-after S] [--duration S]
                   [--diff-drive RADIUS,TRACK] [--motor J,B,FC,TMAX] [--encoder-cpr N]

--motor gives a joint_effort joint a motor's dynamics: the last torque command is held, limited to TMAX, and turns
the inertia J (kg m^2) against viscous damping B (N m s/rad) and Coulomb friction FC (N m). Without it a torque command
adds effort * dt to the joint's speed once (unit inertia). --encoder-cpr makes joint_state an encoder's: positions in
whole counts of N per turn, and no velocity (the robot's side estimates it).

While it runs it reads commands from stdin: reset, pause, resume, status, quit; and for tests: "reset twice" (the
second as soon as the first has started), "reset unseen" (right after the next step's data, before the boxes see that
step: /fw_sim/step keeps only the newest one), and "late TOPIC S" (from now on TOPIC's messages arrive S seconds after
they were sent, in order; 0 ends it).
"""

import argparse
import collections
import hashlib
import json
import math
import os
import pathlib
import queue
import re
import sys
import threading
import time

PROTO = 1
FW_ROBOT = 2  # the newest; every version from FW_ROBOT_OLDEST on is read
FW_ROBOT_OLDEST = 1
# The protocol's topics (sim-protocol.md, control messages): name -> (latched, depth). All are reliable, and a latched
# one is transient_local. include/fw/sim_protocol.hpp has the same table; tests/check_sim_protocol.py compares them.
TOPICS = {
    "/fw_sim/world": (True, 1),
    "/fw_sim/hello": (True, 100),
    "/fw_sim/control": (False, 10),
    "/fw_sim/status": (False, 100),
    "/fw_sim/step": (True, 1),
    "/fw_sim/done": (False, 100),
    "/clock": (False, 1),
}
ROBOTS_ROOT = "/robots"  # the robots root: <ROBOTS_ROOT>/<name> is a robot on both sides
HOST_ASSETS_REL = ".local/share/fw/assets"  # host path relative to $HOME: robots/ and worlds/
# The ROS distributions a folder name is taken for, and the ones this world is tested with (sim-protocol.md)
KNOWN_DISTROS = ("humble", "iron", "jazzy", "kilted", "rolling")
SUPPORTED_DISTROS = ("humble",)
NAME = re.compile(r"^[a-z0-9_]+$")

SENSOR_TYPES = {
    "imu": "sensor_msgs/msg/Imu",
    "camera": "sensor_msgs/msg/Image",
    "depth": "sensor_msgs/msg/Image",
    "lidar": "sensor_msgs/msg/PointCloud2",
    "joint_state": "sensor_msgs/msg/JointState",
    "odometry": "nav_msgs/msg/Odometry",
    "gps": "sensor_msgs/msg/NavSatFix",
    "custom": None,
}
GEO_ORIGIN = {"lat": 47.3977, "lon": 8.5456, "alt": 488.0}  # the world's (fw_sim's fwSim.geoOrigin default)
EARTH_R = 6378137.0
ACTUATOR_TYPES = {
    "joint_position": "sensor_msgs/msg/JointState",
    "joint_velocity": "sensor_msgs/msg/JointState",
    "joint_effort": "sensor_msgs/msg/JointState",
    "base_twist": "geometry_msgs/msg/Twist",
    "custom": None,
}


class RobotError(Exception):
    pass


def loaded_distro(native, env_distro):
    """The ROS distribution of the rclpy this process loaded, as sim-protocol.md says a world finds it: the first
    folder above rclpy's native module (native: its path) whose name is a distribution's, else the shell's
    ROS_DISTRO (env_distro). Returns (distro, None), or (None, why) when it cannot tell or this world is not for it"""
    from_path = next((d.name for d in pathlib.Path(native).parents if d.name in KNOWN_DISTROS), None)
    env_distro = env_distro or None
    if from_path and env_distro and from_path != env_distro:
        return None, (
            f"the rclpy loaded is ROS {from_path}'s ({native}), but ROS_DISTRO is {env_distro}: "
            f"source /opt/ros/{from_path}/setup.bash alone in a new shell"
        )
    distro = from_path or env_distro
    if not distro:
        return None, (
            f"cannot tell which ROS distribution the rclpy loaded ({native}) is: no folder above it is named for one, "
            "and ROS_DISTRO is not set; source the setup.bash of the ROS it comes from"
        )
    if distro not in SUPPORTED_DISTROS:
        return None, (
            f"this world runs on ROS {distro}, and is tested only with {', '.join(SUPPORTED_DISTROS)}: "
            f"start it with ROS {SUPPORTED_DISTROS[0]} (source /opt/ros/{SUPPORTED_DISTROS[0]}/setup.bash)"
        )
    return distro, None


def load_robot(path):
    """Read and check a robot.yaml. Raises RobotError with the reason; an entry of a kind this world does not know is
    skipped, with a warning on stderr."""
    import yaml

    try:
        with open(path, encoding="utf-8") as f:
            text = f.read()
        doc = yaml.safe_load(text)
    except OSError as e:
        raise RobotError(f"{path}: {e.strerror}") from e
    except yaml.YAMLError as e:
        raise RobotError(f"{path}: not YAML: {e}") from e
    if not isinstance(doc, dict):
        raise RobotError(f"{path}: expected a map at the top")
    version = doc.get("fw_robot")
    if type(version) is not int or not FW_ROBOT_OLDEST <= version <= FW_ROBOT:
        raise RobotError(f"{path}: fw_robot is {version!r}, this world reads fw_robot: {FW_ROBOT_OLDEST} to {FW_ROBOT}")
    name = doc.get("name")
    if not isinstance(name, str) or not NAME.match(name):
        raise RobotError(f"{path}: name must be [a-z0-9_]+, got {name!r}")
    seen = set()

    def entries(key, kinds):
        out = {}
        for n, e in (doc.get(key) or {}).items():
            where = f"{path}: {key}.{n}"
            if not NAME.match(str(n)):
                raise RobotError(f"{where}: a name uses only [a-z0-9_]")
            if n in seen:
                raise RobotError(f"{where}: the name is used twice")
            seen.add(n)
            if not isinstance(e, dict) or not isinstance(e.get("kind"), str):
                raise RobotError(f"{where}: kind must be one of {', '.join(kinds)}")
            if e["kind"] not in kinds:
                print(f"{where} is skipped: this world does not know the kind {e['kind']!r}", file=sys.stderr)
                continue
            if e["kind"] == "custom" and not e.get("type"):
                raise RobotError(f"{where}: a custom entry needs type:")
            if e["kind"].startswith("joint") and not e.get("joints"):
                raise RobotError(f"{where}: a {e['kind']} entry needs joints:")
            out[n] = dict(e)
        return out

    sensors = entries("sensors", SENSOR_TYPES)
    actuators = entries("actuators", ACTUATOR_TYPES)
    truth = [str(t) for t in (doc.get("truth") or [])]
    hardware = doc.get("hardware")  # forwarded as written; fw checks it
    if hardware is not None and not isinstance(hardware, dict):
        raise RobotError(f"{path}: hardware is a map: name -> {{value, unit, doc}}")
    return {
        "name": name,
        "fw_robot": version,
        "path": os.path.abspath(path),
        "sensors": sensors,
        "actuators": actuators,
        "truth": truth,
        "hardware": hardware,
        "text": text,
        "model_sha256": sha256_of(os.path.join(os.path.dirname(path), str(doc["model"]))) if doc.get("model") else None,
    }


def sha256_of(path):
    """None when there is no such file."""
    try:
        with open(path, "rb") as f:
            return hashlib.sha256(f.read()).hexdigest()
    except OSError:
        return None


def sensor_type(e):
    if e["kind"] == "custom":
        return e["type"]
    if e["kind"] == "lidar" and e.get("scan"):
        return "sensor_msgs/msg/LaserScan"
    return SENSOR_TYPES[e["kind"]]


def actuator_type(e):
    return e["type"] if e["kind"] == "custom" else ACTUATOR_TYPES[e["kind"]]


def msg_class(type_name):
    import importlib

    pkg, _, cls = type_name.split("/")
    return getattr(importlib.import_module(f"{pkg}.msg"), cls)


class Instance:
    """One placed robot: its kinematic state, publishers and command subscriptions."""

    def __init__(self, world, robot, ns):
        self.world, self.robot, self.ns = world, robot, ns
        self.joints = {}
        for e in list(robot["sensors"].values()) + list(robot["actuators"].values()):
            for j in e.get("joints") or []:
                self.joints.setdefault(j, [0.0, 0.0])  # position, velocity
        self.warned = set()
        self.reset_state()
        node = world.node
        self.pubs = {}  # sensor name -> (topic, publisher, every n steps, entry)
        for n, e in robot["sensors"].items():
            topic = f"/{ns}/{n}"
            rate = e.get("rate")
            every = float(rate) if rate else None  # Hz; None: every physics step
            self.pubs[n] = (topic, node.create_publisher(msg_class(sensor_type(e)), topic, 10), every, e)
            if e["kind"] in ("camera", "depth"):
                info = f"{topic}/camera_info"
                self.pubs[n + "/camera_info"] = (
                    info,
                    node.create_publisher(msg_class("sensor_msgs/msg/CameraInfo"), info, 10),
                    every,
                    e,
                )
        self.truth = {
            line: node.create_publisher(msg_class("nav_msgs/msg/Odometry"), f"/{ns}/truth/{line}", 10)
            for line in robot["truth"]
        }
        self.subs = []  # the commands': subscribe_commands(), which the world calls
        self.payload = {}

    def subscribe_commands(self):
        for n, e in self.robot["actuators"].items():
            topic = f"/{self.ns}/{n}/cmd"
            self.subs.append(
                self.world.node.create_subscription(
                    msg_class(actuator_type(e)), topic, lambda m, n=n, e=e, t=topic: self.on_cmd(n, e, t, m), 10
                )
            )

    def reset_state(self):
        self.x = self.y = self.yaw = self.v = self.w = 0.0
        for j in self.joints.values():
            j[0] = j[1] = 0.0
        self.pending = {}
        self.torque = {}  # --motor: the torque each joint_effort joint holds, till the next command

    def on_cmd(self, name, e, topic, m):
        self.world.cmd_received[topic] = self.world.cmd_received.get(topic, 0) + 1
        self.pending[name] = (e, m)  # applied at the next physics step

    def warn_once(self, key, text):
        if key not in self.warned:
            self.warned.add(key)
            self.world.log(text)

    def apply_commands(self, dt):
        for name, (e, m) in self.pending.items():
            k = e["kind"]
            if k == "base_twist":
                self.v, self.w = m.linear.x, m.angular.z
            elif k.startswith("joint"):
                values = {"joint_position": m.position, "joint_velocity": m.velocity, "joint_effort": m.effort}[k]
                for i, j in enumerate(m.name):
                    if j not in e["joints"]:
                        self.warn_once((name, j), f"{self.ns}/{name}: joint '{j}' is not one of {e['joints']}; ignored")
                        continue
                    if i >= len(values):
                        continue
                    if k == "joint_position":
                        self.joints[j][0] = values[i]
                        self.joints[j][1] = 0.0
                    elif k == "joint_velocity":
                        self.joints[j][1] = values[i]
                    elif getattr(self.world.args, "motor", None):
                        self.torque[j] = values[i]  # held: a motor driver keeps the last current it was given
                    else:
                        self.joints[j][1] += values[i] * dt  # unit inertia
        self.pending = {}
        if getattr(self.world.args, "motor", None):
            self.motors(dt)

    def motors(self, dt):
        inertia, damping, friction, limit = self.world.args.motor
        for j, tau in self.torque.items():
            w = self.joints[j][1]
            drive = max(-limit, min(limit, tau)) - damping * w
            if abs(w) < 1e-9:
                if abs(drive) <= friction:  # at rest, and static friction holds it
                    self.joints[j][1] = 0.0
                    continue
                net = drive - math.copysign(friction, drive)
            else:
                net = drive - math.copysign(friction, w)
            w_next = w + net / inertia * dt
            # Crossing zero within a step: it stops there, and the next step starts it from rest
            self.joints[j][1] = 0.0 if abs(w) >= 1e-9 and w_next * w < 0 else w_next

    def step(self, dt):
        self.apply_commands(dt)
        dd = getattr(self.world.args, "diff_drive", None)
        if dd:  # --diff-drive: the wheels move the base, left fl / rl, right fr / rr (a joint missing counts as 0)
            radius, track = dd

            def side(names):  # the mean speed of the wheels of one side the robot has (none: 0)
                ws = [self.joints[n][1] for n in names if n in self.joints]
                return sum(ws) / len(ws) if ws else 0.0

            left, right = side(("fl", "rl", "left")), side(("fr", "rr", "right"))
            self.v, self.w = radius * (left + right) / 2, radius * (right - left) / track
        self.yaw += self.w * dt
        self.x += self.v * math.cos(self.yaw) * dt
        self.y += self.v * math.sin(self.yaw) * dt
        for j in self.joints.values():
            j[0] += j[1] * dt

    def publish(self, k, stamp):
        for n, (topic, pub, every, e) in self.pubs.items():
            if not self.world.due(every, k):
                continue
            self.world.count_sent(topic)
            if self.world.dropped(topic):
                continue  # --drop: counted as sent, never published (a lost message, for tests)
            self.world.publish_data(topic, pub, self.make(n, e, stamp))
        for link, pub in self.truth.items():
            topic = f"/{self.ns}/truth/{link}"
            self.world.count_sent(topic)
            self.world.publish_data(topic, pub, self.odometry(stamp, "world", link))

    def header(self, m, stamp, frame):
        m.header.stamp = stamp
        m.header.frame_id = frame
        return m

    def odometry(self, stamp, frame, child):
        m = self.header(msg_class("nav_msgs/msg/Odometry")(), stamp, frame)
        m.child_frame_id = child
        m.pose.pose.position.x, m.pose.pose.position.y = self.x, self.y
        m.pose.pose.orientation.z, m.pose.pose.orientation.w = math.sin(self.yaw / 2), math.cos(self.yaw / 2)
        m.twist.twist.linear.x, m.twist.twist.angular.z = self.v, self.w
        return m

    def make(self, n, e, stamp):
        k = e["kind"]
        frame = e.get("frame", n)
        if n.endswith("/camera_info"):
            m = self.header(msg_class("sensor_msgs/msg/CameraInfo")(), stamp, frame)
            m.width, m.height = int(e.get("width", 64)), int(e.get("height", 48))
            f = float(m.width)
            m.k = [f, 0.0, m.width / 2, 0.0, f, m.height / 2, 0.0, 0.0, 1.0]
            return m
        if k == "imu":
            m = self.header(msg_class("sensor_msgs/msg/Imu")(), stamp, frame)
            m.orientation.z, m.orientation.w = math.sin(self.yaw / 2), math.cos(self.yaw / 2)
            m.angular_velocity.z = self.w
            m.linear_acceleration.y = self.v * self.w
            m.linear_acceleration.z = 9.81
            return m
        if k == "joint_state":
            m = self.header(msg_class("sensor_msgs/msg/JointState")(), stamp, frame)
            m.name = list(e["joints"])
            cpr = getattr(self.world.args, "encoder_cpr", None)
            if cpr:  # an encoder: whole counts, no velocity
                step = 2 * math.pi / cpr
                m.position = [math.floor(self.joints[j][0] / step) * step for j in e["joints"]]
            else:
                m.position = [self.joints[j][0] for j in e["joints"]]
                m.velocity = [self.joints[j][1] for j in e["joints"]]
            return m
        if k == "odometry":
            return self.odometry(stamp, "odom", frame)
        if k == "gps":  # the base's position (no antenna offset, no noise), as fw_sim writes it
            m = self.header(msg_class("sensor_msgs/msg/NavSatFix")(), stamp, frame)
            o = GEO_ORIGIN
            m.latitude = o["lat"] + math.degrees(self.y / EARTH_R)
            m.longitude = o["lon"] + math.degrees(self.x / (EARTH_R * math.cos(math.radians(o["lat"]))))
            m.altitude = o["alt"]
            m.status.status, m.status.service = 0, 1
            m.position_covariance_type = 2
            return m
        if k in ("camera", "depth"):
            m = self.header(msg_class("sensor_msgs/msg/Image")(), stamp, frame)
            m.width, m.height = int(e.get("width", 64)), int(e.get("height", 48))
            m.encoding, px = ("rgb8", 3) if k == "camera" else ("32FC1", 4)
            m.step = m.width * px
            if n not in self.payload:
                self.payload[n] = bytes(m.step * m.height)
            m.data = self.payload[n]
            return m
        if k == "lidar" and e.get("scan"):
            m = self.header(msg_class("sensor_msgs/msg/LaserScan")(), stamp, frame)
            m.angle_min, m.angle_max, m.angle_increment = -math.pi, math.pi, math.pi / 180
            m.range_min, m.range_max = 0.1, 30.0
            m.ranges = [5.0] * 360
            return m
        if k == "lidar":
            return self.cloud(n, stamp, frame)
        return msg_class(e["type"])()  # custom: an empty message of its type

    def cloud(self, n, stamp, frame):
        import struct

        PointCloud2, PointField = msg_class("sensor_msgs/msg/PointCloud2"), msg_class("sensor_msgs/msg/PointField")
        m = self.header(PointCloud2(), stamp, frame)
        if n not in self.payload:
            pts = [(5 * math.cos(a * math.pi / 180), 5 * math.sin(a * math.pi / 180), 0.0) for a in range(360)]
            self.payload[n] = b"".join(struct.pack("<fff", *p) for p in pts)
        m.height, m.width = 1, 360
        m.fields = [PointField(name=c, offset=4 * i, datatype=PointField.FLOAT32, count=1) for i, c in enumerate("xyz")]
        m.point_step, m.row_step, m.is_dense = 12, 12 * 360, True
        m.data = self.payload[n]
        return m

    def describe(self):
        r = self.robot
        return {
            "ns": self.ns,
            "robot": r["name"],
            "fw_robot": r["fw_robot"],
            "sensors": {
                n: {
                    "kind": e["kind"],
                    "topic": f"/{self.ns}/{n}",
                    "type": sensor_type(e),
                    **({"rate": e["rate"]} if e.get("rate") else {}),
                }
                for n, e in r["sensors"].items()
            },
            "actuators": {
                n: {"kind": e["kind"], "topic": f"/{self.ns}/{n}/cmd", "type": actuator_type(e)}
                for n, e in r["actuators"].items()
            },
            "truth": {line: f"/{self.ns}/truth/{line}" for line in r["truth"]},
            **({"hardware": r["hardware"]} if r["hardware"] is not None else {}),
            # what it was built from, for fw to tell whether the graph was written for this same robot
            "robot_text": r["text"],
            **({"model_sha256": r["model_sha256"]} if r["model_sha256"] else {}),
            # the robots root: a robot read from /robots/<name> has that folder on both sides
            **(
                {"robot_dir": os.path.dirname(r["path"])}
                if os.path.dirname(os.path.dirname(r["path"])) == ROBOTS_ROOT
                else {}
            ),
        }


class World:
    def __init__(self, args, robots):
        import rclpy
        from rclpy.qos import DurabilityPolicy, QoSProfile, ReliabilityPolicy

        self.rclpy = rclpy
        self.args = args
        self.dt = args.dt
        self.dt_ns = round(args.dt * 1e9)
        self.mode = args.mode
        self.node = rclpy.create_node("fw_sim_mock")
        self.match_since = None  # lockstep: since when step 1 waits for its publishers to match (unmatched)
        String = msg_class("std_msgs/msg/String")
        self.String = String

        n = self.node

        def qos(topic):  # as TOPICS has it
            latched, depth = TOPICS[topic]
            return QoSProfile(
                depth=depth,
                reliability=ReliabilityPolicy.RELIABLE,
                durability=DurabilityPolicy.TRANSIENT_LOCAL if latched else DurabilityPolicy.VOLATILE,
            )

        def pub(msg, topic):
            return n.create_publisher(msg, topic, qos(topic))

        def sub(msg, topic, callback):
            return n.create_subscription(msg, topic, callback, qos(topic))

        self.world_pub = pub(String, "/fw_sim/world")
        self.control_pub = pub(String, "/fw_sim/control")
        self.step_pub = pub(String, "/fw_sim/step")
        self.clock_pub = pub(msg_class("rosgraph_msgs/msg/Clock"), "/clock")
        sub(String, "/fw_sim/hello", self.on_hello)
        sub(String, "/fw_sim/status", self.on_status)
        # What the boxes send the world, done and the commands: subscribed to now, or with --subscribe-late (a test)
        # only once every box said hello, as a world slow to subscribe; a box's first done waits (sim-protocol.md)
        self.subscribe_done = lambda: sub(String, "/fw_sim/done", self.on_done)
        if not args.subscribe_late:
            self.subscribe_done()

        self.epoch = 0
        self.k = 0
        self.t_ns = 0
        self.link_offset, self.cmd_offset, self.short = {}, {}, {}
        self.drop_every = {}
        for d in args.drop:
            topic, _, n = d.rpartition(":")
            self.drop_every[topic] = int(n)
        self.sent = {}
        self.cmd_received = {}
        self.launches = {}  # launch -> {"boxes": set expected, "joined": set, "ns": str}
        self.nodes = {}  # (launch, box) -> [full node name, monotonic time it was last seen]
        self.dones = {}  # (launch, box) -> done message
        self.ready = {}  # (launch, box) -> its ready for the pending reset
        self.again = False  # "reset twice": another reset once this one has started
        self.unseen = False  # "reset unseen": a reset instead of the next step message
        self.late_by = {}  # "late TOPIC S": topic -> seconds
        self.on_the_way = collections.deque()  # (monotonic time it arrives, topic, publisher, message), late ones
        self.paused = False
        self.resetting = None  # wall time the reset was sent
        self.held = []  # (wall time, hello) in the other mode whose node was not in the ROS graph yet (retry_held)
        self.waited_since = None
        self.instances = [Instance(self, r, ns) for r, ns in robots]
        if not args.subscribe_late:
            for i in self.instances:
                i.subscribe_commands()
        self.late = None  # --subscribe-late: [when to subscribe to done, when to the commands], monotonic

    # -- logging and bookkeeping -------------------------------------------------------------
    def log(self, text):
        print(f"[fw_sim_mock t={self.t_ns / 1e9:.3f}s k={self.k} epoch={self.epoch}] {text}", flush=True)

    def dropped(self, topic):
        n = self.drop_every.get(topic)
        return bool(n) and self.sent.get(topic, 0) % n == 0

    def count_sent(self, topic):
        self.sent[topic] = self.sent.get(topic, 0) + 1

    def publish_data(self, topic, pub, m):
        if self.late_by.get(topic) or any(t == topic for _, t, _, _ in self.on_the_way):  # late, or behind a late one
            self.on_the_way.append((time.monotonic() + self.late_by.get(topic, 0), topic, pub, m))
        else:
            pub.publish(m)

    def send(self, pub, **fields):
        pub.publish(self.String(data=json.dumps({"proto": PROTO, **fields})))

    def stamp(self):
        from builtin_interfaces.msg import Time

        return Time(sec=self.t_ns // 1_000_000_000, nanosec=self.t_ns % 1_000_000_000)

    def participants(self):
        return {(line, b) for line, info in self.launches.items() for b in info["joined"]}

    def publish_world(self):
        self.send(
            self.world_pub,
            op="world",
            ros_distro=self.args.ros_distro,
            name=self.args.name,
            mode=self.mode,
            proto_minor=3,
            geo_origin=GEO_ORIGIN,
            physics_dt=self.dt,
            epoch=self.epoch,
            instances=[i.describe() for i in self.instances],
        )

    # -- incoming control messages ---------------------------------------------------------
    def parse(self, msg, what):
        try:
            m = json.loads(msg.data)
        except ValueError:
            self.log(f"{what}: not JSON: {msg.data[:80]!r}")
            return None
        if m.get("proto") != PROTO:
            self.log(
                f"{what} from {m.get('launch')}/{m.get('box')}: proto {m.get('proto')!r}, this world speaks proto {PROTO}"
            )
            return None
        return m

    def on_hello(self, msg):
        m = self.parse(msg, "hello")
        if not m:
            return
        launch, box = m.get("launch"), m.get("box")
        if m.get("op") == "bye":
            if launch in self.launches:
                self.drop(launch, box)
                self.log(f"bye from {launch}/{box}")
            return
        # the world runs in the mode of the launch that connects: a live box's hello in the other mode switches it
        # when no other launch takes part (an old hello, transient_local, of a node that is gone does not)
        others = sorted(x for x in self.launches if x != launch)
        if (
            m.get("mode") in ("realtime", "lockstep")
            and m.get("mode") != self.mode
            and not others
            and self.resetting is None
        ):
            if m.get("node") in self.present():
                self.switch_mode(m["mode"], launch)
            elif all(h[1] is not msg for h in self.held):  # its node may not be discovered yet: looked at again
                self.held.append((time.monotonic(), msg))
        problems = []
        if m.get("ros_distro") != self.args.ros_distro:
            problems.append(f"ros_distro {m.get('ros_distro')!r}, the world uses {self.args.ros_distro}")
        if m.get("mode") != self.mode:
            problems.append(
                f"mode {m.get('mode')!r}, the world runs {self.mode}"
                + (f" for launch {', '.join(others)}" if others else "")
            )
        if m.get("ns") not in {i.ns for i in self.instances}:
            problems.append(
                f"instance {m.get('ns')!r} does not exist (there are {', '.join(i.ns for i in self.instances)})"
            )
        if problems:
            self.log(f"hello from {launch}/{box} refused: " + "; ".join(problems))
            return
        info = self.launches.setdefault(launch, {"boxes": set(), "joined": set(), "ns": m.get("ns")})
        info["boxes"] |= set(m.get("boxes") or [box])
        info["joined"].add(box)
        if m.get("node"):
            self.nodes[(launch, box)] = [m["node"], time.monotonic()]
        self.log(f"hello from {launch}/{box} ({len(info['joined'])}/{len(info['boxes'])} of its launch)")

    def drop(self, launch, box):
        info = self.launches.get(launch)
        if info:
            info["joined"].discard(box)
            if not info["joined"]:
                del self.launches[launch]
        self.dones.pop((launch, box), None)
        self.nodes.pop((launch, box), None)

    def retry_held(self):
        """A hello in the other mode whose node was not in the ROS graph yet: handled again once it is, for up to 3 s
        (an old hello of a node that is gone never is)."""
        held, self.held, present = self.held, [], self.present()
        for t, msg in held:
            if json.loads(msg.data).get("node") in present:
                self.on_hello(msg)
            elif time.monotonic() - t < 3:
                self.held.append((t, msg))

    def present(self):
        """Full names of the nodes now in the ROS graph."""
        return {(ns.rstrip("/") + "/" + n) for n, ns in self.node.get_node_names_and_namespaces()}

    def prune_gone(self):
        """Stop waiting for boxes whose node has been absent from the ROS graph for 3 s."""
        present = self.present()
        now = time.monotonic()
        for key, seen in list(self.nodes.items()):
            if seen[0] in present:
                seen[1] = now
            elif now - seen[1] > 3:
                self.drop(*key)
                self.log(f"{key[0]}/{key[1]}: node {seen[0]} is gone; no longer waiting for it")

    def on_status(self, msg):
        m = self.parse(msg, "status")
        if m and m.get("op") == "ready" and m.get("epoch") == self.epoch and self.resetting is not None:
            self.ready[(m.get("launch"), m.get("box"))] = m  # said again when what arrived changed: the newest counts

    def on_done(self, msg):
        m = self.parse(msg, "done")
        if m and m.get("op") == "done" and m.get("epoch") == self.epoch:
            if m.get("lost") and m.get("lost") != (self.dones.get((m.get("launch"), m.get("box"))) or {}).get("lost"):
                self.log(
                    f"{m.get('launch')}/{m.get('box')} lost {m['lost']} at step {m.get('k')} (this run is not deterministic)"
                )
            self.dones[(m.get("launch"), m.get("box"))] = m

    # -- stepping ----------------------------------------------------------------------------
    def physics(self):
        self.k += 1
        self.t_ns += self.dt_ns
        for i in self.instances:
            i.step(self.dt)

    def publish_step(self):
        stamp = self.stamp()
        if self.mode != "lockstep" or self.k > 0:  # lockstep: step 0 has no data, so no box misses any
            for i in self.instances:
                i.publish(self.k, stamp)
        self.clock_pub.publish(msg_class("rosgraph_msgs/msg/Clock")(clock=stamp))
        if self.mode == "lockstep":
            self.dones.clear()
            self.waited_since = time.monotonic()
            if self.unseen:
                self.unseen = False
                self.begin_reset()
            else:
                self.send(self.step_pub, op="step", epoch=self.epoch, k=self.k, t_ns=self.t_ns, sent=dict(self.sent))

    def due(self, rate, k):
        """Whether a topic at `rate` Hz (None: every step) publishes at step k: at each step that
        crosses a multiple of its period, so a rate that does not divide the step keeps its average."""
        if rate is None or k == 0:
            return True
        return math.floor(k * self.dt * rate + 1e-9) != math.floor((k - 1) * self.dt * rate + 1e-9)

    def anything_due(self, k):
        return any(self.due(rate, k) for i in self.instances for (_, _, rate, _) in i.pubs.values()) or any(
            i.truth for i in self.instances
        )

    def lockstep_blockers(self):
        """What the world is still waiting on before it may step again; empty when it may."""
        if not self.launches:
            return ["no fw box has said hello"]
        out = []
        for line, info in self.launches.items():
            missing = info["boxes"] - info["joined"]
            if missing:
                out.append(f"launch {line}: no hello yet from {', '.join(sorted(missing))}")
        done = {}
        for key in sorted(self.participants()):
            d = self.dones.get(key)
            if d and d.get("k") == self.k:
                done[key] = d
            else:
                out.append(f"no done for step {self.k} from {key[0]}/{key[1]}")
        return out + self.look_short(done)

    def look_short(self, said):
        """What the boxes sent, by the last done or ready of each (said), and has not arrived: a text for each. Kept in
        self.short, for a timeout to count as arrived (count_as_arrived)."""
        links, cmds = {}, {}
        for (line, _), m in said.items():
            for name, (s, r) in (m.get("links") or {}).items():
                cur = links.setdefault((line, name), [None, None])
                if s is not None:
                    cur[0] = s
                if r is not None:
                    cur[1] = r
            for topic, n in (m.get("cmds") or {}).items():
                cmds[topic] = cmds.get(topic, 0) + n
        out, self.short = [], {}
        for (line, name), (s, r) in links.items():
            r = (r or 0) + self.link_offset.get((line, name), 0)
            if s is not None and r < s:
                out.append(f"link {name}: {s} sent, {r} received")
                self.short[("link", line, name)] = s - r
        for topic, n in cmds.items():
            got = self.cmd_received.get(topic, 0) + self.cmd_offset.get(topic, 0)
            if got < n:
                out.append(f"{topic}: {n} commands sent, {got} arrived")
                self.short[("cmd", topic)] = n - got
        return out

    def count_as_arrived(self):
        """What was short is lost: later steps do not wait for it."""
        for key, n in self.short.items():
            if key[0] == "link":
                self.link_offset[key[1:]] = self.link_offset.get(key[1:], 0) + n
            else:
                self.cmd_offset[key[1]] = self.cmd_offset.get(key[1], 0) + n

    def next_deadline(self):
        ns = [d.get("next_ns") for d in self.dones.values() if d.get("next_ns") is not None]
        return min(ns) if ns else None

    def unmatched(self):
        """The world's data topics whose publisher has not yet DDS-matched every subscription it knows of
        (sim-protocol.md, lockstep): the boxes' that their done of step 0 names (ins), and any the ROS graph shows.
        What a publisher sends before it matched a subscription is lost to it."""
        boxes = {}
        for d in self.dones.values():
            for topic in d.get("ins") or []:
                boxes[topic] = boxes.get(topic, 0) + 1
        pubs = [(t, p) for i in self.instances for (t, p, _, _) in i.pubs.values()]
        pubs += [(f"/{i.ns}/truth/{link}", p) for i in self.instances for link, p in i.truth.items()]
        out = []
        for topic, pub in pubs:
            want = max(boxes.get(topic, 0), self.node.count_subscribers(topic))
            matched = pub.get_subscription_count()
            if matched < want:
                out.append(f"{topic}: {matched} of {want} subscription(s) matched")
        return out

    def advance_lockstep(self):
        blockers = self.lockstep_blockers()
        # A box that has said no hello, or no done, is waited for: one that is gone is dropped when its node leaves
        # the graph. Only a short link or command count steps on after step_timeout (it was lost)
        if (
            blockers
            and time.monotonic() - self.waited_since > self.args.step_timeout
            and not any(b.startswith(("no ", "launch ")) for b in blockers)
        ):
            # every box is done, but a link or a command topic is short: lost, step on anyway
            self.log(f"step {self.k}: lost: " + "; ".join(blockers) + "; stepping on (this run is not deterministic)")
            self.count_as_arrived()
            blockers = []
        if blockers:
            if time.monotonic() - self.waited_since > 5:
                self.log("waiting: " + "; ".join(blockers[:5]) + (" …" if len(blockers) > 5 else ""))
                self.waited_since = time.monotonic()
            return False
        if self.k == 0:
            # Step 1 carries an epoch's first data: not before the publishers matched the boxes' subscriptions, or
            # it is lost and the step waits for it until a timeout. At most step_timeout
            late = self.unmatched()
            if late:
                if self.match_since is None:
                    self.match_since = time.monotonic()
                if time.monotonic() - self.match_since <= self.args.step_timeout:
                    return False
                self.log("not matched: " + "; ".join(late) + "; stepping on: they miss its data")
            self.match_since = None
        deadline = self.next_deadline()
        self.physics()
        while not self.anything_due(self.k) and (deadline is None or self.t_ns + self.dt_ns <= deadline):
            self.physics()  # nothing to publish and nobody due: no need to wait on fw
        self.publish_step()
        return True

    # -- reset -------------------------------------------------------------------------------
    def begin_reset(self):
        if self.resetting is not None:
            return
        self.epoch += 1
        self.ready.clear()
        self.resetting = time.monotonic()
        self.log(f"reset: epoch {self.epoch}, waiting for {len(self.participants())} box(es) to be ready")
        # lockstep: what it sent in the epoch that ends: a box is ready once all of it arrived
        sent = {"sent": dict(self.sent)} if self.mode == "lockstep" else {}
        self.send(self.control_pub, op="reset", epoch=self.epoch, **sent)

    def finish_reset_if_ready(self):
        boxes = self.participants()
        waiting = boxes - set(self.ready)
        # lockstep: what the boxes sent before they stopped, their stop values and what they told each other, arrives in
        # the epoch it belongs to, not in the next one, where it would count and act
        short = self.look_short({b: m for b, m in self.ready.items() if b in boxes})
        if (waiting or short) and time.monotonic() - self.resetting < self.args.reset_timeout:
            return
        if waiting:
            self.log(
                "reset: no ready from " + ", ".join(f"{line}/{b}" for line, b in sorted(waiting)) + "; starting anyway"
            )
        if short:
            self.log("reset: lost: " + "; ".join(short) + "; starting anyway (this run is not deterministic)")
            self.count_as_arrived()
        self.start_epoch()

    def start_epoch(self, announce=True):
        """The scene back to where it was placed, the clock to 0, step 0. announce: the boxes were told of the reset
        (op reset), so they are told of its start; a mode switch (switch_mode) tells nobody."""
        for i in self.instances:
            i.reset_state()
        self.k, self.t_ns = 0, 0
        self.sent.clear()
        self.cmd_received.clear()
        self.cmd_offset.clear()  # commands count per epoch; links count since the boxes started
        self.dones.clear()
        self.resetting = None
        self.publish_world()
        # Said before it is announced: a box acts on op start at once, and a test that saw the box start again then
        # reads this log
        self.log("start")
        if announce:
            self.send(self.control_pub, op="start", epoch=self.epoch)
        self.publish_step()
        if self.again:
            self.again = False
            self.begin_reset()

    def switch_mode(self, mode, launch):
        """Into the mode of the launch that connects (sim-protocol.md, hello); no other launch takes part. Into
        lockstep: a new epoch from step 0 (its counts start with an epoch); no box is active yet, so none is told to
        stop, and the boxes take the epoch from /fw_sim/world. Into realtime: on from where it is."""
        self.log(f"mode: {self.mode} -> {mode} (launch {launch} said hello in {mode})")
        self.mode = mode
        if mode == "lockstep":
            self.epoch += 1
            self.start_epoch(announce=False)
        else:
            self.publish_world()

    # -- main loop ---------------------------------------------------------------------------
    def command(self, line):
        c = line.strip()
        late = c.split() if c.startswith("late ") else []
        if c in ("reset", "reset twice"):
            self.again = c != "reset"
            self.begin_reset()
        elif c == "reset unseen":
            self.unseen = True
        elif len(late) == 3:
            self.late_by[late[1]] = float(late[2])
            self.log(f"{late[1]} is late by {late[2]} s")
        elif c == "pause":
            self.paused = True
            self.log("paused")
        elif c == "resume":
            self.paused = False
            self.log("resumed")
        elif c == "status":
            self.log(
                f"mode {self.mode}; boxes {sorted(self.participants())}; sent {self.sent}; commands received {self.cmd_received}"
            )
            if self.mode == "lockstep":
                self.log("blocking: " + ("; ".join(self.lockstep_blockers()) or "nothing"))
        elif c == "quit":
            return False
        elif c:
            self.log(f"unknown command {c!r} (reset, pause, resume, status, quit)")
        return True

    def subscribe_late(self, now):
        """--subscribe-late S: /fw_sim/done S seconds after every box of a launch said hello, the commands S seconds
        after that"""
        S = self.args.subscribe_late
        if self.late is None:
            if self.launches and all(not info["boxes"] - info["joined"] for info in self.launches.values()):
                self.late = [now + S, now + 2 * S]
            return
        if self.late[0] is not None and now >= self.late[0]:
            self.late[0] = None
            self.subscribe_done()
            self.log("subscribed to /fw_sim/done (--subscribe-late)")
        if self.late[1] is not None and now >= self.late[1]:
            self.late[1] = None
            for i in self.instances:
                i.subscribe_commands()
            self.log("subscribed to the commands (--subscribe-late)")

    def run(self, commands):
        from rclpy.executors import SingleThreadedExecutor

        ex = SingleThreadedExecutor()
        ex.add_node(self.node)
        self.publish_world()
        self.log(
            f"world '{self.args.name}' up: {self.mode}, dt {self.dt * 1e3:g} ms, instances "
            + ", ".join(f"{i.ns} ({i.robot['name']})" for i in self.instances)
        )
        self.publish_step()
        start = time.monotonic()
        next_wall = start
        reset_at = start + self.args.reset_after if self.args.reset_after else None
        next_prune = start + 1
        next_held = start
        while self.rclpy.ok():
            ex.spin_once(timeout_sec=0.0005)
            now = time.monotonic()
            while self.on_the_way and now >= self.on_the_way[0][0]:
                _, _, pub, m = self.on_the_way.popleft()
                pub.publish(m)
            if self.args.subscribe_late:
                self.subscribe_late(now)
            while not commands.empty():
                if not self.command(commands.get()):
                    return
            if self.args.duration and now - start >= self.args.duration:
                return
            if now >= next_prune:
                next_prune = now + 1
                self.prune_gone()
            if self.held and now >= next_held:
                next_held = now + 0.1
                self.retry_held()
            if reset_at and now >= reset_at:
                reset_at = None
                self.begin_reset()
            if self.resetting is not None:
                self.finish_reset_if_ready()
                continue
            if self.paused:
                next_wall = now
                continue
            if self.mode == "realtime":
                if now >= next_wall:
                    self.physics()
                    self.publish_step()
                    next_wall += self.dt / self.args.rtf
                    if now - next_wall > 0.5:  # far behind: do not try to catch up
                        next_wall = now
            else:
                self.advance_lockstep()


def read_stdin(commands):
    for line in sys.stdin:
        commands.put(line)


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    p.add_argument(
        "--robot",
        action="append",
        required=True,
        metavar="ROBOT_YAML[:NS]",
        help="place a robot; NS defaults to r1, r2, ... in order",
    )
    p.add_argument(
        "--mode",
        choices=["realtime", "lockstep"],
        default="realtime",
        help="the mode it opens in; afterwards it runs in the mode of the fw launch that connects",
    )
    p.add_argument("--dt", type=float, default=0.002, help="physics step in seconds (default 0.002)")
    p.add_argument("--rtf", type=float, default=1.0, help="realtime: speed relative to wall time (default 1)")
    p.add_argument("--name", default="mock", help="the world's name")
    p.add_argument("--reset-after", type=float, metavar="S", help="reset once, S wall seconds after start")
    p.add_argument(
        "--reset-timeout", type=float, default=10.0, metavar="S", help="how long a reset waits for ready (default 10)"
    )
    p.add_argument(
        "--drop",
        action="append",
        default=[],
        metavar="TOPIC:N",
        help="tests: every N-th message on TOPIC is counted as sent but not published, as if lost",
    )
    p.add_argument(
        "--step-timeout",
        type=float,
        default=2.0,
        metavar="S",
        help="lockstep: how long a step waits on a short link or command topic before it steps on (default 2)",
    )
    p.add_argument("--duration", type=float, metavar="S", help="exit after S wall seconds")
    p.add_argument(
        "--subscribe-late",
        type=float,
        default=0.0,
        metavar="S",
        help="a test: subscribe to /fw_sim/done S seconds after every box of a launch said hello, and to "
        "the commands S seconds after that (a box's first done waits for both: sim-protocol.md)",
    )
    p.add_argument(
        "--diff-drive",
        type=lambda v: tuple(float(x) for x in v.split(",")),
        metavar="RADIUS,TRACK",
        help="the wheels' speeds move the base (fl, rl or left; fr, rr or right), instead of base_twist",
    )

    def four_numbers(v):
        parts = v.split(",")
        if len(parts) != 4:
            raise argparse.ArgumentTypeError("four numbers, separated by commas")
        return tuple(float(x) for x in parts)

    p.add_argument(
        "--motor",
        type=four_numbers,
        metavar="J,B,FC,TMAX",
        help="joint_effort joints are motors: inertia, viscous damping, Coulomb friction, torque limit",
    )
    p.add_argument(
        "--encoder-cpr", type=int, metavar="N", help="joint_state gives encoder counts (N per turn), no velocity"
    )
    args = p.parse_args(argv)
    if args.dt <= 0 or args.rtf <= 0:
        p.error("--dt and --rtf must be positive")
    if args.subscribe_late < 0:
        p.error("--subscribe-late must not be negative")
    if args.motor and (args.motor[0] <= 0 or min(args.motor[1:]) < 0):
        p.error("--motor: the inertia must be positive, damping, friction and the torque limit not negative")
    if args.encoder_cpr is not None and args.encoder_cpr <= 0:
        p.error("--encoder-cpr must be positive")

    robots, used = [], set()
    for k, spec in enumerate(args.robot, 1):
        path, _, ns = spec.rpartition(":") if ":" in spec else (spec, "", "")
        ns = ns or f"r{k}"
        if not NAME.match(ns) or ns in used:
            p.error(f"--robot {spec}: the instance name must be [a-z0-9_]+ and unique")
        used.add(ns)
        try:
            robots.append((load_robot(path), ns))
        except RobotError as e:
            p.error(str(e))

    import rclpy
    from rclpy import _rclpy_pybind11

    distro, why = loaded_distro(_rclpy_pybind11.__file__, os.environ.get("ROS_DISTRO"))
    if why:
        p.exit(2, f"fw_sim_mock: {why}\n")
    args.ros_distro = distro
    rclpy.init()
    commands = queue.Queue()
    threading.Thread(target=read_stdin, args=(commands,), daemon=True).start()
    world = World(args, robots)
    try:
        world.run(commands)
    except KeyboardInterrupt:
        pass
    finally:
        world.node.destroy_node()
        rclpy.try_shutdown()


if __name__ == "__main__":
    main()
