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
  src/threads.cpp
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
  # WireCodec finds the header.stamp position through rosidl introspection (§4.12)
  find_package(rosidl_typesupport_introspection_cpp REQUIRED)
  # tf_out publishes TFMessage (§4.12)
  find_package(tf2_msgs REQUIRED)
  find_package(geometry_msgs REQUIRED)
  # Tap recording (§4.10): the mcap library of mcap_vendor, .msg definitions from the ament index
  find_package(mcap_vendor REQUIRED)
  find_package(ament_index_cpp REQUIRED)
  add_library(fw_ros SHARED src/ros/box_node.cpp src/ros/envelope.cpp src/ros/tap_recorder.cpp)
  target_include_directories(fw_ros PUBLIC ${rclcpp_INCLUDE_DIRS} ${rclcpp_lifecycle_INCLUDE_DIRS}
                             ${rosidl_typesupport_introspection_cpp_INCLUDE_DIRS} ${tf2_msgs_INCLUDE_DIRS}
                             ${geometry_msgs_INCLUDE_DIRS})
  target_link_libraries(fw_ros PUBLIC fw_core ${rclcpp_LIBRARIES} ${rclcpp_lifecycle_LIBRARIES}
                        ${tf2_msgs_LIBRARIES} ${geometry_msgs_LIBRARIES})
  target_link_libraries(fw_ros PRIVATE mcap_vendor::mcap ament_index_cpp::ament_index_cpp)
  # TF (§4.7): fw::TfBuffer, tf_in and tf_buffer
  add_library(fw_tf SHARED src/ros/tf.cpp)
  target_link_libraries(fw_tf PUBLIC fw_ros)
  add_executable(ros_box_demo examples/ros_box_demo.cpp examples/m1_blocks.cpp)
  target_link_libraries(ros_box_demo PRIVATE fw_ros)
  message(STATUS "fw: building the ROS 2 boundary (fw_ros)")

  # fw::Image and its TypeAdapter to sensor_msgs/Image (§4.5): only when OpenCV and cv_bridge are found
  find_package(sensor_msgs REQUIRED)
  find_package(cv_bridge QUIET)
  find_package(OpenCV QUIET COMPONENTS core)
  if(cv_bridge_FOUND AND OpenCV_FOUND)
    add_library(fw_image SHARED src/ros/image.cpp)
    target_include_directories(fw_image PUBLIC ${OpenCV_INCLUDE_DIRS} ${sensor_msgs_INCLUDE_DIRS}
                               ${rclcpp_INCLUDE_DIRS})
    # cv_bridge exports a CMake target (Humble) rather than include / library variables
    target_link_libraries(fw_image PUBLIC fw_core ${OpenCV_LIBS} ${sensor_msgs_LIBRARIES} cv_bridge::cv_bridge)
    message(STATUS "fw: building fw::Image (fw_image)")
  endif()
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
  add_executable(test_boxes tests/test_boxes.cpp)
  target_link_libraries(test_boxes PRIVATE fw_core)
  add_test(NAME boxes COMMAND test_boxes)

  add_executable(test_threads tests/test_threads.cpp)
  target_link_libraries(test_threads PRIVATE fw_core)
  add_test(NAME threads COMMAND test_threads)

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
  fw_compile_fail(calls_unused "a CALLS port is not used by any handler")
  fw_compile_fail(serve_signature "count does not match|takes fw::Responder")
  fw_compile_fail(eos_uses_call "ON_EOS and lifecycle callbacks cannot USES call ports")
  fw_compile_fail(unknown_call_option "unknown call port option")
  fw_compile_fail(driver_params "a driver takes exactly one OUTPUTS clause")
  fw_compile_fail(reserved_type_name "may not contain /msg/ or /srv/")

  # .msg types (§4.5): built only with ROS 2
  if(rclcpp_lifecycle_FOUND)
    find_package(std_msgs REQUIRED)
    find_package(std_srvs REQUIRED)
    find_package(tf2_msgs REQUIRED)
    set(FW_TEST_MSG_INCLUDES ${sensor_msgs_INCLUDE_DIRS} ${std_msgs_INCLUDE_DIRS} ${std_srvs_INCLUDE_DIRS}
        ${tf2_msgs_INCLUDE_DIRS} ${rclcpp_INCLUDE_DIRS})
    set(FW_TEST_MSG_LIBS ${sensor_msgs_LIBRARIES} ${std_msgs_LIBRARIES} ${std_srvs_LIBRARIES} ${tf2_msgs_LIBRARIES})
    add_executable(test_ros_types tests/test_ros_types.cpp)
    target_include_directories(test_ros_types PRIVATE ${FW_TEST_MSG_INCLUDES})
    # Blocks with .msg ports carry a WireCodec, which needs rmw: link the ROS boundary
    target_link_libraries(test_ros_types PRIVATE fw_ros ${FW_TEST_MSG_LIBS})
    if(TARGET fw_image)
      target_link_libraries(test_ros_types PRIVATE fw_image)
      target_compile_definitions(test_ros_types PRIVATE FW_TEST_IMAGE)
    endif()
    add_test(NAME ros_types COMMAND test_ros_types)

    # Cross-box connections over DDS (§4.3): needs fw_msgs built and sourced (fw/docker/test.sh does both)
    find_package(fw_msgs QUIET)
    find_package(geometry_msgs QUIET)
    if(fw_msgs_FOUND AND geometry_msgs_FOUND)
      add_executable(test_ros_boxes tests/test_ros_boxes.cpp)
      target_include_directories(test_ros_boxes PRIVATE ${FW_TEST_MSG_INCLUDES} ${fw_msgs_INCLUDE_DIRS}
                                 ${geometry_msgs_INCLUDE_DIRS})
      target_link_libraries(test_ros_boxes PRIVATE fw_ros ${FW_TEST_MSG_LIBS} ${fw_msgs_LIBRARIES}
                            ${geometry_msgs_LIBRARIES})
      if(TARGET fw_image)
        target_link_libraries(test_ros_boxes PRIVATE fw_image)
        target_compile_definitions(test_ros_boxes PRIVATE FW_TEST_IMAGE)
      endif()
      add_test(NAME ros_boxes COMMAND test_ros_boxes)
      set_tests_properties(ros_boxes PROPERTIES TIMEOUT 180)
    else()
      message(STATUS "fw: fw_msgs not found, skipping test_ros_boxes (build and source fw/fw_msgs)")
    endif()

    # ROS boundary blocks against external nodes (§4.7 §4.12): also needs the test-only fw_test_msgs
    find_package(fw_test_msgs QUIET)
    if(fw_msgs_FOUND AND geometry_msgs_FOUND AND fw_test_msgs_FOUND)
      add_executable(test_ros_boundary tests/test_ros_boundary.cpp)
      target_include_directories(test_ros_boundary PRIVATE ${FW_TEST_MSG_INCLUDES} ${geometry_msgs_INCLUDE_DIRS}
                                 ${fw_test_msgs_INCLUDE_DIRS})
      target_link_libraries(test_ros_boundary PRIVATE fw_ros ${FW_TEST_MSG_LIBS} ${geometry_msgs_LIBRARIES}
                            ${fw_test_msgs_LIBRARIES})
      if(TARGET fw_image)
        target_link_libraries(test_ros_boundary PRIVATE fw_image)
        target_compile_definitions(test_ros_boundary PRIVATE FW_TEST_IMAGE)
      endif()
      add_test(NAME ros_boundary COMMAND test_ros_boundary)
      set_tests_properties(ros_boundary PROPERTIES TIMEOUT 180)

      add_executable(test_ros_tf tests/test_ros_tf.cpp)
      target_include_directories(test_ros_tf PRIVATE ${FW_TEST_MSG_INCLUDES})
      target_link_libraries(test_ros_tf PRIVATE fw_tf ${FW_TEST_MSG_LIBS})
      add_test(NAME ros_tf COMMAND test_ros_tf)
      set_tests_properties(ros_tf PROPERTIES TIMEOUT 180)

      add_executable(test_ros_tap tests/test_ros_tap.cpp)
      target_include_directories(test_ros_tap PRIVATE ${FW_TEST_MSG_INCLUDES} ${geometry_msgs_INCLUDE_DIRS})
      target_link_libraries(test_ros_tap PRIVATE fw_ros ${FW_TEST_MSG_LIBS} ${geometry_msgs_LIBRARIES} mcap_vendor::mcap)
      add_test(NAME ros_tap COMMAND test_ros_tap)
      set_tests_properties(ros_tap PROPERTIES TIMEOUT 180)

      add_executable(test_ros_services tests/test_ros_services.cpp)
      target_include_directories(test_ros_services PRIVATE ${FW_TEST_MSG_INCLUDES})
      target_link_libraries(test_ros_services PRIVATE fw_ros ${FW_TEST_MSG_LIBS})
      add_test(NAME ros_services COMMAND test_ros_services)
      set_tests_properties(ros_services PROPERTIES TIMEOUT 180)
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
