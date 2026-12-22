#!/bin/bash
# The ROS image fw's images start FROM (Dockerfile.base's FROM), pulled before it is used, again while the registry
# throttles: GitHub's runners share their IP addresses, and the registry refuses them now and then (ECR Public
# "toomanyrequests: Rate exceeded"; Docker Hub, before). Once pulled, docker build and docker run take the local
# image and ask no registry. Prints the image.
#   docker/ros_image.sh [--platform linux/<arch>]
set -eo pipefail
FW=$(cd "$(dirname "$0")/.." && pwd)
IMAGE=$(sed -n 's/^FROM \([^ ]*\).*/\1/p' "$FW/docker/Dockerfile.base" | head -1)
[ -n "$IMAGE" ] || {
    echo "ros_image.sh: no FROM in docker/Dockerfile.base" >&2
    exit 1
}
for i in 1 2 3 4 5 6; do
    docker pull -q "$@" "$IMAGE" > /dev/null && break
    [ "$i" = 6 ] && {
        echo "ros_image.sh: could not pull $IMAGE" >&2
        exit 1
    }
    echo "ros_image.sh: pulling $IMAGE failed, again in $((i * 10)) s" >&2
    sleep $((i * 10))
done
echo "$IMAGE"
