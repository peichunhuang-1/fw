#!/bin/bash
# fw-dev:humble for CI (Appendix D), kept on the registry as <repository>:humble-<hash of docker/Dockerfile>-<arch>,
# so a changed Dockerfile is a new image and the old one stays what older commits used. Pulled when it is there,
# else built (and pushed with --push). Also tagged fw-dev:humble and fw-dev:humble-<arch>, the names
# docker/build_base.sh and docker/test_all.sh look for. Prints the image.
#   docker/ci_dev_image.sh <registry repository> [--push]     e.g. ghcr.io/<owner>/fw-dev
set -eo pipefail
FW=$(cd "$(dirname "$0")/.." && pwd)
REPO=${1:?ci_dev_image.sh <registry repository> [--push]}
ARCH=$(docker version --format '{{.Server.Arch}}')
IMAGE=$REPO:humble-$(sha256sum "$FW/docker/Dockerfile" | cut -c1-12)-$ARCH
if docker pull -q "$IMAGE" > /dev/null 2>&1; then
    echo "pulled $IMAGE" >&2
else
    echo "building $IMAGE" >&2
    "$FW/docker/ros_image.sh" > /dev/null  # its FROM (Dockerfile.base's too), pulled again while the registry throttles
    # The label links the package to the repository on GitHub (its access and visibility)
    docker build -q ${GITHUB_REPOSITORY:+--label "org.opencontainers.image.source=$GITHUB_SERVER_URL/$GITHUB_REPOSITORY"} \
        -t "$IMAGE" "$FW/docker" > /dev/null
    [ "${2:-}" = --push ] && docker push -q "$IMAGE" > /dev/null && echo "pushed $IMAGE" >&2
fi
docker tag "$IMAGE" fw-dev:humble
docker tag "$IMAGE" "fw-dev:humble-$ARCH"
echo "$IMAGE"
