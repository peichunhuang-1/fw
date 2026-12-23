// FW_REGISTER_ALGORITHM: descriptor contents and ownership semantics of the signature forms

#include <string>

#include "check.hpp"
#include "fw/fw.hpp"

// ---- Test type that counts copies / moves ----
struct Counted {
    static inline int copies = 0;
    static inline int moves = 0;
    int v = 0;
    Counted() = default;
    explicit Counted(int x) : v(x) {}
    Counted(const Counted& o) : v(o.v) { ++copies; }
    Counted(Counted&& o) noexcept : v(o.v) { ++moves; }
    Counted& operator=(const Counted& o) {
        v = o.v;
        ++copies;
        return *this;
    }
    Counted& operator=(Counted&& o) noexcept {
        v = o.v;
        ++moves;
        return *this;
    }
};
FW_REGISTER_TYPE(Counted, "test/Counted")

struct Pair {
    int a = 0;
    int b = 0;
};
FW_REGISTER_TYPE(Pair, "test/Pair")

namespace {

const Counted* g_seen = nullptr;
fw::Time g_seen_stamp;

// ---- Blocks under test ----
void detect(const Counted& img, const double& thresh, int& out) {
    g_seen = &img;
    out = img.v + static_cast<int>(thresh * 10);
}

void by_msg(Msg<Counted> m, int& out) {
    g_seen = m.get();
    g_seen_stamp = m.stamp();
    out = m->v;
}

void by_copy(Counted c, int& out) { out = c.v; }

void even_only(const int& x, fw::Optional<int>& out) {
    if (x % 2 == 0) out = x;
}

void forward(Msg<Counted> m, Msg<Counted>& out) { out = m; }

void restamp(const int& x, Msg<int>& out) { out = fw::make_msg(x, fw::Time{42}); }

void optional_latest(const int& x, fw::Optional<const double&> p, fw::Optional<Msg<double>> pm, double& out) {
    out = x + (p ? *p : -1.0) + (pm ? static_cast<double>(pm->stamp().ns) : 0.0);
}

void tick(fw::Optional<const int&> last, int& out) { out = last ? *last : -1; }

void imu_pass(const int& x, int& out) { out = x; }

void with_pair(const int& x, const Pair& p, int& out) { out = x + p.a + p.b; }

}  // namespace

FW_REGISTER_ALGORITHM(detect, INPUTS(("image", Counted, trigger), ("params", double, latest, INIT(0.5))),
                      OUTPUTS(("boxes", int)));

FW_REGISTER_ALGORITHM(by_msg, INPUTS(("image", Counted, trigger)), OUTPUTS(("v", int)));
FW_REGISTER_ALGORITHM(by_copy, INPUTS(("image", Counted, trigger)), OUTPUTS(("v", int)));
FW_REGISTER_ALGORITHM(even_only, INPUTS(("x", int, trigger)), OUTPUTS(("even", int)));
FW_REGISTER_ALGORITHM(forward, INPUTS(("in", Counted, trigger)), OUTPUTS(("out", Counted)));
FW_REGISTER_ALGORITHM(restamp, INPUTS(("x", int, trigger)), OUTPUTS(("out", int)));
FW_REGISTER_ALGORITHM(optional_latest, INPUTS(("x", int, trigger), ("p", double, latest), ("pm", double, latest)),
                      OUTPUTS(("out", double)));
FW_REGISTER_ALGORITHM(tick, INPUTS(("last", int, latest)), OUTPUTS(("out", int)), PERIOD(10ms, catchup),
                      OPTIONS(FW_REENTRANT, MAX_WAIT(fw::unbounded), THREADS(2)));
FW_REGISTER_ALGORITHM(imu_pass, INPUTS(("x", int, trigger, QUEUE(5, drop_newest), MAX_WAIT(20ms))),
                      OUTPUTS(("imu", int, STREAM(100))));
// INIT values may contain commas: the INIT(...) parentheses protect them
FW_REGISTER_ALGORITHM(with_pair, INPUTS(("x", int, trigger), ("p", Pair, latest, INIT(Pair{1, 2}))),
                      OUTPUTS(("out", int)));

namespace {

template <class T>
fw::AnyMsg make_any(T v, fw::Time stamp) {
    return fw::make_msg(std::move(v), stamp).any();
}

// Call once the way the scheduler would (no scheduler yet, so the test drives the descriptor directly)
struct Runner {
    const fw::BlockDescriptor* desc;
    std::unique_ptr<fw::BlockInstance> inst;
    explicit Runner(const char* name) : desc(fw::Registry::instance().find(name)), inst(desc->create()) {}

    fw::Invocation run(fw::Time stamp, std::vector<fw::AnyMsg*> inputs) {
        fw::Invocation inv;
        inv.block = desc;
        inv.stamp = stamp;
        inv.inputs = std::move(inputs);
        inv.outputs.resize(desc->outputs.size());
        inst->invoke(0, inv);
        return inv;
    }
};

template <class T>
const T& value(const std::optional<fw::AnyMsg>& m) {
    return *static_cast<const T*>(m->data.get());
}

}  // namespace

TEST_CASE(registry_has_all_blocks) {
    CHECK(fw::Registry::instance().errors().empty());
    std::size_t own = 0;
    for (const auto& n : fw::Registry::instance().names()) own += !fw::Registry::instance().find(n)->builtin;
    CHECK(own == 10);
}

TEST_CASE(descriptor_ports_and_policies) {
    auto* d = fw::Registry::instance().find("detect");
    CHECK(d != nullptr);
    CHECK(d->inputs.size() == 2 && d->outputs.size() == 1);
    CHECK(d->inputs[0].name == "image" && d->inputs[0].type == "test/Counted");
    CHECK(d->inputs[0].trigger == fw::Trigger::trigger);
    CHECK(d->inputs[1].trigger == fw::Trigger::latest);
    CHECK(d->inputs[1].init.has_value() && value<double>(d->inputs[1].init) == 0.5);
    CHECK(d->outputs[0].type == "fw/int32");
    CHECK(d->handlers.size() == 1 && d->handlers[0].trigger_ports == std::vector<std::size_t>{0});
    CHECK(!d->handlers[0].period);
    CHECK(fw::abi_mismatch(d->abi).empty());
}

TEST_CASE(descriptor_options) {
    auto* t = fw::Registry::instance().find("tick");
    CHECK(t->handlers[0].trigger_ports.empty());
    CHECK(t->handlers[0].period && t->handlers[0].period->period == std::chrono::milliseconds(10));
    CHECK(t->handlers[0].period->catchup);
    CHECK(t->options.reentrant && t->options.threads == 2);
    CHECK(t->options.max_wait && t->options.max_wait->unbounded);
    CHECK(t->handlers[0].uses.size() == 1 && t->handlers[0].uses[0].optional);

    auto* imu = fw::Registry::instance().find("imu_pass");
    CHECK(imu->inputs[0].queue && imu->inputs[0].queue->depth == 5);
    CHECK(imu->inputs[0].queue->policy == fw::QueuePolicy::drop_newest);
    CHECK(imu->inputs[0].max_wait && imu->inputs[0].max_wait->value == std::chrono::milliseconds(20));
    CHECK(imu->outputs[0].stream == std::size_t{100});
    CHECK(!fw::Registry::instance().find("by_msg")->inputs[0].queue);  // unset: resolved at load time

    auto* ev = fw::Registry::instance().find("even_only");
    CHECK(ev->handlers[0].emits == std::vector<std::size_t>{0});
}

TEST_CASE(borrow_is_zero_copy) {
    Runner r("detect");
    auto img = make_any(Counted(3), fw::Time{100});
    auto params = *r.desc->inputs[1].init;
    Counted::copies = 0;
    auto inv = r.run(fw::Time{100}, {&img, &params});
    CHECK(g_seen == img.data.get());
    CHECK(Counted::copies == 0);
    CHECK(value<int>(inv.outputs[0]) == 8);
    CHECK(inv.outputs[0]->stamp == fw::Time{100});  // inherits the trigger's stamp
}

TEST_CASE(msg_holds_reference_and_stamp) {
    Runner r("by_msg");
    auto img = make_any(Counted(7), fw::Time{5});
    Counted::copies = 0;
    r.run(fw::Time{5}, {&img});
    CHECK(g_seen == img.data.get());
    CHECK(g_seen_stamp == fw::Time{5});
    CHECK(Counted::copies == 0);
    CHECK(img.data.use_count() == 1);  // no reference left after the call
}

TEST_CASE(by_value_copies_when_shared) {
    Runner r("by_copy");
    auto img = make_any(Counted(9), fw::Time{});
    auto other_downstream = img;  // another downstream still holds it
    Counted::copies = 0;
    auto inv = r.run(fw::Time{}, {&img});
    CHECK(Counted::copies == 1);
    CHECK(value<int>(inv.outputs[0]) == 9);
    CHECK(static_cast<const Counted*>(other_downstream.data.get())->v == 9);
}

TEST_CASE(by_value_moves_when_sole_owner) {
    Runner r("by_copy");
    auto img = make_any(Counted(9), fw::Time{});
    Counted::copies = 0;
    auto inv = r.run(fw::Time{}, {&img});
    CHECK(Counted::copies == 0);
    CHECK(value<int>(inv.outputs[0]) == 9);
}

TEST_CASE(optional_output_skips) {
    Runner r("even_only");
    auto odd = make_any(3, fw::Time{});
    auto even = make_any(4, fw::Time{});
    CHECK(!r.run(fw::Time{}, {&odd}).outputs[0].has_value());
    auto inv = r.run(fw::Time{}, {&even});
    CHECK(inv.outputs[0].has_value() && value<int>(inv.outputs[0]) == 4);
}

TEST_CASE(forward_keeps_envelope) {
    Runner r("forward");
    auto in = make_any(Counted(1), fw::Time{77});
    auto inv = r.run(fw::Time{999}, {&in});
    CHECK(inv.outputs[0]->data.get() == in.data.get());  // same payload
    CHECK(inv.outputs[0]->stamp == fw::Time{77});        // keeps its envelope, does not inherit the trigger stamp
}

TEST_CASE(msg_output_overrides_stamp) {
    Runner r("restamp");
    auto in = make_any(5, fw::Time{1});
    auto inv = r.run(fw::Time{1}, {&in});
    CHECK(inv.outputs[0]->stamp == fw::Time{42});
}

TEST_CASE(optional_latest_inputs) {
    Runner r("optional_latest");
    auto x = make_any(1, fw::Time{});
    CHECK(value<double>(r.run(fw::Time{}, {&x, nullptr, nullptr}).outputs[0]) == 0.0);
    auto p = make_any(2.0, fw::Time{});
    auto pm = make_any(0.0, fw::Time{10});
    CHECK(value<double>(r.run(fw::Time{}, {&x, &p, &pm}).outputs[0]) == 13.0);
}

TEST_CASE(init_value_with_commas) {
    Runner r("with_pair");
    auto x = make_any(10, fw::Time{});
    auto p = *r.desc->inputs[1].init;
    CHECK(value<int>(r.run(fw::Time{}, {&x, &p}).outputs[0]) == 13);
}

int main() { return fwtest::run_all(); }
