// BT algorithms: FW_REGISTER_BT_*, ON_TICK / ON_START / ON_RUNNING / ON_HALTED, fw::bt::Status,
// fw::InOut<T>, FW_ENUM and the literal table.

#include <stdexcept>
#include <string>
#include <vector>

#include "check.hpp"
#include "fw/fw.hpp"
#include "fw/manifest.hpp"

namespace bttest {
enum class Mode { IDLE_, TRACK, LOST };
enum class Left { A };
enum class Right { B };
struct Gains {
    double kp = 1.0;
    double ki = 0.0;
};
struct Opaque {
    int x = 0;
};
}  // namespace bttest

FW_ENUM(bttest::Mode, "bttest/Mode", IDLE_, TRACK, LOST)
FW_PARAMS(bttest::Gains, FIELD(kp), FIELD(ki, DEFAULT(0.0)))
FW_REGISTER_TYPE(bttest::Opaque, "bttest/Opaque")

namespace {

using fw::bt::Status;

// SyncAction as a function: INPUTS, then OUTPUTS, positional
Status bt_scale(const int& x, fw::Optional<const double&> gain, int& out) {
    out = static_cast<int>(x * (gain ? *gain : 2.0));
    return out > 100 ? Status::FAILURE : Status::SUCCESS;  // the output is written either way
}

Status bt_is_positive(const int& x) { return x > 0 ? Status::SUCCESS : Status::FAILURE; }

// Stateful action
struct MoveTo {
    int remaining = 0;
    int halts = 0;
    Status start(const int& goal, int& cmd) {
        remaining = goal;
        cmd = goal;
        return remaining > 0 ? Status::RUNNING : Status::SUCCESS;
    }
    Status running(fw::Optional<int>& cmd) {
        if (--remaining > 0) return Status::RUNNING;
        cmd = 0;
        return Status::SUCCESS;
    }
    void halted(fw::Optional<const int&> goal, int& cmd) {  // called even when goal has no value
        ++halts;
        cmd = goal ? -*goal : -1;
    }
    void configure() {}
};

// InOut ports
struct Counter {
    bool clear = false;
    bool fail = false;
    Status tick(fw::InOut<int>& count, fw::InOut<bttest::Mode>& mode) {
        if (fail) {
            if (count.has_value()) *count += 1000;  // modified in place, then thrown
            throw std::runtime_error("boom");
        }
        if (clear) {
            count.reset();
            return Status::SUCCESS;
        }
        if (count) *count += 1;
        else count.emplace(1);
        (void)mode;  // left as it is
        return Status::SUCCESS;
    }
};

struct HasMode {
    Status tick(const bttest::Mode& m) { return m == bttest::Mode::TRACK ? Status::SUCCESS : Status::FAILURE; }
};

Status bt_queue(const int&) { return Status::SUCCESS; }

Status bt_same_a() { return Status::SUCCESS; }
Status bt_same_b() { return Status::SUCCESS; }

}  // namespace

// A macro's text is one line to the compiler. Two files written alike have their registrations on the same line too,
// and a test's source includes both
#define ON_ONE_LINE                         \
    FW_ENUM(bttest::Left, "bttest/Left", A) \
    FW_ENUM(bttest::Right, "bttest/Right", B) FW_REGISTER_BT_ACTION(bt_same_a) FW_REGISTER_BT_ACTION(bt_same_b)
ON_ONE_LINE

FW_REGISTER_BT_ACTION(bt_scale, INPUTS(("x", int, latest), ("gain", double, latest)), OUTPUTS(("out", int)));
FW_REGISTER_BT_CONDITION(bt_is_positive, INPUTS(("x", int, latest)));
FW_REGISTER_BT_ACTION_CLASS(MoveTo, INPUTS(("goal", int, latest)), OUTPUTS(("cmd", int)), OPTIONS(THREADS(4)),
                            ON_START(&MoveTo::start, USES("goal"), EMITS("cmd")),
                            ON_RUNNING(&MoveTo::running, EMITS("cmd")),
                            ON_HALTED(&MoveTo::halted, USES("goal"), EMITS("cmd")), ON_CONFIGURE(&MoveTo::configure));
FW_REGISTER_BT_ACTION_CLASS(Counter, INPUTS(("count", int, inout), ("mode", bttest::Mode, inout)),
                            ON_TICK(&Counter::tick, USES("count", "mode")));
FW_REGISTER_BT_CONDITION_CLASS(HasMode, INPUTS(("mode", bttest::Mode, latest)), ON_TICK(&HasMode::tick, USES("mode")));
FW_REGISTER_BT_CONDITION(bt_queue, INPUTS(("q", int, latest, QUEUE(4, drop_oldest))));

namespace {

template <class T>
fw::AnyMsg make_any(T v, fw::Time stamp = fw::Time{}) {
    return fw::make_msg(std::move(v), stamp).any();
}

template <class T>
const T& value(const std::optional<fw::AnyMsg>& m) {
    return *static_cast<const T*>(m->data.get());
}

fw::Invocation make_inv(const fw::BlockDescriptor* d, fw::Time stamp = fw::Time{}) {
    fw::Invocation inv;
    inv.block = d;
    inv.stamp = stamp;
    inv.inputs.assign(d->inputs.size(), nullptr);
    inv.outputs.resize(d->outputs.size());
    return inv;
}

const fw::BlockDescriptor& find(const char* name) {
    const auto* d = fw::Registry::instance().find(name);
    if (!d) {
        std::printf("  block '%s' is not registered\n", name);
        std::abort();
    }
    return *d;
}

fw::ParamNode scalar(std::string s, bool quoted = false) {
    fw::ParamNode n;
    n.kind = fw::ParamNode::Kind::scalar;
    n.scalar = std::move(s);
    n.quoted = quoted;
    n.line = 3;
    n.column = 7;
    return n;
}

bool has(const std::vector<std::string>& v, const std::string& part) {
    for (const auto& s : v)
        if (s.find(part) != std::string::npos) return true;
    return false;
}

}  // namespace

TEST_CASE(registration_errors) {
    // Only the QUEUE on bt_queue's port: a tree leaf reads keys, which keep the latest value
    const auto errors = fw::Registry::instance().errors();
    CHECK(errors.size() == 1);
    CHECK(has(errors, "BT algorithm 'bt_queue': QUEUE on port 'q' does not apply"));
}

TEST_CASE(action_function_descriptor) {
    const auto& d = find("bt_scale");
    CHECK(d.kind == fw::BlockKind::algorithm);
    CHECK(d.bt_kind == fw::BtKind::action);
    CHECK(d.inputs.size() == 2 && d.outputs.size() == 1);
    CHECK(d.inputs[0].trigger == fw::Trigger::latest && !d.inputs[0].inout);
    CHECK(d.handlers.size() == 1);
    const auto& h = d.handlers[0];
    CHECK(h.kind == fw::HandlerKind::bt_tick);
    CHECK(h.name == "bt_scale");
    CHECK(h.trigger_ports.empty());
    CHECK(h.uses.size() == 2 && h.uses[0].input == 0 && !h.uses[0].optional && h.uses[1].optional);
    CHECK(h.emits == std::vector<std::size_t>{0});
    CHECK(d.data_handlers() == 0);  // the scheduler never calls a tree leaf
}

TEST_CASE(action_function_invoke) {
    const auto& d = find("bt_scale");
    auto inst = d.create();
    auto x = make_any(10, fw::Time{5000000000});
    auto inv = make_inv(&d, fw::Time{5000000000});
    inv.inputs = {&x, nullptr};
    inst->invoke(0, inv);
    CHECK(inv.status == Status::SUCCESS);
    CHECK(value<int>(inv.outputs[0]) == 20);
    CHECK(inv.outputs[0]->stamp == fw::Time{5000000000});

    auto big = make_any(60);
    auto inv2 = make_inv(&d);
    inv2.inputs = {&big, nullptr};
    inst->invoke(0, inv2);
    CHECK(inv2.status == Status::FAILURE);
    CHECK(value<int>(inv2.outputs[0]) == 120);  // written whatever the status (BT.CPP setOutput)
}

TEST_CASE(condition_function) {
    const auto& d = find("bt_is_positive");
    CHECK(d.bt_kind == fw::BtKind::condition);
    CHECK(d.outputs.empty());
    auto inst = d.create();
    auto x = make_any(-3);
    auto inv = make_inv(&d);
    inv.inputs = {&x};
    inst->invoke(0, inv);
    CHECK(inv.status == Status::FAILURE);
}

TEST_CASE(stateful_action) {
    const auto& d = find("MoveTo");
    CHECK(d.bt_kind == fw::BtKind::stateful);
    CHECK(d.options.threads == 4);
    CHECK(d.handlers.size() == 4);
    CHECK(d.handlers[0].kind == fw::HandlerKind::bt_start && d.handlers[0].name == "start");
    CHECK(d.handlers[1].kind == fw::HandlerKind::bt_running && d.handlers[1].uses.empty());
    CHECK(d.handlers[2].kind == fw::HandlerKind::bt_halted && d.handlers[2].emits == std::vector<std::size_t>{0});
    CHECK(d.handlers[2].uses.size() == 1 && d.handlers[2].uses[0].input == 0 && d.handlers[2].uses[0].optional);
    CHECK(d.handlers[3].kind == fw::HandlerKind::configure);

    auto inst = d.create();
    auto goal = make_any(2);
    auto start = make_inv(&d);
    start.inputs = {&goal};
    inst->invoke(0, start);
    CHECK(start.status == Status::RUNNING && value<int>(start.outputs[0]) == 2);

    auto run = make_inv(&d);
    inst->invoke(1, run);
    CHECK(run.status == Status::RUNNING && !run.outputs[0]);  // Optional output left empty
    auto run2 = make_inv(&d);
    inst->invoke(1, run2);
    CHECK(run2.status == Status::SUCCESS && value<int>(run2.outputs[0]) == 0);

    auto halt = make_inv(&d);  // goal has no value
    halt.status = Status::RUNNING;
    inst->invoke(2, halt);
    CHECK(halt.status == Status::RUNNING);  // halted returns nothing: the status is left alone
    CHECK(value<int>(halt.outputs[0]) == -1);
    auto halt2 = make_inv(&d);
    halt2.inputs = {&goal};
    inst->invoke(2, halt2);
    CHECK(value<int>(halt2.outputs[0]) == -2);
}

TEST_CASE(inout_ports) {
    const auto& d = find("Counter");
    CHECK(d.bt_kind == fw::BtKind::action);
    CHECK(d.inputs.size() == 2 && d.inputs[0].inout && d.inputs[0].trigger == fw::Trigger::latest);
    CHECK(d.handlers[0].uses.size() == 2 && d.handlers[0].uses[0].optional);  // called with no value too
    auto inst = d.create();

    // No value: emplace writes the key; the untouched one writes nothing
    {
        auto inv = make_inv(&d, fw::Time{1000000000});
        inst->invoke(0, inv);
        CHECK(inv.status == Status::SUCCESS);
        CHECK(inv.inout.size() == 1 && inv.inout[0].input == 0 && inv.inout[0].value);
        CHECK(*static_cast<const int*>(inv.inout[0].value->data.get()) == 1);
        CHECK(inv.inout[0].value->stamp == fw::Time{1000000000});
        CHECK(inv.inout[0].value->type == fw::type_id<int>());
    }
    // The key is the only holder: modified in place
    {
        auto key = make_any(41);
        const void* before = key.data.get();
        auto mode = make_any(bttest::Mode::LOST);
        auto inv = make_inv(&d);
        inv.inputs = {&key, &mode};
        inst->invoke(0, inv);
        CHECK(inv.inout.size() == 2);
        CHECK(inv.inout[0].value && inv.inout[0].value->data.get() == before);
        CHECK(*static_cast<const int*>(before) == 42);
        // mode: unchanged, still written back (its write count goes up)
        CHECK(inv.inout[1].input == 1 && inv.inout[1].value);
        CHECK(*static_cast<const bttest::Mode*>(inv.inout[1].value->data.get()) == bttest::Mode::LOST);
    }
    // Held elsewhere too (sent, tapped): the handler gets a copy
    {
        auto key = make_any(7);
        auto other = key;  // another holder
        auto inv = make_inv(&d);
        inv.inputs = {&key, nullptr};
        inst->invoke(0, inv);
        CHECK(*static_cast<const int*>(other.data.get()) == 7);
        CHECK(inv.inout.size() == 1 && *static_cast<const int*>(inv.inout[0].value->data.get()) == 8);
        CHECK(inv.inout[0].value->data.get() != other.data.get());
    }
}

TEST_CASE(inout_reset_and_throw) {
    const auto& d = find("Counter");
    // Drive the handler on an object of our own, to set its flags
    auto thunks = std::static_pointer_cast<const std::vector<fw::detail::Thunk>>(d.thunks);
    Counter c;

    c.clear = true;
    auto key = make_any(5);
    auto inv = make_inv(&d);
    inv.inputs = {&key, nullptr};
    (*thunks)[0](&c, inv);
    CHECK(inv.status == Status::SUCCESS);
    CHECK(inv.inout.size() == 1 && inv.inout[0].input == 0 && !inv.inout[0].value);  // cleared

    c.clear = false;
    c.fail = true;
    auto key2 = make_any(5);
    auto inv2 = make_inv(&d);
    inv2.inputs = {&key2, nullptr};
    bool threw = false;
    try {
        (*thunks)[0](&c, inv2);
    } catch (const std::runtime_error&) { threw = true; }
    CHECK(threw);
    CHECK(inv2.status == Status::IDLE);  // nothing is set when the handler throws
    CHECK(inv2.inout.empty());
}

TEST_CASE(enums) {
    const auto* e = fw::Registry::instance().find_enum("bttest/Mode");
    CHECK(e != nullptr);
    if (!e) return;
    CHECK(e->values.size() == 3 && e->values[1].first == "TRACK" && e->values[1].second == 1);
    CHECK(fw::type_id<bttest::Mode>() == "bttest/Mode");
    CHECK(fw::Registry::instance().find_enum("fw/int32") == nullptr);

    const auto form = fw::literal_form("bttest/Mode", nullptr);
    CHECK(form.literal && form.variable);
    fw::ParamDecoder dec("trees/t.tree.yaml");
    auto v = fw::decode_literal("bttest/Mode", nullptr, scalar("LOST"), dec);
    CHECK(v && *static_cast<const bttest::Mode*>(v.get()) == bttest::Mode::LOST);
    CHECK(fw::literal_text("bttest/Mode", nullptr, v.get()) == "LOST");
    auto w = fw::decode_literal("bttest/Mode", nullptr, scalar("LOST"), dec);
    auto t = fw::decode_literal("bttest/Mode", nullptr, scalar("TRACK"), dec);
    CHECK(fw::literal_equal("bttest/Mode", v.get(), w.get()));
    CHECK(!fw::literal_equal("bttest/Mode", v.get(), t.get()));
    CHECK(dec.errors().empty());

    CHECK(!fw::decode_literal("bttest/Mode", nullptr, scalar("TRAK"), dec));
    CHECK(dec.errors().size() == 1);
    CHECK(has(dec.errors(), "trees/t.tree.yaml:3:7"));
    CHECK(has(dec.errors(), "'TRAK' is not a name of bttest/Mode (IDLE_, TRACK, LOST); did you mean 'TRACK'?"));

    // A condition reading an enum key
    const auto& d = find("HasMode");
    auto inst = d.create();
    auto m = make_any(bttest::Mode::TRACK);
    auto inv = make_inv(&d);
    inv.inputs = {&m};
    inst->invoke(0, inv);
    CHECK(inv.status == Status::SUCCESS);
}

TEST_CASE(registrations_on_the_same_line) {
    CHECK(fw::Registry::instance().find_enum("bttest/Left")->values.at(0).first == "A");
    CHECK(fw::Registry::instance().find_enum("bttest/Right")->values.at(0).first == "B");
    for (const char* name : {"bt_same_a", "bt_same_b"}) CHECK(fw::Registry::instance().find(name) != nullptr);
}

TEST_CASE(builtin_literals) {
    fw::ParamDecoder dec("t.tree.yaml");
    auto i = fw::decode_literal("fw/int32", nullptr, scalar("42"), dec);
    CHECK(i && *static_cast<const std::int32_t*>(i.get()) == 42);
    auto f = fw::decode_literal("fw/float64", nullptr, scalar("1.5"), dec);
    CHECK(f && *static_cast<const double*>(f.get()) == 1.5);
    auto b = fw::decode_literal("fw/bool", nullptr, scalar("true"), dec);
    CHECK(b && *static_cast<const bool*>(b.get()));
    auto s = fw::decode_literal("fw/string", nullptr, scalar("map_a", true), dec);
    CHECK(s && *static_cast<const std::string*>(s.get()) == "map_a");
    CHECK(dec.errors().empty());
    CHECK(fw::literal_text("fw/float64", nullptr, f.get()) == "1.5");
    CHECK(fw::literal_text("fw/bool", nullptr, b.get()) == "true");
    CHECK(fw::literal_equal("fw/int32", i.get(), i.get()));

    CHECK(!fw::decode_literal("fw/int32", nullptr, scalar("3000000000"), dec));  // out of range
    CHECK(!fw::decode_literal("fw/int32", nullptr, scalar("4", true), dec));     // a quoted number is a string
    CHECK(dec.errors().size() == 2);
    CHECK(fw::literal_form("fw/string", nullptr).variable);
}

TEST_CASE(params_and_opaque_literals) {
    const auto& schema = fw::params_schema<bttest::Gains>();
    const auto form = fw::literal_form(fw::type_id<bttest::Gains>(), &schema);
    CHECK(form.literal && !form.variable);  // a literal, not a Switch variable

    fw::ParamNode map;
    map.kind = fw::ParamNode::Kind::map;
    map.keys = {{"kp", 1, 1}};
    map.items = {scalar("2.5")};
    fw::ParamDecoder dec("t.tree.yaml");
    auto g = fw::decode_literal(fw::type_id<bttest::Gains>(), &schema, map, dec);
    CHECK(dec.errors().empty());
    CHECK(g && static_cast<const bttest::Gains*>(g.get())->kp == 2.5 &&
          static_cast<const bttest::Gains*>(g.get())->ki == 0.0);
    CHECK(!fw::literal_equal(fw::type_id<bttest::Gains>(), g.get(), g.get()));

    const auto none = fw::literal_form("bttest/Opaque", nullptr);
    CHECK(!none.literal && !none.variable);
    CHECK(!fw::decode_literal("bttest/Opaque", nullptr, scalar("3"), dec));
    CHECK(has(dec.errors(), "type bttest/Opaque has no literal form; connect the port to a key"));
}

TEST_CASE(bt_algorithm_not_in_graph) {
    fw::GraphSpec g;
    g.add("leaf", "bt_scale");
    auto r = fw::Container(g).validate();
    CHECK(has(r.errors, "'bt_scale' is a BT algorithm; it goes in a tree file"));
}

TEST_CASE(manifest_lists_bt_kind_and_enums) {
    fw::ManifestInput in;
    in.package = "bttest";
    in.libraries.push_back({"lib/bttest/libbttest.so", {"MoveTo", "Counter", "HasMode"}, {}});
    const auto j = fw::manifest_json(in);
    CHECK(j.find("\"bt_kind\": \"stateful\"") != std::string::npos);
    CHECK(j.find("\"bt_kind\": \"condition\"") != std::string::npos);
    CHECK(j.find("\"kind\": \"bt_halted\"") != std::string::npos);
    CHECK(j.find("\"inout\": true") != std::string::npos);
    CHECK(j.find("\"IDLE_\"") != std::string::npos && j.find("\"LOST\"") != std::string::npos);
}

int main() { return fwtest::run_all(); }
