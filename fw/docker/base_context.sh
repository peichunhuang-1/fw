#!/bin/bash
# Completes the build context of the base image (Dockerfile.base) in <dir>, which already holds fw-humble.deb,
# fw-humble.deps (docker/package.sh) and both .vsix (docker/package_vsix.sh); used by docker/build_base.sh and by CI.
#   docker/base_context.sh <dir>
set -eo pipefail
FW=$(cd "$(dirname "$0")/.." && pwd)
DIR=${1:?base_context.sh <dir>}
for f in fw-humble.deb fw-humble.deps fw-editor.vsix fw-viewer.vsix; do
    [ -s "$DIR/$f" ] || {
        echo "base_context.sh: $DIR/$f is missing" >&2
        exit 1
    }
done
cp "$FW/docker/Dockerfile.base" "$FW/docker/base_entrypoint.sh" "$DIR/"
chmod +x "$DIR/base_entrypoint.sh"
