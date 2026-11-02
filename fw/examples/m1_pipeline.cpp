// M1 example: a fake IMU driver feeding two algorithms in one box, run for one second.
//
//   fake_imu --imu--> integrator --velocity--> printer
//
// integrator integrates every IMU sample (ON) and publishes the velocity at 10 Hz (ON_PERIOD).

#include <cstdio>
#include <thread>

#include "m1_blocks.hpp"

int main() {
    fw::Container box(m1_graph());
    if (box.configure() != fw::Result::ok || box.activate() != fw::Result::ok) return 1;
    std::this_thread::sleep_for(std::chrono::seconds(1));
    if (box.deactivate() != fw::Result::ok) return 1;

    for (const auto& h : box.stats().handlers)
        std::printf("%-10s %-11s calls=%llu mean=%.1f us\n", h.block.c_str(), h.handler.c_str(),
                    static_cast<unsigned long long>(h.calls),
                    h.calls ? static_cast<double>(h.exec_total.count()) / static_cast<double>(h.calls) / 1e3 : 0.0);
    return box.shutdown() == fw::Result::ok ? 0 : 1;
}
