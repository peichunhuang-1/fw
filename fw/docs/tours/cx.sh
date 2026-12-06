#!/bin/bash
# Runs a command in the tour project's dev container, as a terminal of the project would: cx.sh '<command>'
set -e
C=$(docker ps -a --filter "label=devcontainer.local_folder=${FW_TOUR_WORK:-$(cd "$(dirname "$0")" && pwd)/work}/ui/ws/${FW_TOUR_PROJECT:-diffbot_fw}" --format '{{.Names}}' | head -1)
[ -n "$C" ] || { echo "no dev container of the tour project" >&2; exit 1; }
docker start "$C" > /dev/null
docker exec -u fw -w /workspaces/${FW_TOUR_PROJECT:-diffbot_fw} "$C" bash -c "source /opt/ros/humble/setup.bash; source /opt/fw/setup.bash; [ -f install/setup.bash ] && source install/setup.bash; $1"
