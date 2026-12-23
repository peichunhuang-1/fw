#!/bin/bash
# Runs inside the lab container for lab.sh up --host: someone's computer rather than a dev container. VS Code with
# only the released fw-host, no ROS and no fw, and the machine's own Docker, so that fw-host's docker run and pull are
# the real ones. $LAB_HOST_DIR has the same path here and on the machine: Docker is given paths of this side.
# Env: LAB_UID/LAB_GID, LAB_DOCKER_GID, LAB_HOST_DIR, LAB_CDP_PORT, LAB_FRESH.
set -eo pipefail
: "${LAB_UID:?}" "${LAB_GID:?}" "${LAB_DOCKER_GID:?}" "${LAB_HOST_DIR:?}" "${LAB_CDP_PORT:=9222}"
log() { echo "[lab] $*"; }
[ -x /cache/vscode/code ] || {
    log "no VS Code in the cache yet: run lab.sh up once without --host"
    exit 1
}
getent passwd "$LAB_UID" > /dev/null || echo "lab:x:$LAB_UID:$LAB_GID:lab:$LAB_HOST_DIR/home:/bin/bash" >> /etc/passwd
getent group "$LAB_GID" > /dev/null || echo "lab:x:$LAB_GID:" >> /etc/group
PROFILE=$LAB_HOST_DIR/profile
[ "${LAB_FRESH:-1}" = 1 ] && rm -rf "$PROFILE" "${LAB_HOST_DIR:?}/home" "$LAB_HOST_DIR/projects"
mkdir -p "$PROFILE/User" "$LAB_HOST_DIR/home" "$LAB_HOST_DIR/projects"
cp /lab-inside/settings.json "$PROFILE/User/settings.json"
chown -R "$LAB_UID:$LAB_GID" "$LAB_HOST_DIR"
as_user() { setpriv --reuid="$LAB_UID" --regid="$LAB_GID" --groups "$LAB_DOCKER_GID" env HOME="$LAB_HOST_DIR/home" "$@"; }
as_user docker version --format 'docker {{.Server.Version}}' || {
    log "Docker does not answer"
    exit 1
}
as_user /cache/vscode/bin/code --user-data-dir "$PROFILE" --extensions-dir "$PROFILE/ext" --install-extension /lab-host.vsix --force
export DISPLAY=:99
Xvfb :99 -screen 0 1600x1000x24 -nolisten tcp > /tmp/xvfb.log 2>&1 &
for _ in $(seq 50); do
    [ -e /tmp/.X11-unix/X99 ] && break
    sleep 0.1
done
cd "$LAB_HOST_DIR/projects"
as_user /cache/vscode/code --user-data-dir "$PROFILE" --extensions-dir "$PROFILE/ext" \
    --remote-debugging-port="$LAB_CDP_PORT" --new-window \
    --no-sandbox --disable-gpu --disable-workspace-trust --skip-welcome --skip-release-notes --disable-telemetry \
    --disable-renderer-backgrounding --disable-backgrounding-occluded-windows --disable-background-timer-throttling \
    --password-store=basic > "$LAB_HOST_DIR/code.log" 2>&1
log "VS Code ended"
