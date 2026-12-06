// Fault injection for the soak test: aborts the process after crash_after_s (0: never)
#include <chrono>
#include <cstdio>
#include <cstdlib>

#include "fw/fw.hpp"
#include "params/chaos_params.hpp"

namespace {
class Chaos {
public:
    void on_period(const ekf_nav::ChaosParams& p) {
        const auto up = std::chrono::steady_clock::now() - start_;
        if (p.crash_after_s > 0 && up > std::chrono::duration<double>(p.crash_after_s)) {
            std::printf("chaos: aborting after %.0f s\n", p.crash_after_s);
            std::fflush(stdout);
            std::abort();
        }
    }

private:
    std::chrono::steady_clock::time_point start_ = std::chrono::steady_clock::now();
};
}  // namespace

FW_REGISTER_ALGORITHM_CLASS(Chaos,
    INPUTS(("params", ekf_nav::ChaosParams, latest)),
    ON_PERIOD(1s, &Chaos::on_period, USES("params")));
