#pragma once

// Devices: a hardware connection, the only block that calls the hardware. A device is a class:
//   - each ON handler is what it writes: a trigger input whose value is sent to the hardware where it is emitted, at
//     once (on the writer's thread, in the same cycle of a group); only an actuator (a block with SAFE_STOP) writes one
//   - ON_READ is what it reads: it emits its OUTPUTS with ctx.emit, once a cycle in its group, outside one
//     on a thread of its own at the graph's period:, else its PERIOD
//   - ON_CONFIGURE opens the connection (it may USES its latest params), ON_CLEANUP closes it
// None of its calls overlap. While the graph replays or is a job it is not opened (no lifecycle, reads or writes),
// unless the graph says actuate: true; what is sent to it is counted as suppressed.
//
//   class WheelBus {
//     public:
//       void open(const BusParams& p);
//       void close();
//       void read(fw::ReadContext& ctx) { ctx.emit("speeds", bus_.speeds(), ctx.now()); }
//       void write(const MotorCommand& c) { bus_.send(c); }
//   };
//   FW_REGISTER_DEVICE(WheelBus,
//       INPUTS(("params", BusParams, latest)),
//       OUTPUTS(("speeds", WheelSpeeds)),
//       ON_READ(&WheelBus::read),
//       ON(("cmd", MotorCommand, trigger), &WheelBus::write),
//       ON_CONFIGURE(&WheelBus::open, USES("params")), ON_CLEANUP(&WheelBus::close),
//       PERIOD(std::chrono::milliseconds(10)));

#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include "fw/register.hpp"

namespace fw {

class ReadContext {
public:
    explicit ReadContext(Invocation& inv) : inv_(inv) {}

    // The time this read was due on the ROS clock (its cycle's start): a stamp for readings without a time of their own
    Time now() const { return inv_.stamp; }

    // One value per output per read; an output it does not emit sends nothing this time
    template <class T>
    void emit(std::string_view port, T value, Time stamp) {
        slot(port, type_id<T>()) = std::move(make_msg(std::move(value), stamp)).any();
    }
    // The same, for an existing message with its own envelope (zero copy)
    template <class T>
    void emit(std::string_view port, Msg<T> msg) {
        slot(port, type_id<T>()) = std::move(msg).any();
    }

    // Its data ended (a simulated device, a file): what it emitted in this call is sent, then it is not read again
    void eos() { inv_.eos = true; }

    // Reports the device's health, as fw::Context::report
    void report(Health h, std::string message) {
        if (inv_.ctx) inv_.ctx->report(h, std::move(message));
    }
    // What its handlers have thrown, as fw::Context::exceptions
    ExceptionCount exceptions() const { return inv_.ctx ? inv_.ctx->exceptions() : ExceptionCount{}; }

private:
    std::optional<AnyMsg>& slot(std::string_view port, TypeId type) {
        const auto& outs = inv_.block->outputs;
        for (std::size_t j = 0; j < outs.size(); ++j) {
            if (outs[j].name != port) continue;
            if (outs[j].type != type)
                throw std::invalid_argument("fw: device '" + inv_.block->name + "' emits " + std::string(type) +
                                            " on port '" + std::string(port) + "', declared as " +
                                            std::string(outs[j].type));
            if (inv_.outputs[j])
                throw std::logic_error("fw: device '" + inv_.block->name + "' emits on '" + std::string(port) +
                                       "' twice in one read; it sends one value per output per read");
            return inv_.outputs[j];
        }
        throw std::invalid_argument("fw: device '" + inv_.block->name + "' has no output port '" + std::string(port) +
                                    "'");
    }

    Invocation& inv_;
};

namespace detail {

template <class Fn, class... Os>
auto make_read(Fn fn, const char* fn_name, Os...) {
    static_assert(count_inst<Emits, Os...> == 0, "fw: ON_READ emits with ctx.emit: it takes no EMITS");
    static_assert(count_inst<Uses, Os...> <= 1, "fw: USES may appear at most once per handler");
    static_assert(count_same<MaxWaitOpt, Os...> == 0 && count_same<catchup_t, Os...> == 0,
                  "fw: ON_READ takes only USES");
    return ReadClause<Fn, typename first_inst<Uses, Os...>::type>{fn, fn_name};
}

template <class C, class... Rest>
const auto& read_clause(const C& c, const Rest&... rest) {
    if constexpr (is_read<C>::value) return c;
    else return read_clause(rest...);
}

// The parameters after fw::ReadContext&
template <class Params> struct strip_read {
    using type = Params;
    static constexpr bool ok = false;
};
template <class... A> struct strip_read<std::tuple<ReadContext&, A...>> {
    using type = std::tuple<A...>;
    static constexpr bool ok = true;
};

template <class Fn> struct read_params {
    using sig = fn_sig<Fn>;
    static_assert(sig::valid, "fw: ON_READ takes a member function of the device's class");
    static_assert(std::is_void_v<typename sig::ret>, "fw: ON_READ returns void; it emits with ctx.emit");
    using SP = strip_read<typename sig::params>;
    static_assert(SP::ok, "fw: ON_READ takes fw::ReadContext& first");
    using type = typename SP::type;
};
template <class InputList, class OutputList, class Srcs, class Fn>
using read_binder_t = Binder<InputList, OutputList, typename read_params<Fn>::type, Srcs>;

template <class InputList, class OutputList, class Srcs, class Fn>
Thunk make_read_thunk(Fn fn) {
    using B = read_binder_t<InputList, OutputList, Srcs, Fn>;
    static_assert(B::check());
    if constexpr (!B::count_ok) {
        return Thunk{};
    } else {
        using Cls = typename fn_sig<Fn>::cls;
        return [fn](void* o, Invocation& inv) {
            ReadContext rc(inv);
            B::call([&](auto&&... a) { (static_cast<Cls*>(o)->*fn)(rc, std::forward<decltype(a)>(a)...); }, inv);
        };
    }
}

template <class C> struct no_emits : std::is_same<typename emits_t<C>::type, Emits<>> {};

template <class Cls, class... Cs>
BlockDescriptor build_device(const char* name, const Cs&... cs) {
    static_assert(std::is_class_v<Cls>, "fw: FW_REGISTER_DEVICE needs a class: a device holds its connection");
    static_assert(count_inst<InputsClause, Cs...> <= 1 && count_inst<OutputsClause, Cs...> <= 1 &&
                      count_inst<PeriodClause, Cs...> <= 1,
                  "fw: INPUTS, OUTPUTS and PERIOD may each appear at most once");
    static_assert(
        count_if<is_on_sync, Cs...> + count_if<is_sync_timeout, Cs...> + count_if<is_on_period, Cs...> +
                count_if<is_on_eos, Cs...> + count_if<is_calls, Cs...> + count_if<is_serves, Cs...> +
                count_if<is_bt, Cs...> + count_if<is_safe_stop, Cs...> + count_if<is_emergency, Cs...> +
                count_if<is_watchdog, Cs...> + count_inst<ParamsClause, Cs...> + count_inst<OptionsClause, Cs...> +
                count_inst<ResourcesClause, Cs...> + count_same<PrefixClause, Cs...> +
                count_inst<FileChangedClause, Cs...> ==
            0,
        "fw: a device takes INPUTS (latest: its parameters), OUTPUTS and ON_READ (what it reads), ON (what it "
        "writes), PERIOD and ON_CONFIGURE / ON_ACTIVATE / ON_DEACTIVATE / ON_CLEANUP; SAFE_STOP, "
        "WATCHDOG and ON_EMERGENCY belong to the actuator that writes it");
    static_assert(count_if<is_read, Cs...> <= 1, "fw: ON_READ may appear at most once");
    static_assert(count_if<is_read, Cs...> + count_if<is_on, Cs...> > 0,
                  "fw: a device reads (OUTPUTS and ON_READ), writes (ON), or both");
    static_assert((no_emits<Cs>::value && ...),
                  "fw: a device's ON handlers write the hardware and take no EMITS; what it reads comes from ON_READ");

    auto ins = get_clause<InputsClause>(cs...);
    auto outs = get_clause<OutputsClause>(cs...);
    using DeclIns = typename ports_of<decltype(ins)>::type;
    using OnPorts = typename on_ports<Cs...>::type;
    using InputList = typename tconcat<DeclIns, OnPorts>::type;
    using OutputList = typename ports_of<decltype(outs)>::type;
    constexpr std::size_t NI = tlen<DeclIns>::value;
    constexpr std::size_t NO = tlen<OutputList>::value;
    constexpr bool reads = count_if<is_read, Cs...> == 1;
    static_assert(reads == (NO > 0), "fw: a device with OUTPUTS reads them in ON_READ, and ON_READ needs OUTPUTS");
    static_assert(count_policy<trigger_t, DeclIns>::value == 0 && count_policy<sync_t, DeclIns>::value == 0 &&
                      count_policy<inout_t, DeclIns>::value == 0,
                  "fw: a device's INPUTS are latest (its parameters); what it writes is declared with ON");
    static_assert(count_policy<sync_t, OnPorts>::value == 0 && count_policy<latest_t, OnPorts>::value == 0,
                  "fw: what a device writes is a trigger port");
    static_assert(count_inst<PeriodClause, Cs...> == 0 || reads,
                  "fw: PERIOD is how often a device reads; it needs ON_READ");
    static_assert(names_unique<typename tconcat<InputList, OutputList>::type>::value,
                  "fw: port names (inputs and outputs) must be unique within a block");
    static_assert(all_latest_used<DeclIns, Cs...>::value,
                  "fw: a latest port in INPUTS is not used by any handler; add it to a USES or remove it");
    static_assert(std::is_default_constructible_v<Cls>, "fw: block classes must be default constructible");

    BlockDescriptor d;
    d.name = name;
    d.kind = BlockKind::device;
    d.inputs = in_descs(ins.ports, std::make_index_sequence<NI>{});
    d.outputs = out_descs(outs.ports, std::make_index_sequence<NO>{});
    for (const auto& o : d.outputs)
        if (o.guaranteed)
            Registry::instance().add_error("device '" + std::string(name) + "': GUARANTEED on output '" + o.name +
                                           "' belongs to filesystem plugins");
    auto thunks = std::make_shared<std::vector<Thunk>>();

    if constexpr (reads) {  // handler 0 (BlockDescriptor::device_reads)
        HandlerDesc h;
        h.kind = HandlerKind::period;
        if constexpr (count_inst<PeriodClause, Cs...> == 1) {
            h.period = get_clause<PeriodClause>(cs...).spec;
            if (h.period->catchup)
                Registry::instance().add_error(
                    "device '" + std::string(name) +
                    "': PERIOD has no catchup: a reading is taken now, a missed one is gone");
            if (h.period->period <= Duration::zero())
                Registry::instance().add_error("device '" + std::string(name) + "': PERIOD must be greater than 0");
        }
        for (std::size_t j = 0; j < NO; ++j) h.emits.push_back(j);
        const auto& rc = read_clause(cs...);
        using U = typename uses_t<std::decay_t<decltype(rc)>>::type;
        using RU = resolve_uses<InputList, tlist<>, tlist<>, U>;
        static_assert(RU::all_found, "fw: USES names a port that does not exist in this block");
        static_assert(RU::all_latest, "fw: USES may name only latest ports");
        static_assert(std::is_same_v<typename fn_sig<decltype(rc.fn)>::cls, Cls>,
                      "fw: ON_READ takes a member function of the registered class");
        using Fn = decltype(rc.fn);
        h.uses = use_list<typename RU::srcs>::template get<read_binder_t<InputList, OutputList, typename RU::srcs, Fn>>(
            0);
        thunks->push_back(make_read_thunk<InputList, OutputList, typename RU::srcs>(rc.fn));
        h.name = short_name(rc.fn_name);
        d.handlers.push_back(std::move(h));
    }
    // ON (its writes) and lifecycle callbacks, after ON_READ
    add_all_declared<Cls, InputList, OutputList, tlist<>, tlist<>, NI>(
        d, *thunks, std::forward_as_tuple(cs...), std::index_sequence_for<Cs...>{}, tlist<Cs...>{});

    std::shared_ptr<const std::vector<Thunk>> shared = thunks;
    d.thunks = shared;
    d.create = [shared] { return std::unique_ptr<BlockInstance>(new ClassBlock<Cls>(shared)); };
    return d;
}

}  // namespace detail
}  // namespace fw

#define FW_REGISTER_DEVICE(Cls, ...) \
    FW_DETAIL_REGISTER(::fw::detail::build_device<Cls>(#Cls FW_DETAIL_CLAUSES(__VA_ARGS__)))
