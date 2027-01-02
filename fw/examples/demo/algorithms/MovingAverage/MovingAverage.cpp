// MovingAverage: the average of the last values (chapter 02)
#include <deque>
#include <numeric>

#include "fw/fw.hpp"
#include <std_msgs/msg/float64.hpp>
#include "params/average_params.hpp"
#include "types/reset.hpp"

namespace {
class MovingAverage {
public:
    void on_in(const std_msgs::msg::Float64& in, const demo::AverageParams& params, std_msgs::msg::Float64& mean) {
        last_.push_back(in.data);
        while (last_.size() > static_cast<std::size_t>(params.window)) last_.pop_front();
        mean.data = std::accumulate(last_.begin(), last_.end(), 0.0) / static_cast<double>(last_.size());
    }
    void on_reset(const demo::Reset::Request&, fw::Responder<demo::Reset> responder) {
        demo::Reset::Response response;
        response.cleared = static_cast<int>(last_.size());
        last_.clear();
        responder.reply(response);
    }

private:
    std::deque<double> last_;  // one handler runs at a time: no lock
};
}  // namespace

FW_REGISTER_ALGORITHM_CLASS(MovingAverage, INPUTS(("params", demo::AverageParams, latest)),
                            OUTPUTS(("mean", std_msgs::msg::Float64)),
                            ON(("in", std_msgs::msg::Float64, trigger), &MovingAverage::on_in, USES("params"),
                               EMITS("mean")),
                            SERVES(("reset", demo::Reset), &MovingAverage::on_reset));
