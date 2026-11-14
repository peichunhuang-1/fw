#!/bin/bash
# One-time setup: the recorder, and a VS Code profile of its own with the three extensions.
set -e
cd "$(dirname "$0")"
PROFILE="${FW_TOUR_PROFILE:-/tmp/fw-tour-vsc}"
WORK="${FW_TOUR_WORK:-$PWD/work}"
npm install
mkdir -p "$PROFILE/User" "$WORK/ui/ws" "$WORK/ui/shots"
cp settings.json "$PROFILE/User/settings.json"
for e in ms-vscode-remote.remote-containers ../../editor/dist/fw-editor.vsix ../../viewer/dist/fw-viewer.vsix; do
  code --user-data-dir "$PROFILE" --extensions-dir "$PROFILE/ext" --install-extension "$e" --force
done
