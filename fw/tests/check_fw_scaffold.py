"""fw scaffold (§4.9): where a block's file goes, what it says, what stops the build, and that an existing file stays.

usage: check_fw_scaffold.py <fw> <scratch dir> <c++ compiler> <fw include dir>
"""

import os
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
check("find_package() of sensor_msgs, tf2_msgs" in text and "${tf2_msgs_LIBRARIES}" in text, text)
# Not a message: an unknown type, whatever it looks like
run("srv", "--kind", "algorithm", "--input", "m=a/srv/B_Request", "--root", project)
check("TODO_a_srv_B_Request" in open(os.path.join(project, "algorithms", "srv", "srv.cpp")).read(), "a /srv/ type is not guessed")

# A driver's parameters
run("cam", "--kind", "driver", "--input", "params=x::Cam", "--output", "n=fw/int32", "--root", project)
text = open(os.path.join(project, "drivers", "cam", "cam.cpp")).read()
check("PARAMS(TODO_x__Cam)" in text and "ctx.params<TODO_x__Cam>()" in text, text)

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
