// FW_REGISTER_ALGORITHM_CLASS: declared handlers (ON / ON_PERIOD / ON_EOS / lifecycle), USES / EMITS
// resolution, and the single-handler operator() shorthand.

#include <string>
#include <vector>

#include "check.hpp"
#include "fw/fw.hpp"

namespace {

struct Estimator {
    int calls_imu = 0;
    double last = 0;

    void on_imu(const int& imu, const double& gain, fw::Optional<double>& pose) {
        ++calls_imu;
        last = imu * gain;
        pose = last;
    }
    void on_gnss(const int& gnss, fw::Optional<const double&> gain, double& pose, int& status) {
        pose = gnss * (gain ? *gain : 1.0);
        status = 1;
    }
    void on_timer(int& status) { status = 2; }
    void on_eos(fw::Optional<double>& pose) { pose = last; }
    void on_activate() { calls_imu = 0; }
};

struct Accumulate {
    int sum = 0;
    void operator()(const int& x, const int& offset, int& total) {
        sum += x;
        total = sum + offset;
    }
    void reset() { sum = 0; }
};

}  // namespace

FW_REGISTER_ALGORITHM_CLASS(Estimator, INPUTS(("gain", double, latest)), OUTPUTS(("pose", double), ("status", int)),
                            ON(("imu", int, trigger, QUEUE(8, drop_newest)), &Estimator::on_imu,
                               MAX_WAIT(fw::unbounded), USES("gain"), EMITS("pose")),
                            ON(("gnss", int, trigger), &Estimator::on_gnss, USES("gain"), EMITS("pose", "status")),
                            ON_PERIOD(33ms, &Estimator::on_timer, EMITS("status")),
                            ON_EOS(&Estimator::on_eos, EMITS("pose")), ON_ACTIVATE(&Estimator::on_activate));

FW_REGISTER_ALGORITHM_CLASS(Accumulate, INPUTS(("x", int, trigger), ("offset", int, latest, INIT(100))),
                            OUTPUTS(("total", int)), ON_CLEANUP(&Accumulate::reset));

namespace {

template <class T>
fw::AnyMsg make_any(T v, fw::Time stamp) {
    return fw::make_msg(std::move(v), stamp).any();
}

template <class T>
const T& value(const std::optional<fw::AnyMsg>& m) {
    return *static_cast<const T*>(m->data.get());
}

fw::Invocation make_inv(const fw::BlockDescriptor* d, fw::Time stamp) {
    fw::Invocation inv;
    inv.block = d;
    inv.stamp = stamp;
    inv.inputs.assign(d->inputs.size(), nullptr);
    inv.outputs.resize(d->outputs.size());
    return inv;
}

}  // namespace

TEST_CASE(declared_handlers_descriptor) {
    auto* d = fw::Registry::instance().find("Estimator");
    CHECK(d != nullptr);
    CHECK(fw::Registry::instance().errors().empty());
    // INPUTS first, then ON ports in declaration order
    CHECK(d->inputs.size() == 3);
    CHECK(d->inputs[0].name == "gain" && d->inputs[1].name == "imu" && d->inputs[2].name == "gnss");
    CHECK(d->inputs[1].queue && d->inputs[1].queue->depth == 8);
    CHECK(d->inputs[1].max_wait && d->inputs[1].max_wait->unbounded);
    CHECK(d->handlers.size() == 5);
    CHECK(d->data_handlers() == 3);

    const auto& imu = d->handlers[0];
    CHECK(imu.name == "on_imu" && imu.kind == fw::HandlerKind::data);
    CHECK(imu.trigger_ports == std::vector<std::size_t>{1});
    CHECK(imu.uses.size() == 1 && imu.uses[0].input == 0 && !imu.uses[0].optional);
    CHECK(imu.emits == std::vector<std::size_t>{0});

    const auto& gnss = d->handlers[1];
    CHECK(gnss.trigger_ports == std::vector<std::size_t>{2});
    CHECK(gnss.uses.size() == 1 && gnss.uses[0].optional);  // fw::Optional<const double&>
    CHECK((gnss.emits == std::vector<std::size_t>{0, 1}));

    const auto& timer = d->handlers[2];
    CHECK(timer.kind == fw::HandlerKind::period && timer.period &&
          timer.period->period == std::chrono::milliseconds(33));
    CHECK(timer.uses.empty() && timer.emits == std::vector<std::size_t>{1});

    CHECK(d->handlers[3].kind == fw::HandlerKind::eos);
    CHECK(d->lifecycle(fw::HandlerKind::activate) == &d->handlers[4]);
    CHECK(d->lifecycle(fw::HandlerKind::configure) == nullptr);
}

TEST_CASE(declared_handlers_invoke) {
    auto* d = fw::Registry::instance().find("Estimator");
    auto inst = d->create();
    auto gain = make_any(2.0, fw::Time{});
    auto imu = make_any(5, fw::Time{7});

    auto inv = make_inv(d, fw::Time{7});
    inv.inputs[0] = &gain;
    inv.inputs[1] = &imu;
    inst->invoke(0, inv);
    CHECK(inv.outputs[0] && value<double>(inv.outputs[0]) == 10.0);
    CHECK(!inv.outputs[1]);  // on_imu does not EMITS status

    auto gnss = make_any(3, fw::Time{9});
    auto inv2 = make_inv(d, fw::Time{9});
    inv2.inputs[2] = &gnss;  // gain absent: optional
    inst->invoke(1, inv2);
    CHECK(value<double>(inv2.outputs[0]) == 3.0 && value<int>(inv2.outputs[1]) == 1);

    auto inv3 = make_inv(d, fw::Time{11});
    inst->invoke(3, inv3);  // on_eos
    CHECK(value<double>(inv3.outputs[0]) == 10.0);
}

TEST_CASE(class_shorthand_is_one_handler) {
    auto* d = fw::Registry::instance().find("Accumulate");
    CHECK(d != nullptr);
    CHECK(d->handlers.size() == 2 && d->data_handlers() == 1);
    CHECK(d->handlers[0].name == "operator()");
    CHECK(d->handlers[0].trigger_ports == std::vector<std::size_t>{0});
    CHECK(d->handlers[0].uses.size() == 1 && d->handlers[0].uses[0].input == 1);
    CHECK(d->handlers[1].kind == fw::HandlerKind::cleanup);

    auto inst = d->create();
    auto x = make_any(1, fw::Time{});
    auto off = *d->inputs[1].init;
    auto inv = make_inv(d, fw::Time{});
    inv.inputs = {&x, &off};
    inst->invoke(0, inv);
    inst->invoke(0, inv);
    CHECK(value<int>(inv.outputs[0]) == 102);  // state kept between calls
}

int main() { return fwtest::run_all(); }
