#!/bin/bash
# Every check of fw from the host, as before a commit (Appendix D): in fw-dev:humble the C++ build, where a compiler
# warning fails it, and ctest (docker/test.sh, built in a volume of this checkout, so only what changed is built
# again); then the editor's and the viewer's typecheck and unit tests on this machine's Node (22.12 or later).
#   docker/test_all.sh [--e2e] [ctest args]      e.g. docker/test_all.sh -R sim
#   --e2e                    also the editor and the viewer in a real VS Code (docker/test_editor.sh, fw-dev-editor:humble)
#   FW_TEST_VOLUME=<name>    the volume of the C++ build (default fw-test-<hash of this checkout's path>)
#   FW_EDITOR_VOLUME=<name>  the volume of --e2e (default fw-editor-cache)
set -eo pipefail
FW=$(cd "$(dirname "$0")/.." && pwd)
E2E=0
ARGS=()
for a in "$@"; do
    if [ "$a" = --e2e ]; then E2E=1; else ARGS+=("$a"); fi
done
VOLUME=${FW_TEST_VOLUME:-fw-test-$(printf %s "$FW" | sha1sum | cut -c1-8)}
command -v npm > /dev/null || { echo "test_all.sh: npm is not on the PATH; the editor's and the viewer's checks need Node 22.12 or later" >&2; exit 1; }

echo "== C++ build and ctest (fw-dev:humble, volume $VOLUME)"
docker run --rm --cap-add SYS_NICE --ulimit rtprio=99 -v "$VOLUME:/cache" -v "$FW:/src:ro" fw-dev:humble \
    bash /src/docker/test.sh "${ARGS[@]}"

for pkg in editor viewer host; do
    echo "== $pkg: typecheck and unit tests"
    cd "$FW/$pkg"
    [ -d node_modules ] || npm ci --no-audit --no-fund > /dev/null
    npm run --silent typecheck
    log=$(mktemp)
    if npm run --silent test:unit > "$log" 2>&1; then ok=1; else ok=0; fi
    grep -E "^# (tests|pass|fail)|^not ok" "$log" || true
    if [ "$ok" = 0 ]; then
        tail -60 "$log"
        rm -f "$log"
        echo "$pkg: unit tests failed" >&2
        exit 1
    fi
    rm -f "$log"
done

if [ "$E2E" = 1 ]; then
    echo "== editor and viewer in VS Code (fw-dev-editor:humble, volume ${FW_EDITOR_VOLUME:-fw-editor-cache})"
    docker run --rm --shm-size=1g -v "${FW_EDITOR_VOLUME:-fw-editor-cache}:/cache" -v "$FW:/src:ro" fw-dev-editor:humble \
        bash /src/docker/test_editor.sh
fi
echo "== all passed"
