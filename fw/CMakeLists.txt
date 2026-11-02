cmake_minimum_required(VERSION 3.16)
project(fw VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# The core (descriptors, registry, scheduler) does not depend on ROS 2 and builds and tests anywhere.
# The ROS boundary (LifecycleNode, clock, pub/sub) is a separate target, built only when rclcpp is found.
find_package(Threads REQUIRED)

add_library(fw_core SHARED
  src/registry.cpp
  src/validate.cpp
  src/container.cpp
  src/loader.cpp
)
target_link_libraries(fw_core PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
target_include_directories(fw_core PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)
set(FW_WARNING_FLAGS
  -Wall -Wextra
  # __VA_OPT__ is C++20 syntax; GCC 11 and Clang both accept it in C++17 mode
  $<$<CXX_COMPILER_ID:Clang,AppleClang>:-Wno-c++20-extensions>
)
target_compile_options(fw_core PUBLIC ${FW_WARNING_FLAGS})

add_executable(m1_pipeline examples/m1_pipeline.cpp examples/m1_blocks.cpp)
target_link_libraries(m1_pipeline PRIVATE fw_core)

# ROS boundary: built only when ROS 2 is available
find_package(rclcpp_lifecycle QUIET)
if(rclcpp_lifecycle_FOUND)
  find_package(rclcpp REQUIRED)
  add_library(fw_ros SHARED src/ros/box_node.cpp)
  target_include_directories(fw_ros PUBLIC ${rclcpp_INCLUDE_DIRS} ${rclcpp_lifecycle_INCLUDE_DIRS})
  target_link_libraries(fw_ros PUBLIC fw_core ${rclcpp_LIBRARIES} ${rclcpp_lifecycle_LIBRARIES})
  add_executable(ros_box_demo examples/ros_box_demo.cpp examples/m1_blocks.cpp)
  target_link_libraries(ros_box_demo PRIVATE fw_ros)
  message(STATUS "fw: building the ROS 2 boundary (fw_ros)")
endif()

include(CTest)
if(BUILD_TESTING)
  add_executable(test_register tests/test_register.cpp)
  target_link_libraries(test_register PRIVATE fw_core)
  add_test(NAME register COMMAND test_register)
  add_executable(test_class_register tests/test_class_register.cpp)
  target_link_libraries(test_class_register PRIVATE fw_core)
  add_test(NAME class_register COMMAND test_class_register)
  add_executable(test_container tests/test_container.cpp)
  target_link_libraries(test_container PRIVATE fw_core)
  add_test(NAME container COMMAND test_container)
  add_library(test_plugin_blocks MODULE tests/plugin_blocks.cpp)
  target_link_libraries(test_plugin_blocks PRIVATE fw_core)
  add_executable(test_loader tests/test_loader.cpp)
  target_link_libraries(test_loader PRIVATE fw_core)
  target_compile_definitions(test_loader PRIVATE FW_TEST_PLUGIN="$<TARGET_FILE:test_plugin_blocks>")
  add_dependencies(test_loader test_plugin_blocks)
  add_test(NAME loader COMMAND test_loader)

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
  fw_compile_fail(driver_params "a driver takes exactly one OUTPUTS clause")
endif()
