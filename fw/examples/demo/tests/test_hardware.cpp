// The driver, the device and the tree's leaves, with fw's stand-ins for their contexts
#include "algorithms/beyond/beyond.cpp"
#include "algorithms/count/count.cpp"
#include "devices/SimMotor/SimMotor.cpp"
#include "drivers/SineSource/SineSource.cpp"

#include <gtest/gtest.h>

#include "fw/testing.hpp"

using std_msgs::msg::Float64;
using namespace std::chrono_literals;

namespace {
Float64 number(double x) {
    Float64 m;
    m.data = x;
    return m;
}
}  // namespace

TEST(SineSource, sends_its_samples_and_ends) {
    fw::testing::FakeDriverContext ctx("SineSource");
    ctx.set_params(demo::SineParams{2.0, 1.0, 4.0, 8});  // amplitude, frequency, rate, samples
    SineSource(ctx);
    const auto out = ctx.sent<Float64>("out");
    ASSERT_EQ(out.size(), 8u);
    for (std::size_t i = 0; i < out.size(); ++i)
        EXPECT_NEAR(out[i]->data, std::vector<double>({0, 2, 0, -2})[i % 4], 1e-12) << i;  // a quarter turn each
    EXPECT_TRUE(ctx.ended());
    EXPECT_EQ(ctx.elapsed(), 2s);  // 8 values at 4 Hz
}

TEST(SineSource, without_a_number_of_samples_runs_until_it_is_stopped) {
    fw::testing::FakeDriverContext ctx("SineSource");
    ctx.set_params(demo::SineParams{1.0, 1.0, 100.0, 0});
    ctx.stop_at(1s);
    SineSource(ctx);
    EXPECT_NEAR(static_cast<double>(ctx.sent<Float64>("out").size()), 100, 1);
    EXPECT_FALSE(ctx.ended());  // stopped, not at the end of its data
}

TEST(SimMotor, follows_its_command_within_its_time_constant) {
    SimMotor motor;
    motor.open(demo::MotorSpec{0.1, 1.5});
    fw::testing::FakeReadContext ctx("SimMotor", fw::Time{0});
    motor.read(ctx);
    motor.write_cmd(number(1.0));
    for (int i = 1; i <= 30; ++i) {  // every 10 ms
        ctx.next_read(fw::Time{i * 10'000'000});
        motor.read(ctx);
    }
    const auto speed = ctx.sent<Float64>("speed");
    ASSERT_EQ(speed.size(), 31u);
    EXPECT_DOUBLE_EQ(speed[0]->data, 0);
    EXPECT_NEAR(speed[10]->data, 1 - std::exp(-1), 1e-9);  // 100 ms: 63%
    EXPECT_NEAR(speed[30]->data, 1 - std::exp(-3), 1e-9);  // 300 ms: 95%
    motor.open(demo::MotorSpec{0.1, 1.5});                 // the next run starts at rest
    ctx.next_read(fw::Time{1'000'000'000});
    motor.read(ctx);
    EXPECT_DOUBLE_EQ(ctx.sent<Float64>("speed").back()->data, 0);
}

TEST(beyond, a_side_of_the_limit) {
    using fw::bt::Status;
    EXPECT_EQ(beyond(number(0.6), 0.5, demo::Side::ABOVE), Status::SUCCESS);
    EXPECT_EQ(beyond(number(0.5), 0.5, demo::Side::ABOVE), Status::FAILURE);  // the limit itself is neither
    EXPECT_EQ(beyond(number(0.5), 0.5, demo::Side::BELOW), Status::FAILURE);
    EXPECT_EQ(beyond(number(0.4), 0.5, demo::Side::BELOW), Status::SUCCESS);
}

TEST(count, counts_its_ticks) {
    fw::InOut<std::int32_t> n;  // no value yet
    Float64 total;
    for (int i = 1; i <= 3; ++i) {
        EXPECT_EQ(count(n, total), fw::bt::Status::SUCCESS);
        EXPECT_DOUBLE_EQ(total.data, i);
    }
    EXPECT_EQ(*n, 3);
}
