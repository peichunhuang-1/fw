"""fw_add_test() in a project: its tests run a block with fw/testing.hpp's fake contexts, and only tests have them.

check_fw_add_test.py <fw> <scratch> <fw's build directory>
"""

import json
import os
import pathlib
import shutil
import subprocess
import sys

from checks import check, finish

FW, SCRATCH, BUILD = sys.argv[1], pathlib.Path(sys.argv[2]), sys.argv[3]

shutil.rmtree(SCRATCH, ignore_errors=True)
SCRATCH.mkdir(parents=True)
prefix = SCRATCH / "fw"
r = subprocess.run(["cmake", "--install", BUILD, "--prefix", str(prefix)], capture_output=True, text=True)
assert r.returncode == 0, r.stderr
env = dict(os.environ)
env["PATH"] = f"{prefix}/bin:{env['PATH']}"
for var, folder in (("LD_LIBRARY_PATH", "/lib"), ("CMAKE_PREFIX_PATH", ""), ("AMENT_PREFIX_PATH", "")):
    env[var] = f"{prefix}{folder}:{env.get(var, '')}"


def run(*args):
    r = subprocess.run(args, env=env, capture_output=True, text=True, timeout=300)
    return r.returncode, r.stdout + r.stderr


assert run(FW, "new", "demo", "--path", str(SCRATCH))[0] == 0
project = SCRATCH / "demo"
cmake = (project / "CMakeLists.txt").read_text()
assert cmake.count("\nfw_add_blocks()\n") == 1, cmake
(project / "tests").mkdir()
TEST = """#include "drivers/example_count/example_count.cpp"

#include <gtest/gtest.h>

#include "fw/testing.hpp"

TEST(ExampleCount, counts_and_ends) {
    fw::testing::FakeDriverContext ctx("example_count");
    example_count(ctx);
    const auto n = ctx.sent<int>("n");
    ASSERT_EQ(n.size(), 20u);
    EXPECT_EQ(*n.back(), LAST);
    EXPECT_TRUE(ctx.ended());
}
"""


def build(name, lines, *options, last=20):
    """Configures, builds and tests the project with these lines in place of fw_add_blocks()."""
    (project / "CMakeLists.txt").write_text(cmake.replace("\nfw_add_blocks()\n", f"\n{lines}\n"))
    (project / "tests/test_count.cpp").write_text(TEST.replace("LAST", str(last)))
    out = SCRATCH / f"build_{name}"
    rc, said = run("cmake", "-S", str(project), "-B", str(out), *options)
    if rc:
        return "configure", " ".join(said.split()), out  # CMake wraps its messages
    rc, said = run("cmake", "--build", str(out), "--parallel")
    if rc:
        return "build", said, out
    rc, said = run("ctest", "--test-dir", str(out), "--output-on-failure")
    return ("test" if rc else "ok"), said, out


(project / "libs").mkdir()
(project / "libs/solver.cpp").write_text("int solve() { return 1; }\n")
WITH_TEST = "fw_add_blocks()\nfw_add_test(test_count tests/test_count.cpp)"
at, said, out = build("ok", "add_library(solver STATIC libs/solver.cpp)\n" + WITH_TEST)
check(at == "ok" and "100% tests passed" in said, f"{at}: {said}")
# What clangd completes with: how a block, a test (with FW_TESTING) and a library of the project's own are compiled
compiled = {pathlib.Path(c["file"]).name: c["command"] for c in json.loads((out / "compile_commands.json").read_text())}
check({"example_count.cpp", "test_count.cpp", "solver.cpp"} <= set(compiled), f"compile_commands.json: {compiled}")
check("-DFW_TESTING" in compiled.get("test_count.cpp", ""), f"a test is compiled as a test: {compiled}")
at, said, out = build("quiet", "set(CMAKE_EXPORT_COMPILE_COMMANDS OFF)\nfw_add_blocks()")
check(not (out / "compile_commands.json").exists(), f"a project can leave compile_commands.json out: {at}: {said}")
at, said, _ = build("wrong", WITH_TEST, last=21)
check(at == "test" and "counts_and_ends" in said, f"a test that does not hold fails: {at}: {said}")
at, said, out = build("off", WITH_TEST, "-DBUILD_TESTING=OFF")
check("No tests were found" in said and not (out / "test_count").exists(), f"fw pack builds no tests: {at}: {said}")
at, said, _ = build("early", "fw_add_test(test_count tests/test_count.cpp)\nfw_add_blocks()")
check(at == "configure" and "call it after fw_add_blocks()" in said, f"{at}: {said}")

# Only tests have the fakes: not a block library that links them, itself or through a library of the project's own
at, said, _ = build("linked", "fw_add_blocks(LIBRARIES fw::testing)")
check(at == "configure" and "LIBRARIES brings fw::testing, which is for tests only" in said, f"{at}: {said}")
at, said, _ = build(
    "through",
    "add_library(solver STATIC libs/solver.cpp)\ntarget_link_libraries(solver PRIVATE fw::testing)\n"
    "fw_add_blocks(LIBRARIES solver)",
)
check(at == "configure" and "LIBRARIES brings fw::testing" in said, f"{at}: {said}")
# ... nor one that includes the header
block = project / "algorithms/example/example_print.cpp"
text = block.read_text()
block.write_text('#include "fw/testing.hpp"\n' + text)
at, said, _ = build("included", "fw_add_blocks()")
check(at == "build" and "fw/testing.hpp is for tests only" in said, f"{at}: {said}")
# ... nor one that goes round both: what it built is not loaded
block.write_text(
    '#define FW_TESTING\n#include "fw/testing.hpp"\n'
    + text
    + '\nvoid* fakes() { return new fw::testing::FakeContext("x"); }\n'
)
at, said, _ = build("round", "fw_add_blocks()\ntarget_link_libraries(${FW_BLOCKS_TARGET} PRIVATE fw::testing)")
check(at == "build" and "it links fw::testing, which is for tests only" in said, f"{at}: {said}")

finish()
