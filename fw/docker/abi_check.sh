#!/bin/bash
# A patch release keeps the ABI (docs/concepts/versioning.md): compares each of fw's shared libraries in the new .deb
# with the same library in the .deb of the minor version's first release (vX.Y.0), with abidiff (libabigail, package
# abigail-tools). Fails on an incompatible change (a symbol removed or changed) and on a library that is gone;
# added symbols are allowed. Only fw's own symbols count (namespace fw, fw_msgs): one of another library's inline
# functions (rclcpp's, the standard library's) that a build happened to emit out of line is no part of fw's ABI, and
# whoever calls it has its own copy.
#   docker/abi_check.sh <old .deb> <new .deb>
set -eo pipefail
OLD=${1:?abi_check.sh <old .deb> <new .deb>} NEW=${2:?abi_check.sh <old .deb> <new .deb>}
command -v abidiff > /dev/null || {
    echo "abi_check.sh: abidiff is not installed (apt-get install abigail-tools)" >&2
    exit 1
}
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
dpkg-deb -x "$OLD" "$WORK/old"
dpkg-deb -x "$NEW" "$WORK/new"
bad=0
while IFS= read -r lib; do
    rel=${lib#"$WORK/old/"}
    if [ ! -e "$WORK/new/$rel" ]; then
        echo "/$rel: in $(basename "$OLD"), not in $(basename "$NEW")"
        bad=1
        continue
    fi
    rc=0
    abidiff --no-added-syms "$lib" "$WORK/new/$rel" > "$WORK/diff.txt" 2>&1 || rc=$?
    # abidiff's exit status is a bit mask: 1 error, 2 usage, 4 an ABI change, 8 an incompatible ABI change
    if ((rc & 3)); then
        echo "/$rel: abidiff failed ($rc)"
        cat "$WORK/diff.txt"
        bad=1
    elif ((rc & 8)) && grep -qE '^ +\[[DC]\].*(2fw|fw::|fw_msgs)' "$WORK/diff.txt"; then
        echo "/$rel: incompatible"
        cat "$WORK/diff.txt"
        bad=1
    elif ((rc & 8)); then # only other libraries' symbols removed or changed (the [D] / [C] lines)
        echo "/$rel: compatible (only other libraries' inline symbols differ: $(grep -c -E '^ +\[[DC]\]' "$WORK/diff.txt"))"
    else
        echo "/$rel: compatible"
    fi
done < <(find "$WORK/old" -name 'lib*.so*' -type f | sort)
[ "$bad" = 0 ] || {
    echo "the ABI changed: this is a new minor version, not a patch release"
    exit 1
}
