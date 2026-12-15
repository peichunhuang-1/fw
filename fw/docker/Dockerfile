# Linux verification image (Appendix D): ROS 2 Humble + the optional dependencies of fw's ROS targets.
#   docker build -t fw-dev:humble fw/docker
FROM ros:humble-ros-base
RUN apt-get update && apt-get install -y --no-install-recommends \
        ninja-build \
        ccache \
        doxygen \
        libtinyxml2-dev \
        libopencv-core-dev \
        ros-humble-sensor-msgs \
        ros-humble-std-srvs \
        ros-humble-rosbag2-cpp \
        ros-humble-rosbag2-storage-mcap \
        ros-humble-behaviortree-cpp \
    && rm -rf /var/lib/apt/lists/*
# ros-humble-behaviortree-cpp (4.x): only for the test bt_cpp_interop (§4.13 Z2), BT.CPP reading fw bt export's XML
