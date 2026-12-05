"""The mock world's motors and encoders (tools/fw_sim_mock.py --motor, --encoder-cpr; examples plan E2): a held
torque against inertia, damping, Coulomb friction and a torque limit; encoder counts without a velocity. No ROS.
    check_sim_mock_motor.py <fw source dir>
"""
import importlib.util
import math
import pathlib
import sys
import types

source = pathlib.Path(sys.argv[1])
spec = importlib.util.spec_from_file_location("fw_sim_mock", source / "tools" / "fw_sim_mock.py")
mock = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mock)


def wheel(motor=None, cpr=None, diff_drive=None):
    """An Instance with only what the physics needs: no node, no publishers"""
    inst = mock.Instance.__new__(mock.Instance)
    inst.world = types.SimpleNamespace(args=types.SimpleNamespace(motor=motor, encoder_cpr=cpr, diff_drive=diff_drive))
    inst.ns = "r1"
    inst.warned = set()
    inst.joints = {"left": [0.0, 0.0], "right": [0.0, 0.0]}
    inst.reset_state()
    return inst


def command(inst, torques):
    m = types.SimpleNamespace(name=list(torques), position=[], velocity=[], effort=list(torques.values()))
    inst.pending["motors"] = ({"kind": "joint_effort", "joints": ["left", "right"]}, m)


def run(inst, seconds, dt=0.002):
    for _ in range(round(seconds / dt)):
        inst.step(dt)


J, B, FC, TMAX = 0.01, 0.002, 0.02, 1.0
# Below the friction it does not turn; the command is held, not applied once
w = wheel((J, B, FC, TMAX))
command(w, {"left": 0.015, "right": 0.0})
run(w, 1)
assert w.joints["left"][1] == 0.0, w.joints["left"]

# Above it: first order towards (tau - FC) / B, time constant J / B
w = wheel((J, B, FC, TMAX))
command(w, {"left": 0.1, "right": 0.1})
run(w, J / B)  # one time constant
steady = (0.1 - FC) / B
assert abs(w.joints["left"][1] - steady * (1 - math.exp(-1))) < 0.02 * steady, (w.joints["left"][1], steady)
run(w, 10 * J / B)
assert abs(w.joints["left"][1] - steady) < 0.01 * steady, w.joints["left"][1]
assert w.joints["left"][0] > 0, "the angle follows the speed"

# The limit: a huge command gives TMAX
w = wheel((J, B, FC, TMAX))
command(w, {"left": 100.0})
run(w, 0.01)
assert abs(w.joints["left"][1] - (TMAX - FC) / J * 0.01) < 0.05, w.joints["left"][1]

# Released: friction and damping bring it to rest, and it stays there (no turning back)
w = wheel((J, B, FC, TMAX))
command(w, {"left": 0.1})
run(w, 2)
command(w, {"left": 0.0})
run(w, 30)
assert w.joints["left"][1] == 0.0, w.joints["left"]

# Without --motor: as before, one command adds effort * dt once (unit inertia)
w = wheel()
command(w, {"left": 2.0})
run(w, 0.01)
assert abs(w.joints["left"][1] - 2.0 * 0.002) < 1e-12, w.joints["left"]

# --diff-drive with left / right wheels moves the base
w = wheel((J, B, FC, TMAX), diff_drive=(0.05, 0.3))
command(w, {"left": 0.1, "right": 0.1})
run(w, 5)
assert w.v > 0 and abs(w.w) < 1e-9 and w.x > 0, (w.v, w.w, w.x)

# --encoder-cpr: whole counts, no velocity
w = wheel(cpr=1024)
w.joints["left"][0] = 1.0
w.joints["left"][1] = 3.0
w.joints["right"][0] = -0.001
msg = types.SimpleNamespace(header=types.SimpleNamespace(stamp=None, frame_id=""), name=[], position=[], velocity=[])
mock.msg_class = lambda name: (lambda: msg)
w.header = lambda m, stamp, frame: m
out = w.make("encoders", {"kind": "joint_state", "joints": ["left", "right"]}, None)
step = 2 * math.pi / 1024
assert out.position == [math.floor(1.0 / step) * step, -step], out.position
assert out.velocity == [], out.velocity
print("ok")
