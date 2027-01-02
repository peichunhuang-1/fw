# Linux verification image: ROS 2 Humble + the optional dependencies of fw's ROS targets.
#   docker build -t fw-dev:humble fw/docker
# Docker Hub's official image, from its mirror on Amazon ECR Public (the same digest): Docker Hub refuses GitHub's
# shared runners at times ("too many failed login attempts for username or IP address"). The same FROM as
# Dockerfile.base: docker/ros_image.sh pulls it (again while the registry throttles) before CI builds this.
FROM public.ecr.aws/docker/library/ros:humble-ros-base
# apt-get update again while Ubuntu's mirror is syncing ("File has unexpected size ... Mirror sync in progress?")
RUN for i in 1 2 3 4 5; do apt-get update && break; [ "$i" = 5 ] && exit 1; sleep 15; done \
    && apt-get install -y --no-install-recommends \
        ninja-build \
        ccache \
        doxygen \
        libtinyxml2-dev \
        libyaml-dev \
        nlohmann-json3-dev \
        libopencv-core-dev \
        ros-humble-sensor-msgs \
        ros-humble-std-srvs \
        ros-humble-rosbag2-cpp \
        ros-humble-rosbag2-storage-mcap \
        ros-humble-behaviortree-cpp \
        ros-humble-rmw-cyclonedds-cpp \
        ros-humble-controller-manager \
        ros-humble-realtime-tools \
    && rm -rf /var/lib/apt/lists/*
# fw's default RMW (setup.bash, which the tests do not source): the tests run on what a project gets
ENV RMW_IMPLEMENTATION=rmw_cyclonedds_cpp
# ros-humble-behaviortree-cpp (4.x): only for the test bt_cpp_interop, BT.CPP reading fw bt export's XML
# ros-humble-controller-manager, ros-humble-realtime-tools: only for bench/bench_ros2_control, so that CI builds it
