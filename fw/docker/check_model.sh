#!/bin/bash
# The model checker TLC on the models of tests/model: every order in which their parts can act.
#   lockstep.tla  the simulator protocol's lockstep: the world and two boxes, with a reset at any moment. Its code is
#                 src/ros/sim_world.cpp and tools/fw_sim_mock.py
#   ring.tla      the buffers of the shared memory link: the writer and its readers, which detach, attach again and
#                 crash at any moment. Its code is src/ros/shm_ring.cpp
# For a change of one of these, change the model first, then the code.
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
    cp /model/*.tla .
    sed 's/Resets = .*/Resets = $resets/' /model/lockstep.cfg > lockstep.cfg
    cp /model/ring.cfg one-reader.cfg
    sed 's/{one}/{one, two}/; s/Depth = .*/Depth = 1/; s/Messages = .*/Messages = 3/' /model/ring.cfg > two-readers.cfg
    for run in 'lockstep lockstep' 'ring one-reader' 'ring two-readers'; do
        set -- \$run
        echo \"== \$1.tla, \$2\"
        java -XX:+UseParallelGC -cp tla2tools.jar tlc2.TLC -workers auto -metadir states-\$2 -config \$2.cfg \$1.tla
    done"
