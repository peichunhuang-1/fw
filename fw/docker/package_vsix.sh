#!/bin/bash
# Packs the editor's, the viewer's and fw-host's .vsix into <out>/fw-editor.vsix, <out>/fw-viewer.vsix and
# <out>/fw-host.vsix, on this machine's Node; used by docker/build_base.sh and by CI. Logs in <out>/vsix-<pkg>.log.
# fw-host goes on the host, not in the image, and has a version of its own (RELEASING.md).
#   docker/package_vsix.sh <out>
# (esbuild.mjs uses fs.globSync, and @vscode/vsce needs util.styleText and require() of an ES module: Node 22.12)
set -eo pipefail
FW=$(cd "$(dirname "$0")/.." && pwd)
OUT=${1:?package_vsix.sh <out>}
mkdir -p "$OUT"
OUT=$(cd "$OUT" && pwd)
NODE_OK=$(node -p 'const [a, b] = process.versions.node.split(".").map(Number); a > 22 || (a === 22 && b >= 12)' 2> /dev/null) \
    || {
        echo "Node is not installed (needs 22.12 or later)" >&2
        exit 1
    }
[ "$NODE_OK" = true ] || {
    echo "Node $(node -v) is too old (needs 22.12 or later)" >&2
    exit 1
}
"$FW/docker/version.sh" > /dev/null # fw, the editor and the viewer are one version (fw-host: its own)

for pkg in editor viewer host; do
    echo "== fw-$pkg.vsix"
    (cd "$FW/$pkg" && { [ -d node_modules ] || npm ci --no-audit --no-fund; } && npm run --silent package) > "$OUT/vsix-$pkg.log" 2>&1 \
        || {
            tail -30 "$OUT/vsix-$pkg.log"
            exit 1
        }
    cp "$FW/$pkg/dist/fw-$pkg.vsix" "$OUT/"
    # Every bundle esbuild wrote (and the viewer's wasm decoders) must be in the .vsix: .vscodeignore is an
    # allow-list, and a missing one only shows as a blank webview or a failing load (tests run from the source tree,
    # so they cannot catch it)
    PACKED=$(unzip -Z1 "$OUT/fw-$pkg.vsix")
    for f in "$FW/$pkg"/dist/*.js "$FW/$pkg"/dist/*.css "$FW/$pkg"/dist/*.wasm; do
        [ -e "$f" ] || continue
        grep -qx "extension/dist/$(basename "$f")" <<< "$PACKED" \
            || {
                echo "dist/$(basename "$f") is not in fw-$pkg.vsix: add it to $pkg/.vscodeignore" >&2
                exit 1
            }
    done
    # And the license, GPL-3.0-only (vsce packs $pkg/LICENSE as LICENSE.txt)
    grep -qx "extension/LICENSE.txt" <<< "$PACKED" \
        || {
            echo "LICENSE is not in fw-$pkg.vsix: $pkg/LICENSE, and !LICENSE in $pkg/.vscodeignore" >&2
            exit 1
        }
    # And the licenses of the npm packages its bundles hold (esbuild.mjs, ../shared/notices.mjs); the editor's NOTICE
    # (its additional permission for elkjs)
    grep -qx "extension/dist/THIRD_PARTY_NOTICES.txt" <<< "$PACKED" \
        || {
            echo "dist/THIRD_PARTY_NOTICES.txt is not in fw-$pkg.vsix: add it to $pkg/.vscodeignore" >&2
            exit 1
        }
    if [ -e "$FW/$pkg/NOTICE" ]; then
        grep -qx "extension/NOTICE" <<< "$PACKED" || grep -qx "extension/NOTICE.txt" <<< "$PACKED" \
            || {
                echo "NOTICE is not in fw-$pkg.vsix: !NOTICE in $pkg/.vscodeignore" >&2
                exit 1
            }
    fi
done
