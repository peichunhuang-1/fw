cmake_minimum_required(VERSION 3.16)
project(fw VERSION 0.4.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Installed as a package under /opt/fw: its own libraries next to it, ROS 2's where they were linked from
if(CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT)
  set(CMAKE_INSTALL_PREFIX /opt/fw CACHE PATH "fw install prefix" FORCE)
endif()
set(CMAKE_INSTALL_RPATH "$ORIGIN/../lib;$ORIGIN")
set(CMAKE_INSTALL_RPATH_USE_LINK_PATH TRUE)

# -DFW_SANITIZE=address,undefined or =thread: the whole build, the tests too, with GCC's or Clang's run-time checks
set(FW_SANITIZE "" CACHE STRING "Sanitizers to build with (address,undefined or thread)")
if(FW_SANITIZE)
  add_compile_options(-fsanitize=${FW_SANITIZE} -fno-omit-frame-pointer -fno-sanitize-recover=undefined)
  add_link_options(-fsanitize=${FW_SANITIZE})
  if(FW_SANITIZE STREQUAL "thread")
    add_compile_options(-include ${CMAKE_CURRENT_SOURCE_DIR}/tests/tsan_waits.hpp)
  endif()
endif()

# The core (descriptors, registry, scheduler) does not depend on ROS 2 and builds and tests anywhere.
# The ROS boundary (LifecycleNode, clock, pub/sub) is a separate target, built only when rclcpp is found.
find_package(Threads REQUIRED)

add_library(fw_core SHARED
  src/registry.cpp
  src/resolve.cpp
  src/handler_graph.cpp
  src/validate.cpp
  src/container.cpp
  src/container_schedule.cpp
  src/container_trees.cpp
  src/container_calls.cpp
  src/container_eos.cpp
  src/container_errors.cpp
  src/container_sync.cpp
  src/container_taps.cpp
  src/container_threads.cpp
  src/container_lifecycle.cpp
  src/container_groups.cpp
  src/container_build.cpp
  src/loader.cpp
  src/threads.cpp
  src/manifest.cpp
  src/priority.cpp
  src/params.cpp
  src/runtime_dir.cpp
  src/units.cpp
  src/sources.cpp
  src/file_watch.cpp
  src/tiled_map.cpp
  src/working_set.cpp
  src/data_file.cpp
  src/builtin_blocks.cpp
  src/literal.cpp
  src/sim_target.cpp

  src/tree_check.cpp
  src/bt_exec.cpp
  src/bt_msgs.cpp
  src/sha256.cpp
  src/recording.cpp
  src/run_exec.cpp
)
target_link_libraries(fw_core PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
target_compile_definitions(fw_core PRIVATE FW_VERSION="${PROJECT_VERSION}")  # recordings' fw_run
target_include_directories(fw_core PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)
# A warning fails fw's own build (docker/test.sh turns it on). Only inside this build tree: fw_core passes its warning
# flags on (PUBLIC), and a project that uses an installed fw must not stop on its own warnings because of fw.
option(FW_WARNINGS_AS_ERRORS "Fail the build of fw and its tests on a compiler warning" OFF)
set(FW_WARNING_FLAGS
  -Wall -Wextra
  # A derived class's function that hides a base's virtual overloads: fw's own code only, not a project on fw
  $<BUILD_INTERFACE:-Woverloaded-virtual>
  # __VA_OPT__ is C++20 syntax; GCC 11 and Clang both accept it in C++17 mode
  $<$<CXX_COMPILER_ID:Clang,AppleClang>:-Wno-c++20-extensions>
  $<BUILD_INTERFACE:$<$<BOOL:${FW_WARNINGS_AS_ERRORS}>:-Werror>>
)
target_compile_options(fw_core PUBLIC ${FW_WARNING_FLAGS})
add_library(fw::core ALIAS fw_core)
set_target_properties(fw_core PROPERTIES EXPORT_NAME core)
# The fake contexts of a project's tests (fw/testing.hpp): fw_add_test() links it, fw_add_blocks() refuses it
add_library(fw_testing SHARED src/testing.cpp)
target_link_libraries(fw_testing PUBLIC fw_core)
target_compile_definitions(fw_testing PRIVATE FW_TESTING)
add_library(fw::testing ALIAS fw_testing)
set_target_properties(fw_testing PROPERTIES EXPORT_NAME testing)

# The fw command line tool and fw_add_blocks()
# Graph files and the package index: yaml-cpp, kept out of fw_core (block libraries link fw_core)
find_package(yaml-cpp REQUIRED)
if(TARGET yaml-cpp::yaml-cpp)
  set(FW_YAML_TARGET yaml-cpp::yaml-cpp)
else()
  set(FW_YAML_TARGET yaml-cpp)
endif()
# fw graph edit and fw tree edit: libyaml's parser says where a value ends and not only where it starts, which an edit
# of a file's text needs (tools/fw/yaml_text.hpp)
find_path(FW_LIBYAML_INCLUDE_DIR yaml.h)
find_library(FW_LIBYAML_LIBRARY yaml)
if(NOT FW_LIBYAML_INCLUDE_DIR OR NOT FW_LIBYAML_LIBRARY)
  message(FATAL_ERROR "fw needs libyaml (fw graph edit): apt install libyaml-dev, or brew install libyaml")
endif()
# JSON that fw reads (src/json.hpp): nlohmann/json, header-only and included in .cpp files only, so nothing of it is in
# fw's headers, its ABI or the .deb's Depends. 3.10.5 is Ubuntu 22.04's (nlohmann-json3-dev); macOS: brew
find_package(nlohmann_json 3.10 QUIET)
if(NOT nlohmann_json_FOUND)
  message(FATAL_ERROR "fw needs nlohmann/json 3.10 or later (reading JSON): apt install nlohmann-json3-dev, or brew install nlohmann-json")
endif()
set(FW_JSON_TARGET nlohmann_json::nlohmann_json)

add_library(fw_graph SHARED src/graph_file.cpp src/subgraph_file.cpp src/robot_file.cpp src/robot_compare.cpp src/tree_file.cpp src/package_index.cpp src/package_deps.cpp src/launch_file.cpp src/param_file.cpp src/config_plugin.cpp src/robot_plugin.cpp src/yaml_edit.cpp src/pending.cpp src/agent.cpp src/stats_json.cpp)
target_link_libraries(fw_graph PUBLIC fw_core PRIVATE ${FW_YAML_TARGET} ${FW_JSON_TARGET})

# BT.CPP XML import / export: tinyxml2 (Humble's tinyxml2_vendor depends on libtinyxml2-dev; macOS:
# brew), only in the fw tool, so fw_graph, fw_container and block libraries do not need it
find_path(FW_TINYXML2_INCLUDE_DIR tinyxml2.h)
find_library(FW_TINYXML2_LIBRARY tinyxml2)
if(NOT FW_TINYXML2_INCLUDE_DIR OR NOT FW_TINYXML2_LIBRARY)
  message(FATAL_ERROR "fw needs tinyxml2 (fw bt import / export): apt install libtinyxml2-dev, or brew install tinyxml2")
endif()
add_library(fw_bt_xml STATIC src/bt_xml.cpp)
target_include_directories(fw_bt_xml PRIVATE ${FW_TINYXML2_INCLUDE_DIR})
target_link_libraries(fw_bt_xml PUBLIC fw_graph PRIVATE ${FW_YAML_TARGET} ${FW_JSON_TARGET} ${FW_TINYXML2_LIBRARY})
target_compile_options(fw_bt_xml PRIVATE ${FW_WARNING_FLAGS})

# Stage 1: standalone Doxygen XML + registration doc engine and host generator (zero circular dependency with fw CLI).
find_program(FW_DOXYGEN_EXECUTABLE doxygen)
if(NOT FW_DOXYGEN_EXECUTABLE)
  message(FATAL_ERROR "fw needs doxygen (type documentation and builtin_types.inc generation): apt install doxygen, or brew install doxygen")
endif()
add_library(fw_doc_engine STATIC src/doc_engine.cpp)
target_include_directories(fw_doc_engine PRIVATE ${FW_TINYXML2_INCLUDE_DIR})
target_link_libraries(fw_doc_engine PRIVATE ${FW_TINYXML2_LIBRARY} ${FW_JSON_TARGET})
target_compile_options(fw_doc_engine PRIVATE ${FW_WARNING_FLAGS})
target_compile_definitions(fw_doc_engine PRIVATE FW_DOXYGEN_EXECUTABLE="${FW_DOXYGEN_EXECUTABLE}")

add_executable(fw_docgen tools/fw_docgen.cpp)
target_link_libraries(fw_docgen PRIVATE fw_doc_engine)
target_compile_options(fw_docgen PRIVATE ${FW_WARNING_FLAGS})

file(GLOB FW_BUILTIN_MSG_HEADERS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/include/fw/ros/msgs/*.hpp")
set(FW_BUILTIN_DOC_HEADERS
  ${FW_BUILTIN_MSG_HEADERS}
  ${CMAKE_CURRENT_SOURCE_DIR}/include/fw/bt_msgs.hpp
  ${CMAKE_CURRENT_SOURCE_DIR}/include/fw/bt.hpp
  ${CMAKE_CURRENT_SOURCE_DIR}/include/fw/time.hpp
  ${CMAKE_CURRENT_SOURCE_DIR}/include/fw/file.hpp
  ${CMAKE_CURRENT_SOURCE_DIR}/include/fw/write_file.hpp
  ${CMAKE_CURRENT_SOURCE_DIR}/include/fw/ros/tf.hpp
)
set(FW_BUILTIN_TYPES_INC "${CMAKE_CURRENT_BINARY_DIR}/fw_generated/builtin_types.inc")
set(FW_GENERATED_API_DOCS_DIR "${CMAKE_CURRENT_BINARY_DIR}/fw_generated/api_docs")
add_custom_command(
  OUTPUT "${FW_GENERATED_API_DOCS_DIR}/docs_index.json"
  BYPRODUCTS "${FW_BUILTIN_TYPES_INC}"
  COMMAND fw_docgen --builtin
          --include-dir "${CMAKE_CURRENT_SOURCE_DIR}/include"
          --out-inc "${FW_BUILTIN_TYPES_INC}"
          --out-docs "${FW_GENERATED_API_DOCS_DIR}"
          --fw-version "${PROJECT_VERSION}"
  DEPENDS fw_docgen ${FW_BUILTIN_DOC_HEADERS}
  COMMENT "Generating builtin_types.inc and fw API documentation via Doxygen"
  VERBATIM
)
add_custom_target(fw_builtin_docs DEPENDS "${FW_GENERATED_API_DOCS_DIR}/docs_index.json")

# Recordings: fw rec and fw bt trace read mcap files; with ROS 2 through mcap_vendor, without it
# through the same upstream version in third_party/mcap (zstd and lz4 from the system)
find_package(mcap_vendor QUIET)
if(mcap_vendor_FOUND)
  set(FW_MCAP_TARGET mcap_vendor::mcap)
else()
  find_path(FW_ZSTD_INCLUDE_DIR zstd.h)
  find_library(FW_ZSTD_LIBRARY zstd)
  find_path(FW_LZ4_INCLUDE_DIR lz4frame.h)
  find_library(FW_LZ4_LIBRARY lz4)
  if(NOT FW_ZSTD_INCLUDE_DIR OR NOT FW_ZSTD_LIBRARY OR NOT FW_LZ4_INCLUDE_DIR OR NOT FW_LZ4_LIBRARY)
    message(FATAL_ERROR "fw needs zstd and lz4 (fw rec, fw bt trace): apt install libzstd-dev liblz4-dev, or brew install zstd lz4")
  endif()
  add_library(fw_mcap STATIC third_party/mcap/mcap.cpp)
  set_target_properties(fw_mcap PROPERTIES POSITION_INDEPENDENT_CODE ON)
  target_include_directories(fw_mcap SYSTEM PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/third_party/mcap/include
                             ${FW_ZSTD_INCLUDE_DIR} ${FW_LZ4_INCLUDE_DIR})
  target_link_libraries(fw_mcap PUBLIC ${FW_ZSTD_LIBRARY} ${FW_LZ4_LIBRARY})
  set(FW_MCAP_TARGET fw_mcap)
endif()
add_library(fw_rec STATIC src/rec.cpp)
set_target_properties(fw_rec PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_link_libraries(fw_rec PUBLIC fw_core PRIVATE ${FW_MCAP_TARGET})

# One file per command (tools/fw/<command>.cpp); cli.hpp has what they share
add_executable(fw
  tools/fw/main.cpp
  tools/fw/commands.cpp
  tools/fw/cli.cpp
  tools/fw/check.cpp
  tools/fw/launch.cpp
  tools/fw/manifest.cpp
  tools/fw/new.cpp
  tools/fw/scaffold.cpp
  tools/fw/scaffold_block.cpp
  tools/fw/block_text.cpp
  tools/fw/scaffold_build.cpp
  tools/fw/scaffold_struct.cpp
  tools/fw/scaffold_adapter.cpp
  tools/fw/spec.cpp
  tools/fw/spec_show.cpp
  tools/fw/spec_apply.cpp
  tools/fw/spec_apply_block.cpp
  tools/fw/spec_apply_struct.cpp
  tools/fw/cpp_scan.cpp
  tools/fw/spec_rename.cpp
  tools/fw/source_text.cpp
  tools/fw/registrations.cpp
  tools/fw/types.cpp
  tools/fw/bt.cpp
  tools/fw/data.cpp
  tools/fw/params.cpp
  tools/fw/params_edit.cpp
  tools/fw/docs.cpp
  tools/fw/doctor.cpp
  tools/fw/explain.cpp
  tools/fw/edit_operations.cpp
  tools/fw/graph.cpp
  tools/fw/graph_edit.cpp
  tools/fw/tree.cpp
  tools/fw/tree_edit.cpp
  tools/fw/yaml_text.cpp
  tools/fw/packages.cpp
  tools/fw/pack.cpp
  tools/fw/robots.cpp
  tools/fw/robots_sync.cpp
  tools/fw/running.cpp
  tools/fw/sim_world.cpp
)
add_executable(fw::fw ALIAS fw)
add_dependencies(fw fw_builtin_docs)
target_link_libraries(fw PRIVATE fw_graph fw_bt_xml fw_rec fw_doc_engine ${FW_YAML_TARGET} ${FW_JSON_TARGET}
  ${FW_LIBYAML_LIBRARY})
target_include_directories(fw PRIVATE ${FW_LIBYAML_INCLUDE_DIR})
target_compile_definitions(fw PRIVATE FW_VERSION="${PROJECT_VERSION}")
# The base image fw new names: the release of this fw on the registry. FW_IMAGE_TAG is the version's tag
# (docker/package.sh sets it for a pre-release, 0.2.0-rc.1); not a cached default, so a new version is not left behind
set(FW_IMAGE_REPO "ghcr.io/peichunhuang-1/fw-humble" CACHE STRING "Registry repository of fw's base image")
if(NOT FW_IMAGE_TAG)
  set(FW_IMAGE_TAG "${PROJECT_VERSION}")
endif()
target_compile_definitions(fw PRIVATE FW_BASE_IMAGE="${FW_IMAGE_REPO}:${FW_IMAGE_TAG}")
target_compile_definitions(fw PRIVATE FW_DOCS_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/docs")  # fw docs from a build tree
target_compile_definitions(fw PRIVATE FW_GENERATED_DOCS_DIR="${FW_GENERATED_API_DOCS_DIR}")   # generated API docs in build tree
# The files fw writes as they are (tools/templates/): each a C++ string, fw_generated/<name>.inc (a change reconfigures)
function(fw_embed file name)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${file})
  file(READ ${file} text)
  string(FIND "${text}" ")fwembed\"" clash)
  if(NOT clash EQUAL -1)
    message(FATAL_ERROR "${file} contains )fwembed\", which ends the string it is embedded as")
  endif()
  file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/fw_generated/${name}.inc.tmp "R\"fwembed(${text})fwembed\"\n")
  configure_file(${CMAKE_CURRENT_BINARY_DIR}/fw_generated/${name}.inc.tmp ${CMAKE_CURRENT_BINARY_DIR}/fw_generated/${name}.inc
                 COPYONLY)  # rewritten only when it changed, so fw is not rebuilt on every configure
endfunction()
# The Claude Code skill fw new and fw skill write
fw_embed(${CMAKE_CURRENT_SOURCE_DIR}/tools/templates/claude_skill.md fw_claude_skill)
# fw new's project (tools/templates/new/<file>.in: @NAME@, @VERSION@ and @ROBOTS@ are filled in where fw new says)
foreach(t package.xml CMakeLists.txt gitignore Dockerfile devcontainer.json example_count.cpp example_pulse.cpp
          example_print.cpp example.graph.yaml example_job.graph.yaml README.md)
  string(REPLACE "." "_" n "fw_new_${t}")
  fw_embed(${CMAKE_CURRENT_SOURCE_DIR}/tools/templates/new/${t}.in ${n})
endforeach()
target_include_directories(fw PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/fw_generated)
# fw_agent: the parameter files' only writer; started by whoever needs it
add_executable(fw_agent tools/fw_agent.cpp)
target_link_libraries(fw_agent PRIVATE fw_graph ${FW_JSON_TARGET})  # the parameter files through fw_graph
# The ROS distribution fw is built for: what fw check, fw new, fw_container and a box's sim hello say and compare
set(FW_ROS_DISTRO "$ENV{ROS_DISTRO}")
if(FW_ROS_DISTRO)
  target_compile_definitions(fw PRIVATE FW_ROS_DISTRO="${FW_ROS_DISTRO}")
endif()
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/FwBlocks.cmake)

add_executable(imu_pipeline examples/imu_pipeline.cpp examples/imu_blocks.cpp)
target_link_libraries(imu_pipeline PRIVATE fw_core)

# ROS boundary: built only when ROS 2 is available
find_package(rclcpp_lifecycle QUIET)
if(rclcpp_lifecycle_FOUND)
  if(NOT FW_ROS_DISTRO)
    message(FATAL_ERROR "fw: ROS 2 is found but ROS_DISTRO is not set, so the distribution this fw is built for is "
                        "unknown: source /opt/ros/<distro>/setup.bash in this shell, then configure again")
  endif()
  find_package(rclcpp REQUIRED)
  # WireCodec finds the header.stamp position through rosidl introspection
  find_package(rosidl_typesupport_introspection_cpp REQUIRED)
  find_package(builtin_interfaces REQUIRED)
  # tf_out publishes TFMessage
  find_package(tf2_msgs REQUIRED)
  find_package(geometry_msgs REQUIRED)
  find_package(std_msgs REQUIRED)
  find_package(nav_msgs REQUIRED)
  # Block health on /diagnostics
  find_package(diagnostic_msgs REQUIRED)
  # Tap recording: the mcap library of mcap_vendor, .msg definitions from the ament index
  find_package(mcap_vendor REQUIRED)
  find_package(ament_index_cpp REQUIRED)
  find_package(sensor_msgs REQUIRED)
  add_library(fw_ros SHARED src/ros/box_node.cpp src/ros/envelope.cpp src/ros/tap_recorder.cpp src/ros/mcap_player.cpp
                     src/ros/fs_writers.cpp src/ros/mcap_file.cpp src/ros/crc32.cpp src/ros/shm_ring.cpp
                     src/ros/sim_types.cpp src/ros/sim_world.cpp)
  target_include_directories(fw_ros PUBLIC ${rclcpp_INCLUDE_DIRS} ${rclcpp_lifecycle_INCLUDE_DIRS}
                             ${rosidl_typesupport_introspection_cpp_INCLUDE_DIRS} ${tf2_msgs_INCLUDE_DIRS}
                             ${geometry_msgs_INCLUDE_DIRS} ${diagnostic_msgs_INCLUDE_DIRS})
  fw_link_unique(fw_ros PUBLIC fw_core ${rclcpp_LIBRARIES} ${rclcpp_lifecycle_LIBRARIES}
                        ${tf2_msgs_LIBRARIES} ${geometry_msgs_LIBRARIES} ${diagnostic_msgs_LIBRARIES})
  fw_link_unique(fw_ros PRIVATE mcap_vendor::mcap ament_index_cpp::ament_index_cpp ${FW_JSON_TARGET} fw_graph)  # robot.yaml and robot:// through fw_graph, the world's JSON (sim_world.cpp)
  # the simulator protocol's message types (sim_types.cpp)
  target_include_directories(fw_ros PRIVATE ${sensor_msgs_INCLUDE_DIRS} ${nav_msgs_INCLUDE_DIRS})
  fw_link_unique(fw_ros PRIVATE ${sensor_msgs_LIBRARIES} ${nav_msgs_LIBRARIES})
  target_compile_definitions(fw_ros PRIVATE FW_VERSION="${PROJECT_VERSION}" FW_ROS_DISTRO="${FW_ROS_DISTRO}")  # hello (sim_world.cpp)
  # TF: fw::TfBuffer, tf_in and tf_buffer
  add_library(fw_tf SHARED src/ros/tf.cpp)
  target_link_libraries(fw_tf PUBLIC fw_ros)
  add_library(fw::ros ALIAS fw_ros)
  # fw check / fw launch see the built-in writers out:// and state://, which live with ROS 2
  target_link_libraries(fw PRIVATE fw_ros)
  target_compile_definitions(fw PRIVATE FW_WITH_ROS_WRITERS)
  add_library(fw::tf ALIAS fw_tf)
  set_target_properties(fw_ros PROPERTIES EXPORT_NAME ros)
  set_target_properties(fw_tf PROPERTIES EXPORT_NAME tf)
  # The manifest of the built-in blocks (package fw; sources stay absolute: they are not in a user package).
  # Installed in lib/ with fw's other libraries (fw_container links fw_tf), hence --install-dir lib.
  add_dependencies(fw_tf fw)
  add_custom_command(TARGET fw_tf POST_BUILD
    COMMAND $<TARGET_FILE:fw> manifest --package fw --install-dir lib --version ${PROJECT_VERSION}
            -o ${CMAKE_CURRENT_BINARY_DIR}/fw_manifest.json
            $<TARGET_FILE:fw_tf>
    BYPRODUCTS ${CMAKE_CURRENT_BINARY_DIR}/fw_manifest.json
    COMMENT "fw: manifest of the built-in blocks"
    VERBATIM)
  # fw_container: one box of a graph file; the built-in blocks (fw_tf) are linked in, others are loaded
  add_executable(fw_container tools/fw_container.cpp)
  target_link_libraries(fw_container PRIVATE fw_graph fw_tf)
  target_compile_definitions(fw_container PRIVATE FW_ROS_DISTRO="${FW_ROS_DISTRO}")
  add_executable(ros_box_demo examples/ros_box_demo.cpp examples/imu_blocks.cpp)
  target_link_libraries(ros_box_demo PRIVATE fw_ros)
  message(STATUS "fw: building the ROS 2 boundary (fw_ros)")

  # fw::Image and its TypeAdapter to sensor_msgs/Image: needs only OpenCV core (libopencv-core-dev on Ubuntu,
  # which does not ship OpenCVConfig.cmake; fall back to header + library lookup so we do not pull libopencv-dev)
  find_package(sensor_msgs REQUIRED)
  find_package(OpenCV QUIET COMPONENTS core)
  if(OpenCV_FOUND AND TARGET opencv_core)
    set(FW_OPENCV_CORE_TARGET opencv_core)
  else()
    find_path(FW_OPENCV_INCLUDE_DIR opencv2/core/mat.hpp PATH_SUFFIXES opencv4)
    find_library(FW_OPENCV_CORE_LIB opencv_core)
    if(FW_OPENCV_INCLUDE_DIR AND FW_OPENCV_CORE_LIB)
      if(NOT TARGET opencv_core)
        add_library(opencv_core UNKNOWN IMPORTED)
        set_target_properties(opencv_core PROPERTIES
          IMPORTED_LOCATION "${FW_OPENCV_CORE_LIB}"
          INTERFACE_INCLUDE_DIRECTORIES "${FW_OPENCV_INCLUDE_DIR}")
      endif()
      set(FW_OPENCV_CORE_TARGET opencv_core)
    endif()
  endif()
  if(FW_OPENCV_CORE_TARGET)
    add_library(fw_image SHARED src/ros/image.cpp)
    target_include_directories(fw_image PUBLIC ${sensor_msgs_INCLUDE_DIRS} ${rclcpp_INCLUDE_DIRS})
    fw_link_unique(fw_image PUBLIC fw_core ${FW_OPENCV_CORE_TARGET} ${sensor_msgs_LIBRARIES})
    add_library(fw::image ALIAS fw_image)
    set_target_properties(fw_image PROPERTIES EXPORT_NAME image)
    message(STATUS "fw: building fw::Image (fw_image)")
  endif()
endif()

# ---- Install: /opt/fw is an ament prefix; find_package(fw) gives fw::core, fw::ros, fw::tf, fw::image, fw::fw
# (the CLI) and fw_add_blocks() ----
include(CMakePackageConfigHelpers)
set(FW_INSTALL_TARGETS fw_core fw_testing fw_graph fw fw_agent)
foreach(t fw_ros fw_tf fw_image fw_container)
  if(TARGET ${t})
    list(APPEND FW_INSTALL_TARGETS ${t})
  endif()
endforeach()
set_target_properties(fw_graph PROPERTIES EXPORT_NAME graph)
install(TARGETS ${FW_INSTALL_TARGETS} EXPORT fwTargets
        LIBRARY DESTINATION lib RUNTIME DESTINATION bin INCLUDES DESTINATION include)
install(DIRECTORY include/fw DESTINATION include)
install(EXPORT fwTargets NAMESPACE fw:: DESTINATION share/fw/cmake)
install(FILES cmake/FwBlocks.cmake DESTINATION share/fw/cmake)
set(FW_HAS_ROS ${rclcpp_lifecycle_FOUND})
set(FW_HAS_IMAGE FALSE)
if(TARGET fw_image)
  set(FW_HAS_IMAGE TRUE)
endif()
configure_file(cmake/fwConfig.cmake.in ${CMAKE_CURRENT_BINARY_DIR}/fwConfig.cmake @ONLY)
write_basic_package_version_file(${CMAKE_CURRENT_BINARY_DIR}/fwConfigVersion.cmake COMPATIBILITY ExactVersion)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/fwConfig.cmake ${CMAKE_CURRENT_BINARY_DIR}/fwConfigVersion.cmake
        DESTINATION share/fw/cmake)
if(TARGET fw_tf)  # the built-in blocks: their manifest, found through the ament index like a user package's
  file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/fw_index/fw "")
  install(FILES ${CMAKE_CURRENT_BINARY_DIR}/fw_manifest.json DESTINATION share/fw)
  install(FILES ${CMAKE_CURRENT_BINARY_DIR}/fw_index/fw DESTINATION share/ament_index/resource_index/fw_blocks)
endif()
# The user documentation, matching this build (fw docs --path; the skill fw new writes reads it)
install(DIRECTORY docs/ DESTINATION share/fw/docs)
install(DIRECTORY ${FW_GENERATED_API_DOCS_DIR}/ DESTINATION share/fw/docs/api)
# The test world (a simulator protocol world without a simulator): projects' tests run their robots in it
install(PROGRAMS tools/fw_sim_mock.py DESTINATION bin RENAME fw_sim_mock)
install(PROGRAMS tools/project_ci.sh DESTINATION share/fw)  # a project's checks in CI
install(FILES docker/setup.bash DESTINATION .)
install(FILES docker/setup.bash DESTINATION . RENAME local_setup.bash)  # colcon looks for local_setup.* in each AMENT_PREFIX_PATH entry

include(CTest)
if(BUILD_TESTING)
  add_executable(bench_fusion bench/bench_fusion.cpp)  # not a ctest: run in a Release build
  target_link_libraries(bench_fusion PRIVATE fw_core)
  add_executable(bench_hot bench/bench_hot.cpp)  # not a ctest: run in a Release build
  target_link_libraries(bench_hot PRIVATE fw_core)
  add_executable(bench_tap bench/bench_tap.cpp)  # what a tap costs the box and fw_agent; not a ctest: run in a Release build
  target_link_libraries(bench_tap PRIVATE fw_graph)
  # The benchmark suite: bench/run_bench.py runs them; not ctests (their numbers are the
  # machine's). bench_calibrate checks the instruments of bench/bench_common.hpp on this machine first.
  add_executable(bench_calibrate bench/bench_calibrate.cpp)
  target_link_libraries(bench_calibrate PRIVATE Threads::Threads)
  add_executable(bench_group_rt bench/bench_group_rt.cpp)  # Suite 1A: control-loop groups and their priorities
  target_link_libraries(bench_group_rt PRIVATE fw_core)
  # Optional head-to-head comparison against ros2_control (built only when ros2_control packages are installed)
  find_package(controller_manager QUIET)
  find_package(realtime_tools QUIET)
  if(TARGET fw_ros AND controller_manager_FOUND AND realtime_tools_FOUND)
    find_package(hardware_interface REQUIRED)
    find_package(controller_interface REQUIRED)
    find_package(controller_manager_msgs REQUIRED)
    find_package(lifecycle_msgs REQUIRED)
    add_executable(bench_ros2_control bench/bench_ros2_control.cpp)
    target_include_directories(bench_ros2_control PRIVATE ${std_msgs_INCLUDE_DIRS} ${lifecycle_msgs_INCLUDE_DIRS}
                               ${controller_manager_msgs_INCLUDE_DIRS})
    fw_link_unique(bench_ros2_control PRIVATE controller_manager::controller_manager
                   hardware_interface::hardware_interface controller_interface::controller_interface
                   realtime_tools::realtime_tools ${std_msgs_LIBRARIES} ${lifecycle_msgs_LIBRARIES}
                   ${controller_manager_msgs_LIBRARIES} Threads::Threads)
  endif()
  add_executable(bench_intrabox bench/bench_intrabox.cpp)  # Suite 1B: connections inside one box
  target_link_libraries(bench_intrabox PRIVATE fw_core)
  if(TARGET fw_ros)
    target_include_directories(bench_intrabox PRIVATE ${std_msgs_INCLUDE_DIRS})
    fw_link_unique(bench_intrabox PRIVATE fw_ros ${std_msgs_LIBRARIES})
    target_compile_definitions(bench_intrabox PRIVATE FW_BENCH_ROS)
  endif()
  # Suite 2A: memory of large data inside one box; with fw::Image when fw_image is built
  # Suite 3A: a box's start, stage by stage; it loads block libraries of 1, 10 and 50 blocks made here
  foreach(n 1 10 50)
    set(fw_gen "#include \"fw/fw.hpp\"\n")
    foreach(i RANGE 1 ${n})
      string(APPEND fw_gen "void bg${n}_${i}(const int& x, int& y) { y = x + ${i}; }\n"
             "FW_REGISTER_ALGORITHM(bg${n}_${i}, INPUTS((\"x\", int, trigger)), OUTPUTS((\"y\", int)));\n")
    endforeach()
    file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/bench_gen/blocks_${n}.cpp.in "${fw_gen}")
    configure_file(${CMAKE_CURRENT_BINARY_DIR}/bench_gen/blocks_${n}.cpp.in
                   ${CMAKE_CURRENT_BINARY_DIR}/bench_gen/blocks_${n}.cpp COPYONLY)  # touched only when it changes
    add_library(fw_bench_blocks_${n} SHARED ${CMAKE_CURRENT_BINARY_DIR}/bench_gen/blocks_${n}.cpp)
    target_link_libraries(fw_bench_blocks_${n} PRIVATE fw_core)
  endforeach()
  add_executable(bench_cpu_preload bench/bench_cpu_preload.cpp)
  target_link_libraries(bench_cpu_preload PRIVATE fw_graph)
  add_dependencies(bench_cpu_preload fw_bench_blocks_1 fw_bench_blocks_10 fw_bench_blocks_50)
  # Suite 3B: fw's own sustained CPU; with fw_ros: the real TapRecorder and mcap writers with each compression
  add_executable(bench_cpu_sustained bench/bench_cpu_sustained.cpp)
  target_link_libraries(bench_cpu_sustained PRIVATE fw_graph)
  if(TARGET fw_ros)
    fw_link_unique(bench_cpu_sustained PRIVATE fw_ros ${FW_MCAP_TARGET})
    target_compile_definitions(bench_cpu_sustained PRIVATE FW_BENCH_ROS)
  endif()
  # Suite 4: CPU bursts and what they do to a 1 kHz control loop; with fw_ros: B2 records through the TapRecorder
  add_executable(bench_cpu_burst bench/bench_cpu_burst.cpp)
  target_link_libraries(bench_cpu_burst PRIVATE fw_graph)
  if(TARGET fw_ros)
    fw_link_unique(bench_cpu_burst PRIVATE fw_ros ${FW_MCAP_TARGET})
    target_compile_definitions(bench_cpu_burst PRIVATE FW_BENCH_ROS)
  endif()
  add_executable(bench_memory_soak bench/bench_memory_soak.cpp)  # Suite 2B: the long run and its leak regression
  target_link_libraries(bench_memory_soak PRIVATE fw_core)
  add_executable(bench_memory_audit bench/bench_memory_audit.cpp)
  target_link_libraries(bench_memory_audit PRIVATE fw_core)
  if(TARGET fw_image AND TARGET fw_ros)
    fw_link_unique(bench_memory_audit PRIVATE fw_ros fw_image)
    target_compile_definitions(bench_memory_audit PRIVATE FW_BENCH_IMAGE)
  endif()
  add_executable(test_register tests/test_register.cpp)
  target_link_libraries(test_register PRIVATE fw_core)
  add_test(NAME register COMMAND test_register)
  add_executable(test_class_register tests/test_class_register.cpp)
  target_link_libraries(test_class_register PRIVATE fw_core)
  add_test(NAME class_register COMMAND test_class_register)
  add_executable(test_bt_register tests/test_bt_register.cpp)
  target_link_libraries(test_bt_register PRIVATE fw_core)
  add_test(NAME bt_register COMMAND test_bt_register)
  add_executable(test_bt_tree tests/test_bt_tree.cpp)
  target_link_libraries(test_bt_tree PRIVATE fw_graph)
  add_test(NAME bt_tree COMMAND test_bt_tree)
  add_executable(test_bt_exec tests/test_bt_exec.cpp)
  target_link_libraries(test_bt_exec PRIVATE fw_graph)
  add_test(NAME bt_exec COMMAND test_bt_exec)
  add_executable(test_bt_xml tests/test_bt_xml.cpp)
  target_link_libraries(test_bt_xml PRIVATE fw_bt_xml ${FW_YAML_TARGET})
  add_test(NAME bt_xml COMMAND test_bt_xml)
  add_executable(test_behavior tests/test_behavior.cpp)
  target_link_libraries(test_behavior PRIVATE fw_graph fw_rec ${FW_MCAP_TARGET})
  add_test(NAME behavior COMMAND test_behavior)
  add_executable(test_rec tests/test_rec.cpp)
  target_link_libraries(test_rec PRIVATE fw_rec ${FW_MCAP_TARGET})
  add_test(NAME rec COMMAND test_rec)
  # The viewer's fixture: gen_viewer_fixture <msg dir> <out dir> rewrites it; the test checks that the
  # committed expected.json is still what fw bt trace says of the committed recording
  add_executable(gen_viewer_fixture tests/gen_viewer_fixture.cpp)
  target_link_libraries(gen_viewer_fixture PRIVATE fw_rec ${FW_MCAP_TARGET})
  add_test(NAME viewer_fixture COMMAND gen_viewer_fixture --check ${CMAKE_CURRENT_SOURCE_DIR}/fw_msgs/msg
                                       ${CMAKE_CURRENT_SOURCE_DIR}/viewer/test/fixtures)
  add_executable(test_container tests/test_container.cpp)
  target_link_libraries(test_container PRIVATE fw_core)
  add_test(NAME container COMMAND test_container)
  add_executable(test_lifecycle tests/test_lifecycle.cpp)
  target_link_libraries(test_lifecycle PRIVATE fw_core)
  add_test(NAME lifecycle COMMAND test_lifecycle)
  add_executable(test_boxes tests/test_boxes.cpp)
  target_link_libraries(test_boxes PRIVATE fw_core)
  add_test(NAME boxes COMMAND test_boxes)

  add_executable(test_threads tests/test_threads.cpp)
  target_link_libraries(test_threads PRIVATE fw_core)
  add_test(NAME threads COMMAND test_threads)

  add_executable(test_containers tests/test_containers.cpp)
  target_link_libraries(test_containers PRIVATE fw_core)
  add_test(NAME containers COMMAND test_containers)
  add_executable(test_memory tests/test_memory.cpp)
  target_link_libraries(test_memory PRIVATE fw_core)
  add_test(NAME memory COMMAND test_memory)

  add_executable(test_bench_common tests/test_bench_common.cpp)  # the benchmark suite's instruments (bench/bench_common.hpp)
  target_link_libraries(test_bench_common PRIVATE fw_core)
  add_test(NAME bench_common COMMAND test_bench_common)

  add_executable(test_taps tests/test_taps.cpp)
  target_link_libraries(test_taps PRIVATE fw_core)
  add_test(NAME taps COMMAND test_taps)

  add_executable(test_ros_io tests/test_ros_io.cpp)
  target_link_libraries(test_ros_io PRIVATE fw_core)
  add_test(NAME ros_io COMMAND test_ros_io)
  add_executable(test_calls tests/test_calls.cpp)
  target_link_libraries(test_calls PRIVATE fw_core)
  add_test(NAME calls COMMAND test_calls)
  add_library(test_plugin_blocks MODULE tests/plugin_blocks.cpp)
  target_link_libraries(test_plugin_blocks PRIVATE fw_core)
  add_executable(test_loader tests/test_loader.cpp)
  target_link_libraries(test_loader PRIVATE fw_core)
  # A library built against an older ABI: its anchor stays undefined (macOS links it only when told undefined is fine)
  add_library(test_old_abi_blocks MODULE tests/old_abi_blocks.cpp)
  target_link_libraries(test_old_abi_blocks PRIVATE fw_core)
  if(APPLE)
    target_link_options(test_old_abi_blocks PRIVATE -Wl,-undefined,dynamic_lookup)
  endif()
  target_compile_definitions(test_loader PRIVATE FW_TEST_PLUGIN="$<TARGET_FILE:test_plugin_blocks>"
                                                 FW_TEST_OLD_ABI_PLUGIN="$<TARGET_FILE:test_old_abi_blocks>"
                                                 FW_TEST_TESTING_PLUGIN="$<TARGET_FILE:test_testing_blocks>")
  add_dependencies(test_loader test_plugin_blocks test_old_abi_blocks test_testing_blocks)
  add_test(NAME loader COMMAND test_loader)
  # fw::testing: the fakes themselves, and a block library that links them all the same (the loader refuses it)
  add_library(test_testing_blocks MODULE tests/testing_blocks.cpp)
  target_link_libraries(test_testing_blocks PRIVATE fw_testing)
  target_compile_definitions(test_testing_blocks PRIVATE FW_TESTING)
  add_executable(test_testing tests/test_testing.cpp)
  target_link_libraries(test_testing PRIVATE fw_testing)
  target_compile_definitions(test_testing PRIVATE FW_TESTING)
  add_test(NAME testing COMMAND test_testing)
  add_executable(test_period tests/test_period.cpp)
  target_link_libraries(test_period PRIVATE fw_core)
  add_test(NAME period COMMAND test_period)
  add_executable(test_eos tests/test_eos.cpp)
  target_link_libraries(test_eos PRIVATE fw_core)
  add_test(NAME eos COMMAND test_eos)
  add_executable(test_eos_fuzz tests/test_eos_fuzz.cpp)  # random graphs
  target_link_libraries(test_eos_fuzz PRIVATE fw_graph)  # fw_graph: tree files
  add_test(NAME eos_fuzz COMMAND test_eos_fuzz)
  add_executable(test_group tests/test_group.cpp)
  target_link_libraries(test_group PRIVATE fw_core)
  add_test(NAME group COMMAND test_group)
  add_executable(test_group_rt tests/test_group_rt.cpp)
  target_link_libraries(test_group_rt PRIVATE fw_core)
  add_test(NAME group_rt COMMAND test_group_rt)
  add_executable(test_device tests/test_device.cpp)
  target_link_libraries(test_device PRIVATE fw_graph)  # fw_graph: config:// (its parameters)
  add_test(NAME device COMMAND test_device)
  add_executable(test_sim tests/test_sim.cpp)  # sim-protocol.md: the sim target and its bridges
  target_link_libraries(test_sim PRIVATE fw_graph)
  add_test(NAME sim COMMAND test_sim)
  add_executable(test_robot_compare tests/test_robot_compare.cpp)  # the graph's robot and the world's are one
  target_link_libraries(test_robot_compare PRIVATE fw_graph)
  add_test(NAME robot_compare COMMAND test_robot_compare)
  add_executable(test_health tests/test_health.cpp)
  target_link_libraries(test_health PRIVATE fw_core)
  add_test(NAME health COMMAND test_health)
  add_executable(test_priority tests/test_priority.cpp)
  target_link_libraries(test_priority PRIVATE fw_core)
  add_test(NAME priority COMMAND test_priority)
  # Without the permission (no rtprio limit, no CAP_SYS_NICE): configure must refuse, not fall back
  find_program(FW_PRLIMIT prlimit)
  find_program(FW_SETPRIV setpriv)
  if(FW_PRLIMIT AND FW_SETPRIV)
    add_test(NAME priority_denied
      COMMAND ${FW_PRLIMIT} --rtprio=0:0 ${FW_SETPRIV} --inh-caps=-sys_nice --bounding-set=-sys_nice
              $<TARGET_FILE:test_priority> denied)
  endif()
  add_executable(test_graph_file tests/test_graph_file.cpp)
  target_link_libraries(test_graph_file PRIVATE fw_graph)
  add_test(NAME graph_file COMMAND test_graph_file)
  add_executable(test_subgraph tests/test_subgraph.cpp)  # sub-graphs
  target_link_libraries(test_subgraph PRIVATE fw_graph)
  add_test(NAME subgraph COMMAND test_subgraph)
  add_executable(test_params tests/test_params.cpp)
  target_link_libraries(test_params PRIVATE fw_graph)
  add_test(NAME params COMMAND test_params)
  add_executable(test_sources tests/test_sources.cpp)
  target_link_libraries(test_sources PRIVATE fw_graph)
  add_test(NAME sources COMMAND test_sources)
  add_executable(test_reload tests/test_reload.cpp)
  target_link_libraries(test_reload PRIVATE fw_graph)
  add_test(NAME reload COMMAND test_reload)
  add_executable(test_text tests/test_text.cpp)
  target_link_libraries(test_text PRIVATE fw_graph)
  add_test(NAME text COMMAND test_text)
  add_executable(test_runtime_dir tests/test_runtime_dir.cpp)
  target_link_libraries(test_runtime_dir PRIVATE fw_graph)
  add_test(NAME runtime_dir COMMAND test_runtime_dir)
  add_executable(test_yaml_edit tests/test_yaml_edit.cpp)
  target_link_libraries(test_yaml_edit PRIVATE fw_graph)
  add_test(NAME yaml_edit COMMAND test_yaml_edit)
  add_executable(test_file_keys tests/test_file_keys.cpp)  # src/file_keys.hpp against tests/fixtures/*_keys.yaml
  target_link_libraries(test_file_keys PRIVATE fw_graph ${FW_YAML_TARGET})
  add_test(NAME file_keys COMMAND test_file_keys ${CMAKE_CURRENT_SOURCE_DIR})
  add_executable(test_damaged_files tests/test_damaged_files.cpp)
  target_link_libraries(test_damaged_files PRIVATE fw_graph fw_bt_xml fw_rec ${FW_MCAP_TARGET})
  add_test(NAME damaged_files COMMAND test_damaged_files ${CMAKE_CURRENT_SOURCE_DIR})
  add_executable(test_json tests/test_json.cpp)  # src/json.hpp: how fw reads JSON
  target_link_libraries(test_json PRIVATE ${FW_JSON_TARGET})
  target_compile_options(test_json PRIVATE ${FW_WARNING_FLAGS})
  add_test(NAME json COMMAND test_json)
  add_executable(test_pending tests/test_pending.cpp)
  target_link_libraries(test_pending PRIVATE fw_graph)
  add_test(NAME pending COMMAND test_pending)
  add_executable(test_agent tests/test_agent.cpp)
  target_link_libraries(test_agent PRIVATE fw_graph ${FW_YAML_TARGET} ${FW_JSON_TARGET})
  target_compile_definitions(test_agent PRIVATE FW_BIN_DIR="$<TARGET_FILE_DIR:fw>"
                             FW_AGENT_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/agent_messages.json")
  add_dependencies(test_agent fw fw_agent)
  add_test(NAME agent COMMAND test_agent)
  add_executable(test_plugin_writes tests/test_plugin_writes.cpp)
  target_link_libraries(test_plugin_writes PRIVATE fw_core)
  add_test(NAME plugin_writes COMMAND test_plugin_writes)
  add_executable(test_tiled_map tests/test_tiled_map.cpp)
  target_link_libraries(test_tiled_map PRIVATE fw_core)
  add_test(NAME tiled_map COMMAND test_tiled_map)
  add_executable(test_resources tests/test_resources.cpp)
  target_link_libraries(test_resources PRIVATE fw_core)
  add_test(NAME resources COMMAND test_resources)
  add_executable(test_sync tests/test_sync.cpp)
  target_link_libraries(test_sync PRIVATE fw_core)
  add_test(NAME sync COMMAND test_sync)
  add_executable(test_builtin tests/test_builtin.cpp)
  target_link_libraries(test_builtin PRIVATE fw_graph)
  add_test(NAME builtin COMMAND test_builtin)
  add_executable(test_files tests/test_files.cpp)
  target_link_libraries(test_files PRIVATE fw_core)
  add_test(NAME files COMMAND test_files)
  add_executable(test_working_set tests/test_working_set.cpp)
  target_link_libraries(test_working_set PRIVATE fw_graph)
  add_test(NAME working_set COMMAND test_working_set)
  add_executable(test_resource_taps tests/test_resource_taps.cpp)
  target_link_libraries(test_resource_taps PRIVATE fw_core)
  add_test(NAME resource_taps COMMAND test_resource_taps)

  add_executable(test_audit_core tests/test_audit_core.cpp)
  target_include_directories(test_audit_core PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
  target_link_libraries(test_audit_core PRIVATE fw_graph fw_doc_engine)
  target_compile_definitions(test_audit_core PRIVATE FW_BIN_DIR="${CMAKE_CURRENT_BINARY_DIR}")
  add_dependencies(test_audit_core fw_agent)
  add_test(NAME audit_core COMMAND test_audit_core)
  set_tests_properties(audit_core PROPERTIES TIMEOUT 120)

  add_test(NAME audit_verify
    COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_audit_verify.py $<TARGET_FILE:fw>
            ${CMAKE_CURRENT_BINARY_DIR}/audit_verify_scratch ${CMAKE_CURRENT_SOURCE_DIR} "${FW_ROS_DISTRO}")
  set_tests_properties(audit_verify PROPERTIES TIMEOUT 60)

  # Manifest and fw_add_blocks(): a sample user package and a library with another ABI
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  add_subdirectory(tests/sample_pkg)
  add_library(test_bad_abi_blocks MODULE tests/bad_abi_blocks.cpp)
  target_link_libraries(test_bad_abi_blocks PRIVATE fw_core)
  # Scratch folder of about half of the Python tests: a project may well be in a path like this one
  set(fw_odd_scratch "${CMAKE_CURRENT_BINARY_DIR}/my robots é 專案")
  add_test(NAME fw_check_json
    COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_fw_check_json.py $<TARGET_FILE:fw>
            ${CMAKE_CURRENT_BINARY_DIR}/fw_check_json_scratch)
  set_tests_properties(fw_check_json PROPERTIES TIMEOUT 120)
  add_test(NAME fw_explain
    COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_fw_explain.py $<TARGET_FILE:fw> ${CMAKE_CURRENT_SOURCE_DIR})
  set_tests_properties(fw_explain PROPERTIES TIMEOUT 60)
  add_test(NAME fw_new
    COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_fw_new.py $<TARGET_FILE:fw>
            "${fw_odd_scratch}/fw_new" ${PROJECT_VERSION})
  set_tests_properties(fw_new PROPERTIES TIMEOUT 60)
  add_test(NAME fw_robots
    COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_fw_robots.py $<TARGET_FILE:fw>
            "${fw_odd_scratch}/fw_robots")
  set_tests_properties(fw_robots PROPERTIES TIMEOUT 120)
  add_test(NAME fw_docs
    COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_fw_docs.py $<TARGET_FILE:fw>
            $<TARGET_FILE:fw_docgen> ${CMAKE_CURRENT_BINARY_DIR} "${fw_odd_scratch}/fw_docs"
            ${CMAKE_CURRENT_SOURCE_DIR})
  set_tests_properties(fw_docs PROPERTIES TIMEOUT 120)
  add_test(NAME fw_scaffold
    COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_fw_scaffold.py $<TARGET_FILE:fw>
            "${fw_odd_scratch}/fw_scaffold" ${CMAKE_CXX_COMPILER} ${CMAKE_CURRENT_SOURCE_DIR}/include)
  set_tests_properties(fw_scaffold PROPERTIES TIMEOUT 300)
  # fw spec and fw scaffold --spec: strict reading, the flags' rules at their paths, the same files
  add_test(NAME fw_spec
    COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_fw_spec.py $<TARGET_FILE:fw>
            ${CMAKE_CURRENT_BINARY_DIR}/fw_spec_scratch)
  set_tests_properties(fw_spec PROPERTIES TIMEOUT 300)
  # Every command and option fw reads is in its usage and in commands.md, zh and en;
  # fw_container's usage too, where it is built
  set(fw_container_usage "")
  if(TARGET fw_container)
    set(fw_container_usage $<TARGET_FILE:fw_container>)
  endif()
  add_test(NAME commands_doc
    COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_commands_doc.py $<TARGET_FILE:fw>
            ${CMAKE_CURRENT_SOURCE_DIR} ${fw_container_usage})
  set_tests_properties(commands_doc PROPERTIES TIMEOUT 60)
  # What fw says about a wrong argument or a missing project, for every command; bash's completion
  add_test(NAME cli_arguments
    COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_cli_arguments.py $<TARGET_FILE:fw>
            "${fw_odd_scratch}/cli_arguments")
  set_tests_properties(cli_arguments PROPERTIES TIMEOUT 120)
  # The spec reference page has every kind and key of fw spec schema, zh and en
  add_test(NAME stats_json
    COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_stats_json.py ${CMAKE_CURRENT_SOURCE_DIR})
  add_test(NAME spec_doc
    COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_spec_doc.py $<TARGET_FILE:fw> ${CMAKE_CURRENT_SOURCE_DIR})
  set_tests_properties(spec_doc PROPERTIES TIMEOUT 60)
  # The tutorial's listings are its answers' files, the commits examples/tutorial.yaml names; the example projects'
  # main is the last chapter's but for the files listed beyond it
  add_test(NAME tutorial
    COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_tutorial.py ${CMAKE_CURRENT_SOURCE_DIR})
  set_tests_properties(tutorial PROPERTIES TIMEOUT 120)
  # The simulator protocol's constants: sim_protocol.hpp, the mock world and sim-protocol.md, zh and en
  add_test(NAME sim_protocol
    COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_sim_protocol.py ${CMAKE_CURRENT_SOURCE_DIR})
  set_tests_properties(sim_protocol PROPERTIES TIMEOUT 60)
  # Bilingual docs parity (file pairs, heading hierarchy, code blocks, relative links) and stream framing constants
  add_test(NAME docs_parity
    COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_docs_parity.py ${CMAKE_CURRENT_SOURCE_DIR})
  set_tests_properties(docs_parity PROPERTIES TIMEOUT 60)
  # The tests that read docs/ and examples/tutorial.yaml (fw_new: the pages the skill names): all that CI runs for a
  # change to those (.github/ci_changes.sh, ctest -L docs). A new test that reads them gets the label too
  set_tests_properties(fw_new fw_docs commands_doc spec_doc tutorial sim_protocol docs_parity PROPERTIES LABELS docs)
  # The mock world's motors and encoders: no ROS
  add_test(NAME sim_mock_motor
    COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_sim_mock_motor.py ${CMAKE_CURRENT_SOURCE_DIR})
  set_tests_properties(sim_mock_motor PROPERTIES TIMEOUT 60)
  # Which ROS distribution the mock world says it runs on, and when it refuses to start: no ROS
  add_test(NAME sim_mock_distro
    COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_sim_mock_distro.py ${CMAKE_CURRENT_SOURCE_DIR})
  set_tests_properties(sim_mock_distro PROPERTIES TIMEOUT 60)
  add_test(NAME fw_bt
    COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_fw_bt.py $<TARGET_FILE:fw>
            ${CMAKE_CURRENT_BINARY_DIR}/fw_bt_scratch ${CMAKE_CXX_COMPILER} ${CMAKE_CURRENT_SOURCE_DIR}/include)
  set_tests_properties(fw_bt PROPERTIES TIMEOUT 300)
  # BehaviorTree.CPP 4 itself reads fw bt export's XML, and fw bt import reads BT.CPP's examples, when
  # it is installed (Linux: ros-humble-behaviortree-cpp, in docker/Dockerfile)
  find_package(behaviortree_cpp QUIET)
  if(behaviortree_cpp_FOUND)
    add_executable(bt_cpp_load tests/bt_cpp_load.cpp)
    target_link_libraries(bt_cpp_load PRIVATE behaviortree_cpp::behaviortree_cpp)
    add_test(NAME bt_cpp_interop
      COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_bt_cpp_interop.py $<TARGET_FILE:fw>
              $<TARGET_FILE:bt_cpp_load> ${CMAKE_CURRENT_BINARY_DIR} ${CMAKE_CURRENT_BINARY_DIR}/bt_cpp_interop_scratch
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/bt_cpp_examples)
    set_tests_properties(bt_cpp_interop PROPERTIES TIMEOUT 300)
  else()
    message(STATUS "behaviortree_cpp not found: the BT.CPP interop test (bt_cpp_interop) is skipped")
  endif()
  add_test(NAME manifest
    COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_manifest.py $<TARGET_FILE:fw>
            $<TARGET_FILE:fw_sample_fw_blocks> ${CMAKE_CURRENT_BINARY_DIR}/tests/sample_pkg/fw_manifest.json
            $<TARGET_FILE:test_bad_abi_blocks> ${CMAKE_CURRENT_BINARY_DIR} ${CMAKE_CURRENT_BINARY_DIR}/manifest_scratch)

  # Compile-fail tests: each case must fail to compile with the expected message.
  function(fw_compile_fail name expected)
    add_test(NAME compile_fail.${name}
      COMMAND ${CMAKE_CXX_COMPILER} -std=c++17 -fsyntax-only -Wno-c++20-extensions
              -I${CMAKE_CURRENT_SOURCE_DIR}/include -DCASE_${name}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/compile_fail.cpp)
    set_tests_properties(compile_fail.${name} PROPERTIES PASS_REGULAR_EXPRESSION "${expected}")
  endfunction()
  fw_compile_fail(two_triggers "a block with two or more independent trigger sources")
  fw_compile_fail(no_trigger "block has no trigger source")
  fw_compile_fail(wrong_type "parameter type differs from the type of the input port")
  fw_compile_fail(optional_on_trigger "only allowed on latest ports")
  fw_compile_fail(comma_in_input_type "invalid trigger policy.*using MyMap = std::map<K, V>")
  fw_compile_fail(comma_in_output_type "unknown port option.*using MyMap = std::map<K, V>")
  fw_compile_fail(misspelled_option "unknown port option")
  fw_compile_fail(misspelled_policy "invalid trigger policy")
  fw_compile_fail(on_sync_one_port "ON_SYNC aligns two or more ports")
  fw_compile_fail(sync_timeout_alone "SYNC_TIMEOUT needs ON_SYNC")
  fw_compile_fail(sync_timeout_not_optional "SYNC_TIMEOUT takes each sync port as fw::Optional")
  fw_compile_fail(slop_and_exact "SYNC_SLOP applies to approximate matching")
  fw_compile_fail(on_sync_slop_and_exact "pairs by SYNC_EXACT or by SYNC_SLOP")
  fw_compile_fail(on_sync_slop "SYNC_EXACT and SYNC_SLOP belong to ON_SYNC")
  fw_compile_fail(port_in_two_sync_groups "must be unique within a block")
  fw_compile_fail(sync_timeout_of_which_group "comes right after the ON_SYNC whose ports it is for")
  fw_compile_fail(unknown_clause "unknown clause")
  fw_compile_fail(unknown_block_option "unknown block option")
  fw_compile_fail(stream_on_input "option not valid on an input port")
  fw_compile_fail(uses_unknown "USES names a port that does not exist")
  fw_compile_fail(uses_trigger_port "USES may name only latest ports")
  fw_compile_fail(emits_unknown "EMITS names an output that does not exist")
  fw_compile_fail(latest_unused "a latest port in INPUTS is not used by any handler")
  fw_compile_fail(output_not_emitted "an output is not emitted by any handler")
  fw_compile_fail(multi_with_trigger_inputs "INPUTS holds only latest ports")
  fw_compile_fail(reentrant_multi "FW_REENTRANT is only allowed on blocks with a single data handler")
  fw_compile_fail(handler_param_type "parameter type differs from the type of the output port")
  fw_compile_fail(handler_other_class "a handler must be a member function of the registered class")
  fw_compile_fail(lifecycle_emits "lifecycle callbacks cannot EMITS")
  fw_compile_fail(class_without_call_op "a class block with a single handler implements operator")
  fw_compile_fail(unknown_handler_option "unknown handler option")
  fw_compile_fail(init_on_trigger "INIT applies to latest ports")
  fw_compile_fail(calls_unused "a CALLS port is not used by any handler")
  fw_compile_fail(serve_signature "count does not match|takes fw::Responder")
  fw_compile_fail(eos_uses_call "ON_EOS and lifecycle callbacks cannot USES call ports")
  fw_compile_fail(unknown_call_option "unknown call port option")
  fw_compile_fail(driver_params "PARAMS\\(T\\) needs a structure declared with FW_PARAMS")
  fw_compile_fail(params_range_on_string "RANGE applies to numbers")
  fw_compile_fail(params_field_type "a FW_PARAMS field is a number, bool, std::string")
  fw_compile_fail(plugin_hook_signature "a plugin's ON_CONFIGURE / ON_ACTIVATE / ON_DEACTIVATE / ON_CLEANUP is")
  fw_compile_fail(plugin_no_prefix "a filesystem plugin declares its PREFIX")
  fw_compile_fail(reserved_type_name "may not contain /msg/ or /srv/")
  fw_compile_fail(file_write "a fw::File resource is read or read_write")
  fw_compile_fail(shared_read_write "read_write is for fw::File")
  fw_compile_fail(file_param_type "a fw::File parameter is const fw::File& \\(read\\) or fw::File& \\(read_write\\)")
  fw_compile_fail(cow_member_missing "FW_COW_TYPE must list every member of the type, in declaration order")
  fw_compile_fail(cow_member_order "FW_COW_TYPE must list every member of the type, in declaration order")
  fw_compile_fail(cow_member_type "FW_COW_TYPE members may only be fw::TiledMap, COW types or trivially copyable types")
  fw_compile_fail(cow_member_pointer "FW_COW_TYPE members may only be fw::TiledMap, COW types or trivially copyable types without pointers")
  fw_compile_fail(tile_mutable_shared_ptr "FW_TILE_TYPE: member `preint` is not a tile type")
  fw_compile_fail(tile_undeclared "a tile must have value semantics")
  fw_compile_fail(tile_member_missing "FW_TILE_TYPE must list every member of the type, in declaration order")
  fw_compile_fail(tile_raw_pointer "a tile must have value semantics")
  # BT algorithms
  fw_compile_fail(bt_trigger_input "the inputs of a BT algorithm are latest or inout")
  fw_compile_fail(bt_on_clause "ON, ON_SYNC, SYNC_TIMEOUT, ON_PERIOD, PERIOD, ON_EOS, CALLS and SERVES are not for tree leaves")
  fw_compile_fail(bt_period "ON, ON_SYNC, SYNC_TIMEOUT, ON_PERIOD, PERIOD, ON_EOS, CALLS and SERVES are not for tree leaves")
  fw_compile_fail(bt_reentrant "the OPTIONS of a BT algorithm hold only THREADS")
  fw_compile_fail(bt_return_void "a BT algorithm's function returns fw::bt::Status")
  fw_compile_fail(bt_tick_return_void "ON_TICK / ON_START / ON_RUNNING return fw::bt::Status")
  fw_compile_fail(bt_halted_returns_status "ON_HALTED returns void")
  fw_compile_fail(bt_halted_uses "ON_HALTED is called whether its inputs have values or not")
  fw_compile_fail(bt_stateful_incomplete "declares ON_START, ON_RUNNING and ON_HALTED, all three")
  fw_compile_fail(bt_tick_and_start "declares ON_START, ON_RUNNING and ON_HALTED, all three, and no ON_TICK")
  fw_compile_fail(bt_class_no_handler "a BT class declares its handler")
  fw_compile_fail(bt_condition_output "a BT condition has no outputs")
  fw_compile_fail(bt_condition_write_resource "a BT condition does not write resources")
  fw_compile_fail(bt_condition_inout "a BT condition has no inout ports")
  fw_compile_fail(bt_condition_start "a BT condition has ON_TICK only")
  fw_compile_fail(bt_reserved_name "name, child and children are reserved words")
  fw_compile_fail(bt_inout_wrong_param "an inout port binds to an fw::InOut<T>& parameter")
  fw_compile_fail(bt_inout_on_latest "an inout port binds to an fw::InOut<T>& parameter")
  fw_compile_fail(bt_inout_not_copyable "an fw::InOut<T> port needs a copyable T")
  fw_compile_fail(bt_lifecycle_inout "lifecycle callbacks cannot USES inout ports")
  fw_compile_fail(bt_on_tick_in_algorithm "ON_TICK / ON_START / ON_RUNNING / ON_HALTED belong to BT algorithms")
  fw_compile_fail(inout_in_algorithm "inout ports \\(fw::InOut<T>\\) belong to BT algorithms")
  fw_compile_fail(bt_latest_unused "a latest port in INPUTS is not used by any handler")
  fw_compile_fail(enum_not_scoped "FW_ENUM takes an enum class")
  fw_compile_fail(actuator_emergency_without_safe_stop "ON_EMERGENCY and WATCHDOG stop an actuator: declare SAFE_STOP")
  fw_compile_fail(actuator_watchdog_without_safe_stop "ON_EMERGENCY and WATCHDOG stop an actuator: declare SAFE_STOP")
  fw_compile_fail(actuator_on_eos "an actuator ends with SAFE_STOP.eos., called in place of ON_EOS")
  fw_compile_fail(actuator_two_safe_stops "SAFE_STOP may appear at most once")
  fw_compile_fail(safe_stop_emits_unknown "EMITS names an output that does not exist")
  fw_compile_fail(emergency_emits "ON_EMERGENCY cannot EMITS")
  fw_compile_fail(emergency_returns_void "ON_EMERGENCY returns bool")
  fw_compile_fail(safe_stop_signature "SAFE_STOP takes fw::StopReason|parameter count does not match")
  fw_compile_fail(safe_stop_uses_not_optional "SAFE_STOP is called whether its inputs have values or not")
  fw_compile_fail(watchdog_latest "WATCHDOG watches a trigger port")
  fw_compile_fail(watchdog_unknown "WATCHDOG names a port that does not exist")
  fw_compile_fail(device_trigger_input "a device's INPUTS are latest")
  fw_compile_fail(device_no_handlers "a device reads .OUTPUTS and ON_READ., writes .ON., or both")
  fw_compile_fail(device_outputs_without_read "a device with OUTPUTS reads them in ON_READ")
  fw_compile_fail(device_safe_stop "SAFE_STOP, WATCHDOG and ON_EMERGENCY belong to the actuator that writes it")
  fw_compile_fail(device_read_no_context "ON_READ takes fw::ReadContext& first")
  fw_compile_fail(device_on_emits "a device's ON handlers write the hardware and take no EMITS")
  fw_compile_fail(device_period_without_read "PERIOD is how often a device reads; it needs ON_READ")
  fw_compile_fail(device_resources "a device takes INPUTS .latest: its parameters.")
  fw_compile_fail(on_read_in_algorithm "ON_READ belongs to devices")
  fw_compile_fail(hardware_default "a FW_HARDWARE field has no DEFAULT")
  fw_compile_fail(hardware_no_unit "a number field of FW_HARDWARE names its unit")
  fw_compile_fail(hardware_group "FW_HARDWARE takes FIELDs only")
  fw_compile_fail(hardware_unit_on_bool "UNIT applies to numbers")

  # .msg types: built only with ROS 2
  if(rclcpp_lifecycle_FOUND)
    find_package(std_msgs REQUIRED)
    find_package(std_srvs REQUIRED)
    find_package(tf2_msgs REQUIRED)
    set(FW_TEST_MSG_INCLUDES ${sensor_msgs_INCLUDE_DIRS} ${std_msgs_INCLUDE_DIRS} ${geometry_msgs_INCLUDE_DIRS} ${nav_msgs_INCLUDE_DIRS} ${std_srvs_INCLUDE_DIRS}
        ${tf2_msgs_INCLUDE_DIRS} ${rclcpp_INCLUDE_DIRS})
    set(FW_TEST_MSG_LIBS ${sensor_msgs_LIBRARIES} ${std_msgs_LIBRARIES} ${geometry_msgs_LIBRARIES} ${nav_msgs_LIBRARIES} ${std_srvs_LIBRARIES} ${tf2_msgs_LIBRARIES})
    add_executable(test_ros_types tests/test_ros_types.cpp)
    target_include_directories(test_ros_types PRIVATE ${FW_TEST_MSG_INCLUDES})
    # Blocks with .msg ports carry a WireCodec, which needs rmw: link the ROS boundary
    fw_link_unique(test_ros_types PRIVATE fw_ros ${FW_TEST_MSG_LIBS})
    if(TARGET fw_image)
      target_link_libraries(test_ros_types PRIVATE fw_image)
      target_compile_definitions(test_ros_types PRIVATE FW_TEST_IMAGE)
    endif()
    add_test(NAME ros_types COMMAND test_ros_types)

    # Suite 3C: what a message costs to and from CDR, per type, next to the RMW's own serialization; not a ctest
    add_executable(bench_codec bench/bench_codec.cpp)
    target_include_directories(bench_codec PRIVATE ${FW_TEST_MSG_INCLUDES})
    fw_link_unique(bench_codec PRIVATE fw_ros ${FW_TEST_MSG_LIBS})

    # The shared memory link between boxes
    add_executable(test_shm_ring tests/test_shm_ring.cpp)
    target_link_libraries(test_shm_ring PRIVATE fw_ros)
    add_test(NAME shm_ring COMMAND test_shm_ring)
    set_tests_properties(shm_ring PROPERTIES TIMEOUT 60)
    add_test(NAME shm_ring_full COMMAND test_shm_ring --full)
    set_tests_properties(shm_ring_full PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE)

    # Cross-box connections over DDS: needs fw_msgs built and sourced (fw/docker/test.sh does both)
    find_package(fw_msgs QUIET)
    find_package(geometry_msgs QUIET)
    if(fw_msgs_FOUND AND geometry_msgs_FOUND)
      # The cross-box benchmark: boxes in processes of their own, shm vs ros vs plain rclcpp; not a ctest
      add_executable(bench_crossbox bench/bench_crossbox.cpp)
      target_include_directories(bench_crossbox PRIVATE ${sensor_msgs_INCLUDE_DIRS})
      fw_link_unique(bench_crossbox PRIVATE fw_ros ${sensor_msgs_LIBRARIES})
      add_executable(test_ros_boxes tests/test_ros_boxes.cpp)
      target_include_directories(test_ros_boxes PRIVATE ${FW_TEST_MSG_INCLUDES} ${fw_msgs_INCLUDE_DIRS}
                                 ${geometry_msgs_INCLUDE_DIRS})
      fw_link_unique(test_ros_boxes PRIVATE fw_ros ${FW_TEST_MSG_LIBS} ${fw_msgs_LIBRARIES}
                            ${geometry_msgs_LIBRARIES})
      if(TARGET fw_image)
        target_link_libraries(test_ros_boxes PRIVATE fw_image)
        target_compile_definitions(test_ros_boxes PRIVATE FW_TEST_IMAGE)
      endif()
      add_test(NAME ros_boxes COMMAND test_ros_boxes)
      set_tests_properties(ros_boxes PROPERTIES TIMEOUT 180)
      # The same cases over the shared memory link
      add_test(NAME ros_boxes_shm COMMAND test_ros_boxes)
      set_tests_properties(ros_boxes_shm PROPERTIES TIMEOUT 180 ENVIRONMENT "FW_TEST_PROFILE=prod")
      add_executable(test_ros_eos_fuzz tests/test_ros_eos_fuzz.cpp)  # random graphs over several boxes
      target_include_directories(test_ros_eos_fuzz PRIVATE ${FW_TEST_MSG_INCLUDES})
      fw_link_unique(test_ros_eos_fuzz PRIVATE fw_ros ${FW_TEST_MSG_LIBS})
      add_test(NAME ros_eos_fuzz COMMAND test_ros_eos_fuzz)
      set_tests_properties(ros_eos_fuzz PROPERTIES TIMEOUT 300)
      add_test(NAME ros_eos_fuzz_shm COMMAND test_ros_eos_fuzz)
      set_tests_properties(ros_eos_fuzz_shm PROPERTIES TIMEOUT 300 ENVIRONMENT "FW_TEST_PROFILE=prod")
    else()
      message(STATUS "fw: fw_msgs not found, skipping test_ros_boxes (build and source fw/fw_msgs)")
    endif()

    # ROS boundary blocks against external nodes: also needs the test-only fw_test_msgs
    find_package(fw_test_msgs QUIET)
    if(fw_msgs_FOUND AND geometry_msgs_FOUND AND fw_test_msgs_FOUND)
      add_executable(test_ros_boundary tests/test_ros_boundary.cpp)
      target_include_directories(test_ros_boundary PRIVATE ${FW_TEST_MSG_INCLUDES} ${geometry_msgs_INCLUDE_DIRS}
                                 ${fw_test_msgs_INCLUDE_DIRS} ${diagnostic_msgs_INCLUDE_DIRS})
      fw_link_unique(test_ros_boundary PRIVATE fw_ros ${FW_TEST_MSG_LIBS} ${geometry_msgs_LIBRARIES}
                            ${fw_test_msgs_LIBRARIES})
      if(TARGET fw_image)
        target_link_libraries(test_ros_boundary PRIVATE fw_image)
        target_compile_definitions(test_ros_boundary PRIVATE FW_TEST_IMAGE)
      endif()
      add_test(NAME ros_boundary COMMAND test_ros_boundary)
      set_tests_properties(ros_boundary PROPERTIES TIMEOUT 180)

      # The messages as fw writes them against each RMW there is
      add_executable(test_ros_cdr tests/test_ros_cdr.cpp)
      target_include_directories(test_ros_cdr PRIVATE ${FW_TEST_MSG_INCLUDES})
      fw_link_unique(test_ros_cdr PRIVATE fw_ros ament_index_cpp::ament_index_cpp ${FW_TEST_MSG_LIBS}
                            ${fw_test_msgs_LIBRARIES})
      foreach(rmw cyclonedds fastrtps)
        find_package(rmw_${rmw}_cpp QUIET)
        if(rmw_${rmw}_cpp_FOUND)
          add_test(NAME ros_cdr_${rmw} COMMAND test_ros_cdr)
          set_tests_properties(ros_cdr_${rmw} PROPERTIES TIMEOUT 60 ENVIRONMENT "RMW_IMPLEMENTATION=rmw_${rmw}_cpp")
        endif()
      endforeach()

      add_executable(test_ros_tf tests/test_ros_tf.cpp)
      target_include_directories(test_ros_tf PRIVATE ${FW_TEST_MSG_INCLUDES})
      fw_link_unique(test_ros_tf PRIVATE fw_tf ${FW_TEST_MSG_LIBS})
      add_test(NAME ros_tf COMMAND test_ros_tf)
      set_tests_properties(ros_tf PROPERTIES TIMEOUT 180)

      add_executable(test_ros_tap tests/test_ros_tap.cpp)
      target_include_directories(test_ros_tap PRIVATE ${FW_TEST_MSG_INCLUDES} ${geometry_msgs_INCLUDE_DIRS})
      fw_link_unique(test_ros_tap PRIVATE fw_ros ${FW_TEST_MSG_LIBS} ${geometry_msgs_LIBRARIES} mcap_vendor::mcap)
      add_test(NAME ros_tap COMMAND test_ros_tap)
      set_tests_properties(ros_tap PROPERTIES TIMEOUT 180)

      add_executable(test_mcap_file tests/test_mcap_file.cpp)
      fw_link_unique(test_mcap_file PRIVATE fw_ros mcap_vendor::mcap)
      add_test(NAME mcap_file COMMAND test_mcap_file)
      set_tests_properties(mcap_file PROPERTIES TIMEOUT 120)

      add_executable(test_ros_writers tests/test_ros_writers.cpp)
      target_include_directories(test_ros_writers PRIVATE ${geometry_msgs_INCLUDE_DIRS})
      fw_link_unique(test_ros_writers PRIVATE fw_ros ${geometry_msgs_LIBRARIES} mcap_vendor::mcap)
      add_test(NAME ros_writers COMMAND test_ros_writers)
      set_tests_properties(ros_writers PROPERTIES TIMEOUT 120)

      add_executable(test_audit_ros tests/test_audit_ros.cpp)
      target_include_directories(test_audit_ros PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${FW_TEST_MSG_INCLUDES}
                                 ${geometry_msgs_INCLUDE_DIRS})
      fw_link_unique(test_audit_ros PRIVATE fw_ros fw_graph ${FW_TEST_MSG_LIBS} ${geometry_msgs_LIBRARIES}
                            mcap_vendor::mcap)
      add_test(NAME audit_ros COMMAND test_audit_ros)
      set_tests_properties(audit_ros PROPERTIES TIMEOUT 180)

      add_executable(test_ros_mcap tests/test_ros_mcap.cpp)
      target_include_directories(test_ros_mcap PRIVATE ${FW_TEST_MSG_INCLUDES} ${geometry_msgs_INCLUDE_DIRS})
      fw_link_unique(test_ros_mcap PRIVATE fw_ros fw_graph fw_rec ${FW_TEST_MSG_LIBS} ${geometry_msgs_LIBRARIES} mcap_vendor::mcap)
      add_test(NAME ros_mcap COMMAND test_ros_mcap)
      set_tests_properties(ros_mcap PROPERTIES TIMEOUT 180)

      add_executable(test_ros_services tests/test_ros_services.cpp)
      target_include_directories(test_ros_services PRIVATE ${FW_TEST_MSG_INCLUDES})
      fw_link_unique(test_ros_services PRIVATE fw_ros ${FW_TEST_MSG_LIBS})
      add_test(NAME ros_services COMMAND test_ros_services)
      set_tests_properties(ros_services PROPERTIES TIMEOUT 180)

      # Manifest of ROS boundary blocks and the built-in blocks
      add_subdirectory(tests/sample_ros_pkg)
      add_test(NAME manifest_ros
        COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_manifest_ros.py
                ${CMAKE_CURRENT_BINARY_DIR}/tests/sample_ros_pkg/fw_manifest.json
                ${CMAKE_CURRENT_BINARY_DIR}/fw_manifest.json)
      # fw_container and fw check on a graph file, two boxes in two processes
      add_test(NAME fw_container
        COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_fw_container.py $<TARGET_FILE:fw>
                $<TARGET_FILE:fw_container> ${CMAKE_CURRENT_BINARY_DIR} ${CMAKE_CURRENT_BINARY_DIR}/fw_container_scratch)
      set_tests_properties(fw_container PROPERTIES TIMEOUT 180)
      # fw_container's outer process: on_crash, signals, process restarts; fw params end to end
      add_test(NAME fw_supervise
        COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_fw_supervise.py $<TARGET_FILE:fw>
                $<TARGET_FILE:fw_container> ${CMAKE_CURRENT_BINARY_DIR} ${CMAKE_CURRENT_BINARY_DIR}/fw_supervise_scratch)
      set_tests_properties(fw_supervise PROPERTIES TIMEOUT 300)
      # The sim target end to end with the mock world (sim-protocol.md)
      add_test(NAME fw_sim
        COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_fw_sim.py $<TARGET_FILE:fw>
                $<TARGET_FILE:fw_container> ${CMAKE_CURRENT_BINARY_DIR} ${CMAKE_CURRENT_BINARY_DIR}/fw_sim_scratch
                ${CMAKE_CURRENT_SOURCE_DIR})
      set_tests_properties(fw_sim PROPERTIES TIMEOUT 240)
      add_test(NAME fw_sim_lockstep
        COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_fw_sim_lockstep.py $<TARGET_FILE:fw>
                $<TARGET_FILE:fw_container> ${CMAKE_CURRENT_BINARY_DIR} ${CMAKE_CURRENT_BINARY_DIR}/fw_sim_lockstep_scratch
                ${CMAKE_CURRENT_SOURCE_DIR})
      set_tests_properties(fw_sim_lockstep PROPERTIES TIMEOUT 400)
      add_test(NAME sim_mock_reset
        COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_sim_mock_reset.py
                ${CMAKE_CURRENT_BINARY_DIR}/sim_mock_reset_scratch ${CMAKE_CURRENT_SOURCE_DIR})
      set_tests_properties(sim_mock_reset PROPERTIES TIMEOUT 120)
      # The stages fw runs against fw_sim's Isaac world (docker/isaac_smoke.sh), against the mock world
      # (s7_unseen: s7 with the reset ahead of the last step's truth)
      foreach(stage s1 s2 s3 s5 s6 s7 s7_unseen)
        add_test(NAME fw_isaac_mock.${stage}
          COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_fw_isaac_mock.py $<TARGET_FILE:fw>
                  $<TARGET_FILE:fw_container> ${CMAKE_CURRENT_BINARY_DIR}
                  ${CMAKE_CURRENT_BINARY_DIR}/fw_isaac_mock_${stage}_scratch ${CMAKE_CURRENT_SOURCE_DIR} ${stage})
        set_tests_properties(fw_isaac_mock.${stage} PROPERTIES TIMEOUT 300)
      endforeach()
      # The editor's group and binding rules decide as fw check does: the cases of
      # tests/fixtures/rules, on the blocks of tests/rules_pkg; the editor's unit test runs the same cases
      add_subdirectory(tests/rules_pkg)
      # fw spec show: what fw scaffold --spec writes reads back as fw spec check gave it, and the rules package's
      # sources as its built manifest has them
      add_test(NAME fw_spec_show
        COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_fw_spec_show.py $<TARGET_FILE:fw>
                ${CMAKE_CURRENT_BINARY_DIR}/fw_spec_show_scratch ${CMAKE_CURRENT_SOURCE_DIR}
                ${CMAKE_CURRENT_BINARY_DIR}/tests/rules_pkg/fw_manifest.json ${CMAKE_CXX_COMPILER} ${CMAKE_CURRENT_SOURCE_DIR}/include
                ${CMAKE_CURRENT_BINARY_DIR}/tests/sample_ros_pkg/fw_manifest.json)
      set_tests_properties(fw_spec_show PROPERTIES TIMEOUT 600)
      # Every clause, option and keyword of include/fw is written by fw scaffold --spec for a spec of the corpus
      # (tests/spec_cases.py), or is a listed default fw spec show reads
      add_test(NAME fw_spec_complete
        COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_fw_spec_complete.py $<TARGET_FILE:fw>
                ${CMAKE_CURRENT_BINARY_DIR}/fw_spec_complete_scratch ${CMAKE_CURRENT_SOURCE_DIR})
      set_tests_properties(fw_spec_complete PROPERTIES TIMEOUT 120)
      # The corpus written into one project, built once with colcon against fw
      # installed from this build, loaded; each block's manifest entry is fw spec check's derived.manifest
      add_test(NAME fw_spec_build
        COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_fw_spec_build.py $<TARGET_FILE:fw>
                ${CMAKE_CURRENT_BINARY_DIR}/fw_spec_build_scratch ${CMAKE_CURRENT_BINARY_DIR})
      set_tests_properties(fw_spec_build PROPERTIES TIMEOUT 1200)
      add_test(NAME fw_add_test
        COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_fw_add_test.py $<TARGET_FILE:fw>
                "${fw_odd_scratch}/fw_add_test" ${CMAKE_CURRENT_BINARY_DIR})
      set_tests_properties(fw_add_test PROPERTIES TIMEOUT 600)
      # examples/demo, the tutorial's blocks: built with colcon on this fw, its unit tests, and each of its graphs run
      add_test(NAME demo_project
        COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_demo_project.py
                ${CMAKE_CURRENT_BINARY_DIR}/demo_project_scratch ${CMAKE_CURRENT_BINARY_DIR} ${CMAKE_CURRENT_SOURCE_DIR})
      set_tests_properties(demo_project PROPERTIES TIMEOUT 900)
      # The difference test: fw spec check decides as building and loading do; what
      # compiles (fw's tests, the test packages, ekf_nav) it takes, what compile_fail has it refuses
      add_test(NAME fw_spec_diff
        COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_fw_spec_diff.py $<TARGET_FILE:fw>
                ${CMAKE_CURRENT_BINARY_DIR}/fw_spec_diff_scratch ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CXX_COMPILER}
                ${CMAKE_CURRENT_SOURCE_DIR}/include)
      set_tests_properties(fw_spec_diff PROPERTIES TIMEOUT 600)

      add_test(NAME fw_spec_apply
        COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_fw_spec_apply.py $<TARGET_FILE:fw>
                "${fw_odd_scratch}/fw_spec_apply" ${CMAKE_CURRENT_SOURCE_DIR}
                ${CMAKE_CXX_COMPILER} ${CMAKE_CURRENT_SOURCE_DIR}/include)
      set_tests_properties(fw_spec_apply PROPERTIES TIMEOUT 300)
      add_test(NAME fw_spec_rename
        COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_fw_spec_rename.py $<TARGET_FILE:fw>
                ${CMAKE_CURRENT_BINARY_DIR}/fw_spec_rename_scratch ${CMAKE_CURRENT_SOURCE_DIR}
                ${CMAKE_CXX_COMPILER} ${CMAKE_CURRENT_SOURCE_DIR}/include)
      set_tests_properties(fw_spec_rename PROPERTIES TIMEOUT 300)
      # What apply writes into a block compiles, for every kind of block
      add_test(NAME fw_spec_stubs
        COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_fw_spec_stubs.py $<TARGET_FILE:fw>
                ${CMAKE_CURRENT_BINARY_DIR}/fw_spec_stubs_scratch ${CMAKE_CXX_COMPILER}
                ${CMAKE_CURRENT_SOURCE_DIR}/include)
      set_tests_properties(fw_spec_stubs PROPERTIES TIMEOUT 600)
      # A project saved with \r\n line ends or a byte order mark reads the same, and edits keep its line ends
      add_test(NAME line_ends
        COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_line_ends.py $<TARGET_FILE:fw>
                ${CMAKE_CURRENT_BINARY_DIR} ${CMAKE_CURRENT_BINARY_DIR}/line_ends_scratch ${CMAKE_CURRENT_SOURCE_DIR})
      set_tests_properties(line_ends PROPERTIES TIMEOUT 300)
      # On a full disk a command says so, and the files it was to change stay as they were
      add_test(NAME full_disk
        COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_full_disk.py $<TARGET_FILE:fw>
                ${CMAKE_CURRENT_BINARY_DIR} "${fw_odd_scratch}/full_disk" ${CMAKE_CURRENT_SOURCE_DIR})
      set_tests_properties(full_disk PROPERTIES TIMEOUT 120)
      add_test(NAME rules
        COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_rules.py $<TARGET_FILE:fw>
                ${CMAKE_CURRENT_BINARY_DIR} "${fw_odd_scratch}/rules" ${CMAKE_CURRENT_SOURCE_DIR})
      set_tests_properties(rules PROPERTIES TIMEOUT 180)
      add_test(NAME fw_launch
        COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_fw_launch.py $<TARGET_FILE:fw>
                $<TARGET_FILE:fw_container> ${CMAKE_CURRENT_BINARY_DIR} ${CMAKE_CURRENT_BINARY_DIR}/fw_launch_scratch)
      set_tests_properties(fw_launch PROPERTIES TIMEOUT 180)
      add_test(NAME fw_pack
        COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_fw_pack.py $<TARGET_FILE:fw>
                $<TARGET_FILE:fw_container> ${CMAKE_CURRENT_BINARY_DIR} "${fw_odd_scratch}/fw_pack")
      set_tests_properties(fw_pack PROPERTIES TIMEOUT 300)
      add_test(NAME fw_job
        COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_fw_job.py $<TARGET_FILE:fw>
                $<TARGET_FILE:fw_container> ${CMAKE_CURRENT_BINARY_DIR} ${CMAKE_CURRENT_BINARY_DIR}/fw_job_scratch)
      set_tests_properties(fw_job PROPERTIES TIMEOUT 300)
      # fw graph: every operation, by the command line and as the editor asks for it
      add_test(NAME fw_graph
        COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_fw_graph.py $<TARGET_FILE:fw>
                ${CMAKE_CURRENT_BINARY_DIR} ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_BINARY_DIR}/fw_graph_scratch)
      set_tests_properties(fw_graph PROPERTIES TIMEOUT 120)
      # fw tree: the same for a behavior tree's file
      add_test(NAME fw_tree
        COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_fw_tree.py $<TARGET_FILE:fw>
                ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_BINARY_DIR}/fw_tree_scratch)
      set_tests_properties(fw_tree PROPERTIES TIMEOUT 120)
      # fw params edit: the files of config/, with nothing that runs
      add_test(NAME fw_params_edit
        COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_fw_params_edit.py $<TARGET_FILE:fw>
                ${CMAKE_CURRENT_BINARY_DIR}/fw_params_edit_scratch)
      set_tests_properties(fw_params_edit PROPERTIES TIMEOUT 120)
      # fw ps, stop, stats, tap, crashes and build
      add_test(NAME fw_running
        COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_fw_running.py $<TARGET_FILE:fw>
                $<TARGET_FILE:fw_container> ${CMAKE_CURRENT_BINARY_DIR} ${CMAKE_CURRENT_BINARY_DIR}/fw_running_scratch)
      set_tests_properties(fw_running PROPERTIES TIMEOUT 300)
      # What ros2 topic list and ros2 service list show of a running graph
      add_test(NAME ros_names
        COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_ros_names.py $<TARGET_FILE:fw>
                $<TARGET_FILE:fw_container> ${CMAKE_CURRENT_BINARY_DIR} ${CMAKE_CURRENT_BINARY_DIR}/ros_names_scratch)
      set_tests_properties(ros_names PROPERTIES TIMEOUT 180)
      # The same over the shared memory link: boxes in processes of their own, restarts, cleanup
      foreach(t fw_container fw_supervise fw_launch fw_job ros_names)
        add_test(NAME ${t}_shm
          COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_${t}.py $<TARGET_FILE:fw>
                  $<TARGET_FILE:fw_container> ${CMAKE_CURRENT_BINARY_DIR} "${fw_odd_scratch}/${t}_shm")
        get_test_property(${t} TIMEOUT fw_t_timeout)
        set_tests_properties(${t}_shm PROPERTIES TIMEOUT ${fw_t_timeout} ENVIRONMENT "FW_TEST_PROFILE=prod")
      endforeach()
    else()
      message(STATUS "fw: fw_test_msgs not found, skipping test_ros_boundary (fw/docker/test.sh builds it)")
    endif()

    # Each case is an object target left out of the default build; the test builds it and expects the message.
    function(fw_ros_compile_fail name expected)
      add_library(cf_${name} OBJECT EXCLUDE_FROM_ALL tests/ros_compile_fail.cpp)
      target_include_directories(cf_${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include ${FW_TEST_MSG_INCLUDES})
      target_compile_definitions(cf_${name} PRIVATE CASE_${name})
      add_test(NAME compile_fail.${name}
        COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target cf_${name})
      set_tests_properties(compile_fail.${name} PROPERTIES PASS_REGULAR_EXPRESSION "${expected}")
    endfunction()
    fw_ros_compile_fail(register_msg "get their type ID automatically")
    fw_ros_compile_fail(wire_without_adapter "needs a rclcpp::TypeAdapter")
    fw_ros_compile_fail(wire_not_msg "must be a .msg type")
    fw_ros_compile_fail(ros_input_in_process "their types need a .msg form")
    fw_ros_compile_fail(ros_output_latest "latest and sync do not apply")
    fw_ros_compile_fail(ros_input_clauses "a ROS input takes exactly one OUTPUTS clause")
    fw_ros_compile_fail(view_not_msg "VIEW\\(RosMsg, &fn\\) needs a .msg type")
    fw_ros_compile_fail(view_signature "a VIEW function is void fn")
  endif()
endif()

# Each test that runs a box has a DDS domain of its own: ctest -j runs tests side by side, and topics such as /clock (an
# mcap replay publishes it) or the simulated world's would otherwise reach another test's boxes. Child processes
# (fw launch, the ros_boxes child) inherit it. The others share domain 1.
# The label timing: the tests whose result can depend on timing (threads, clocks, processes, DDS), which
# docker/stress.sh runs again and again on 2 CPUs (CONTRIBUTING.md, "Before a pull request"). Every test has it but
# the docs' and these, which run no box: a new test has it until it is named here.
set(fw_untimed_tests "^(compile_fail\\..*|fw_spec.*|fw_scaffold|fw_add_test|fw_check_json|fw_explain|fw_bt|bt_cpp_interop|manifest|\
manifest_ros|rules|line_ends|full_disk|viewer_fixture|sim_mock_motor|sim_mock_distro|register|class_register|bt_register|bt_tree|bt_xml|rec|pending|params|\
graph_file|file_keys|runtime_dir|stats_json|text|memory|damaged_files|cli_arguments|yaml_edit|tiled_map|ros_types|loader|subgraph|docs_parity|audit_verify)$")
if(BUILD_TESTING)
  get_property(fw_all_tests DIRECTORY PROPERTY TESTS)
  set(fw_domain 1)
  foreach(t IN LISTS fw_all_tests)
    if(t MATCHES "${fw_untimed_tests}")
      set_property(TEST ${t} APPEND PROPERTY ENVIRONMENT "ROS_DOMAIN_ID=1")
      continue()
    endif()
    math(EXPR fw_domain "${fw_domain} + 1")
    if(fw_domain GREATER 101)
      message(FATAL_ERROR "more tests that run a box than DDS domains with safe ports (2 to 101): ${t} would share one")
    endif()
    set_property(TEST ${t} APPEND PROPERTY ENVIRONMENT "ROS_DOMAIN_ID=${fw_domain}")
    get_test_property(${t} LABELS fw_labels)
    if(NOT "docs" IN_LIST fw_labels)
      set_property(TEST ${t} APPEND PROPERTY LABELS timing)
      # And an fw_agent of its own: the boxes of one test are not listed to another
      file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/run/${t}")
      set_property(TEST ${t} APPEND PROPERTY ENVIRONMENT "XDG_RUNTIME_DIR=${CMAKE_CURRENT_BINARY_DIR}/run/${t}"
                                                         "FW_AGENT_BIN=${CMAKE_CURRENT_BINARY_DIR}/fw_agent")
    endif()
  endforeach()
endif()
