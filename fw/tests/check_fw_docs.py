"""fw docs and what goes with it: the Doxygen XML fixtures, the official types' pages, --help, doctor, completion.

usage: check_fw_docs.py <fw> <fw_docgen> <build_dir> <scratch_dir> <source_dir>
"""

import json
import os
import pathlib
import re
import shutil
import subprocess
import sys

fw_bin, docgen_bin, build_dir, scratch, source_dir = sys.argv[1:6]
failures = []


def check(cond, what):
    if not cond:
        failures.append(what)
        print("FAIL:", what, flush=True)


def run(cmd, cwd=None, env=None):
    return subprocess.run(cmd, cwd=cwd, env=env, capture_output=True, text=True, timeout=60)


shutil.rmtree(scratch, ignore_errors=True)
os.makedirs(scratch, exist_ok=True)

# ---------------------------------------------------------------------------
# 1. Doxygen XML fixture gate (edge cases: macros, comma fields, alias, nested
#    struct/enum, FW_PARAMS, FW_HARDWARE, FW_ENUM, VIEW, COW, service, #ifdef, comments)
# ---------------------------------------------------------------------------
fixture_hpp = os.path.join(scratch, "fixture_types.hpp")
with open(fixture_hpp, "w") as f:
    f.write(
        """#pragma once
/// @file
/// Edge-case fixture header.

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace fx {

/// Row-major 2x2 matrix alias.
using Mat2 = std::array<double, 4>;

/// Operating mode enum.
enum class Mode : std::uint8_t {
    Idle = 0,     ///< Waiting for trigger
    Running = 1,  // plain trailing comment
};

/// Composite message with nested struct, comma fields, and conditional compilation.
struct Sample {
    struct Meta {
        std::uint32_t seq = 0;  ///< sequence counter
        std::string tag;        // plain tag comment
    };
    enum class Quality : std::uint8_t { bad = 0, good = 1 };
    double x = 0, y = 0, z = 0;
    Mat2 cov{};
    Meta meta;
    Quality quality = Quality::good;
#ifdef FX_OPTIONAL_FIELD
    double optional_val = 42.0;
#endif
#if 0
    double dead_val = 0.0;
#endif
};

struct DriveHw {
    double wheel_radius = 0;  // m
    double max_rpm = 0;
};

struct FilterParams {
    double alpha = 0.5;
    bool debug_draw = false;
};

struct Atlas {
    int nodes = 0;
};

struct LookupSrv {
    struct Request { std::string key; };
    struct Response { bool found = false; std::string value; };
};

}  // namespace fx

FW_ENUM(fx::Mode, "fx/Mode", Idle, Running)
FW_REGISTER_TYPE(fx::Sample, "fx/Sample", geometry_msgs::msg::Point)
FW_REGISTER_TYPE(fx::Atlas, "fx/Atlas", VIEW(std_msgs::msg::String, &atlas_view))
FW_COW_TYPE(fx::Atlas, nodes)
FW_HARDWARE(fx::DriveHw,
            FIELD(wheel_radius, UNIT("m"), DESC("Wheel radius")),
            FIELD(max_rpm, UNIT("rpm"), DESC("Maximum wheel RPM")))
FW_PARAMS(fx::FilterParams,
          GROUP("tuning", PERSIST(ask), APPLY(immediate), FIELD(alpha, DEFAULT(0.5), RANGE(0.0, 1.0), DESC("Smoothing factor"))),
          GROUP("debug", PERSIST(never), FIELD(debug_draw, DEFAULT(false), KEY("draw"))))
"""
    )

fixture_json = os.path.join(scratch, "fixture.json")
r = run([docgen_bin, "--fixture", "--out-json", fixture_json, fixture_hpp])
check(r.returncode == 0, f"fw_docgen --fixture failed: {r.stderr}")
fx = json.loads(pathlib.Path(fixture_json).read_text())
fx_by_id = {t["id"]: t for t in fx["types"]}

# Verify alias
aliases = {a["cpp"]: a for a in fx["aliases"]}
check("fx::Mat2" in aliases and "std::array<double, 4>" in aliases["fx::Mat2"]["target"], f"alias missing: {aliases}")

# Verify Sample: comma-split x/y/z, nested Meta, nested Quality enum, #ifdef omitted, #if 0 omitted
sample = fx_by_id.get("fx/Sample")
check(sample is not None, f"fx/Sample missing: {list(fx_by_id)}")
if sample:
    fnames = [fld["name"] for fld in sample["fields"]]
    check(fnames == ["x", "y", "z", "cov", "meta", "quality"], f"Sample fields wrong: {fnames}")
    check("optional_val" not in fnames and "dead_val" not in fnames, f"#ifdef/#if 0 leaked: {fnames}")
    check(sample["wire"] == "geometry_msgs/msg/Point" and sample["cross_box"], f"Sample wire wrong: {sample}")
    check(
        len(sample["nested_types"]) == 1 and sample["nested_types"][0]["name"] == "Meta",
        f"nested Meta missing: {sample}",
    )
    check(
        len(sample["nested_enums"]) == 1 and sample["nested_enums"][0]["name"] == "Quality",
        f"nested enum missing: {sample}",
    )
    meta_fields = {fld["name"]: fld["description"] for fld in sample["nested_types"][0]["fields"]}
    check("sequence counter" in meta_fields.get("seq", ""), f"///< doc missing: {meta_fields}")
    check("plain tag comment" in meta_fields.get("tag", ""), f"plain // fallback missing: {meta_fields}")

# Verify #ifdef enabled with --predefined
fixture_json_def = os.path.join(scratch, "fixture_def.json")
r = run([docgen_bin, "--fixture", "--predefined", "FX_OPTIONAL_FIELD", "--out-json", fixture_json_def, fixture_hpp])
check(r.returncode == 0, f"fw_docgen --fixture --predefined failed: {r.stderr}")
fx_def = {t["id"]: t for t in json.loads(pathlib.Path(fixture_json_def).read_text())["types"]}
check(
    "optional_val" in [fld["name"] for fld in fx_def["fx/Sample"]["fields"]],
    "#ifdef with --predefined missing optional_val",
)

# Verify FW_ENUM
mode = fx_by_id.get("fx/Mode")
check(mode is not None and mode["kind"] == "enum" and len(mode["enum_values"]) == 2, f"fx/Mode wrong: {mode}")
if mode:
    check("Waiting for trigger" in mode["enum_values"][0]["description"], f"enum ///< doc missing: {mode}")

# Verify FW_REGISTER_TYPE VIEW + FW_COW_TYPE
atlas = fx_by_id.get("fx/Atlas")
check(
    atlas is not None and atlas["view"] == "std_msgs/msg/String" and not atlas["cross_box"] and atlas["cow"],
    f"fx/Atlas wrong: {atlas}",
)

# Verify FW_HARDWARE
hw = fx_by_id.get("fx::DriveHw")
check(hw is not None and hw["kind"] == "hardware", f"fx::DriveHw missing: {hw}")
if hw:
    hw_f = {fld["name"]: fld for fld in hw["fields"]}
    check(
        hw_f["wheel_radius"]["unit"] == "m" and hw_f["wheel_radius"]["description"] == "Wheel radius",
        f"DriveHw unit/desc: {hw_f}",
    )
    check(hw_f["max_rpm"]["unit"] == "rpm", f"DriveHw max_rpm unit: {hw_f}")

# Verify FW_PARAMS (GROUP, PERSIST, APPLY, RANGE, DEFAULT, DESC, KEY)
params = fx_by_id.get("fx::FilterParams")
check(params is not None and params["kind"] == "params", f"fx::FilterParams missing: {params}")
if params:
    pf = {fld["name"]: fld for fld in params["fields"]}
    check(
        pf["alpha"]["range"] == ["0.0", "1.0"] and pf["alpha"]["group"] == "tuning" and pf["alpha"]["apply_immediate"],
        f"alpha meta: {pf['alpha']}",
    )
    check(
        pf["debug_draw"]["persist"] == "never" and pf["debug_draw"]["key"] == "draw",
        f"debug_draw meta: {pf['debug_draw']}",
    )

# Verify service struct detection (paired Request/Response)
srv = fx_by_id.get("fx::LookupSrv")
check(srv is not None and srv["kind"] == "service" and len(srv["nested_types"]) == 2, f"service detection wrong: {srv}")

# ---------------------------------------------------------------------------
# 2. Official built-in type completeness + broken links
# ---------------------------------------------------------------------------
api_docs_dir = os.path.join(build_dir, "fw_generated", "api_docs")
api_index = json.loads(pathlib.Path(api_docs_dir, "docs_index.json").read_text())
api_by_id = {t["id"]: t for t in api_index["types"]}

# Every message declared in include/fw/ros/msgs/*.hpp must exist in docs_index.json
msgs_dir = os.path.join(source_dir, "include", "fw", "ros", "msgs")
expected_ids = {
    "fw/bool",
    "fw/int32",
    "fw/int64",
    "fw/float32",
    "fw/float64",
    "fw/string",
    "fw/BtStatus",
    "fw/BtTrace",
    "fw/BtTreeInfo",
    "fw/BtCheckpoint",
    "fw/File",
    "fw/WriteFileResponse",
    "fw/TfBuffer",
}
for hdr in sorted(os.listdir(msgs_dir)):
    if hdr in ("all.hpp", "detail.hpp") or not hdr.endswith(".hpp"):
        continue
    src = pathlib.Path(msgs_dir, hdr).read_text()
    for name in re.findall(r"^FW_ROS_(?:STAMPED_)?MESSAGE\((\w+),", src, re.M):
        expected_ids.add("fw/" + name)
    for name in re.findall(r'^FW_REGISTER_TYPE\(fw::(\w+),\s*"fw/\w+"', src, re.M):
        expected_ids.add("fw/" + name)

missing_ids = sorted(expected_ids - set(api_by_id))
check(not missing_ids, f"built-in types missing from docs_index.json: {missing_ids}")
check(
    "fw/internal/Reply" not in api_by_id and "fw/internal/Request" not in api_by_id,
    "internal types leaked into docs_index.json",
)

# Verify no broken relative links in generated Markdown or HTML
for root_d, _, files in os.walk(api_docs_dir):
    for fn in files:
        fpath = os.path.join(root_d, fn)
        txt = pathlib.Path(fpath).read_text()
        if fn.endswith(".md"):
            for target in re.findall(r"\]\(([^)]+\.md)\)", txt):
                resolved = os.path.normpath(os.path.join(root_d, target))
                check(os.path.isfile(resolved), f"broken md link {target} in {fpath}")
        elif fn.endswith(".html"):
            for target in re.findall(r'href="([^"]+\.html)"', txt):
                resolved = os.path.normpath(os.path.join(root_d, target))
                check(os.path.isfile(resolved), f"broken html link {target} in {fpath}")

# ---------------------------------------------------------------------------
# 3. fw docs show (--expand, --json) and fw docs list on official types
# ---------------------------------------------------------------------------
r = run([fw_bin, "docs", "list", "--json"])
check(r.returncode == 0, f"fw docs list --json failed: {r.stderr}")
cli_list = json.loads(r.stdout)
cli_ids = {t["id"] for t in cli_list["types"]}
check(expected_ids.issubset(cli_ids), f"fw docs list missing built-in types: {sorted(expected_ids - cli_ids)}")

r = run([fw_bin, "docs", "show", "fw/PoseStamped", "--expand"])
check(r.returncode == 0, f"fw docs show fw/PoseStamped failed: {r.stderr}")
check("fw/ros/msgs/geometry.hpp" in r.stdout and "geometry_msgs/msg/PoseStamped" in r.stdout, r.stdout)
check(
    "position" in r.stdout and "orientation" in r.stdout and "double w = 1" in r.stdout,
    f"recursive expand failed: {r.stdout}",
)

r = run([fw_bin, "docs", "show", "fw/Path", "--expand", "--json"])
check(r.returncode == 0, f"fw docs show fw/Path --expand --json failed: {r.stderr}")
path_j = json.loads(r.stdout)
check("StampedPose" in path_j["expanded"] and "Quaternion" in path_j["expanded"], f"Path expand wrong: {path_j}")

r = run([fw_bin, "docs", "show", "fw/BatteryState", "--json"])
check(r.returncode == 0, f"fw docs show fw/BatteryState failed: {r.stderr}")
bat_j = json.loads(r.stdout)["type"]
check({e["name"] for e in bat_j["nested_enums"]} == {"Status", "Health", "Technology"}, f"BatteryState enums: {bat_j}")

r = run([fw_bin, "docs", "show", "fw/File", "--json"])
check(r.returncode == 0, f"fw docs show fw/File failed: {r.stderr}")
file_j = json.loads(r.stdout)["type"]
check(
    len(file_j["fields"]) == 0 and {m["name"] for m in file_j["methods"]} >= {"path", "uri"},
    f"fw/File methods: {file_j}",
)

r = run([fw_bin, "docs", "show", "fw/Image", "--json"])
check(r.returncode == 0, f"fw docs show fw/Image failed: {r.stderr}")
img_j = json.loads(r.stdout)["type"]
check(
    img_j["wire"] == "sensor_msgs/msg/Image" and img_j["stamped"] and "fw::image" in img_j["cmake_target"],
    f"fw/Image wrong: {img_j}",
)

# ---------------------------------------------------------------------------
# 4. User project `fw docs generate`, `list`, `show` + AMENT_PREFIX_PATH overlay
# ---------------------------------------------------------------------------
ekf_root = os.path.join(source_dir, "tests", "fixtures", "ekf_nav")
ekf_out = os.path.join(scratch, "ekf_docs")
r = run([fw_bin, "docs", "generate", "--root", ekf_root, "--out", ekf_out, "--format", "all"])
check(r.returncode == 0, f"fw docs generate on ekf_nav failed: {r.stderr}")
check(os.path.isfile(os.path.join(ekf_out, "docs_index.json")), "ekf docs_index.json missing")
check(os.path.isfile(os.path.join(ekf_out, "index.md")), "ekf index.md missing")
check(os.path.isfile(os.path.join(ekf_out, "html", "index.html")), "ekf html/index.html missing")

r = run([fw_bin, "docs", "show", "ekf_nav::DriveGeometry", "--root", ekf_root, "--json"])
check(r.returncode == 0, f"fw docs show ekf_nav::DriveGeometry failed: {r.stderr}")
dg = json.loads(r.stdout)["type"]
dg_fields = {f["name"]: f for f in dg["fields"]}
check(
    dg["kind"] == "hardware" and dg_fields["wheel_radius"]["unit"] == "m" and dg_fields["max_speed"]["unit"] == "rad/s",
    f"DriveGeometry: {dg}",
)

# Installed package discovery via AMENT_PREFIX_PATH
mock_prefix = os.path.join(scratch, "mock_prefix")
mock_docs = os.path.join(mock_prefix, "share", "mock_pkg", "docs")
os.makedirs(mock_docs, exist_ok=True)
with open(os.path.join(mock_docs, "docs_index.json"), "w") as f:
    json.dump(
        {
            "fw_docs": 1,
            "package": "mock_pkg",
            "version": "1.2.3",
            "fw_version": "0.1.0",
            "types": [
                {
                    "id": "mock_pkg/Reading",
                    "name": "Reading",
                    "package": "mock_pkg",
                    "group": "types",
                    "kind": "type",
                    "cpp": "mock_pkg::Reading",
                    "header": "mock_pkg/types/reading.hpp",
                    "cmake_target": "mock_pkg::types",
                    "ros_package": None,
                    "wire": None,
                    "view": None,
                    "stamped": False,
                    "cross_box": False,
                    "cow": False,
                    "tile": False,
                    "description": "Installed mock sensor reading",
                    "fields": [
                        {
                            "name": "value",
                            "cpp_type": "double",
                            "default": "0",
                            "ref_cpp": None,
                            "description": "raw value",
                            "unit": None,
                            "range": None,
                            "key": None,
                            "group": None,
                            "persist": None,
                            "apply_immediate": False,
                        }
                    ],
                    "nested_enums": [],
                    "nested_types": [],
                    "methods": [],
                    "param_groups": [],
                    "enum_values": [],
                    "used_by": [],
                }
            ],
            "aliases": [],
            "blocks": [],
            "subgraphs": [],
            "trees": [],
        },
        f,
    )
env = os.environ.copy()
env["AMENT_PREFIX_PATH"] = mock_prefix + (":" + env["AMENT_PREFIX_PATH"] if env.get("AMENT_PREFIX_PATH") else "")
r = run([fw_bin, "docs", "show", "mock_pkg/Reading", "--json"], env=env)
check(
    r.returncode == 0 and json.loads(r.stdout)["type"]["package"] == "mock_pkg",
    f"AMENT_PREFIX_PATH docs discovery failed: {r.stdout} {r.stderr}",
)

# ---------------------------------------------------------------------------
# 5. Backward compat (`fw docs`, `fw docs --path`), `--help`, `doctor`, `completion`
# ---------------------------------------------------------------------------
for args in (["docs"], ["docs", "--path"]):
    r = run([fw_bin, *args])
    check(
        r.returncode == 0 and os.path.isfile(os.path.join(r.stdout.strip(), "README.md")),
        f"{args} compat failed: {r.returncode} {r.stdout} {r.stderr}",
    )

for args in (
    ["--help"],
    ["-h"],
    ["--version"],
    ["help"],
    ["help", "docs"],
    ["docs", "--help"],
    ["doctor", "--help"],
    ["check", "--help"],
    ["completion", "--help"],
):
    r = run([fw_bin, *args])
    check(
        r.returncode == 0 and len(r.stdout.strip()) > 0,
        f"{args} should exit 0 with stdout: rc={r.returncode} err={r.stderr}",
    )

r = run([fw_bin, "definitely_not_a_cmd"])
check(r.returncode == 2, f"unknown cmd should exit 2, got {r.returncode}")

r = run([fw_bin, "doctor", "--json"])
check(r.returncode == 0, f"fw doctor --json failed: {r.stderr}")
doc_j = json.loads(r.stdout)
check(
    doc_j["fw_doctor"] == 1
    and doc_j["ok"]
    and doc_j["doxygen"]["ok"]
    and doc_j["api_docs_dir"]
    and doc_j["user_docs_dir"],
    f"doctor json: {doc_j}",
)


# The RMW and the DDS domain: fw's default is Cyclone DDS; Fast DDS, an unset
# RMW and a domain above 101 are warned about
def doctor_with(**over):
    e = os.environ.copy()
    for k, v in over.items():
        if v is None:
            e.pop(k, None)
        else:
            e[k] = v
    r = run([fw_bin, "doctor", "--json"], env=e)
    check(r.returncode == 0, f"fw doctor --json with {over} failed: {r.stderr}")
    return json.loads(r.stdout)


d = doctor_with(RMW_IMPLEMENTATION="rmw_cyclonedds_cpp", ROS_DOMAIN_ID="7")
rmw_warnings = [w for w in d["warnings"] if "RMW" in w or "ROS_DOMAIN_ID" in w]
check(d["rmw"] == "rmw_cyclonedds_cpp" and d["ros_domain_id"] == "7", f"doctor rmw/domain: {d}")
check(rmw_warnings == [], f"doctor with Cyclone and domain 7 warns: {rmw_warnings}")
d = doctor_with(RMW_IMPLEMENTATION="rmw_fastrtps_cpp")
check(any("rmw_fastrtps_cpp" in w and "crash" in w for w in d["warnings"]), f"doctor with Fast DDS: {d['warnings']}")
d = doctor_with(RMW_IMPLEMENTATION=None)
check(d["rmw"] is None and any("RMW_IMPLEMENTATION is not set" in w for w in d["warnings"]), f"doctor with no RMW: {d}")
for dom, says in (("150", "above 101"), ("x", "not a domain ID"), ("233", "not a domain ID")):
    d = doctor_with(ROS_DOMAIN_ID=dom)
    check(any(says in w for w in d["warnings"]), f"doctor with ROS_DOMAIN_ID={dom}: {d['warnings']}")
for dom in ("0", "101"):
    d = doctor_with(ROS_DOMAIN_ID=dom)
    check(not any("ROS_DOMAIN_ID" in w for w in d["warnings"]), f"doctor with ROS_DOMAIN_ID={dom}: {d['warnings']}")
# fw launch says it before it reads the graph (here one that is not there): it needs no DDS to test
e = dict(os.environ, ROS_DOMAIN_ID="150")
r = run([fw_bin, "launch", os.path.join(scratch, "no_such.graph.yaml")], env=e)
check(
    r.returncode != 0 and "fw launch: warning: ROS_DOMAIN_ID 150 is above 101" in r.stderr,
    f"fw launch with domain 150: {r.returncode} {r.stderr}",
)
e["ROS_DOMAIN_ID"] = "100"
r = run([fw_bin, "launch", os.path.join(scratch, "no_such.graph.yaml")], env=e)
check("ROS_DOMAIN_ID" not in r.stderr, f"fw launch with domain 100 warned: {r.stderr}")

r = run([fw_bin, "completion", "bash"])
check(r.returncode == 0 and "_fw_complete" in r.stdout, f"completion bash failed: {r.stderr}")
r = run([fw_bin, "completion", "zsh"])
check(r.returncode == 0 and "#compdef fw" in r.stdout, f"completion zsh failed: {r.stderr}")

if failures:
    print(f"{len(failures)} failure(s)", file=sys.stderr)
    sys.exit(1)
print("OK: check_fw_docs passed")
