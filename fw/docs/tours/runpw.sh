#!/bin/bash
# Runs a tour by Playwright alone: screenshots, no video. Works with the screen locked.
set -e
cd "$(dirname "$0")"
PROFILE="${FW_TOUR_PROFILE:-/tmp/fw-tour-vsc}"
rm -rf "$PROFILE/User/workspaceStorage" "$PROFILE/Backups"
node pw.mjs "$@"
