#!/bin/bash
# What `docker run <base image> fw new` needs: ROS 2 and fw on the path, for any --user.
set -e
source /opt/ros/humble/setup.bash --
source /opt/fw/setup.bash
exec "$@"
