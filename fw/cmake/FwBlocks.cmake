# fw_add_blocks(): builds a package's blocks (§5 project structure).
#
#   fw_add_blocks([PACKAGE <name>] [SOURCE_DIR <dir>] [LIBRARIES <lib>...] [INSTALL_COMPONENT <component>])
#
# Collects the sources (*.cc, *.cpp) under the fixed folders drivers/, algorithms/, effectors/, samplers/, types/, params/ and filesystem/plugins/ of SOURCE_DIR
# (default: the current source directory) into one library <name>_fw_blocks; no other folder is collected. After
# the build it writes the package's manifest (fw manifest; a load error fails the build). Installs
#   lib/<name>/lib<name>_fw_blocks.so
#   share/<name>/fw_manifest.json
#   share/ament_index/resource_index/fw_blocks/<name>   (empty marker: fw_container finds the package through it)
# PACKAGE defaults to PROJECT_NAME. LIBRARIES are linked to the blocks (fw's core is always linked).
#
# Uses fw::core and fw::fw (the CLI): fw's own build defines them as aliases, find_package(fw) imports them.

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

function(fw_add_blocks)
  cmake_parse_arguments(FW "" "PACKAGE;SOURCE_DIR;INSTALL_COMPONENT" "LIBRARIES" ${ARGN})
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

  set(sources "")
  foreach(dir drivers algorithms effectors samplers types params filesystem/plugins)
    file(GLOB_RECURSE found CONFIGURE_DEPENDS ${FW_SOURCE_DIR}/${dir}/*.cc ${FW_SOURCE_DIR}/${dir}/*.cpp)
    list(APPEND sources ${found})
  endforeach()
  if(NOT sources)
    message(FATAL_ERROR "fw_add_blocks(${FW_PACKAGE}): no sources under drivers/, algorithms/, effectors/, samplers/, types/, params/ or filesystem/plugins/ "
                        "of ${FW_SOURCE_DIR}")
  endif()

  set(lib ${FW_PACKAGE}_fw_blocks)
  add_library(${lib} MODULE ${sources})
  target_include_directories(${lib} PRIVATE ${FW_SOURCE_DIR})
  fw_link_unique(${lib} PRIVATE fw::core ${FW_LIBRARIES})

  set(manifest ${CMAKE_CURRENT_BINARY_DIR}/fw_manifest.json)
  get_target_property(fw_cli_imported fw::fw IMPORTED)
  if(NOT fw_cli_imported)
    add_dependencies(${lib} fw)  # fw's own build: the CLI first
  endif()
  add_custom_command(TARGET ${lib} POST_BUILD
    # The libraries of this build first: a sourced install/ has the older ones of the same names (the package's own
    # messages), and LD_LIBRARY_PATH is searched before the library's RUNPATH
    COMMAND sh -c "d=\"$1\"; shift; LD_LIBRARY_PATH=\"$d:$LD_LIBRARY_PATH\" exec \"$@\"" fw_manifest ${CMAKE_CURRENT_BINARY_DIR}
            $<TARGET_FILE:fw::fw> manifest --package ${FW_PACKAGE} --source-dir ${FW_SOURCE_DIR}
            -o ${manifest} $<TARGET_FILE:${lib}>
    BYPRODUCTS ${manifest}
    COMMENT "fw: manifest of ${FW_PACKAGE}"
    VERBATIM)

  set(marker ${CMAKE_CURRENT_BINARY_DIR}/fw_index/${FW_PACKAGE})
  file(WRITE ${marker} "")
  install(TARGETS ${lib} LIBRARY DESTINATION lib/${FW_PACKAGE} COMPONENT ${FW_INSTALL_COMPONENT})
  install(FILES ${manifest} DESTINATION share/${FW_PACKAGE} COMPONENT ${FW_INSTALL_COMPONENT})
  install(FILES ${marker} DESTINATION share/ament_index/resource_index/fw_blocks COMPONENT ${FW_INSTALL_COMPONENT})
  set(FW_BLOCKS_TARGET ${lib} PARENT_SCOPE)
endfunction()
