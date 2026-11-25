#!/usr/bin/env python3
"""The hand-written part of the example tutorial, between the tours: code.py <stage> [<project>]

Each stage does what one passage of fw/docs/example/ tells the reader to type. Code that the tutorial prints is taken
from its Markdown, so a tour fails when the printed code does not build; files it only links are copied from
fw/examples/ekf_nav.
"""
import os
import re
import shutil
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
DOCS = HERE.parent / "example"
EXAMPLE = HERE.parent.parent / "examples" / "ekf_nav"
PROJECT = Path(sys.argv[2]) if len(sys.argv) > 2 else Path(os.environ.get("FW_TOUR_WORK", HERE / "work")) / "ui/ws/ekf_nav"

FENCE = re.compile(r"^```(\w*)\n(.*?)^```$", re.M | re.S)


def md(step):
    return next(DOCS.glob(f"{step:02d}-*.md")).read_text()


def labelled(step, path):
    """The code block under the line **`path`**."""
    text = md(step)
    at = text.index(f"**`{path}`**")
    return FENCE.search(text, at).group(2)


def block(step, containing, nth=0):
    """The nth code block of the step that contains the text."""
    found = [m.group(2) for m in FENCE.finditer(md(step)) if containing in m.group(2)]
    return found[nth]


def put(path, text):
    file = PROJECT / path
    file.parent.mkdir(parents=True, exist_ok=True)
    file.write_text(text)
    print("wrote", path)


def write(step, path):
    put(path, labelled(step, path))


def copy(*paths):
    for path in paths:
        (PROJECT / path).parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(EXAMPLE / path, PROJECT / path)
        print("copied", path)


def edit(path, old, new, count=1):
    file = PROJECT / path
    text = file.read_text()
    if text.count(old) != count:
        sys.exit(f"{path}: expected {count} of {old!r}, found {text.count(old)}")
    file.write_text(text.replace(old, new))
    print("edited", path)


def fw_params(step, path, name):
    """Replaces the file's FW_PARAMS with the one the step prints (RANGE and DESC added)."""
    file = PROJECT / path
    text = file.read_text()
    new = block(step, f"FW_PARAMS(ekf_nav::{name},", -1)
    file.write_text(text[: text.index("FW_PARAMS(")] + new)
    print("edited", path)


def same_as_example(path, later=()):
    # The same lines: where a reader puts a member or a registration is theirs, and the example's comments are its own;
    # so is the order of fw_add_blocks' libraries, which the editor adds as a step first needs one.
    # later: the example's lines that a later step adds, which the file does not have yet
    def line(l):
        return " ".join(sorted(l.split())) if l.startswith("fw_add_blocks(") else l

    def lines(file, skip=()):
        return sorted(line(l) for l in file.read_text().split("\n")
                      if l.strip() and not l.startswith(("// ", "# ")) and not any(l.startswith(k) for k in skip))

    if lines(PROJECT / path) != lines(EXAMPLE / path, later):
        sys.exit(f"{path} differs from fw/examples/ekf_nav: the tutorial says they are the same by now")
    print("same as the example:", path)


def s3a():  # 3.1 the ranges, 3.2 truth.hpp
    fw_params(3, "params/sim_params.hpp", "SimParams")
    write(3, "drivers/truth.hpp")


def s3b():  # 3.4
    put("drivers/imu_sim/imu_sim.cpp", block(3, '#include "drivers/truth.hpp"'))


def s3c():  # 3.5 the parameter file's content, after Create
    write(3, "config/sensors/imu.yaml")


def s4a():  # 4.1 bodies and files, 4.2 the two fields, 4.3 ranges and file, 4.4 the message
    copy("drivers/wheel_sim/wheel_sim.cpp", "drivers/gps_sim/gps_sim.cpp")
    write(4, "config/sensors/wheel.yaml")
    write(4, "config/sensors/gps.yaml")
    write(4, "types/ekf_state.hpp")
    fw_params(4, "params/ekf_params.hpp", "EkfParams")
    write(4, "config/ekf.yaml")
    write(4, "msg/EkfStatus.msg")
    edit("CMakeLists.txt", "find_package(nav_msgs REQUIRED)\n",
         "find_package(nav_msgs REQUIRED)\nfind_package(rosidl_default_generators REQUIRED)\n\n"
         "rosidl_generate_interfaces(${PROJECT_NAME}\n  msg/EkfStatus.msg)\n"
         "rosidl_get_typesupport_target(own_msgs_target ${PROJECT_NAME} rosidl_typesupport_cpp)\n")
    edit("CMakeLists.txt", "\nfw_add_blocks(LIBRARIES fw::ros ", "\nfw_add_blocks(LIBRARIES fw::ros ${own_msgs_target} ")
    edit("package.xml", "<buildtool_depend>ament_cmake</buildtool_depend>\n",
         "<buildtool_depend>ament_cmake</buildtool_depend>\n" + block(4, "<member_of_group>"))


def s4b():  # 4.6
    write(4, "algorithms/Ekf/Ekf.cpp")


def snippet(step, containing):
    """A code block of the step that is a part of a file: its lines without the comment that says where they go."""
    lines = block(step, containing).split("\n")
    if lines[0].strip().startswith("// "):
        lines = lines[1:]
    return "\n".join(lines).rstrip("\n") + "\n"


def before(path, anchor, text):
    edit(path, anchor, text + anchor)


def cmake_package(name):
    edit("CMakeLists.txt", "\nfind_package(rosidl_default_generators", f"\nfind_package({name} REQUIRED)\nfind_package(rosidl_default_generators")
    text = (PROJECT / "CMakeLists.txt").read_text()
    line = re.search(r"^fw_add_blocks\(LIBRARIES .*\)$", text, re.M).group(0)
    edit("CMakeLists.txt", line, line[:-1] + " ${" + name + "_TARGETS})")
    last = re.findall(r"^  <depend>.*</depend>\n", (PROJECT / "package.xml").read_text(), re.M)[-1]
    edit("package.xml", last, last + f"  <depend>{name}</depend>\n")


EKF = "algorithms/Ekf/Ekf.cpp"
ROS = "algorithms/io/nav_ros.cpp"


def s5():  # 5.1 the ROS boundary, 5.2 the reset service
    write(5, ROS)
    cmake_package("std_srvs")
    before(EKF, "\n#include \"fw/fw.hpp\"", "#include <std_srvs/srv/trigger.hpp>\n")
    before(EKF, "\n  private:", snippet(5, "void on_reset("))
    edit(EKF, '    ON_PERIOD(20ms, &Ekf::on_period, EMITS("state", "pose", "status")));\n', snippet(5, "SERVES("))


def ros_output(step, port):
    """nav_ros_out's registration as the step prints it."""
    text = (PROJECT / ROS).read_text()
    a = text.index("FW_REGISTER_ROS_OUTPUT(nav_ros_out,")
    b = text.index(")));\n", a) + len(")));\n")
    (PROJECT / ROS).write_text(text[:a] + block(step, f'("{port}", ') + text[b:])
    print("edited", ROS)


def s6a():  # 6.1 the lidar's body and file, 6.2 the hand-written types and the summary message
    copy("drivers/lidar_sim/lidar_sim.cpp")
    write(6, "config/sensors/lidar.yaml")
    write(6, "types/scan.hpp")
    write(6, "msg/GridSummary.msg")
    edit("CMakeLists.txt", "  msg/EkfStatus.msg)", "  msg/EkfStatus.msg\n  msg/GridSummary.msg)")
    copy("types/grid.hpp", "types/grid.cpp")


def s6b():  # 6.3 the four bodies, 6.4 the correction into Ekf, 6.5 the map out to ROS
    for name in ["scan_deskew", "scan_match", "grid_update", "map_export"]:
        copy(f"algorithms/{name}/{name}.cpp")
    before(EKF, '#include "types/ekf_state.hpp"', '#include "types/correction.hpp"\n')
    before(EKF, "\n  private:", snippet(6, "void on_corr("))
    gps = '    ON(("gps", sensor_msgs::msg::NavSatFix, trigger, QUEUE(16, drop_oldest)), &Ekf::on_gps, USES("params")),\n'
    edit(EKF, gps, gps + snippet(6, 'ON(("corr"'))
    edit(EKF, "std::uint64_t gps_ = 0;", "std::uint64_t gps_ = 0, corr_ = 0;")
    edit(EKF, "        status.gps_updates = gps_;\n", "        status.gps_updates = gps_;\n        status.corrections = corr_;\n")
    before(ROS, "#include <std_srvs/srv/trigger.hpp>", "#include <nav_msgs/msg/occupancy_grid.hpp>\n")
    ros_output(6, "map")


def s6c():  # 6.6 what the canvas does not write: the new port's topic and the resource's options
    edit("graphs/nav.graph.yaml", "status: /nav/status }", "status: /nav/status, map: /nav/map }")
    edit("graphs/nav.graph.yaml", "grid: { type: ekf_nav/Grid }", "grid: { type: ekf_nav/Grid, policy: versioned, max_retained_tiles: 100000 }")


def s7a():  # 7.1 the ranges, the file, the hand-written types
    fw_params(7, "params/keyframe_params.hpp", "KeyframeParams")
    write(7, "config/keyframe.yaml")
    copy("types/pose_graph.hpp", "types/pose_graph.cpp")


def s7b():  # 7.2 the four bodies, 7.3 the TF output, 7.4 the last pose and the end of data in Ekf
    for name in ["Keyframer", "PoseGraphBlock", "optimize", "tf_maker"]:
        copy(f"algorithms/{name}/{name}.cpp")
    before(ROS, "#include <nav_msgs/msg/occupancy_grid.hpp>", "#include <geometry_msgs/msg/transform_stamped.hpp>\n")
    before(ROS, '#include "fw/ros_io.hpp"', '#include "fw/ros/tf.hpp"\n')
    with open(PROJECT / ROS, "a") as f:
        f.write(block(7, "FW_REGISTER_TF_OUTPUT("))
    before(EKF, "#include <algorithm>", "#include <cstdio>\n")
    text = (PROJECT / EKF).read_text()
    a = text.index("    void on_configure() {")
    b = text.index("    }\n", a) + len("    }\n")
    c = text.index("FW_REGISTER_ALGORITHM_CLASS(Ekf,")
    (PROJECT / EKF).write_text(text[:a] + snippet(7, "void on_eos(") + text[b:c] + block(7, "FW_REGISTER_ALGORITHM_CLASS(Ekf,"))
    print("edited", EKF)
    same_as_example(EKF)


def s7c():  # 7.5 the resource's options, in text
    edit("graphs/nav.graph.yaml", "graph: { type: ekf_nav/PoseGraph }",
         'graph: { type: ekf_nav/PoseGraph, store: "data://graph/graph.txt", create_if_missing: true, backup_on_open: true, keep: 3 }')


def s8a():  # 8.1 the ranges and the file
    edit("params/mission_params.hpp", "          FIELD(drain_per_s),\n          FIELD(charge_per_s))",
         "          FIELD(drain_per_s, RANGE(0, 100)), FIELD(charge_per_s, RANGE(0, 100)))")
    write(8, "config/mission.yaml")


def s8b():  # 8.1-8.3 the bodies, the command out to ROS, the two trees the tour does not draw
    for name in ["Battery", "battery_ok", "next_goal", "GoTo", "Charge"]:
        copy(f"algorithms/{name}/{name}.cpp")
    before(ROS, "#include <nav_msgs/msg/occupancy_grid.hpp>", "#include <geometry_msgs/msg/twist.hpp>\n")
    edit(ROS, '           ("map", nav_msgs::msg::OccupancyGrid, trigger)));\n',
         '           ("map", nav_msgs::msg::OccupancyGrid, trigger),\n' + block(8, '("cmd", geometry_msgs::msg::Twist, trigger)));', -1))
    same_as_example(ROS, later=["#include <std_msgs/msg/bool.hpp>", "FW_REGISTER_ROS_INPUT(estop_in,"])  # step 11's emergency stop
    for tree in ["patrol", "mission"]:
        put(f"graphs/trees/{tree}.tree.yaml", block(8, {"patrol": "next_goal: { index", "mission": "ReactiveSequence"}[tree]))


def s8c():  # 8.4 the new port's topic, in text
    edit("graphs/nav.graph.yaml", "map: /nav/map }", "map: /nav/map, cmd: /nav/cmd_vel }")


def s8d():  # 8.5 the block that crashes
    copy("algorithms/Chaos/Chaos.cpp")
    put("config/chaos.yaml", "crash_after_s: 0\n")


def s8e():  # 8.3 dock.tree.yaml, as printed
    put("graphs/trees/dock.tree.yaml", block(8, "Sleep: { duration: 1s }"))


G = "graphs/nav.graph.yaml"


def s9():  # 9.1 the options, in text
    edit(G, 'ros_distro: "humble"\n', 'ros_distro: "humble"\ncores: 8\n')
    for box, options in [("sense", ["workers: 1", "tap_record: true"]), ("est", ["workers: 3", "stop_timeout: 20s", "tap_record: true"]),
                         ("mission", ["workers: 2", "on_crash: restart", "restart_backoff: 2s", "tap_record: true"]),
                         ("io", ["workers: 1", "priority: { nice: 10 }"])]:
        edit(G, f"  {box}:\n    blocks:\n", f"  {box}:\n" + "".join(f"    {o}\n" for o in options) + "    blocks:\n")
    edit(G, "ekf: { algorithm: Ekf }", "ekf: { algorithm: Ekf, input_timeout: { gps: 2s } }")
    text = block(9, "taps:")
    with open(PROJECT / G, "a") as f:
        f.write(text[text.index("taps:"):])
    print("edited", G)


def s10a():  # 10.2 the driver that reads a recording, and its two parameter files
    write(10, "drivers/sense_bag/sense_bag.cpp")
    write(10, "config/play.yaml")
    write(10, "config/play_eval.yaml")


def listed(step, containing):
    """A code block inside a list item: fenced with the item's indentation, which its lines lose here."""
    for m in re.finditer(r"^([ ]+)```\w*\n(.*?)^\1```$", md(step), re.M | re.S):
        if containing in m.group(2):
            return "".join(l[len(m.group(1)):] if l.strip() else l for l in m.group(2).splitlines(True))
    sys.exit(f"step {step}: no listed code block has {containing!r}")


def lines_out(text, drop):
    """The text without the lines that have one of the strings."""
    return "".join(l for l in text.splitlines(True) if not any(d in l for d in drop))


def s10b():  # 10.3 the replay graph: the five changes to a copy of nav.graph.yaml
    t = (PROJECT / G).read_text()
    t = t.replace('ros_distro: "humble"\n', 'ros_distro: "humble"\nuse_sim_time: true\n')                    # 1
    a, b = t.index("  sense:\n"), t.index("  est:\n")                                                        # 2
    t = t[:a] + t[b:]
    t = lines_out(t, ["config://sensors/"])
    t = t.replace("    blocks:\n      ekf:", "    blocks:\n" + listed(10, "bag: { driver: sense_bag").rstrip("\n") + "\n      ekf:", 1)  # 3
    wires = listed(10, "config://play.yaml -> bag.params")                                                    # 4
    t = lines_out(t, ["imu.imu ->", "wheel.odom ->", "gps.fix ->", "lidar.cloud ->"])
    t = t.replace("edges:\n", "edges:\n" + wires, 1)
    t = lines_out(t, ["reset: {", "chaos: {", "reset.call ->", "-> chaos.params", "state://last_pose", "on_crash:", "restart_backoff:"])  # 5
    t = t.replace(", input_timeout: { gps: 2s }", "").replace("data://graph/graph.txt", "data://graph/replay.txt")
    t = t.replace("traj/live-{start}.mcap", "traj/replay-{start}.mcap")
    a = t.index("taps:\n")
    t = t[:a] + "taps:\n  - { output: ekf.status, record: true, publish: true }\n  - { trace: mission, record: true, checkpoint: 2s }\n"
    put("graphs/nav_replay.graph.yaml", t)


def s10c():  # 10.4 the evaluation: four changes to a copy of the replay graph
    t = (PROJECT / "graphs/nav_replay.graph.yaml").read_text()
    t = t.replace("use_sim_time: true\n", "use_sim_time: true\nmode: job\n")
    t = t.replace("data://graph/replay.txt", "data://graph/eval.txt").replace("config://play.yaml", "config://play_eval.yaml")
    t = t.replace("traj/replay-{start}.mcap", "traj/eval-{start}.mcap")
    put("graphs/nav_eval.graph.yaml", t)


def printed_in(step, containing, path):
    """The code the step prints is in the file it links: each line of the block, in that order."""
    text = (PROJECT / path).read_text()
    at = 0
    for line in block(step, containing).strip("\n").split("\n"):
        found = text.find(line.strip(), at)
        if found < 0:
            sys.exit(f"{path}: the step prints {line.strip()!r}, which the file does not have")
        at = found
    print("as printed:", path)


def s11a():  # 11.1 the ranges and the file, the hand-written types
    copy("params/drive_params.hpp", "config/drive.yaml", "types/motors.hpp")


def s11b():  # 11.2-11.4 the three bodies, the emergency stop's ROS input
    copy("samplers/wheel_encoder/wheel_encoder.cpp", "algorithms/SpeedPid/SpeedPid.cpp", "effectors/WheelMotors/WheelMotors.cpp")
    printed_in(11, "void wheel_encoder(", "samplers/wheel_encoder/wheel_encoder.cpp")
    printed_in(11, "void on_cmd(", "effectors/WheelMotors/WheelMotors.cpp")
    before(ROS, "#include <std_srvs/srv/trigger.hpp>", "#include <std_msgs/msg/bool.hpp>\n")
    with open(PROJECT / ROS, "a") as f:
        f.write(block(11, "FW_REGISTER_ROS_INPUT(estop_in,"))
    print("edited", ROS)
    same_as_example(ROS)
    # fw scaffold added std_msgs for WheelMotors, the tutorial says: nothing to add by hand
    same_as_example("CMakeLists.txt")
    depends = lambda root: sorted(l.strip() for l in (root / "package.xml").read_text().split("\n") if "<depend>" in l)
    if depends(PROJECT) != depends(EXAMPLE):  # the package's description, maintainer and license are the reader's
        sys.exit("package.xml: its <depend>s differ from fw/examples/ekf_nav's")
    print("same depends as the example: package.xml")


def s11c():  # 11.5 what the canvas does not write: the box's worker, the cores for the group's thread
    edit(G, "cores: 8\n", "cores: 10\n")
    edit(G, "  drive:\n", "  drive:\n    workers: 1\n")


def ekf_yaml():
    write(4, "config/ekf.yaml")


def same_ekf():
    same_as_example(EKF)


STAGES = {f.__name__: f for f in [same_ekf, s3a, s3b, s3c, s4a, s4b, s5, s6a, s6b, s6c, s7a, s7b, s7c, s8a, s8b, s8c, s8d, s8e, s9, s10a, s10b, s10c, s11a, s11b, s11c, ekf_yaml]}

if __name__ == "__main__":
    STAGES[sys.argv[1]]()
