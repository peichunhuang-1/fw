"""The specs fw's tests write, read back and build: one corpus for check_fw_spec_show.py,
check_fw_spec_complete.py and the one package check_fw_spec_build.py builds. Each is a spec without its envelope ("fw_spec"); a project of fw new named proj holds them all, with FILES.
manifest_differences compares fw spec check's
derived.manifest with a built manifest.
"""

T = lambda i: {"id": i}  # noqa: E731

SPECS = [
    {
        "kind": "params",
        "name": "Gains",
        "fields": [
            {"name": "k", "type": "float64", "default": 3},
            {"name": "n", "type": "int32", "default": -4},
            {"name": "on", "type": "bool", "default": True},
            {"name": "s", "type": "string", "default": 'a "b"'},
            {"name": "req", "type": "float64"},
        ],
    },
    {
        "kind": "algorithm",
        "name": "Fn",
        "inputs": [{"name": "a", "type": T("fw/float64")}],
        "outputs": [{"name": "o", "type": T("sensor_msgs/msg/Imu")}],
    },
    {
        "kind": "algorithm",
        "name": "Todo",
        "inputs": [{"name": "a", "type": T("fw/float64")}, {"name": "b", "type": T("fw/int32")}],
        "resources": [{"name": "m", "type": T("fw/float64")}],
    },
    # A type of fw's own with a header and a library: fw/ros/tf.hpp, fw::tf
    {
        "kind": "algorithm",
        "name": "LooksUp",
        "inputs": [
            {"name": "a", "type": T("fw/float64"), "role": "trigger"},
            {"name": "tf", "type": T("fw/TfBuffer"), "role": "latest"},
        ],
        "outputs": [{"name": "o", "type": T("fw/float64")}],
    },
    {
        "kind": "algorithm",
        "name": "Tick",
        "inputs": [{"name": "p", "type": T("fw/int32"), "role": "latest"}],
        "resources": [{"name": "m", "type": T("fw/float64"), "access": "write"}],
        "period": {"period": 2000000000},
    },
    {
        "kind": "algorithm",
        "name": "Cls",
        "form": "class",
        "inputs": [
            {"name": "a", "type": T("fw/float64"), "role": "trigger"},
            {"name": "s1", "type": T("fw/float64"), "role": "sync"},
            {"name": "s2", "type": T("fw/float64"), "role": "sync"},
            {"name": "p", "type": T("fw/int32"), "role": "latest"},
        ],
        "resources": [{"name": "m", "type": T("fw/float64"), "access": "read"}],
        "outputs": [{"name": "o", "type": T("fw/float64")}],
        "period": {"period": 20000000},
    },
    {
        "kind": "algorithm",
        "name": "Two",
        "inputs": [
            {"name": "a", "type": T("fw/float64"), "role": "trigger"},
            {"name": "b", "type": T("geometry_msgs/msg/Twist"), "role": "trigger"},
        ],
        "outputs": [{"name": "o", "type": T("fw/string")}],
    },
    {
        "kind": "algorithm",
        "name": "Motors",
        "inputs": [
            {"name": "cmd", "type": T("fw/float64"), "watchdog": 50000000},
            {"name": "hw", "type": T("fw/int32"), "role": "latest"},
            {"name": "estop", "type": T("fw/bool")},
        ],
        "outputs": [{"name": "out", "type": T("fw/float64"), "device": True}, {"name": "log", "type": T("fw/string")}],
        "resources": [{"name": "m", "type": T("fw/float64"), "access": "read"}],
        "handlers": [{"kind": "emergency", "triggers": ["estop"]}],
    },
    {
        "kind": "device",
        "name": "Bus",
        "inputs": [
            {"name": "params", "type": T("fw/int32"), "role": "latest"},
            {"name": "cmd", "type": T("fw/float64")},
        ],
        "outputs": [{"name": "s", "type": T("sensor_msgs/msg/JointState")}],
        "period": {"period": 10000000},
    },
    {"kind": "device", "name": "Sink", "inputs": [{"name": "cmd", "type": T("fw/float64")}]},
    {
        "kind": "driver",
        "name": "Gen",
        "params": T("proj::Gains"),
        "outputs": [{"name": "o", "type": T("nav_msgs/msg/Odometry")}],
        "hints": {"loop_period": 50000000},
    },
    {
        "kind": "bt_action",
        "name": "Leaf",
        "inputs": [{"name": "a", "type": T("fw/float64")}, {"name": "i", "type": T("fw/int32"), "role": "inout"}],
        "outputs": [{"name": "o", "type": T("fw/float64")}],
        "resources": [{"name": "m", "type": T("fw/float64"), "access": "read"}],
    },
    {
        "kind": "bt_action",
        "name": "LeafC",
        "form": "class",
        "inputs": [{"name": "a", "type": T("fw/float64")}],
        "outputs": [{"name": "o", "type": T("fw/float64")}],
    },
    {
        "kind": "bt_stateful",
        "name": "Go",
        "inputs": [{"name": "a", "type": T("fw/float64")}, {"name": "i", "type": T("fw/int32"), "role": "inout"}],
        "outputs": [{"name": "o", "type": T("geometry_msgs/msg/Twist")}],
        "resources": [{"name": "m", "type": T("fw/float64"), "access": "write"}],
    },
    {
        "kind": "bt_condition",
        "name": "Ok",
        "inputs": [{"name": "a", "type": T("fw/float64")}],
        "resources": [{"name": "m", "type": T("fw/float64"), "access": "read"}],
    },
    {"kind": "bt_condition", "name": "OkC", "form": "class", "inputs": [{"name": "a", "type": T("fw/float64")}]},
    # The ports' options
    {
        "kind": "algorithm",
        "name": "Opts",
        "inputs": [
            {
                "name": "a",
                "type": T("fw/float64"),
                "role": "trigger",
                "queue": {"depth": 4, "policy": "drop_oldest"},
                "max_wait": 20000000,
            },
            {"name": "p", "type": T("fw/float64"), "role": "latest", "init": 0.5},
            {"name": "q", "type": T("fw/string"), "role": "latest", "init": 'a "b"\n'},
        ],
        "outputs": [{"name": "o", "type": T("fw/float64"), "stream": 8}],
        "resources": [{"name": "m", "type": T("fw/float64"), "access": "read", "nonblocking": True}],
    },
    {
        "kind": "algorithm",
        "name": "OptsC",
        "form": "class",
        "inputs": [
            {
                "name": "a",
                "type": T("fw/int32"),
                "role": "trigger",
                "queue": {"depth": 16, "policy": "drop_newest"},
                "max_wait": "unbounded",
            },
            {"name": "s1", "type": T("fw/float64"), "role": "sync", "queue": {"depth": 2, "policy": "drop_oldest"}},
            {"name": "s2", "type": T("fw/float64"), "role": "sync"},
            {"name": "p", "type": T("fw/int32"), "role": "latest", "init": {"cpp": "std::int32_t{3}"}},
        ],
        "outputs": [{"name": "o", "type": T("fw/int32"), "stream": 2}],
        "resources": [
            {"name": "db", "type": T("fw/File"), "access": "read_write"},
            {"name": "ro", "type": T("fw/File"), "access": "read"},
        ],
    },
    {
        "kind": "algorithm",
        "name": "OptsAct",
        "inputs": [
            {
                "name": "cmd",
                "type": T("fw/float64"),
                "queue": {"depth": 1, "policy": "drop_oldest"},
                "watchdog": 100000000,
            },
            {"name": "hw", "type": T("fw/int32"), "role": "latest", "init": 0},
        ],
        "outputs": [{"name": "out", "type": T("fw/float64"), "device": True, "stream": 4}],
    },
    {
        "kind": "device",
        "name": "OptsDev",
        "inputs": [{"name": "params", "type": T("fw/int32"), "role": "latest", "init": 7}],
        "outputs": [{"name": "s", "type": T("fw/float64"), "stream": 32}],
    },
    {"kind": "driver", "name": "OptsGen", "outputs": [{"name": "o", "type": T("fw/float64"), "stream": 200}]},
    {
        "kind": "bt_condition",
        "name": "OptsOk",
        "inputs": [{"name": "a", "type": T("fw/float64"), "init": 1.5}],
        "resources": [{"name": "m", "type": T("fw/float64"), "access": "read", "nonblocking": True}],
    },
    # Handlers as given: methods, uses (optional), emits, MAX_WAIT, catchup, SYNC_TIMEOUT, the
    # end of the data and the lifecycle; fw's own for a start source none takes; operator(); an input's optional
    {
        "kind": "algorithm",
        "name": "Hand",
        "inputs": [
            {"name": "a", "type": T("fw/float64"), "role": "trigger"},
            {"name": "b", "type": T("fw/int32"), "role": "trigger"},
            {"name": "s1", "type": T("fw/float64"), "role": "sync"},
            {"name": "s2", "type": T("fw/float64"), "role": "sync"},
            {"name": "p", "type": T("fw/int32"), "role": "latest"},
            {"name": "q", "type": T("fw/string"), "role": "latest"},
        ],
        "resources": [{"name": "m", "type": T("fw/float64"), "access": "write"}],
        "outputs": [{"name": "o", "type": T("fw/float64")}, {"name": "x", "type": T("geometry_msgs/msg/Twist")}],
        "handlers": [
            {
                "kind": "data",
                "triggers": ["a"],
                "method": "take",
                "uses": [{"port": "p", "optional": True}],
                "emits": ["o"],
                "max_wait": 5000000,
            },
            {"kind": "sync", "uses": [{"port": "q"}], "emits": ["x"], "max_wait": "unbounded"},
            {"kind": "sync_timeout", "method": "lonely", "timeout": 200000000, "emits": ["x"]},
            {"kind": "period", "period": 20000000, "catchup": True, "uses": [{"port": "m"}], "emits": ["o"]},
            {"kind": "eos", "emits": ["o", "x"]},
            {"kind": "configure", "uses": [{"port": "p", "optional": True}, {"port": "m"}]},
            {"kind": "activate"},
            {"kind": "deactivate", "method": "pause"},
            {"kind": "cleanup", "uses": [{"port": "m"}]},
        ],
    },
    # Several sync groups, each with its own match and timeout; one names no inputs and has the rest
    {
        "kind": "algorithm",
        "name": "Pairs",
        "inputs": [
            {"name": "left", "type": T("fw/float64"), "role": "sync", "queue": {"depth": 4, "policy": "drop_oldest"}},
            {"name": "right", "type": T("fw/float64"), "role": "sync"},
            {"name": "gain", "type": T("fw/float64"), "role": "latest"},
            {"name": "wheel", "type": T("fw/int32"), "role": "sync"},
            {"name": "imu", "type": T("fw/int32"), "role": "sync"},
        ],
        "outputs": [{"name": "o", "type": T("fw/float64")}],
        "handlers": [
            {
                "kind": "sync",
                "triggers": ["left", "right"],
                "uses": [{"port": "gain"}],
                "emits": ["o"],
                "sync_exact": True,
            },
            {"kind": "sync", "method": "odometry", "emits": ["o"], "sync_slop": 20000000, "max_wait": 50000000},
            {"kind": "sync_timeout", "triggers": ["wheel", "imu"], "timeout": 200000000, "emits": ["o"]},
            {"kind": "sync_timeout", "triggers": ["left", "right"], "timeout": 100000000, "method": "one_eye"},
        ],
        "options": {"sync_slop": 5000000},
    },
    # A sync group given, and fw's own handler for the inputs that are left
    {
        "kind": "algorithm",
        "name": "Rest",
        "inputs": [
            {"name": "a", "type": T("fw/float64"), "role": "sync"},
            {"name": "b", "type": T("fw/float64"), "role": "sync"},
            {"name": "c", "type": T("fw/float64"), "role": "sync"},
            {"name": "d", "type": T("fw/float64"), "role": "sync"},
        ],
        "outputs": [{"name": "o", "type": T("fw/float64")}],
        "handlers": [{"kind": "sync", "triggers": ["a", "c"]}],
        "options": {"sync_exact": True},
    },
    {
        "kind": "algorithm",
        "name": "Op",
        "form": "class",
        "inputs": [
            {"name": "a", "type": T("fw/float64")},
            {"name": "p", "type": T("fw/int32"), "role": "latest", "optional": True},
        ],
        "resources": [{"name": "m", "type": T("fw/float64"), "access": "read"}],
        "outputs": [{"name": "o", "type": T("fw/float64")}],
        "handlers": [{"kind": "activate"}, {"kind": "eos", "uses": [{"port": "p", "optional": True}], "emits": ["o"]}],
    },
    {
        "kind": "algorithm",
        "name": "OpTimer",
        "form": "class",
        "inputs": [{"name": "p", "type": T("fw/int32"), "role": "latest"}],
        "outputs": [{"name": "o", "type": T("fw/int32")}],
        "period": {"period": 10000000, "catchup": True},
    },
    {
        "kind": "algorithm",
        "name": "FnOpt",
        "inputs": [
            {"name": "a", "type": T("fw/float64"), "role": "trigger"},
            {"name": "p", "type": T("fw/int32"), "role": "latest", "optional": True},
        ],
        "outputs": [{"name": "o", "type": T("fw/float64")}],
    },
    {
        "kind": "algorithm",
        "name": "FnTimer",
        "inputs": [{"name": "p", "type": T("fw/int32"), "role": "latest"}],
        "period": {"period": 3000000000, "catchup": True},
    },
    {
        "kind": "algorithm",
        "name": "ActH",
        "inputs": [
            {"name": "cmd", "type": T("fw/float64"), "watchdog": 100000000},
            {"name": "hw", "type": T("fw/int32"), "role": "latest"},
            {"name": "estop", "type": T("fw/bool")},
        ],
        "outputs": [{"name": "out", "type": T("fw/float64"), "device": True}, {"name": "log", "type": T("fw/string")}],
        "handlers": [
            {
                "kind": "data",
                "triggers": ["cmd"],
                "method": "drive",
                "uses": [{"port": "hw"}],
                "emits": ["out", "log"],
                "max_wait": 1000000,
            },
            {"kind": "emergency", "triggers": ["estop"], "uses": [{"port": "hw"}]},
            {"kind": "safe_stop", "method": "stop_now", "uses": [{"port": "hw"}]},
            {"kind": "activate", "uses": [{"port": "hw", "optional": True}]},
        ],
    },
    {
        "kind": "algorithm",
        "name": "ActTimer",
        "inputs": [{"name": "cmd", "type": T("fw/float64")}, {"name": "hw", "type": T("fw/int32"), "role": "latest"}],
        "outputs": [{"name": "out", "type": T("fw/float64"), "device": True}, {"name": "log", "type": T("fw/string")}],
        "handlers": [
            {"kind": "data", "triggers": ["cmd"], "uses": [{"port": "hw"}], "emits": ["out"]},
            {"kind": "period", "period": 20000000, "catchup": True, "method": "report", "emits": ["log"]},
        ],
    },
    {
        "kind": "algorithm",
        "name": "ActPeriod",
        "inputs": [{"name": "cmd", "type": T("fw/float64")}],
        "outputs": [{"name": "out", "type": T("fw/float64"), "device": True}],
        "period": {"period": 10000000},
    },
    {
        "kind": "algorithm",
        "name": "ActOp",
        "form": "class",
        "inputs": [
            {"name": "cmd", "type": T("fw/float64")},
            {"name": "hw", "type": T("fw/int32"), "role": "latest", "optional": True},
        ],
        "outputs": [{"name": "out", "type": T("fw/float64"), "device": True}],
    },
    {
        "kind": "device",
        "name": "DevH",
        "inputs": [
            {"name": "params", "type": T("fw/int32"), "role": "latest"},
            {"name": "cmd", "type": T("fw/float64")},
        ],
        "outputs": [{"name": "s", "type": T("fw/float64")}],
        "period": {"period": 5000000},
        "handlers": [
            {"kind": "read", "uses": [{"port": "params", "optional": True}]},
            {"kind": "data", "triggers": ["cmd"], "method": "send", "uses": [{"port": "params"}]},
            {"kind": "activate", "method": "connect", "uses": [{"port": "params"}]},
            {"kind": "deactivate"},
        ],
    },
    {
        "kind": "bt_action",
        "name": "LeafH",
        "form": "class",
        "inputs": [
            {"name": "a", "type": T("fw/float64")},
            {"name": "b", "type": T("fw/int32")},
            {"name": "i", "type": T("fw/int32"), "role": "inout"},
        ],
        "outputs": [{"name": "o", "type": T("fw/float64")}],
        "handlers": [
            {
                "kind": "tick",
                "method": "step",
                "uses": [{"port": "b"}, {"port": "a", "optional": True}, {"port": "i"}],
                "emits": ["o"],
            },
            {"kind": "configure", "uses": [{"port": "a", "optional": True}]},
        ],
    },
    {
        "kind": "bt_stateful",
        "name": "GoH",
        "inputs": [{"name": "a", "type": T("fw/float64")}],
        "resources": [{"name": "m", "type": T("fw/float64"), "access": "write"}],
        "outputs": [{"name": "o", "type": T("geometry_msgs/msg/Twist")}],
        "handlers": [
            {"kind": "start", "uses": [{"port": "a"}, {"port": "m"}], "emits": ["o"]},
            {"kind": "running", "uses": [{"port": "a"}]},
            {"kind": "halted", "method": "stop", "uses": [{"port": "a"}]},
            {"kind": "cleanup", "uses": [{"port": "m"}]},
        ],
    },
    {"kind": "bt_condition", "name": "OkOpt", "inputs": [{"name": "a", "type": T("fw/float64"), "optional": True}]},
    # Calls, serves and options
    {
        "kind": "algorithm",
        "name": "Svc",
        "inputs": [{"name": "x", "type": T("fw/int32")}, {"name": "p", "type": T("fw/float64"), "role": "latest"}],
        "outputs": [{"name": "o", "type": T("fw/float64")}],
        "calls": [{"name": "flip", "srv": T("std_srvs/srv/SetBool"), "max_inflight": 4, "timeout": 2000000000}],
        "serves": [{"name": "reset", "srv": T("std_srvs/srv/Trigger")}],
        "handlers": [
            {"kind": "data", "triggers": ["x"], "uses": [{"port": "p"}, {"port": "flip"}], "emits": ["o"]},
            {
                "kind": "reply",
                "call": "flip",
                "method": "flipped",
                "uses": [{"port": "p", "optional": True}],
                "emits": ["o"],
                "max_wait": 3000000,
            },
            {"kind": "serve", "serve": "reset", "uses": [{"port": "flip"}], "max_wait": "unbounded"},
        ],
        "options": {"threads": 2, "restart_process": True, "max_wait": "unbounded"},
    },
    {
        "kind": "algorithm",
        "name": "SvcFill",
        "inputs": [{"name": "a", "type": T("fw/float64")}],
        "outputs": [{"name": "o", "type": T("fw/float64")}],
        "calls": [{"name": "ask", "srv": T("std_srvs/srv/Trigger")}],
        "handlers": [{"kind": "data", "triggers": ["a"], "uses": [{"port": "ask"}], "emits": ["o"]}],
    },
    {
        "kind": "algorithm",
        "name": "OptFn",
        "inputs": [
            {"name": "s1", "type": T("fw/float64"), "role": "sync"},
            {"name": "s2", "type": T("fw/float64"), "role": "sync"},
            {"name": "p", "type": T("fw/int32"), "role": "latest"},
        ],
        "outputs": [{"name": "o", "type": T("fw/float64")}],
        "options": {"threads": 3, "reentrant": True, "sync_exact": True},
    },
    {
        "kind": "algorithm",
        "name": "OptCls",
        "inputs": [
            {"name": "a", "type": T("fw/float64"), "role": "trigger"},
            {"name": "s1", "type": T("fw/float64"), "role": "sync"},
            {"name": "s2", "type": T("fw/float64"), "role": "sync"},
        ],
        "options": {"sync_slop": 50000000, "max_wait": 10000000},
    },
    {
        "kind": "bt_action",
        "name": "OptBt",
        "inputs": [{"name": "a", "type": T("fw/float64")}],
        "outputs": [{"name": "o", "type": T("fw/float64")}],
        "options": {"threads": 2},
    },
    # The ROS boundary and mcap drivers
    {
        "kind": "ros_input",
        "name": "RosIn",
        "outputs": [
            {"name": "scan", "type": T("sensor_msgs/msg/LaserScan"), "stream": 4},
            {"name": "flag", "type": T("fw/Bool")},
        ],
    },
    {
        "kind": "ros_output",
        "name": "RosOut",
        "inputs": [
            {"name": "pose", "type": T("geometry_msgs/msg/PoseStamped")},
            {"name": "odom", "type": T("nav_msgs/msg/Odometry"), "role": "trigger"},
        ],
    },
    {
        "kind": "tf_output",
        "name": "TfOut",
        "inputs": [{"name": "base", "type": T("geometry_msgs/msg/TransformStamped")}],
    },
    {"kind": "ros_service_in", "name": "SrvIn", "srv": T("std_srvs/srv/SetBool"), "on_error": "refused"},
    {"kind": "ros_service_in", "name": "SrvInBare", "srv": T("std_srvs/srv/Trigger")},
    {"kind": "ros_service_out", "name": "SrvOut", "srv": T("std_srvs/srv/Trigger")},
    {
        "kind": "mcap_driver",
        "name": "Bag",
        "outputs": [
            {"name": "imu", "type": T("sensor_msgs/msg/Imu"), "stream": 800},
            {"name": "fix", "type": T("sensor_msgs/msg/NavSatFix")},
        ],
    },
    # Filesystem plugins
    {
        "kind": "fs_plugin",
        "name": "Words",
        "prefix": "vocab",
        "outputs": [{"name": "words", "type": T("fw/string"), "guaranteed": True}],
        "handlers": [{"kind": "configure"}, {"kind": "file_changed", "method": "reload"}],
    },
    {
        "kind": "fs_plugin",
        "name": "Traj",
        "prefix": "traj",
        "one_instance": True,
        "params": T("proj::Gains"),
        "inputs": [
            {"name": "n", "type": T("fw/int32"), "queue": {"depth": 1, "policy": "drop_oldest"}, "coalesce": True},
            {"name": "pose", "type": T("geometry_msgs/msg/Pose"), "queue": {"depth": 64, "policy": "drop_newest"}},
        ],
        "handlers": [
            {"kind": "data", "triggers": ["n"], "method": "write_n", "max_wait": 5000000},
            {"kind": "eos"},
            {"kind": "configure"},
            {"kind": "cleanup"},
        ],
    },
    {
        "kind": "fs_plugin",
        "name": "SrvPlug",
        "prefix": "svc",
        "serves": [{"name": "save", "srv": T("std_srvs/srv/Trigger")}],
        "outputs": [{"name": "o", "type": T("fw/float64"), "stream": 4}],
    },
    {
        "kind": "fs_plugin",
        "name": "FillPlug",
        "prefix": "fill",
        "inputs": [{"name": "a", "type": T("fw/float64"), "queue": {"depth": 8, "policy": "drop_newest"}}],
    },
    # File validators
    {"kind": "file_validator", "name": "sqlite", "function": "sqlite_ok"},
    {"kind": "file_validator", "name": "site-db"},
    {
        "kind": "type",
        "name": "Pose2",
        "fields": [
            {"name": "x", "type": "float64", "init": 0.5},
            {"name": "id", "type": "int32"},
            {"name": "on", "type": "bool"},
            {"name": "tag", "type": "string"},
        ],
    },
    {
        "kind": "type",
        "name": "Wheels",
        "wire": T("sensor_msgs/msg/JointState"),
        "fields": [{"name": "left", "type": "float64"}],
    },
    {
        "kind": "hardware",
        "name": "Geom",
        "fields": [
            {"name": "r", "type": "float64", "unit": "m"},
            {"name": "n", "type": "int32", "unit": "1"},
            {"name": "ok", "type": "bool"},
        ],
    },
    # Fields (fw_spec 1.2): every number, lists of N and lists, C arrays as spelled, C++ only,
    # .msg and project types, a FW_PARAMS struct; list values
    {
        "kind": "type",
        "name": "Many",
        "fields": [
            {"name": "i8", "type": "int8", "init": -128},
            {"name": "u16", "type": "uint16", "init": 65535},
            {"name": "i64", "type": "int64", "init": -5},
            {"name": "u64", "type": "uint64", "init": 18446744073709551615},
            {"name": "f", "type": "float32", "init": 0.5},
            {"name": "v", "type": "float32[]"},
            {"name": "m", "type": "float64[3]", "init": [1, 2, 3]},
            {"name": "mm", "type": "int32[2][]"},
            {"name": "c", "type": {"id": "float64[9]", "cpp": "double[9]"}, "init": [1, 0, 0, 0, 1, 0, 0, 0, 1]},
            {"name": "c2", "type": {"id": "int32[3][2]", "cpp": "int[2][3]"}},
            {"name": "n", "type": {"id": "int32", "cpp": "std::int32_t"}, "init": 4},
            {"name": "l", "type": {"cpp": "long"}, "init": {"cpp": "3L"}},
            {"name": "g", "type": "geometry_msgs/msg/Point"},
            {"name": "pose", "type": "proj/Pose2"},
            {"name": "gains", "type": "proj::Gains"},
            {"name": "names", "type": "string[2]", "init": ["a", 'b "c"']},
            {"name": "flags", "type": "bool[]", "init": [True, False]},
        ],
    },
    {
        "kind": "params",
        "name": "Wide",
        "fields": [
            {"name": "i8", "type": "int8", "default": -3},
            {"name": "u32", "type": "uint32", "default": 4000000000},
            {"name": "f", "type": "float32", "default": 1.5},
            {"name": "ks", "type": "float64[]", "default": [1, 2]},
            {"name": "arr", "type": "int32[3]", "default": [1, 2, 3]},
            {"name": "grid", "type": "float64[2][]"},
            {"name": "tags", "type": "string[]", "default": ["x"]},
            {"name": "n", "type": {"id": "int32", "cpp": "std::int32_t"}, "default": 2},
        ],
    },
    {
        "kind": "hardware",
        "name": "Rig",
        "fields": [
            {"name": "offsets", "type": "float64[]", "unit": "m"},
            {"name": "ids", "type": "uint8", "unit": "1"},
            {"name": "label", "type": "string"},
        ],
    },
    # A parameter's options: RANGE, UNIT, DESC, KEY, GROUP with its options, another FW_PARAMS struct; a group's
    # fields are put together
    {
        "kind": "params",
        "name": "Tuned",
        "fields": [
            {
                "name": "speed",
                "type": "float64",
                "default": 1.5,
                "min": 0,
                "max": 5,
                "unit": "m/s",
                "desc": 'the "top" speed',
                "group": "motion",
            },
            {"name": "verbose", "type": "bool", "default": False, "key": "verbose_log", "group": "debug"},
            {"name": "gains", "type": "proj::Gains"},
            {"name": "ks", "type": "float64[]", "default": [0.5, 1], "min": -1, "max": 1, "group": "motion"},
        ],
        "groups": [{"name": "debug", "persist": "never", "apply_immediate": True}],
    },
    {
        "kind": "hardware",
        "name": "Rig2",
        "fields": [{"name": "r", "type": "float64", "unit": "m", "desc": "wheel radius", "key": "wheel_radius"}],
    },
    # A type's view, cow, tile and store; an enum: a COW map of checked tiles, with a view and a store, and the enum
    # as a member
    {"kind": "enum", "name": "Mode", "values": ["AUTO", "MANUAL", "OFF"]},
    {
        "kind": "type",
        "name": "Cell",
        "tile": "checked",
        "fields": [{"name": "hits", "type": "uint16[64]"}, {"name": "seen", "type": "bool"}],
    },
    {"kind": "type", "name": "Loose", "tile": "unchecked", "fields": [{"name": "names", "type": "string[]"}]},
    {
        "kind": "type",
        "name": "Map",
        "cow": True,
        "store": True,
        "view": {"msg": T("geometry_msgs/msg/Point"), "fn": "map_view"},
        "fields": [
            {"name": "res", "type": "float64", "init": 0.2},
            {"name": "mode", "type": "proj/Mode", "init": {"cpp": "Mode::AUTO"}},
            {"name": "fill", "type": "proj/Cell"},
            {"name": "tiles", "type": {"cpp": "fw::TiledMap<std::int64_t, Cell>"}},
        ],
    },
    {"kind": "type", "name": "Saved", "store": True, "fields": [{"name": "n", "type": "uint64"}]},
    # Messages of the project's own: constants, bounded types, another package's message, this package's
    {
        "kind": "msg",
        "name": "Status",
        "constants": [
            {"name": "MODE_AUTO", "type": "int32", "value": 0},
            {"name": "NAME", "type": "string", "value": "nav"},
            {"name": "GAIN", "type": "float64", "value": 0.5},
            {"name": "ON", "type": "bool", "value": True},
        ],
        "fields": [
            {"name": "x", "type": "float64"},
            {"name": "pose", "type": "geometry_msgs/Pose"},
            {"name": "counts", "type": "uint64[]"},
            {"name": "label", "type": "string<=16"},
            {"name": "few", "type": "int32[<=4]"},
            {"name": "three", "type": "float32[3]"},
        ],
    },
    {
        "kind": "msg",
        "name": "Wrapper",
        "fields": [
            {"name": "status", "type": "Status"},
            {"name": "history", "type": "Status[]"},
            {"name": "stamp", "type": "builtin_interfaces/Time"},
        ],
    },
    # Service structs of the project's own (fw_spec 1.3): nested Request and Response structs
    {
        "kind": "service",
        "name": "AddSrv",
        "request": [{"name": "a", "type": "int32"}, {"name": "b", "type": "float64", "init": 1.5}],
        "response": [{"name": "sum", "type": "float64"}, {"name": "pt", "type": "geometry_msgs/msg/Point"}],
    },
    {"kind": "service", "name": "PingSrv"},
    # A port's type as spelled: fw's spelling of its ID is not kept; a service struct of the project's own by its C++
    {
        "kind": "algorithm",
        "name": "Spelt",
        "inputs": [
            {"name": "a", "type": {"id": "fw/float64", "cpp": "double"}},
            {"name": "b", "type": {"id": "fw/int32", "cpp": "int"}, "role": "latest"},
        ],
        "outputs": [{"name": "o", "type": {"cpp": "proj::Pose2"}}],
        "calls": [{"name": "add", "srv": {"cpp": "proj::AddSrv"}}],
        "handlers": [{"kind": "data", "triggers": ["a"], "uses": [{"port": "add"}], "emits": ["o"]}],
    },
    # What the difference test found the spec could not say, or said without a warning: a
    # stateful leaf's OPTIONS; SAFE_STOP on an algorithm that writes no device (test_device's Lamp); a function nothing
    # starts, which fw writes with PERIOD(TODO_period) and check warns of
    {
        "kind": "bt_stateful",
        "name": "MoveOpt",
        "inputs": [{"name": "goal", "type": T("fw/int32")}],
        "outputs": [{"name": "cmd", "type": T("fw/int32")}],
        "options": {"threads": 4},
    },
    {
        "kind": "algorithm",
        "name": "Lamp",
        "form": "class",
        "inputs": [{"name": "v", "type": T("fw/int32")}, {"name": "limit", "type": T("fw/int32"), "role": "latest"}],
        "handlers": [{"kind": "safe_stop", "uses": [{"port": "limit", "optional": True}]}],
    },
    {"kind": "algorithm", "name": "Idle", "inputs": [{"name": "p", "type": T("fw/int32"), "role": "latest"}]},
]

# Extra files to seed before SPECS
FILES = {}


def manifest_differences(view, built, at=""):
    """Where fw spec check's derived.manifest (manifest_view) and a block's entry in a built manifest differ.
    Only what the view gives is compared: a key it leaves out, or a value it
    gives as {"cpp": ...}, only the build knows. Ports, calls and serves are matched by name, handlers by kind and
    name, a handler's uses by port; lists of names in any order."""
    if isinstance(view, dict) and set(view) == {"cpp"}:
        return []
    if (
        isinstance(view, list)
        and isinstance(built, list)
        and (view or built)
        and all(isinstance(i, dict) for i in view + built)
    ):

        def key(i):
            return f"{i['kind']} {i['name']}" if "triggers" in i else i.get("name", i.get("port"))

        mine, theirs = {key(i): i for i in view}, {key(i): i for i in built}
        out = (
            [
                f"{at}: {sorted(set(mine) - set(theirs))} only in the view, {sorted(set(theirs) - set(mine))} only in the manifest"
            ]
            if set(mine) != set(theirs)
            else []
        )
        return out + [d for n in mine if n in theirs for d in manifest_differences(mine[n], theirs[n], f"{at}/{n}")]
    if isinstance(view, list) and isinstance(built, list):
        return [] if sorted(map(str, view)) == sorted(map(str, built)) else [f"{at}: {view} / {built}"]
    if isinstance(view, dict) and isinstance(built, dict):
        return [
            d
            for k, x in view.items()
            for d in (
                manifest_differences(x, built[k], f"{at}/{k}") if k in built else [f"{at}/{k}: not in the manifest"]
            )
        ]
    return [] if view == built else [f"{at}: {view} / {built}"]
