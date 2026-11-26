// A device (§4.7), for the manifest test: its kind, ON_READ and PERIOD, and what it writes; collected from devices/
#include "fw/fw.hpp"

namespace {
class Encoder {
public:
    void read(fw::ReadContext& ctx) { ctx.emit("angle", 0.0, ctx.now()); }
    void write(const double&) {}
};
}  // namespace

FW_REGISTER_DEVICE(Encoder, OUTPUTS(("angle", double)), ON_READ(&Encoder::read), ON(("cmd", double, trigger), &Encoder::write),
                   PERIOD(5ms));
