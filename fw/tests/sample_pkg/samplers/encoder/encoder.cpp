// A sampler (§4.3 groups), for the manifest test: its kind and PERIOD; collected from samplers/
#include "fw/fw.hpp"

namespace {
void encoder(fw::SampleContext& ctx) { ctx.emit("angle", 0.0, ctx.now()); }
}  // namespace

FW_REGISTER_SAMPLER(encoder, OUTPUTS(("angle", double)), PERIOD(5ms));
