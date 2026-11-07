"""fw scaffold (§4.9): where a block's file goes, what it says, what stops the build, and that an existing file stays.

usage: check_fw_scaffold.py <fw> <scratch dir> <c++ compiler> <fw include dir>
"""

import os
import re
import shutil
import subprocess
import sys

fw, scratch, cxx, include = sys.argv[1:5]
failures = []


def check(cond, what):
    if not cond:
        failures.append(what)
        print("FAIL:", what, flush=True)


def run(*args, cwd=None):
    return subprocess.run([fw, "scaffold", *args], cwd=cwd, capture_output=True, text=True, timeout=30)


def compiles(path):
    r = subprocess.run([cxx, "-std=c++17", "-fsyntax-only", "-I", include, path], capture_output=True, text=True, timeout=120)
    return r.returncode == 0, r.stderr


shutil.rmtree(scratch, ignore_errors=True)
project = os.path.join(scratch, "project")
os.makedirs(os.path.join(project, "graphs"))
open(os.path.join(project, "package.xml"), "w").close()
graphs = os.path.join(project, "graphs")

# Every type known: it compiles as it is, so the registration is real
r = run("dbl", "--kind", "algorithm", "--input", "x=fw/int32", "--output", "y=fw/float64", cwd=graphs)
path = os.path.join(project, "algorithms", "dbl", "dbl.cpp")
check(r.returncode == 0 and path in r.stdout, "written from a folder of the project: %s %s" % (r.stdout, r.stderr))
text = open(path).read()
check('INPUTS(("x", std::int32_t, trigger))' in text and 'OUTPUTS(("y", double))' in text, text)
check("void dbl(const std::int32_t& x, double& y)" in text, text)
ok, err = compiles(path)
check(ok, "an algorithm with known types compiles: " + err)

r = run("source", "--kind", "driver", "--output", "n=fw/int32", "--root", project)
path = os.path.join(project, "drivers", "source", "source.cpp")
check(r.returncode == 0 and os.path.exists(path), "the driver's folder is its name: %s" % r.stderr)
ok, err = compiles(path)
check(ok, "a driver with known types compiles: " + err)

# An existing file stays
open(path, "w").write("mine\n")
r = run("source", "--kind", "driver", "--output", "n=fw/int32", "--root", project)
check(r.returncode == 1 and "exists" in r.stderr and open(path).read() == "mine\n", "an existing file stays: %s" % r.stderr)

# What it cannot know does not compile, and says what it was
r = run("custom", "--kind", "algorithm", "--input", "x=sample/Counts", "--output", "y", "--root", project)
path = os.path.join(project, "algorithms", "custom", "custom.cpp")
text = open(path).read()
check("TODO_sample_Counts" in text and "TODO_type" in text, text)
ok, err = compiles(path)
check(not ok and "TODO_sample_Counts" in err, "an unknown type stops the build")

# Which of several inputs starts the block is its design, and so is how a resource is used
r = run("many", "--kind", "algorithm", "--input", "a=fw/int32", "--input", "b=fw/int32", "--resource", "r=fw/int32", "--root", project)
path = os.path.join(project, "algorithms", "many", "many.cpp")
text = open(path).read()
check(text.count("TODO_trigger_or_latest") == 2 and "TODO_read_or_write" in text and "TODO_Read_or_Write<std::int32_t> r" in text, text)
check(not compiles(path)[0], "several inputs stop the build until they are decided")

# Nothing starts it: a period, not given
run("timed", "--kind", "algorithm", "--output", "y=fw/int32", "--root", project)
path = os.path.join(project, "algorithms", "timed", "timed.cpp")
check("PERIOD(TODO_period)" in open(path).read(), "no input: a period to fill in")
check(not compiles(path)[0], "a missing period stops the build")

# A .msg type is named, its header included and what it needs said
run("imu", "--kind", "algorithm", "--input", "m=sensor_msgs/msg/PointCloud2", "--output", "t=tf2_msgs/msg/TFMessage", "--root", project)
text = open(os.path.join(project, "algorithms", "imu", "imu.cpp")).read()
check("#include <sensor_msgs/msg/point_cloud2.hpp>" in text and "#include <tf2_msgs/msg/tf_message.hpp>" in text, text)
check("const sensor_msgs::msg::PointCloud2& m" in text and "tf2_msgs::msg::TFMessage& t" in text, text)
check("find_package() of sensor_msgs, tf2_msgs" in text and "${tf2_msgs_TARGETS}" in text, text)
# Not a message: an unknown type, whatever it looks like
run("srv", "--kind", "algorithm", "--input", "m=a/srv/B_Request", "--root", project)
check("TODO_a_srv_B_Request" in open(os.path.join(project, "algorithms", "srv", "srv.cpp")).read(), "a /srv/ type is not guessed")

# An fw message type is named as fw::, with the header of its package and what it needs said
r = run("fused", "--kind", "algorithm", "--class", "--input", "imu=fw/Imu", "--input", "tick=fw/Empty", "--output", "pose=fw/PoseWithCovarianceStamped", "--root", project)
text = open(os.path.join(project, "algorithms", "fused", "fused.cpp")).read()
check('#include "fw/ros/msgs/sensor.hpp"' in text and '#include "fw/ros/msgs/std.hpp"' in text and '#include "fw/ros/msgs/geometry.hpp"' in text, text)
check("void on_imu(const fw::Imu& imu, fw::Optional<fw::PoseWithCovarianceStamped>& pose)" in text and 'ON(("tick", fw::Empty, trigger)' in text, text)
check("find_package() of sensor_msgs, std_msgs, geometry_msgs" in text and "LIBRARIES fw::ros ${sensor_msgs_TARGETS}" in text and "fw::image" not in text, text)
# Each header once, however many of its types
run("twice", "--kind", "algorithm", "--input", "a=fw/Imu", "--input", "b=fw/LaserScan", "--root", project)
text = open(os.path.join(project, "algorithms", "twice", "twice.cpp")).read()
check(text.count('#include "fw/ros/msgs/sensor.hpp"') == 1 and "of sensor_msgs and" in text, text)
# fw::Image links fw::image as well
run("view", "--kind", "algorithm", "--input", "image=fw/Image", "--root", project)
text = open(os.path.join(project, "algorithms", "view", "view.cpp")).read()
check('#include "fw/ros/msgs/image.hpp"' in text and "const fw::Image& image" in text and "LIBRARIES fw::ros fw::image ${sensor_msgs_TARGETS}" in text, text)
# Case tells them apart: fw/int32 is a plain int, fw/Int32 the message. An fw/ name it does not know is not guessed
run("cases", "--kind", "algorithm", "--input", "a=fw/int32", "--input", "b=fw/Int32", "--input", "c=fw/Nope", "--root", project)
text = open(os.path.join(project, "algorithms", "cases", "cases.cpp")).read()
check("const std::int32_t& a" in text and "const fw::Int32& b" in text and "const TODO_fw_Nope& c" in text and "fw::Nope" not in text, text)

# The table in fw.cpp has every port type the headers declare, in the right header and package
found = 0
msgs = os.path.join(include, "fw", "ros", "msgs")
for header in sorted(os.listdir(msgs)):
    source = open(os.path.join(msgs, header)).read()
    declared = re.findall(r"^FW_ROS_(?:STAMPED_)?MESSAGE\((\w+),\s*(\w+)::msg::", source, re.M)
    declared += [(n, p) for n, p in re.findall(r'^FW_REGISTER_TYPE\(fw::(\w+),\s*"fw/\w+",\s*(\w+)::msg::', source, re.M)]
    if not declared:
        continue
    stem = header[:-len(".hpp")]
    args = [a for i, (n, _) in enumerate(declared) for a in ("--input", "p%d=fw/%s" % (i, n))]
    r = run("table_" + stem, "--kind", "algorithm", *args, "--root", project)
    text = open(os.path.join(project, "algorithms", "table_" + stem, "table_" + stem + ".cpp")).read()
    for i, (n, _) in enumerate(declared):
        found += 1
        check("const fw::%s& p%d" % (n, i) in text, "fw/%s of %s is not in the scaffold's table" % (n, header))
    check('#include "fw/ros/msgs/%s"' % header in text and text.count('#include "fw/ros/msgs/') == 1, "%s: the table names another header\n%s" % (header, text[:400]))
    packages = {p for _, p in declared}
    check(len(packages) == 1 and "find_package() of %s and" % packages.pop() in text, "%s: the table names another package" % header)
check(found > 80, "the headers were read: %d types" % found)

# A driver's parameters
run("cam", "--kind", "driver", "--input", "params=x::Cam", "--output", "n=fw/int32", "--root", project)
text = open(os.path.join(project, "drivers", "cam", "cam.cpp")).read()
check("PARAMS(TODO_x__Cam)" in text and "ctx.params<TODO_x__Cam>()" in text, text)

# --class: several trigger sources, one handler each, and it compiles as it is
r = run("fusion", "--kind", "algorithm", "--class", "--input", "a=fw/int32", "--input", "b=fw/float64", "--output", "y=fw/float64", "--root", project)
path = os.path.join(project, "algorithms", "fusion", "fusion.cpp")
check(r.returncode == 0, "a class is written: %s" % r.stderr)
text = open(path).read()
check("FW_REGISTER_ALGORITHM_CLASS(fusion," in text and "class fusion {" in text and "INPUTS(" not in text, text)
check("void on_a(const std::int32_t& a, fw::Optional<double>& y)" in text and "void on_b(const double& b, fw::Optional<double>& y)" in text, text)
check('ON(("a", std::int32_t, trigger), &fusion::on_a, EMITS("y"))' in text and 'ON(("b", double, trigger), &fusion::on_b, EMITS("y"))' in text, text)
ok, err = compiles(path)
check(ok, "a class with known types compiles: " + err)

# One input is a class too, and no output needs no EMITS
run("single", "--kind", "algorithm", "--class", "--input", "a=fw/int32", "--root", project)
path = os.path.join(project, "algorithms", "single", "single.cpp")
text = open(path).read()
check('ON(("a", std::int32_t, trigger), &single::on_a)' in text, text)
ok, err = compiles(path)
check(ok, "a class with one input and no output compiles: " + err)

# How a resource is used is still the block's design; decided, its parameter is in the place the registration wants
run("mapper", "--kind", "algorithm", "--class", "--input", "a=fw/int32", "--input", "b=fw/int32", "--resource", "r=fw/int32", "--output", "y=fw/int32", "--root", project)
path = os.path.join(project, "algorithms", "mapper", "mapper.cpp")
text = open(path).read()
check(text.count('USES("r")') == 2 and "TODO_read_or_write" in text, text)
check(not compiles(path)[0], "an undecided resource stops the build")
open(path, "w").write(text.replace("TODO_Read_or_Write", "fw::Read").replace("TODO_read_or_write", "read"))
ok, err = compiles(path)
check(ok, "a class with its resource decided compiles: " + err)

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
]:
    r = run(*args, "--root", project)
    check(r.returncode == 1 and why in r.stderr, "%s: %s" % (args, r.stderr))
check(r.returncode != 0 and run("a", "--root", project).returncode == 2, "a kind is required")
check(sorted(os.listdir(os.path.join(project, "algorithms"))) == before, "nothing was written by what was refused")
outside = os.path.join(scratch, "outside")
os.makedirs(outside)
r = run("a", "--kind", "algorithm", cwd=outside)
check(r.returncode == 1 and "package.xml" in r.stderr, "no project: %s" % r.stderr)

sys.exit(1 if failures else 0)
