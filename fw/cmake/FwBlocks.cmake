# fw_add_blocks(): builds a package's types and blocks. fw_add_test() (at the end): a test of them.
#
#   fw_add_blocks([PACKAGE <name>] [SOURCE_DIR <dir>] [LIBRARIES <lib>...] [INSTALL_COMPONENT <component>]
#                 [NO_LAUNCH] [NO_DOCS])
#
# Collects:
#   - types/*.{cc,cpp}, params/*.{cc,cpp} -> linkable library <name>_fw_types (SHARED if sources exist, else INTERFACE),
#     aliased and exported as <name>::types.
#   - drivers/, algorithms/, devices/, filesystem/plugins/ -> plugin MODULE library <name>_fw_blocks linked against
#     <name>_fw_types and fw::core.
# After the build it writes the package's manifest v2 (fw manifest; a load error fails the build), generates ROS
# Message Wiki docs (fw docs generate), and for ament packages generates install-ready launch files and exports CMake
# targets (<name>::types).
#
# Installs:
#   include/<name>/types/*.h* & params/*.h*
#   lib/lib<name>_fw_types.so                                  (when types/params have .cpp sources)
#   lib/<name>/lib<name>_fw_blocks.so
#   share/<name>/fw_manifest.json                              (manifest v2)
#   share/<name>/subgraphs/**/*.subgraph.yaml                  (when present)
#   share/<name>/trees/**/*.tree.yaml                          (when present)
#   share/<name>/graphs/*.graph.yaml                           (when present)
#   share/<name>/launch/*.launch.py                            (when graphs exist and not NO_LAUNCH)
#   share/<name>/config/**                                     (read-only default templates, when present)
#   share/<name>/docs/**                                       (Doxygen Wiki MD/HTML/JSON, when headers exist)
#   share/ament_index/resource_index/fw_blocks/<name>          (empty marker for PackageIndex)
#   (systems/*.graph.yaml is never installed: graphs that place other packages' sub-graphs, run from source)

# target_link_libraries without repeated libraries. ament's <pkg>_LIBRARIES lists repeat the same message type
# support libraries many times; GNU ld then takes minutes over a link that needs a fraction of a second.
function(fw_link_unique target)
  set(items ${ARGN})
  set(out "")
  set(seen "")
  foreach(i IN LISTS items)
    if(i MATCHES "^(PUBLIC|PRIVATE|INTERFACE)$")
      list(APPEND out ${i})
    elseif(NOT i IN_LIST seen)
      list(APPEND seen ${i})
      list(APPEND out ${i})
    endif()
  endforeach()
  target_link_libraries(${target} ${out})
endfunction()

# Stops the build when what a block library links brings fw::testing, the fake contexts of tests, however deep
function(_fw_refuse_testing package)
  set(left ${ARGN})
  set(seen "")
  while(left)
    list(POP_FRONT left l)
    if(l MATCHES "^(fw::testing|fw_testing)$")
      message(FATAL_ERROR "fw_add_blocks(${package}): LIBRARIES brings fw::testing, which is for tests only: a block "
                          "library with it is refused when it is loaded. Take it out, and build the tests with fw_add_test().")
    endif()
    if(l IN_LIST seen OR NOT TARGET "${l}")
      continue()
    endif()
    list(APPEND seen ${l})
    get_target_property(type ${l} TYPE)
    foreach(property INTERFACE_LINK_LIBRARIES LINK_LIBRARIES)
      if(property STREQUAL "LINK_LIBRARIES" AND type STREQUAL "INTERFACE_LIBRARY")
        continue()
      endif()
      get_target_property(next ${l} ${property})
      if(next)
        string(REGEX REPLACE "\\$<LINK_ONLY:([^>]*)>" "\\1" next "${next}")
        list(APPEND left ${next})
      endif()
    endforeach()
  endwhile()
endfunction()

function(_fw_add_blocks_impl)
  cmake_parse_arguments(FW "NO_LAUNCH;NO_DOCS" "PACKAGE;SOURCE_DIR;INSTALL_COMPONENT" "LIBRARIES" ${ARGN})
  if(FW_UNPARSED_ARGUMENTS)
    message(FATAL_ERROR "fw_add_blocks: unknown arguments: ${FW_UNPARSED_ARGUMENTS}")
  endif()
  if(NOT FW_PACKAGE)
    set(FW_PACKAGE ${PROJECT_NAME})
  endif()
  if(NOT FW_SOURCE_DIR)
    set(FW_SOURCE_DIR ${CMAKE_CURRENT_SOURCE_DIR})
  endif()
  if(NOT FW_INSTALL_COMPONENT)
    set(FW_INSTALL_COMPONENT ${FW_PACKAGE})
  endif()

  _fw_refuse_testing(${FW_PACKAGE} ${FW_LIBRARIES})

  set(type_sources "")
  foreach(dir types params)
    file(GLOB_RECURSE found CONFIGURE_DEPENDS ${FW_SOURCE_DIR}/${dir}/*.cc ${FW_SOURCE_DIR}/${dir}/*.cpp)
    list(APPEND type_sources ${found})
  endforeach()

  set(block_sources "")
  foreach(dir drivers algorithms devices filesystem/plugins)
    file(GLOB_RECURSE found CONFIGURE_DEPENDS ${FW_SOURCE_DIR}/${dir}/*.cc ${FW_SOURCE_DIR}/${dir}/*.cpp)
    list(APPEND block_sources ${found})
  endforeach()

  set(type_headers "")
  foreach(dir types params)
    file(GLOB_RECURSE found CONFIGURE_DEPENDS
         ${FW_SOURCE_DIR}/${dir}/*.h ${FW_SOURCE_DIR}/${dir}/*.hh
         ${FW_SOURCE_DIR}/${dir}/*.hpp ${FW_SOURCE_DIR}/${dir}/*.hxx)
    list(APPEND type_headers ${found})
  endforeach()

  if(NOT block_sources AND NOT type_sources)
    message(FATAL_ERROR "fw_add_blocks(${FW_PACKAGE}): no sources under drivers/, algorithms/, devices/, types/, params/ or filesystem/plugins/ "
                        "of ${FW_SOURCE_DIR}")
  endif()

  # Compatibility build-time include staging: supports both `#include "types/..."` and `#include "<pkg>/types/..."`
  set(fw_inc_stage "${CMAKE_CURRENT_BINARY_DIR}/fw_include")
  file(MAKE_DIRECTORY "${fw_inc_stage}/${FW_PACKAGE}")
  foreach(dir types params)
    if(IS_DIRECTORY "${FW_SOURCE_DIR}/${dir}")
      if(NOT EXISTS "${fw_inc_stage}/${FW_PACKAGE}/${dir}")
        file(CREATE_LINK "${FW_SOURCE_DIR}/${dir}" "${fw_inc_stage}/${FW_PACKAGE}/${dir}" SYMBOLIC)
      endif()
    endif()
  endforeach()

  # Split linkable types library (<pkg>_fw_types -> <pkg>::types)
  set(types_lib ${FW_PACKAGE}_fw_types)
  if(type_sources)
    add_library(${types_lib} SHARED ${type_sources})
    target_include_directories(${types_lib} PUBLIC
      $<BUILD_INTERFACE:${FW_SOURCE_DIR}>
      $<BUILD_INTERFACE:${fw_inc_stage}>
      $<INSTALL_INTERFACE:include>
    )
    # A library of this project's own (add_library before fw_add_blocks, e.g. a static solver) is in no export set:
    # the installed <pkg>::types cannot name it, so it links only while building (a static one is inside the .so)
    set(types_links "")
    foreach(l IN LISTS FW_LIBRARIES)
      if(TARGET ${l})
        set(l_real ${l})
        get_target_property(l_aliased ${l} ALIASED_TARGET)
        if(l_aliased)
          set(l_real ${l_aliased})
        endif()
        get_target_property(l_imported ${l_real} IMPORTED)
        if(NOT l_imported)
          set(l "$<BUILD_INTERFACE:${l}>")
        endif()
      endif()
      list(APPEND types_links ${l})
    endforeach()
    fw_link_unique(${types_lib} PUBLIC fw::core ${types_links})
    set_target_properties(${types_lib} PROPERTIES
      EXPORT_NAME types
      INSTALL_RPATH "$ORIGIN;$ORIGIN/.."
      INSTALL_RPATH_USE_LINK_PATH TRUE
    )
  else()
    add_library(${types_lib} INTERFACE)
    target_include_directories(${types_lib} INTERFACE
      $<BUILD_INTERFACE:${FW_SOURCE_DIR}>
      $<BUILD_INTERFACE:${fw_inc_stage}>
      $<INSTALL_INTERFACE:include>
    )
    set_target_properties(${types_lib} PROPERTIES EXPORT_NAME types)
  endif()
  add_library(${FW_PACKAGE}::types ALIAS ${types_lib})

  # Plugin library (<pkg>_fw_blocks)
  set(lib ${FW_PACKAGE}_fw_blocks)
  if(block_sources)
    add_library(${lib} MODULE ${block_sources})
  else()
    # Package with only types/params .cpp sources: build a minimal valid plugin module
    set(empty_stub "${CMAKE_CURRENT_BINARY_DIR}/${FW_PACKAGE}_fw_blocks_stub.cpp")
    file(WRITE "${empty_stub}" "// Auto-generated empty plugin stub for types-only fw package.\n")
    add_library(${lib} MODULE "${empty_stub}")
  endif()
  target_include_directories(${lib} PRIVATE ${FW_SOURCE_DIR} ${fw_inc_stage})
  # What the types library's sources register (a file validator) is there once it is loaded: it stays linked when no
  # block calls into it, which --as-needed, the default of Ubuntu's compiler, would drop
  set(types_link ${types_lib})
  if(type_sources AND NOT APPLE)
    set(types_link -Wl,--push-state,--no-as-needed ${types_lib} -Wl,--pop-state)
  endif()
  fw_link_unique(${lib} PRIVATE ${types_link} fw::core ${FW_LIBRARIES})
  set_target_properties(${lib} PROPERTIES
    INSTALL_RPATH "$ORIGIN/..;$ORIGIN"
    INSTALL_RPATH_USE_LINK_PATH TRUE
  )

  set(manifest ${CMAKE_CURRENT_BINARY_DIR}/fw_manifest.json)
  get_target_property(fw_cli_imported fw::fw IMPORTED)
  if(NOT fw_cli_imported)
    add_dependencies(${lib} fw)  # fw's own build: the CLI first
  endif()

  add_custom_command(TARGET ${lib} POST_BUILD
    # The libraries of this build first: a sourced install/ has the older ones of the same names (the package's own
    # messages or <pkg>_fw_types), and LD_LIBRARY_PATH is searched before the library's RUNPATH
    COMMAND sh -c "d=\"$1\"; shift; LD_LIBRARY_PATH=\"$d:$LD_LIBRARY_PATH\" exec \"$@\"" fw_manifest ${CMAKE_CURRENT_BINARY_DIR}
            $<TARGET_FILE:fw::fw> manifest --package ${FW_PACKAGE} --source-dir ${FW_SOURCE_DIR}
            -o ${manifest} $<TARGET_FILE:${lib}>
    BYPRODUCTS ${manifest}
    COMMENT "fw: manifest of ${FW_PACKAGE}"
    VERBATIM)

  # Auto-generate Doxygen Wiki docs when the package declares types/ or params/ headers
  if(type_headers AND NOT FW_NO_DOCS)
    set(fw_docs_out "${CMAKE_CURRENT_BINARY_DIR}/fw_docs")
    add_custom_command(TARGET ${lib} POST_BUILD
      COMMAND $<TARGET_FILE:fw::fw> docs generate --root ${FW_SOURCE_DIR} --manifest ${manifest}
              --out ${fw_docs_out} --format all
      BYPRODUCTS "${fw_docs_out}/docs_index.json"
      COMMENT "fw: docs of ${FW_PACKAGE}"
      VERBATIM)
    install(DIRECTORY "${fw_docs_out}/"
            DESTINATION share/${FW_PACKAGE}/docs
            COMPONENT ${FW_INSTALL_COMPONENT}
            OPTIONAL)
  endif()

  # Install public headers under include/<pkg>/{types,params}
  foreach(dir types params)
    if(IS_DIRECTORY "${FW_SOURCE_DIR}/${dir}")
      install(DIRECTORY "${FW_SOURCE_DIR}/${dir}/"
              DESTINATION include/${FW_PACKAGE}/${dir}
              COMPONENT ${FW_INSTALL_COMPONENT}
              FILES_MATCHING
              PATTERN "*.h" PATTERN "*.hh" PATTERN "*.hpp" PATTERN "*.hxx")
    endif()
  endforeach()

  # Install subgraphs, behavior trees, root graphs, and default read-only config templates
  if(IS_DIRECTORY "${FW_SOURCE_DIR}/graphs")
    if(IS_DIRECTORY "${FW_SOURCE_DIR}/graphs/subgraphs")
      install(DIRECTORY "${FW_SOURCE_DIR}/graphs/subgraphs/"
              DESTINATION share/${FW_PACKAGE}/subgraphs
              COMPONENT ${FW_INSTALL_COMPONENT}
              FILES_MATCHING PATTERN "*.subgraph.yaml")
    endif()
    file(GLOB top_subgraphs CONFIGURE_DEPENDS "${FW_SOURCE_DIR}/graphs/*.subgraph.yaml")
    if(top_subgraphs)
      install(FILES ${top_subgraphs}
              DESTINATION share/${FW_PACKAGE}/subgraphs
              COMPONENT ${FW_INSTALL_COMPONENT})
    endif()

    if(IS_DIRECTORY "${FW_SOURCE_DIR}/graphs/trees")
      install(DIRECTORY "${FW_SOURCE_DIR}/graphs/trees/"
              DESTINATION share/${FW_PACKAGE}/trees
              COMPONENT ${FW_INSTALL_COMPONENT}
              FILES_MATCHING PATTERN "*.tree.yaml")
    endif()
    file(GLOB top_trees CONFIGURE_DEPENDS "${FW_SOURCE_DIR}/graphs/*.tree.yaml")
    if(top_trees)
      install(FILES ${top_trees}
              DESTINATION share/${FW_PACKAGE}/trees
              COMPONENT ${FW_INSTALL_COMPONENT})
    endif()

    file(GLOB root_graphs CONFIGURE_DEPENDS "${FW_SOURCE_DIR}/graphs/*.graph.yaml")
    if(root_graphs)
      install(FILES ${root_graphs}
              DESTINATION share/${FW_PACKAGE}/graphs
              COMPONENT ${FW_INSTALL_COMPONENT})
      # Generate install-ready launch files for standalone `ros2 launch <pkg> <graph>.launch.py`
      if(NOT FW_NO_LAUNCH AND COMMAND ament_export_targets)
        set(fw_launch_dir "${CMAKE_CURRENT_BINARY_DIR}/fw_launch")
        file(MAKE_DIRECTORY "${fw_launch_dir}")
        foreach(g IN LISTS root_graphs)
          get_filename_component(g_fname "${g}" NAME)
          string(REGEX REPLACE "\\.graph\\.yaml$" "" g_stem "${g_fname}")
          set(out_launch "${fw_launch_dir}/${g_stem}.launch.py")
          add_custom_command(TARGET ${lib} POST_BUILD
            COMMAND $<TARGET_FILE:fw::fw> launch "${g}" --no-run --for-install -o "${out_launch}"
            BYPRODUCTS "${out_launch}"
            COMMENT "fw: launch file of ${FW_PACKAGE}/${g_fname}"
            VERBATIM)
        endforeach()
        install(DIRECTORY "${fw_launch_dir}/"
                DESTINATION share/${FW_PACKAGE}/launch
                COMPONENT ${FW_INSTALL_COMPONENT}
                OPTIONAL
                FILES_MATCHING PATTERN "*.launch.py")
      endif()
    endif()
  endif()

  if(IS_DIRECTORY "${FW_SOURCE_DIR}/config")
    install(DIRECTORY "${FW_SOURCE_DIR}/config/"
            DESTINATION share/${FW_PACKAGE}/config
            COMPONENT ${FW_INSTALL_COMPONENT})
  endif()

  # Install libraries, manifest, ament index marker, and CMake export targets
  set(marker ${CMAKE_CURRENT_BINARY_DIR}/fw_index/${FW_PACKAGE})
  file(WRITE ${marker} "")
  install(TARGETS ${lib} LIBRARY DESTINATION lib/${FW_PACKAGE} COMPONENT ${FW_INSTALL_COMPONENT})
  if(COMMAND ament_export_targets)
    install(TARGETS ${types_lib}
            EXPORT ${FW_PACKAGE}Targets
            LIBRARY DESTINATION lib COMPONENT ${FW_INSTALL_COMPONENT}
            ARCHIVE DESTINATION lib COMPONENT ${FW_INSTALL_COMPONENT}
            RUNTIME DESTINATION bin COMPONENT ${FW_INSTALL_COMPONENT})
    set(_FW_EXPORT_TARGETS_NAME "${FW_PACKAGE}Targets" PARENT_SCOPE)
  elseif(type_sources)
    install(TARGETS ${types_lib} LIBRARY DESTINATION lib COMPONENT ${FW_INSTALL_COMPONENT})
    set(_FW_EXPORT_TARGETS_NAME "" PARENT_SCOPE)
  else()
    set(_FW_EXPORT_TARGETS_NAME "" PARENT_SCOPE)
  endif()
  install(FILES ${manifest} DESTINATION share/${FW_PACKAGE} COMPONENT ${FW_INSTALL_COMPONENT})
  install(FILES ${marker} DESTINATION share/ament_index/resource_index/fw_blocks COMPONENT ${FW_INSTALL_COMPONENT})
  set(FW_BLOCKS_TARGET ${lib} PARENT_SCOPE)
  set(FW_TYPES_TARGET ${types_lib} PARENT_SCOPE)
endfunction()

macro(fw_add_blocks)
  _fw_add_blocks_impl(${ARGN})
  if(COMMAND ament_export_targets AND _FW_EXPORT_TARGETS_NAME)
    ament_export_targets(${_FW_EXPORT_TARGETS_NAME} HAS_LIBRARY_TARGET)
    ament_export_include_directories(include)
    ament_export_dependencies(fw)
    unset(_FW_EXPORT_TARGETS_NAME)
  endif()
endmacro()

# fw_add_test(<name> <source>... [LIBRARIES <library>...]): a test of this project's blocks, after fw_add_blocks(). The
# test includes a block's .cpp and calls its functions with the fake contexts of fw/testing.hpp, which only such a
# test has. It is a GoogleTest (ament_cmake_gtest): colcon test runs it. It links what the blocks link.
function(fw_add_test name)
  if(DEFINED BUILD_TESTING AND NOT BUILD_TESTING)
    return()
  endif()
  cmake_parse_arguments(FW "" "" "LIBRARIES" ${ARGN})
  if(NOT FW_UNPARSED_ARGUMENTS)
    message(FATAL_ERROR "fw_add_test(${name}): give its source, e.g. fw_add_test(${name} tests/${name}.cpp)")
  endif()
  if(NOT FW_BLOCKS_TARGET)
    message(FATAL_ERROR "fw_add_test(${name}): call it after fw_add_blocks(), whose blocks it tests")
  endif()
  find_package(ament_cmake_gtest REQUIRED)
  ament_add_gtest(${name} ${FW_UNPARSED_ARGUMENTS})
  if(NOT TARGET ${name})
    return()  # no GoogleTest: ament_add_gtest said so
  endif()
  get_target_property(includes ${FW_BLOCKS_TARGET} INCLUDE_DIRECTORIES)
  get_target_property(libraries ${FW_BLOCKS_TARGET} LINK_LIBRARIES)
  target_include_directories(${name} PRIVATE ${includes})
  target_compile_definitions(${name} PRIVATE FW_TESTING)
  target_link_libraries(${name} ${libraries} fw::testing ${FW_LIBRARIES})
  if(NOT APPLE)
    # This build's <pkg>_fw_types before the one a sourced install/ has on LD_LIBRARY_PATH
    target_link_options(${name} PRIVATE -Wl,--disable-new-dtags)
  endif()
endfunction()
