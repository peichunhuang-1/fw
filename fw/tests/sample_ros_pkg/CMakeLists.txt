# A user package with ROS boundary blocks and a view type (§4.7, §4.10), for the manifest test
fw_add_blocks(PACKAGE fw_sample_ros INSTALL_COMPONENT fw_sample_ros
              LIBRARIES fw_ros ${FW_TEST_MSG_LIBS} ${geometry_msgs_LIBRARIES})
target_include_directories(${FW_BLOCKS_TARGET} PRIVATE ${FW_TEST_MSG_INCLUDES} ${geometry_msgs_INCLUDE_DIRS})
