#include "types/plan.hpp"

namespace {
struct Planner {
    void on_goal(fw::Context& ctx, const int& goal, fw::Optional<const int&>) {
        ctx.call("plan", sample::Plan::Request{goal});
    }
    void on_reply(const fw::Reply<sample::Plan>& r, fw::Optional<sample::Path>& path) {
        if (r.ok()) path = r.response().path;
    }
    void on_tick(int& status) { status = 1; }
    void on_reset(const sample::Reset::Request&, fw::Responder<sample::Reset> res) { res.reply({}); }
    void on_configure() {}
};
}  // namespace

FW_REGISTER_ALGORITHM_CLASS(Planner, INPUTS(("map", int, latest)), OUTPUTS(("path", sample::Path), ("status", int)),
                            ON(("goal", int, trigger), &Planner::on_goal, MAX_WAIT(50ms), USES("map", "plan")),
                            CALLS(("plan", sample::Plan, MAX_INFLIGHT(2), TIMEOUT(500ms)), &Planner::on_reply,
                                  EMITS("path")),
                            ON_PERIOD(100ms, &Planner::on_tick, catchup, EMITS("status")),
                            SERVES(("reset", sample::Reset), &Planner::on_reset), ON_CONFIGURE(&Planner::on_configure));
