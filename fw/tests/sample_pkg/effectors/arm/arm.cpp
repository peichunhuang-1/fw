// An effector (§4.7), for the manifest test: its kind, WATCHDOG, ON_EMERGENCY and SAFE_STOP; collected from effectors/
#include "fw/fw.hpp"

namespace {
class Arm {
public:
    void on_joint(const double&) {}
    bool on_estop(const bool& e) { return e; }
    void safe_stop(fw::StopReason) {}
};
}  // namespace

FW_REGISTER_EFFECTOR_CLASS(Arm, ON(("joint", double, trigger), &Arm::on_joint),
                           ON_EMERGENCY(("estop", bool, trigger), &Arm::on_estop), SAFE_STOP(&Arm::safe_stop),
                           WATCHDOG("joint", 250ms));
