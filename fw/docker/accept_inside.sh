#!/bin/bash
# The inside of docker/accept_base.sh: what someone does in the development container, in a project folder.
set -eo pipefail
step() { echo "== $*"; }

step "realtime and sudo"
[ "$(ulimit -r)" = 99 ] || {
    echo "rtprio is $(ulimit -r)"
    exit 1
}
chrt -f 1 true
sudo -n true

step "colcon build, in the project's folder"
colcon build > /tmp/colcon.log 2>&1 || {
    cat /tmp/colcon.log
    exit 1
}
source install/setup.bash

step "C++ completion: the build says how each file is compiled, and clangd reads a block with it"
[ -s build/compile_commands.json ] || {
    echo "colcon build left no build/compile_commands.json"
    exit 1
}
reads() {
    clangd --check="$PWD/$1" > /tmp/clangd.log 2>&1 || {
        echo "clangd cannot read $1"
        grep '^E' /tmp/clangd.log
        exit 1
    }
}
reads drivers/example_count/example_count.cpp

step "a shell finds fw by itself"
[ "$(bash -ic 'command -v fw' 2> /dev/null)" = /opt/fw/bin/fw ]

step "fw's RMW: Cyclone DDS, and fw doctor has nothing to say about it"
[ "$RMW_IMPLEMENTATION" = rmw_cyclonedds_cpp ] || {
    echo "RMW_IMPLEMENTATION is '$RMW_IMPLEMENTATION'"
    exit 1
}
fw doctor | grep -E "RMW|ROS_DOMAIN_ID" | grep -i warning && {
    fw doctor
    exit 1
}

step "the shared robots folder: fw robots root and fw doctor see /robots, and fw robots sync writes there"
[ -d /robots ] && [ -r /robots ] || {
    echo "/robots is not a readable folder"
    exit 1
}
ROOT=$(fw robots root --json)
if ! grep -q '"status":"mounted_rw"' <<< "$ROOT" || ! grep -q '"devcontainer":"fixed"' <<< "$ROOT"; then
    echo "fw robots root: $ROOT"
    exit 1
fi
fw doctor > /tmp/doctor.log 2>&1 || {
    cat /tmp/doctor.log
    exit 1
}
grep -q "/robots is not mounted" /tmp/doctor.log && {
    cat /tmp/doctor.log
    exit 1
}
SYNC=$(mktemp -d) # a project of its own, so that the example's robots stay as fw new made them
mkdir -p "$SYNC/robots/accept_rover"
echo '<package format="3"><name>accept_sync</name></package>' > "$SYNC/package.xml"
printf 'fw_robot: 1\nname: accept_rover\n' > "$SYNC/robots/accept_rover/robot.yaml"
fw robots sync accept_rover --to-shared --root "$SYNC"
fw robots diff accept_rover --root "$SYNC"
cmp "$SYNC/robots/accept_rover/robot.yaml" /robots/accept_rover/robot.yaml

step "fw check"
fw check graphs/example.graph.yaml
fw check graphs/example_job.graph.yaml

step "fw launch (service)"
fw launch graphs/example.graph.yaml > /tmp/run.log 2>&1 &
pid=$!
for _ in $(seq 1 60); do
    grep -q "example_print: 2 -> 4" /tmp/run.log && break
    sleep 0.5
done
grep -q "example_print: 2 -> 4" /tmp/run.log || {
    cat /tmp/run.log
    exit 1
}
kill -INT $pid
for _ in $(seq 1 60); do
    kill -0 $pid 2> /dev/null || break
    sleep 0.5
done
kill -0 $pid 2> /dev/null && {
    echo "fw launch did not stop within 30 s of SIGINT"
    cat /tmp/run.log
    exit 1
}
rc=0
wait $pid || rc=$?
[ "$rc" = 0 ] || {
    echo "fw launch exited $rc"
    cat /tmp/run.log
    exit 1
}

step "fw launch (job)"
rc=0
timeout 120 fw launch graphs/example_job.graph.yaml > /tmp/job.log 2>&1 || rc=$?
if [ "$rc" != 0 ] || ! grep -q "example_print: done after 20 value(s)" /tmp/job.log; then
    echo "exit $rc"
    cat /tmp/job.log
    exit 1
fi

step "a test of a block (docs/guides/testing.md): fw_add_test, colcon test, and clangd reads it"
mkdir -p tests
cat > tests/test_example_count.cpp << 'EOF'
#include "drivers/example_count/example_count.cpp"  // the block itself

#include <gtest/gtest.h>

#include "fw/testing.hpp"

TEST(ExampleCount, counts_and_ends) {
    fw::testing::FakeDriverContext ctx("example_count");
    example_count(ctx);
    const auto n = ctx.sent<int>("n");
    ASSERT_EQ(n.size(), 20u);
    EXPECT_EQ(*n.back(), 20);
    EXPECT_TRUE(ctx.ended());
}
EOF
sed -i 's|^fw_add_blocks()$|&\nfw_add_test(test_example_count tests/test_example_count.cpp)|' CMakeLists.txt
if ! { colcon build && colcon test && colcon test-result; } > /tmp/test.log 2>&1 || ! grep -q "^Summary: [1-9]" /tmp/test.log; then
    cat /tmp/test.log
    exit 1
fi
reads tests/test_example_count.cpp
