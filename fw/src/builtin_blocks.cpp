// Built-in algorithms, compiled into libfw_core: the graph writes `algorithm: fw/Gate`. Their ports are generic:
// the type is the variable T until the graph resolves it (internal::resolve), and only the envelope passes through, so
// a forward is a pointer copy and keeps the original stamp. The basic operations read the data: their function is
// chosen once T is known (BlockDescriptor::specialize), so a wrong type is a load error and messages cost no dispatch.
#include <atomic>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>

#include "fw/call.hpp"
#include "fw/params.hpp"
#include "fw/registry.hpp"

namespace fw {
struct CompareParams {
    double value = 0;
};
}  // namespace fw

FW_PARAMS(fw::CompareParams, FIELD(value, DESC("what the input is compared with")))

namespace fw {

namespace {

InputPortDesc generic_in(std::string name, Trigger trigger) {
    InputPortDesc p;
    p.name = std::move(name);
    p.type = kTypeVar;
    p.generic = true;
    p.trigger = trigger;
    return p;
}

OutputPortDesc generic_out(std::string name) {
    OutputPortDesc p;
    p.name = std::move(name);
    p.type = kTypeVar;
    p.generic = true;
    return p;
}

InputPortDesc bool_in(std::string name, Trigger trigger) {
    InputPortDesc p;
    p.name = std::move(name);
    p.type = type_id<bool>();
    p.trigger = trigger;
    return p;
}

OutputPortDesc bool_out(std::string name) {
    OutputPortDesc p;
    p.name = std::move(name);
    p.type = type_id<bool>();
    return p;
}

InputPortDesc when_port(Trigger trigger) {
    auto p = bool_in("when", trigger);
    p.graph_init = trigger == Trigger::latest;  // init: { when: true }: INIT applies to latest ports
    return p;
}

bool when_value(const AnyMsg* m) { return *static_cast<const bool*>(m->data.get()); }

using Invoke = void (*)(std::size_t handler, Invocation& inv);

class Forwarder final : public BlockInstance {
public:
    explicit Forwarder(Invoke fn) : fn_(fn) {}
    void invoke(std::size_t handler, Invocation& inv) override { fn_(handler, inv); }

private:
    Invoke fn_;
};

std::function<std::unique_ptr<BlockInstance>()> forwarder(Invoke fn) {
    return [fn] { return std::make_unique<Forwarder>(fn); };
}

BlockDescriptor block(std::string name, Invoke fn) {
    BlockDescriptor d;
    d.name = std::move(name);
    d.builtin = true;
    d.create = forwarder(fn);
    return d;
}

HandlerDesc data_handler(std::string name, std::size_t trigger, std::vector<std::size_t> uses,
                         std::vector<std::size_t> emits) {
    HandlerDesc h;
    h.name = std::move(name);
    h.trigger_ports = {trigger};
    for (const auto u : uses) h.uses.push_back(UseDesc{u});
    h.emits = std::move(emits);
    return h;
}

void gate(std::size_t, Invocation& inv) {
    if (when_value(inv.inputs[1])) inv.outputs[0] = *inv.inputs[0];
}

void switch_(std::size_t, Invocation& inv) { inv.outputs[when_value(inv.inputs[1]) ? 0 : 1] = *inv.inputs[0]; }

void select(std::size_t, Invocation& inv) { inv.outputs[0] = *inv.inputs[when_value(inv.inputs[0]) ? 1 : 2]; }

void merge(std::size_t handler, Invocation& inv) { inv.outputs[0] = *inv.inputs[handler]; }

// ---- Basic operations: a (trigger), b (latest) of one numeric type; the output takes a's stamp ----

template <class T>
const T& value(const AnyMsg* m) {
    return *static_cast<const T*>(m->data.get());
}

template <class R>
void send(Invocation& inv, R v) {
    inv.outputs[0] = AnyMsg{type_id<R>(), inv.stamp, nullptr, std::make_shared<R>(v)};
}

// Integers calculate in their unsigned type: overflow wraps. Floats follow IEEE 754.
template <class T>
using Calc = typename std::conditional_t<std::is_integral_v<T>, std::make_unsigned<T>, std::common_type<T>>::type;

template <class T> struct Add {
    T operator()(T a, T b) const { return static_cast<T>(static_cast<Calc<T>>(a) + static_cast<Calc<T>>(b)); }
};
template <class T> struct Sub {
    T operator()(T a, T b) const { return static_cast<T>(static_cast<Calc<T>>(a) - static_cast<Calc<T>>(b)); }
};
template <class T> struct Mul {
    T operator()(T a, T b) const { return static_cast<T>(static_cast<Calc<T>>(a) * static_cast<Calc<T>>(b)); }
};
template <class T> struct FloatDiv {
    T operator()(T a, T b) const { return a / b; }
};

template <class T, template <class> class Op>
void binary(std::size_t, Invocation& inv) {
    send(inv, Op<T>{}(value<T>(inv.inputs[0]), value<T>(inv.inputs[1])));
}

template <template <class> class Op>
Invoke binary_for(TypeId t) {
    if (t == type_id<std::int32_t>()) return &binary<std::int32_t, Op>;
    if (t == type_id<std::int64_t>()) return &binary<std::int64_t, Op>;
    if (t == type_id<float>()) return &binary<float, Op>;
    if (t == type_id<double>()) return &binary<double, Op>;
    return nullptr;
}

std::string not_numeric(const BlockDescriptor& d) {
    return "its type T is " + std::string(d.inputs[0].type) + "; it takes fw/int32, fw/int64, fw/float32 or fw/float64";
}

template <template <class> class Op>
std::string numeric(BlockDescriptor& own, const std::string&) {
    const auto fn = binary_for<Op>(own.inputs[0].type);
    if (!fn) return not_numeric(own);
    own.create = forwarder(fn);
    return {};
}

// Integer division by zero has no value: no output, and degraded until a division succeeds again
template <class T>
class IntDiv final : public BlockInstance {
public:
    void invoke(std::size_t, Invocation& inv) override {
        const T a = value<T>(inv.inputs[0]), b = value<T>(inv.inputs[1]);
        if (b == 0) {
            if (!by_zero_.exchange(true)) inv.ctx->report(Health::degraded, "integer division by zero: no output");
            return;
        }
        if (by_zero_.exchange(false)) inv.ctx->report(Health::ok, {});
        send<T>(inv, b == -1 ? Sub<T>{}(T{0}, a) : a / b);  // the smallest value / -1 wraps, like the other operations
    }

private:
    std::atomic<bool> by_zero_{false};
};

template <class T>
std::function<std::unique_ptr<BlockInstance>()> int_div() {
    return [] { return std::make_unique<IntDiv<T>>(); };
}

std::string divide(BlockDescriptor& own, const std::string&) {
    const auto t = own.inputs[0].type;
    if (t == type_id<std::int32_t>()) own.create = int_div<std::int32_t>();
    else if (t == type_id<std::int64_t>()) own.create = int_div<std::int64_t>();
    else return numeric<FloatDiv>(own, {});
    return {};
}

// ---- fw/Compare: a against a parameter ----

enum class Order { less, equal, greater, unordered };

// Exact: an int64 does not fit a double, so a is not converted. Float32 widens to float64 without a change.
Order order(std::int64_t a, double k) {
    if (std::isnan(k)) return Order::unordered;
    if (k >= 0x1p63) return Order::less;
    if (k < -0x1p63) return Order::greater;
    const auto whole = static_cast<std::int64_t>(k);
    if (a != whole) return a < whole ? Order::less : Order::greater;
    const double rest = k - static_cast<double>(whole);  // what truncating k took away; exact
    return rest > 0 ? Order::less : rest < 0 ? Order::greater : Order::equal;
}
Order order(double a, double k) {
    return a < k ? Order::less : a > k ? Order::greater : a == k ? Order::equal : Order::unordered;
}

using OrderTest = bool (*)(Order);

OrderTest order_test(const std::string& op) {
    if (op == "lt") return [](Order o) { return o == Order::less; };
    if (op == "le") return [](Order o) { return o == Order::less || o == Order::equal; };
    if (op == "gt") return [](Order o) { return o == Order::greater; };
    if (op == "ge") return [](Order o) { return o == Order::greater || o == Order::equal; };
    if (op == "eq") return [](Order o) { return o == Order::equal; };
    if (op == "ne") return [](Order o) { return o != Order::equal; };
    return nullptr;
}

template <class T>
class Comparer final : public BlockInstance {
public:
    explicit Comparer(OrderTest test) : test_(test) {}
    void invoke(std::size_t, Invocation& inv) override {
        using Wide = std::conditional_t<std::is_integral_v<T>, std::int64_t, double>;
        send<bool>(inv,
                   test_(order(static_cast<Wide>(value<T>(inv.inputs[0])), value<CompareParams>(inv.inputs[1]).value)));
    }

private:
    OrderTest test_;
};

template <class T>
std::function<std::unique_ptr<BlockInstance>()> comparer(OrderTest test) {
    return [test] { return std::make_unique<Comparer<T>>(test); };
}

std::string compare(BlockDescriptor& own, const std::string& op) {
    const auto test = order_test(op);
    if (!test)
        return (op.empty() ? "needs op:" : "op: '" + op + "' is not") + std::string(" one of lt, le, gt, ge, eq, ne");
    const auto t = own.inputs[0].type;
    if (t == type_id<std::int32_t>()) own.create = comparer<std::int32_t>(test);
    else if (t == type_id<std::int64_t>()) own.create = comparer<std::int64_t>(test);
    else if (t == type_id<float>()) own.create = comparer<float>(test);
    else if (t == type_id<double>()) own.create = comparer<double>(test);
    else return not_numeric(own);
    return {};
}

// ---- Logic: bool ports, no variable ----

void and_(std::size_t, Invocation& inv) { send<bool>(inv, value<bool>(inv.inputs[0]) && value<bool>(inv.inputs[1])); }
void or_(std::size_t, Invocation& inv) { send<bool>(inv, value<bool>(inv.inputs[0]) || value<bool>(inv.inputs[1])); }
void not_(std::size_t, Invocation& inv) { send<bool>(inv, !value<bool>(inv.inputs[0])); }

void add_numeric(Registry& r, std::string name, OutputPortDesc out,
                 std::string (*specialize)(BlockDescriptor&, const std::string&)) {
    BlockDescriptor d;
    d.name = std::move(name);
    d.builtin = true;
    d.specialize = specialize;
    d.inputs = {generic_in("a", Trigger::trigger), generic_in("b", Trigger::latest)};
    d.outputs = {std::move(out)};
    d.handlers = {data_handler("on_a", 0, {1}, {0})};
    r.add(std::move(d));
}

bool register_builtin_blocks() {
    auto& r = Registry::instance();
    {
        auto d = block("fw/Gate", &gate);
        d.inputs = {generic_in("in", Trigger::trigger), when_port(Trigger::latest)};
        d.outputs = {generic_out("out")};
        d.handlers = {data_handler("on_in", 0, {1}, {0})};
        r.add(std::move(d));
    }
    {
        auto d = block("fw/Switch", &switch_);
        d.inputs = {generic_in("in", Trigger::trigger), when_port(Trigger::latest)};
        d.outputs = {generic_out("on_true"), generic_out("on_false")};
        d.handlers = {data_handler("on_in", 0, {1}, {0, 1})};
        r.add(std::move(d));
    }
    {
        auto d = block("fw/Select", &select);
        d.inputs = {when_port(Trigger::trigger), generic_in("a", Trigger::latest), generic_in("b", Trigger::latest)};
        d.outputs = {generic_out("out")};
        d.handlers = {data_handler("on_when", 0, {1, 2}, {0})};
        r.add(std::move(d));
    }
    {
        auto d = block("fw/Merge", &merge);
        d.inputs = {generic_in("a", Trigger::trigger), generic_in("b", Trigger::trigger)};
        d.outputs = {generic_out("out")};
        d.handlers = {data_handler("on_a", 0, {}, {0}), data_handler("on_b", 1, {}, {0})};
        r.add(std::move(d));
    }
    add_numeric(r, "fw/Add", generic_out("out"), &numeric<Add>);
    add_numeric(r, "fw/Sub", generic_out("out"), &numeric<Sub>);
    add_numeric(r, "fw/Mul", generic_out("out"), &numeric<Mul>);
    add_numeric(r, "fw/Div", generic_out("out"), &divide);
    add_numeric(r, "fw/Eq", bool_out("out"), &numeric<std::equal_to>);
    add_numeric(r, "fw/Ne", bool_out("out"), &numeric<std::not_equal_to>);
    add_numeric(r, "fw/Lt", bool_out("out"), &numeric<std::less>);
    add_numeric(r, "fw/Le", bool_out("out"), &numeric<std::less_equal>);
    add_numeric(r, "fw/Gt", bool_out("out"), &numeric<std::greater>);
    add_numeric(r, "fw/Ge", bool_out("out"), &numeric<std::greater_equal>);
    for (const auto& [name, fn] : {std::pair<const char*, Invoke>{"fw/And", &and_}, {"fw/Or", &or_}}) {
        auto d = block(name, fn);
        d.inputs = {bool_in("a", Trigger::trigger), bool_in("b", Trigger::latest)};
        d.outputs = {bool_out("out")};
        d.handlers = {data_handler("on_a", 0, {1}, {0})};
        r.add(std::move(d));
    }
    {
        auto d = block("fw/Not", &not_);
        d.inputs = {bool_in("a", Trigger::trigger)};
        d.outputs = {bool_out("out")};
        d.handlers = {data_handler("on_a", 0, {}, {0})};
        r.add(std::move(d));
    }
    {
        BlockDescriptor d;
        d.name = "fw/Compare";
        d.builtin = true;
        d.specialize = &compare;
        d.graph_op = true;
        InputPortDesc k;
        k.name = "k";
        k.type = type_id<CompareParams>();
        k.trigger = Trigger::latest;
        k.params = &params_schema<CompareParams>();
        d.inputs = {generic_in("a", Trigger::trigger), std::move(k)};
        d.outputs = {bool_out("out")};
        d.handlers = {data_handler("on_a", 0, {1}, {0})};
        r.add(std::move(d));
    }
    return true;
}

const bool registered = register_builtin_blocks();

}  // namespace

}  // namespace fw
