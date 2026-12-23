#!/bin/bash
# The tests whose result can depend on timing, run again and again on as few CPUs as CI's runners have, so that a race
# shows on this machine before a pull request runs into it (CONTRIBUTING.md, "Before a pull request"). They are the
# tests with the ctest label timing (fw/CMakeLists.txt): threads, clocks, processes, DDS. Builds as docker/test_all.sh
# does (its volume, every CPU), then runs them in fw-dev:humble on the first FW_STRESS_CPUS CPUs only (--cpuset-cpus: at
# most that many threads run at once, as on a runner), FW_STRESS_JOBS side by side, each until it fails or has passed
# <repeats> times.
#   docker/stress.sh [repeats] [ctest args]      e.g. docker/stress.sh                    (10 times each, half an hour)
#                                                     docker/stress.sh 50 -R '^fw_sim'    (what a change is about)
#   FW_STRESS_CPUS=<n>       the CPUs the tests get (default 2, as GitHub's runners for a private repository)
#   FW_STRESS_JOBS=<n>       tests side by side (default 2: each gets about one CPU, slower than CI: races show sooner)
#   FW_TEST_VOLUME=<name>    the volume of the C++ build (default docker/test_all.sh's for this checkout)
#   FW_DEV_IMAGE=<image>     the image to build and test in (default fw-dev:humble)
set -eo pipefail
FW=$(cd "$(dirname "$0")/.." && pwd)
REPEATS=10
if [[ ${1:-} =~ ^[0-9]+$ ]]; then
    REPEATS=$1
    shift
fi
VOLUME=${FW_TEST_VOLUME:-fw-test-$(printf %s "$FW" | sha1sum | cut -c1-8)}
CPUS=${FW_STRESS_CPUS:-2}
JOBS=${FW_STRESS_JOBS:-2}
DEV=${FW_DEV_IMAGE:-fw-dev:humble}
RUN=(docker run --rm --cap-add SYS_NICE --ulimit rtprio=99 -v "$VOLUME:/cache" -v "$FW:/src:ro")

echo "== build ($DEV, volume $VOLUME, every CPU), and the tests it will run"
"${RUN[@]}" "$DEV" bash /src/docker/test.sh -N -L timing "$@"
echo "== each of them until it fails or has passed $REPEATS times, on $CPUS CPUs, $JOBS side by side"
start=$(date +%s)
status=0
"${RUN[@]}" --cpuset-cpus "0-$((CPUS - 1))" "$DEV" \
    bash /src/docker/test.sh -L timing --repeat until-fail:"$REPEATS" -j "$JOBS" "$@" || status=$?
mins=$((($(date +%s) - start) / 60))
if [ "$status" = 0 ]; then
    echo "== passed ($mins min)"
else
    echo "== failed ($mins min): CI would have met it some day; CONTRIBUTING.md, \"When a check fails\""
fi
exit $status
