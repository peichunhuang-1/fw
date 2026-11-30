# The blocks of the rule fixtures (tests/fixtures/rules, check_rules.py): one for each case of the editor's group and
# binding rules, which fw check decides as well
fw_add_blocks(PACKAGE fw_rules INSTALL_COMPONENT fw_rules LIBRARIES fw_ros ${FW_TEST_MSG_LIBS})
target_include_directories(${FW_BLOCKS_TARGET} PRIVATE ${FW_TEST_MSG_INCLUDES})
