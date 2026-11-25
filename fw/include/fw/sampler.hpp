#pragma once

// Samplers (§4.3 groups): a source the framework calls once per period. It takes one sample, emits it and returns;
// it never runs a loop of its own. In a group, the group calls it at the start of each cycle and what it emits runs
// through the group's members in the same cycle; outside one, the PERIOD timer calls it (the graph's period:, else the
// registered PERIOD) and what it emits is dispatched as any block's output.
//
//   void encoder(fw::SampleContext& ctx, fw::Write<SerialBus> bus) {
//       ctx.emit("joints", bus->read_joints(), ctx.now());
//   }
//   FW_REGISTER_SAMPLER(encoder, RESOURCES(("bus", SerialBus, write)), OUTPUTS(("joints", JointState)), PERIOD(2ms));
//
//   class Imu { public: void sample(fw::SampleContext& ctx, const ImuParams& p); };
//   FW_REGISTER_SAMPLER_CLASS(Imu, INPUTS(("params", ImuParams, latest)), OUTPUTS(("imu", ImuSample)),
//                             ON_SAMPLE(&Imu::sample, USES("params")), ON_CONFIGURE(&Imu::open));
//
// The function form takes fw::SampleContext&, then the INPUTS (latest) and RESOURCES in their order. A sampler whose
// data ends (a simulation, a file) calls ctx.eos(): it is not called again, and its outputs end (§4.3 EOS).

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

class SampleContext {
public:
    explicit SampleContext(Invocation& inv) : inv_(inv) {}

    // The time of this period's start on the ROS clock: a stamp for samples without a time of their own
    Time now() const { return inv_.stamp; }

    // One value per output per call; an output it does not emit sends nothing this period
    template <class T>
    void emit(std::string_view port, T value, Time stamp) {
        slot(port, type_id<T>()) = std::move(make_msg(std::move(value), stamp)).any();
    }
    template <class T>
    void emit(std::string_view port, Msg<T> msg) {
        slot(port, type_id<T>()) = std::move(msg).any();
    }

    // The data ended: what it emitted in this call is sent, then it is not called again (§4.3 EOS)
    void eos() { inv_.eos = true; }

    // Health, as fw::Context::report (§5)
    void report(Health h, std::string message) {
        if (inv_.ctx) inv_.ctx->report(h, std::move(message));
    }

private:
    std::optional<AnyMsg>& slot(std::string_view port, TypeId type) {
        const auto& outs = inv_.block->outputs;
        for (std::size_t j = 0; j < outs.size(); ++j) {
            if (outs[j].name != port) continue;
            if (outs[j].type != type)
                throw std::invalid_argument("fw: sampler '" + inv_.block->name + "' emits " + std::string(type) +
                                            " on port '" + std::string(port) + "', declared as " + std::string(outs[j].type));
            if (inv_.outputs[j])
                throw std::logic_error("fw: sampler '" + inv_.block->name + "' emits on '" + std::string(port) +
                                       "' twice in one call; it sends one value per output per period");
            return inv_.outputs[j];
        }
        throw std::invalid_argument("fw: sampler '" + inv_.block->name + "' has no output port '" + std::string(port) + "'");
    }

    Invocation& inv_;
};

namespace detail {

template <class Fn, class... Os>
auto make_sample(Fn fn, const char* fn_name, Os...) {
    static_assert(count_inst<Emits, Os...> == 0, "fw: ON_SAMPLE emits with ctx.emit: it takes no EMITS");
    static_assert(count_inst<Uses, Os...> <= 1, "fw: USES may appear at most once per handler");
    static_assert(count_same<MaxWaitOpt, Os...> == 0 && count_same<catchup_t, Os...> == 0, "fw: ON_SAMPLE takes only USES");
    return SampleClause<Fn, typename first_inst<Uses, Os...>::type>{fn, fn_name};
}

template <class C, class... Rest>
const auto& sample_clause(const C& c, const Rest&... rest) {
    if constexpr (is_sample<C>::value) return c;
    else return sample_clause(rest...);
}

// The parameters after fw::SampleContext&
template <class Params> struct strip_sample { using type = Params; static constexpr bool ok = false; };
template <class... A> struct strip_sample<std::tuple<SampleContext&, A...>> { using type = std::tuple<A...>; static constexpr bool ok = true; };

template <class Fn> struct sample_params {
    using sig = fn_sig<Fn>;
    static_assert(sig::valid, "fw: a sampler is a function, or a member function of its class");
    static_assert(std::is_void_v<typename sig::ret>, "fw: a sampler returns void; it emits with ctx.emit");
    using SP = strip_sample<typename sig::params>;
    static_assert(SP::ok, "fw: a sampler takes fw::SampleContext& first (§4.3 groups)");
    using type = typename SP::type;
};
template <class InputList, class OutputList, class Srcs, class Fn>
using sample_binder_t = Binder<InputList, OutputList, typename sample_params<Fn>::type, Srcs>;

template <class InputList, class OutputList, class Srcs, class Fn>
Thunk make_sample_thunk(Fn fn) {
    using B = sample_binder_t<InputList, OutputList, Srcs, Fn>;
    static_assert(B::check());
    if constexpr (!B::count_ok) {
        return Thunk{};
    } else {
        using Cls = typename fn_sig<Fn>::cls;
        return [fn](void* o, Invocation& inv) {
            SampleContext sc(inv);
            B::call([&](auto&&... a) {
                if constexpr (std::is_void_v<Cls>) fn(sc, std::forward<decltype(a)>(a)...);
                else (static_cast<Cls*>(o)->*fn)(sc, std::forward<decltype(a)>(a)...);
            }, inv);
        };
    }
}

template <class Cls, class ShortFn, class... Cs>
BlockDescriptor build_sampler(const char* name, ShortFn short_fn, const Cs&... cs) {
    static_assert(count_inst<InputsClause, Cs...> <= 1 && count_inst<OutputsClause, Cs...> <= 1 &&
                      count_inst<OptionsClause, Cs...> <= 1 && count_inst<PeriodClause, Cs...> <= 1 &&
                      count_inst<ResourcesClause, Cs...> <= 1,
                  "fw: INPUTS, OUTPUTS, RESOURCES, OPTIONS and PERIOD may each appear at most once");
    static_assert(count_if<is_on, Cs...> + count_if<is_on_sync, Cs...> + count_if<is_sync_timeout, Cs...> +
                          count_if<is_on_period, Cs...> + count_if<is_on_eos, Cs...> + count_if<is_calls, Cs...> +
                          count_if<is_serves, Cs...> + count_if<is_bt, Cs...> + count_if<is_safe_stop, Cs...> +
                          count_if<is_emergency, Cs...> + count_if<is_watchdog, Cs...> + count_inst<ParamsClause, Cs...> +
                          count_same<PrefixClause, Cs...> + count_inst<FileChangedClause, Cs...> ==
                      0,
                  "fw: a sampler takes INPUTS (latest), OUTPUTS, RESOURCES, PERIOD, OPTIONS(THREADS(n)), ON_SAMPLE (classes) "
                  "and ON_CONFIGURE / ON_ACTIVATE / ON_DEACTIVATE / ON_CLEANUP; its period starts it, so ON, ON_SYNC, "
                  "ON_PERIOD, ON_EOS, CALLS and SERVES are not for samplers (§4.3 groups)");
    if constexpr (std::is_void_v<Cls>)
        static_assert(count_if<is_sample, Cs...> == 0 && count_if<is_lifecycle, Cs...> == 0,
                      "fw: ON_SAMPLE and lifecycle callbacks need a class; use FW_REGISTER_SAMPLER_CLASS");
    else
        static_assert(count_if<is_sample, Cs...> == 1, "fw: a sampler class declares ON_SAMPLE(&Cls::fn) once (§4.3 groups)");

    auto ins = get_clause<InputsClause>(cs...);
    auto outs = get_clause<OutputsClause>(cs...);
    auto opts = get_clause<OptionsClause>(cs...);
    auto res = get_clause<ResourcesClause>(cs...);
    using ResList = typename ports_of<decltype(res)>::type;
    using InputList = typename ports_of<decltype(ins)>::type;
    using OutputList = typename ports_of<decltype(outs)>::type;
    constexpr std::size_t NI = tlen<InputList>::value;
    constexpr std::size_t NO = tlen<OutputList>::value;
    constexpr std::size_t NR = tlen<ResList>::value;
    static_assert(NO > 0, "fw: a sampler declares OUTPUTS: what it samples (§4.3 groups)");
    static_assert(count_policy<trigger_t, InputList>::value == 0 && count_policy<sync_t, InputList>::value == 0 &&
                      count_policy<inout_t, InputList>::value == 0,
                  "fw: a sampler's inputs are latest: its period starts it, not its data (§4.3 groups)");
    static_assert(options_only_threads<decltype(opts)>::value, "fw: the OPTIONS of a sampler hold only THREADS(n)");
    static_assert(names_unique<typename tconcat<InputList, OutputList, ResList>::type>::value,
                  "fw: port names (inputs, outputs and resource ports) must be unique within a block");

    BlockDescriptor d;
    d.name = name;
    d.kind = BlockKind::sampler;
    d.inputs = in_descs(ins.ports, std::make_index_sequence<NI>{});
    d.outputs = out_descs(outs.ports, std::make_index_sequence<NO>{});
    d.resources = res_descs(res.ports, std::make_index_sequence<NR>{});
    d.options = opts.opts;
    for (const auto& o : d.outputs)
        if (o.guaranteed)
            Registry::instance().add_error("sampler '" + std::string(name) + "': GUARANTEED on output '" + o.name +
                                           "' belongs to filesystem plugins (§4.8)");
    auto thunks = std::make_shared<std::vector<Thunk>>();

    HandlerDesc h;
    h.kind = HandlerKind::period;
    if constexpr (count_inst<PeriodClause, Cs...> == 1) {
        h.period = get_clause<PeriodClause>(cs...).spec;
        if (h.period->catchup)
            Registry::instance().add_error("sampler '" + std::string(name) +
                                           "': PERIOD has no catchup: a sample is taken now, a missed one is gone");
        if (h.period->period <= Duration::zero())
            Registry::instance().add_error("sampler '" + std::string(name) + "': PERIOD must be greater than 0");
    }
    for (std::size_t j = 0; j < NO; ++j) h.emits.push_back(j);

    if constexpr (std::is_void_v<Cls>) {
        // Positional: fw::SampleContext&, the INPUTS, the RESOURCES
        using Srcs = typename positional<std::make_index_sequence<NI>, std::make_index_sequence<NR>,
                                         std::make_index_sequence<0>, ResList>::type;
        h.uses = use_list<Srcs>::template get<sample_binder_t<InputList, OutputList, Srcs, ShortFn>>(0);
        thunks->push_back(make_sample_thunk<InputList, OutputList, Srcs>(short_fn));
        h.name = name;
        for (std::size_t r = 0; r < NR; ++r) h.resources.push_back(r);
    } else {
        const auto& sc = sample_clause(cs...);
        using U = typename uses_t<std::decay_t<decltype(sc)>>::type;
        using RU = resolve_uses<InputList, tlist<>, ResList, U>;
        static_assert(RU::all_found, "fw: USES names a port that does not exist in this block");
        static_assert(RU::all_latest, "fw: USES may name only latest ports and resources");
        static_assert(all_latest_used<InputList, Cs...>::value,
                      "fw: a latest port in INPUTS is not used by any handler; add it to a USES or remove it");
        static_assert(all_resources_used<ResList, Cs...>::value,
                      "fw: a resource port is not used by any handler; add it to a USES or remove it");
        static_assert(std::is_same_v<typename fn_sig<decltype(sc.fn)>::cls, Cls>,
                      "fw: ON_SAMPLE takes a member function of the registered class");
        using Fn = decltype(sc.fn);
        h.uses = use_list<typename RU::srcs>::template get<sample_binder_t<InputList, OutputList, typename RU::srcs, Fn>>(0);
        thunks->push_back(make_sample_thunk<InputList, OutputList, typename RU::srcs>(sc.fn));
        h.name = short_name(sc.fn_name);
        h.resources = RU::resources();
    }
    d.handlers.push_back(std::move(h));
    // Lifecycle callbacks (classes): after the sample handler, which is handler 0
    add_all_declared<std::conditional_t<std::is_void_v<Cls>, void, Cls>, InputList, OutputList, tlist<>, ResList, NI>(
        d, *thunks, std::forward_as_tuple(cs...), std::index_sequence_for<Cs...>{}, tlist<Cs...>{});

    std::shared_ptr<const std::vector<Thunk>> shared = thunks;
    d.thunks = shared;
    if constexpr (std::is_void_v<Cls>) {
        d.create = [shared] { return std::unique_ptr<BlockInstance>(new FunctionBlock(shared)); };
    } else {
        static_assert(std::is_default_constructible_v<Cls>, "fw: block classes must be default constructible");
        d.create = [shared] { return std::unique_ptr<BlockInstance>(new ClassBlock<Cls>(shared)); };
    }
    return d;
}

template <auto Fn, class... Cs>
BlockDescriptor build_sampler_function(const char* name, const Cs&... cs) {
    static_assert(std::is_pointer_v<decltype(Fn)> && std::is_function_v<std::remove_pointer_t<decltype(Fn)>>,
                  "fw: FW_REGISTER_SAMPLER needs a plain function; use FW_REGISTER_SAMPLER_CLASS for a class");
    return build_sampler<void>(name, Fn, cs...);
}

template <class Cls, class... Cs>
BlockDescriptor build_sampler_class(const char* name, const Cs&... cs) {
    static_assert(std::is_class_v<Cls>, "fw: FW_REGISTER_SAMPLER_CLASS needs a class");
    return build_sampler<Cls>(name, nullptr, cs...);
}

}  // namespace detail
}  // namespace fw

#define FW_REGISTER_SAMPLER(fn, ...) \
    FW_DETAIL_REGISTER(::fw::detail::build_sampler_function<&fn>(#fn FW_DETAIL_CLAUSES(__VA_ARGS__)))
#define FW_REGISTER_SAMPLER_CLASS(Cls, ...) \
    FW_DETAIL_REGISTER(::fw::detail::build_sampler_class<Cls>(#Cls FW_DETAIL_CLAUSES(__VA_ARGS__)))
