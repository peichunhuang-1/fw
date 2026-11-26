#!/bin/bash
# Builds the base image fw-humble:<version>, fw-editor.vsix and fw-viewer.vsix for one architecture (§4.9), locally:
#   docker/build_base.sh [arm64|amd64]        default: this Docker's own architecture
# Needs fw-dev:humble (amd64: fw-dev:humble-amd64) and Node. Writes to <fw>/build-base/<arch>/.
set -eo pipefail
FW=$(cd "$(dirname "$0")/.." && pwd)
ARCH=${1:-$(docker version --format '{{.Server.Arch}}')}
case "$ARCH" in
    arm64) DEV=fw-dev:humble ;;
    amd64) DEV=fw-dev:humble-amd64 ;;
    *) echo "unknown architecture: $ARCH (arm64 or amd64)" >&2; exit 1 ;;
esac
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

echo "== .deb ($ARCH)"
docker run --rm --platform "linux/$ARCH" -v "$FW:/src:ro" -v "$OUT:/out" "$DEV" bash /src/docker/package.sh > "$OUT/package.log" 2>&1 \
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
docker build --platform "linux/$ARCH" --build-arg "VERSION=$VERSION" -t "fw-humble:$VERSION" -f "$OUT/Dockerfile.base" "$OUT" > "$OUT/image.log" 2>&1 \
    || { tail -30 "$OUT/image.log"; exit 1; }
echo "built fw-humble:$VERSION, $OUT/fw-editor.vsix and $OUT/fw-viewer.vsix"
