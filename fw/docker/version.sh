#!/bin/bash
# fw's version (§5): project(fw VERSION) in CMakeLists.txt. fw, the editor and the viewer go out as one version
# (§6 M9 S6-6), so both package.json must say the same.
#   docker/version.sh                 prints X.Y.Z
#   docker/version.sh --tag <tag>     checks a release tag against it, vX.Y.Z or vX.Y.Z-rc.N, and prints for CI:
#                                     version=X.Y.Z deb=<Debian version> image=<image tag> prerelease=true|false
#                                     (a pre-release's Debian version is X.Y.Z~rc.N, which sorts before X.Y.Z)
#   docker/version.sh --abi [<git ref>]   FW_ABI_VERSION, of the working tree or of a commit or tag
set -eo pipefail
FW=$(cd "$(dirname "$0")/.." && pwd)
fail() { echo "version.sh: $*" >&2; exit 1; }

if [ "${1:-}" = --abi ]; then
    if [ -n "${2:-}" ]; then
        TEXT=$(git -C "$FW" show "$2:fw/include/fw/descriptor.hpp") || fail "no fw/include/fw/descriptor.hpp at $2"
    else
        TEXT=$(cat "$FW/include/fw/descriptor.hpp")
    fi
    ABI=$(sed -n 's/^#define FW_ABI_VERSION \([0-9]*\).*/\1/p' <<< "$TEXT")
    [ -n "$ABI" ] || fail "no #define FW_ABI_VERSION in descriptor.hpp${2:+ at $2}"
    echo "$ABI"
    exit 0
fi

VERSION=$(sed -n 's/^project(fw VERSION \([0-9.]*\).*/\1/p' "$FW/CMakeLists.txt")
[[ $VERSION =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || fail "project(fw VERSION ...) in CMakeLists.txt is '$VERSION', not X.Y.Z"
for pkg in editor viewer; do
    PKG_VERSION=$(sed -n 's/^  "version": "\([^"]*\)",$/\1/p' "$FW/$pkg/package.json" | head -1)
    [ "$PKG_VERSION" = "$VERSION" ] || fail "fw is $VERSION but the $pkg's package.json is '$PKG_VERSION' (docker/bump_version.sh sets all three)"
done

if [ "${1:-}" = --tag ]; then
    TAG=${2:?version.sh --tag <tag>}
    [[ $TAG =~ ^v([0-9]+\.[0-9]+\.[0-9]+)(-rc\.([0-9]+))?$ ]] || fail "$TAG is not a release tag (vX.Y.Z or vX.Y.Z-rc.N)"
    BASE=${BASH_REMATCH[1]} RC=${BASH_REMATCH[3]}
    [ "$BASE" = "$VERSION" ] || fail "the tag $TAG is $BASE, but CMakeLists.txt says $VERSION"
    if [ -n "$RC" ]; then
        printf 'version=%s\ndeb=%s~rc.%s\nimage=%s-rc.%s\nprerelease=true\n' "$VERSION" "$VERSION" "$RC" "$VERSION" "$RC"
    else
        printf 'version=%s\ndeb=%s\nimage=%s\nprerelease=false\n' "$VERSION" "$VERSION" "$VERSION"
    fi
    exit 0
fi
[ -z "${1:-}" ] || fail "unknown argument $1 (--tag <tag>, --abi [<ref>])"
echo "$VERSION"
