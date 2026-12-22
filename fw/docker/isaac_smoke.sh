#!/bin/bash
# tests/check_fw_isaac.py against a simulated world already running on this host (the fw_sim extension's Isaac Sim),
# from fw-dev:humble on the host network. Builds in /cache (only what changed), then runs one stage:
#   docker run --rm --network host -e ROS_DOMAIN_ID=77 -v fw-sim-cache:/cache -v <path>/fw:/src:ro fw-dev:humble \
#       bash /src/docker/isaac_smoke.sh s1|s2|s3|s5|s6|s7 [--instance r1] [--seconds 10] [--mock]
# --mock: the mock world instead of a running one (to try the check itself)
set -eo pipefail
source /opt/ros/humble/setup.bash
mkdir -p /cache/w /cache/ws/src
tar -C /src --exclude=./editor --exclude=./viewer --exclude=./host --exclude=./build --exclude=./build-tsan --exclude=./build-base -cf - . | tar -C /cache/w -xf -
if [ ! -f /cache/ws/install/setup.bash ]; then
    cp -R /cache/w/fw_msgs /cache/w/tests/fw_test_msgs /cache/ws/src/
    (cd /cache/ws && colcon build --packages-select fw_msgs fw_test_msgs > /cache/ws/colcon.log 2>&1) || {
        cat /cache/ws/colcon.log
        exit 1
    }
fi
set +u
source /cache/ws/install/setup.bash
[ -f /cache/b/build.ninja ] || cmake -S /cache/w -B /cache/b -G Ninja -DCMAKE_BUILD_TYPE=Release > /dev/null
cmake --build /cache/b > /cache/build.log 2>&1 || {
    grep -E "error|FAILED" /cache/build.log | head -40
    exit 1
}
cmake --install /cache/b --component fw_sample_ros --prefix /cache/sample > /dev/null
stage=$1
shift
exec python3 /cache/w/tests/check_fw_isaac.py --stage "$stage" --fw /cache/b/fw --fw-container /cache/b/fw_container \
    --prefix /cache/sample --robot /cache/w/tests/fixtures/sim/rover/robot.yaml --source /cache/w "$@"
