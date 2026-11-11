#!/bin/bash
# Builds the base image fw-humble:<version> and dist/fw-editor.vsix for one architecture (§4.9), locally:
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
VERSION=$(sed -n 's/^project(fw VERSION \([0-9.]*\).*/\1/p' "$FW/CMakeLists.txt")
EDITOR_VERSION=$(node -p "require('$FW/editor/package.json').version")
[ "$VERSION" = "$EDITOR_VERSION" ] || { echo "fw is $VERSION but the editor is $EDITOR_VERSION" >&2; exit 1; }
OUT=$FW/build-base/$ARCH
rm -rf "$OUT" && mkdir -p "$OUT"

echo "== .deb ($ARCH)"
docker run --rm --platform "linux/$ARCH" -v "$FW:/src:ro" -v "$OUT:/out" "$DEV" bash /src/docker/package.sh > "$OUT/package.log" 2>&1 \
    || { tail -30 "$OUT/package.log"; exit 1; }
mv "$OUT/fw-humble_${VERSION}_$ARCH.deb" "$OUT/fw-humble.deb"

echo "== .vsix"
(cd "$FW/editor" && npm run --silent package) > "$OUT/vsix.log" 2>&1 || { tail -30 "$OUT/vsix.log"; exit 1; }
cp "$FW/editor/dist/fw-editor.vsix" "$OUT/"
# Every bundle esbuild wrote must be in the .vsix: .vscodeignore is an allow-list, and a missing page
# bundle only shows as a blank webview (tests run from the source tree, so they cannot catch it)
PACKED=$(unzip -Z1 "$OUT/fw-editor.vsix")
for f in "$FW"/editor/dist/*.js "$FW"/editor/dist/*.css; do
    grep -qx "extension/dist/$(basename "$f")" <<< "$PACKED" \
        || { echo "dist/$(basename "$f") is not in the .vsix: add it to editor/.vscodeignore" >&2; exit 1; }
done
cp "$FW/docker/Dockerfile.base" "$FW/docker/base_entrypoint.sh" "$OUT/"
chmod +x "$OUT/base_entrypoint.sh"

echo "== image fw-humble:$VERSION ($ARCH)"
docker build --platform "linux/$ARCH" --build-arg "VERSION=$VERSION" -t "fw-humble:$VERSION" -f "$OUT/Dockerfile.base" "$OUT" > "$OUT/image.log" 2>&1 \
    || { tail -30 "$OUT/image.log"; exit 1; }
echo "built fw-humble:$VERSION and $OUT/fw-editor.vsix"
