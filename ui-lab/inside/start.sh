#!/bin/bash
# Runs inside the lab container (see ../lab.sh): installs fw as a user gets it (/opt/fw, no tests), packs and installs
# the two extensions, makes a project with fw new, and starts VS Code on a virtual screen with the Chrome DevTools
# Protocol open on 127.0.0.1:$LAB_CDP_PORT, for the MCP server (../mcp/server.mjs) on the host.
#
# Mounts: /src = the repo's fw/ (read only), /lab = the lab folder on the host, /cache = a volume kept between runs.
# Env: LAB_UID/LAB_GID (who owns /lab on the host), LAB_PROJECT, LAB_CDP_PORT, LAB_REBUILD (1: build again),
# LAB_SEED (1: the project is /lab/seed/$LAB_PROJECT, a tutorial answer, not fw new's).
set -eo pipefail
: "${LAB_UID:?}" "${LAB_GID:?}" "${LAB_PROJECT:=demo}" "${LAB_CDP_PORT:=9222}"
log() { echo "[lab] $*"; }
source /opt/ros/humble/setup.bash

# ---- fw, as /opt/fw (the release layout, like docker/package.sh, without the .deb) ----
W=/cache/w
if [ "${LAB_REBUILD:-1}" = 1 ] || [ ! -x /cache/opt-fw/bin/fw ]; then
    log "building fw (only what changed is built again)"
    mkdir -p "$W"
    # tar keeps the files' times, so ninja builds again only what changed
    tar -C /src --format=posix --exclude=./build --exclude=./build-tsan --exclude=./build-base --exclude=./build-release \
        --exclude=./editor --exclude=./viewer --exclude=./tests/fixtures/ekf_nav \
        --exclude=./examples/orb_slam3_fw --exclude=./examples/diffbot_fw -cf - . | tar -C "$W" -xf -
    cmake -S "$W/fw_msgs" -B /cache/b_msgs -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/cache/opt-fw \
        -DBUILD_TESTING=OFF > /cache/msgs.log 2>&1 || {
        tail -30 /cache/msgs.log
        exit 1
    }
    cmake --build /cache/b_msgs > /cache/msgs_build.log 2>&1 || {
        tail -30 /cache/msgs_build.log
        exit 1
    }
    cmake --install /cache/b_msgs > /dev/null
    cmake -S "$W" -B /cache/b -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF -DCMAKE_INSTALL_PREFIX=/cache/opt-fw \
        > /cache/fw.log 2>&1 || {
        tail -30 /cache/fw.log
        exit 1
    }
    cmake --build /cache/b > /cache/fw_build.log 2>&1 || {
        grep -E "error|FAILED" /cache/fw_build.log | head -30
        exit 1
    }
    cmake --install /cache/b > /dev/null
fi
ln -sfn /cache/opt-fw /opt/fw
set +u
source /opt/fw/setup.bash
log "fw $(fw --version 2> /dev/null | head -1)"

# ---- packages the project needs (lab.sh up --deb): their dependencies from apt, then the package itself. fw-humble
# is /opt/fw here, built from the source, so that dependency is not asked of dpkg ----
shopt -s nullglob
debs=(/lab/debs/*.deb)
shopt -u nullglob
if [ ${#debs[@]} -gt 0 ]; then
    deps=$(for d in "${debs[@]}"; do dpkg-deb -f "$d" Depends; done | tr ',' '\n' | sed -E 's/\(.*\)//; s/\|.*//; s/ //g' \
        | grep -v '^fw-humble$' | grep -v '^$' | sort -u)
    log "installing ${debs[*]##*/} and $(echo "$deps" | wc -l) dependencies"
    # apt-get update again while Ubuntu's mirror is syncing ("Mirror sync in progress?")
    # shellcheck disable=SC2086  # deps is a list of packages
    (for i in 1 2 3 4 5; do
        apt-get update -qq && break
        [ "$i" = 5 ] && exit 1
        sleep 15
    done \
        && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends $deps) > /cache/debs.log 2>&1 \
        || {
            log "the dependencies did not install:"
            tail -20 /cache/debs.log
            exit 1
        }
    dpkg -i --ignore-depends=fw-humble "${debs[@]}" >> /cache/debs.log 2>&1 || {
        log "dpkg failed:"
        tail -20 /cache/debs.log
        exit 1
    }
fi

# ---- the two extensions, packed (.vsix) and installed as a user installs them ----
export npm_config_cache=/cache/npm
# Their sources import ../../shared (fw/shared): the layout of fw/ is kept
rm -rf /cache/ext-src/shared && mkdir -p /cache/ext-src && cp -R /src/shared /cache/ext-src/shared
for e in editor viewer; do
    if [ "${LAB_REBUILD:-1}" = 1 ] || [ ! -f "/cache/fw-$e.vsix" ]; then
        log "packing the $e extension"
        # The sources afresh; node_modules kept between runs, and npm ci only when the lock file changed
        mkdir -p "/cache/ext-src/$e"
        find "/cache/ext-src/$e" -mindepth 1 -maxdepth 1 ! -name node_modules -exec rm -rf {} +
        tar -C "/src/$e" --exclude=./node_modules --exclude=./dist --exclude=./.vscode-test -cf - . | tar -C "/cache/ext-src/$e" -xf -
        if ! cmp -s "/cache/ext-src/$e/package-lock.json" "/cache/ext-src/$e.lock"; then
            (cd "/cache/ext-src/$e" && npm ci --no-audit --no-fund --loglevel=error > /dev/null)
            cp "/cache/ext-src/$e/package-lock.json" "/cache/ext-src/$e.lock"
        fi
        # vsce needs an ES module: Node 22.11 loads one only with the flag
        (cd "/cache/ext-src/$e" && NODE_OPTIONS=--experimental-require-module npm run --silent package > "/cache/pack-$e.log" 2>&1) || {
            tail -30 "/cache/pack-$e.log"
            exit 1
        }
        cp "/cache/ext-src/$e/dist/fw-$e.vsix" "/cache/fw-$e.vsix"
    fi
done

# ---- VS Code (stable, downloaded once) ----
if [ ! -x /cache/vscode/code ]; then
    log "downloading VS Code"
    CODE_DIR=$(cd /cache/ext-src/editor && node -e '
      require("@vscode/test-electron").downloadAndUnzipVSCode({ cachePath: "/cache/vscode-dl", version: "stable" })
        .then((p) => console.log(require("node:path").dirname(p)))')
    ln -sfn "$CODE_DIR" /cache/vscode
fi

# ---- what the user owns: home, profile, project (all under /lab, so the host sees them) ----
# The host's user, known by name here too, as in a dev container. LAB_PASSWD=0 leaves the uid without an entry, as
# `docker run -u <uid>` does: what looks the user up (os.userInfo(), getpass) fails there, and that can be tested
if [ "${LAB_PASSWD:-1}" = 1 ]; then
    getent passwd "$LAB_UID" > /dev/null || echo "lab:x:$LAB_UID:$LAB_GID:lab:/lab/home:/bin/bash" >> /etc/passwd
    getent group "$LAB_GID" > /dev/null || echo "lab:x:$LAB_GID:" >> /etc/group
fi
as_user() { setpriv --reuid="$LAB_UID" --regid="$LAB_GID" --clear-groups env HOME=/lab/home "$@"; }
mkdir -p /lab/home /lab/state /lab/work /lab/out /lab/docs
chown "$LAB_UID:$LAB_GID" /lab/home /lab/state /lab/work /lab/out /lab/docs
# A terminal of the project: ROS, fw, and the project's own build once there is one
cat > /lab/home/.bashrc << 'RC'
source /opt/ros/humble/setup.bash
source /opt/fw/setup.bash
export ROS_DOMAIN_ID=${ROS_DOMAIN_ID:-77} ROS_LOCALHOST_ONLY=1
[ -f install/setup.bash ] && source install/setup.bash
PS1='\u@lab:\w\$ '
RC
chown "$LAB_UID:$LAB_GID" /lab/home/.bashrc
# The docs a user has (fw docs --path), where the MCP server can hand them to the tester
# An fw that does not run gives no path, and "/." is the whole container with /proc in it: it filled the host's disk
docs=$(fw docs --path) && [ -f "$docs/README.md" ] || {
    log "fw does not run in this image (built before Cyclone DDS? build it again: ../README.md)"
    exit 1
}
rm -rf /lab/docs/* && cp -R "$docs/." /lab/docs/ && chown -R "$LAB_UID:$LAB_GID" /lab/docs

PROFILE=/lab/state/profile
if [ "${LAB_FRESH:-1}" = 1 ]; then
    rm -rf "$PROFILE" "/lab/work/$LAB_PROJECT"
fi
mkdir -p "$PROFILE/User" && cp /lab-inside/settings.json "$PROFILE/User/settings.json"
chown -R "$LAB_UID:$LAB_GID" "$PROFILE"
CODE=/cache/vscode/bin/code
for e in editor viewer; do
    as_user "$CODE" --user-data-dir "$PROFILE" --extensions-dir "$PROFILE/ext" --install-extension "/cache/fw-$e.vsix" --force > /dev/null
done
if [ ! -d "/lab/work/$LAB_PROJECT" ] && [ "${LAB_SEED:-}" = 1 ]; then
    # A tutorial answer (lab.sh up --start): the project as the reader has it at that point, built as they built it
    cp -R "/lab/seed/$LAB_PROJECT" "/lab/work/$LAB_PROJECT" && chown -R "$LAB_UID:$LAB_GID" "/lab/work/$LAB_PROJECT"
    (cd "/lab/work/$LAB_PROJECT" && as_user colcon build > /lab/state/seed_build.log 2>&1) \
        || {
            log "the answer did not build:"
            tail -30 /lab/state/seed_build.log
            exit 1
        }
    log "the project /lab/work/$LAB_PROJECT is a tutorial answer, built"
elif [ ! -d "/lab/work/$LAB_PROJECT" ]; then
    (cd /lab/work && as_user fw new "$LAB_PROJECT" > /dev/null)
    log "made the project /lab/work/$LAB_PROJECT with fw new"
fi

# ---- the screen and VS Code ----
export DISPLAY=:99
Xvfb :99 -screen 0 1600x1000x24 -nolisten tcp > /lab/state/xvfb.log 2>&1 &
for _ in $(seq 50); do
    [ -e /tmp/.X11-unix/X99 ] && break
    sleep 0.1
done
log "VS Code on :99, CDP on 127.0.0.1:$LAB_CDP_PORT"
cd "/lab/work/$LAB_PROJECT"
export ROS_DOMAIN_ID=77 ROS_LOCALHOST_ONLY=1
# The process stays in the foreground: the container lives as long as VS Code does
setpriv --reuid="$LAB_UID" --regid="$LAB_GID" --clear-groups env HOME=/lab/home \
    /cache/vscode/code "/lab/work/$LAB_PROJECT" --user-data-dir "$PROFILE" --extensions-dir "$PROFILE/ext" \
    --remote-debugging-port="$LAB_CDP_PORT" \
    --no-sandbox --disable-gpu --disable-workspace-trust --skip-welcome --skip-release-notes --disable-telemetry \
    --disable-renderer-backgrounding --disable-backgrounding-occluded-windows --disable-background-timer-throttling \
    --password-store=basic > /lab/state/code.log 2>&1
log "VS Code ended"
