# Linux verification image (Appendix D): ROS 2 Humble + the optional dependencies of fw's ROS targets.
#   docker build -t fw-dev:humble fw/docker
# Docker Hub's official image, from its mirror on Amazon ECR Public (the same digest): Docker Hub refuses GitHub's
# shared runners at times ("too many failed login attempts for username or IP address")
FROM public.ecr.aws/docker/library/ros:humble-ros-base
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
