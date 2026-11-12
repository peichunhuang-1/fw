#!/bin/bash
# The editor and the viewer in a real VS Code, on Linux with ROS (§4.9, §6 M9 S6-7): the real fw launch, fw_container and
# fw_agent; the viewer as packed (its .vsix). Inside fw-dev-editor:humble:
#   docker run --rm --shm-size=1g -v fw-editor-cache:/cache -v <path>/fw:/src:ro fw-dev-editor:humble bash /src/docker/test_editor.sh
# /cache keeps VS Code (about 1 GB) and the npm packages between runs. --all also runs the suite with stand-ins.
set -eo pipefail
source /opt/ros/humble/setup.bash
mkdir /w && tar -C /src --exclude=./editor/node_modules --exclude=./editor/dist --exclude=./editor/.vscode-test --exclude=./viewer/node_modules --exclude=./viewer/dist --exclude=./viewer/.vscode-test --exclude=./build --exclude=./build-tsan --exclude=./build-base -cf - . | tar -C /w -xf -
mkdir -p /ws/src
cp -r /w/fw_msgs /w/tests/fw_test_msgs /ws/src/
(cd /ws && colcon build --packages-select fw_msgs fw_test_msgs > /ws/colcon.log 2>&1) || { cat /ws/colcon.log; exit 1; }
set +u
source /ws/install/setup.bash
cd /w
# In /cache too: only what changed is built again (tar keeps the files' times)
cmake -S . -B /cache/build -G Ninja -DCMAKE_BUILD_TYPE=Release | grep "fw:" || true
cmake --build /cache/build 2>&1 | grep -E "error|FAILED" || true
test -x /cache/build/fw_container || { echo "build failed"; cmake --build /cache/build 2>&1 | tail -40; exit 1; }
cd editor
mkdir -p /cache/npm /cache/vscode-test
npm ci --cache /cache/npm --no-audit --no-fund > /dev/null
ln -s /cache/vscode-test .vscode-test
npm run build > /dev/null
export FW_BIN_DIR=/cache/build
xvfb-run -a node dist/test/run.js --e2e
cd ../viewer
npm ci --cache /cache/npm --no-audit --no-fund > /dev/null
ln -s /cache/vscode-test .vscode-test
# vsce requires an ES module: Node 22.11 (this image's) only does that with the flag, 22.12 on without it
NODE_OPTIONS=--experimental-require-module npm run --silent package > /dev/null
xvfb-run -a node dist/test/run.js --e2e --vsix dist/fw-viewer.vsix
if [ "$1" = --all ]; then
    xvfb-run -a node dist/test/run.js
    cd ../editor && xvfb-run -a node dist/test/run.js
fi
