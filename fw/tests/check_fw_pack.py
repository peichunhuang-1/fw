"""fw pack and what it packs, end to end: FwBlocks.cmake (split types lib, headers, assets, launch, docs), Manifest v2,
fw packages (overlay shadowing + ABI status), pkg:// trees, cross-package fw types/scaffold/build,
RO/RW FW_RUNTIME_DIR separation, and fw pack (.deb) lifecycle.

usage: check_fw_pack.py <fw> <fw_container> <build_dir> <scratch_dir>
"""

import json
import os
import pathlib
import re
import shutil
import stat
import subprocess
import sys

from checks import check, finish

fw_bin, fw_container_bin, build_dir, scratch = sys.argv[1:5]


def run(cmd, cwd=None, env=None, timeout=180):
    return subprocess.run(cmd, cwd=cwd, env=env, capture_output=True, text=True, timeout=timeout)


def make_readonly_tree(path):
    for root_d, dirs, files in os.walk(path, topdown=False):
        for fn in files:
            p = os.path.join(root_d, fn)
            if not os.path.islink(p):
                os.chmod(
                    p,
                    stat.S_IRUSR
                    | stat.S_IRGRP
                    | stat.S_IROTH
                    | (stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH if os.access(p, os.X_OK) else 0),
                )
        for dn in dirs:
            os.chmod(os.path.join(root_d, dn), 0o555)
    os.chmod(path, 0o555)


def make_writable_tree(path):
    if not os.path.exists(path):
        return
    os.chmod(path, 0o755)
    for root_d, dirs, files in os.walk(path):
        for dn in dirs:
            os.chmod(os.path.join(root_d, dn), 0o755)
        for fn in files:
            p = os.path.join(root_d, fn)
            if not os.path.islink(p):
                os.chmod(p, 0o644)


make_writable_tree(scratch)
shutil.rmtree(scratch, ignore_errors=True)
os.makedirs(scratch, exist_ok=True)

# 1. Stage-install fw itself from this build tree so provider & consumer can `find_package(fw REQUIRED)`
fw_prefix = os.path.join(scratch, "fw_install")
r = run(["cmake", "--install", build_dir, "--prefix", fw_prefix])
check(r.returncode == 0, f"install fw failed: {r.stderr}")

base_env = os.environ.copy()
base_env["PATH"] = os.path.join(fw_prefix, "bin") + ":" + base_env.get("PATH", "")
base_env["LD_LIBRARY_PATH"] = os.path.join(fw_prefix, "lib") + ":" + base_env.get("LD_LIBRARY_PATH", "")
base_env["AMENT_PREFIX_PATH"] = fw_prefix + ":" + base_env.get("AMENT_PREFIX_PATH", "")
base_env["CMAKE_PREFIX_PATH"] = fw_prefix + ":" + base_env.get("CMAKE_PREFIX_PATH", "")
base_env["SOURCE_DATE_EPOCH"] = "1700000000"

# ---------------------------------------------------------------------------
# 2. Create pkg_provider v0.1.0 with types (.hpp+.cpp), params, algorithm, BT leaf, tree, graph, config
# ---------------------------------------------------------------------------
prov = os.path.join(scratch, "pkg_provider")
for sub in ("types", "params", "algorithms/amp", "algorithms/bt_ok", "config", "graphs/trees"):
    os.makedirs(os.path.join(prov, sub), exist_ok=True)

with open(os.path.join(prov, "package.xml"), "w") as f:
    f.write(
        """<?xml version="1.0"?>
<package format="3">
  <name>pkg_provider</name>
  <version>0.1.0</version>
  <description>Provider package for Phase 1 E2E test</description>
  <maintainer email="todo@example.com">TODO maintainer</maintainer>
  <license>TODO</license>
  <buildtool_depend>ament_cmake</buildtool_depend>
  <depend>fw</depend>
  <export><build_type>ament_cmake</build_type></export>
</package>
"""
    )

with open(os.path.join(prov, "CMakeLists.txt"), "w") as f:
    f.write(
        """cmake_minimum_required(VERSION 3.16)
project(pkg_provider LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
find_package(ament_cmake REQUIRED)
find_package(fw REQUIRED)
fw_add_blocks()
ament_package()
"""
    )

with open(os.path.join(prov, "types", "sensor_sample.hpp"), "w") as f:
    f.write(
        """#pragma once
#include "fw/fw.hpp"

namespace pkg_provider {
/// Sample reading exported via libpkg_provider_fw_types.so.
struct SensorSample {
    double value = 0.0;  ///< measured value
    double norm() const;
};
}  // namespace pkg_provider

FW_REGISTER_TYPE(pkg_provider::SensorSample, "pkg_provider/SensorSample")
"""
    )

with open(os.path.join(prov, "types", "sensor_sample.cpp"), "w") as f:
    f.write(
        """#include "pkg_provider/types/sensor_sample.hpp"
#include <cmath>

namespace pkg_provider {
double SensorSample::norm() const { return std::abs(value); }
}  // namespace pkg_provider
"""
    )

with open(os.path.join(prov, "params", "gain_params.hpp"), "w") as f:
    f.write(
        """#pragma once
#include "fw/fw.hpp"

namespace pkg_provider {
struct GainParams {
    double gain = 2.0;  // amplification factor
};
}  // namespace pkg_provider

FW_PARAMS(pkg_provider::GainParams, FIELD(gain, DEFAULT(2.0), RANGE(0.0, 100.0), DESC("Amplification gain")))

struct PlainLimits {  // in no namespace: its ID has no ::
    double high = 1.0;
};
FW_PARAMS(PlainLimits, FIELD(high, DEFAULT(1.0)))

namespace pkg_provider {
struct AmpHardware {
    double ratio = 1.0;
};
}  // namespace pkg_provider
FW_HARDWARE(pkg_provider::AmpHardware, FIELD(ratio, UNIT("1")))
"""
    )

with open(os.path.join(prov, "algorithms", "amp", "amp.cpp"), "w") as f:
    f.write(
        """#include "fw/fw.hpp"
#include "types/sensor_sample.hpp"
#include "params/gain_params.hpp"

namespace {
void amp(const pkg_provider::SensorSample& in, const pkg_provider::GainParams& p, const PlainLimits&,
         const pkg_provider::AmpHardware&, double& out) {
    out = in.norm() * p.gain;
}
}  // namespace

FW_REGISTER_ALGORITHM(amp,
    INPUTS(("in", pkg_provider::SensorSample, trigger), ("params", pkg_provider::GainParams, latest),
           ("limits", PlainLimits, latest), ("hw", pkg_provider::AmpHardware, latest)),
    OUTPUTS(("out", double)))
"""
    )

with open(os.path.join(prov, "algorithms", "bt_ok", "bt_ok.cpp"), "w") as f:
    f.write(
        """#include "fw/fw.hpp"

namespace {
fw::bt::Status bt_ok() { return fw::bt::Status::SUCCESS; }
}  // namespace

FW_REGISTER_BT_ACTION(bt_ok)
"""
    )

with open(os.path.join(prov, "config", "gain.yaml"), "w") as f:
    f.write("gain: 3.5\n")

with open(os.path.join(prov, "graphs", "trees", "check.tree.yaml"), "w") as f:
    f.write(
        """version: 1
tick: { period: 100ms }
root:
  bt_ok: {}
"""
    )

with open(os.path.join(prov, "graphs", "run.graph.yaml"), "w") as f:
    f.write(
        """version: 1
ros_distro: humble
boxes:
  main:
    blocks:
      behavior: { tree: trees/check.tree.yaml }
edges: []
"""
    )

# 2a. Verify fw pack rejects TODO metadata by default
deb_out = os.path.join(scratch, "debs")
r = run([fw_bin, "pack", "--root", prov, "-o", deb_out], env=base_env)
check(r.returncode == 1 and "TODO" in r.stderr, f"fw pack should reject TODO metadata: rc={r.returncode} {r.stderr}")

# 2a'. A package.xml dependency that neither rosdep names nor is an installed ROS package stops fw pack before the
# build, rather than going into Depends as a guessed ros-humble-<name> the .deb cannot be installed with (eigen once
# became ros-humble-eigen); std_msgs, a ROS package installed here, is not in the list
with open(os.path.join(prov, "package.xml"), "w") as f:
    f.write(
        """<?xml version="1.0"?>
<package format="3">
  <name>pkg_provider</name>
  <version>0.1.0</version>
  <description>Provider package for Phase 1 E2E test</description>
  <maintainer email="dev@example.com">fw dev</maintainer>
  <license>MIT</license>
  <buildtool_depend>ament_cmake</buildtool_depend>
  <depend>fw</depend>
  <depend>std_msgs</depend>
  <depend>no_such_dep_fw_pack</depend>
  <export><build_type>ament_cmake</build_type></export>
</package>
"""
    )
r = run([fw_bin, "pack", "--root", prov, "-o", deb_out], env=base_env)
check(
    r.returncode == 1
    and "no_such_dep_fw_pack (" in r.stderr
    and "rosdep update" in r.stderr
    and "std_msgs" not in r.stderr
    and "building" not in r.stdout + r.stderr,
    f"fw pack should refuse an unknown dependency before building: rc={r.returncode}\n{r.stdout}\n{r.stderr}",
)

# 2b. Fix metadata and run `fw pack --verify`
with open(os.path.join(prov, "package.xml"), "w") as f:
    f.write(
        """<?xml version="1.0"?>
<!-- <version>9.9.9</version> what is commented out does not count -->
<package format="3">
  <name>pkg_provider</name>
  <version>0.1.0</version>
  <description>Provider &amp; package for Phase 1 E2E test</description>
  <maintainer email="dev@example.com">fw dev</maintainer>
  <license>MIT</license>
  <buildtool_depend>ament_cmake</buildtool_depend>
  <depend>fw</depend>
  <!-- <depend>no_such_dep_fw_pack</depend> -->
  <exec_depend>std_msgs</exec_depend>
  <export><build_type>ament_cmake</build_type></export>
</package>
"""
    )

r = run([fw_bin, "pack", "--root", prov, "-o", deb_out, "--prefix", "/opt/ros/humble", "--verify"], env=base_env)
check(r.returncode == 0, f"fw pack --verify failed:\nSTDOUT:\n{r.stdout}\nSTDERR:\n{r.stderr}")

debs = [f for f in os.listdir(deb_out) if f.endswith(".deb")] if os.path.isdir(deb_out) else []
check(len(debs) == 1 and debs[0].startswith("ros-humble-pkg-provider_0.1.0_"), f"unexpected deb files: {debs}")
deb_v1 = os.path.join(deb_out, debs[0]) if debs else ""

if deb_v1:
    contents = run(["dpkg-deb", "--contents", deb_v1]).stdout
    for expected in (
        "opt/ros/humble/include/pkg_provider/types/sensor_sample.hpp",
        "opt/ros/humble/include/pkg_provider/params/gain_params.hpp",
        "opt/ros/humble/lib/libpkg_provider_fw_types.so",
        "opt/ros/humble/lib/pkg_provider/libpkg_provider_fw_blocks.so",
        "opt/ros/humble/share/pkg_provider/fw_manifest.json",
        "opt/ros/humble/share/pkg_provider/trees/check.tree.yaml",
        "opt/ros/humble/share/pkg_provider/graphs/run.graph.yaml",
        "opt/ros/humble/share/pkg_provider/launch/run.launch.py",
        "opt/ros/humble/share/pkg_provider/config/gain.yaml",
        "opt/ros/humble/share/pkg_provider/docs/docs_index.json",
        "opt/ros/humble/share/pkg_provider/cmake/pkg_providerConfig.cmake",
        "opt/ros/humble/share/ament_index/resource_index/fw_blocks/pkg_provider",
    ):
        check(expected in contents, f"missing {expected} in .deb contents")

    info = run(["dpkg-deb", "--info", deb_v1]).stdout
    # fw from this version to the next minor (docs/concepts/versioning.md); this fw is a source build, not a package
    m = re.search(r"fw-humble \(>= ([0-9]+)\.([0-9]+)[^)]*\), fw-humble \(<< ([0-9]+)\.([0-9]+)~\)", info)
    check(m is not None, f"missing the fw-humble range pin in control:\n{info}")
    if m:
        check((m[3], int(m[4])) == (m[1], int(m[2]) + 1), f"the pin's upper bound is not the next minor:\n{info}")
    check("fw-humble (= " not in info, f"an exact fw-humble pin is left in control:\n{info}")
    check(
        re.search(r"Depends:.*\bros-humble-std-msgs\b", info) and "Provider & package" in info and "9.9.9" not in info,
        f"control from package.xml: an exec_depend, an &amp;, nothing of a comment:\n{info}",
    )

# 2c. Pack v0.2.0 override check
r = run(
    [fw_bin, "pack", "--root", prov, "-o", deb_out, "--prefix", "/opt/ros/humble", "--version", "0.2.0", "--verify"],
    env=base_env,
)
check(r.returncode == 0 and any("0.2.0" in f for f in os.listdir(deb_out)), f"fw pack 0.2.0 failed: {r.stderr}")

# ---------------------------------------------------------------------------
# 3. Extract v0.1.0 .deb into a READ-ONLY prefix, delete provider source!
# ---------------------------------------------------------------------------
ro_root = os.path.join(scratch, "ro_fs")
r = run(["dpkg-deb", "-x", deb_v1, ro_root])
check(r.returncode == 0, f"dpkg-deb -x failed: {r.stderr}")
ro_prefix = os.path.join(ro_root, "opt", "ros", "humble")
shutil.rmtree(prov)  # Provider source is GONE!

# Verify generated launch file has installed relative paths & runtime_dir launch arg (no scratch absolute path)
launch_txt = pathlib.Path(ro_prefix, "share", "pkg_provider", "launch", "run.launch.py").read_text()
check(
    "'../graphs/run.graph.yaml'" in launch_txt and "PROJECT_ROOT" in launch_txt and "runtime_dir" in launch_txt,
    launch_txt,
)
check(scratch not in launch_txt, f"launch file leaked build path:\n{launch_txt}")

# Make the extracted prefix strictly READ-ONLY to verify zero writes to installed prefix
make_readonly_tree(ro_prefix)

installed_env = base_env.copy()
installed_env["AMENT_PREFIX_PATH"] = ro_prefix + ":" + base_env["AMENT_PREFIX_PATH"]
installed_env["CMAKE_PREFIX_PATH"] = ro_prefix + ":" + base_env["CMAKE_PREFIX_PATH"]
installed_env["LD_LIBRARY_PATH"] = os.path.join(ro_prefix, "lib") + ":" + base_env["LD_LIBRARY_PATH"]

# 3a. fw packages --json (normal + shadowed overlay + ABI mismatch)
r = run([fw_bin, "packages", "--json"], env=installed_env)
check(r.returncode == 0, f"fw packages failed: {r.stderr}")
pkgs_j = json.loads(r.stdout)
by_pkg = {p["package"]: p for p in pkgs_j["packages"]}
pp = by_pkg.get("pkg_provider")
check(
    pp is not None
    and pp["version"] == "0.1.0"
    and pp["abi_status"] == "ok"
    and pp["counts"]["trees"] == 1
    and pp["counts"]["docs"] == 1
    and pp["cmake"]["types_target"] == "pkg_provider::types",
    f"fw packages pkg_provider: {pp}",
)

# Create a higher-priority overlay prefix with a shadowed/mismatched manifest to test shadowing + ABI reporting
ov_prefix = os.path.join(scratch, "overlay_prefix")
os.makedirs(os.path.join(ov_prefix, "share", "pkg_provider"), exist_ok=True)
os.makedirs(os.path.join(ov_prefix, "share", "ament_index", "resource_index", "fw_blocks"), exist_ok=True)
open(os.path.join(ov_prefix, "share", "ament_index", "resource_index", "fw_blocks", "pkg_provider"), "w").close()
with open(os.path.join(ov_prefix, "share", "pkg_provider", "fw_manifest.json"), "w") as f:
    json.dump(
        {
            "fw_manifest": 2,
            "package": "pkg_provider",
            "version": "9.9.9",
            "abi": {"version": 999, "arch": "amd64", "compiler": "gcc99"},
            "libraries": [],
            "types": [],
            "blocks": [],
            "params": [],
        },
        f,
    )
ov_env = installed_env.copy()
ov_env["AMENT_PREFIX_PATH"] = ov_prefix + ":" + installed_env["AMENT_PREFIX_PATH"]
r = run([fw_bin, "packages", "--json"], env=ov_env)
check(r.returncode == 0, f"fw packages overlay failed: {r.stderr}")
ov_pp = {p["package"]: p for p in json.loads(r.stdout)["packages"]}.get("pkg_provider")
check(
    ov_pp is not None
    and ov_pp["version"] == "9.9.9"
    and ov_pp["abi_status"] == "mismatch"
    and len(ov_pp["shadowed"]) == 1
    and ov_pp["shadowed"][0]["version"] == "0.1.0",
    f"overlay/shadowing wrong: {ov_pp}",
)

# 3b. fw docs show from installed .deb (without provider source)
r = run([fw_bin, "docs", "show", "pkg_provider/SensorSample", "--json"], env=installed_env)
check(
    r.returncode == 0 and json.loads(r.stdout)["type"]["package"] == "pkg_provider",
    f"docs show installed type: {r.stdout} {r.stderr}",
)
r = run([fw_bin, "docs", "list", "--trees", "--package", "pkg_provider"], env=installed_env)
check(
    r.returncode == 0 and r.stdout.split() == ["pkg://pkg_provider/check.tree.yaml"],
    f"docs list --trees of an installed package: {r.stdout} {r.stderr}",
)
r = run([fw_bin, "docs", "list", "--trees", "--subgraphs", "--package", "no_such_pkg", "--json"], env=installed_env)
listed = json.loads(r.stdout)
check(listed["trees"] == [] and listed["subgraphs"] == [], f"docs list of a package that is not there: {listed}")

# 3c. fw check on read-only installed graph (zero writes to RO prefix)
rw_dir = os.path.join(scratch, "runtime_rw")
ro_env = installed_env.copy()
ro_env["FW_RUNTIME_DIR"] = rw_dir
r = run([fw_bin, "check", os.path.join(ro_prefix, "share", "pkg_provider", "graphs", "run.graph.yaml")], env=ro_env)
check(r.returncode == 0, f"fw check on RO installed graph failed: {r.stdout} {r.stderr}")

# ---------------------------------------------------------------------------
# 4. Cross-package consumer: fw scaffold + CMake build + pkg:// tree check
# ---------------------------------------------------------------------------
cons = os.path.join(scratch, "pkg_consumer")
os.makedirs(os.path.join(cons, "graphs"), exist_ok=True)
with open(os.path.join(cons, "package.xml"), "w") as f:
    f.write(
        """<?xml version="1.0"?>
<package format="3">
  <name>pkg_consumer</name>
  <version>0.1.0</version>
  <description>Consumer package</description>
  <maintainer email="dev@example.com">fw dev</maintainer>
  <license>MIT</license>
  <buildtool_depend>ament_cmake</buildtool_depend>
  <depend>fw</depend>
  <export><build_type>ament_cmake</build_type></export>
</package>
"""
    )
with open(os.path.join(cons, "CMakeLists.txt"), "w") as f:
    f.write(
        """cmake_minimum_required(VERSION 3.16)
project(pkg_consumer LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
find_package(ament_cmake REQUIRED)
find_package(fw REQUIRED)
fw_add_blocks()
ament_package()
"""
    )

# What the editor asks for before it writes (--edits): a block's and a struct's type of another fw package brings that
# package into the build's two files, as fw scaffold does by itself
for spec in (
    {"kind": "params", "name": "P", "fields": [{"name": "limits", "type": "PlainLimits"}]},
    {
        "kind": "algorithm",
        "name": "A",
        "inputs": [{"name": "s", "type": {"id": "pkg_provider/SensorSample"}, "role": "trigger"}],
    },
):
    text = json.dumps({"fw_spec": "1.3", **spec})
    for args, what in ((["scaffold", "--spec", "-", "--edits"], "edits"), (["spec", "check", "--json"], "build")):
        r = subprocess.run(
            [fw_bin, *args, "--root", cons], input=text, env=installed_env, capture_output=True, text=True
        )
        out = json.loads(r.stdout) if r.stdout.strip() else {}
        if what == "edits":
            brought = {e["file"] for e in out.get("edits", [])} == {"CMakeLists.txt", "package.xml"}
        else:
            brought = out.get("derived", {}).get("build") == ["pkg_provider"]
        check(brought, f"fw {' '.join(args)} of {spec['name']}, a type of another package: {r.stdout} {r.stderr}")

# Scaffold a block using the installed provider's type!
r = run(
    [
        fw_bin,
        "scaffold",
        "use_sample",
        "--kind",
        "algorithm",
        "--input",
        "s=pkg_provider/SensorSample",
        "--output",
        "y=fw/float64",
        "--root",
        cons,
    ],
    env=installed_env,
)
check(r.returncode == 0, f"fw scaffold cross-pkg failed: {r.stdout} {r.stderr}")
cpp_path = os.path.join(cons, "algorithms", "use_sample", "use_sample.cpp")
cpp_txt = pathlib.Path(cpp_path).read_text() if os.path.isfile(cpp_path) else ""
check('#include "pkg_provider/types/sensor_sample.hpp"' in cpp_txt, f"missing cross-pkg include:\n{cpp_txt}")
# Call SensorSample::norm() (defined in libpkg_provider_fw_types.so) to prove actual shared library linkage!
cpp_txt = cpp_txt.replace(
    "void use_sample(const pkg_provider::SensorSample& s, double& y) {",
    "void use_sample(const pkg_provider::SensorSample& s, double& y) {\n    y = s.norm();",
)
pathlib.Path(cpp_path).write_text(cpp_txt)

cmake_txt = pathlib.Path(cons, "CMakeLists.txt").read_text()
xml_txt = pathlib.Path(cons, "package.xml").read_text()
check(
    "find_package(pkg_provider REQUIRED)" in cmake_txt and "pkg_provider::types" in cmake_txt,
    f"consumer CMakeLists:\n{cmake_txt}",
)
check("<depend>pkg_provider</depend>" in xml_txt, f"consumer package.xml:\n{xml_txt}")

# fw types says which of an installed package's types are its FW_PARAMS and FW_HARDWARE, for the editor's menus: a
# struct of the project can then have one as a field, which is built below
r = run([fw_bin, "types", "--json", "--root", cons], env=installed_env)
said = {t["id"]: t.get("struct") for t in json.loads(r.stdout)["types"] if t["group"] == "pkg_provider"}
check(
    said
    == {
        "PlainLimits": "params",
        "pkg_provider::GainParams": "params",
        "pkg_provider::AmpHardware": "hardware",
        "pkg_provider/SensorSample": None,
    },
    f"fw types: the structs of an installed package: {said}",
)

# A file validator: the one source of the consumer's types library, which no block calls into
for spec in (
    {
        "kind": "params",
        "name": "UseParams",
        "fields": [{"name": "limits", "type": "PlainLimits"}, {"name": "gains", "type": "pkg_provider::GainParams"}],
    },
    {
        "kind": "algorithm",
        "name": "UseNested",
        "inputs": [
            {"name": "tick", "type": {"id": "fw/bool"}, "role": "trigger"},
            {"name": "params", "type": {"id": "pkg_consumer::UseParams"}, "role": "latest"},
        ],
    },
    {"kind": "file_validator", "name": "clean"},
    {
        "kind": "algorithm",
        "name": "KeepDb",
        "period": {"period": 100000000},
        "resources": [{"name": "db", "type": {"id": "fw/File"}, "access": "read_write"}],
    },
):
    r = subprocess.run(
        [fw_bin, "scaffold", "--spec", "-", "--root", cons],
        input=json.dumps({"fw_spec": "1.3", **spec}),
        env=installed_env,
        capture_output=True,
        text=True,
    )
    check(r.returncode == 0, f"fw scaffold --spec {spec['name']} failed: {r.stdout} {r.stderr}")

# Build consumer cleanly against the installed RO .deb prefix!
cons_b = os.path.join(scratch, "cons_build")
cons_i = os.path.join(scratch, "cons_install")
r = run(
    ["cmake", "-S", cons, "-B", cons_b, "-DCMAKE_BUILD_TYPE=Release", f"-DCMAKE_INSTALL_PREFIX={cons_i}"],
    env=installed_env,
)
check(r.returncode == 0, f"consumer cmake configure failed:\n{r.stdout}\n{r.stderr}")
r = run(["cmake", "--build", cons_b, "--parallel"], env=installed_env)
check(r.returncode == 0, f"consumer cmake build failed:\n{r.stdout}\n{r.stderr}")
r = run(["cmake", "--install", cons_b], env=installed_env)
check(r.returncode == 0, f"consumer cmake install failed:\n{r.stdout}\n{r.stderr}")

# Check a consumer graph referencing `pkg://pkg_provider/check.tree.yaml`!
cons_graph = os.path.join(cons, "graphs", "main.graph.yaml")
with open(cons_graph, "w") as f:
    f.write(
        """version: 1
ros_distro: humble
boxes:
  main:
    blocks:
      remote_bt: { tree: pkg://pkg_provider/check.tree.yaml }
edges: []
"""
    )
cons_env = installed_env.copy()
cons_env["AMENT_PREFIX_PATH"] = cons_i + ":" + installed_env["AMENT_PREFIX_PATH"]
r = run([fw_bin, "check", cons_graph], env=cons_env)
check(r.returncode == 0, f"fw check with pkg:// tree failed:\n{r.stdout}\n{r.stderr}")

check("package.xml does not name" not in r.stderr, f"a named dependency warned:\n{r.stderr}")

# The validator that a graph names is registered: the consumer's types library is loaded with its blocks
db_graph = os.path.join(cons, "graphs", "db.graph.yaml")
with open(db_graph, "w") as f:
    f.write(
        """version: 1
ros_distro: humble
boxes:
  main:
    resources:
      db: { plugin: "data://db/run.db", backup_on_open: true, keep: 3,
            after_crash: restore_last_clean, validate: clean }
    blocks:
      keep: { algorithm: KeepDb }
edges:
  - db -> keep.db
"""
    )
os.makedirs(os.path.join(cons, "data", "db"))
pathlib.Path(cons, "data", "db", "run.db").write_text("x")
r = run([fw_bin, "check", db_graph], env=cons_env)
check(r.returncode == 0, f"fw check with a validator of the package's types/ failed:\n{r.stdout}\n{r.stderr}")
os.remove(db_graph)

# 4b. An installed package used only in YAML (here a pkg:// tree; a sub-graph or a block type alike) must be a
# package.xml dependency: nothing links it, so the .deb would install without it. fw check warns, fw pack refuses.
xml_path = os.path.join(cons, "package.xml")
pathlib.Path(xml_path).write_text(xml_txt.replace("<depend>pkg_provider</depend>", ""))
r = run([fw_bin, "check", cons_graph], env=cons_env)
check(
    r.returncode == 0
    and "package.xml does not name pkg_provider, which this graph uses: pkg://pkg_provider/check.tree.yaml (remote_bt)"
    in r.stderr,
    f"fw check without the depend:\n{r.stderr}",
)
r = run([fw_bin, "check", "--json", cons_graph], env=cons_env)
diags = json.loads(r.stdout)["diagnostics"] if r.stdout.strip() else []
dep = [d for d in diags if d.get("code") == "package_depend"]
check(
    len(dep) == 1 and dep[0]["severity"] == "warning" and dep[0]["blocks"] == ["remote_bt"] and dep[0]["line"] == 6,
    f"fw check --json without the depend: {r.stdout}",
)
r = run([fw_bin, "pack", "--root", cons, "--allow-todo", "-o", os.path.join(scratch, "cons_deb")], env=cons_env)
check(
    r.returncode != 0
    and "pkg_provider: graphs/main.graph.yaml: pkg://pkg_provider/check.tree.yaml (remote_bt)" in r.stderr
    and not os.path.isdir(os.path.join(scratch, "cons_deb")),
    f"fw pack without the depend:\n{r.stdout}\n{r.stderr}",
)
# A graph under systems/ is not installed: it may use packages the project does not depend on
os.makedirs(os.path.join(cons, "systems"), exist_ok=True)
sys_graph = os.path.join(cons, "systems", "main.graph.yaml")
shutil.copy(cons_graph, sys_graph)
r = run([fw_bin, "check", sys_graph], env=cons_env)
check(r.returncode == 0 and "package.xml does not name" not in r.stderr, f"a systems/ graph warned:\n{r.stderr}")
os.remove(sys_graph)
pathlib.Path(xml_path).write_text(
    xml_txt.replace("<depend>pkg_provider</depend>", "<exec_depend>pkg_provider</exec_depend>")
)
r = run([fw_bin, "check", cons_graph], env=cons_env)
check(r.returncode == 0 and "package.xml does not name" not in r.stderr, f"an exec_depend still warned:\n{r.stderr}")
pathlib.Path(xml_path).write_text(xml_txt)

make_writable_tree(scratch)
finish()
