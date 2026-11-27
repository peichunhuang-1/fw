#include <algorithm>

#include "fw/fw.hpp"
#include "params/mission_params.hpp"

namespace {
// A simulated battery: drains while driving, charges while docked
class Battery {
public:
    void on_period(const ekf_nav::MissionParams& p, const bool& charging, double& level) {
        level_ += (charging ? p.charge_per_s : -p.drain_per_s) * 0.5;
        level_ = std::clamp(level_, 0.0, 100.0);
        level = level_;
    }

    void on_activate() { level_ = 100; }  // a simulated battery: every start (and a world that starts over) is full

private:
    double level_ = 100;
};
}  // namespace

FW_REGISTER_ALGORITHM_CLASS(Battery,
    INPUTS(("params", ekf_nav::MissionParams, latest), ("charging", bool, latest, INIT(false))),
    OUTPUTS(("level", double)),
    ON_PERIOD(500ms, &Battery::on_period, USES("params", "charging"), EMITS("level")), ON_ACTIVATE(&Battery::on_activate));
