
#include "fw/fw.hpp"

namespace {
struct Charge {
    fw::bt::Status start(const double& level, bool& charging) {
        charging = true;
        return level >= 95 ? fw::bt::Status::SUCCESS : fw::bt::Status::RUNNING;
    }
    fw::bt::Status running(const double& level, fw::Optional<bool>& charging) {
        if (level < 95) return fw::bt::Status::RUNNING;
        charging = false;
        return fw::bt::Status::SUCCESS;
    }
    void halted(fw::Optional<bool>& charging) { charging = false; }
};
}  // namespace

FW_REGISTER_BT_ACTION_CLASS(Charge,
    INPUTS(("level", double, latest)),
    OUTPUTS(("charging", bool)),
    ON_START(&Charge::start, USES("level"), EMITS("charging")),
    ON_RUNNING(&Charge::running, USES("level"), EMITS("charging")),
    ON_HALTED(&Charge::halted, EMITS("charging")));
