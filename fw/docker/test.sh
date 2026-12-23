#!/bin/bash
# Linux verification: builds fw_msgs (and the test-only fw_test_msgs) and fw, then runs every test. Run inside fw-dev:humble:
#   docker run --rm --cap-add SYS_NICE --ulimit rtprio=99 -v <path>/fw:/src:ro fw-dev:humble bash /src/docker/test.sh [ctest args]
# (SYS_NICE / rtprio let test_priority check realtime boxes; priority_denied drops them again with prlimit / setpriv.)
# BUILD_TYPE (default Release) selects the CMake build type. CCACHE_DIR set: built through ccache (CI). A compiler warning fails the build (FW_WARNINGS_AS_ERRORS).
# FW_SANITIZE set: built with the compiler's run-time checks (docker/sanitize.sh).
# With a volume at /cache (-v <volume>:/cache) the build is kept there and only what changed is built again (tar keeps
# the files' times); docker/test_all.sh runs it so. One volume per checkout: two source trees in one build mix up.
# With a directory at /logs (-v <dir>:/logs) a failed run leaves the tests' logs there (CI uploads them).
set -eo pipefail
source /opt/ros/humble/setup.bash
if [ -d /cache ]; then W=/cache/w B=/cache/b WS=/cache/ws; else W=/w B=/w/b WS=/ws; fi
rm -rf "$W" && mkdir -p "$W" "$B"
touch "$B/.copying"
tar -C /src --exclude=./editor --exclude=./host --exclude=./viewer/node_modules --exclude=./viewer/dist --exclude=./viewer/.vscode-test \
    --exclude=./build --exclude=./build-tsan --exclude=./build-base -cf - . | tar -C "$W" -xf -
# A file edited while the last build ran is older than its object and would not be built again: what changed since the
# copy of that build gets the time of now
if [ -f "$B/.copied" ]; then find "$W" -type f -newer "$B/.copied" -exec touch {} +; fi
rm -rf "$WS/src" && mkdir -p "$WS/src"
cp -a "$W/fw_msgs" "$W/tests/fw_test_msgs" "$WS/src/"
(cd "$WS" && colcon build --packages-select fw_msgs fw_test_msgs > "$WS/colcon.log" 2>&1) || {
    cat "$WS/colcon.log"
    exit 1
}
set +u
source "$WS/install/setup.bash"
# BUILD_TESTING set every time: docker/package.sh builds in the same /cache/b with it off
# CCACHE_DIR set (CI, which keeps it between runs): compiled through ccache
cmake -S "$W" -B "$B" -G Ninja -DCMAKE_BUILD_TYPE="${BUILD_TYPE:-Release}" -DBUILD_TESTING=ON -DFW_WARNINGS_AS_ERRORS=ON \
    -DFW_SANITIZE="$FW_SANITIZE" \
    ${CCACHE_DIR:+-DCMAKE_CXX_COMPILER_LAUNCHER=ccache -DCMAKE_C_COMPILER_LAUNCHER=ccache} | grep "fw:" || true
# The build's own exit code: with a kept build, the programs of an earlier build are there even when this one failed
if ! cmake --build "$B" > "$B/build.log" 2>&1; then
    grep -E "error|warning:|FAILED|required from" "$B/build.log" | head -60 || tail -40 "$B/build.log"
    echo "build failed (the whole log: $B/build.log)"
    exit 1
fi
mv "$B/.copying" "$B/.copied"
cd "$B"
export PATH="$PWD:$PATH" # fw_container starts fw_agent from the PATH, as an installed fw does
status=0
ctest --output-on-failure --timeout 180 "$@" || status=$?
# A test failed and a directory is at /logs (-v <dir>:/logs; CI keeps it): ctest's log and the logs in the tests'
# scratch directories (the processes a test started write theirs there)
if [ "$status" != 0 ] && [ -d /logs ]; then
    cp Testing/Temporary/LastTest.log /logs/ 2> /dev/null || true
    find . -maxdepth 4 \( -path './*_scratch/*' -o -path './my robots*' \) -name '*.log' -exec cp --parents {} /logs/ \;
fi
exit "$status"
