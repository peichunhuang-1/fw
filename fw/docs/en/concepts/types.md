[fw documentation](../README.md) › Concepts

# Data types

Every type that flows through ports needs a stable name, called its **type ID**. Graph files, recordings and the editor identify types by it. When choosing a type, consider in order:

1. When ROS already has a suitable message, use it directly: it needs no registration, can cross boxes, and can be recorded.
2. When data flows only within one box, write an ordinary struct and register it with `FW_REGISTER_TYPE`. Most internal types belong here.
3. When data must leave its box and no existing message fits, define your own `.msg`.
4. When a type cannot be serialized but a summary of it should be observable on ROS, give the type a `VIEW`.
5. When a native type is wanted inside the box and should become a message only across boxes, use a `TypeAdapter`.

The types of 2, 4 and 5 are all the same struct; they differ only in what happens when it leaves its box. In the editor that is one choice of three on the type's page ([The block editor](../reference/tools.md#a-type-outside-its-box)).

## In-process types

**`types/ekf_state.hpp`, `types/scan.hpp`** (excerpt)

```cpp
namespace ekf_nav {
struct EkfState {
    double x = 0, y = 0, yaw = 0, v = 0;
    double cov[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    std::uint64_t updates = 0;
};

struct Scan {  // a deskewed cloud in the map frame
    std::vector<float> xy;  // x0 y0 x1 y1 ...
    EkfState at;
};
}  // namespace ekf_nav

FW_REGISTER_TYPE(ekf_nav::EkfState, "ekf_nav/EkfState")
FW_REGISTER_TYPE(ekf_nav::Scan, "ekf_nav/Scan")
```

Like `FW_PARAMS`, `FW_REGISTER_TYPE` must be written at global scope. A type ID of the form `project/Name` is recommended; it must not contain `/msg/` or `/srv/`. Types used by several files go in a header under `types/`.

An in-process type has no serialized form, so it can neither cross boxes nor be tapped directly. `EkfState`, `Scan`, `Correction` and the other types of `ekf_nav` flow only within the `est` box; the pose sent to other boxes is output separately as a ROS message.

When a type name contains a comma (such as `std::map<std::string, int>`), the macro splits it at the comma; give it an alias with `using` first.

The basic types are registered by the framework and are also in-process types:

| C++ | Type ID |
|---|---|
| `bool` | `fw/bool` |
| `int`, `std::int32_t` | `fw/int32` |
| `std::int64_t` | `fw/int64` |
| `float` | `fw/float32` |
| `double` | `fw/float64` |
| `std::string` | `fw/string` |

## ROS messages

A ROS message type can be used directly as a port type without registration; its type ID has the form `sensor_msgs/msg/Imu`. The project adds the dependency to `package.xml`, and finds the package and links its targets in `CMakeLists.txt`:

```xml
<depend>sensor_msgs</depend>
```

```cmake
find_package(sensor_msgs REQUIRED)
fw_add_blocks(LIBRARIES fw::ros ${sensor_msgs_TARGETS})
```

Use `_TARGETS`, not `_LIBRARIES`; only the former carries the include paths.

The framework also provides types corresponding to common messages (`fw::Imu`, `fw::Pose`, `fw::Image` and others, with headers in `fw/ros/msgs/`). They are more convenient inside a box and are still the official messages across boxes. `fw::Image` contains a `cv::Mat`. The timestamps of these types are stored on the envelope and read with `Msg<T>::stamp()`. Type IDs are case-sensitive: `fw/int32` is `std::int32_t`, while `fw/Int32` is `fw::Int32`, which corresponds to `std_msgs/msg/Int32`; the two cannot be connected to each other.

## Custom messages

`ekf_nav` publishes a summary of the EKF's state, and no existing message fits, so it defines its own:

**`msg/EkfStatus.msg`**

```text
float64 x
float64 y
float64 yaw
float64 cov_trace
uint64 updates
uint64 gps_updates
uint64 corrections
```

The project is itself a ROS package, so the messages are generated within the same package:

**`CMakeLists.txt`**

```cmake
find_package(rosidl_default_generators REQUIRED)

rosidl_generate_interfaces(${PROJECT_NAME}
  msg/GridSummary.msg
  msg/EkfStatus.msg
  DEPENDENCIES std_msgs)
rosidl_get_typesupport_target(own_msgs_target ${PROJECT_NAME} rosidl_typesupport_cpp)

fw_add_blocks(LIBRARIES
  fw::ros
  ${own_msgs_target}
  ${std_msgs_TARGETS}
  ${sensor_msgs_TARGETS}
  ${geometry_msgs_TARGETS}
  ${nav_msgs_TARGETS}
  ${std_srvs_TARGETS})
```

`package.xml` needs `rosidl_default_generators`, `rosidl_default_runtime` and the `rosidl_interface_packages` group; see [`fw/tests/fixtures/ekf_nav/package.xml`](../../../tests/fixtures/ekf_nav/package.xml) for the full file. The message is then included with `#include <ekf_nav/msg/ekf_status.hpp>`, and its type ID is `ekf_nav/msg/EkfStatus`.

## VIEW

The occupancy grid `ekf_nav::Grid` is not suited to being serialized in full, but an overview of it should still appear in recordings. `VIEW` gives an in-process type a one-way conversion function that turns it into a message:

```cpp
void grid_summary(const Grid& g, ekf_nav::msg::GridSummary& out);   // tiles, cells_hit, version

FW_REGISTER_TYPE(ekf_nav::Grid, "ekf_nav/Grid", VIEW(ekf_nav::msg::GridSummary, &ekf_nav::grid_summary))
```

A type with a `VIEW` can be tapped (what is published or recorded is the converted message), but it still cannot cross boxes. The conversion runs only while a tap is on.

## TypeAdapter

A `TypeAdapter` lets a native type be passed directly within a box and be converted to a message automatically across boxes. Specialize `rclcpp::TypeAdapter` and name the corresponding message at registration:

```cpp
struct Celsius { double v = 0; };

template <>
struct rclcpp::TypeAdapter<Celsius, std_msgs::msg::Float64> {
    using is_specialized = std::true_type;
    using custom_type = Celsius;
    using ros_message_type = std_msgs::msg::Float64;
    static void convert_to_ros_message(const custom_type& s, ros_message_type& d) { d.data = s.v; }
    static void convert_to_custom(const ros_message_type& s, custom_type& d) { d.v = s.data; }
};
FW_REGISTER_TYPE(Celsius, "learn/Celsius", std_msgs::msg::Float64)
```

This is appropriate only when the type really is another representation of that message, as `fw::Image` is of `sensor_msgs/msg/Image`. Do not map unrelated data onto an existing message; otherwise `ros2 topic echo` and RViz interpret it as something else.

`fw scaffold` writes the specialization, with the two conversions left to fill in. Each conversion lists, as comments, the fields of both sides. The message's `header.stamp` is left alone, because fw writes the envelope's stamp into it:

```bash
fw scaffold learn/Celsius --kind adapter --to std_msgs/msg/Float64   # a type the project has: types/celsius_ros.hpp
fw scaffold Celsius --kind type --field v:double --to std_msgs/msg/Float64   # a new type, its adapter in the same header
```

For a type that already exists, when its `FW_REGISTER_TYPE` starts a line and ends on it (as `--kind type` writes it), the command changes its header: the `#include` of the new file goes on the line before, and the message becomes `FW_REGISTER_TYPE`'s third argument. A header written otherwise is left as it is, and the command prints the two lines to put there, after the struct and its namespace. It also adds the message's package to `CMakeLists.txt` and `package.xml` when they lack it. A type crosses as one message only, so a type that already has a `.msg` form is refused.
