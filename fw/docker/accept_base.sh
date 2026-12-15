#!/bin/bash
# Acceptance of the base image (§4.9), from the host: docker run <image> fw new as this user, the project's own thin
# Dockerfile, and in it, with the runArgs of its devcontainer.json as the user it names: colcon build, fw check, both example graphs.
#   docker/accept_base.sh [image]        default: fw-humble:<version>
set -eo pipefail
FW=$(cd "$(dirname "$0")/.." && pwd)
IMAGE=${1:-fw-humble:$("$FW/docker/version.sh")}
WORK=$(mktemp -d /tmp/fw-accept.XXXXXX)
THIN=fw-accept-thin:$$
# The image may be another architecture than this Docker's (amd64 on an arm64 Mac): build and run as its own, or
# BuildKit looks for this machine's architecture of FROM fw-humble:<version> and goes to Docker Hub for it
PLATFORM=linux/$(docker image inspect --format '{{.Architecture}}' "$IMAGE")
trap 'docker run --rm -v "$WORK:/w" alpine rm -rf /w/demo >/dev/null 2>&1; rm -rf "$WORK"; docker rmi "$THIN" >/dev/null 2>&1 || true' EXIT
step() { echo "== $*"; }

step "fw new, from the image, as $(id -un)"
docker run --rm --platform "$PLATFORM" --user "$(id -u):$(id -g)" --volume "$WORK:/w" --workdir /w "$IMAGE" fw new demo > /dev/null
[ "$(stat -c %u "$WORK/demo/package.xml" 2>/dev/null || stat -f %u "$WORK/demo/package.xml")" = "$(id -u)" ] || { echo "the files are not this user's"; exit 1; }

step "the project's Dockerfile"
# FW_IMAGE as devcontainer.json passes it: the image under test, not the release the Dockerfile names by default
grep -q '^FROM ${FW_IMAGE:-' "$WORK/demo/.devcontainer/Dockerfile" || { echo "the Dockerfile does not take FW_IMAGE"; exit 1; }
docker build -q --platform "$PLATFORM" --build-arg "FW_IMAGE=$IMAGE" -t "$THIN" "$WORK/demo/.devcontainer" > /dev/null

step "the editor's and the viewer's vsix are where devcontainer.json says"
VSIX=$(python3 -c "import json,re,sys; print(' '.join(json.loads(re.sub(r'^\s*//.*$', '', open(sys.argv[1]).read(), flags=re.M))['customizations']['vscode']['extensions']))" "$WORK/demo/.devcontainer/devcontainer.json")
# Only the paths are files in the image; the other entries are Marketplace IDs (anthropic.claude-code)
for v in $VSIX; do case "$v" in /*) ;; *) continue ;; esac
    docker run --rm --platform "$PLATFORM" "$THIN" test -s "$v" || { echo "$v is not in the image"; exit 1; }; done
case "$VSIX" in *fw-viewer.vsix*) ;; *) echo "devcontainer.json does not install the viewer"; exit 1 ;; esac

step "inside, with the project's runArgs"
ARGS=$(python3 -c "import json,re,sys; print(' '.join(json.loads(re.sub(r'^\s*//.*$', '', open(sys.argv[1]).read(), flags=re.M))['runArgs']))" "$WORK/demo/.devcontainer/devcontainer.json")
# shellcheck disable=SC2086
docker run --rm --platform "$PLATFORM" $ARGS --user fw --volume "$WORK/demo:/workspaces/demo" --workdir /workspaces/demo \
    -v "$FW/docker/accept_inside.sh:/accept_inside.sh:ro" "$THIN" bash /accept_inside.sh
echo ACCEPTED
