#!/bin/bash
# Acceptance of the .deb: installs it in a plain ROS 2 Humble image (no fw sources), makes a project with
# fw new, builds it with colcon, checks and runs its example graphs, and removes the package again.
#   docker run --rm -v <out>:/deb:ro public.ecr.aws/docker/library/ros:humble-ros-base bash /deb/accept.sh
set -eo pipefail
step() { echo "== $*"; }
test ! -e /src || {
    echo "fw sources are visible: not a clean test"
    exit 1
}

step "install"
# again while Ubuntu's mirror is syncing ("Mirror sync in progress?")
for i in 1 2 3 4 5; do
    apt-get update > /dev/null && break
    [ "$i" = 5 ] && exit 1
    sleep 15
done
apt-get install -y /deb/fw-humble_*.deb > /tmp/apt.log 2>&1 || {
    tail -30 /tmp/apt.log
    exit 1
}
set +u
source /opt/ros/humble/setup.bash
[ -z "${RMW_IMPLEMENTATION:-}" ] || {
    echo "the plain image sets RMW_IMPLEMENTATION ($RMW_IMPLEMENTATION): not a test of fw's default"
    exit 1
}
[ "$(RMW_IMPLEMENTATION=rmw_fastrtps_cpp bash -c 'source /opt/fw/setup.bash && echo $RMW_IMPLEMENTATION')" = rmw_fastrtps_cpp ] \
    || {
        echo "setup.bash does not keep an RMW the shell chose"
        exit 1
    }
source /opt/fw/setup.bash
command -v fw

step "fw's RMW: Cyclone DDS, installed with the .deb"
[ "$RMW_IMPLEMENTATION" = rmw_cyclonedds_cpp ] || {
    echo "RMW_IMPLEMENTATION is '$RMW_IMPLEMENTATION' after setup.bash"
    exit 1
}
test -e /opt/ros/humble/lib/librmw_cyclonedds_cpp.so || {
    echo "the .deb did not bring rmw_cyclonedds_cpp"
    exit 1
}

step "fw new"
mkdir -p /ws/src && cd /ws/src && fw new demo
cd /ws
colcon build > /tmp/colcon.log 2>&1 || {
    cat /tmp/colcon.log
    exit 1
}
source install/setup.bash

step "fw check"
fw check src/demo/graphs/example.graph.yaml
fw check src/demo/graphs/example_job.graph.yaml

step "fw launch (service): runs until stopped"
fw launch src/demo/graphs/example.graph.yaml > /tmp/run.log 2>&1 &
pid=$!
for i in $(seq 1 60); do
    grep -q "example_print: 2 -> 4" /tmp/run.log && break
    sleep 0.5
done
grep -q "example_print: 2 -> 4" /tmp/run.log || {
    cat /tmp/run.log
    exit 1
}
kill -INT $pid # this shell started it with SIGINT ignored (a background job): fw launch must still stop
for i in $(seq 1 60); do
    kill -0 $pid 2> /dev/null || break
    sleep 0.5
done
kill -0 $pid 2> /dev/null && {
    echo "fw launch did not stop within 30 s of SIGINT"
    kill -KILL -- -$pid $pid 2> /dev/null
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
echo "stopped, exit 0"

step "fw launch (job): ends by itself"
rc=0
timeout 120 fw launch src/demo/graphs/example_job.graph.yaml > /tmp/job.log 2>&1 || rc=$?
if [ "$rc" != 0 ] || ! grep -q "example_print: done after 20 value(s)" /tmp/job.log; then
    echo "exit $rc"
    cat /tmp/job.log
    exit 1
fi
echo "job done, exit 0"

step "remove"
apt-get remove -y fw-humble > /dev/null 2>&1
test ! -e /opt/fw/bin/fw || {
    echo "/opt/fw/bin/fw is still there"
    exit 1
}
echo "ACCEPTED"
