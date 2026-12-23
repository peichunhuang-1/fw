#include "imu_blocks.hpp"

#include <cstdio>

struct ImuSample {
    double ax = 0;
};
struct Velocity {
    double vx = 0;
    int samples = 0;
};
FW_REGISTER_TYPE(ImuSample, "example/ImuSample")
FW_REGISTER_TYPE(Velocity, "example/Velocity")

namespace {

void fake_imu(fw::DriverContext& ctx) {
    fw::SystemClock clock;
    while (ctx.sleep_period(std::chrono::milliseconds(5))) {  // 200 Hz until deactivate
        ctx.emit("imu", ImuSample{1.0}, clock.now());         // constant 1 m/s^2
    }
}

class Integrator {
public:
    void on_imu(Msg<ImuSample> s) {
        if (last_.ns != 0) vx_ += s->ax * static_cast<double>(s.stamp().ns - last_.ns) * 1e-9;
        last_ = s.stamp();
        ++samples_;
    }
    void on_publish(fw::Optional<Velocity>& out) {
        if (samples_) out = Velocity{vx_, samples_};
    }
    void on_activate() { last_ = fw::Time{}; }  // avoid a huge dt after a pause

private:
    double vx_ = 0;
    int samples_ = 0;
    fw::Time last_;
};

void printer(Msg<Velocity> v) {
    std::printf("t=%.3f s  vx=%.3f m/s  (%d samples)\n", static_cast<double>(v.stamp().ns % 1000000000000) * 1e-9,
                v->vx, v->samples);
}

}  // namespace

FW_REGISTER_DRIVER(fake_imu, OUTPUTS(("imu", ImuSample, STREAM(400))));
FW_REGISTER_ALGORITHM_CLASS(Integrator, OUTPUTS(("velocity", Velocity)),
                            ON(("imu", ImuSample, trigger), &Integrator::on_imu),
                            ON_PERIOD(100ms, &Integrator::on_publish, EMITS("velocity")),
                            ON_ACTIVATE(&Integrator::on_activate));
FW_REGISTER_ALGORITHM(printer, INPUTS(("velocity", Velocity, trigger)));

fw::GraphSpec imu_graph() {
    fw::GraphSpec g;
    g.box("demo");
    g.add("imu", "fake_imu", "demo").add("integrator", "Integrator", "demo").add("printer", "printer", "demo");
    g.connect("imu.imu", "integrator.imu").connect("integrator.velocity", "printer.velocity");
    return g;
}
