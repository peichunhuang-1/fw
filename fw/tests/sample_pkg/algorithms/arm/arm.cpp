// An actuator (§4.7), for the manifest test: an algorithm class with WATCHDOG, ON_EMERGENCY and SAFE_STOP, which EMITS
// what it sends its device
#include "fw/fw.hpp"

namespace {
class Arm {
public:
    void on_joint(const double& v, fw::Optional<double>& out) { out = v; }
    bool on_estop(const bool& e) { return e; }
    void safe_stop(fw::StopReason, fw::Optional<double>& out) { out = 0.0; }
};
}  // namespace

FW_REGISTER_ALGORITHM_CLASS(Arm, OUTPUTS(("out", double)), ON(("joint", double, trigger), &Arm::on_joint, EMITS("out")),
                            ON_EMERGENCY(("estop", bool, trigger), &Arm::on_estop),
                            SAFE_STOP(&Arm::safe_stop, EMITS("out")), WATCHDOG("joint", 250ms));
