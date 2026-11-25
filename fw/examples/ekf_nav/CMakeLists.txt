cmake_minimum_required(VERSION 3.16)
project(ekf_nav LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(ament_cmake REQUIRED)
find_package(fw REQUIRED)
find_package(sensor_msgs REQUIRED)
find_package(nav_msgs REQUIRED)
find_package(rosidl_default_generators REQUIRED)
find_package(geometry_msgs REQUIRED)
find_package(std_srvs REQUIRED)
find_package(std_msgs REQUIRED)

rosidl_generate_interfaces(${PROJECT_NAME}
  msg/EkfStatus.msg
  msg/GridSummary.msg)
rosidl_get_typesupport_target(own_msgs_target ${PROJECT_NAME} rosidl_typesupport_cpp)

# Builds every block under drivers/, algorithms/, effectors/, samplers/, types/, params/ and filesystem/plugins/ and writes the package's manifest.
# Blocks using ROS 2 message types: fw_add_blocks(LIBRARIES fw::ros ${sensor_msgs_TARGETS}) after
# find_package(sensor_msgs REQUIRED). _TARGETS brings the headers too; _LIBRARIES does not.
fw_add_blocks(LIBRARIES fw::ros ${own_msgs_target} ${sensor_msgs_TARGETS} ${nav_msgs_TARGETS} ${geometry_msgs_TARGETS} ${std_srvs_TARGETS} ${std_msgs_TARGETS})

ament_package()
