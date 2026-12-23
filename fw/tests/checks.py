"""What the check_*.py tests share: the checks that failed, and the compiler for the C++ that fw writes."""

import os
import subprocess
import sys
from pathlib import Path

failures = []


def check(cond, what):
    """A failure is printed and counted; the test goes on."""
    if not cond:
        failures.append(what)
        print("FAIL:", what, flush=True)


def finish():
    """The last line of a test: how many checks failed, and the exit code."""
    print(f"{len(failures)} failure(s)" if failures else "ok")
    sys.exit(1 if failures else 0)


def ros_includes():
    """The include folders of the ROS packages of this environment, as a colcon build has them."""
    out = []
    for prefix in os.environ.get("AMENT_PREFIX_PATH", "").split(":"):
        d = os.path.join(prefix, "include")
        if prefix and os.path.isdir(d):
            # only ament's include/<pkg>/<pkg> layout: a plain CMake package's folder (Cyclone DDS's include/dds,
            # with its own features.h) would shadow the system's headers
            out += [os.path.join(d, x) for x in sorted(os.listdir(d)) if os.path.isdir(os.path.join(d, x, x))]
    return out


def compiles(cxx, path, *includes):
    """Whether the file at path is C++ that compiles (nothing is linked), and what the compiler said."""
    header = ["-x", "c++"] if Path(path).suffix in (".hpp", ".h") else []
    r = subprocess.run(
        [cxx, "-std=c++17", "-fsyntax-only", *(f"-I{i}" for i in includes), *header, str(path)],
        capture_output=True,
        text=True,
        timeout=300,
    )
    return r.returncode == 0, r.stderr
