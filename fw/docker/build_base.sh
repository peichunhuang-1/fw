#!/bin/bash
# Builds the base image fw-humble:<version>, fw-editor.vsix and fw-viewer.vsix (in the image), and fw-host.vsix (for the
# host), for one architecture, locally:
#   docker/build_base.sh [arm64|amd64]        default: this Docker's own architecture
# Needs fw-dev:humble-<arch> (or fw-dev:humble if its architecture matches <arch>) and Node. Writes to <fw>/build-base/<arch>/.
# Optional environment variables:
#   FW_DEV_IMAGE=<image>  override the dev image used to build the .deb (must match target <arch>)
#   FW_PKG_VOLUME=<name>  incremental C++ build volume for package.sh (default fw-pkg-<arch>-<hash>; empty = clean build)
#   APT_MIRROR=<url>      Ubuntu mirror URL for apt during docker build (e.g. http://free.nchc.org.tw/ubuntu)
set -eo pipefail
FW=$(cd "$(dirname "$0")/.." && pwd)
ARCH=${1:-$(docker version --format '{{.Server.Arch}}')}
case "$ARCH" in
arm64 | amd64) ;;
*)
    echo "unknown architecture: $ARCH (arm64 or amd64)" >&2
    exit 1
    ;;
esac
# Prefer fw-dev:humble-<arch>; fall back to fw-dev:humble when its architecture matches, so cross-compiling works symmetrically from either host.
DEV=${FW_DEV_IMAGE:-}
if [ -n "$DEV" ]; then
    DEV_ARCH=$(docker image inspect --format '{{.Architecture}}' "$DEV" 2> /dev/null || true)
    [ "$DEV_ARCH" = "$ARCH" ] || {
        echo "FW_DEV_IMAGE=$DEV is ${DEV_ARCH:-missing}, expected $ARCH" >&2
        exit 1
    }
else
    for cand in "fw-dev:humble-$ARCH" "fw-dev:humble"; do
        if [ "$(docker image inspect --format '{{.Architecture}}' "$cand" 2> /dev/null || true)" = "$ARCH" ]; then
            DEV=$cand
            break
        fi
    done
    [ -n "$DEV" ] || {
        echo "missing $ARCH dev image (tried fw-dev:humble-$ARCH and fw-dev:humble)" >&2
        echo "build it with: docker build --platform linux/$ARCH -t fw-dev:humble-$ARCH fw/docker" >&2
        exit 1
    }
fi
# The .vsix are built here, on this machine's Node, not the image's: say so before the .deb, not after it
# (docker/package_vsix.sh checks it again; Node 22.12 or later)
NODE_OK=$(node -p 'const [a, b] = process.versions.node.split(".").map(Number); a > 22 || (a === 22 && b >= 12)' 2> /dev/null) \
    || {
        echo "Node is not installed (needs 22.12 or later)" >&2
        exit 1
    }
[ "$NODE_OK" = true ] || {
    echo "Node $(node -v) is too old (needs 22.12 or later)" >&2
    exit 1
}
# fw, the editor and the viewer go out as one version
VERSION=$("$FW/docker/version.sh")
OUT=$FW/build-base/$ARCH
rm -rf "$OUT" && mkdir -p "$OUT"
PKG_VOL_DEFAULT="fw-pkg-${ARCH}-$(printf %s "$FW" | (sha1sum 2> /dev/null || shasum) | cut -c1-8)"
PKG_VOL=${FW_PKG_VOLUME-$PKG_VOL_DEFAULT}
CACHE_ARGS=()
[ -n "$PKG_VOL" ] && CACHE_ARGS=(-v "$PKG_VOL:/cache")

echo "== .deb ($ARCH, $DEV)"
docker run --rm --platform "linux/$ARCH" "${CACHE_ARGS[@]}" -v "$FW:/src:ro" -v "$OUT:/out" "$DEV" bash /src/docker/package.sh > "$OUT/package.log" 2>&1 \
    || {
        tail -30 "$OUT/package.log"
        exit 1
    }
mv "$OUT"/fw-humble_*_"$ARCH".deb "$OUT/fw-humble.deb"

"$FW/docker/package_vsix.sh" "$OUT"
"$FW/docker/base_context.sh" "$OUT"

echo "== image fw-humble:$VERSION ($ARCH)"
BUILD_ARGS=(--build-arg "VERSION=$VERSION")
[ -n "${APT_MIRROR:-}" ] && BUILD_ARGS+=(--build-arg "APT_MIRROR=$APT_MIRROR")
"$FW/docker/ros_image.sh" --platform "linux/$ARCH" > /dev/null # its FROM, pulled again while the registry throttles
docker build --platform "linux/$ARCH" "${BUILD_ARGS[@]}" -t "fw-humble:$VERSION" -f "$OUT/Dockerfile.base" "$OUT" > "$OUT/image.log" 2>&1 \
    || {
        tail -30 "$OUT/image.log"
        exit 1
    }
echo "built fw-humble:$VERSION, $OUT/fw-editor.vsix and $OUT/fw-viewer.vsix (in the image), $OUT/fw-host.vsix (for the host)"
