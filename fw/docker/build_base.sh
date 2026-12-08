#!/bin/bash
# Builds the base image fw-humble:<version>, fw-editor.vsix and fw-viewer.vsix for one architecture (§4.9), locally:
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
    arm64|amd64) ;;
    *) echo "unknown architecture: $ARCH (arm64 or amd64)" >&2; exit 1 ;;
esac
# Prefer fw-dev:humble-<arch>; fall back to fw-dev:humble when its architecture matches, so cross-compiling works symmetrically from either host.
DEV=${FW_DEV_IMAGE:-}
if [ -n "$DEV" ]; then
    DEV_ARCH=$(docker image inspect --format '{{.Architecture}}' "$DEV" 2>/dev/null || true)
    [ "$DEV_ARCH" = "$ARCH" ] || { echo "FW_DEV_IMAGE=$DEV is ${DEV_ARCH:-missing}, expected $ARCH" >&2; exit 1; }
else
    for cand in "fw-dev:humble-$ARCH" "fw-dev:humble"; do
        if [ "$(docker image inspect --format '{{.Architecture}}' "$cand" 2>/dev/null || true)" = "$ARCH" ]; then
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
# (esbuild.mjs uses fs.globSync, and @vscode/vsce needs util.styleText and require() of an ES module: Node 22.12)
NODE_OK=$(node -p 'const [a, b] = process.versions.node.split(".").map(Number); a > 22 || (a === 22 && b >= 12)' 2>/dev/null) \
    || { echo "Node is not installed (needs 22.12 or later)" >&2; exit 1; }
[ "$NODE_OK" = true ] || { echo "Node $(node -v) is too old (needs 22.12 or later)" >&2; exit 1; }
VERSION=$(sed -n 's/^project(fw VERSION \([0-9.]*\).*/\1/p' "$FW/CMakeLists.txt")
# fw, the editor and the viewer go out as one version (§6 M9 S6-6)
for pkg in editor viewer; do
    PKG_VERSION=$(node -p "require('$FW/$pkg/package.json').version")
    [ "$VERSION" = "$PKG_VERSION" ] || { echo "fw is $VERSION but the $pkg is $PKG_VERSION" >&2; exit 1; }
done
OUT=$FW/build-base/$ARCH
rm -rf "$OUT" && mkdir -p "$OUT"
PKG_VOL_DEFAULT="fw-pkg-${ARCH}-$(printf %s "$FW" | (sha1sum 2>/dev/null || shasum) | cut -c1-8)"
PKG_VOL=${FW_PKG_VOLUME-$PKG_VOL_DEFAULT}
CACHE_ARGS=()
[ -n "$PKG_VOL" ] && CACHE_ARGS=(-v "$PKG_VOL:/cache")

echo "== .deb ($ARCH, $DEV)"
docker run --rm --platform "linux/$ARCH" "${CACHE_ARGS[@]}" -v "$FW:/src:ro" -v "$OUT:/out" "$DEV" bash /src/docker/package.sh > "$OUT/package.log" 2>&1 \
    || { tail -30 "$OUT/package.log"; exit 1; }
mv "$OUT/fw-humble_${VERSION}_$ARCH.deb" "$OUT/fw-humble.deb"

for pkg in editor viewer; do
    echo "== fw-$pkg.vsix"
    (cd "$FW/$pkg" && npm run --silent package) > "$OUT/vsix-$pkg.log" 2>&1 || { tail -30 "$OUT/vsix-$pkg.log"; exit 1; }
    cp "$FW/$pkg/dist/fw-$pkg.vsix" "$OUT/"
    # Every bundle esbuild wrote (and the viewer's wasm decoders) must be in the .vsix: .vscodeignore is an
    # allow-list, and a missing one only shows as a blank webview or a failing load (tests run from the source tree,
    # so they cannot catch it)
    PACKED=$(unzip -Z1 "$OUT/fw-$pkg.vsix")
    for f in "$FW/$pkg"/dist/*.js "$FW/$pkg"/dist/*.css "$FW/$pkg"/dist/*.wasm; do
        [ -e "$f" ] || continue
        grep -qx "extension/dist/$(basename "$f")" <<< "$PACKED" \
            || { echo "dist/$(basename "$f") is not in fw-$pkg.vsix: add it to $pkg/.vscodeignore" >&2; exit 1; }
    done
done
cp "$FW/docker/Dockerfile.base" "$FW/docker/base_entrypoint.sh" "$OUT/"
chmod +x "$OUT/base_entrypoint.sh"

echo "== image fw-humble:$VERSION ($ARCH)"
BUILD_ARGS=(--build-arg "VERSION=$VERSION")
[ -n "${APT_MIRROR:-}" ] && BUILD_ARGS+=(--build-arg "APT_MIRROR=$APT_MIRROR")
docker build --platform "linux/$ARCH" "${BUILD_ARGS[@]}" -t "fw-humble:$VERSION" -f "$OUT/Dockerfile.base" "$OUT" > "$OUT/image.log" 2>&1 \
    || { tail -30 "$OUT/image.log"; exit 1; }
echo "built fw-humble:$VERSION, $OUT/fw-editor.vsix and $OUT/fw-viewer.vsix"
