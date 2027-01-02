// The algorithms, called directly: no graph, no threads
#include "algorithms/MovingAverage/MovingAverage.cpp"
#include "algorithms/PlaySeries/PlaySeries.cpp"
#include "algorithms/ResetBridge/ResetBridge.cpp"
#include "algorithms/SpeedCommand/SpeedCommand.cpp"
#include "algorithms/check_range/check_range.cpp"
#include "algorithms/stamp_sample/stamp_sample.cpp"

#include <gtest/gtest.h>

#include "fw/testing.hpp"

using std_msgs::msg::Float64;

namespace {
Float64 number(double x) {
    Float64 m;
    m.data = x;
    return m;
}
double average(MovingAverage& block, double in, int window) {
    Float64 mean;
    block.on_in(number(in), demo::AverageParams{window}, mean);
    return mean.data;
}
int reset(MovingAverage& block) {
    fw::testing::FakeRequest<demo::Reset> q(demo::Reset::Request{});
    block.on_reset(q.request(), q.responder());
    EXPECT_EQ(q.status(), fw::CallStatus::ok);
    return q.response().cleared;
}
}  // namespace

TEST(MovingAverage, is_of_the_last_values) {
    MovingAverage block;
    EXPECT_DOUBLE_EQ(average(block, 1, 3), 1);  // of what there is, until there are enough
    EXPECT_DOUBLE_EQ(average(block, 2, 3), 1.5);
    EXPECT_DOUBLE_EQ(average(block, 3, 3), 2);
    EXPECT_DOUBLE_EQ(average(block, 7, 3), 4);  // 1 is out
}

TEST(MovingAverage, takes_a_new_window_at_the_next_value) {
    MovingAverage block;
    for (double x : {1, 2, 3, 4}) average(block, x, 4);
    EXPECT_DOUBLE_EQ(average(block, 5, 2), 4.5);  // smaller: the oldest go
    EXPECT_DOUBLE_EQ(average(block, 6, 4), 5);    // larger: it fills up again
}

TEST(MovingAverage, starts_over_after_a_reset) {
    MovingAverage block;
    EXPECT_EQ(reset(block), 0);
    for (double x : {10, 20}) average(block, x, 5);
    EXPECT_EQ(reset(block), 2);
    EXPECT_DOUBLE_EQ(average(block, 1, 5), 1);
}

TEST(SpeedCommand, keeps_within_the_motors_speed_and_stops) {
    SpeedCommand block;
    const demo::MotorSpec spec{0.1, 1.5};
    Float64 cmd;
    for (const auto& [target, want] : {std::pair{1.0, 1.0}, {2.0, 1.5}, {-9.0, -1.5}}) {
        block.on_target(number(target), spec, cmd);
        EXPECT_DOUBLE_EQ(cmd.data, want);
    }
    block.safe_stop(fw::StopReason::watchdog, cmd);
    EXPECT_DOUBLE_EQ(cmd.data, 0);
}

TEST(PlaySeries, sends_each_value_once_and_starts_over_with_a_new_series) {
    PlaySeries block;
    const auto play = [&](const fw::Msg<demo::Series>& series, int ticks) {
        std::vector<double> sent;
        for (int i = 0; i < ticks; ++i) {
            fw::Optional<Float64> value;
            block(series, value);
            if (value.has_value()) sent.push_back(value->data);
        }
        return sent;
    };
    const auto first = fw::make_msg(demo::Series{{1, 2, 3}}, fw::Time{100});
    EXPECT_EQ(play(first, 5), (std::vector<double>{1, 2, 3}));
    EXPECT_EQ(play(first, 2), (std::vector<double>{}));
    EXPECT_EQ(play(fw::make_msg(demo::Series{{7}}, fw::Time{200}), 2), (std::vector<double>{7}));
    EXPECT_EQ(play(fw::make_msg(demo::Series{}, fw::Time{300}), 2), (std::vector<double>{}));
}

TEST(ResetBridge, answers_when_the_reply_is_there) {
    using std_srvs::srv::Trigger;
    ResetBridge block;
    fw::testing::FakeContext ctx("ResetBridge", "on_request");
    fw::testing::FakeRequest<Trigger> asked(Trigger::Request{}), second(Trigger::Request{});
    block.on_request(ctx, asked.request(), asked.responder());
    EXPECT_EQ(ctx.called<demo::Reset::Request>("reset").size(), 1u);
    block.on_request(ctx, second.request(), second.responder());  // while the first waits
    EXPECT_EQ(second.status(), fw::CallStatus::failed);
    EXPECT_EQ(second.error(), "a reset is under way");
    demo::Reset::Response cleared;
    cleared.cleared = 3;
    block.on_reset_reply(fw::testing::FakeReply<demo::Reset>(demo::Reset::Request{}, cleared));
    ASSERT_EQ(asked.status(), fw::CallStatus::ok);
    EXPECT_TRUE(asked.response().success);
    EXPECT_EQ(asked.response().message, "3 value(s) cleared");
}

TEST(ResetBridge, a_call_that_fails_fails_the_request) {
    using std_srvs::srv::Trigger;
    ResetBridge block;
    fw::testing::FakeContext ctx("ResetBridge", "on_request");
    for (int i = 0; i < 2; ++i) {  // and the next one is taken again
        fw::testing::FakeRequest<Trigger> asked(Trigger::Request{});
        block.on_request(ctx, asked.request(), asked.responder());
        block.on_reset_reply(fw::testing::FakeReply<demo::Reset>(demo::Reset::Request{}, fw::CallStatus::timeout));
        EXPECT_EQ(asked.status(), fw::CallStatus::failed);
    }
    EXPECT_EQ(ctx.called<demo::Reset::Request>("reset").size(), 2u);
}

TEST(stamp_sample, has_the_time_of_the_value) {
    demo::msg::Sample sample;
    stamp_sample(fw::make_msg(number(2.5), fw::Time{12'000'000'034}), sample);
    EXPECT_EQ(sample.header.stamp.sec, 12);
    EXPECT_EQ(sample.header.stamp.nanosec, 34u);
    EXPECT_DOUBLE_EQ(sample.value, 2.5);
}

TEST(check_range, reports_what_is_outside_and_when_it_is_over) {
    fw::testing::FakeContext ctx("check_range");
    for (double x : {1.5, 1.6, -1.6, -1.5}) check_range(ctx, number(x), demo::RangeParams{1.5});
    std::vector<fw::Health> health;
    for (const auto& r : ctx.reports()) health.push_back(r.health);
    using fw::Health;
    EXPECT_EQ(health, (std::vector{Health::ok, Health::degraded, Health::degraded, Health::ok}));
}
