# fw (§5): source after ROS 2 Humble, before a project's install/setup.bash:
#   source /opt/ros/humble/setup.bash && source /opt/fw/setup.bash
# Puts fw's CLI, libraries, CMake package (find_package(fw)), fw_msgs and built-in blocks (ament index) in reach.

if [ "${ROS_DISTRO:-}" != "humble" ]; then
    echo "fw: this fw is built for ROS 2 humble; source /opt/ros/humble/setup.bash first (ROS_DISTRO is '${ROS_DISTRO:-unset}')" >&2
    return 1 2>/dev/null || exit 1
fi

_fw_prefix="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
_fw_prepend() {  # var, path: once, at the front
    case ":${!1:-}:" in
        *":$2:"*) ;;
        *) export "$1=$2${!1:+:${!1}}" ;;
    esac
}
_fw_prepend PATH "$_fw_prefix/bin"
# fw's ROS middleware is Cyclone DDS, unless this shell already chose one: Humble's Fast DDS (ROS's own default) can
# crash when several processes stop at once, and eProsima does not fix it in 2.6 (fw: concepts/boxes-ros.md, "RMW")
export RMW_IMPLEMENTATION="${RMW_IMPLEMENTATION:-rmw_cyclonedds_cpp}"
_fw_prepend LD_LIBRARY_PATH "$_fw_prefix/lib"
_fw_prepend AMENT_PREFIX_PATH "$_fw_prefix"
_fw_prepend CMAKE_PREFIX_PATH "$_fw_prefix"
if [ -d "$_fw_prefix/local/lib/python3.10/dist-packages" ]; then
    _fw_prepend PYTHONPATH "$_fw_prefix/local/lib/python3.10/dist-packages"
fi
if [ -n "${BASH_VERSION:-}" ] && [[ $- == *i* ]] && [ -x "$_fw_prefix/bin/fw" ]; then
    eval "$("$_fw_prefix/bin/fw" completion bash 2>/dev/null)" || true
fi
unset -f _fw_prepend
unset _fw_prefix
