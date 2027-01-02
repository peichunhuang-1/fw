#!/bin/bash
# Acceptance of the base image, from the host: docker run <image> fw new as this user, the project's own thin
# Dockerfile, and in it, with the runArgs and mounts of its devcontainer.json as the user it names (its initializeCommand
# first, with a home of its own): colcon build, fw check, both example graphs, the shared /robots.
#   docker/accept_base.sh [image]        default: fw-humble:<version>
# ACCEPT_FROM: an earlier release's image, for the upgrade instead of a new project (docs/guides/upgrade-fw.md): it makes
# and builds the project, then the image under test takes it over (FROM, fw robots migrate, a clean build), e.g.
#   ACCEPT_FROM=ghcr.io/peichunhuang-1/fw-humble:0.2.1 docker/accept_base.sh ghcr.io/peichunhuang-1/fw-humble:0.3.0-rc.1
# ACCEPT_UID / ACCEPT_GID: the host user to act as (default: this one), e.g. 1001 to try what CI's runner does here.
set -eo pipefail
FW=$(cd "$(dirname "$0")/.." && pwd)
IMAGE=${1:-fw-humble:$("$FW/docker/version.sh")}
WORK=$(mktemp -d /tmp/fw-accept.XXXXXX)
THIN=fw-accept-thin:$$
HOST_UID=${ACCEPT_UID:-$(id -u)}
HOST_GID=${ACCEPT_GID:-$(id -g)}
[ "$HOST_UID" = "$(id -u)" ] || chmod 777 "$WORK" # trying another user: it writes the project here
# The image may be another architecture than this Docker's (amd64 on an arm64 Mac): build and run as its own, or
# BuildKit looks for this machine's architecture of FROM fw-humble:<version> and goes to Docker Hub for it
PLATFORM=linux/$(docker image inspect --format '{{.Architecture}}' "$IMAGE")
trap 'docker run --rm --user root -v "$WORK:/w" "$IMAGE" rm -rf /w/demo /w/own /w/home >/dev/null 2>&1; rm -rf "$WORK"; docker rmi "$THIN" "$THIN-uid" >/dev/null 2>&1 || true' EXIT
step() { echo "== $*"; }

MAKER=${ACCEPT_FROM:-$IMAGE}
as_host() { docker run --rm --platform "$PLATFORM" --user "$HOST_UID:$HOST_GID" -e HOME=/tmp --volume "$WORK:/w" "$@"; }
step "fw new, from $MAKER, as uid $HOST_UID"
as_host --workdir /w "$MAKER" fw new demo > /dev/null
[ "$(stat -c %u "$WORK/demo/package.xml" 2> /dev/null || stat -f %u "$WORK/demo/package.xml")" = "$HOST_UID" ] || {
    echo "the files are not this user's"
    exit 1
}

if [ -n "${ACCEPT_FROM:-}" ]; then
    step "the project as it was used: built and checked with $ACCEPT_FROM"
    as_host --workdir /w/demo "$ACCEPT_FROM" bash -ec '
        colcon build > /tmp/colcon.log 2>&1 || { cat /tmp/colcon.log; exit 1; }
        source install/setup.bash; fw check graphs/example.graph.yaml'

    step "upgrade: the FROM line, then fw robots migrate, twice (the second changes nothing)"
    # as fw-host's Upgrade project does
    sed -i.bak -E "s#^(FROM .*:-)[^}]+\}#\1$IMAGE}#" "$WORK/demo/.devcontainer/Dockerfile" && rm "$WORK/demo/.devcontainer/Dockerfile.bak"
    grep -qF ":-$IMAGE}" "$WORK/demo/.devcontainer/Dockerfile" || {
        echo "no FROM line to move to $IMAGE"
        exit 1
    }
    # a project that had a folder of its own at /robots (fw 0.2's fw robots root <folder>), and another mount
    cp -R "$WORK/demo" "$WORK/own"
    sed -i.bak -E 's#^( *)// "mounts": .*#\1"mounts": ["source=/srv/data,target=/data,type=bind", "source=/srv/robots,target=/robots,type=bind,readonly"],#' \
        "$WORK/own/.devcontainer/devcontainer.json"
    HAD_OWN=$(grep -c "source=/srv/data" "$WORK/own/.devcontainer/devcontainer.json" || true) # 0: a project of 0.3 on
    for p in demo own; do
        as_host "$IMAGE" fw robots migrate --root "/w/$p"
        cp "$WORK/$p/.devcontainer/devcontainer.json" "$WORK/once"
        as_host "$IMAGE" fw robots migrate --root "/w/$p"
        cmp "$WORK/once" "$WORK/$p/.devcontainer/devcontainer.json" || {
            echo "a second migrate changed $p again"
            exit 1
        }
    done
    if [ "$HAD_OWN" = 1 ]; then
        OWN=$(grep -v '^ *//' "$WORK/own/.devcontainer/devcontainer.json")
        grep -q "source=/srv/data,target=/data" <<< "$OWN" || {
            echo "migrate lost the project's other mount"
            exit 1
        }
        grep -q "source=/srv/robots" <<< "$OWN" && {
            echo "migrate left the old folder at /robots"
            exit 1
        }
        [ "$(grep -o 'target=/robots' <<< "$OWN" | wc -l)" = 1 ] || {
            echo "not one mount at /robots: $OWN"
            exit 1
        }
    fi

    step "fw packages about the old build: ok, and then it runs as it is; or a mismatch"
    as_host --workdir /w/demo "$IMAGE" bash -c 'source install/setup.bash; fw packages' | tee "$WORK/packages"
    case "$(grep -E '^ *demo ' "$WORK/packages")" in
    *abi=mismatch*) ;;
    *abi=ok*) as_host --workdir /w/demo "$IMAGE" bash -ec '
            source install/setup.bash; fw check graphs/example_job.graph.yaml
            timeout 120 fw launch graphs/example_job.graph.yaml > /tmp/job.log 2>&1 && grep "done after 20 value(s)" /tmp/job.log ||
                { cat /tmp/job.log; echo "fw packages says ok, but the old build does not run"; exit 1; }' ;;
    *)
        echo "fw packages does not say whether the old build works"
        exit 1
        ;;
    esac
    # the guide's clean rebuild (built below, by accept_inside.sh)
    rm -rf "$WORK/demo/build" "$WORK/demo/install" "$WORK/demo/log"
    as_host --workdir /w/demo "$IMAGE" fw skill --update
fi

step "the project's Dockerfile"
# FW_IMAGE as devcontainer.json passes it: the image under test, not the release the Dockerfile names by default
# shellcheck disable=SC2016  # the Dockerfile's text
grep -q '^FROM ${FW_IMAGE:-' "$WORK/demo/.devcontainer/Dockerfile" || {
    echo "the Dockerfile does not take FW_IMAGE"
    exit 1
}
docker build -q --platform "$PLATFORM" --build-arg "FW_IMAGE=$IMAGE" -t "$THIN" "$WORK/demo/.devcontainer" > /dev/null
RUN=$THIN # what the steps below run in
# Dev Containers on Linux gives the remoteUser the host user's uid/gid (updateRemoteUserUID), so the user owns the
# mounted folder; the same here, or with a host user other than 1000 (CI's runner is 1001) the folder is not fw's
if [ "$(docker run --rm --platform "$PLATFORM" "$THIN" id -u fw)" != "$HOST_UID" ] \
    || [ "$(docker run --rm --platform "$PLATFORM" "$THIN" id -g fw)" != "$HOST_GID" ]; then
    printf 'FROM %s\nUSER root\nRUN groupmod -o -g %s fw && usermod -o -u %s -g %s fw && chown -R %s:%s /home/fw\nUSER fw\n' \
        "$THIN" "$HOST_GID" "$HOST_UID" "$HOST_GID" "$HOST_UID" "$HOST_GID" \
        | docker build -q --platform "$PLATFORM" -t "$THIN-uid" - > /dev/null
    RUN=$THIN-uid
fi

step "the editor's and the viewer's vsix are where devcontainer.json says"
VSIX=$(python3 -c "import json,re,sys; print(' '.join(json.loads(re.sub(r'^\s*//.*$', '', open(sys.argv[1]).read(), flags=re.M))['customizations']['vscode']['extensions']))" "$WORK/demo/.devcontainer/devcontainer.json")
# Only the paths are files in the image; the other entries are Marketplace IDs (anthropic.claude-code)
for v in $VSIX; do
    case "$v" in /*) ;; *) continue ;; esac
    docker run --rm --platform "$PLATFORM" "$RUN" test -s "$v" || {
        echo "$v is not in the image"
        exit 1
    }
done
case "$VSIX" in *fw-viewer.vsix*) ;; *)
    echo "devcontainer.json does not install the viewer"
    exit 1
    ;;
esac

step "the shared robots folder: devcontainer.json makes it on the host and mounts it at /robots"
# As Dev Containers does, with a home of this run's own: initializeCommand on the host, then the mounts
DC_KEY() { python3 -c "import json,re,sys; v=json.loads(re.sub(r'^\s*//.*$', '', open(sys.argv[1]).read(), flags=re.M)).get(sys.argv[2]); print(v if isinstance(v, str) else '\n'.join(v or []))" "$WORK/demo/.devcontainer/devcontainer.json" "$1"; }
FAKE_HOME=$WORK/home
INIT=$(DC_KEY initializeCommand)
MOUNTS=$(DC_KEY mounts)
# shellcheck disable=SC2016  # devcontainer.json's text
grep -qx 'source=${localEnv:HOME}/.local/share/fw/assets/robots,target=/robots,type=bind' <<< "$MOUNTS" \
    || {
        echo "devcontainer.json does not mount ~/.local/share/fw/assets/robots at /robots: $MOUNTS"
        exit 1
    }
mkdir -p "$FAKE_HOME"
bash -c "${INIT//\$\{localEnv:HOME\}/$FAKE_HOME}" || {
    echo "initializeCommand failed: $INIT"
    exit 1
}
for d in robots worlds; do [ -d "$FAKE_HOME/.local/share/fw/assets/$d" ] || {
    echo "initializeCommand did not make ~/.local/share/fw/assets/$d"
    exit 1
}; done
# Dev Containers gives the container's user this user's id; docker run does not, so others may write the folder here
chmod o+rwx "$FAKE_HOME/.local/share/fw/assets/robots"
MOUNT_ARGS=()
while IFS= read -r m; do [ -n "$m" ] && MOUNT_ARGS+=(--mount "${m//\$\{localEnv:HOME\}/$FAKE_HOME}"); done <<< "$MOUNTS"

step "inside, with the project's runArgs and mounts"
ARGS=$(python3 -c "import json,re,sys; print(' '.join(json.loads(re.sub(r'^\s*//.*$', '', open(sys.argv[1]).read(), flags=re.M))['runArgs']))" "$WORK/demo/.devcontainer/devcontainer.json")
# shellcheck disable=SC2086
docker run --rm --platform "$PLATFORM" $ARGS "${MOUNT_ARGS[@]}" --user fw --volume "$WORK/demo:/workspaces/demo" --workdir /workspaces/demo \
    -v "$FW/docker/accept_inside.sh:/accept_inside.sh:ro" "$RUN" bash /accept_inside.sh
echo ACCEPTED
