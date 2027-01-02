cmake_minimum_required(VERSION 3.16)
project(demo LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(ament_cmake REQUIRED)
find_package(fw REQUIRED)
find_package(rosidl_default_generators REQUIRED)
find_package(std_msgs REQUIRED)
find_package(std_srvs REQUIRED)

rosidl_generate_interfaces(${PROJECT_NAME}
  msg/Sample.msg
  DEPENDENCIES std_msgs)
rosidl_get_typesupport_target(own_msgs_target ${PROJECT_NAME} rosidl_typesupport_cpp)

# Builds every block under drivers/, algorithms/, devices/, types/, params/ and filesystem/plugins/ and writes the package's manifest.
# Blocks using ROS 2 message types: fw_add_blocks(LIBRARIES fw::ros ${sensor_msgs_TARGETS}) after
# find_package(sensor_msgs REQUIRED). _TARGETS brings the headers too; _LIBRARIES does not.
fw_add_blocks(LIBRARIES ${own_msgs_target} fw::ros ${std_msgs_TARGETS} ${std_srvs_TARGETS})

# tests/: each block by itself (GoogleTest), then the graphs (check_graphs.py)
fw_add_test(test_algorithms tests/test_algorithms.cpp)
fw_add_test(test_hardware tests/test_hardware.cpp)
fw_add_test(test_files tests/test_files.cpp)
if(BUILD_TESTING)
  add_test(NAME graphs COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_graphs.py ${CMAKE_CURRENT_SOURCE_DIR})
  set_tests_properties(graphs PROPERTIES TIMEOUT 300)
endif()

ament_package()
