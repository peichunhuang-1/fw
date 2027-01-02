// PlaySeries: sends a series one value at a time, from the start again when a new one comes (chapter 06)
#include <chrono>

#include "fw/fw.hpp"
#include "types/series.hpp"
#include <std_msgs/msg/float64.hpp>

namespace {
class PlaySeries {
public:
    void operator()(fw::Msg<demo::Series> series, fw::Optional<std_msgs::msg::Float64>& value) {
        if (series.stamp() != playing_) {  // another series than last time
            playing_ = series.stamp();
            next_ = 0;
        }
        if (next_ == series->values.size()) return;  // all sent
        value.emplace();
        value->data = series->values[next_++];
    }

private:
    fw::Time playing_;
    std::size_t next_ = 0;
};
}  // namespace

FW_REGISTER_ALGORITHM_CLASS(PlaySeries, INPUTS(("series", demo::Series, latest)), PERIOD(std::chrono::milliseconds(10)),
                            OUTPUTS(("value", std_msgs::msg::Float64)));
