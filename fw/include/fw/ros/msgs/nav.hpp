#pragma once

// fw types for nav_msgs. Each pose of a Path keeps its own Header: those stamps are payload, unlike Path's own time,
// which is the envelope stamp.

#include <cstdint>
#include <string>
#include <vector>

#include <nav_msgs/msg/grid_cells.hpp>
#include <nav_msgs/msg/map_meta_data.hpp>
#include <nav_msgs/msg/occupancy_grid.hpp>
#include <nav_msgs/msg/odometry.hpp>
#include <nav_msgs/msg/path.hpp>

#include "fw/ros/msgs/detail.hpp"
#include "fw/ros/msgs/geometry.hpp"
#include "fw/ros/msgs/std.hpp"

namespace fw {

struct GridCells {
    std::string frame_id;
    float cell_width = 0, cell_height = 0;
    std::vector<Point> cells;
};
struct MapMetaData {
    Time map_load_time;
    float resolution = 0;
    std::uint32_t width = 0, height = 0;
    Pose origin;
};
struct OccupancyGrid {
    std::string frame_id;
    MapMetaData info;
    std::vector<std::int8_t> data;
};
struct Odometry {
    std::string frame_id;
    std::string child_frame_id;
    PoseWithCovariance pose;
    TwistWithCovariance twist;
};
struct Path {
    struct StampedPose {
        Header header;
        Pose pose;
    };
    std::string frame_id;
    std::vector<StampedPose> poses;
};

}  // namespace fw

FW_ROS_STAMPED_MESSAGE(GridCells, nav_msgs::msg::GridCells, cell_width, cell_height, cells)
FW_ROS_MESSAGE(MapMetaData, nav_msgs::msg::MapMetaData, map_load_time, resolution, width, height, origin)
FW_ROS_STAMPED_MESSAGE(OccupancyGrid, nav_msgs::msg::OccupancyGrid, info, data)
FW_ROS_STAMPED_MESSAGE(Odometry, nav_msgs::msg::Odometry, child_frame_id, pose, twist)
FW_ROS_CONVERSION(fw::Path::StampedPose, geometry_msgs::msg::PoseStamped, header, pose)
FW_ROS_STAMPED_MESSAGE(Path, nav_msgs::msg::Path, poses)
