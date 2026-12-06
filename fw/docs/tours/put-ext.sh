#!/bin/bash
# Puts freshly packaged extensions into the tour project's dev container, without rebuilding the base image:
# put-ext.sh [editor] [viewer]   (after npm run package in fw/editor or fw/viewer)
set -e
cd "$(dirname "$0")"
C=$(docker ps -a --filter "label=devcontainer.local_folder=${FW_TOUR_WORK:-$PWD/work}/ui/ws/${FW_TOUR_PROJECT:-diffbot_fw}" --format '{{.Names}}' | head -1)
docker start "$C" > /dev/null
for e in "${@:-editor viewer}"; do
  docker cp "../../$e/dist/fw-$e.vsix" "$C:/tmp/fw-$e.vsix"
  docker exec -u fw "$C" bash -c "cd /tmp && rm -rf x-$e && mkdir x-$e && cd x-$e && python3 -m zipfile -e ../fw-$e.vsix . && cp -r extension/. ~/.vscode-server/extensions/fw.fw-*$e-*/ && echo put fw-$e"
done
