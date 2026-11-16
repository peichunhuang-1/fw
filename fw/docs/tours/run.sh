#!/bin/bash
# Records a tour with DevMotion (video + screenshots). Needs an unlocked screen.
# The environment is that of a terminal outside VS Code: from inside VS Code, Electron would start as Node.
set -e
cd "$(dirname "$0")"
for v in $(env | grep -E '^(VSCODE_|ELECTRON_)' | cut -d= -f1); do unset $v; done
PROFILE="${FW_TOUR_PROFILE:-/tmp/fw-tour-vsc}"
# No tabs or splits restored from the last take
rm -rf "$PROFILE/User/workspaceStorage" "$PROFILE/Backups"
npx devmotion record "$@"
