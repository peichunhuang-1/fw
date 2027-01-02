"""fw scaffold: where a block's file goes, what it says, what stops the build, and that an existing file stays.

usage: check_fw_scaffold.py <fw> <scratch dir> <c++ compiler> <fw include dir>
"""

import json
import os
import pathlib
import re
import shutil
import subprocess
import sys

from checks import check, finish, ros_includes
from checks import compiles as compiled

fw, scratch, cxx, include = sys.argv[1:5]


def run(*args, cwd=None):
    return subprocess.run([fw, "scaffold", *args], cwd=cwd, capture_output=True, text=True, timeout=30)


def compiles(path, *more):
    return compiled(cxx, path, include, *more)


shutil.rmtree(scratch, ignore_errors=True)
project = os.path.join(scratch, "project")
os.makedirs(os.path.join(project, "graphs"))
open(os.path.join(project, "package.xml"), "w").close()
graphs = os.path.join(project, "graphs")

# Every type known: it compiles as it is, so the registration is real
r = run("dbl", "--kind", "algorithm", "--input", "x=fw/int32", "--output", "y=fw/float64", cwd=graphs)
path = os.path.join(project, "algorithms", "dbl", "dbl.cpp")
check(r.returncode == 0 and path in r.stdout, f"written from a folder of the project: {r.stdout} {r.stderr}")
check("warning" not in r.stderr, f"every type known: no warning: {r.stderr}")
text = pathlib.Path(path).read_text()
check('INPUTS(("x", std::int32_t, trigger))' in text and 'OUTPUTS(("y", double))' in text, text)
check("void dbl(const std::int32_t& x, double& y)" in text, text)
ok, err = compiles(path)
check(ok, "an algorithm with known types compiles: " + err)

r = run("source", "--kind", "driver", "--output", "n=fw/int32", "--root", project)
path = os.path.join(project, "drivers", "source", "source.cpp")
check(r.returncode == 0 and os.path.exists(path), f"the driver's folder is its name: {r.stderr}")
ok, err = compiles(path)
check(ok, "a driver with known types compiles: " + err)

# An existing file stays
pathlib.Path(path).write_text("mine\n")
r = run("source", "--kind", "driver", "--output", "n=fw/int32", "--root", project)
check(
    r.returncode == 1 and "exists" in r.stderr and pathlib.Path(path).read_text() == "mine\n",
    f"an existing file stays: {r.stderr}",
)

# What it cannot know does not compile, and says what it was
r = run("custom", "--kind", "algorithm", "--input", "x=sample/Counts", "--output", "y", "--root", project)
path = os.path.join(project, "algorithms", "custom", "custom.cpp")
text = pathlib.Path(path).read_text()
check("TODO_sample_Counts" in text and "TODO_type" in text, text)
# ... and says so as it writes it, with flags as with a spec
check(
    "warning: fw cannot name sample/Counts" in r.stderr and "warning: 'y' is given no type" in r.stderr,
    f"an unknown type and a missing one are warned of: {r.stderr}",
)
ok, err = compiles(path)
check(not ok and "TODO_sample_Counts" in err, "an unknown type stops the build")

# Which of several inputs starts the block is its design, and so is how a resource is used
r = run(
    "many",
    "--kind",
    "algorithm",
    "--input",
    "a=fw/int32",
    "--input",
    "b=fw/int32",
    "--resource",
    "r=fw/int32",
    "--root",
    project,
)
path = os.path.join(project, "algorithms", "many", "many.cpp")
text = pathlib.Path(path).read_text()
check(
    text.count("TODO_trigger_or_latest") == 2
    and "TODO_read_or_write" in text
    and "TODO_Read_or_Write<std::int32_t> r" in text,
    text,
)
check(
    "'a' is given no role" in r.stderr and "'b' is given no role" in r.stderr and "'r' is given no access" in r.stderr,
    f"roles and access to decide are warned of: {r.stderr}",
)
check(not compiles(path)[0], "several inputs stop the build until they are decided")

# Nothing starts it: a period, not given
r = run("timed", "--kind", "algorithm", "--output", "y=fw/int32", "--root", project)
path = os.path.join(project, "algorithms", "timed", "timed.cpp")
check("warning: nothing starts it" in r.stderr, f"a missing period is warned of: {r.stderr}")
check("PERIOD(TODO_period)" in pathlib.Path(path).read_text(), "no input: a period to fill in")
check(not compiles(path)[0], "a missing period stops the build")

# A .msg type is named, its header included and what it needs said
run(
    "imu",
    "--kind",
    "algorithm",
    "--input",
    "m=sensor_msgs/msg/PointCloud2",
    "--output",
    "t=tf2_msgs/msg/TFMessage",
    "--root",
    project,
)
text = pathlib.Path(project, "algorithms", "imu", "imu.cpp").read_text()
check("#include <sensor_msgs/msg/point_cloud2.hpp>" in text and "#include <tf2_msgs/msg/tf_message.hpp>" in text, text)
check("const sensor_msgs::msg::PointCloud2& m" in text and "tf2_msgs::msg::TFMessage& t" in text, text)
check("find_package() of sensor_msgs, tf2_msgs" in text and "${tf2_msgs_TARGETS}" in text, text)
# Not a message: an unknown type, whatever it looks like
run("srv", "--kind", "algorithm", "--input", "m=a/srv/B_Request", "--root", project)
check(
    "TODO_a_srv_B_Request" in pathlib.Path(project, "algorithms", "srv", "srv.cpp").read_text(),
    "a /srv/ type is not guessed",
)

# An fw message type is named as fw::, with the header of its package and what it needs said
r = run(
    "fused",
    "--kind",
    "algorithm",
    "--class",
    "--input",
    "imu=fw/Imu",
    "--input",
    "tick=fw/Empty",
    "--output",
    "pose=fw/PoseWithCovarianceStamped",
    "--root",
    project,
)
text = pathlib.Path(project, "algorithms", "fused", "fused.cpp").read_text()
check(
    '#include "fw/ros/msgs/sensor.hpp"' in text
    and '#include "fw/ros/msgs/std.hpp"' in text
    and '#include "fw/ros/msgs/geometry.hpp"' in text,
    text,
)
check(
    "void on_imu(const fw::Imu& imu, fw::Optional<fw::PoseWithCovarianceStamped>& pose)" in text
    and 'ON(("tick", fw::Empty, trigger)' in text,
    text,
)
check(
    "find_package() of sensor_msgs, std_msgs, geometry_msgs" in text
    and "LIBRARIES fw::ros ${sensor_msgs_TARGETS}" in text
    and "fw::image" not in text,
    text,
)
# Each header once, however many of its types
run("twice", "--kind", "algorithm", "--input", "a=fw/Imu", "--input", "b=fw/LaserScan", "--root", project)
text = pathlib.Path(project, "algorithms", "twice", "twice.cpp").read_text()
check(text.count('#include "fw/ros/msgs/sensor.hpp"') == 1 and "of sensor_msgs and" in text, text)
# fw::Image links fw::image as well
run("view", "--kind", "algorithm", "--input", "image=fw/Image", "--root", project)
text = pathlib.Path(project, "algorithms", "view", "view.cpp").read_text()
check(
    '#include "fw/ros/msgs/image.hpp"' in text
    and "const fw::Image& image" in text
    and "LIBRARIES fw::ros fw::image ${sensor_msgs_TARGETS}" in text,
    text,
)
# fw::TfBuffer, from the built-in tf_buffer: its header, and fw::tf, which brings fw::ros with it
run(
    "look",
    "--kind",
    "algorithm",
    "--input",
    "tf=fw/TfBuffer:latest",
    "--input",
    "tick=fw/Empty:trigger",
    "--root",
    project,
)
text = pathlib.Path(project, "algorithms", "look", "look.cpp").read_text()
check(
    '#include "fw/ros/tf.hpp"' in text
    and "const fw::TfBuffer& tf" in text
    and "LIBRARIES fw::ros fw::tf ${std_msgs_TARGETS}" in text
    and "TODO_" not in text,
    text,
)
run("look_only", "--kind", "algorithm", "--input", "tf=fw/TfBuffer", "--root", project)
text = pathlib.Path(project, "algorithms", "look_only", "look_only.cpp").read_text()
check("// CMakeLists.txt needs fw_add_blocks(LIBRARIES fw::tf).\n" in text, text)
# Case tells them apart: fw/int32 is a plain int, fw/Int32 the message. An fw/ name it does not know is not guessed
run(
    "cases",
    "--kind",
    "algorithm",
    "--input",
    "a=fw/int32",
    "--input",
    "b=fw/Int32",
    "--input",
    "c=fw/Nope",
    "--root",
    project,
)
text = pathlib.Path(project, "algorithms", "cases", "cases.cpp").read_text()
check(
    "const std::int32_t& a" in text
    and "const fw::Int32& b" in text
    and "const TODO_fw_Nope& c" in text
    and "fw::Nope" not in text,
    text,
)

# The table in tools/fw/scaffold.cpp (fw_messages) has every port type the headers declare, in the right header and package
found = 0
msgs = os.path.join(include, "fw", "ros", "msgs")
for header in sorted(os.listdir(msgs)):
    source = pathlib.Path(msgs, header).read_text()
    declared = re.findall(r"^FW_ROS_(?:STAMPED_)?MESSAGE\((\w+),\s*(\w+)::msg::", source, re.M)
    declared += [
        (n, p) for n, p in re.findall(r'^FW_REGISTER_TYPE\(fw::(\w+),\s*"fw/\w+",\s*(\w+)::msg::', source, re.M)
    ]
    if not declared:
        continue
    stem = header[: -len(".hpp")]
    args = [a for i, (n, _) in enumerate(declared) for a in ("--input", f"p{i}=fw/{n}")]
    r = run("table_" + stem, "--kind", "algorithm", *args, "--root", project)
    text = pathlib.Path(project, "algorithms", "table_" + stem, "table_" + stem + ".cpp").read_text()
    for i, (n, _) in enumerate(declared):
        found += 1
        check(f"const fw::{n}& p{i}" in text, f"fw/{n} of {header} is not in the scaffold's table")
    check(
        f'#include "fw/ros/msgs/{header}"' in text and text.count('#include "fw/ros/msgs/') == 1,
        f"{header}: the table names another header\n{text[:400]}",
    )
    packages = {p for _, p in declared}
    check(
        len(packages) == 1 and f"find_package() of {packages.pop()} and" in text,
        f"{header}: the table names another package",
    )
check(found > 80, f"the headers were read: {found} types")

# A driver's parameters
run("cam", "--kind", "driver", "--input", "params=x::Cam", "--output", "n=fw/int32", "--root", project)
text = pathlib.Path(project, "drivers", "cam", "cam.cpp").read_text()
check("PARAMS(TODO_x__Cam)" in text and "ctx.params<TODO_x__Cam>()" in text, text)

# --class: several trigger sources, one handler each, and it compiles as it is
r = run(
    "fusion",
    "--kind",
    "algorithm",
    "--class",
    "--input",
    "a=fw/int32",
    "--input",
    "b=fw/float64",
    "--output",
    "y=fw/float64",
    "--root",
    project,
)
path = os.path.join(project, "algorithms", "fusion", "fusion.cpp")
check(r.returncode == 0, f"a class is written: {r.stderr}")
text = pathlib.Path(path).read_text()
check("FW_REGISTER_ALGORITHM_CLASS(fusion," in text and "class fusion {" in text and "INPUTS(" not in text, text)
check(
    "void on_a(const std::int32_t& a, fw::Optional<double>& y)" in text
    and "void on_b(const double& b, fw::Optional<double>& y)" in text,
    text,
)
check(
    'ON(("a", std::int32_t, trigger), &fusion::on_a, EMITS("y"))' in text
    and 'ON(("b", double, trigger), &fusion::on_b, EMITS("y"))' in text,
    text,
)
ok, err = compiles(path)
check(ok, "a class with known types compiles: " + err)

# One input is a class too, and no output needs no EMITS
run("single", "--kind", "algorithm", "--class", "--input", "a=fw/int32", "--root", project)
path = os.path.join(project, "algorithms", "single", "single.cpp")
text = pathlib.Path(path).read_text()
check('ON(("a", std::int32_t, trigger), &single::on_a)' in text, text)
ok, err = compiles(path)
check(ok, "a class with one input and no output compiles: " + err)

# How a resource is used is still the block's design; decided, its parameter is in the place the registration wants
run(
    "mapper",
    "--kind",
    "algorithm",
    "--class",
    "--input",
    "a=fw/int32",
    "--input",
    "b=fw/int32",
    "--resource",
    "r=fw/int32",
    "--output",
    "y=fw/int32",
    "--root",
    project,
)
path = os.path.join(project, "algorithms", "mapper", "mapper.cpp")
text = pathlib.Path(path).read_text()
check(text.count('USES("r")') == 2 and "TODO_read_or_write" in text, text)
check(not compiles(path)[0], "an undecided resource stops the build")
pathlib.Path(path).write_text(text.replace("TODO_Read_or_Write", "fw::Read").replace("TODO_read_or_write", "read"))
ok, err = compiles(path)
check(ok, "a class with its resource decided compiles: " + err)


# Every role given: no TODO_ is left, and it compiles as it is
def written(name, *args, folder="algorithms"):
    r = run(name, *args, "--root", project)
    path = os.path.join(project, folder, name, name + ".cpp")
    check(r.returncode == 0, f"{name} is written: {r.stderr}")
    text = pathlib.Path(path).read_text() if os.path.exists(path) else ""
    check("TODO_" not in text and "stops the build" not in text, f"{name}: nothing is left to decide\n{text}")
    ok, err = compiles(path)
    check(ok, f"{name} compiles as it is: {err}\n{text}")
    return text


text = written(
    "roles",
    "--kind",
    "algorithm",
    "--input",
    "a=fw/int32:trigger",
    "--input",
    "g=fw/float64:latest",
    "--resource",
    "r=fw/int32:read",
    "--resource",
    "w=fw/float64:write",
    "--output",
    "y=fw/int32",
)
check(
    'INPUTS(("a", std::int32_t, trigger), ("g", double, latest))' in text
    and 'RESOURCES(("r", std::int32_t, read), ("w", double, write))' in text,
    text,
)
check(
    "void roles(const std::int32_t& a, const double& g, fw::Read<std::int32_t> r, fw::Write<double> w, std::int32_t& y)"
    in text,
    text,
)
text = written(
    "paired",
    "--kind",
    "algorithm",
    "--input",
    "a=fw/int32:sync",
    "--input",
    "b=fw/float64:sync",
    "--input",
    "k=fw/bool:latest",
    "--output",
    "y=fw/int32",
)
check('("a", std::int32_t, sync), ("b", double, sync), ("k", bool, latest)' in text, text)
text = written(
    "polled", "--kind", "algorithm", "--input", "k=fw/bool:latest", "--period", "50ms", "--output", "y=fw/int32"
)
check(
    'INPUTS(("k", bool, latest)),\n    PERIOD(std::chrono::milliseconds(50))' in text and "#include <chrono>" in text,
    text,
)
text = written("clock", "--kind", "algorithm", "--period", "2s", "--output", "y=fw/int32")
check("PERIOD(std::chrono::seconds(2))" in text and "void clock(std::int32_t& y)" in text, text)
text = written("tick", "--kind", "driver", "--period", "250us", "--output", "n=fw/int32", folder="drivers")
check("ctx.sleep_period(std::chrono::microseconds(250))" in text, text)
# An algorithm that writes a device (an actuator): an :device output makes it a class with an ON per command,
# ON_EMERGENCY, WATCHDOG and a SAFE_STOP that EMITS the :device outputs only; algorithms/<name>/
text = written(
    "wheels",
    "--kind",
    "algorithm",
    "--input",
    "cmd=fw/float64",
    "--input",
    "trim=fw/float64:trigger",
    "--input",
    "k=fw/bool:latest",
    "--emergency",
    "estop=fw/bool",
    "--watchdog",
    "cmd=200ms",
    "--resource",
    "bus=fw/int32:write",
    "--output",
    "out=fw/float64:device",
    "--output",
    "seen=fw/int32",
)
shared = "const bool& k, fw::Write<std::int32_t> bus"
check(
    f"void on_cmd(const double& cmd, {shared}, fw::Optional<double>& out, fw::Optional<std::int32_t>& seen)" in text
    and f"void on_trim(const double& trim, {shared}, fw::Optional<double>& out, fw::Optional<std::int32_t>& seen)"
    in text,
    text,
)
check(f"bool on_estop(const bool& estop, {shared})" in text and "return false;" in text, text)
check(
    "void safe_stop(fw::StopReason why, fw::Optional<const bool&> k, fw::Write<std::int32_t> bus, "
    "fw::Optional<double>& out)" in text,
    text,
)
check(
    "FW_REGISTER_ALGORITHM_CLASS(wheels" in text
    and 'INPUTS(("k", bool, latest))' in text
    and 'OUTPUTS(("out", double), ("seen", std::int32_t))' in text
    and 'ON(("cmd", double, trigger), &wheels::on_cmd, USES("k", "bus"), EMITS("out", "seen"))' in text
    and 'ON_EMERGENCY(("estop", bool, trigger), &wheels::on_estop, USES("k", "bus"))' in text
    and 'SAFE_STOP(&wheels::safe_stop, USES("k", "bus"), EMITS("out"))' in text
    and 'WATCHDOG("cmd", std::chrono::milliseconds(200))' in text,
    text,
)
text = written("lamp", "--kind", "algorithm", "--input", "on=fw/bool", "--output", "level=fw/int32:device")
check(
    "void safe_stop(fw::StopReason why, fw::Optional<std::int32_t>& level)" in text
    and "WATCHDOG" not in text
    and "#include <chrono>" not in text,
    text,
)
for args, said in [
    (["--period", "10ms"], "always a class"),
    (["--class"], "always a class"),
    (["--watchdog", "k=10ms"], "--watchdog k: watches a command"),
    (["--watchdog", "cmd=fast"], "a whole number above 0"),
    (["--watchdog", "cmd"], "as cmd=200ms"),
]:
    r = run(
        "bad_eff",
        "--kind",
        "algorithm",
        "--input",
        "cmd=fw/float64",
        "--input",
        "k=fw/bool:latest",
        "--output",
        "y=fw/int32:device",
        *args,
        "--root",
        project,
    )
    check(r.returncode == 1 and said in r.stderr, f"device writer {args}: {r.stderr}")
r = run(
    "bad_eff", "--kind", "algorithm", "--input", "k=fw/bool:latest", "--output", "y=fw/int32:device", "--root", project
)
check(r.returncode == 1 and "needs a command" in r.stderr, "a device writer without a command: " + r.stderr)
for args, said in [
    (["--input", "x=fw/int32", "--emergency", "e=fw/bool"], ":device"),
    (["--input", "x=fw/int32", "--watchdog", "x=10ms"], ":device"),
    (["--input", "x=fw/int32", "--output", "y=fw/int32:write"], "an output is :device"),
]:
    r = run("bad_alg", "--kind", "algorithm", *args, "--root", project)
    check(r.returncode == 1 and said in r.stderr, f"algorithm {args}: {r.stderr}")
r = run("bad_drv", "--kind", "driver", "--output", "y=fw/int32:device", "--root", project)
check(r.returncode == 1 and "an algorithm's output" in r.stderr, ":device on a driver: " + r.stderr)
r = run("bad_kind", "--kind", "actuator", "--input", "x=fw/int32", "--output", "y=fw/int32", "--root", project)
check(r.returncode != 0, "--kind actuator is gone: an algorithm with an :device output")
# A device: a class; ON_READ emits its outputs, an ON per trigger input writes, latest inputs open it; devices/<name>/
text = written(
    "enc",
    "--kind",
    "device",
    "--input",
    "k=fw/bool:latest",
    "--input",
    "cmd=fw/float64",
    "--output",
    "angle=fw/float64",
    "--period",
    "2ms",
    folder="devices",
)
check(
    "void open(const bool& k)" in text
    and "void read(fw::ReadContext& ctx)" in text
    and 'ctx.emit("angle", value, ctx.now());' in text
    and "void write_cmd(const double& cmd)" in text
    and "FW_REGISTER_DEVICE(enc" in text
    and 'INPUTS(("k", bool, latest))' in text
    and 'OUTPUTS(("angle", double))' in text
    and "ON_READ(&enc::read)" in text
    and 'ON(("cmd", double, trigger), &enc::write_cmd)' in text
    and 'ON_CONFIGURE(&enc::open, USES("k"))' in text
    and "ON_CLEANUP(&enc::close)" in text
    and "PERIOD(std::chrono::milliseconds(2))" in text,
    text,
)
r = run("imu", "--kind", "device", "--output", "v=fw/float64", "--root", project)
check(r.returncode == 0 and "it has no PERIOD" in r.stdout, "a device without a period says how it is run: " + r.stdout)
path = os.path.join(project, "devices", "imu", "imu.cpp")
text = pathlib.Path(path).read_text() if os.path.exists(path) else ""
ok, err = compiles(path)
check(
    ok and "FW_REGISTER_DEVICE(imu" in text and "ON_CONFIGURE(&imu::open)" in text and "PERIOD" not in text,
    "a device that only reads: " + err + text,
)
text = written("valve", "--kind", "device", "--input", "open=fw/bool", folder="devices")
check(
    "ON_READ" not in text and "OUTPUTS" not in text and 'ON(("open", bool, trigger), &valve::write_open)' in text, text
)
for args, said in [
    ([], "a device reads (--output), writes"),
    (["--input", "x=fw/int32:sync", "--output", "y=fw/int32"], "is a trigger input"),
    (["--output", "y=fw/int32", "--class"], "a device is always a class"),
    (["--output", "y=fw/int32", "--resource", "r=fw/int32:write"], "a device has no resources"),
    (["--input", "x=fw/int32", "--period", "5ms"], "--period is how often a device reads"),
]:
    r = run("bad_dev", "--kind", "device", *args, "--root", project)
    check(r.returncode == 1 and said in r.stderr, f"device {args}: {r.stderr}")
# A class: a handler per trigger, one for the sync group and one for the timer, each with every latest and resource
text = written(
    "hub",
    "--kind",
    "algorithm",
    "--class",
    "--input",
    "a=fw/int32",
    "--input",
    "b=fw/float64:trigger",
    "--input",
    "s=fw/int32:sync",
    "--input",
    "t=fw/int32:sync",
    "--input",
    "k=fw/bool:latest",
    "--resource",
    "r=fw/int32:read",
    "--resource",
    "w=fw/int32:write",
    "--period",
    "20ms",
    "--output",
    "y=fw/int32",
)
shared = "const bool& k, fw::Read<std::int32_t> r, fw::Write<std::int32_t> w, fw::Optional<std::int32_t>& y"
check(f"void on_a(const std::int32_t& a, {shared})" in text and f"void on_b(const double& b, {shared})" in text, text)
check(
    f"void on_synced(const std::int32_t& s, const std::int32_t& t, {shared})" in text
    and f"void on_period({shared})" in text,
    text,
)
tail = 'USES("k", "r", "w"), EMITS("y"))'
check(
    'ON_SYNC((("s", std::int32_t), ("t", std::int32_t)), &hub::on_synced, ' + tail in text
    and "ON_PERIOD(std::chrono::milliseconds(20), &hub::on_period, " + tail in text
    and 'ON(("a", std::int32_t, trigger), &hub::on_a, ' + tail in text
    and 'INPUTS(("k", bool, latest))' in text,
    text,
)
written("timer", "--kind", "algorithm", "--class", "--input", "k=fw/bool:latest", "--period", "1s")
# BT leaves: resources read or write
text = written(
    "bt_rw",
    "--kind",
    "bt_action",
    "--input",
    "x=fw/int32:latest",
    "--resource",
    "m=fw/int32:write",
    "--resource",
    "n=fw/int32:read",
    "--output",
    "o=fw/int32",
)
check("fw::Write<std::int32_t> m, fw::Read<std::int32_t> n" in text, text)
written("bt_look", "--kind", "bt_condition", "--input", "x=fw/int32", "--resource", "m=fw/int32:read")
written(
    "bt_long",
    "--kind",
    "bt_stateful",
    "--input",
    "x=fw/int32",
    "--resource",
    "m=fw/int32:write",
    "--output",
    "o=fw/int32",
)
written("bt_cls", "--kind", "bt_action", "--class", "--resource", "m=fw/int32:read", "--inout", "c=fw/int32")
# What the tree editor's New block questions give: every input :latest, every resource read or write
written(
    "bt_q_cond", "--kind", "bt_condition", "--input", "x=fw/float64:latest", "--resource", "m=fw/int32:read", "--class"
)
written(
    "bt_q_long",
    "--kind",
    "bt_stateful",
    "--input",
    "g=fw/int32:latest",
    "--output",
    "o=fw/bool",
    "--inout",
    "c=fw/int32",
    "--resource",
    "m=fw/int32:read",
)
written("bt_q_none", "--kind", "bt_action")
# A type of this project's own: the header that declares it (fw types); one registered in a .cpp is not guessed
own = os.path.join(scratch, "own")
os.makedirs(os.path.join(own, "types"))
pathlib.Path(own, "package.xml").write_text('<package format="3"><name>demo</name></package>\n')
pathlib.Path(own, "types", "grid.hpp").write_text(
    '#pragma once\n#include "fw/fw.hpp"\nnamespace demo {\nstruct Grid {\n    int n = 0;\n};\n}  // namespace demo\n'
    'FW_REGISTER_TYPE(demo::Grid, "demo/Grid")\n'
)
prefix = os.path.join(scratch, "prefix")
os.makedirs(os.path.join(prefix, "share", "ament_index", "resource_index", "fw_blocks"))
open(os.path.join(prefix, "share", "ament_index", "resource_index", "fw_blocks", "demo"), "w").close()
os.makedirs(os.path.join(prefix, "share", "demo"))
json_types = [
    {"name": "demo/Grid", "wire": None, "cpp": "demo::Grid", "file": "types/grid.hpp", "enum": None},
    {"name": "demo/Tally", "wire": None, "cpp": "demo::Tally", "file": "algorithms/t/t.cpp", "enum": None},
    {"name": "demo::Gains", "wire": None, "cpp": None, "file": None, "enum": None},
]
# Parameters a built block uses: the manifest names no header for them, so the one that declares them is taken
os.makedirs(os.path.join(own, "params"))
pathlib.Path(own, "params", "gains.hpp").write_text(
    '#pragma once\n#include "fw/fw.hpp"\nnamespace demo {\nstruct Gains {\n    double k = 1.0;\n};\n}  // namespace demo\n'
    "FW_PARAMS(demo::Gains,\n          FIELD(k, DEFAULT(1.0)))\n"
)
pathlib.Path(prefix, "share", "demo", "fw_manifest.json").write_text(json.dumps({"libraries": [], "types": json_types}))
env = dict(os.environ, AMENT_PREFIX_PATH=prefix)
r = subprocess.run(
    [
        fw,
        "scaffold",
        "mapper",
        "--kind",
        "algorithm",
        "--input",
        "g=demo/Grid:trigger",
        "--input",
        "t=demo/Tally:latest",
        "--output",
        "o=demo/Grid",
        "--root",
        own,
    ],
    capture_output=True,
    text=True,
    timeout=30,
    env=env,
)
path = os.path.join(own, "algorithms", "mapper", "mapper.cpp")
text = pathlib.Path(path).read_text() if r.returncode == 0 else r.stderr
check(text.count('#include "types/grid.hpp"') == 1 and "const demo::Grid& g" in text and "demo::Grid& o" in text, text)
check(
    "const TODO_demo_Tally& t" in text and "stops the build" in text, "a type registered in a .cpp: no header\n" + text
)
pathlib.Path(path).write_text(text.replace("TODO_demo_Tally", "int"))
ok, err = compiles(path, own)
check(ok, "the project's own header is on the include path: " + err)
listed = json.loads(
    subprocess.run([fw, "types", "--json", "--root", own], capture_output=True, text=True, timeout=30, env=env).stdout
)["types"]
gains = [t for t in listed if t["id"] == "demo::Gains"]
check(
    len(gains) == 1
    and gains[0]["group"] == "demo"
    and gains[0]["cpp"] == "demo::Gains"
    and gains[0]["header"] == "params/gains.hpp",
    str(gains),
)
r = subprocess.run(
    [fw, "scaffold", "tuned", "--kind", "driver", "--input", "params=demo::Gains", "--root", own],
    capture_output=True,
    text=True,
    timeout=30,
    env=env,
)
path = os.path.join(own, "drivers", "tuned", "tuned.cpp")
text = pathlib.Path(path).read_text() if r.returncode == 0 else r.stderr
check(
    '#include "params/gains.hpp"' in text and "PARAMS(demo::Gains)" in text and "TODO_" not in text,
    "built parameters keep their header:\n" + text,
)
ok, err = compiles(path, own)
check(ok, "a driver of built parameters compiles: " + err)

# What cannot be
before = sorted(os.listdir(os.path.join(project, "algorithms")))
for args, why in [
    (["a/b", "--kind", "algorithm"], "cannot be a block's name"),
    (["1a", "--kind", "algorithm"], "cannot be a block's name"),
    (["a", "--kind", "algorithm", "--input", "x-y"], "cannot be a port's name"),
    (["a", "--kind", "algorithm", "--input", "x", "--input", "x=fw/int32"], "given twice"),
    (["a", "--kind", "algorithm", "--input", "v", "--output", "v"], "given twice"),
    (["a", "--kind", "driver", "--input", "x"], "only input is 'params'"),
    (["a", "--kind", "driver", "--resource", "r"], "no resources"),
    (["a", "--kind", "driver", "--class", "--output", "y"], "--class is for an algorithm"),
    (["a", "--kind", "algorithm", "--class", "--output", "y"], "--class gives each --input a handler"),
    (["a", "--kind", "algorithm", "--class", "--input", "k:latest"], "--class gives each --input a handler"),
    (["a", "--kind", "algorithm", "--input", "x=fw/int32:push"], "an input is trigger, latest or sync"),
    (["a", "--kind", "algorithm", "--resource", "r=fw/int32:rw"], "a resource is read or write"),
    (["a", "--kind", "algorithm", "--input", "x", "--output", "y:latest"], "an output is :device"),
    (["a", "--kind", "algorithm", "--inout", "y:read"], "only an input, an output or a resource"),
    (["a", "--kind", "algorithm", "--input", "x:sync", "--input", "y:latest"], "give two or more"),
    (["a", "--kind", "algorithm", "--input", "x:trigger", "--input", "y:trigger"], "2 things start it"),
    (["a", "--kind", "algorithm", "--input", "x:sync", "--input", "y:sync", "--period", "1s"], "2 things start it"),
    (["a", "--kind", "algorithm", "--input", "x", "--period", "1s"], "2 things start it"),
    (["a", "--kind", "algorithm", "--input", "x", "--input", "y", "--period", "1s"], "give its inputs :latest"),
    (["a", "--kind", "algorithm", "--class", "--input", "period", "--period", "1s"], "on_period is the timer's"),
    (
        ["a", "--kind", "algorithm", "--class", "--input", "synced", "--input", "p:sync", "--input", "q:sync"],
        "on_synced is the sync group's",
    ),
    (["a", "--kind", "algorithm", "--period", "100"], "a whole number above 0"),
    (["a", "--kind", "algorithm", "--period", "0ms"], "a whole number above 0"),
    (["a", "--kind", "algorithm", "--period", "1.5s"], "a whole number above 0"),
    (["a", "--kind", "driver", "--input", "params:latest"], "reads them when it wants"),
    (["a", "--kind", "bt_action", "--input", "x:trigger"], "a BT leaf's inputs are latest"),
    (["a", "--kind", "bt_action", "--period", "1s"], "ticked by its tree"),
    (["a", "--kind", "bt_condition", "--resource", "m:write"], "a condition writes nothing"),
]:
    r = run(*args, "--root", project)
    check(r.returncode == 1 and why in r.stderr, f"{args}: {r.stderr}")
check(r.returncode != 0 and run("a", "--root", project).returncode == 2, "a kind is required")
check(sorted(os.listdir(os.path.join(project, "algorithms"))) == before, "nothing was written by what was refused")
outside = os.path.join(scratch, "outside")
os.makedirs(outside)
r = run("a", "--kind", "algorithm", cwd=outside)
check(r.returncode == 1 and "package.xml" in r.stderr, f"no project: {r.stderr}")

# ---- What the file needs of the build is added to CMakeLists.txt and package.xml ----
NEW_CMAKE = """cmake_minimum_required(VERSION 3.16)
project(deps LANGUAGES C CXX)

find_package(ament_cmake REQUIRED)
find_package(fw REQUIRED)

# fw_add_blocks(LIBRARIES fw::ros ${sensor_msgs_TARGETS}) after find_package(sensor_msgs REQUIRED)
fw_add_blocks()

ament_package()
"""
NEW_XML = """<?xml version="1.0"?>
<package format="3">
  <name>deps</name>

  <buildtool_depend>ament_cmake</buildtool_depend>

  <export>
    <build_type>ament_cmake</build_type>
  </export>
</package>
"""


def deps_project(cmake=NEW_CMAKE, xml=NEW_XML):
    root = os.path.join(scratch, "deps")
    shutil.rmtree(root, ignore_errors=True)
    os.makedirs(root)
    pathlib.Path(root, "CMakeLists.txt").write_text(cmake)
    pathlib.Path(root, "package.xml").write_text(xml)
    return root


def both(root):
    return pathlib.Path(root, "CMakeLists.txt").read_text(), pathlib.Path(root, "package.xml").read_text()


# As fw new writes them: found, linked and depended on, and the file no longer says what it needs
root = deps_project()
r = run("limit", "--kind", "algorithm", "--input", "cmd=fw/Twist", "--output", "out=fw/Twist", "--root", root)
cmake, xml = both(root)
check("find_package(fw REQUIRED)\nfind_package(geometry_msgs REQUIRED)\n" in cmake, cmake)
check("\nfw_add_blocks(LIBRARIES fw::ros ${geometry_msgs_TARGETS})\n" in cmake, cmake)
check("# fw_add_blocks(LIBRARIES fw::ros ${sensor_msgs_TARGETS}) after" in cmake, "a comment is not the call: " + cmake)
check("  <buildtool_depend>ament_cmake</buildtool_depend>\n  <depend>geometry_msgs</depend>\n" in xml, xml)
check(
    "fw scaffold: CMakeLists.txt: added find_package(geometry_msgs REQUIRED)" in r.stdout
    and "fw scaffold: CMakeLists.txt: added ${geometry_msgs_TARGETS} to fw_add_blocks(LIBRARIES)" in r.stdout
    and "fw scaffold: package.xml: added <depend>geometry_msgs</depend>" in r.stdout,
    r.stdout,
)
text = pathlib.Path(root, "algorithms", "limit", "limit.cpp").read_text()
check("CMakeLists.txt needs" not in text and "package.xml needs" not in text, text)
check(text.startswith("// limit: written by fw scaffold.\n"), text)

# A second block of the same packages changes nothing; one of another adds only that
before = both(root)
r = run("limit2", "--kind", "algorithm", "--input", "cmd=fw/Twist", "--root", root)
check(both(root) == before and "added" not in r.stdout, "nothing is added twice: " + r.stdout)
r = run(
    "scan",
    "--kind",
    "algorithm",
    "--input",
    "img=fw/Image",
    "--input",
    "s=nav_msgs/msg/Odometry:latest",
    "--root",
    root,
)
cmake, xml = both(root)
check(
    "find_package(geometry_msgs REQUIRED)\nfind_package(sensor_msgs REQUIRED)\nfind_package(nav_msgs REQUIRED)\n"
    in cmake,
    cmake,
)
check(
    "fw_add_blocks(LIBRARIES fw::ros ${geometry_msgs_TARGETS} fw::image ${sensor_msgs_TARGETS} ${nav_msgs_TARGETS})"
    in cmake,
    cmake,
)
check("  <depend>geometry_msgs</depend>\n  <depend>sensor_msgs</depend>\n  <depend>nav_msgs</depend>\n" in xml, xml)
check(cmake.count("fw::ros") == 2 and cmake.count("find_package(geometry_msgs") == 1, cmake)  # once in the comment
# fw::TfBuffer: fw::tf only, no package to find or depend on
before_xml = xml
r = run("lookup", "--kind", "algorithm", "--input", "tf=fw/TfBuffer", "--root", root)
cmake, xml = both(root)
check("${nav_msgs_TARGETS} fw::tf)" in cmake and xml == before_xml, cmake)
check("fw scaffold: CMakeLists.txt: added fw::tf to fw_add_blocks(LIBRARIES)" in r.stdout, r.stdout)
text = pathlib.Path(root, "algorithms", "lookup", "lookup.cpp").read_text()
check("CMakeLists.txt needs" not in text, text)

# Libraries on lines of their own stay so, with the other arguments where they were
root = deps_project(
    NEW_CMAKE.replace(
        "fw_add_blocks()", "fw_add_blocks(\n  LIBRARIES\n    fw::ros\n    ${std_msgs_TARGETS}\n  PACKAGE deps)"
    ).replace("find_package(fw REQUIRED)", "find_package(fw REQUIRED)\nfind_package(std_msgs REQUIRED)"),
    NEW_XML.replace("  <export>", "  <depend>fw</depend>\n  <build_depend>std_msgs</build_depend>\n\n  <export>"),
)
r = run("lines", "--kind", "algorithm", "--input", "a=fw/Imu", "--input", "b=fw/String:latest", "--root", root)
cmake, xml = both(root)
check(
    "fw_add_blocks(\n  LIBRARIES\n    fw::ros\n    ${std_msgs_TARGETS}\n    ${sensor_msgs_TARGETS}\n  PACKAGE deps)"
    in cmake,
    cmake,
)
check(
    "find_package(std_msgs REQUIRED)\nfind_package(sensor_msgs REQUIRED)\n" in cmake
    and cmake.count("find_package(std_msgs") == 1,
    cmake,
)
check(
    "  <build_depend>std_msgs</build_depend>\n  <depend>sensor_msgs</depend>\n" in xml and xml.count("std_msgs") == 1,
    xml,
)

# A CMakeLists.txt it does not know its way in is left as it is, and the file says what it needs as before
ODD = NEW_CMAKE.replace("fw_add_blocks()", "my_blocks()")
root = deps_project(ODD)
r = run("odd", "--kind", "algorithm", "--input", "cmd=fw/Twist", "--root", root)
cmake, xml = both(root)
check(cmake == ODD and "CMakeLists.txt was not changed: it has no fw_add_blocks() call" in r.stdout, r.stdout + cmake)
check("<depend>geometry_msgs</depend>" in xml, "package.xml is changed all the same: " + xml)
text = pathlib.Path(root, "algorithms", "odd", "odd.cpp").read_text()
check("CMakeLists.txt needs find_package() of geometry_msgs" in text, text)

# The package's own messages are more than a line to add: said, when nothing generates them
root = deps_project()
r = run("mine", "--kind", "algorithm", "--input", "g=deps/msg/Grid", "--root", root)
check(both(root) == (NEW_CMAKE, NEW_XML), "nothing is added for its own messages")
check("for deps's own messages: it has no rosidl_generate_interfaces()" in r.stdout, r.stdout)
check(
    "CMakeLists.txt needs" in pathlib.Path(root, "algorithms", "mine", "mine.cpp").read_text(), "and the file says so"
)

# ---- --kind params / type: a struct of the project with what declares it; fw types lists it before any build ----
root = deps_project()
r = run(
    "EkfParams",
    "--kind",
    "params",
    "--field",
    "q_pos:double=0.01",
    "--field",
    "loop_every:int=40",
    "--field",
    'frame:string=a "b"',
    "--field",
    "draw:bool=false",
    "--field",
    "gain:double",
    "--field",
    "whole:double=3",
    "--root",
    root,
)
path = os.path.join(root, "params", "ekf_params.hpp")
check(
    r.returncode == 0 and "wrote " + path in r.stdout and "its type is deps::EkfParams" in r.stdout, r.stdout + r.stderr
)
text = pathlib.Path(path).read_text() if os.path.exists(path) else ""
check(
    "namespace deps {" in text
    and '    double q_pos = 0.01;\n    int loop_every = 40;\n    std::string frame = "a \\"b\\"";\n'
    "    bool draw = false;\n    double gain = 0;  // no DEFAULT: the file must give it\n    double whole = 3.0;\n"
    in text,
    text,
)
check(
    "FW_PARAMS(deps::EkfParams,\n          FIELD(q_pos, DEFAULT(0.01)),\n          FIELD(loop_every, DEFAULT(40)),\n"
    '          FIELD(frame, DEFAULT("a \\"b\\"")),\n          FIELD(draw, DEFAULT(false)),\n          FIELD(gain),\n'
    "          FIELD(whole, DEFAULT(3.0)))\n" in text,
    text,
)
ok, err = compiles(path)
check(ok, "the params header compiles as it is: " + err)
check(both(root) == (NEW_CMAKE, NEW_XML), "a header needs nothing of the build's files")

r = run("Goal", "--kind", "type", "--field", "x:double=0", "--field", "label:string", "--root", root)
path = os.path.join(root, "types", "goal.hpp")
text = pathlib.Path(path).read_text() if os.path.exists(path) else ""
check(r.returncode == 0 and "its type is deps/Goal" in r.stdout, r.stdout + r.stderr)
check(
    "struct Goal {\n    double x = 0.0;\n    std::string label;\n};" in text
    and 'FW_REGISTER_TYPE(deps::Goal, "deps/Goal")' in text,
    text,
)
ok, err = compiles(path)
check(ok, "the type header compiles as it is: " + err)
r = run("Empty", "--kind", "type", "--root", root)
ok, err = compiles(os.path.join(root, "types", "empty.hpp"))
check(r.returncode == 0 and ok, "a struct with no field yet compiles: " + r.stderr + err)
r = run("NoFields", "--kind", "params", "--root", root)
ok, err = compiles(os.path.join(root, "params", "no_fields.hpp"))
check(r.returncode == 0 and ok, "parameters with no field yet compile: " + r.stderr + err)

# What is there stays, by its file or by its type
r = run("Goal", "--kind", "type", "--root", root)
check(r.returncode == 1 and "there is a deps/Goal already (types/goal.hpp)" in r.stderr, r.stderr)
r = run("EkfParams", "--kind", "params", "--root", root)
check(r.returncode == 1 and "there is a deps::EkfParams already" in r.stderr, r.stderr)
for args, said in [
    (["--field", "x:float=1"], "its type is bool, int, double or string"),
    (["--field", "x"], "its type is bool, int, double or string"),
    (["--field", "9x:int"], "cannot be a field's name"),
    (["--field", "x:int=1.5"], "an int is a whole number"),
    (["--field", "x:double=1e3"], "a double is a decimal number"),
    (["--field", "x:bool=yes"], "a bool is true or false"),
    (["--field", "x:int", "--field", "x:int"], "is given twice"),
    (["--input", "a=fw/Imu"], "--input is a block's; --kind params takes --field"),
]:
    r = run("Bad", "--kind", "params", *args, "--root", root)
    check(
        r.returncode == 1 and said in r.stderr and not os.path.exists(os.path.join(root, "params", "bad.hpp")),
        f"{args}: {r.stderr}",
    )

# fw types has them before anything is built, and so a block's scaffold includes their headers and compiles
listed = json.loads(
    subprocess.run([fw, "types", "--json", "--root", root], capture_output=True, text=True, timeout=30).stdout
)["types"]
rows = {t["id"]: t for t in listed}
check(
    rows.get("deps::EkfParams", {}).get("header") == "params/ekf_params.hpp"
    and rows["deps::EkfParams"]["group"] == "deps (not built)",
    str(rows.get("deps::EkfParams")),
)
check(
    rows.get("deps/Goal", {}).get("cpp") == "deps::Goal" and rows["deps/Goal"]["wire"] is None,
    str(rows.get("deps/Goal")),
)
# fw's own that stay in the box: fw::TfBuffer with its header, so the editor's menu has it
check(
    rows.get("fw/TfBuffer", {}).get("cpp") == "fw::TfBuffer"
    and rows["fw/TfBuffer"]["header"] == "fw/ros/tf.hpp"
    and rows["fw/TfBuffer"]["wire"] is None
    and rows["fw/float64"]["header"] is None,
    str(rows.get("fw/TfBuffer")),
)
pathlib.Path(root, "types", "by_hand.hpp").write_text(
    '#pragma once\n// FW_REGISTER_TYPE(deps::Old, "deps/Old")\n  FW_REGISTER_TYPE(deps::Indented, "deps/Indented")\n'
    'FW_REGISTER_TYPE(deps::Hand, "deps/Hand", VIEW(x, y))\nFW_REGISTER_TYPE(deps::Broken\n'
    'FW_REGISTER_TYPE(deps::Wired, "deps/Wired", nav_msgs::msg::OccupancyGrid)\n'
    'FW_REGISTER_TYPE(deps::Folded, "deps/Folded",\n                 ::std_msgs::msg::Header)\n'
    'FW_REGISTER_TYPE(deps::Alias, "deps/Alias", GridMsg)\nFW_REGISTER_TYPE(deps::After, "deps/After")\n'
)
listed = json.loads(
    subprocess.run([fw, "types", "--json", "--root", root], capture_output=True, text=True, timeout=30).stdout
)["types"]
ids = [t["id"] for t in listed]
check(
    "deps/Hand" in ids and "deps/Old" not in ids and "deps/Indented" not in ids,
    "only a declaration that starts its line: " + str([i for i in ids if i.startswith("deps")]),
)
# What a declared type crosses boxes as is its third argument: a VIEW is not one, and one that is not a .msg name is as written
rows = {t["id"]: t["wire"] for t in listed}
check(
    [rows.get("deps/" + n, "-") for n in ("Hand", "Wired", "Folded", "Alias", "After")]
    == [None, "nav_msgs/msg/OccupancyGrid", "std_msgs/msg/Header", "GridMsg", None],
    "the wire of a declared type: " + str(rows),
)
os.remove(os.path.join(root, "types", "by_hand.hpp"))
# A robot's hardware (FW_HARDWARE) is there too, by its C++ name as parameters are
pathlib.Path(root, "params", "geometry.hpp").write_text(
    '#pragma once\n#include "fw/fw.hpp"\n\nnamespace deps {\nstruct Geometry {\n    double radius = 0;\n};\n}  // namespace deps\n\n'
    'FW_HARDWARE(deps::Geometry, FIELD(radius, UNIT("m"), DESC("the wheels\' radius")))\n'
)
listed = json.loads(
    subprocess.run([fw, "types", "--json", "--root", root], capture_output=True, text=True, timeout=30).stdout
)["types"]
row = next((t for t in listed if t["id"] == "deps::Geometry"), {})
check(
    row.get("cpp") == "deps::Geometry"
    and row.get("header") == "params/geometry.hpp"
    and row.get("group") == "deps (not built)"
    and row.get("wire") is None,
    "hardware before any build: " + str(row),
)
r = run(
    "user",
    "--kind",
    "algorithm",
    "--input",
    "goal=deps/Goal:trigger",
    "--input",
    "params=deps::EkfParams:latest",
    "--input",
    "hw=deps::Geometry:latest",
    "--root",
    root,
)
path = os.path.join(root, "algorithms", "user", "user.cpp")
text = pathlib.Path(path).read_text() if os.path.exists(path) else ""
check(
    r.returncode == 0
    and '#include "types/goal.hpp"' in text
    and '#include "params/ekf_params.hpp"' in text
    and '#include "params/geometry.hpp"' in text
    and "TODO_" not in text,
    r.stderr + text,
)
ok, err = compiles(path, root)
check(ok, "a block of the new struct and parameters compiles as it is: " + err + text)

# ---- --kind hardware: FW_HARDWARE, what an algorithm needs of the robot's hardware ----
r = run(
    "Chassis",
    "--kind",
    "hardware",
    "--field",
    "wheel_radius:double:mm",
    "--field",
    "max_speed:double:rad/s",
    "--field",
    "poles:int:1",
    "--field",
    "has_brake:bool",
    "--field",
    "model:string",
    "--root",
    root,
)
path = os.path.join(root, "params", "chassis.hpp")
text = pathlib.Path(path).read_text() if os.path.exists(path) else ""
check(
    r.returncode == 0
    and "wrote " + path in r.stdout
    and "its type is deps::Chassis; an input of it takes robot://<robot>/hardware only" in r.stdout,
    r.stdout + r.stderr,
)
check(
    "#include <string>" in text
    and "namespace deps {" in text
    and "struct Chassis {\n    double wheel_radius = 0;  // mm\n    double max_speed = 0;  // rad/s\n    int poles = 0;  // 1\n"
    "    bool has_brake = false;\n    std::string model;\n};"
    in text,
    text,
)
check(
    'FW_HARDWARE(deps::Chassis,\n          FIELD(wheel_radius, UNIT("mm")),\n          FIELD(max_speed, UNIT("rad/s")),\n'
    '          FIELD(poles, UNIT("1")),\n          FIELD(has_brake),\n          FIELD(model))\n'
    in text
    and "DEFAULT(" not in text,
    text,
)
# FW_HARDWARE's rules are static_asserts (fw/params.hpp): compiling is the check that the file keeps them
ok, err = compiles(path)
check(ok, "the hardware header compiles as it is: " + err)
check(both(root) == (NEW_CMAKE, NEW_XML), "a hardware header needs nothing of the build's files")
r = run("Late", "--field", "r:double:m", "--kind", "hardware", "--root", root)
check(
    r.returncode == 0 and 'FIELD(r, UNIT("m"))' in pathlib.Path(root, "params", "late.hpp").read_text(),
    "--kind after --field: " + r.stderr,
)
r = run("Bare", "--kind", "hardware", "--root", root)
ok, err = compiles(os.path.join(root, "params", "bare.hpp"))
check(r.returncode == 0 and ok, "hardware with no field yet compiles: " + r.stderr + err)
r = run("Chassis", "--kind", "hardware", "--root", root)
check(r.returncode == 1 and "there is a deps::Chassis already (params/chassis.hpp)" in r.stderr, r.stderr)
for args, said in [
    (["--field", "r:double:m=0.06"], "a FW_HARDWARE field has no default: its value comes from the robot"),
    (["--field", "r:double"], "a number of FW_HARDWARE names its unit, as r:double:m (the units: m, cm, mm"),
    (["--field", "n:int"], "a number of FW_HARDWARE names its unit, as n:int:m"),
    (["--field", "r:double:inch"], "there is no unit 'inch'; the units are m, cm, mm"),
    (["--field", "on:bool:m"], "UNIT applies to numbers, not to a bool or a string"),
    (["--field", "r:float:m"], "its type is int, double, bool or string"),
    (["--field", "r"], "its type is int, double, bool or string"),
    (["--field", "9r:double:m"], "cannot be a field's name"),
    (["--field", "r:double:m", "--field", "r:double:mm"], "is given twice"),
    (["--to", "sensor_msgs/msg/JointState"], "the robot's hardware does not cross as a message"),
    (["--input", "a=fw/Imu"], "--input is a block's; --kind hardware takes --field"),
]:
    r = run("BadHw", "--kind", "hardware", *args, "--root", root)
    check(
        r.returncode == 1 and said in r.stderr and not os.path.exists(os.path.join(root, "params", "bad_hw.hpp")),
        f"{args}: {r.stderr}",
    )
# fw types has it before a build, and a block that takes it compiles as it is
listed = json.loads(
    subprocess.run([fw, "types", "--json", "--root", root], capture_output=True, text=True, timeout=30).stdout
)["types"]
row = next((t for t in listed if t["id"] == "deps::Chassis"), {})
check(
    row.get("cpp") == "deps::Chassis"
    and row.get("header") == "params/chassis.hpp"
    and row.get("group") == "deps (not built)",
    "scaffolded hardware before any build: " + str(row),
)
r = run(
    "wheels",
    "--kind",
    "algorithm",
    "--input",
    "cmd=fw/float64:trigger",
    "--input",
    "hw=deps::Chassis:latest",
    "--output",
    "speed=fw/float64",
    "--root",
    root,
)
path = os.path.join(root, "algorithms", "wheels", "wheels.cpp")
text = pathlib.Path(path).read_text() if os.path.exists(path) else ""
check(
    r.returncode == 0
    and '#include "params/chassis.hpp"' in text
    and "const deps::Chassis& hw" in text
    and "TODO_" not in text,
    r.stderr + text,
)
ok, err = compiles(path, root)
check(ok, "a block of the scaffolded hardware compiles as it is: " + err + text)


# ---- --kind adapter: a TypeAdapter between a type of the project and a .msg ----
root = deps_project()
run("Goal", "--kind", "type", "--field", "x:double=0", "--field", "label:string", "--root", root)
r = run("deps/Goal", "--kind", "adapter", "--to", "geometry_msgs/msg/Point", "--root", root)
path = os.path.join(root, "types", "goal_ros.hpp")
text = pathlib.Path(path).read_text() if os.path.exists(path) else ""
check(
    r.returncode == 0
    and "wrote " + path in r.stdout
    and "types/goal.hpp includes it now" in r.stdout
    and '    #include "types/goal_ros.hpp"\n' in r.stdout
    and '    FW_REGISTER_TYPE(deps::Goal, "deps/Goal", geometry_msgs::msg::Point)\n' in r.stdout,
    r.stdout + r.stderr,
)
check(
    "struct rclcpp::TypeAdapter<deps::Goal, geometry_msgs::msg::Point> {" in text
    and text.count("// TODO: dst from src") == 2
    and text.count("//     double x = 0.0;") == 2
    and text.count("//     std::string label;") == 2
    and text.count("//     float64 z") == 2
    and "header.stamp" not in text,
    "both sides' fields, in both conversions\n" + text,
)
cmake, xml = both(root)
check(
    "find_package(geometry_msgs REQUIRED)" in cmake
    and "${geometry_msgs_TARGETS}" in cmake
    and "<depend>geometry_msgs</depend>" in xml,
    "the package finds and links the message: " + cmake + xml,
)
# The type's header includes it, after the struct, and registers the message: the type crosses as
# the message, and its header compiles with the TODO bodies
goal = os.path.join(root, "types", "goal.hpp")
g = pathlib.Path(goal).read_text()
check(
    '}  // namespace deps\n\n#include "types/goal_ros.hpp"\nFW_REGISTER_TYPE(deps::Goal, "deps/Goal", geometry_msgs::msg::Point)\n'
    in g
    and g.count('#include "types/goal_ros.hpp"') == 1,
    g,
)
ok, err = compiles(goal, root, *ros_includes())
check(ok, "the type with its adapter compiles as it is: " + err)
r = run("Goal", "--kind", "adapter", "--to", "geometry_msgs/msg/Point", "--root", root)
check(
    r.returncode == 1
    and "crosses as geometry_msgs/msg/Point already" in r.stderr
    and pathlib.Path(goal).read_text() == g,
    r.stderr,
)
# Its header without the message again (the include kept): the adapter that is there stays, and so does the header
unregistered = g.replace(", geometry_msgs::msg::Point)", ")")
pathlib.Path(goal).write_text(unregistered)
r = run("Goal", "--kind", "adapter", "--to", "geometry_msgs/msg/Point", "--root", root)
check(
    r.returncode == 1
    and "goal_ros.hpp exists; nothing was written" in r.stderr
    and pathlib.Path(goal).read_text() == unregistered,
    r.stderr,
)
# Without the adapter: written again, and the include that is there is not written twice
os.remove(path)
r = run("Goal", "--kind", "adapter", "--to", "geometry_msgs/msg/Point", "--root", root)
check(
    r.returncode == 0 and os.path.exists(path) and pathlib.Path(goal).read_text() == g,
    "the include once, before it: " + r.stdout + r.stderr + pathlib.Path(goal).read_text(),
)

# Two types of one header written by hand, as the tutorial's types/motors.hpp: each registration, where it is, keeps
# what follows it; the line endings stay the file's
motors = os.path.join(root, "types", "motors.hpp")
pathlib.Path(motors).write_text(
    '#pragma once\r\n#include "fw/fw.hpp"\r\n\r\nnamespace deps {\r\nstruct Speeds {\r\n    double left = 0.0;\r\n    double right = 0.0;\r\n};\r\n'
    "struct Command {\r\n    Speeds speed;\r\n    bool brake = false;\r\n};\r\n}  // namespace deps\r\n\r\n"
    'FW_REGISTER_TYPE(deps::Speeds, "deps/Speeds")\r\nFW_REGISTER_TYPE(::deps::Command,  "deps/Command" );  // to the motors\r\n',
    newline="",
)
r1 = run("deps/Speeds", "--kind", "adapter", "--to", "sensor_msgs/msg/JointState", "--root", root)
r2 = run("deps/Command", "--kind", "adapter", "--to", "sensor_msgs/msg/JointState", "--root", root)
m = pathlib.Path(motors).read_bytes().decode()  # with its line endings
check(
    r1.returncode == 0
    and r2.returncode == 0
    and "types/motors.hpp includes it now" in r1.stdout + r2.stdout
    and m.endswith(
        '}  // namespace deps\r\n\r\n#include "types/speeds_ros.hpp"\r\n'
        'FW_REGISTER_TYPE(deps::Speeds, "deps/Speeds", sensor_msgs::msg::JointState)\r\n#include "types/command_ros.hpp"\r\n'
        'FW_REGISTER_TYPE(::deps::Command,  "deps/Command" , sensor_msgs::msg::JointState);  // to the motors\r\n'
    ),
    r1.stdout + r2.stdout + r1.stderr + r2.stderr + m,
)
ok, err = compiles(motors, root, *ros_includes())
check(ok, "both, each with its adapter, compile as they are: " + err)

# A registration in another form is left as it was, and what to do is said: one that ends on another line, one written twice
for name, form in [
    ("Folded", 'FW_REGISTER_TYPE(deps::Folded, "deps/Folded"\n)\n'),
    (
        "Twice",
        '#ifdef A\nFW_REGISTER_TYPE(deps::Twice, "deps/Twice")\n#else\nFW_REGISTER_TYPE(deps::Twice, "deps/Twice")\n#endif\n',
    ),
]:
    header = os.path.join(root, "types", name.lower() + ".hpp")
    before = f'#pragma once\n#include "fw/fw.hpp"\nnamespace deps {{\nstruct {name} {{\n    double v = 0;\n}};\n}}  // namespace deps\n{form}'
    pathlib.Path(header).write_text(before)
    r = run("deps/" + name, "--kind", "adapter", "--to", "std_msgs/msg/Float64", "--root", root)
    check(
        r.returncode == 0
        and f"by hand, in types/{name.lower()}.hpp: include it before the type's FW_REGISTER_TYPE" in r.stdout
        and f'    #include "types/{name.lower()}_ros.hpp"\n' in r.stdout
        and pathlib.Path(header).read_text() == before,
        name + ": " + r.stdout + r.stderr,
    )
r = run("Goal", "--kind", "adapter", "--to", "geometry_msgs/Point", "--root", root)
check(r.returncode == 1 and "crosses as geometry_msgs/msg/Point already" in r.stderr, r.stderr)
r = run("deps::Goal", "--kind", "adapter", "--to", "geometry_msgs/msg/Pose", "--root", root)
check(r.returncode == 1 and "a type has one .msg form" in r.stderr, r.stderr)
for args, said in [
    (["Nope", "--to", "geometry_msgs/msg/Point"], "the project has no type deps/Nope"),
    (["Goal", "--to", "Point"], "is written as <package>/msg/<Name>"),
    (["Goal", "--to", "no_such_pkg/msg/Thing"], "no prefix of AMENT_PREFIX_PATH has no_such_pkg/msg/Thing"),
    (["Goal"], "takes the type and the message"),
    (["fw/Image", "--to", "sensor_msgs/msg/Image"], "is not a type of this project's types/"),
]:
    r = run(*args[:1], "--kind", "adapter", *args[1:], "--root", root)
    check(r.returncode == 1 and said in r.stderr, f"{args}: {r.stderr}")

# A new type with its adapter: one header, the message's header noted
r = run("Odo", "--kind", "type", "--field", "v:double", "--to", "nav_msgs/msg/Odometry", "--root", root)
path = os.path.join(root, "types", "odo.hpp")
text = pathlib.Path(path).read_text() if os.path.exists(path) else ""
check(r.returncode == 0 and "its type is deps/Odo, crossing as nav_msgs/msg/Odometry" in r.stdout, r.stdout + r.stderr)
check(
    'FW_REGISTER_TYPE(deps::Odo, "deps/Odo", nav_msgs::msg::Odometry)' in text
    and "struct rclcpp::TypeAdapter<deps::Odo, nav_msgs::msg::Odometry>" in text
    and "//     std_msgs/Header header   (leave header.stamp: fw writes it)" in text
    and "//     double v;" in text,
    text,
)
ok, err = compiles(path, root, *ros_includes())
check(ok, "a new type with its adapter compiles as it is: " + err)
r = run("P", "--kind", "params", "--to", "nav_msgs/msg/Odometry", "--root", root)
check(r.returncode == 1 and "--to is a type's" in r.stderr, r.stderr)

finish()
