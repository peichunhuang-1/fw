#!/bin/bash
# The checks of an fw project in CI: run inside the project's development container, in the project folder.
# Installed with fw (/opt/fw/share/fw/project_ci.sh), so a project is checked the way the fw it is built on checks.
#   bash /opt/fw/share/fw/project_ci.sh [--gpu] [--pack <out>] [--version <deb version>]
# colcon build, colcon test (the project's own tests; those with the CTest label gpu only with --gpu, as a CI machine
# has no GPU: set_tests_properties(<test> PROPERTIES LABELS gpu)), fw check of each graph in graphs/, and with --pack,
# fw pack --verify into <out> (--version for a pre-release, X.Y.Z~rc.N). Used by fw's CI (docker/ci_examples.sh)
# and by the projects' own workflows.
set -eo pipefail
PACK="" VERSION="" GPU=0
while [ $# -gt 0 ]; do
    case "$1" in
    --gpu) GPU=1 ;;
    --pack)
        PACK=${2:?--pack <out>}
        shift
        ;;
    --version)
        VERSION=${2:?--version <deb version>}
        shift
        ;;
    *)
        echo "project_ci.sh: unknown argument $1" >&2
        exit 2
        ;;
    esac
    shift
done
[ -f package.xml ] || {
    echo "project_ci.sh: no package.xml in $PWD: run it in the project folder" >&2
    exit 1
}
step() { echo "== $*"; }
set +u
ROS_DISTRO=${ROS_DISTRO:-humble}
FW_PREFIX=${FW_PREFIX:-/opt/fw}
# shellcheck disable=SC1090  # ROS 2 setup.bash lives under the runtime ROS_DISTRO
source "/opt/ros/$ROS_DISTRO/setup.bash"
# shellcheck disable=SC1090  # fw setup.bash lives under the runtime FW_PREFIX
source "$FW_PREFIX/setup.bash"
set -u
LOG=$(mktemp -d)

step "colcon build ($(fw --version 2> /dev/null | head -1))"
colcon build > "$LOG/build.log" 2>&1 || {
    tail -60 "$LOG/build.log"
    exit 1
}
set +u
source install/setup.bash
set -u

step "colcon test$([ "$GPU" = 1 ] || echo ", without the label gpu")"
CTEST_ARGS=()
[ "$GPU" = 1 ] || CTEST_ARGS=(--ctest-args -LE gpu)
colcon test --event-handlers console_cohesion+ "${CTEST_ARGS[@]}" > "$LOG/test.log" 2>&1 || true
colcon test-result --verbose || {
    tail -80 "$LOG/test.log"
    exit 1
}

step "fw check"
shopt -s nullglob
for g in graphs/*.graph.yaml; do
    fw check "$g"
done

if [ -n "$PACK" ]; then
    step "fw pack"
    # fw pack asks rosdep for the Debian names of package.xml's dependencies
    if [ ! -d "$HOME/.ros/rosdep/sources.cache" ]; then
        # Both read GitHub's raw files, which fail now and then: again, up to 5 times, 15 s apart
        for i in 1 2 3 4 5; do
            { [ -e /etc/ros/rosdep/sources.list.d/20-default.list ] || sudo rosdep init; } > "$LOG/rosdep.log" 2>&1 \
                && rosdep update --rosdistro "$ROS_DISTRO" >> "$LOG/rosdep.log" 2>&1 && break
            [ "$i" = 5 ] && {
                tail -20 "$LOG/rosdep.log"
                exit 1
            }
            echo "rosdep failed, again in 15 s" >&2
            sleep 15
        done
    fi
    mkdir -p "$PACK"
    fw pack -o "$PACK" --verify ${VERSION:+--version "$VERSION"}
fi
echo "== passed"
