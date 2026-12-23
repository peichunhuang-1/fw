#pragma once

// Blocks of the IMU example: a fake IMU driver feeding two algorithms.
//
//   fake_imu --imu--> integrator --velocity--> printer

#include "fw/fw.hpp"

// The example graph, built in code rather than read from a graph file
fw::GraphSpec imu_graph();
