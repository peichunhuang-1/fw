#include "fw/fw.hpp"

namespace {
void ticker(fw::DriverContext& ctx) {
    for (int k = 0; ctx.sleep_for(std::chrono::milliseconds(10)); ++k) ctx.emit("tick", k, fw::Time{k});
}
}  // namespace

FW_REGISTER_DRIVER(ticker, OUTPUTS(("tick", int)));
