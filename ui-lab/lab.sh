#!/bin/bash
# The UI lab: fw's VS Code extensions in a real VS Code, in a container, for an agent to operate like a person
# (see README.md).
#   lab.sh up [--keep] [--no-build] [--start <project>@<step>] [--deb <file>|<project>[@<version>]]...
#                                     start it (a fresh profile and project unless --keep), wait until VS Code answers.
#                                     --start: the project is a tutorial answer (fw/examples/tutorial.yaml), built,
#                                     not fw new's: diffbot_fw@b1 is the project as B2 finds it
#                                     --deb: a package the project needs installed, such as orb_slam3_fw's .deb for
#                                     B6 (its dependencies from apt; fw-humble is the lab's own /opt/fw): a file, or an
#                                     example project's release from GitHub (release_deb.py; without @<version>, the
#                                     release fw's submodule records), downloaded once into $LAB_DIR/deb-cache
#   lab.sh up --host <fw version>|<fw-host.vsix> [--keep]
#                                     someone's computer instead of a dev container: VS Code with only fw-host, from
#                                     the release fw v<version> on GitHub or a file built here, and this machine's Docker (its images and
#                                     containers are the real ones); projects go to $LAB_DIR/host/projects
#   lab.sh compare <project>@<step>   how the lab's project differs from that answer (answer.py compare)
#   lab.sh down                       stop it
#   lab.sh status                     is it up, and is CDP answering
#   lab.sh logs                       the container's output
#   lab.sh link                       link the agents and the skill into .claude/ (once per checkout)
set -eo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
REPO="$(dirname "$HERE")"
NAME="${LAB_NAME:-fw-ui-lab}"
IMAGE="${LAB_IMAGE:-fw-dev-editor:humble}"
DIR="${LAB_DIR:-$HOME/fw-ui-lab}" # outside any git repository: the project fw new makes lives here
PORT="${LAB_CDP_PORT:-9222}"
PROJECT="${LAB_PROJECT:-demo}"
# status and compare: the project the lab was started with
[ -z "${LAB_PROJECT:-}" ] && [ "${1:-}" != up ] && [ -s "$DIR/state/project" ] && PROJECT="$(cat "$DIR/state/project")"

cdp_up() { curl -sf "http://127.0.0.1:$PORT/json/version" > /dev/null; }

case "${1:-}" in
up)
    shift
    fresh=1 build=1 start="" host="" debs=()
    while [ $# -gt 0 ]; do
        case "$1" in
        --keep) fresh=0 ;; --no-build) build=0 ;;
        --host)
            host="${2:?--host <fw version>}"
            shift
            ;;
        --start)
            start="${2:?--start <project>@<step>}"
            shift
            ;;
        --deb)
            debs+=("${2:?--deb <file>|<project>[@<version>]}")
            shift
            ;;
        *)
            echo "unknown option $1" >&2
            exit 2
            ;;
        esac
        shift
    done
    if [ -n "$host" ]; then
        [ -z "$start" ] && [ ${#debs[@]} = 0 ] || {
            echo "--host has no project: not with --start or --deb" >&2
            exit 2
        }
        H="$DIR/host"
        mkdir -p "$H"
        if [ -f "$host" ]; then vsix=("$(realpath "$host")"); else
            [[ "$host" =~ ^v?([0-9]+\.[0-9]+\.[0-9]+(-rc\.[0-9]+)?)$ ]] || {
                echo "--host $host: not X.Y.Z or X.Y.Z-rc.N" >&2
                exit 2
            }
            tag="v${BASH_REMATCH[1]}" V="$DIR/host-vsix/v${BASH_REMATCH[1]}"
            mkdir -p "$V"
            gh release download "$tag" -R "$(cd "$REPO" && gh repo view --json nameWithOwner --jq .nameWithOwner)" \
                -p 'fw-host-*.vsix' -p SHA256SUMS -D "$V" --clobber
            (cd "$V" && sha256sum --check --ignore-missing --quiet SHA256SUMS)
            vsix=("$V"/fw-host-*.vsix)
        fi
        docker rm -f "$NAME" > /dev/null 2>&1 || true
        docker run -d --name "$NAME" --network host --shm-size=1g \
            -v "$HERE/inside:/lab-inside:ro" -v fw-ui-lab-cache:/cache -v "$H:$H" -v "${vsix[0]}:/lab-host.vsix:ro" \
            -v /var/run/docker.sock:/var/run/docker.sock -v "$(command -v docker):/usr/local/bin/docker:ro" \
            -e LAB_UID="$(id -u)" -e LAB_GID="$(id -g)" -e LAB_DOCKER_GID="$(stat -c %g /var/run/docker.sock)" \
            -e LAB_HOST_DIR="$H" -e LAB_CDP_PORT="$PORT" -e LAB_FRESH="$fresh" \
            "$IMAGE" bash /lab-inside/start_host.sh > /dev/null
        for _ in $(seq 120); do
            if cdp_up; then
                echo "lab: up, a computer with $(basename "${vsix[0]}"). CDP 127.0.0.1:$PORT, projects in $H/projects"
                exit 0
            fi
            [ "$(docker inspect -f '{{.State.Running}}' "$NAME" 2> /dev/null)" = true ] || break
            sleep 1
        done
        echo "lab: VS Code did not start:" >&2
        docker logs --tail 40 "$NAME" >&2
        exit 1
    fi
    if [ -n "$start" ]; then
        [ "$fresh" = 1 ] || {
            echo "--start makes a fresh project: not with --keep" >&2
            exit 2
        }
        PROJECT="${start%@*}"
        # The answer, for start.sh to copy in place of fw new (the container cannot reach the submodule's .git)
        python3 "$HERE/answer.py" export "$start" "$DIR/seed/$PROJECT"
    fi
    docker image inspect "$IMAGE" > /dev/null 2>&1 || {
        echo "no image $IMAGE: docker build -t fw-dev:humble fw/docker && docker build -t fw-dev-editor:humble -f fw/docker/Dockerfile.editor fw/docker" >&2
        exit 1
    }
    # --deb: a file as it is; an example project's release, downloaded for the lab image's architecture
    files=()
    for d in "${debs[@]}"; do
        if [ -f "$d" ]; then
            files+=("$d")
        elif [[ "$d" =~ ^[A-Za-z0-9_-]+(@v?[0-9][0-9A-Za-z.-]*)?$ ]]; then
            f=$(python3 "$HERE/release_deb.py" "$d" "$(docker image inspect -f '{{.Architecture}}' "$IMAGE")" \
                "$DIR/deb-cache") || exit 1
            files+=("$f")
        else
            echo "--deb $d: no such file, nor <project>[@<version>]" >&2
            exit 2
        fi
    done
    docker rm -f "$NAME" > /dev/null 2>&1 || true
    mkdir -p "$DIR/state"
    rm -rf "$DIR/debs" && mkdir -p "$DIR/debs" # only what this start names
    for d in "${files[@]}"; do cp "$d" "$DIR/debs/"; done
    echo "$PROJECT" > "$DIR/state/project" # the MCP server's project/, and status's
    # Host network: VS Code's CDP listens on 127.0.0.1 only, and the host's MCP server must reach it.
    # ROS stays on this machine (ROS_LOCALHOST_ONLY) in a domain of its own.
    # Realtime as the project's dev container allows it (.devcontainer/devcontainer.json: SYS_NICE, rtprio 99), so that a
    # group with rt_priority runs as in the tutorial; on all cores but the first two, so that a
    # realtime thread that spins cannot starve the host's VS Code window and agents
    cpus=$(nproc)
    cpuset=$([ "$cpus" -gt 2 ] && echo "2-$((cpus - 1))" || echo "0-$((cpus - 1))")
    docker run -d --name "$NAME" --network host --shm-size=1g \
        --cap-add=SYS_NICE --ulimit rtprio=99 --cpuset-cpus="${LAB_CPUS:-$cpuset}" \
        -v "$REPO/fw:/src:ro" -v "$HERE/inside:/lab-inside:ro" -v "$DIR:/lab" -v fw-ui-lab-cache:/cache \
        -e LAB_UID="$(id -u)" -e LAB_GID="$(id -g)" -e LAB_PROJECT="$PROJECT" -e LAB_CDP_PORT="$PORT" \
        -e LAB_FRESH="$fresh" -e LAB_REBUILD="$build" -e LAB_PASSWD="${LAB_PASSWD:-1}" -e LAB_SEED="${start:+1}" \
        "$IMAGE" bash /lab-inside/start.sh > /dev/null
    echo "lab: starting $NAME (the first run builds fw and the extensions: several minutes)"
    for _ in $(seq 1800); do
        if cdp_up; then
            echo "lab: up. VS Code on CDP 127.0.0.1:$PORT, project $DIR/work/$PROJECT"
            exit 0
        fi
        if [ "$(docker inspect -f '{{.State.Running}}' "$NAME" 2> /dev/null)" != true ]; then
            echo "lab: the container stopped:" >&2
            docker logs --tail 40 "$NAME" >&2
            exit 1
        fi
        sleep 1
    done
    echo "lab: VS Code did not answer in 30 min" >&2
    docker logs --tail 40 "$NAME" >&2
    exit 1
    ;;
compare)
    target="${2:?lab.sh compare <project>@<step>}"
    exec python3 "$HERE/answer.py" compare "$target" "$DIR/work/${target%@*}"
    ;;
down)
    docker rm -f "$NAME" > /dev/null 2>&1 && echo "lab: stopped" || echo "lab: was not running"
    ;;
status)
    if [ "$(docker inspect -f '{{.State.Running}}' "$NAME" 2> /dev/null)" = true ]; then
        cdp_up && echo "lab: up (CDP 127.0.0.1:$PORT, project $DIR/work/$PROJECT)" || echo "lab: container running, VS Code not answering yet"
    else echo "lab: down"; fi
    ;;
logs)
    docker logs "$NAME"
    ;;
link)
    mkdir -p "$REPO/.claude/agents" "$REPO/.claude/skills"
    for f in "$HERE"/claude/agents/*.md; do ln -sfn "$f" "$REPO/.claude/agents/$(basename "$f")"; done
    for d in "$HERE"/claude/skills/*/; do ln -sfn "${d%/}" "$REPO/.claude/skills/$(basename "$d")"; done
    echo "lab: linked the agents and skills into $REPO/.claude"
    ;;
*)
    sed -n '2,17p' "$0" | sed 's/^# \{0,1\}//'
    exit 2
    ;;
esac
