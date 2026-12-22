"""One stage of tests/check_fw_isaac.py (the stages fw runs against fw_sim's Isaac world: docker/isaac_smoke.sh) against
the mock world, so that ctest runs every stage: s1 stood broken for three weeks, from 85fe765 on, because its graph was
read against a real world only. Installs the sample blocks into the scratch folder, as tests/check_fw_sim.py does, and
gives the stage a DDS domain of its own: the mock's topics are global, and ctest's domains (CMakeLists.txt) come round
again every 101 tests.

usage: check_fw_isaac_mock.py <fw> <fw_container> <build dir> <scratch dir> <source dir> <stage> <domain>
"""

import os
import shutil
import subprocess
import sys

fw, fw_container, build_dir, scratch, source, stage, domain = sys.argv[1:8]
shutil.rmtree(scratch, ignore_errors=True)
prefix = os.path.join(scratch, "install")
r = subprocess.run(
    ["cmake", "--install", build_dir, "--component", "fw_sample_ros", "--prefix", prefix],
    capture_output=True,
    text=True,
)
if r.returncode != 0:
    print("FAIL: install:", r.stderr, flush=True)
    sys.exit(1)
env = dict(os.environ)
env["ROS_DOMAIN_ID"] = domain
os.makedirs(os.path.join(scratch, "run"))
env["XDG_RUNTIME_DIR"] = os.path.join(scratch, "run")
env["TMPDIR"] = scratch  # check_fw_isaac.py's project and logs, kept for a failure
sys.exit(
    subprocess.call(
        [
            sys.executable,
            os.path.join(source, "tests", "check_fw_isaac.py"),
            "--stage",
            stage,
            "--mock",
            "--fw",
            fw,
            "--fw-container",
            fw_container,
            "--prefix",
            prefix,
            "--robot",
            os.path.join(source, "tests", "fixtures", "sim", "rover", "robot.yaml"),
            "--source",
            source,
        ],
        env=env,
    )
)
