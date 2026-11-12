#!/bin/bash
# Builds the fw .deb (§5 release form): fw and fw_msgs installed under /opt/fw, with /opt/fw/setup.bash. Run inside
# fw-dev:humble (any architecture it runs as):
#   docker run --rm -v <path>/fw:/src:ro -v <out>:/out fw-dev:humble bash /src/docker/package.sh
set -eo pipefail
source /opt/ros/humble/setup.bash
PREFIX=/opt/fw
STAGE=/stage
VERSION=$(sed -n 's/^project(fw VERSION \([0-9.]*\).*/\1/p' /src/CMakeLists.txt)
ARCH=$(dpkg --print-architecture)
rm -rf /w "$STAGE" && mkdir -p /w "$STAGE"
tar -C /src --exclude=./build --exclude=./build-tsan --exclude=./build-base --exclude=./editor --exclude=./viewer -cf - . | tar -C /w -xf -

# fw_msgs (the cross-box envelope and EOS state), into the same prefix
cmake -S /w/fw_msgs -B /w/b_msgs -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=$PREFIX -DBUILD_TESTING=OFF > /w/msgs.log 2>&1 \
    || { tail -30 /w/msgs.log; exit 1; }
cmake --build /w/b_msgs > /w/msgs_build.log 2>&1 || { tail -30 /w/msgs_build.log; exit 1; }
DESTDIR=$STAGE cmake --install /w/b_msgs > /dev/null

# fw itself, without its tests
cmake -S /w -B /w/b -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF -DCMAKE_INSTALL_PREFIX=$PREFIX > /w/fw.log 2>&1 \
    || { tail -30 /w/fw.log; exit 1; }
cmake --build /w/b > /w/fw_build.log 2>&1 || { grep -E "error|FAILED" /w/fw_build.log | head -30; exit 1; }
DESTDIR=$STAGE cmake --install /w/b > /dev/null

# Dependencies: ROS 2 Humble itself (rmw and ros2 launch are loaded, not linked) and the shared libraries' packages
cd "$STAGE"
mkdir -p debian && echo "Source: fw" > debian/control
ELF=$(find .$PREFIX -type f \( -name "*.so*" -o -path "*/bin/*" \) -exec sh -c '[ "$(head -c4 "$1" | tail -c3)" = ELF ] && echo "$1"' _ {} \;)
SHLIBS=$(LD_LIBRARY_PATH=$STAGE$PREFIX/lib:$LD_LIBRARY_PATH dpkg-shlibdeps -O -l$STAGE$PREFIX/lib --ignore-missing-info $ELF 2>/dev/null \
         | sed -n 's/^shlibs:Depends=//p')
rm -rf debian
# ROS packages carry no shlibs info (dpkg-shlibdeps skips them): the packages owning the ROS libraries the ELF files load
ROSDEPS=$(for f in $ELF; do LD_LIBRARY_PATH=$STAGE$PREFIX/lib:$LD_LIBRARY_PATH ldd "$f"; done \
          | sed -n 's|.*=> \(/opt/ros/humble/[^ ]*\).*|\1|p' | sort -u | xargs -r dpkg -S 2>/dev/null | cut -d: -f1 | sort -u \
          | grep -v '^ros-humble-ros-base$' | paste -sd, - | sed 's/,/, /g')
mkdir -p DEBIAN
cat > DEBIAN/control <<CONTROL
Package: fw-humble
Version: $VERSION
Architecture: $ARCH
Maintainer: fw maintainers <noreply@example.com>
Depends: ros-humble-ros-base, ${ROSDEPS:+${ROSDEPS}, }${SHLIBS}
Section: devel
Priority: optional
Description: fw robot framework for ROS 2 Humble
 Installs under $PREFIX: the fw CLI, fw_container, the libraries and headers, find_package(fw) with
 fw_add_blocks(), fw_msgs and the built-in blocks. Source /opt/ros/humble/setup.bash, then $PREFIX/setup.bash.
CONTROL
mkdir -p /out
DEB=/out/fw-humble_${VERSION}_${ARCH}.deb
dpkg-deb --build --root-owner-group "$STAGE" "$DEB" > /dev/null
echo "package: $DEB"
dpkg-deb --info "$DEB" | sed -n '/Depends/p'
dpkg-deb --contents "$DEB" | awk '{print $6}' | grep -E "bin/|setup.bash|fwConfig.cmake|fw_manifest.json|libfw_" | sort
