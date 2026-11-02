#pragma once

// Blocks of the M1 example: a fake IMU driver feeding two algorithms.
//
//   fake_imu --imu--> integrator --velocity--> printer

#include "fw/fw.hpp"

// The example graph, built in code (graph files arrive with M3)
fw::GraphSpec m1_graph();
