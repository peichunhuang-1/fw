#!/bin/bash
# The pictures of the walkthrough that show a graph, into ../img: canvas.sh [figure...] (see canvas.mjs).
# Builds a copy of the example project in a throwaway container for what the canvas needs of it: its ports (fw manifest)
# and the ports of its trees (fw check). Needs Docker and the base image fw-humble:0.1.0, and `npm install` here (setup.sh).
set -e
cd "$(dirname "$0")"
SCRATCH="$(mktemp -d)"
trap 'rm -rf "$SCRATCH"' EXIT
cp -R ../../examples/ekf_nav "$SCRATCH/ekf_nav"
rm -rf "$SCRATCH/ekf_nav/build" "$SCRATCH/ekf_nav/install" "$SCRATCH/ekf_nav/log"
docker run --rm -v "$SCRATCH:/ws" fw-humble:0.1.0 bash -c '
  set -e
  source /opt/ros/humble/setup.bash; source /opt/fw/setup.bash
  cd /ws/ekf_nav && colcon build > /ws/build.log 2>&1 || { tail -20 /ws/build.log; exit 1; }
  source install/setup.bash
  fw manifest > /ws/manifest.json
  fw check --json graphs/nav_live.graph.yaml > /ws/check.json'
node canvas.mjs "$SCRATCH/manifest.json" "$SCRATCH/check.json" "$@"
