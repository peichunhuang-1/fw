#!/bin/bash
# The model checker TLC on the simulator protocol's lockstep (tests/model/lockstep.tla): every order in which the world
# and two boxes can act, with a reset at any moment. For a change of the protocol, or of either side of it
# (src/ros/sim_world.cpp, tools/fw_sim_mock.py): change the model first, then the code.
#
#   docker/check_model.sh [resets]    # how often the world starts over: 1 takes seconds (the default), 2 half a minute
#
# A rule that is broken is shown as the shortest way there, state by state.
set -euo pipefail
resets=${1:-1}
[[ $resets =~ ^[0-9]+$ ]] || {
    echo "usage: docker/check_model.sh [resets]" >&2
    exit 2
}
tools=https://github.com/tlaplus/tlaplus/releases/download/v1.8.0/tla2tools.jar
sha256=b6cd3c359d6b9f5ee8af6699fb8e0e87606cbbff644954fbe79fd8f4b68da6f7
docker run --rm -v "$(cd "$(dirname "$0")/../tests/model" && pwd):/model:ro" -w /tmp eclipse-temurin:21-jre bash -ec "
    curl -fsSL --retry 3 -o tla2tools.jar $tools
    echo '$sha256  tla2tools.jar' | sha256sum -c --quiet
    cp /model/lockstep.tla .
    sed 's/Resets = .*/Resets = $resets/' /model/lockstep.cfg > lockstep.cfg
    java -XX:+UseParallelGC -cp tla2tools.jar tlc2.TLC -workers auto -config lockstep.cfg lockstep.tla"
