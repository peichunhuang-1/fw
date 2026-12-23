#!/bin/bash
# Every test in a build with the compiler's run-time checks (CONTRIBUTING.md, "Before a pull request"):
#   docker/sanitize.sh address [ctest args]    memory used after it is freed or past its end, undefined behaviour
#   docker/sanitize.sh thread  [ctest args]    two threads at the same data without a lock or an atomic, lock cycles
#                                              e.g. docker/sanitize.sh thread -R '^(container|fw_job)$'
# Fails when a test does, or when any program that a test ran reported something. The programs run 2 to 10 times slower
# than in a normal build: a test that only runs into its own time limit here says nothing about fw.
#   FW_TEST_VOLUME=<name>    the volume of the C++ build (default one for this checkout and kind of check)
#   FW_DEV_IMAGE=<image>     the image to build and test in (default fw-dev:humble)
set -eo pipefail
FW=$(cd "$(dirname "$0")/.." && pwd)
case ${1:-} in
# Leaks are not looked for: rcutils and the message types' libraries leave some in every ROS process
address) CHECKS=address,undefined SETUP="ASAN_OPTIONS=detect_leaks=0:detect_stack_use_after_return=1:log_path=/cache/reports/r" ;;
thread) CHECKS=thread SETUP="TSAN_OPTIONS=second_deadlock_stack=1:suppressions=/src/tests/tsan.supp:log_path=/cache/reports/r" ;;
*)
    sed -n '2,5s/^# \{0,1\}//p' "$0" >&2
    exit 2
    ;;
esac
KIND=$1
shift
VOLUME=${FW_TEST_VOLUME:-fw-test-$KIND-$(printf %s "$FW" | sha1sum | cut -c1-8)}
# seccomp=unconfined: ThreadSanitizer needs the addresses not to be random (setarch -R), which docker forbids otherwise
docker run --rm --cap-add SYS_NICE --ulimit rtprio=99 --security-opt seccomp=unconfined --shm-size=1g \
    -e FW_SANITIZE="$CHECKS" -e BUILD_TYPE=RelWithDebInfo -e "$SETUP" -e UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 \
    -v "$VOLUME:/cache" -v "$FW:/src:ro" "${FW_DEV_IMAGE:-fw-dev:humble}" setarch "$(uname -m)" -R bash -c '
        mkdir -p /cache/reports && rm -f /cache/reports/r.*
        status=0
        bash /src/docker/test.sh -j "$((($(nproc) + 1) / 2))" --timeout 600 "$@" || status=$?
        if [ -n "$(ls /cache/reports)" ]; then
            cat /cache/reports/*
            echo "== what was reported, and how often"
            cat /cache/reports/* | grep -E "^SUMMARY:|runtime error:" | sort | uniq -c | sort -rn
            exit 1
        fi
        exit $status' sanitize "$@"
