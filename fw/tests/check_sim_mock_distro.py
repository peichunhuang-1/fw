#!/usr/bin/env python3
"""How the mock world tells the ROS distribution it runs on (sim-protocol.md, "The ROS distribution"): from the
folders above rclpy's native module, else ROS_DISTRO; refused when the two differ, when neither says, and when it is
not one the world is tested with. No ROS.
    check_sim_mock_distro.py <fw source dir>
"""

import importlib.util
import pathlib
import sys

source = pathlib.Path(sys.argv[1])
spec = importlib.util.spec_from_file_location("fw_sim_mock", source / "tools" / "fw_sim_mock.py")
mock = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mock)

so = "_rclpy_pybind11.cpython-310-x86_64-linux-gnu.so"
apt = f"/opt/ros/humble/lib/python3.10/site-packages/rclpy/{so}"
isaac = f"/isaac-sim/exts/isaacsim.ros2.core/humble/rclpy/rclpy/{so}"
built = f"/home/me/ros2_ws/install/rclpy/lib/python3.10/site-packages/rclpy/{so}"
problems = []


def expect(native, env, distro, said=None):
    got, why = mock.loaded_distro(native, env)
    if got != distro or (said is None) != (why is None) or (said and said not in why):
        problems.append(f"loaded_distro({native!r}, {env!r}) = {(got, why)!r}, not ({distro!r}, ...{said!r}...)")


expect(apt, "humble", "humble")
expect(apt, None, "humble")  # the path is enough
expect(isaac, None, "humble")  # Isaac Sim's bundled rclpy, no ROS_DISTRO
expect(built, "humble", "humble")  # no distribution in the path: ROS_DISTRO
expect(f"/home/humble/ws/install/rclpy/{so}", "humble", "humble")
# only the first folder named for a distribution counts, not one higher up
expect(f"/home/humble/opt/ros/jazzy/lib/rclpy/{so}", None, None, "tested only with humble")
expect(apt, "jazzy", None, "but ROS_DISTRO is jazzy")
expect(built, None, None, "cannot tell")
expect(built, "", None, "cannot tell")
expect(f"/opt/ros/jazzy/lib/python3.12/site-packages/rclpy/{so}", "jazzy", None, "tested only with humble")
expect(built, "jazzy", None, "source /opt/ros/humble/setup.bash")

for p in problems:
    print("FAIL:", p)
print("sim_mock_distro:", "ok" if not problems else f"{len(problems)} problem(s)")
sys.exit(1 if problems else 0)
