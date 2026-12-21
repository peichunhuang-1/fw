#!/bin/bash
# Acceptance of the base image (§4.9), from the host: docker run <image> fw new as this user, the project's own thin
# Dockerfile, and in it, with the runArgs and mounts of its devcontainer.json as the user it names (its initializeCommand
# first, with a home of its own): colcon build, fw check, both example graphs, the read-only /robots.
#   docker/accept_base.sh [image]        default: fw-humble:<version>
# ACCEPT_UID / ACCEPT_GID: the host user to act as (default: this one), e.g. 1001 to try what CI's runner does here.
set -eo pipefail
FW=$(cd "$(dirname "$0")/.." && pwd)
IMAGE=${1:-fw-humble:$("$FW/docker/version.sh")}
WORK=$(mktemp -d /tmp/fw-accept.XXXXXX)
THIN=fw-accept-thin:$$
HOST_UID=${ACCEPT_UID:-$(id -u)}
HOST_GID=${ACCEPT_GID:-$(id -g)}
[ "$HOST_UID" = "$(id -u)" ] || chmod 777 "$WORK"  # trying another user: it writes the project here
# The image may be another architecture than this Docker's (amd64 on an arm64 Mac): build and run as its own, or
# BuildKit looks for this machine's architecture of FROM fw-humble:<version> and goes to Docker Hub for it
PLATFORM=linux/$(docker image inspect --format '{{.Architecture}}' "$IMAGE")
trap 'docker run --rm --user root -v "$WORK:/w" "$IMAGE" rm -rf /w/demo >/dev/null 2>&1; rm -rf "$WORK"; docker rmi "$THIN" "$THIN-uid" >/dev/null 2>&1 || true' EXIT
step() { echo "== $*"; }

step "fw new, from the image, as uid $HOST_UID"
docker run --rm --platform "$PLATFORM" --user "$HOST_UID:$HOST_GID" --volume "$WORK:/w" --workdir /w "$IMAGE" fw new demo > /dev/null
[ "$(stat -c %u "$WORK/demo/package.xml" 2>/dev/null || stat -f %u "$WORK/demo/package.xml")" = "$HOST_UID" ] || { echo "the files are not this user's"; exit 1; }

step "the project's Dockerfile"
# FW_IMAGE as devcontainer.json passes it: the image under test, not the release the Dockerfile names by default
grep -q '^FROM ${FW_IMAGE:-' "$WORK/demo/.devcontainer/Dockerfile" || { echo "the Dockerfile does not take FW_IMAGE"; exit 1; }
docker build -q --platform "$PLATFORM" --build-arg "FW_IMAGE=$IMAGE" -t "$THIN" "$WORK/demo/.devcontainer" > /dev/null
RUN=$THIN  # what the steps below run in
# Dev Containers on Linux gives the remoteUser the host user's uid/gid (updateRemoteUserUID), so the user owns the
# mounted folder; the same here, or with a host user other than 1000 (CI's runner is 1001) the folder is not fw's
if [ "$(docker run --rm --platform "$PLATFORM" "$THIN" id -u fw)" != "$HOST_UID" ] ||
   [ "$(docker run --rm --platform "$PLATFORM" "$THIN" id -g fw)" != "$HOST_GID" ]; then
    printf 'FROM %s\nUSER root\nRUN groupmod -o -g %s fw && usermod -o -u %s -g %s fw && chown -R %s:%s /home/fw\nUSER fw\n' \
        "$THIN" "$HOST_GID" "$HOST_UID" "$HOST_GID" "$HOST_UID" "$HOST_GID" |
        docker build -q --platform "$PLATFORM" -t "$THIN-uid" - > /dev/null
    RUN=$THIN-uid
fi

step "the editor's and the viewer's vsix are where devcontainer.json says"
VSIX=$(python3 -c "import json,re,sys; print(' '.join(json.loads(re.sub(r'^\s*//.*$', '', open(sys.argv[1]).read(), flags=re.M))['customizations']['vscode']['extensions']))" "$WORK/demo/.devcontainer/devcontainer.json")
# Only the paths are files in the image; the other entries are Marketplace IDs (anthropic.claude-code)
for v in $VSIX; do case "$v" in /*) ;; *) continue ;; esac
    docker run --rm --platform "$PLATFORM" "$RUN" test -s "$v" || { echo "$v is not in the image"; exit 1; }; done
case "$VSIX" in *fw-viewer.vsix*) ;; *) echo "devcontainer.json does not install the viewer"; exit 1 ;; esac

step "the shared robots folder: devcontainer.json makes it on the host and mounts it read-only at /robots"
# As Dev Containers does, with a home of this run's own: initializeCommand on the host, then the mounts
DC_KEY() { python3 -c "import json,re,sys; v=json.loads(re.sub(r'^\s*//.*$', '', open(sys.argv[1]).read(), flags=re.M)).get(sys.argv[2]); print(v if isinstance(v, str) else '\n'.join(v or []))" "$WORK/demo/.devcontainer/devcontainer.json" "$1"; }
FAKE_HOME=$WORK/home
INIT=$(DC_KEY initializeCommand)
MOUNTS=$(DC_KEY mounts)
grep -qx 'source=${localEnv:HOME}/.local/share/fw/assets/robots,target=/robots,type=bind,readonly' <<< "$MOUNTS" \
    || { echo "devcontainer.json does not mount ~/.local/share/fw/assets/robots read-only at /robots: $MOUNTS"; exit 1; }
mkdir -p "$FAKE_HOME"
bash -c "${INIT//\$\{localEnv:HOME\}/$FAKE_HOME}" || { echo "initializeCommand failed: $INIT"; exit 1; }
for d in robots worlds; do [ -d "$FAKE_HOME/.local/share/fw/assets/$d" ] || { echo "initializeCommand did not make ~/.local/share/fw/assets/$d"; exit 1; }; done
MOUNT_ARGS=()
while IFS= read -r m; do [ -n "$m" ] && MOUNT_ARGS+=(--mount "${m//\$\{localEnv:HOME\}/$FAKE_HOME}"); done <<< "$MOUNTS"

step "inside, with the project's runArgs and mounts"
ARGS=$(python3 -c "import json,re,sys; print(' '.join(json.loads(re.sub(r'^\s*//.*$', '', open(sys.argv[1]).read(), flags=re.M))['runArgs']))" "$WORK/demo/.devcontainer/devcontainer.json")
# shellcheck disable=SC2086
docker run --rm --platform "$PLATFORM" $ARGS "${MOUNT_ARGS[@]}" --user fw --volume "$WORK/demo:/workspaces/demo" --workdir /workspaces/demo \
    -v "$FW/docker/accept_inside.sh:/accept_inside.sh:ro" "$RUN" bash /accept_inside.sh
echo ACCEPTED
