cmake_minimum_required(VERSION 3.16)
project(fw_msgs)

find_package(ament_cmake REQUIRED)
find_package(rosidl_default_generators REQUIRED)

rosidl_generate_interfaces(${PROJECT_NAME} "msg/Envelope.msg" "msg/FlowOutput.msg" "msg/Flow.msg" "msg/BtStatus.msg" "msg/BtTrace.msg" "msg/BtTreeInfo.msg" "msg/BtCheckpoint.msg")

ament_export_dependencies(rosidl_default_runtime)
ament_package()
