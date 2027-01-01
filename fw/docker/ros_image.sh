#!/bin/bash
# The ROS image fw's images start FROM (Dockerfile.base's FROM), pulled before it is used: docker build and docker run
# then take the local one and ask no registry. Prints its name.
#   docker/ros_image.sh [--platform linux/<arch>]
#   docker/ros_image.sh --mirror    instead copies it, every architecture, to ROS_MIRROR (ci.yml does, on main)
#   ROS_MIRROR=<repository>         fw's own copy of it, asked first (ghcr.io/<owner>/ros in ci.yml and release.yml)
# ECR Public limits how much an IP address downloads without an account, and GitHub's runners share theirs: past the
# limit it refuses every pull of that runner ("toomanyrequests: Data limit exceeded"), for longer than a job can wait.
# The copy is on a registry that does not. "Rate exceeded", its other refusal, is over in seconds.
set -eo pipefail
FW=$(cd "$(dirname "$0")/.." && pwd)
IMAGE=$(sed -n 's/^FROM \([^ ]*\).*/\1/p' "$FW/docker/Dockerfile.base" | head -1)
[ -n "$IMAGE" ] || {
    echo "ros_image.sh: no FROM in docker/Dockerfile.base" >&2
    exit 1
}
MIRROR=${ROS_MIRROR:+$ROS_MIRROR:${IMAGE##*:}}

pull() { # [--platform ...]: fw's copy, under the name the Dockerfiles have; without one, the image itself
    if [ -n "$MIRROR" ]; then
        docker pull -q "$@" "$MIRROR" > /dev/null && docker tag "$MIRROR" "$IMAGE" && return 0
        echo "ros_image.sh: could not pull $MIRROR, trying $IMAGE" >&2
    fi
    docker pull -q "$@" "$IMAGE" > /dev/null
}

digest() { docker buildx imagetools inspect --format '{{.Manifest.Digest}}' "$1"; }

copy() { # Copied as it is, so the same digest on both sides means there is nothing to copy
    local now
    now=$(digest "$IMAGE") || return 1
    if [ "$(digest "$MIRROR" 2> /dev/null)" = "$now" ]; then
        echo "$MIRROR is up to date ($now)" >&2
    else
        docker buildx imagetools create -t "$MIRROR" "$IMAGE" >&2
    fi
}

again() { # <what> <command...>: until the command works, 6 times, waiting longer each time
    local what=$1 i
    shift
    for i in 1 2 3 4 5; do
        "$@" && return 0
        echo "ros_image.sh: $what failed, again in $((i * 10)) s" >&2
        sleep $((i * 10))
    done
    "$@" && return 0
    echo "ros_image.sh: $what failed 6 times" >&2
    return 1
}

if [ "${1:-}" = --mirror ]; then
    [ -n "$MIRROR" ] || {
        echo "ros_image.sh --mirror: ROS_MIRROR names no repository to copy $IMAGE to" >&2
        exit 2
    }
    again "copying $IMAGE to $MIRROR" copy
else
    again "pulling $IMAGE" pull "$@"
    echo "$IMAGE"
fi
