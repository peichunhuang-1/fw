# Stands in for colcon's script: fw from the build tree, with the sample blocks installed next to it
fw_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../../.." && pwd)"
if [ ! -x "$fw_root/build/fw" ] || [ ! -d "$fw_root/build/manual_sample" ]; then
  echo "build fw, then: cmake --install build --component fw_sample --prefix build/manual_sample (in $fw_root)" >&2
  return 1
fi
export PATH="$fw_root/build:$PATH"
export AMENT_PREFIX_PATH="$fw_root/build/manual_sample${AMENT_PREFIX_PATH:+:$AMENT_PREFIX_PATH}"
