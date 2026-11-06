#!/bin/bash
# Linux verification (Appendix D): builds fw_msgs (and the test-only fw_test_msgs) and fw, then runs every test. Run inside fw-dev:humble:
#   docker run --rm --cap-add SYS_NICE --ulimit rtprio=99 -v <path>/fw:/src:ro fw-dev:humble bash /src/docker/test.sh [ctest args]
# (SYS_NICE / rtprio let test_priority check realtime boxes; priority_denied drops them again with prlimit / setpriv.)
# BUILD_TYPE (default Release) selects the CMake build type.
set -eo pipefail
source /opt/ros/humble/setup.bash
mkdir /w && tar -C /src --exclude=./editor --exclude=./build --exclude=./build-tsan --exclude=./build-base -cf - . | tar -C /w -xf -
cd /w
mkdir -p /ws/src
cp -r /w/fw_msgs /w/tests/fw_test_msgs /ws/src/
(cd /ws && colcon build --packages-select fw_msgs fw_test_msgs > /ws/colcon.log 2>&1) || { cat /ws/colcon.log; exit 1; }
set +u
source /ws/install/setup.bash
cmake -S . -B b -G Ninja -DCMAKE_BUILD_TYPE="${BUILD_TYPE:-Release}" | grep "fw:" || true
cmake --build b 2>&1 | grep -E "error|warning:|FAILED" || true
test -x b/test_container || { echo "build failed"; cmake --build b 2>&1 | tail -40; exit 1; }
cd b
export PATH="$PWD:$PATH"  # fw_container starts fw_agent from the PATH (§4.11), as an installed fw does
ctest --output-on-failure --timeout 180 "$@"
