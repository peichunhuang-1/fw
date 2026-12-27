#!/bin/bash
# Builds the fw .deb: fw and fw_msgs installed under /opt/fw, with /opt/fw/setup.bash. Run inside
# fw-dev:humble (any architecture it runs as):
#   docker run --rm -v <path>/fw:/src:ro -v <out>:/out fw-dev:humble bash /src/docker/package.sh
# With a volume at /cache (-v <volume>:/cache) the CMake builds are kept there and only changed files rebuild.
# FW_DEB_VERSION: the package's version when it is not fw's own X.Y.Z, a pre-release's X.Y.Z~rc.N (docker/version.sh --tag);
# fw new then names that release's image, X.Y.Z-rc.N. CCACHE_DIR set: compiled through ccache (CI's checks; a release
# builds without it).
set -eo pipefail
ROS_DISTRO=${ROS_DISTRO:-humble}
# shellcheck disable=SC1090  # ROS 2 setup.bash lives under the runtime ROS_DISTRO
source "/opt/ros/$ROS_DISTRO/setup.bash"
PREFIX=${FW_PREFIX:-/opt/fw}
STAGE=/stage
VERSION=$(bash /src/docker/version.sh)
DEB_VERSION=${FW_DEB_VERSION:-$VERSION}
case "$DEB_VERSION" in "$VERSION" | "$VERSION"~*) ;; *)
    echo "FW_DEB_VERSION=$DEB_VERSION is not fw $VERSION" >&2
    exit 1
    ;;
esac
IMAGE_TAG=${DEB_VERSION/\~/-}
ARCH=$(dpkg --print-architecture)
if [ -d /cache ]; then W=/cache/w B_MSGS=/cache/b_msgs B_FW=/cache/b; else W=/w B_MSGS=/w/b_msgs B_FW=/w/b; fi
rm -rf "$W" "$STAGE" && mkdir -p "$W" "$STAGE"
tar -C /src --format=posix --exclude=./build --exclude=./build-tsan --exclude=./build-base \
    --exclude=./editor --exclude=./viewer --exclude=./host --exclude=./tests/fixtures/ekf_nav \
    --exclude=./examples/orb_slam3_fw --exclude=./examples/diffbot_fw \
    -cf - . | tar -C "$W" -xf -

# fw_msgs (the cross-box envelope and EOS state), into the same prefix
LAUNCHER=(${CCACHE_DIR:+-DCMAKE_CXX_COMPILER_LAUNCHER=ccache -DCMAKE_C_COMPILER_LAUNCHER=ccache})
cmake -S "$W/fw_msgs" -B "$B_MSGS" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$PREFIX" -DBUILD_TESTING=OFF \
    "${LAUNCHER[@]}" > "$W/msgs.log" 2>&1 \
    || {
        tail -30 "$W/msgs.log"
        exit 1
    }
cmake --build "$B_MSGS" > "$W/msgs_build.log" 2>&1 || {
    tail -30 "$W/msgs_build.log"
    exit 1
}
DESTDIR=$STAGE cmake --install "$B_MSGS" > /dev/null

# fw itself, without its tests
cmake -S "$W" -B "$B_FW" -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF -DCMAKE_INSTALL_PREFIX="$PREFIX" \
    -DFW_IMAGE_TAG="$IMAGE_TAG" "${LAUNCHER[@]}" > "$W/fw.log" 2>&1 \
    || {
        tail -30 "$W/fw.log"
        exit 1
    }
cmake --build "$B_FW" > "$W/fw_build.log" 2>&1 || {
    grep -E "error|FAILED" "$W/fw_build.log" | head -30
    exit 1
}
DESTDIR=$STAGE cmake --install "$B_FW" > /dev/null

# Dependencies: ROS 2 Humble itself (rmw and ros2 launch are loaded, not linked), Cyclone DDS (fw's default RMW,
# setup.bash; loaded, not linked), dev headers exposed by fw's
# public headers / CMake config (libopencv-core-dev for fw::Image), and the shared libraries' packages
cd "$STAGE"
mkdir -p debian && echo "Source: fw" > debian/control
ELF=$(find ".$PREFIX" -type f \( -name "*.so*" -o -path "*/bin/*" \) -exec sh -c '[ "$(head -c4 "$1" | tail -c3)" = ELF ] && echo "$1"' _ {} \;)
# shellcheck disable=SC2086  # ELF is a list of files
SHLIBS=$(LD_LIBRARY_PATH=$STAGE$PREFIX/lib:$LD_LIBRARY_PATH dpkg-shlibdeps -O -l$STAGE$PREFIX/lib --ignore-missing-info $ELF 2> /dev/null \
    | sed -n 's/^shlibs:Depends=//p')
rm -rf debian
# ROS packages carry no shlibs info (dpkg-shlibdeps skips them): the packages owning the ROS libraries the ELF files load
ROSDEPS=$(for f in $ELF; do LD_LIBRARY_PATH=$STAGE$PREFIX/lib:$LD_LIBRARY_PATH ldd "$f"; done \
    | sed -n "s|.*=> \(/opt/ros/$ROS_DISTRO/[^ ]*\).*|\1|p" | sort -u | xargs -r dpkg -S 2> /dev/null | cut -d: -f1 | sort -u \
    | grep -v "^ros-$ROS_DISTRO-ros-base\$" | paste -sd, - | sed 's/,/, /g')
DEVDEPS=""
if [ -f ".$PREFIX/lib/libfw_image.so" ]; then
    DEVDEPS="libopencv-core-dev"
fi
# The license (GPL-3.0-only, whose text every Debian and Ubuntu system has) and the notice of the code fw includes
mkdir -p usr/share/doc/fw-humble
{
    printf 'Format: https://www.debian.org/doc/packaging-manuals/copyright-format/1.0/\nUpstream-Name: fw\n\n'
    printf 'Files: *\nCopyright: fw maintainers\nLicense: GPL-3\n'
    printf ' On Debian and Ubuntu systems the full text of the GNU General Public License version 3 is in\n'
    printf ' /usr/share/common-licenses/GPL-3.\n\n'
    printf 'Files: third_party/mcap/*\nCopyright: Foxglove Technologies Inc\nLicense: MIT\n'
    sed -e 's/^$/./' -e 's/^/ /' "$W/third_party/mcap/LICENSE"
} > usr/share/doc/fw-humble/copyright
mkdir -p DEBIAN
cat > DEBIAN/control << CONTROL
Package: fw-humble
Version: $DEB_VERSION
Architecture: $ARCH
Maintainer: fw maintainers <noreply@example.com>
Depends: ros-humble-ros-base, ros-humble-rmw-cyclonedds-cpp, doxygen, ${DEVDEPS:+${DEVDEPS}, }${ROSDEPS:+${ROSDEPS}, }${SHLIBS}
Section: devel
Priority: optional
Description: fw robot framework for ROS 2 Humble
 Installs under $PREFIX: the fw CLI, fw_container, the libraries and headers, find_package(fw) with
 fw_add_blocks(), fw_msgs and the built-in blocks. Source /opt/ros/humble/setup.bash, then $PREFIX/setup.bash.
CONTROL
mkdir -p /out
DEB=/out/fw-humble_${DEB_VERSION}_${ARCH}.deb
dpkg-deb --build --root-owner-group "$STAGE" "$DEB" > /dev/null
# Deterministic list of external apt package names so Dockerfile.base can cache them independently of .deb rebuilds
dpkg-deb -f "$DEB" Depends | tr ',' '\n' | sed 's/|.*//; s/([^)]*)//g; s/^[[:space:]]*//; s/[[:space:]]*$//' \
    | grep -v '^$' | grep -vx 'ros-humble-ros-base' | LC_ALL=C sort -u > /out/fw-humble.deps
echo "package: $DEB"
dpkg-deb --info "$DEB" | sed -n '/Depends/p'
dpkg-deb --contents "$DEB" | awk '{print $6}' | grep -E "bin/|setup.bash|fwConfig.cmake|fw_manifest.json|libfw_" | sort
