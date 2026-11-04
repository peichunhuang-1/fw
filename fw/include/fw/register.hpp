#pragma once

// Registration macros (§4.1, §4.7): FW_REGISTER_ALGORITHM, FW_REGISTER_ALGORITHM_CLASS, FW_REGISTER_DRIVER.
// They only build a plain descriptor and add it to the registry.
//
// Clauses (INPUTS, OUTPUTS, ON, USES, QUEUE, INIT ...) are not global macros: the registration macro token-pastes
// them (FW_CLAUSE_ ## INPUTS(...)) into internal macros, so they do not pollute the user's namespace.
// Every clause, trigger policy and option is checked against the known keywords; anything else is a
// compile error with a message, which also catches port types containing a top-level comma.
// Limitation: port types must not contain a top-level comma (e.g. std::map<K, V>); declare an alias
// with `using` first.
//
// Port names are types (FW_CSTR), so USES / EMITS are resolved and type-checked at compile time.

#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include "fw/call.hpp"
#include "fw/descriptor.hpp"
#include "fw/detail/wire_codec.hpp"
#include "fw/detail/pp.hpp"
#include "fw/detail/signature.hpp"
#include "fw/registry.hpp"

namespace fw::detail {

// ---- Type lists ----
template <class... T> struct tlist {};

template <class L> struct tlen;
template <class... T> struct tlen<tlist<T...>> { static constexpr std::size_t value = sizeof...(T); };

template <std::size_t I, class L> struct tat;
template <std::size_t I, class... T> struct tat<I, tlist<T...>> { using type = std::tuple_element_t<I, std::tuple<T...>>; };

template <class... L> struct tconcat { using type = tlist<>; };
template <class... A> struct tconcat<tlist<A...>> { using type = tlist<A...>; };
template <class... A, class... B, class... Rest>
struct tconcat<tlist<A...>, tlist<B...>, Rest...> { using type = typename tconcat<tlist<A..., B...>, Rest...>::type; };

template <class> inline constexpr bool always_false = false;
inline constexpr std::size_t npos = static_cast<std::size_t>(-1);

template <template <class...> class C, class T> struct is_inst : std::false_type {};
template <template <class...> class C, class... A> struct is_inst<C, C<A...>> : std::true_type {};
template <template <class...> class C, class... Ts>
inline constexpr std::size_t count_inst = (std::size_t{0} + ... + std::size_t{is_inst<C, Ts>::value});
template <class T, class... Ts>
inline constexpr std::size_t count_same = (std::size_t{0} + ... + std::size_t{std::is_same_v<T, Ts>});

template <template <class...> class C, class... Ts> struct first_inst { using type = C<>; };
template <template <class...> class C, class T, class... Ts> struct first_inst<C, T, Ts...> {
    using type = std::conditional_t<is_inst<C, T>::value, T, typename first_inst<C, Ts...>::type>;
};

// ---- Names as types ----
template <char... C>
struct cstr {
    static constexpr char data[] = {C..., '\0'};
    static constexpr std::string_view view{data, sizeof...(C)};
};

template <class Acc, char... Rest> struct trim;
template <char... A> struct trim<cstr<A...>> { using type = cstr<A...>; };
template <char... A, char... Rest> struct trim<cstr<A...>, '\0', Rest...> { using type = cstr<A...>; };
template <char... A, char C, char... Rest> struct trim<cstr<A...>, C, Rest...> {
    using type = typename trim<cstr<A..., C>, Rest...>::type;
};

template <std::size_t N>
constexpr char char_at(const char (&s)[N], std::size_t i) { return i < N ? s[i] : '\0'; }

template <bool Ok, class T>
struct checked_name {
    static_assert(Ok, "fw: port names are limited to 32 characters");
    using type = T;
};

// Index of the port whose ::name is Name, or npos
template <class Name, class L> struct find_name;
template <class Name, class... P>
struct find_name<Name, tlist<P...>> {
    static constexpr std::size_t value = [] {
        constexpr bool m[] = {std::is_same_v<Name, typename P::name>..., false};
        for (std::size_t i = 0; i < sizeof...(P); ++i)
            if (m[i]) return i;
        return npos;
    }();
};

template <class L> struct names_unique;
template <class... P>
struct names_unique<tlist<P...>> {
    static constexpr bool value = [] {
        constexpr std::string_view n[] = {P::name::view..., std::string_view{}};
        for (std::size_t i = 0; i < sizeof...(P); ++i)
            for (std::size_t j = i + 1; j < sizeof...(P); ++j)
                if (n[i] == n[j]) return false;
        return true;
    }();
};

// ---- Trigger policies and options ----
struct trigger_t { static constexpr Trigger value = Trigger::trigger; };
struct latest_t { static constexpr Trigger value = Trigger::latest; };
struct sync_t { static constexpr Trigger value = Trigger::sync; };
struct catchup_t {};

struct QueueOpt { std::size_t depth; QueuePolicy policy; };
template <class V> struct InitOpt { V value; };
template <class V> InitOpt<V> make_init(V v) { return {std::move(v)}; }
struct MaxWaitOpt {
    MaxWait w;
    template <class R, class P>
    MaxWaitOpt(std::chrono::duration<R, P> d) : w{false, std::chrono::duration_cast<Duration>(d)} {}
    MaxWaitOpt(Unbounded) : w{true, {}} {}
};
struct StreamOpt { std::size_t n; };
struct ReentrantOpt {};
struct ThreadsOpt { std::size_t n; };
struct RestartProcessOpt {};
struct SyncExactOpt {};
// Placeholder after a reported keyword error, so the user sees only the FW_PP_ERROR message
struct BadKeyword {};

// ---- Ports ----
template <class T, class Pol, class Name>
struct InPort {
    using type = T;
    using policy = Pol;
    using name = Name;
    InputPortDesc desc;
};

template <class T, class Name>
struct OutPort {
    using type = T;
    using name = Name;
    OutputPortDesc desc;
};

template <class Pol, class L> struct count_policy;
template <class Pol, class... P>
struct count_policy<Pol, tlist<P...>> { static constexpr std::size_t value = count_same<Pol, typename P::policy...>; };

template <class T> void apply_in(InputPortDesc& d, QueueOpt o) { d.queue = QueueSpec{o.depth, o.policy}; }
template <class T> void apply_in(InputPortDesc& d, MaxWaitOpt o) { d.max_wait = o.w; }
template <class T, class V>
void apply_in(InputPortDesc& d, InitOpt<V> o) {
    d.init = AnyMsg{type_id<T>(), Time{0}, nullptr, std::make_shared<T>(T(std::move(o.value)))};
}
template <class T> void apply_in(InputPortDesc&, BadKeyword) {}
template <class T, class O>
void apply_in(InputPortDesc&, O) {
    static_assert(always_false<O>, "fw: option not valid on an input port (STREAM is for output ports)");
}

template <class T, class Name, class Pol, class... Opts>
InPort<T, Pol, Name> in_port(Pol, Opts... opts) {
    static_assert(count_inst<InitOpt, Opts...> == 0 || std::is_same_v<Pol, latest_t>,
                  "fw: INIT applies to latest ports: it is the value a handler reads before the first message (§4.3)");
    InPort<T, Pol, Name> p;
    p.desc.name = std::string(Name::view);
    {
        const TypeInfo t = type_info<T>();
        p.desc.type = t.id;
        p.desc.wire = t.wire;
        p.desc.stamped = t.stamped;
        p.desc.codec = detail::codec_for<T>();
    }
    p.desc.trigger = Pol::value;
    (apply_in<T>(p.desc, std::move(opts)), ...);
    return p;
}

inline void apply_out(OutputPortDesc& d, StreamOpt o) { d.stream = o.n; }
inline void apply_out(OutputPortDesc&, BadKeyword) {}
template <class O>
void apply_out(OutputPortDesc&, O) {
    static_assert(always_false<O>, "fw: option not valid on an output port (only STREAM(n) is)");
}

template <class T, class Name, class... Opts>
OutPort<T, Name> out_port(Opts... opts) {
    OutPort<T, Name> p;
    p.desc.name = std::string(Name::view);
    {
        const TypeInfo t = type_info<T>();
        p.desc.type = t.id;
        p.desc.wire = t.wire;
        p.desc.stamped = t.stamped;
        p.desc.codec = detail::codec_for<T>();
        p.desc.view = t.view;
        p.desc.view_codec = detail::view_codec_for<T>();
    }
    (apply_out(p.desc, opts), ...);
    return p;
}

// ---- Call and serve ports (§4.3) ----
template <class Srv, class Name>
struct CallPort {
    using srv = Srv;
    using name = Name;
    CallPortDesc desc;
};
template <class Srv, class Name>
struct ServePort {
    using srv = Srv;
    using name = Name;
    ServePortDesc desc;
};

struct MaxInflightOpt { std::size_t n; };
struct TimeoutOpt {
    Duration d;
    template <class R, class P>
    TimeoutOpt(std::chrono::duration<R, P> t) : d(std::chrono::duration_cast<Duration>(t)) {}
};
inline void apply_call(CallPortDesc& d, MaxInflightOpt o) { d.max_inflight = o.n; }
inline void apply_call(CallPortDesc& d, TimeoutOpt o) { d.timeout = o.d; }
inline void apply_call(CallPortDesc&, BadKeyword) {}

template <class Srv> struct has_srv_types {
    template <class U> static auto test(int) -> decltype(std::declval<typename U::Request>(), std::declval<typename U::Response>(), std::true_type{});
    template <class> static std::false_type test(...);
    static constexpr bool value = decltype(test<Srv>(0))::value;
};

template <class Srv, class Name, class... Opts>
CallPort<Srv, Name> call_port(Opts... opts) {
    static_assert(has_srv_types<Srv>::value, "fw: a service type needs nested Request and Response types (§4.3)");
    CallPort<Srv, Name> p;
    p.desc.name = std::string(Name::view);
    p.desc.request = type_id<typename Srv::Request>();
    p.desc.response = type_id<typename Srv::Response>();
    (apply_call(p.desc, opts), ...);
    return p;
}

template <class Srv, class Name>
ServePort<Srv, Name> serve_port() {
    static_assert(has_srv_types<Srv>::value, "fw: a service type needs nested Request and Response types (§4.3)");
    ServePort<Srv, Name> p;
    p.desc.name = std::string(Name::view);
    p.desc.request = type_id<typename Srv::Request>();
    p.desc.response = type_id<typename Srv::Response>();
    return p;
}

// ---- Block clauses ----
template <class... Ps> struct InputsClause { std::tuple<Ps...> ports; };
template <class... Ps> struct OutputsClause { std::tuple<Ps...> ports; };
template <class... Os> struct OptionsClause { BlockOptions opts; };
template <class...> struct PeriodClause { PeriodSpec spec; };

template <class... Ps> InputsClause<Ps...> make_inputs(Ps... ps) { return {{std::move(ps)...}}; }
template <class... Ps> OutputsClause<Ps...> make_outputs(Ps... ps) { return {{std::move(ps)...}}; }

inline void apply_block(BlockOptions& b, ReentrantOpt) { b.reentrant = true; }
inline void apply_block(BlockOptions& b, MaxWaitOpt o) { b.max_wait = o.w; }
inline void apply_block(BlockOptions& b, ThreadsOpt o) { b.threads = o.n; }
inline void apply_block(BlockOptions& b, RestartProcessOpt) { b.restart_process = true; }
inline void apply_block(BlockOptions& b, SyncExactOpt) { b.sync_exact = true; }
inline void apply_block(BlockOptions&, BadKeyword) {}

template <class... Opts>
OptionsClause<Opts...> make_options(Opts... opts) {
    OptionsClause<Opts...> c;
    (apply_block(c.opts, opts), ...);
    return c;
}

template <class R, class P>
PeriodClause<> make_period(std::chrono::duration<R, P> d) {
    return {{std::chrono::duration_cast<Duration>(d), false}};
}
template <class R, class P>
PeriodClause<> make_period(std::chrono::duration<R, P> d, catchup_t) {
    return {{std::chrono::duration_cast<Duration>(d), true}};
}
template <class R, class P>
PeriodClause<> make_period(std::chrono::duration<R, P> d, BadKeyword) {
    return make_period(d);
}

// ---- Handler clauses (§4.1) ----
// Member function pointers are kept as values; their types drive all compile-time checks.
template <class... N> struct Uses {};
template <class... N> struct Emits {};

template <class Port, class Fn, class U, class E> struct OnClause { Port port; Fn fn; const char* fn_name; };
template <class Fn, class U, class E> struct OnPeriodClause { PeriodSpec spec; Fn fn; const char* fn_name; };
template <class Fn, class U, class E> struct OnEosClause { Fn fn; const char* fn_name; };
template <HandlerKind K, class Fn, class U> struct LifecycleClause { Fn fn; const char* fn_name; };
template <class Port, class Fn, class U, class E> struct CallsClause { Port port; Fn fn; const char* fn_name; };
template <class Port, class Fn, class U, class E> struct ServesClause { Port port; Fn fn; const char* fn_name; };

inline void apply_h(std::optional<MaxWait>& mw, bool&, MaxWaitOpt o) { mw = o.w; }
inline void apply_h(std::optional<MaxWait>&, bool& c, catchup_t) { c = true; }
inline void apply_h(std::optional<MaxWait>&, bool&, BadKeyword) {}
template <class... N> void apply_h(std::optional<MaxWait>&, bool&, Uses<N...>) {}
template <class... N> void apply_h(std::optional<MaxWait>&, bool&, Emits<N...>) {}

template <class... Os>
constexpr bool single_uses_emits() { return count_inst<Uses, Os...> <= 1 && count_inst<Emits, Os...> <= 1; }

template <class Port, class Fn, class... Os>
auto make_on(Port port, Fn fn, const char* fn_name, Os... os) {
    static_assert(std::is_same_v<typename Port::policy, trigger_t>,
                  "fw: ON takes one trigger port; a group of sync ports goes in ON_SYNC (M5)");
    static_assert(single_uses_emits<Os...>(), "fw: USES and EMITS may each appear at most once per handler");
    static_assert(count_same<catchup_t, Os...> == 0, "fw: catchup belongs to ON_PERIOD / PERIOD, not ON");
    std::optional<MaxWait> mw;
    bool catchup = false;
    (apply_h(mw, catchup, os), ...);
    (void)catchup;
    if (mw) port.desc.max_wait = mw;  // ON(..., MAX_WAIT(t)) applies to its trigger port
    return OnClause<Port, Fn, typename first_inst<Uses, Os...>::type, typename first_inst<Emits, Os...>::type>{
        std::move(port), fn, fn_name};
}

template <class Port, class Fn, class... Os>
auto make_calls(Port port, Fn fn, const char* fn_name, Os... os) {
    static_assert(single_uses_emits<Os...>(), "fw: USES and EMITS may each appear at most once per handler");
    static_assert(count_same<catchup_t, Os...> == 0, "fw: catchup belongs to ON_PERIOD / PERIOD, not CALLS");
    std::optional<MaxWait> mw;
    bool catchup = false;
    (apply_h(mw, catchup, os), ...);
    (void)catchup;
    if (mw) port.desc.max_wait = mw;
    return CallsClause<Port, Fn, typename first_inst<Uses, Os...>::type, typename first_inst<Emits, Os...>::type>{
        std::move(port), fn, fn_name};
}

template <class Port, class Fn, class... Os>
auto make_serves(Port port, Fn fn, const char* fn_name, Os... os) {
    static_assert(single_uses_emits<Os...>(), "fw: USES and EMITS may each appear at most once per handler");
    static_assert(count_same<catchup_t, Os...> == 0, "fw: catchup belongs to ON_PERIOD / PERIOD, not SERVES");
    std::optional<MaxWait> mw;
    bool catchup = false;
    (apply_h(mw, catchup, os), ...);
    (void)catchup;
    if (mw) port.desc.max_wait = mw;
    return ServesClause<Port, Fn, typename first_inst<Uses, Os...>::type, typename first_inst<Emits, Os...>::type>{
        std::move(port), fn, fn_name};
}

template <class R, class P, class Fn, class... Os>
auto make_on_period(std::chrono::duration<R, P> d, Fn fn, const char* fn_name, Os... os) {
    static_assert(single_uses_emits<Os...>(), "fw: USES and EMITS may each appear at most once per handler");
    static_assert(count_same<MaxWaitOpt, Os...> == 0, "fw: MAX_WAIT applies to trigger ports; ON_PERIOD has none");
    std::optional<MaxWait> mw;
    bool catchup = false;
    (apply_h(mw, catchup, os), ...);
    return OnPeriodClause<Fn, typename first_inst<Uses, Os...>::type, typename first_inst<Emits, Os...>::type>{
        {std::chrono::duration_cast<Duration>(d), catchup}, fn, fn_name};
}

template <class Fn, class... Os>
auto make_on_eos(Fn fn, const char* fn_name, Os...) {
    static_assert(single_uses_emits<Os...>(), "fw: USES and EMITS may each appear at most once per handler");
    static_assert(count_same<MaxWaitOpt, Os...> == 0 && count_same<catchup_t, Os...> == 0,
                  "fw: ON_EOS takes only USES and EMITS");
    return OnEosClause<Fn, typename first_inst<Uses, Os...>::type, typename first_inst<Emits, Os...>::type>{fn, fn_name};
}

template <HandlerKind K, class Fn, class... Os>
auto make_lifecycle(Fn fn, const char* fn_name, Os...) {
    static_assert(count_inst<Emits, Os...> == 0,
                  "fw: lifecycle callbacks cannot EMITS (§4.1); outputs at the end of the data go in ON_EOS");
    static_assert(count_inst<Uses, Os...> <= 1, "fw: USES may appear at most once per handler");
    static_assert(count_same<MaxWaitOpt, Os...> == 0 && count_same<catchup_t, Os...> == 0,
                  "fw: lifecycle callbacks take only USES");
    return LifecycleClause<K, Fn, typename first_inst<Uses, Os...>::type>{fn, fn_name};
}

// ---- Clause classification ----
template <class T> struct is_on : std::false_type {};
template <class P, class F, class U, class E> struct is_on<OnClause<P, F, U, E>> : std::true_type {};
template <class T> struct is_on_period : std::false_type {};
template <class F, class U, class E> struct is_on_period<OnPeriodClause<F, U, E>> : std::true_type {};
template <class T> struct is_on_eos : std::false_type {};
template <class F, class U, class E> struct is_on_eos<OnEosClause<F, U, E>> : std::true_type {};
template <class T> struct is_lifecycle : std::false_type {};
template <HandlerKind K, class F, class U> struct is_lifecycle<LifecycleClause<K, F, U>> : std::true_type {};
template <class T> struct is_calls : std::false_type {};
template <class P, class F, class U, class E> struct is_calls<CallsClause<P, F, U, E>> : std::true_type {};
template <class T> struct is_serves : std::false_type {};
template <class P, class F, class U, class E> struct is_serves<ServesClause<P, F, U, E>> : std::true_type {};
template <class T> struct lifecycle_kind_of;
template <HandlerKind K, class F, class U>
struct lifecycle_kind_of<LifecycleClause<K, F, U>> { static constexpr HandlerKind value = K; };

template <template <class> class Pred, class... Cs>
inline constexpr std::size_t count_if = (std::size_t{0} + ... + std::size_t{Pred<Cs>::value});

// USES / EMITS of any clause (empty for block clauses)
template <class C> struct uses_t { using type = Uses<>; };
template <class P, class F, class U, class E> struct uses_t<OnClause<P, F, U, E>> { using type = U; };
template <class F, class U, class E> struct uses_t<OnPeriodClause<F, U, E>> { using type = U; };
template <class F, class U, class E> struct uses_t<OnEosClause<F, U, E>> { using type = U; };
template <HandlerKind K, class F, class U> struct uses_t<LifecycleClause<K, F, U>> { using type = U; };
template <class P, class F, class U, class E> struct uses_t<CallsClause<P, F, U, E>> { using type = U; };
template <class P, class F, class U, class E> struct uses_t<ServesClause<P, F, U, E>> { using type = U; };
template <class C> struct emits_t { using type = Emits<>; };
template <class P, class F, class U, class E> struct emits_t<OnClause<P, F, U, E>> { using type = E; };
template <class F, class U, class E> struct emits_t<OnPeriodClause<F, U, E>> { using type = E; };
template <class F, class U, class E> struct emits_t<OnEosClause<F, U, E>> { using type = E; };
template <class P, class F, class U, class E> struct emits_t<CallsClause<P, F, U, E>> { using type = E; };
template <class P, class F, class U, class E> struct emits_t<ServesClause<P, F, U, E>> { using type = E; };

template <class N, class U> struct list_has;
template <class N, template <class...> class L, class... M> struct list_has<N, L<M...>> : std::bool_constant<(std::is_same_v<N, M> || ...)> {};

template <class N, class... Cs>
inline constexpr bool used_by_any = (list_has<N, typename uses_t<Cs>::type>::value || ...);
template <class N, class... Cs>
inline constexpr bool emitted_by_any = (list_has<N, typename emits_t<Cs>::type>::value || ...);

template <class DeclIns, class... Cs> struct all_latest_used;
template <class... P, class... Cs>
struct all_latest_used<tlist<P...>, Cs...> : std::bool_constant<(used_by_any<typename P::name, Cs...> && ...)> {};

template <class Outs, class... Cs> struct all_outputs_emitted;
template <class... P, class... Cs>
struct all_outputs_emitted<tlist<P...>, Cs...> : std::bool_constant<(emitted_by_any<typename P::name, Cs...> && ...)> {};

// Ports of the ON clauses, in declaration order (they follow the INPUTS ports)
template <class C> struct on_port_list { using type = tlist<>; };
template <class P, class F, class U, class E> struct on_port_list<OnClause<P, F, U, E>> { using type = tlist<P>; };
template <class... Cs> struct on_ports { using type = typename tconcat<tlist<>, typename on_port_list<Cs>::type...>::type; };

template <class C> struct call_port_list { using type = tlist<>; };
template <class P, class F, class U, class E> struct call_port_list<CallsClause<P, F, U, E>> { using type = tlist<P>; };
template <class... Cs> struct call_ports { using type = typename tconcat<tlist<>, typename call_port_list<Cs>::type...>::type; };
template <class C> struct serve_port_list { using type = tlist<>; };
template <class P, class F, class U, class E> struct serve_port_list<ServesClause<P, F, U, E>> { using type = tlist<P>; };
template <class... Cs> struct serve_ports { using type = typename tconcat<tlist<>, typename serve_port_list<Cs>::type...>::type; };

template <class CallList, class... Cs> struct all_calls_used;
template <class... P, class... Cs>
struct all_calls_used<tlist<P...>, Cs...> : std::bool_constant<(used_by_any<typename P::name, Cs...> && ...)> {};

template <class C> struct ports_of;
template <class... P> struct ports_of<InputsClause<P...>> { using type = tlist<P...>; };
template <class... P> struct ports_of<OutputsClause<P...>> { using type = tlist<P...>; };

template <class C> struct options_reentrant : std::false_type {};
template <class... Os>
struct options_reentrant<OptionsClause<Os...>> : std::bool_constant<(std::is_same_v<Os, ReentrantOpt> || ...)> {};

template <template <class...> class C>
C<> get_clause() { return {}; }
template <template <class...> class C, class First, class... Rest>
auto get_clause(const First& f, const Rest&... rest) {
    if constexpr (is_inst<C, First>::value) return f;
    else return get_clause<C>(rest...);
}

// ---- Function signatures ----
template <class F> struct fn_sig { using cls = void; static constexpr bool valid = false; };
template <class R, class... A> struct fn_sig<R (*)(A...)> {
    using ret = R;
    using params = std::tuple<A...>;
    using cls = void;
    static constexpr bool valid = true;
};
template <class R, class... A> struct fn_sig<R (*)(A...) noexcept> : fn_sig<R (*)(A...)> {};
template <class R, class C, class... A> struct fn_sig<R (C::*)(A...)> {
    using ret = R;
    using params = std::tuple<A...>;
    using cls = C;
    static constexpr bool valid = true;
};
template <class R, class C, class... A> struct fn_sig<R (C::*)(A...) noexcept> : fn_sig<R (C::*)(A...)> {};

// ---- Binding handler parameters to ports ----
template <std::size_t I> struct InSrc { static constexpr std::size_t index = I; };
template <std::size_t J> struct OutSrc { static constexpr std::size_t index = J; };
template <class S> struct is_in_src : std::false_type {};
template <std::size_t I> struct is_in_src<InSrc<I>> : std::true_type {};

template <class InputList, std::size_t I>
constexpr bool port_is_latest() {
    if constexpr (I == npos) return true;  // reported separately as an unknown name
    else return std::is_same_v<typename tat<I, InputList>::type::policy, latest_t>;
}

template <std::size_t I> struct in_src_if { using type = tlist<InSrc<I>>; };
template <> struct in_src_if<npos> { using type = tlist<>; };

// USES names latest input ports (bound to parameters) and call ports (authorisation only, no parameter)
template <class InputList, class CallList, class U> struct resolve_uses;
template <class InputList, class CallList, class... N>
struct resolve_uses<InputList, CallList, Uses<N...>> {
    static constexpr bool all_found =
        (((find_name<N, InputList>::value != npos) || (find_name<N, CallList>::value != npos)) && ...);
    static constexpr bool all_latest = (port_is_latest<InputList, find_name<N, InputList>::value>() && ...);
    static constexpr bool has_calls = ((find_name<N, CallList>::value != npos) || ...);
    using srcs = typename tconcat<tlist<>, typename in_src_if<find_name<N, InputList>::value>::type...>::type;
    static std::vector<std::size_t> calls() {
        std::vector<std::size_t> v;
        ((find_name<N, CallList>::value != npos ? v.push_back(find_name<N, CallList>::value) : void()), ...);
        return v;
    }
};

template <class OutputList, class E> struct resolve_emits;
template <class OutputList, class... N>
struct resolve_emits<OutputList, Emits<N...>> {
    static constexpr bool all_found = ((find_name<N, OutputList>::value != npos) && ...);
    using srcs = tlist<OutSrc<find_name<N, OutputList>::value>...>;
};

template <class L> struct src_indices;
template <class... S> struct src_indices<tlist<S...>> {
    static std::vector<std::size_t> get() { return {S::index...}; }
};

template <class P, class S> struct ArgFor;

template <template <class> class T, class S> struct is_inst_srv : std::false_type {};
template <template <class> class T, class Srv> struct is_inst_srv<T, T<Srv>> : std::true_type {};
template <class S> struct srv_of;
template <template <class> class T, class Srv> struct srv_of<T<Srv>> { using type = Srv; };
template <class P, std::size_t I>
struct ArgFor<P, InSrc<I>> {
    Arg<P> a;
    explicit ArgFor(Invocation& inv) : a(inv.inputs[I]) {}
    P get() { return a.get(); }
    void collect(Invocation&) {}
};
template <class P, std::size_t J>
struct ArgFor<P, OutSrc<J>> {
    Arg<P> a;
    explicit ArgFor(Invocation&) {}
    P get() { return a.get(); }
    void collect(Invocation& inv) { inv.outputs[J] = a.collect(inv.stamp, inv.block->outputs[J].name.c_str()); }
};

template <class Srv> struct ReplySrc {};
template <class Srv> struct ReqSrc {};
template <class Srv> struct ResSrc {};
template <class S> struct is_special_src : std::false_type {};
template <class Srv> struct is_special_src<ReplySrc<Srv>> : std::true_type {};
template <class Srv> struct is_special_src<ReqSrc<Srv>> : std::true_type {};
template <class Srv> struct is_special_src<ResSrc<Srv>> : std::true_type {};

template <class P, class Srv>
struct ArgFor<P, ReplySrc<Srv>> {
    Reply<Srv> r;
    explicit ArgFor(Invocation& inv) : r(static_cast<const ReplyAny*>(inv.trigger->data.get())) {}
    const Reply<Srv>& get() { return r; }
    void collect(Invocation&) {}
};
template <class P, class Srv>
struct ArgFor<P, ReqSrc<Srv>> {
    const RequestAny* ra;
    explicit ArgFor(Invocation& inv) : ra(static_cast<const RequestAny*>(inv.trigger->data.get())) {}
    const typename Srv::Request& get() { return *static_cast<const typename Srv::Request*>(ra->request.data.get()); }
    void collect(Invocation&) {}
};
template <class P, class Srv>
struct ArgFor<P, ResSrc<Srv>> {
    Responder<Srv> res;
    explicit ArgFor(Invocation& inv) : res(static_cast<const RequestAny*>(inv.trigger->data.get())->record) {}
    Responder<Srv> get() { return std::move(res); }
    void collect(Invocation&) {}
};

template <class P, class S>
constexpr bool check_special_param() {
    if constexpr (is_inst_srv<ReplySrc, S>::value) {
        using Srv = typename srv_of<S>::type;
        static_assert(std::is_same_v<P, const Reply<Srv>&>,
                      "fw: a CALLS reply handler takes const fw::Reply<Srv>& first (after an optional fw::Context&)");
    } else if constexpr (is_inst_srv<ReqSrc, S>::value) {
        using Srv = typename srv_of<S>::type;
        static_assert(std::is_same_v<P, const typename Srv::Request&>,
                      "fw: a SERVES handler takes const Srv::Request& first (after an optional fw::Context&)");
    } else {
        using Srv = typename srv_of<S>::type;
        static_assert(std::is_same_v<P, Responder<Srv>>,
                      "fw: a SERVES handler takes fw::Responder<Srv> (by value) second");
    }
    return true;
}

template <class InputList, class OutputList, class P, class S>
constexpr bool check_param() {
    if constexpr (is_special_src<S>::value) {
        return check_special_param<P, S>();
    } else {
    using tr = param_traits<P>;
    static_assert(tr::kind != ParamKind::invalid, "fw: unsupported parameter form (see the signature table in §4.2)");
    if constexpr (tr::kind != ParamKind::invalid) {
        if constexpr (is_in_src<S>::value) {
            using Port = typename tat<S::index, InputList>::type;
            static_assert(is_input(tr::kind),
                          "fw: this parameter is bound to an input port but is an output form (non-const reference); "
                          "check the parameter order (§4.1)");
            static_assert(std::is_same_v<typename tr::value_type, typename Port::type>,
                          "fw: parameter type differs from the type of the input port it is bound to");
            static_assert(!is_optional_input(tr::kind) || std::is_same_v<typename Port::policy, latest_t>,
                          "fw: fw::Optional input parameters are only allowed on latest ports (§4.3)");
        } else {
            using Port = typename tat<S::index, OutputList>::type;
            static_assert(is_output(tr::kind),
                          "fw: this parameter is bound to an output port; it must be T&, fw::Optional<T>&, Msg<T>& or "
                          "fw::Optional<Msg<T>>&");
            static_assert(std::is_same_v<typename tr::value_type, typename Port::type>,
                          "fw: parameter type differs from the type of the output port it is bound to");
        }
    }
    return true;
    }
}

template <class InputList, class OutputList, class Params, class Srcs> struct Binder;
template <class InputList, class OutputList, class... P, class... S>
struct Binder<InputList, OutputList, std::tuple<P...>, tlist<S...>> {
    static constexpr bool count_ok = sizeof...(P) == sizeof...(S);

    static constexpr bool check() {
        static_assert(count_ok, "fw: the handler's parameter count does not match its ports (§4.1 parameter order)");
        if constexpr (count_ok) return (check_param<InputList, OutputList, P, S>() && ...);
        else return false;
    }

    template <class F>
    static void call(F&& f, Invocation& inv) {
        std::tuple<ArgFor<P, S>...> args{ArgFor<P, S>(inv)...};
        std::apply([&](auto&... a) { f(a.get()...); }, args);
        std::apply([&](auto&... a) { (a.collect(inv), ...); }, args);
    }

    // Whether the k-th parameter is an fw::Optional input (may run without a value)
    static bool optional_at(std::size_t k) {
        constexpr bool flags[] = {is_optional_input(param_traits<P>::kind)..., false};
        return flags[k];
    }
};

using Thunk = std::function<void(void* obj, Invocation&)>;

template <class Cls>
class ClassBlock final : public BlockInstance {
public:
    explicit ClassBlock(std::shared_ptr<const std::vector<Thunk>> t) : thunks_(std::move(t)) {}
    void invoke(std::size_t handler, Invocation& inv) override { (*thunks_)[handler](&obj_, inv); }

private:
    Cls obj_{};
    std::shared_ptr<const std::vector<Thunk>> thunks_;
};

class FunctionBlock final : public BlockInstance {
public:
    explicit FunctionBlock(std::shared_ptr<const std::vector<Thunk>> t) : thunks_(std::move(t)) {}
    void invoke(std::size_t handler, Invocation& inv) override { (*thunks_)[handler](nullptr, inv); }

private:
    std::shared_ptr<const std::vector<Thunk>> thunks_;
};

inline std::string short_name(const char* qualified) {
    std::string s(qualified);
    auto p = s.rfind("::");
    return p == std::string::npos ? s : s.substr(p + 2);
}

template <class Cls, class Fn>
constexpr bool check_handler_fn() {
    using sig = fn_sig<Fn>;
    static_assert(sig::valid, "fw: a handler must be a member function pointer (&Cls::fn)");
    if constexpr (sig::valid) {
        static_assert(std::is_same_v<typename sig::cls, Cls>, "fw: a handler must be a member function of the registered class");
        static_assert(std::is_void_v<typename sig::ret>, "fw: handlers must return void; results go through output parameters");
    }
    return true;
}

// A handler may declare fw::Context& as its first parameter (§4.1); it is bound to no port.
template <class Params> struct strip_ctx { using type = Params; static constexpr bool has = false; };
template <class... A> struct strip_ctx<std::tuple<Context&, A...>> { using type = std::tuple<A...>; static constexpr bool has = true; };
template <class Fn> using bound_params_t = typename strip_ctx<typename fn_sig<Fn>::params>::type;

template <class InputList, class OutputList, class Srcs, class Fn>
Thunk make_thunk(Fn fn) {
    using sig = fn_sig<Fn>;
    constexpr bool with_ctx = strip_ctx<typename sig::params>::has;
    using B = Binder<InputList, OutputList, bound_params_t<Fn>, Srcs>;
    static_assert(B::check());
    if constexpr (!B::count_ok) {
        return Thunk{};  // already reported; avoids follow-up errors
    } else if constexpr (std::is_void_v<typename sig::cls>) {
        return [fn](void*, Invocation& inv) {
            if constexpr (with_ctx) B::call([&](auto&&... a) { fn(*inv.ctx, std::forward<decltype(a)>(a)...); }, inv);
            else B::call(fn, inv);
        };
    } else {
        using Cls = typename sig::cls;
        return [fn](void* o, Invocation& inv) {
            if constexpr (with_ctx)
                B::call([&](auto&&... a) { (static_cast<Cls*>(o)->*fn)(*inv.ctx, std::forward<decltype(a)>(a)...); }, inv);
            else
                B::call([&](auto&&... a) { (static_cast<Cls*>(o)->*fn)(std::forward<decltype(a)>(a)...); }, inv);
        };
    }
}

// Positional sources for the single-handler shorthand: INPUTS in order, then OUTPUTS in order
template <class IS, class OS> struct positional;
template <std::size_t... I, std::size_t... J>
struct positional<std::index_sequence<I...>, std::index_sequence<J...>> { using type = tlist<InSrc<I>..., OutSrc<J>...>; };

template <class T>
struct has_call_op {
    template <class U> static auto test(int) -> decltype(&U::operator(), std::true_type{});
    template <class> static std::false_type test(...);
    static constexpr bool value = decltype(test<T>(0))::value;
};

template <class Ports, std::size_t... I>
std::vector<InputPortDesc> in_descs(const Ports& ports, std::index_sequence<I...>) { return {std::get<I>(ports).desc...}; }
template <class Ports, std::size_t... I>
std::vector<OutputPortDesc> out_descs(const Ports& ports, std::index_sequence<I...>) { return {std::get<I>(ports).desc...}; }

// Number of ON clauses among the first I clauses (index of an ON port after the INPUTS ports)
template <std::size_t I, class... Cs>
constexpr std::size_t on_ordinal() {
    constexpr bool on[] = {is_on<Cs>::value..., false};
    std::size_t n = 0;
    for (std::size_t k = 0; k < I; ++k) n += on[k] ? 1 : 0;
    return n;
}

template <template <class> class Pred, std::size_t I, class... Cs>
constexpr std::size_t ordinal_of() {
    constexpr bool m[] = {Pred<Cs>::value..., false};
    std::size_t n = 0;
    for (std::size_t k = 0; k < I; ++k) n += m[k] ? 1 : 0;
    return n;
}

template <class C> struct srv_or_void { using type = void; };
template <class P, class F, class U, class E> struct srv_or_void<CallsClause<P, F, U, E>> { using type = typename P::srv; };
template <class P, class F, class U, class E> struct srv_or_void<ServesClause<P, F, U, E>> { using type = typename P::srv; };

// Adds one declared handler (ON / ON_PERIOD / ON_EOS / lifecycle / CALLS / SERVES); block clauses add nothing.
template <class Cls, class InputList, class OutputList, class CallList, std::size_t NI, std::size_t I, class... Cs, class C>
void add_declared(BlockDescriptor& d, std::vector<Thunk>& thunks, const C& c) {
    if constexpr (is_on<C>::value || is_on_period<C>::value || is_on_eos<C>::value || is_lifecycle<C>::value ||
                  is_calls<C>::value || is_serves<C>::value) {
        static_assert(!std::is_void_v<Cls>,
                      "fw: ON, ON_PERIOD, ON_EOS, CALLS, SERVES and lifecycle callbacks need a class; use "
                      "FW_REGISTER_ALGORITHM_CLASS");
        static_assert(check_handler_fn<Cls, decltype(c.fn)>());
        using RU = resolve_uses<InputList, CallList, typename uses_t<C>::type>;
        using RE = resolve_emits<OutputList, typename emits_t<C>::type>;
        static_assert(RU::all_found, "fw: USES names a port that does not exist in this block");
        static_assert(RU::all_latest,
                      "fw: USES may name only latest ports and call ports (and resources, M4); a trigger port "
                      "of another handler is not re-sent as latest (§4.1)");
        static_assert(!(RU::has_calls && (is_on_eos<C>::value || is_lifecycle<C>::value)),
                      "fw: ON_EOS and lifecycle callbacks cannot USES call ports (§4.1)");
        static_assert(RE::all_found, "fw: EMITS names an output that does not exist in this block");
        if constexpr (RU::all_found && RE::all_found) {
            using Params = bound_params_t<decltype(c.fn)>;
            HandlerDesc h;
            h.name = short_name(c.fn_name);
            h.calls = RU::calls();
            std::size_t first_use = 0;
            using Rest = typename tconcat<typename RU::srcs, typename RE::srcs>::type;
            using Srcs = std::conditional_t<
                is_on<C>::value, typename tconcat<tlist<InSrc<NI + on_ordinal<I, Cs...>()>>, Rest>::type,
                std::conditional_t<
                    is_calls<C>::value, typename tconcat<tlist<ReplySrc<typename srv_or_void<C>::type>>, Rest>::type,
                    std::conditional_t<is_serves<C>::value,
                                       typename tconcat<tlist<ReqSrc<typename srv_or_void<C>::type>,
                                                              ResSrc<typename srv_or_void<C>::type>>,
                                                        Rest>::type,
                                       Rest>>>;
            if constexpr (is_calls<C>::value) {
                h.kind = HandlerKind::reply;
                h.call_port = ordinal_of<is_calls, I, Cs...>();
                d.calls.push_back(c.port.desc);
                first_use = 1;
            } else if constexpr (is_serves<C>::value) {
                h.kind = HandlerKind::serve;
                h.serve_port = ordinal_of<is_serves, I, Cs...>();
                d.serves.push_back(c.port.desc);
                first_use = 2;
            } else if constexpr (is_on<C>::value) {
                h.kind = HandlerKind::data;
                h.trigger_ports.push_back(NI + on_ordinal<I, Cs...>());
                d.inputs.push_back(c.port.desc);
                first_use = 1;
            } else if constexpr (is_on_period<C>::value) {
                h.kind = HandlerKind::period;
                h.period = c.spec;
            } else if constexpr (is_on_eos<C>::value) {
                h.kind = HandlerKind::eos;
            } else {
                h.kind = lifecycle_kind_of<C>::value;
            }
            using B = Binder<InputList, OutputList, Params, Srcs>;
            auto use_idx = src_indices<typename RU::srcs>::get();
            for (std::size_t k = 0; k < use_idx.size(); ++k) h.uses.push_back({use_idx[k], B::optional_at(first_use + k)});
            h.emits = src_indices<typename RE::srcs>::get();
            thunks.push_back(make_thunk<InputList, OutputList, Srcs>(c.fn));
            d.handlers.push_back(std::move(h));
        }
    }
}

template <class Cls, class InputList, class OutputList, class CallList, std::size_t NI, class Tuple, std::size_t... I,
          class... Cs>
void add_all_declared(BlockDescriptor& d, std::vector<Thunk>& thunks, const Tuple& cs, std::index_sequence<I...>,
                      tlist<Cs...>) {
    (add_declared<Cls, InputList, OutputList, CallList, NI, I, Cs...>(d, thunks, std::get<I>(cs)), ...);
}

// Builds the descriptor shared by plain-function and class blocks.
// Cls is void for plain functions; short_fn is the single-handler shorthand (function pointer or &Cls::operator()).
template <class Cls, class ShortFn, class... Cs>
BlockDescriptor build_block(const char* name, ShortFn short_fn, const Cs&... cs) {
    static_assert(count_inst<InputsClause, Cs...> <= 1 && count_inst<OutputsClause, Cs...> <= 1 &&
                      count_inst<OptionsClause, Cs...> <= 1 && count_inst<PeriodClause, Cs...> <= 1,
                  "fw: INPUTS, OUTPUTS, OPTIONS and PERIOD may each appear at most once");
    static_assert(count_if<is_on_eos, Cs...> <= 1, "fw: ON_EOS may appear at most once");

    auto ins = get_clause<InputsClause>(cs...);
    auto outs = get_clause<OutputsClause>(cs...);
    auto opts = get_clause<OptionsClause>(cs...);
    using DeclIns = typename ports_of<decltype(ins)>::type;
    using InputList = typename tconcat<DeclIns, typename on_ports<Cs...>::type>::type;
    using OutputList = typename ports_of<decltype(outs)>::type;
    using CallList = typename call_ports<Cs...>::type;
    using ServeList = typename serve_ports<Cs...>::type;
    constexpr std::size_t NI = tlen<DeclIns>::value;
    constexpr std::size_t NO = tlen<OutputList>::value;

    constexpr bool multi = count_if<is_on, Cs...> + count_if<is_on_period, Cs...> + count_if<is_calls, Cs...> +
                               count_if<is_serves, Cs...> >
                           0;
    constexpr bool has_period = count_inst<PeriodClause, Cs...> == 1;
    constexpr bool reentrant = options_reentrant<decltype(opts)>::value;

    static_assert(names_unique<typename tconcat<InputList, OutputList, CallList, ServeList>::type>::value,
                  "fw: port names (inputs, outputs, call and serve ports) must be unique within a block");

    BlockDescriptor d;
    d.name = name;
    d.inputs = in_descs(ins.ports, std::make_index_sequence<NI>{});
    d.outputs = out_descs(outs.ports, std::make_index_sequence<NO>{});
    d.options = opts.opts;
    auto thunks = std::make_shared<std::vector<Thunk>>();

    if constexpr (!multi) {
        // Single-handler shorthand: handler 0
        constexpr std::size_t n_sources = count_policy<trigger_t, DeclIns>::value +
                                          (count_policy<sync_t, DeclIns>::value > 0 ? 1 : 0) + (has_period ? 1 : 0);
        static_assert(n_sources <= 1,
                      "fw: a block with two or more independent trigger sources (trigger ports, a set of sync ports, "
                      "PERIOD) must use FW_REGISTER_ALGORITHM_CLASS with ON / ON_PERIOD giving each source its own "
                      "handler (§4.1)");
        static_assert(n_sources >= 1, "fw: block has no trigger source (trigger / sync port or PERIOD) and would never run");
        using sig = fn_sig<ShortFn>;
        static_assert(std::is_void_v<typename sig::ret>, "fw: algorithm functions must return void; results go through output parameters");
        using Srcs = typename positional<std::make_index_sequence<NI>, std::make_index_sequence<NO>>::type;
        using B = Binder<InputList, OutputList, bound_params_t<ShortFn>, Srcs>;
        thunks->push_back(make_thunk<InputList, OutputList, Srcs>(short_fn));

        HandlerDesc h;
        h.name = std::is_void_v<Cls> ? std::string(name) : std::string("operator()");
        h.kind = has_period ? HandlerKind::period : HandlerKind::data;
        for (std::size_t i = 0; i < NI; ++i) {
            if (d.inputs[i].trigger == Trigger::latest) h.uses.push_back({i, B::optional_at(i)});
            else h.trigger_ports.push_back(i);
        }
        for (std::size_t j = 0; j < NO; ++j) h.emits.push_back(j);
        if constexpr (has_period) h.period = get_clause<PeriodClause>(cs...).spec;
        d.handlers.push_back(std::move(h));
    } else {
        static_assert(!std::is_void_v<Cls>, "fw: ON / ON_PERIOD need a class; use FW_REGISTER_ALGORITHM_CLASS");
        static_assert(count_policy<trigger_t, DeclIns>::value == 0 && count_policy<sync_t, DeclIns>::value == 0,
                      "fw: with two or more data handlers, INPUTS holds only latest ports; declare each trigger port "
                      "with ON (and a sync group with ON_SYNC, M5) (§4.1)");
        static_assert(!has_period, "fw: with ON / ON_PERIOD handlers, declare the timer with ON_PERIOD instead of PERIOD (§4.1)");
        static_assert(!reentrant,
                      "fw: FW_REENTRANT is only allowed on blocks with a single data handler (§4.1); to run queries "
                      "and updates in parallel, put the shared state in a fw::Shared resource and split the block");
        static_assert(all_latest_used<DeclIns, Cs...>::value,
                      "fw: a latest port in INPUTS is not used by any handler; add it to a USES or remove it");
        static_assert(all_outputs_emitted<OutputList, Cs...>::value,
                      "fw: an output is not emitted by any handler; add it to an EMITS or remove it");
        static_assert(all_calls_used<CallList, Cs...>::value,
                      "fw: a CALLS port is not used by any handler; add it to the USES of the handler that calls it");
    }

    add_all_declared<Cls, InputList, OutputList, CallList, NI>(d, *thunks, std::forward_as_tuple(cs...),
                                                     std::index_sequence_for<Cs...>{}, tlist<Cs...>{});

    std::shared_ptr<const std::vector<Thunk>> shared = thunks;
    if constexpr (std::is_void_v<Cls>) {
        d.create = [shared] { return std::unique_ptr<BlockInstance>(new FunctionBlock(shared)); };
    } else {
        static_assert(std::is_default_constructible_v<Cls>, "fw: block classes must be default constructible");
        d.create = [shared] { return std::unique_ptr<BlockInstance>(new ClassBlock<Cls>(shared)); };
    }
    return d;
}

template <auto Fn, class... Cs>
BlockDescriptor build_function(const char* name, const Cs&... cs) {
    static_assert(std::is_pointer_v<decltype(Fn)> && std::is_function_v<std::remove_pointer_t<decltype(Fn)>>,
                  "fw: FW_REGISTER_ALGORITHM needs a plain function; use FW_REGISTER_ALGORITHM_CLASS for stateful blocks");
    return build_block<void>(name, Fn, cs...);
}

template <class Cls, class... Cs>
BlockDescriptor build_class(const char* name, const Cs&... cs) {
    static_assert(std::is_class_v<Cls>, "fw: FW_REGISTER_ALGORITHM_CLASS needs a class");
    constexpr bool multi = count_if<is_on, Cs...> + count_if<is_on_period, Cs...> + count_if<is_calls, Cs...> +
                               count_if<is_serves, Cs...> >
                           0;
    if constexpr (multi) {
        return build_block<Cls>(name, nullptr, cs...);
    } else {
        static_assert(has_call_op<Cls>::value,
                      "fw: a class block with a single handler implements operator(); with several handlers, declare "
                      "them with ON / ON_PERIOD (§4.1)");
        if constexpr (has_call_op<Cls>::value) return build_block<Cls>(name, &Cls::operator(), cs...);
        else return BlockDescriptor{};
    }
}

inline bool register_block(BlockDescriptor d, const char* file, int line) {
    d.source_file = file;
    d.source_line = line;
    return Registry::instance().add(std::move(d));
}

}  // namespace fw::detail

// ---- Macros ----
// Each keyword position is validated by probing: FW_IS_<KIND>_<keyword> expands to FW_PP_PROBE only for
// known keywords. Unknown ones report FW_PP_ERROR and leave a harmless placeholder in the expression.

#define FW_DETAIL_NOTHING(x)

// Clauses
#define FW_IS_CLAUSE_INPUTS(...) FW_PP_PROBE
#define FW_IS_CLAUSE_OUTPUTS(...) FW_PP_PROBE
#define FW_IS_CLAUSE_OPTIONS(...) FW_PP_PROBE
#define FW_IS_CLAUSE_PERIOD(...) FW_PP_PROBE
#define FW_IS_CLAUSE_ON(...) FW_PP_PROBE
#define FW_IS_CLAUSE_ON_PERIOD(...) FW_PP_PROBE
#define FW_IS_CLAUSE_ON_EOS(...) FW_PP_PROBE
#define FW_IS_CLAUSE_ON_CONFIGURE(...) FW_PP_PROBE
#define FW_IS_CLAUSE_ON_ACTIVATE(...) FW_PP_PROBE
#define FW_IS_CLAUSE_ON_DEACTIVATE(...) FW_PP_PROBE
#define FW_IS_CLAUSE_ON_CLEANUP(...) FW_PP_PROBE
#define FW_IS_CLAUSE_CALLS(...) FW_PP_PROBE
#define FW_IS_CLAUSE_SERVES(...) FW_PP_PROBE
#define FW_DETAIL_CLAUSE(c) FW_PP_IIF(FW_PP_CHECK(FW_IS_CLAUSE_##c))(FW_DETAIL_CLAUSE_OK, FW_DETAIL_CLAUSE_BAD)(c)
#define FW_DETAIL_CLAUSE_OK(c) FW_CLAUSE_##c
#define FW_DETAIL_CLAUSE_BAD(c) \
    FW_PP_ERROR("fw: unknown clause; accepted are INPUTS, OUTPUTS, OPTIONS, PERIOD, ON, ON_PERIOD, ON_EOS, ON_CONFIGURE, ON_ACTIVATE, ON_DEACTIVATE, ON_CLEANUP, CALLS, SERVES (RESOURCES, ON_SYNC, SYNC_TIMEOUT and PARAMS arrive with M4 / M5)") \
    ::fw::detail::BadKeyword {}
#define FW_DETAIL_CLAUSES(...) __VA_OPT__(, FW_PP1_MAP(FW_DETAIL_CLAUSE, __VA_ARGS__))

#define FW_CLAUSE_INPUTS(...) ::fw::detail::make_inputs(FW_PP2_MAP(FW_DETAIL_IN_PORT, __VA_ARGS__))
#define FW_CLAUSE_OUTPUTS(...) ::fw::detail::make_outputs(FW_PP2_MAP(FW_DETAIL_OUT_PORT, __VA_ARGS__))
#define FW_CLAUSE_OPTIONS(...) ::fw::detail::make_options(FW_PP2_MAP(FW_DETAIL_BLOCK_OPT, __VA_ARGS__))
#define FW_CLAUSE_PERIOD(t, ...) ::fw::detail::make_period(t __VA_OPT__(, FW_PP2_MAP(FW_DETAIL_PERIOD_OPT, __VA_ARGS__)))
#define FW_CLAUSE_ON(port, fn, ...) \
    ::fw::detail::make_on(FW_DETAIL_IN_PORT(port), fn, #fn __VA_OPT__(, FW_PP2_MAP(FW_DETAIL_HANDLER_OPT, __VA_ARGS__)))
#define FW_CLAUSE_ON_PERIOD(t, fn, ...) \
    ::fw::detail::make_on_period(t, fn, #fn __VA_OPT__(, FW_PP2_MAP(FW_DETAIL_HANDLER_OPT, __VA_ARGS__)))
#define FW_CLAUSE_ON_EOS(fn, ...) \
    ::fw::detail::make_on_eos(fn, #fn __VA_OPT__(, FW_PP2_MAP(FW_DETAIL_HANDLER_OPT, __VA_ARGS__)))
#define FW_DETAIL_LIFECYCLE(kind, fn, ...) \
    ::fw::detail::make_lifecycle<::fw::HandlerKind::kind>(fn, #fn __VA_OPT__(, FW_PP2_MAP(FW_DETAIL_HANDLER_OPT, __VA_ARGS__)))
#define FW_CLAUSE_ON_CONFIGURE(...) FW_DETAIL_LIFECYCLE(configure, __VA_ARGS__)
#define FW_CLAUSE_ON_ACTIVATE(...) FW_DETAIL_LIFECYCLE(activate, __VA_ARGS__)
#define FW_CLAUSE_ON_DEACTIVATE(...) FW_DETAIL_LIFECYCLE(deactivate, __VA_ARGS__)
#define FW_CLAUSE_ON_CLEANUP(...) FW_DETAIL_LIFECYCLE(cleanup, __VA_ARGS__)
#define FW_CLAUSE_CALLS(port, fn, ...) \
    ::fw::detail::make_calls(FW_DETAIL_CALL_PORT(port), fn, #fn __VA_OPT__(, FW_PP2_MAP(FW_DETAIL_HANDLER_OPT, __VA_ARGS__)))
#define FW_CLAUSE_SERVES(port, fn, ...) \
    ::fw::detail::make_serves(FW_DETAIL_SERVE_PORT(port), fn, #fn __VA_OPT__(, FW_PP2_MAP(FW_DETAIL_HANDLER_OPT, __VA_ARGS__)))

// Call and serve ports
#define FW_DETAIL_CALL_PORT(p) FW_DETAIL_CALL_PORT_I p
#define FW_DETAIL_CALL_PORT_I(name, Srv, ...) \
    ::fw::detail::call_port<Srv, FW_CSTR(name)>(__VA_OPT__(FW_PP3_MAP(FW_DETAIL_CALL_OPT, __VA_ARGS__)))
#define FW_DETAIL_SERVE_PORT(p) FW_DETAIL_SERVE_PORT_I p
#define FW_DETAIL_SERVE_PORT_I(name, Srv) ::fw::detail::serve_port<Srv, FW_CSTR(name)>()
#define FW_IS_CALL_OPT_MAX_INFLIGHT(...) FW_PP_PROBE
#define FW_IS_CALL_OPT_TIMEOUT(...) FW_PP_PROBE
#define FW_DETAIL_CALL_OPT(o) FW_PP_IIF(FW_PP_CHECK(FW_IS_CALL_OPT_##o))(FW_DETAIL_CALL_OPT_OK, FW_DETAIL_CALL_OPT_BAD)(o)
#define FW_DETAIL_CALL_OPT_OK(o) FW_CALL_OPT_##o
#define FW_DETAIL_CALL_OPT_BAD(o) FW_PP_ERROR("fw: unknown call port option; expected MAX_INFLIGHT(n) or TIMEOUT(t)") ::fw::detail::BadKeyword {}
#define FW_CALL_OPT_MAX_INFLIGHT(n) ::fw::detail::MaxInflightOpt{n}
#define FW_CALL_OPT_TIMEOUT(t) ::fw::detail::TimeoutOpt(t)

// Ports
// Keyword checks are emitted before the port expression: when a type was split at a top-level comma,
// the compiler then reports our message before its own errors about the broken type.
#define FW_DETAIL_IN_PORT(p) FW_DETAIL_IN_PORT_I p
#define FW_DETAIL_IN_PORT_I(name, T, pol, ...)                                                   \
    FW_DETAIL_CHECK_POLICY(pol) __VA_OPT__(FW_PP3_SEQ(FW_DETAIL_CHECK_PORT_OPT, __VA_ARGS__))     \
    ::fw::detail::in_port<T, FW_CSTR(name)>(FW_DETAIL_POLICY(pol) __VA_OPT__(, FW_PP3_MAP(FW_DETAIL_PORT_OPT, __VA_ARGS__)))
#define FW_DETAIL_OUT_PORT(p) FW_DETAIL_OUT_PORT_I p
#define FW_DETAIL_OUT_PORT_I(name, T, ...)                                                       \
    __VA_OPT__(FW_PP3_SEQ(FW_DETAIL_CHECK_PORT_OPT, __VA_ARGS__))                                 \
    ::fw::detail::out_port<T, FW_CSTR(name)>(__VA_OPT__(FW_PP3_MAP(FW_DETAIL_PORT_OPT, __VA_ARGS__)))

// Trigger policies
#define FW_IS_POLICY_trigger FW_PP_PROBE
#define FW_IS_POLICY_latest FW_PP_PROBE
#define FW_IS_POLICY_sync FW_PP_PROBE
#define FW_DETAIL_IS_POLICY(pol) FW_PP_CHECK(FW_IS_POLICY_##pol)
#define FW_DETAIL_CHECK_POLICY(pol) FW_PP_IIF(FW_DETAIL_IS_POLICY(pol))(FW_DETAIL_NOTHING, FW_DETAIL_CHECK_POLICY_BAD)(pol)
// Each message is a single string literal: GCC's #pragma GCC error keeps only the first literal.
#define FW_DETAIL_CHECK_POLICY_BAD(pol) \
    FW_PP_ERROR("fw: invalid trigger policy; expected trigger, latest or sync. If the port type contains a top-level comma (e.g. std::map<K, V>), declare an alias first: using MyMap = std::map<K, V>;")
#define FW_DETAIL_POLICY(pol) FW_PP_IIF(FW_DETAIL_IS_POLICY(pol))(FW_DETAIL_POLICY_OK, FW_DETAIL_POLICY_BAD)(pol)
#define FW_DETAIL_POLICY_OK(pol) FW_POLICY_##pol {}
#define FW_DETAIL_POLICY_BAD(pol) ::fw::detail::trigger_t {}
#define FW_POLICY_trigger ::fw::detail::trigger_t
#define FW_POLICY_latest ::fw::detail::latest_t
#define FW_POLICY_sync ::fw::detail::sync_t

// Port options
#define FW_IS_PORT_OPT_QUEUE(...) FW_PP_PROBE
#define FW_IS_PORT_OPT_INIT(...) FW_PP_PROBE
#define FW_IS_PORT_OPT_MAX_WAIT(...) FW_PP_PROBE
#define FW_IS_PORT_OPT_STREAM(...) FW_PP_PROBE
#define FW_DETAIL_IS_PORT_OPT(o) FW_PP_CHECK(FW_IS_PORT_OPT_##o)
#define FW_DETAIL_CHECK_PORT_OPT(o) FW_PP_IIF(FW_DETAIL_IS_PORT_OPT(o))(FW_DETAIL_NOTHING, FW_DETAIL_CHECK_PORT_OPT_BAD)(o)
#define FW_DETAIL_CHECK_PORT_OPT_BAD(o) \
    FW_PP_ERROR("fw: unknown port option; expected QUEUE(n, drop_oldest / drop_newest), INIT(v), MAX_WAIT(t) or STREAM(n). If the port type contains a top-level comma (e.g. std::map<K, V>), declare an alias first: using MyMap = std::map<K, V>;")
#define FW_DETAIL_PORT_OPT(o) FW_PP_IIF(FW_DETAIL_IS_PORT_OPT(o))(FW_DETAIL_PORT_OPT_OK, FW_DETAIL_PORT_OPT_BAD)(o)
#define FW_DETAIL_PORT_OPT_OK(o) FW_PORT_OPT_##o
#define FW_DETAIL_PORT_OPT_BAD(o) ::fw::detail::BadKeyword {}
#define FW_PORT_OPT_QUEUE(n, pol) ::fw::detail::QueueOpt{n, ::fw::QueuePolicy::pol}
#define FW_PORT_OPT_INIT(...) ::fw::detail::make_init(__VA_ARGS__)
#define FW_PORT_OPT_MAX_WAIT(t) ::fw::detail::MaxWaitOpt(t)
#define FW_PORT_OPT_STREAM(n) ::fw::detail::StreamOpt{n}

// Handler options
#define FW_IS_HOPT_USES(...) FW_PP_PROBE
#define FW_IS_HOPT_EMITS(...) FW_PP_PROBE
#define FW_IS_HOPT_MAX_WAIT(...) FW_PP_PROBE
#define FW_IS_HOPT_catchup FW_PP_PROBE
#define FW_DETAIL_HANDLER_OPT(o) FW_PP_IIF(FW_PP_CHECK(FW_IS_HOPT_##o))(FW_DETAIL_HANDLER_OPT_OK, FW_DETAIL_HANDLER_OPT_BAD)(o)
#define FW_DETAIL_HANDLER_OPT_OK(o) FW_HOPT_##o
#define FW_DETAIL_HANDLER_OPT_BAD(o) \
    FW_PP_ERROR("fw: unknown handler option; expected USES(...), EMITS(...), MAX_WAIT(t) or catchup") ::fw::detail::BadKeyword {}
#define FW_DETAIL_NAME(s) FW_CSTR(s)
#define FW_HOPT_USES(...) ::fw::detail::Uses<FW_PP3_MAP(FW_DETAIL_NAME, __VA_ARGS__)> {}
#define FW_HOPT_EMITS(...) ::fw::detail::Emits<FW_PP3_MAP(FW_DETAIL_NAME, __VA_ARGS__)> {}
#define FW_HOPT_MAX_WAIT(t) ::fw::detail::MaxWaitOpt(t)
#define FW_HOPT_catchup ::fw::detail::catchup_t {}

// Block options
#define FW_IS_BLOCK_OPT_FW_REENTRANT FW_PP_PROBE
#define FW_IS_BLOCK_OPT_MAX_WAIT(...) FW_PP_PROBE
#define FW_IS_BLOCK_OPT_THREADS(...) FW_PP_PROBE
#define FW_IS_BLOCK_OPT_RESTART_PROCESS FW_PP_PROBE
#define FW_IS_BLOCK_OPT_SYNC_EXACT FW_PP_PROBE
#define FW_DETAIL_BLOCK_OPT(o) FW_PP_IIF(FW_PP_CHECK(FW_IS_BLOCK_OPT_##o))(FW_DETAIL_BLOCK_OPT_OK, FW_DETAIL_BLOCK_OPT_BAD)(o)
#define FW_DETAIL_BLOCK_OPT_OK(o) FW_BLOCK_OPT_##o
#define FW_DETAIL_BLOCK_OPT_BAD(o) \
    FW_PP_ERROR("fw: unknown block option; expected FW_REENTRANT, MAX_WAIT(t), THREADS(n), RESTART_PROCESS or SYNC_EXACT") \
    ::fw::detail::BadKeyword {}
#define FW_BLOCK_OPT_FW_REENTRANT ::fw::detail::ReentrantOpt{}
#define FW_BLOCK_OPT_MAX_WAIT(t) ::fw::detail::MaxWaitOpt(t)
#define FW_BLOCK_OPT_THREADS(n) ::fw::detail::ThreadsOpt{n}
#define FW_BLOCK_OPT_RESTART_PROCESS ::fw::detail::RestartProcessOpt{}
#define FW_BLOCK_OPT_SYNC_EXACT ::fw::detail::SyncExactOpt{}

// PERIOD options
#define FW_IS_PERIOD_OPT_catchup FW_PP_PROBE
#define FW_DETAIL_PERIOD_OPT(o) FW_PP_IIF(FW_PP_CHECK(FW_IS_PERIOD_OPT_##o))(FW_DETAIL_PERIOD_OPT_OK, FW_DETAIL_PERIOD_OPT_BAD)(o)
#define FW_DETAIL_PERIOD_OPT_OK(o) FW_PERIOD_OPT_##o
#define FW_DETAIL_PERIOD_OPT_BAD(o) FW_PP_ERROR("fw: unknown PERIOD option; expected catchup") ::fw::detail::BadKeyword {}
#define FW_PERIOD_OPT_catchup ::fw::detail::catchup_t{}

#define FW_DETAIL_REGISTER(expr)                                                                \
    namespace {                                                                                 \
    const bool FW_PP_CAT(fw_registered_block_, __LINE__) = ::fw::detail::register_block([] {   \
        using namespace std::chrono_literals;                                                   \
        return expr;                                                                            \
    }(), __FILE__, __LINE__);                                                                   \
    }

#define FW_REGISTER_ALGORITHM(fn, ...) \
    FW_DETAIL_REGISTER(::fw::detail::build_function<&fn>(#fn FW_DETAIL_CLAUSES(__VA_ARGS__)))

#define FW_REGISTER_ALGORITHM_CLASS(Cls, ...) \
    FW_DETAIL_REGISTER(::fw::detail::build_class<Cls>(#Cls FW_DETAIL_CLAUSES(__VA_ARGS__)))
