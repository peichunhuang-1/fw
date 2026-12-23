#!/bin/bash
# The example projects (git submodules under examples/) on a given fw: each one's development container built on
# that fw's base image (FW_IMAGE, which their .devcontainer/Dockerfile takes), then in it the project's checks
# (/opt/fw/share/fw/project_ci.sh: colcon build and test, fw check). Run by fw's CI on the base image of the commit
# under test, before any tag; locally after docker/build_base.sh:
#   docker/ci_examples.sh [image] [project folder...]     default: fw-humble:<version>, every examples/*_fw
# The projects are copied, so build/ and install/ are not left in the checkout.
set -eo pipefail
FW=$(cd "$(dirname "$0")/.." && pwd)
IMAGE=${1:-fw-humble:$("$FW/docker/version.sh")}
shift || true
PROJECTS=("$@")
[ ${#PROJECTS[@]} -gt 0 ] || PROJECTS=("$FW"/examples/*_fw)
docker image inspect "$IMAGE" > /dev/null 2>&1 || {
    echo "ci_examples.sh: no image $IMAGE (docker/build_base.sh makes it)" >&2
    exit 1
}
WORK=$(mktemp -d)
# each project in its own folder: what the container writes there belongs to root, so the runner's user cannot
# remove it; the container does, at the end
trap 'docker run --rm -v "$WORK:/w" "$IMAGE" sh -c "rm -rf /w/*" > /dev/null 2>&1; rm -rf "$WORK"' EXIT
# lavapipe (CPU Vulkan) for the runner's architecture: the projects' images name the aarch64 driver files
ICD=/usr/share/vulkan/icd.d/lvp_icd.$(docker run --rm "$IMAGE" uname -m).json

for dir in "${PROJECTS[@]}"; do
    name=$(basename "$dir")
    [ -f "$dir/package.xml" ] || {
        echo "ci_examples.sh: $dir has no package.xml (git submodule update --init?)" >&2
        exit 1
    }
    echo "=== $name on $IMAGE"
    mkdir "$WORK/$name"
    cp -a "$dir/." "$WORK/$name/"
    # shellcheck disable=SC2016  # the Dockerfile's text
    grep -q '^FROM ${FW_IMAGE:-' "$dir/.devcontainer/Dockerfile" \
        || echo "warning: $name's .devcontainer/Dockerfile does not take FW_IMAGE; building on what it names" >&2
    # FW_GPU=none: orb_slam3_fw's Pi 5 Vulkan driver is not built (an unused argument elsewhere)
    docker build -q --build-arg "FW_IMAGE=$IMAGE" --build-arg FW_GPU=none -t "fw-ci-$name" "$dir/.devcontainer" > /dev/null
    docker run --rm --user root --ipc=host --cap-add SYS_NICE --ulimit rtprio=99 -e "VK_ICD_FILENAMES=$ICD" \
        -v "$WORK/$name:/workspaces/$name" -w "/workspaces/$name" "fw-ci-$name" bash /opt/fw/share/fw/project_ci.sh
done
echo "== all examples passed on $IMAGE"
