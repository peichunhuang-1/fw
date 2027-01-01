// The rule fixtures' algorithms (tests/fixtures/rules): what a group's cycle may call (an input's trigger, PERIOD, an
// actuator and its emergency input), what keeps its own timing (CALLS, SERVES, ON_SYNC), and a queue a block declares
#include <sensor_msgs/msg/joint_state.hpp>

#include "fw/fw.hpp"
#include "fw/ros_io.hpp"
#include "types/rules.hpp"

namespace {
using JointState = sensor_msgs::msg::JointState;

void Gain(const int& x, const int& k, int& y) { y = x * k; }
void Periodic(int& y) { y = 1; }
void Alarm(bool& alarm) { alarm = false; }
void Sink(const int&) {}
void Syncer(const int&, const int&) {}

// A message, so that they can be in boxes apart, where fw check says how deep each input's queue is
void Joints(JointState&, JointState&) {}
void JointSink(const JointState&) {}
void JointQueue(const JointState&) {}
void JointPair(const JointState&, const JointState&) {}

struct Actuator {
    void on_cmd(const int& v, fw::Optional<int>& out) { out = v; }
    void safe_stop(fw::StopReason, fw::Optional<int>& out) { out = 0; }
};

struct EstopActuator {  // its estop input is handled when it comes, not in a cycle
    void on_cmd(const int& v, fw::Optional<int>& out) { out = v; }
    bool on_estop(const bool& e) { return e; }
    void safe_stop(fw::StopReason, fw::Optional<int>& out) { out = 0; }
};

struct JointActuator {  // writes the JointDevice's cmd
    void on_cmd(const JointState& c, fw::Optional<JointState>& out) { out = c; }
    void safe_stop(fw::StopReason, fw::Optional<JointState>& out) { out = JointState{}; }
};

struct Caller {
    void on_x(fw::Context& ctx, const int& x) { ctx.call("plan", rules::Plan::Request{x}); }
    void on_reply(const fw::Reply<rules::Plan>&) {}
};

struct Server {
    void on_plan(const rules::Plan::Request& r, fw::Responder<rules::Plan> res) { res.reply({r.goal}); }
};
}  // namespace

FW_REGISTER_ALGORITHM(Gain, INPUTS(("x", int, trigger), ("k", int, latest)), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM(Periodic, OUTPUTS(("y", int)), PERIOD(5ms));
FW_REGISTER_ALGORITHM(Alarm, OUTPUTS(("alarm", bool)), PERIOD(5ms));
FW_REGISTER_ALGORITHM(Sink, INPUTS(("x", int, trigger)));
FW_REGISTER_ALGORITHM(Syncer, INPUTS(("a", int, sync), ("b", int, sync)));
FW_REGISTER_ALGORITHM(Joints, OUTPUTS(("joints", JointState), ("burst", JointState, STREAM(8))), PERIOD(5ms));
FW_REGISTER_ALGORITHM(JointSink, INPUTS(("x", JointState, trigger)));
FW_REGISTER_ALGORITHM(JointQueue, INPUTS(("x", JointState, trigger, QUEUE(4, drop_newest))));
FW_REGISTER_ALGORITHM(JointPair, INPUTS(("a", JointState, sync), ("b", JointState, sync)));
FW_REGISTER_ALGORITHM_CLASS(Actuator, OUTPUTS(("out", int)), ON(("cmd", int, trigger), &Actuator::on_cmd, EMITS("out")),
                            SAFE_STOP(&Actuator::safe_stop, EMITS("out")));
FW_REGISTER_ALGORITHM_CLASS(EstopActuator, OUTPUTS(("out", int)),
                            ON(("cmd", int, trigger), &EstopActuator::on_cmd, EMITS("out")),
                            ON_EMERGENCY(("estop", bool, trigger), &EstopActuator::on_estop),
                            SAFE_STOP(&EstopActuator::safe_stop, EMITS("out")));
FW_REGISTER_ALGORITHM_CLASS(JointActuator, OUTPUTS(("out", JointState)),
                            ON(("cmd", JointState, trigger), &JointActuator::on_cmd, EMITS("out")),
                            SAFE_STOP(&JointActuator::safe_stop, EMITS("out")));
FW_REGISTER_ALGORITHM_CLASS(Caller, ON(("x", int, trigger), &Caller::on_x, USES("plan")),
                            CALLS(("plan", rules::Plan, MAX_INFLIGHT(1), TIMEOUT(100ms)), &Caller::on_reply));
FW_REGISTER_ALGORITHM_CLASS(Server, SERVES(("plan", rules::Plan), &Server::on_plan));
