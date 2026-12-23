#!/bin/bash
# Sets fw's version for a release (RELEASING.md): CMakeLists.txt and the editor's and the viewer's package.json and
# package-lock.json, in one commit of its own. Needs Node (npm) and git.
#   docker/bump_version.sh X.Y.Z
# A patch release keeps the ABI (docs/concepts/versioning.md): when FW_ABI_VERSION changed since the last release of
# this minor version, only a new minor (or major) version is accepted.
set -eo pipefail
FW=$(cd "$(dirname "$0")/.." && pwd)
fail() {
    echo "bump_version.sh: $*" >&2
    exit 1
}
NEW=${1:?bump_version.sh X.Y.Z}
[[ $NEW =~ ^([0-9]+)\.([0-9]+)\.([0-9]+)$ ]] || fail "$NEW is not X.Y.Z (a pre-release is a tag, vX.Y.Z-rc.N, of X.Y.Z)"
NEW_MM="${BASH_REMATCH[1]}.${BASH_REMATCH[2]}"
OLD=$("$FW/docker/version.sh")
[ "$NEW" != "$OLD" ] || fail "fw is $NEW already"
[ "$(printf '%s\n%s\n' "$OLD" "$NEW" | sort -V | tail -1)" = "$NEW" ] || fail "$NEW is older than $OLD"

# The newest release of the new version's minor, if there is one: its ABI must be this one's
LAST=$(git -C "$FW" tag --list "v$NEW_MM.*" | grep -E '^v[0-9]+\.[0-9]+\.[0-9]+$' | sort -V | tail -1 || true)
if [ -n "$LAST" ]; then
    WAS=$("$FW/docker/version.sh" --abi "$LAST") NOW=$("$FW/docker/version.sh" --abi)
    [ "$WAS" = "$NOW" ] || fail "FW_ABI_VERSION is $NOW, but $LAST has $WAS: the ABI changed, so this is a new minor version, not $NEW"
fi

sed -i "s/^project(fw VERSION $OLD /project(fw VERSION $NEW /" "$FW/CMakeLists.txt"
for pkg in editor viewer; do
    (cd "$FW/$pkg" && npm version "$NEW" --no-git-tag-version --allow-same-version > /dev/null)
done
[ "$("$FW/docker/version.sh")" = "$NEW" ] || fail "the files do not all say $NEW now"
echo "fw $OLD -> $NEW: CMakeLists.txt, editor/ and viewer/ package.json and package-lock.json"
echo "next: commit (\"release: fw $NEW\"), merge to main, then tag v$NEW on that commit (RELEASING.md)"
