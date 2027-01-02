// SineSource: a sine wave, a value at a time (chapter 04)
#include <chrono>
#include <cmath>

#include "fw/fw.hpp"
#include "params/sine_params.hpp"
#include <std_msgs/msg/float64.hpp>

namespace {
void SineSource(fw::DriverContext& ctx) {
    const demo::SineParams p = *ctx.params<demo::SineParams>();  // once: a change takes effect at the next start
    const fw::Duration period(std::llround(1e9 / p.rate));
    const fw::SystemClock clock;
    for (int i = 0; p.samples == 0 || i < p.samples; ++i) {
        if (!ctx.sleep_period(period)) return;  // asked to stop
        std_msgs::msg::Float64 out;
        out.data = p.amplitude * std::sin(2 * M_PI * p.frequency * i / p.rate);
        ctx.emit("out", out, clock.now());
    }
    ctx.eos();  // no more data: a job ends
}
}  // namespace

FW_REGISTER_DRIVER(SineSource, PARAMS(demo::SineParams), OUTPUTS(("out", std_msgs::msg::Float64, STREAM(1000))));
