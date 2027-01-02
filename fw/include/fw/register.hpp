#pragma once

// Registration macros: FW_REGISTER_ALGORITHM, FW_REGISTER_ALGORITHM_CLASS, FW_REGISTER_DRIVER,
// FW_REGISTER_BT_ACTION(_CLASS), FW_REGISTER_BT_CONDITION(_CLASS); FW_REGISTER_DEVICE is in fw/device.hpp.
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
#include "fw/detail/pp.hpp"
#include "fw/detail/signature.hpp"
#include "fw/detail/wire_codec.hpp"
#include "fw/file.hpp"
#include "fw/params.hpp"
#include "fw/registry.hpp"
#include "fw/resource.hpp"
#include "fw/tiled_map.hpp"

namespace fw::detail {

// ---- Type lists ----
template <class... T> struct tlist {};

template <class L> struct tlen;
template <class... T> struct tlen<tlist<T...>> {
    static constexpr std::size_t value = sizeof...(T);
};

template <std::size_t I, class L> struct tat;
template <std::size_t I, class... T> struct tat<I, tlist<T...>> {
    using type = std::tuple_element_t<I, std::tuple<T...>>;
};

template <class... L> struct tconcat {
    using type = tlist<>;
};
template <class... A> struct tconcat<tlist<A...>> {
    using type = tlist<A...>;
};
template <class... A, class... B, class... Rest>
struct tconcat<tlist<A...>, tlist<B...>, Rest...> {
    using type = typename tconcat<tlist<A..., B...>, Rest...>::type;
};

template <class> inline constexpr bool always_false = false;
inline constexpr std::size_t npos = static_cast<std::size_t>(-1);

template <template <class...> class C, class T> struct is_inst : std::false_type {};
template <template <class...> class C, class... A> struct is_inst<C, C<A...>> : std::true_type {};
template <template <class...> class C, class... Ts>
inline constexpr std::size_t count_inst = (std::size_t{0} + ... + std::size_t{is_inst<C, Ts>::value});
template <class T, class... Ts>
inline constexpr std::size_t count_same = (std::size_t{0} + ... + std::size_t{std::is_same_v<T, Ts>});

template <template <class...> class C, class... Ts> struct first_inst {
    using type = C<>;
};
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
template <char... A> struct trim<cstr<A...>> {
    using type = cstr<A...>;
};
template <char... A, char... Rest> struct trim<cstr<A...>, '\0', Rest...> {
    using type = cstr<A...>;
};
template <char... A, char C, char... Rest> struct trim<cstr<A...>, C, Rest...> {
    using type = typename trim<cstr<A..., C>, Rest...>::type;
};

template <std::size_t N>
constexpr char char_at(const char (&s)[N], std::size_t i) {
    return i < N ? s[i] : '\0';
}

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
struct trigger_t {
    static constexpr Trigger value = Trigger::trigger;
};
struct latest_t {
    static constexpr Trigger value = Trigger::latest;
};
struct sync_t {
    static constexpr Trigger value = Trigger::sync;
};
// BT algorithms: fw::InOut<T>
struct inout_t {
    static constexpr Trigger value = Trigger::latest;
};
struct catchup_t {};

struct QueueOpt {
    std::size_t depth;
    QueuePolicy policy;
};
template <class V> struct InitOpt {
    V value;
};
template <class V> InitOpt<V> make_init(V v) { return {std::move(v)}; }
struct MaxWaitOpt {
    MaxWait w;
    template <class R, class P>
    MaxWaitOpt(std::chrono::duration<R, P> d) : w{false, std::chrono::duration_cast<Duration>(d)} {}
    MaxWaitOpt(Unbounded) : w{true, {}} {}
};
struct StreamOpt {
    std::size_t n;
};
struct GuaranteedOpt {};  // GUARANTEED: filesystem plugin outputs
struct CoalesceOpt {};    // COALESCE: only the latest matters; an item replaced is superseded, not lost
// PREFIX("x"): filesystem plugins
struct PrefixClause {
    const char* prefix;
};
struct OneInstanceClause {};                // ONE_INSTANCE: one instance of a file in the whole graph
template <class T> struct ParamsClause {};  // PARAMS(T): a driver's parameter port
// ON_FILE_CHANGED: filesystem plugins
template <class Fn> struct FileChangedClause {
    Fn fn;
};
template <class Fn> FileChangedClause<Fn> make_file_changed(Fn fn) { return {fn}; }
template <class C> struct params_of;
template <class T> struct params_of<ParamsClause<T>> {
    using type = T;
};
struct ReentrantOpt {};
struct ThreadsOpt {
    std::size_t n;
};
struct RestartProcessOpt {};
struct SyncExactOpt {};
struct SyncSlopOpt {
    Duration t;
    template <class R, class P>
    explicit SyncSlopOpt(std::chrono::duration<R, P> d) : t(std::chrono::duration_cast<Duration>(d)) {}
};
// Placeholder after a reported keyword error, so the user sees only the FW_PP_ERROR message
struct BadKeyword {};

// ---- Ports ----
template <class T, class Pol, class Name, bool HasQueue = false>
struct InPort {
    using type = T;
    using policy = Pol;
    using name = Name;
    static constexpr bool has_queue = HasQueue;  // QUEUE(...) was given (a plugin's write port needs it)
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
struct count_policy<Pol, tlist<P...>> {
    static constexpr std::size_t value = count_same<Pol, typename P::policy...>;
};

template <class T> void apply_in(InputPortDesc& d, QueueOpt o) { d.queue = QueueSpec{o.depth, o.policy}; }
template <class T> void apply_in(InputPortDesc& d, MaxWaitOpt o) { d.max_wait = o.w; }
template <class T, class V>
void apply_in(InputPortDesc& d, InitOpt<V> o) {
    d.init = AnyMsg{type_id<T>(), Time{0}, nullptr, std::make_shared<T>(T(std::move(o.value)))};
}
template <class T> void apply_in(InputPortDesc&, BadKeyword) {}
template <class T> void apply_in(InputPortDesc& d, CoalesceOpt) { d.coalesce = true; }
template <class T>
void apply_in(InputPortDesc&, GuaranteedOpt) {
    static_assert(always_false<T>, "fw: GUARANTEED belongs to the outputs of a filesystem plugin");
}
template <class T, class O>
void apply_in(InputPortDesc&, O) {
    static_assert(always_false<O>, "fw: option not valid on an input port (STREAM is for output ports)");
}

template <class T, class Name, class Pol, class... Opts>
InPort<T, Pol, Name, (std::is_same_v<Opts, QueueOpt> || ...)> in_port(Pol, Opts... opts) {
    static_assert(count_inst<InitOpt, Opts...> == 0 || std::is_same_v<Pol, latest_t>,
                  "fw: INIT applies to latest ports: it is the value a handler reads before the first message");
    InPort<T, Pol, Name, (std::is_same_v<Opts, QueueOpt> || ...)> p;
    p.desc.name = std::string(Name::view);
    {
        const TypeInfo t = type_info<T>();
        p.desc.type = t.id;
        p.desc.wire = t.wire;
        p.desc.stamped = t.stamped;
        p.desc.codec = detail::codec_for<T>();
        p.desc.type_cpp = t.cpp;
        p.desc.type_file = t.file;
    }
    p.desc.trigger = Pol::value;
    p.desc.inout = std::is_same_v<Pol, inout_t>;
    if constexpr (ParamsTraits<T>::declared) p.desc.params = &params_schema<T>();
    (apply_in<T>(p.desc, std::move(opts)), ...);
    return p;
}

inline void apply_out(OutputPortDesc& d, StreamOpt o) { d.stream = o.n; }
inline void apply_out(OutputPortDesc& d, GuaranteedOpt) { d.guaranteed = true; }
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
        p.desc.type_cpp = t.cpp;
        p.desc.type_file = t.file;
        p.desc.view = t.view;
        p.desc.view_codec = detail::view_codec_for<T>();
    }
    if constexpr (ParamsTraits<T>::declared) p.desc.params = &params_schema<T>();  // a proposal
    (apply_out(p.desc, opts), ...);
    return p;
}

// ---- Resource ports ----
template <class T>
std::shared_ptr<void> cow_copy(const void* p) {
    const T& from = *static_cast<const T*>(p);
    auto c = std::make_shared<T>(from);
    AdoptFn adopt;
    cow_map_pairs(*c, from, adopt);
    return c;
}
template <class T>
void cow_freeze(void* p) {
    FreezeFn f;
    cow_maps(*static_cast<T*>(p), f);
}
template <class T>
void cow_bind(void* p, TileAccount* a) {
    BindFn f{a};
    cow_maps(*static_cast<T*>(p), f);
}
template <class T>
void cow_count(const void* p, std::int64_t& tiles, std::int64_t& bytes) {
    CountFn f;
    cow_maps(*static_cast<const T*>(p), f);
    tiles = f.tiles;
    bytes = f.bytes;
}
template <class T>
inline const CowOps cow_ops{&cow_copy<T>, &cow_freeze<T>, &cow_bind<T>, &cow_count<T>};

struct res_read_t {
    static constexpr bool write = false, read_write = false;
};
struct res_write_t {
    static constexpr bool write = true, read_write = false;
};
// fw::File
struct res_read_write_t {
    static constexpr bool write = true, read_write = true;
};
struct res_opt_NONBLOCKING {};

// store:: fw_save(const T&, const std::filesystem::path&) and fw_load(T&, const std::filesystem::path&), by ADL
template <class T, class = void>
struct has_store : std::false_type {};
template <class T>
struct has_store<T,
                 std::void_t<decltype(fw_save(std::declval<const T&>(), std::declval<const std::filesystem::path&>())),
                             decltype(fw_load(std::declval<T&>(), std::declval<const std::filesystem::path&>()))>>
    : std::true_type {};
template <class T>
void store_save(const void* p, const std::string& path) {
    fw_save(*static_cast<const T*>(p), std::filesystem::path(path));
}
template <class T>
void store_load(void* p, const std::string& path) {
    fw_load(*static_cast<T*>(p), std::filesystem::path(path));
}

template <class T, class Name, bool Write, bool NonBlocking>
struct ResPort {
    using type = T;
    using name = Name;
    static constexpr bool write = Write;
    static constexpr bool nonblocking = NonBlocking;
    ResourcePortDesc desc;
};

template <class T, class Name, class Mode, class... Opts>
ResPort<T, Name, Mode::write, (std::is_same_v<Opts, res_opt_NONBLOCKING> || ...)> res_port(Mode, Opts...) {
    constexpr bool nb = (std::is_same_v<Opts, res_opt_NONBLOCKING> || ...);
    static_assert(!(nb && Mode::write),
                  "fw: NONBLOCKING applies to read resources: a writer always waits for its turn");
    static_assert(std::is_default_constructible_v<T>,
                  "fw: a resource type is default constructible (the box makes it)");
    constexpr bool file = std::is_same_v<T, File>;
    static_assert(!file || !(Mode::write && !Mode::read_write),
                  "fw: a fw::File resource is read or read_write (the plugin owns the file; no lock is taken)");
    static_assert(file || !Mode::read_write, "fw: read_write is for fw::File; a shared resource is read or write");
    static_assert(!(file && nb), "fw: NONBLOCKING does not apply to fw::File: it takes no lock");
    ResPort<T, Name, Mode::write, nb> p;
    p.desc.name = std::string(Name::view);
    p.desc.type = type_id<T>();
    p.desc.write = Mode::write;
    p.desc.nonblocking = nb;
    p.desc.create = []() -> std::shared_ptr<void> { return std::make_shared<T>(); };
    if constexpr (CowTraits<T>::value) p.desc.cow = &cow_ops<T>;
    {
        const TypeInfo t = type_info<T>();
        p.desc.wire = t.wire;
        p.desc.codec = detail::codec_for<T>();
        p.desc.type_cpp = t.cpp;
        p.desc.type_file = t.file;
        p.desc.view = t.view;
        p.desc.view_codec = detail::view_codec_for<T>();
    }
    p.desc.file = file;
    if constexpr (has_store<T>::value) {
        p.desc.save = &store_save<T>;
        p.desc.load = &store_load<T>;
    }
    return p;
}

template <class Ports, std::size_t... I>
std::vector<ResourcePortDesc> res_descs(const Ports& ports, std::index_sequence<I...>) {
    return {std::get<I>(ports).desc...};
}

// ---- Call and serve ports ----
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

struct MaxInflightOpt {
    std::size_t n;
};
struct TimeoutOpt {
    Duration d;
    template <class R, class P>
    TimeoutOpt(std::chrono::duration<R, P> t) : d(std::chrono::duration_cast<Duration>(t)) {}
};
inline void apply_call(CallPortDesc& d, MaxInflightOpt o) { d.max_inflight = o.n; }
inline void apply_call(CallPortDesc& d, TimeoutOpt o) { d.timeout = o.d; }
inline void apply_call(CallPortDesc&, BadKeyword) {}

template <class Srv> struct has_srv_types {
    template <class U> static auto test(int)
        -> decltype(std::declval<typename U::Request>(), std::declval<typename U::Response>(), std::true_type{});
    template <class> static std::false_type test(...);
    static constexpr bool value = decltype(test<Srv>(0))::value;
};

template <class Srv, class Name, class... Opts>
CallPort<Srv, Name> call_port(Opts... opts) {
    static_assert(has_srv_types<Srv>::value, "fw: a service type needs nested Request and Response types");
    CallPort<Srv, Name> p;
    p.desc.name = std::string(Name::view);
    p.desc.request = type_id<typename Srv::Request>();
    p.desc.response = type_id<typename Srv::Response>();
    (apply_call(p.desc, opts), ...);
    return p;
}

template <class Srv, class Name>
ServePort<Srv, Name> serve_port() {
    static_assert(has_srv_types<Srv>::value, "fw: a service type needs nested Request and Response types");
    ServePort<Srv, Name> p;
    p.desc.name = std::string(Name::view);
    p.desc.request = type_id<typename Srv::Request>();
    p.desc.response = type_id<typename Srv::Response>();
    return p;
}

// ---- Block clauses ----
template <class... Ps> struct InputsClause {
    std::tuple<Ps...> ports;
};
template <class... Ps> struct OutputsClause {
    std::tuple<Ps...> ports;
};
// RESOURCES
template <class... Ps> struct ResourcesClause {
    std::tuple<Ps...> ports;
};
template <class... Os> struct OptionsClause {
    BlockOptions opts;
};
template <class...> struct PeriodClause {
    PeriodSpec spec;
};

template <class... Ps> InputsClause<Ps...> make_inputs(Ps... ps) { return {{std::move(ps)...}}; }
template <class... Ps> OutputsClause<Ps...> make_outputs(Ps... ps) { return {{std::move(ps)...}}; }
template <class... Ps> ResourcesClause<Ps...> make_resources(Ps... ps) { return {{std::move(ps)...}}; }

inline void apply_block(BlockOptions& b, ReentrantOpt) { b.reentrant = true; }
inline void apply_block(BlockOptions& b, MaxWaitOpt o) { b.max_wait = o.w; }
inline void apply_block(BlockOptions& b, ThreadsOpt o) { b.threads = o.n; }
inline void apply_block(BlockOptions& b, RestartProcessOpt) { b.restart_process = true; }
inline void apply_block(BlockOptions& b, SyncExactOpt) { b.sync_exact = true; }
inline void apply_block(BlockOptions& b, SyncSlopOpt o) { b.sync_slop = o.t; }
inline void apply_block(BlockOptions&, BadKeyword) {}

template <class... Opts>
OptionsClause<Opts...> make_options(Opts... opts) {
    static_assert(count_same<SyncExactOpt, Opts...> == 0 || count_same<SyncSlopOpt, Opts...> == 0,
                  "fw: SYNC_SLOP applies to approximate matching; SYNC_EXACT has no slop");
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

// ---- Handler clauses ----
// Member function pointers are kept as values; their types drive all compile-time checks.
template <class... N> struct Uses {};
template <class... N> struct Emits {};

template <class Port, class Fn, class U, class E> struct OnClause {
    Port port;
    Fn fn;
    const char* fn_name;
};
template <class Fn, class U, class E> struct OnPeriodClause {
    PeriodSpec spec;
    Fn fn;
    const char* fn_name;
};
template <class Fn, class U, class E> struct OnEosClause {
    Fn fn;
    const char* fn_name;
};
template <HandlerKind K, class Fn, class U> struct LifecycleClause {
    Fn fn;
    const char* fn_name;
};
template <class Port, class Fn, class U, class E> struct CallsClause {
    Port port;
    Fn fn;
    const char* fn_name;
};
template <class Port, class Fn, class U, class E> struct ServesClause {
    Port port;
    Fn fn;
    const char* fn_name;
};
// SYNC_EXACT or SYNC_SLOP(t) in an ON_SYNC: how this group pairs, whatever OPTIONS says
struct SyncMatch {
    bool given = false;
    bool exact = false;
    std::optional<Duration> slop;
};
template <class Ports, class Fn, class U, class E> struct OnSyncClause {
    Ports ports;
    Fn fn;
    const char* fn_name;
    SyncMatch match;
};
template <class Fn, class U, class E> struct SyncTimeoutClause {
    Duration timeout;
    Fn fn;
    const char* fn_name;
};
// ON_TICK / ON_START / ON_RUNNING / ON_HALTED: BT algorithms
template <HandlerKind K, class Fn, class U, class E> struct BtClause {
    Fn fn;
    const char* fn_name;
};
// Actuators: SAFE_STOP (it EMITS the stop values), ON_EMERGENCY (a trigger port; its function returns bool),
// WATCHDOG(port, d)
template <class Fn, class U, class E> struct SafeStopClause {
    Fn fn;
    const char* fn_name;
};
template <class Port, class Fn, class U> struct EmergencyClause {
    Port port;
    Fn fn;
    const char* fn_name;
};
template <class Name> struct WatchdogClause {
    using name_t = Name;
    Duration d;
};
// ON_READ(&Cls::fn, USES(...)): a device's read (fw/device.hpp)
template <class Fn, class U> struct ReadClause {
    Fn fn;
    const char* fn_name;
};

inline void apply_h(std::optional<MaxWait>& mw, bool&, MaxWaitOpt o) { mw = o.w; }
inline void apply_h(std::optional<MaxWait>&, bool& c, catchup_t) { c = true; }
inline void apply_h(std::optional<MaxWait>&, bool&, BadKeyword) {}
template <class... N> void apply_h(std::optional<MaxWait>&, bool&, Uses<N...>) {}
template <class... N> void apply_h(std::optional<MaxWait>&, bool&, Emits<N...>) {}
inline void apply_h(std::optional<MaxWait>&, bool&, SyncExactOpt) {}
inline void apply_h(std::optional<MaxWait>&, bool&, SyncSlopOpt) {}
template <class O> void apply_match(SyncMatch&, const O&) {}
inline void apply_match(SyncMatch& m, const SyncExactOpt&) { m = {true, true, std::nullopt}; }
inline void apply_match(SyncMatch& m, const SyncSlopOpt& o) { m = {true, false, o.t}; }

template <class... Os>
constexpr bool single_uses_emits() {
    return count_inst<Uses, Os...> <= 1 && count_inst<Emits, Os...> <= 1;
}
// How sync ports pair is ON_SYNC's to say
template <class... Os>
constexpr bool no_sync_match() {
    return count_same<SyncExactOpt, Os...> + count_same<SyncSlopOpt, Os...> == 0;
}

template <class Port, class Fn, class... Os>
auto make_on(Port port, Fn fn, const char* fn_name, Os... os) {
    static_assert(std::is_same_v<typename Port::policy, trigger_t>,
                  "fw: ON takes one trigger port; a group of sync ports goes in ON_SYNC");
    static_assert(single_uses_emits<Os...>(), "fw: USES and EMITS may each appear at most once per handler");
    static_assert(count_same<catchup_t, Os...> == 0, "fw: catchup belongs to ON_PERIOD / PERIOD, not ON");
    static_assert(no_sync_match<Os...>(),
                  "fw: SYNC_EXACT and SYNC_SLOP belong to ON_SYNC, or to OPTIONS for every group");
    std::optional<MaxWait> mw;
    bool catchup = false;
    (apply_h(mw, catchup, os), ...);
    (void)catchup;
    if (mw) port.desc.max_wait = mw;  // ON(..., MAX_WAIT(t)) applies to its trigger port
    return OnClause<Port, Fn, typename first_inst<Uses, Os...>::type, typename first_inst<Emits, Os...>::type>{
        std::move(port), fn, fn_name};
}

template <class... Ps> std::tuple<Ps...> make_sync_ports(Ps... ps) { return {std::move(ps)...}; }

template <class... Ps, class Fn, class... Os>
auto make_on_sync(std::tuple<Ps...> ports, Fn fn, const char* fn_name, Os... os) {
    static_assert(sizeof...(Ps) >= 2, "fw: ON_SYNC aligns two or more ports; a single port goes in ON");
    static_assert(single_uses_emits<Os...>(), "fw: USES and EMITS may each appear at most once per handler");
    static_assert(count_same<catchup_t, Os...> == 0, "fw: catchup belongs to ON_PERIOD / PERIOD, not ON_SYNC");
    static_assert(count_same<SyncExactOpt, Os...> + count_same<SyncSlopOpt, Os...> <= 1,
                  "fw: a group of sync ports pairs by SYNC_EXACT or by SYNC_SLOP(t), not both");
    std::optional<MaxWait> mw;
    bool catchup = false;
    (apply_h(mw, catchup, os), ...);
    (void)catchup;
    if (mw) std::get<0>(ports).desc.max_wait = mw;  // the group's detection is kept on its first port
    SyncMatch match;
    (apply_match(match, os), ...);
    return OnSyncClause<std::tuple<Ps...>, Fn, typename first_inst<Uses, Os...>::type,
                        typename first_inst<Emits, Os...>::type>{std::move(ports), fn, fn_name, match};
}

template <class R, class P, class Fn, class... Os>
auto make_sync_timeout(std::chrono::duration<R, P> t, Fn fn, const char* fn_name, Os...) {
    static_assert(single_uses_emits<Os...>(), "fw: USES and EMITS may each appear at most once per handler");
    static_assert(count_same<catchup_t, Os...> == 0 && count_same<MaxWaitOpt, Os...> == 0 && no_sync_match<Os...>(),
                  "fw: SYNC_TIMEOUT takes only USES and EMITS");
    return SyncTimeoutClause<Fn, typename first_inst<Uses, Os...>::type, typename first_inst<Emits, Os...>::type>{
        std::chrono::duration_cast<Duration>(t), fn, fn_name};
}

template <class Port, class Fn, class... Os>
auto make_calls(Port port, Fn fn, const char* fn_name, Os... os) {
    static_assert(single_uses_emits<Os...>(), "fw: USES and EMITS may each appear at most once per handler");
    static_assert(count_same<catchup_t, Os...> == 0, "fw: catchup belongs to ON_PERIOD / PERIOD, not CALLS");
    static_assert(no_sync_match<Os...>(),
                  "fw: SYNC_EXACT and SYNC_SLOP belong to ON_SYNC, or to OPTIONS for every group");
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
    static_assert(no_sync_match<Os...>(),
                  "fw: SYNC_EXACT and SYNC_SLOP belong to ON_SYNC, or to OPTIONS for every group");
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
    static_assert(no_sync_match<Os...>(),
                  "fw: SYNC_EXACT and SYNC_SLOP belong to ON_SYNC, or to OPTIONS for every group");
    std::optional<MaxWait> mw;
    bool catchup = false;
    (apply_h(mw, catchup, os), ...);
    return OnPeriodClause<Fn, typename first_inst<Uses, Os...>::type, typename first_inst<Emits, Os...>::type>{
        {std::chrono::duration_cast<Duration>(d), catchup}, fn, fn_name};
}

template <class Fn, class... Os>
auto make_on_eos(Fn fn, const char* fn_name, Os...) {
    static_assert(single_uses_emits<Os...>(), "fw: USES and EMITS may each appear at most once per handler");
    static_assert(count_same<MaxWaitOpt, Os...> == 0 && count_same<catchup_t, Os...> == 0 && no_sync_match<Os...>(),
                  "fw: ON_EOS takes only USES and EMITS");
    return OnEosClause<Fn, typename first_inst<Uses, Os...>::type, typename first_inst<Emits, Os...>::type>{fn,
                                                                                                            fn_name};
}

template <HandlerKind K, class Fn, class... Os>
auto make_lifecycle(Fn fn, const char* fn_name, Os...) {
    static_assert(count_inst<Emits, Os...> == 0,
                  "fw: lifecycle callbacks cannot EMITS; outputs at the end of the data go in ON_EOS");
    static_assert(count_inst<Uses, Os...> <= 1, "fw: USES may appear at most once per handler");
    static_assert(count_same<MaxWaitOpt, Os...> == 0 && count_same<catchup_t, Os...> == 0 && no_sync_match<Os...>(),
                  "fw: lifecycle callbacks take only USES");
    return LifecycleClause<K, Fn, typename first_inst<Uses, Os...>::type>{fn, fn_name};
}

template <class Fn, class... Os>
auto make_safe_stop(Fn fn, const char* fn_name, Os...) {
    static_assert(count_inst<Uses, Os...> <= 1 && count_inst<Emits, Os...> <= 1,
                  "fw: USES and EMITS may each appear at most once per handler");
    static_assert(count_same<MaxWaitOpt, Os...> == 0 && count_same<catchup_t, Os...> == 0 && no_sync_match<Os...>(),
                  "fw: SAFE_STOP takes only USES and EMITS");
    return SafeStopClause<Fn, typename first_inst<Uses, Os...>::type, typename first_inst<Emits, Os...>::type>{fn,
                                                                                                               fn_name};
}

template <class Port, class Fn, class... Os>
auto make_emergency(Port port, Fn fn, const char* fn_name, Os...) {
    static_assert(std::is_same_v<typename Port::policy, trigger_t>, "fw: ON_EMERGENCY takes one trigger port");
    static_assert(count_inst<Emits, Os...> == 0,
                  "fw: ON_EMERGENCY cannot EMITS: it returns whether to stop, and SAFE_STOP(emergency) sends the stop "
                  "values");
    static_assert(count_inst<Uses, Os...> <= 1, "fw: USES may appear at most once per handler");
    static_assert(count_same<MaxWaitOpt, Os...> == 0 && count_same<catchup_t, Os...> == 0 && no_sync_match<Os...>(),
                  "fw: ON_EMERGENCY takes only USES");
    return EmergencyClause<Port, Fn, typename first_inst<Uses, Os...>::type>{std::move(port), fn, fn_name};
}

template <class Name, class R, class P>
WatchdogClause<Name> make_watchdog(std::chrono::duration<R, P> d) {
    return {std::chrono::duration_cast<Duration>(d)};
}

template <HandlerKind K, class Fn, class... Os>
auto make_bt(Fn fn, const char* fn_name, Os...) {
    static_assert(single_uses_emits<Os...>(), "fw: USES and EMITS may each appear at most once per handler");
    static_assert(count_same<MaxWaitOpt, Os...> == 0 && count_same<catchup_t, Os...> == 0,
                  "fw: ON_TICK / ON_START / ON_RUNNING / ON_HALTED take only USES and EMITS");
    return BtClause<K, Fn, typename first_inst<Uses, Os...>::type, typename first_inst<Emits, Os...>::type>{fn,
                                                                                                            fn_name};
}

// ---- Clause classification ----
template <class T> struct is_on : std::false_type {};
template <class P, class F, class U, class E> struct is_on<OnClause<P, F, U, E>> : std::true_type {};
template <class T> struct is_on_sync : std::false_type {};
template <class P, class F, class U, class E> struct is_on_sync<OnSyncClause<P, F, U, E>> : std::true_type {};
template <class T> struct is_sync_timeout : std::false_type {};
template <class F, class U, class E> struct is_sync_timeout<SyncTimeoutClause<F, U, E>> : std::true_type {};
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
template <class T> struct is_bt : std::false_type {};
template <HandlerKind K, class F, class U, class E> struct is_bt<BtClause<K, F, U, E>> : std::true_type {};
template <HandlerKind K, class C> struct is_bt_of : std::false_type {};
template <HandlerKind K, class F, class U, class E> struct is_bt_of<K, BtClause<K, F, U, E>> : std::true_type {};
template <class T> struct is_safe_stop : std::false_type {};
template <class F, class U, class E> struct is_safe_stop<SafeStopClause<F, U, E>> : std::true_type {};
template <class T> struct is_emergency : std::false_type {};
template <class P, class F, class U> struct is_emergency<EmergencyClause<P, F, U>> : std::true_type {};
template <class T> struct is_watchdog : std::false_type {};
template <class N> struct is_watchdog<WatchdogClause<N>> : std::true_type {};
template <class T> struct is_read : std::false_type {};
template <class F, class U> struct is_read<ReadClause<F, U>> : std::true_type {};
template <class C> using is_bt_tick = is_bt_of<HandlerKind::bt_tick, C>;
template <class C> using is_bt_start = is_bt_of<HandlerKind::bt_start, C>;
template <class C> using is_bt_running = is_bt_of<HandlerKind::bt_running, C>;
template <class C> using is_bt_halted = is_bt_of<HandlerKind::bt_halted, C>;
template <class T> struct bt_kind_of;
template <HandlerKind K, class F, class U, class E>
struct bt_kind_of<BtClause<K, F, U, E>> {
    static constexpr HandlerKind value = K;
};
template <class T> struct lifecycle_kind_of;
template <HandlerKind K, class F, class U>
struct lifecycle_kind_of<LifecycleClause<K, F, U>> {
    static constexpr HandlerKind value = K;
};

template <template <class> class Pred, class... Cs>
inline constexpr std::size_t count_if = (std::size_t{0} + ... + std::size_t{Pred<Cs>::value});

// USES / EMITS of any clause (empty for block clauses)
template <class C> struct uses_t {
    using type = Uses<>;
};
template <class P, class F, class U, class E> struct uses_t<OnClause<P, F, U, E>> {
    using type = U;
};
template <class F, class U, class E> struct uses_t<OnPeriodClause<F, U, E>> {
    using type = U;
};
template <class F, class U, class E> struct uses_t<OnEosClause<F, U, E>> {
    using type = U;
};
template <HandlerKind K, class F, class U> struct uses_t<LifecycleClause<K, F, U>> {
    using type = U;
};
template <class P, class F, class U, class E> struct uses_t<CallsClause<P, F, U, E>> {
    using type = U;
};
template <class P, class F, class U, class E> struct uses_t<ServesClause<P, F, U, E>> {
    using type = U;
};
template <class P, class F, class U, class E> struct uses_t<OnSyncClause<P, F, U, E>> {
    using type = U;
};
template <class F, class U, class E> struct uses_t<SyncTimeoutClause<F, U, E>> {
    using type = U;
};
template <HandlerKind K, class F, class U, class E> struct uses_t<BtClause<K, F, U, E>> {
    using type = U;
};
template <class F, class U, class E> struct uses_t<SafeStopClause<F, U, E>> {
    using type = U;
};
template <class P, class F, class U> struct uses_t<EmergencyClause<P, F, U>> {
    using type = U;
};
template <class F, class U> struct uses_t<ReadClause<F, U>> {
    using type = U;
};
template <class C> struct emits_t {
    using type = Emits<>;
};
template <class P, class F, class U, class E> struct emits_t<OnSyncClause<P, F, U, E>> {
    using type = E;
};
template <class F, class U, class E> struct emits_t<SyncTimeoutClause<F, U, E>> {
    using type = E;
};
template <HandlerKind K, class F, class U, class E> struct emits_t<BtClause<K, F, U, E>> {
    using type = E;
};
template <class P, class F, class U, class E> struct emits_t<OnClause<P, F, U, E>> {
    using type = E;
};
template <class F, class U, class E> struct emits_t<OnPeriodClause<F, U, E>> {
    using type = E;
};
template <class F, class U, class E> struct emits_t<OnEosClause<F, U, E>> {
    using type = E;
};
template <class P, class F, class U, class E> struct emits_t<CallsClause<P, F, U, E>> {
    using type = E;
};
template <class P, class F, class U, class E> struct emits_t<ServesClause<P, F, U, E>> {
    using type = E;
};
template <class F, class U, class E> struct emits_t<SafeStopClause<F, U, E>> {
    using type = E;
};

template <class N, class U> struct list_has;
template <class N, template <class...> class L, class... M> struct list_has<N, L<M...>>
    : std::bool_constant<(std::is_same_v<N, M> || ...)> {};

template <class N, class... Cs>
inline constexpr bool used_by_any = (list_has<N, typename uses_t<Cs>::type>::value || ...);
template <class N, class... Cs>
inline constexpr bool emitted_by_any = (list_has<N, typename emits_t<Cs>::type>::value || ...);

template <class DeclIns, class... Cs> struct all_latest_used;
template <class... P, class... Cs>
struct all_latest_used<tlist<P...>, Cs...> : std::bool_constant<(used_by_any<typename P::name, Cs...> && ...)> {};

template <class Outs, class... Cs> struct all_outputs_emitted;
template <class... P, class... Cs>
struct all_outputs_emitted<tlist<P...>, Cs...> : std::bool_constant<(emitted_by_any<typename P::name, Cs...> && ...)> {
};

// Ports of the ON clauses, in declaration order (they follow the INPUTS ports)
template <class C> struct on_port_list {
    using type = tlist<>;
};
template <class... Ps, class F, class U, class E>
struct on_port_list<OnSyncClause<std::tuple<Ps...>, F, U, E>> {
    using type = tlist<Ps...>;
};
template <class P, class F, class U, class E> struct on_port_list<OnClause<P, F, U, E>> {
    using type = tlist<P>;
};
template <class P, class F, class U> struct on_port_list<EmergencyClause<P, F, U>> {
    using type = tlist<P>;
};
template <class... Cs> struct on_ports {
    using type = typename tconcat<tlist<>, typename on_port_list<Cs>::type...>::type;
};

template <class C> struct call_port_list {
    using type = tlist<>;
};
template <class P, class F, class U, class E> struct call_port_list<CallsClause<P, F, U, E>> {
    using type = tlist<P>;
};
template <class... Cs> struct call_ports {
    using type = typename tconcat<tlist<>, typename call_port_list<Cs>::type...>::type;
};
template <class C> struct serve_port_list {
    using type = tlist<>;
};
template <class P, class F, class U, class E> struct serve_port_list<ServesClause<P, F, U, E>> {
    using type = tlist<P>;
};
template <class... Cs> struct serve_ports {
    using type = typename tconcat<tlist<>, typename serve_port_list<Cs>::type...>::type;
};

template <class ResList, class... Cs> struct all_resources_used;
template <class... P, class... Cs>
struct all_resources_used<tlist<P...>, Cs...> : std::bool_constant<(used_by_any<typename P::name, Cs...> && ...)> {};
template <class CallList, class... Cs> struct all_calls_used;
template <class... P, class... Cs>
struct all_calls_used<tlist<P...>, Cs...> : std::bool_constant<(used_by_any<typename P::name, Cs...> && ...)> {};

template <class C> struct ports_of;
template <class... P> struct ports_of<InputsClause<P...>> {
    using type = tlist<P...>;
};
template <class... P> struct ports_of<OutputsClause<P...>> {
    using type = tlist<P...>;
};
template <class... P> struct ports_of<ResourcesClause<P...>> {
    using type = tlist<P...>;
};

// OPTIONS of a BT algorithm hold THREADS(n) only
template <class C> struct options_only_threads : std::true_type {};
template <class... Os>
struct options_only_threads<OptionsClause<Os...>>
    : std::bool_constant<((std::is_same_v<Os, ThreadsOpt> || std::is_same_v<Os, BadKeyword>) && ...)> {};

template <class C> struct options_reentrant : std::false_type {};
template <class... Os>
struct options_reentrant<OptionsClause<Os...>> : std::bool_constant<(std::is_same_v<Os, ReentrantOpt> || ...)> {};

template <template <class...> class C>
C<> get_clause() {
    return {};
}
template <template <class...> class C, class First, class... Rest>
auto get_clause(const First& f, const Rest&... rest) {
    if constexpr (is_inst<C, First>::value) return f;
    else return get_clause<C>(rest...);
}

// ---- Function signatures ----
template <class F> struct fn_sig {
    using cls = void;
    static constexpr bool valid = false;
};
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
template <std::size_t I> struct InSrc {
    static constexpr std::size_t index = I;
};
template <std::size_t J> struct OutSrc {
    static constexpr std::size_t index = J;
};
template <class S> struct is_in_src : std::false_type {};
template <std::size_t I> struct is_in_src<InSrc<I>> : std::true_type {};
// A sync port as SYNC_TIMEOUT sees it: fw::Optional, empty when that port had nothing
template <std::size_t I> struct SyncOptSrc {
    static constexpr std::size_t index = I;
};
template <std::size_t I> struct is_in_src<SyncOptSrc<I>> : std::true_type {};
template <class S> struct is_sync_opt_src : std::false_type {};
template <std::size_t I> struct is_sync_opt_src<SyncOptSrc<I>> : std::true_type {};

template <class InputList, std::size_t I>
constexpr bool port_is_latest() {
    if constexpr (I == npos) return true;  // reported separately as an unknown name
    else
        return std::is_same_v<typename tat<I, InputList>::type::policy, latest_t> ||
               std::is_same_v<typename tat<I, InputList>::type::policy, inout_t>;
}

template <class InputList, std::size_t I>
constexpr bool port_is_inout() {
    if constexpr (I == npos) return false;
    else return std::is_same_v<typename tat<I, InputList>::type::policy, inout_t>;
}

template <std::size_t I> struct in_src_if {
    using type = tlist<InSrc<I>>;
};
template <> struct in_src_if<npos> {
    using type = tlist<>;
};

// A resource port as a parameter source: its index, and the port (type, read / write, NONBLOCKING)
template <std::size_t R, class Port> struct RsrcSrc {
    static constexpr std::size_t index = R;
    using port = Port;
};
template <class ResList, std::size_t R> struct res_src_if {
    using type = tlist<RsrcSrc<R, typename tat<R, ResList>::type>>;
};
template <class ResList> struct res_src_if<ResList, npos> {
    using type = tlist<>;
};

// One USES name: a latest input or a resource (bound to a parameter, in USES order), or a call port (no parameter)
template <class InputList, class ResList, class N>
struct use_src {
    using type = typename tconcat<typename in_src_if<find_name<N, InputList>::value>::type,
                                  typename res_src_if<ResList, find_name<N, ResList>::value>::type>::type;
};

// USES names latest input ports and resources (bound to parameters) and call ports (authorisation only)
template <class InputList, class CallList, class ResList, class U> struct resolve_uses;
template <class InputList, class CallList, class ResList, class... N>
struct resolve_uses<InputList, CallList, ResList, Uses<N...>> {
    static constexpr bool all_found = (((find_name<N, InputList>::value != npos) ||
                                        (find_name<N, CallList>::value != npos) ||
                                        (find_name<N, ResList>::value != npos)) &&
                                       ...);
    static constexpr bool all_latest = (port_is_latest<InputList, find_name<N, InputList>::value>() && ...);
    static constexpr bool has_calls = ((find_name<N, CallList>::value != npos) || ...);
    static constexpr bool has_inout = (port_is_inout<InputList, find_name<N, InputList>::value>() || ...);
    using srcs = typename tconcat<tlist<>, typename use_src<InputList, ResList, N>::type...>::type;
    static std::vector<std::size_t> calls() {
        std::vector<std::size_t> v;
        ((find_name<N, CallList>::value != npos ? v.push_back(find_name<N, CallList>::value) : void()), ...);
        return v;
    }
    static std::vector<std::size_t> resources() {
        std::vector<std::size_t> v;
        ((find_name<N, ResList>::value != npos ? v.push_back(find_name<N, ResList>::value) : void()), ...);
        return v;
    }
};

template <class OutputList, class E> struct resolve_emits;
template <class OutputList, class... N>
struct resolve_emits<OutputList, Emits<N...>> {
    static constexpr bool all_found = ((find_name<N, OutputList>::value != npos) && ...);
    using srcs = tlist<OutSrc<find_name<N, OutputList>::value>...>;
};

// The input / output indices among sources (resource sources are listed in HandlerDesc::resources instead)
template <class S> struct is_res_src : std::false_type {};
template <std::size_t R, class Port> struct is_res_src<RsrcSrc<R, Port>> : std::true_type {};
// The latest inputs among USES sources, each with whether its parameter (at its place after `first`) is optional
template <class L> struct use_list;
template <class... S> struct use_list<tlist<S...>> {
    template <class B>
    static std::vector<UseDesc> get(std::size_t first) {
        std::vector<UseDesc> v;
        std::size_t k = 0;
        ((is_res_src<S>::value ? void() : v.push_back({S::index, B::optional_at(first + k)}), ++k), ...);
        return v;
    }
};

template <class L> struct src_indices;
template <class... S> struct src_indices<tlist<S...>> {
    static std::vector<std::size_t> get() {
        std::vector<std::size_t> v;
        ((is_res_src<S>::value ? void() : v.push_back(S::index)), ...);
        return v;
    }
};

template <class P, class S> struct ArgFor;

template <template <class> class T, class S> struct is_inst_srv : std::false_type {};
template <template <class> class T, class Srv> struct is_inst_srv<T, T<Srv>> : std::true_type {};
template <class S> struct srv_of;
template <template <class> class T, class Srv> struct srv_of<T<Srv>> {
    using type = Srv;
};
template <class P, std::size_t I>
struct ArgFor<P, InSrc<I>> {
    Arg<P> a;
    explicit ArgFor(Invocation& inv) : a(inv.inputs[I]) {}
    P get() { return a.get(); }
    void collect(Invocation& inv) {
        if constexpr (param_traits<P>::kind == ParamKind::inout)
            if (auto w = a.collect(inv.stamp)) inv.inout.push_back({I, std::move(*w)});
    }
};
template <class P, std::size_t I>
struct ArgFor<P, SyncOptSrc<I>> {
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

// A resource: the framework locked it as declared before the call
template <class P, std::size_t R, class Port>
struct ArgFor<P, RsrcSrc<R, Port>> {
    void* p;
    explicit ArgFor(Invocation& inv) : p(R < inv.resources.size() ? inv.resources[R] : nullptr) {}
    P get() {
        using T = typename Port::type;
        if constexpr (std::is_same_v<T, File>) return *static_cast<File*>(p);
        else if constexpr (std::is_same_v<P, Read<T>>) return Read<T>(static_cast<const T*>(p));
        else if constexpr (std::is_same_v<P, Write<T>>) return Write<T>(static_cast<T*>(p));
        else return p ? P(Read<T>(static_cast<const T*>(p))) : P(std::nullopt);
    }
    void collect(Invocation&) {}
};

template <class Srv> struct ReplySrc {};
template <class Srv> struct ReqSrc {};
template <class Srv> struct ResSrc {};
struct StopSrc {};  // SAFE_STOP's fw::StopReason
template <class S> struct is_special_src : std::false_type {};
template <> struct is_special_src<StopSrc> : std::true_type {};
template <std::size_t R, class Port> struct is_special_src<RsrcSrc<R, Port>> : std::true_type {};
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

template <class P>
struct ArgFor<P, StopSrc> {
    StopReason r;
    explicit ArgFor(Invocation& inv) : r(inv.stop_reason) {}
    StopReason get() { return r; }
    void collect(Invocation&) {}
};

template <class P, class S>
constexpr bool check_special_param() {
    if constexpr (std::is_same_v<S, StopSrc>) {
        static_assert(std::is_same_v<P, StopReason>,
                      "fw: SAFE_STOP takes fw::StopReason (by value) first, after an optional fw::Context&");
    } else if constexpr (is_res_src<S>::value) {
        using Port = typename S::port;
        using T = typename Port::type;
        if constexpr (std::is_same_v<T, File>) {
            static_assert(std::is_same_v<P, std::conditional_t<Port::write, File&, const File&>>,
                          "fw: a fw::File parameter is const fw::File& (read) or fw::File& (read_write)");
        } else {
            using Want = std::conditional_t<Port::write, Write<T>,
                                            std::conditional_t<Port::nonblocking, Optional<Read<T>>, Read<T>>>;
            static_assert(
                std::is_same_v<P, Want>,
                "fw: a resource parameter is fw::Read<T> (read), fw::Write<T> (write) or fw::Optional<fw::Read<T>> "
                "(read, NONBLOCKING), by value, with the resource's type");
        }
    } else if constexpr (is_inst_srv<ReplySrc, S>::value) {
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

// Whether an input source is an inout port (false for other sources, without looking them up among the inputs)
template <class InputList, class S, bool = is_in_src<S>::value> struct src_is_inout : std::false_type {};
template <class InputList, class S>
struct src_is_inout<InputList, S, true> : std::is_same<typename tat<S::index, InputList>::type::policy, inout_t> {};

template <class InputList, class OutputList, class P, class S>
constexpr bool check_param() {
    if constexpr (is_special_src<S>::value) {
        return check_special_param<P, S>();
    } else {
        using tr = param_traits<P>;
        static_assert(
            tr::kind != ParamKind::invalid,
            "fw: unsupported parameter form (see \"Parameter order and forms\" in fw's docs, concepts/algorithm-function.md)");
        if constexpr (tr::kind != ParamKind::invalid) {
            if constexpr (is_in_src<S>::value && (tr::kind == ParamKind::inout || src_is_inout<InputList, S>::value)) {
                using Port = typename tat<S::index, InputList>::type;
                static_assert(
                    tr::kind == ParamKind::inout && std::is_same_v<typename Port::policy, inout_t>,
                    "fw: an inout port binds to an fw::InOut<T>& parameter, and fw::InOut<T>& binds to an inout "
                    "port only");
                static_assert(std::is_same_v<typename tr::value_type, typename Port::type>,
                              "fw: parameter type differs from the type of the input port it is bound to");
            } else if constexpr (is_in_src<S>::value) {
                using Port = typename tat<S::index, InputList>::type;
                static_assert(
                    is_input(tr::kind),
                    "fw: this parameter is bound to an input port but is an output form (non-const reference); "
                    "check the parameter order");
                static_assert(std::is_same_v<typename tr::value_type, typename Port::type>,
                              "fw: parameter type differs from the type of the input port it is bound to");
                static_assert(!is_optional_input(tr::kind) || std::is_same_v<typename Port::policy, latest_t> ||
                                  is_sync_opt_src<S>::value,
                              "fw: fw::Optional input parameters are only allowed on latest ports");
                static_assert(
                    is_optional_input(tr::kind) || !is_sync_opt_src<S>::value,
                    "fw: SYNC_TIMEOUT takes each sync port as fw::Optional<const T&>: a port may have nothing");
            } else {
                using Port = typename tat<S::index, OutputList>::type;
                static_assert(
                    is_output(tr::kind),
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
        static_assert(
            count_ok,
            "fw: the handler's parameter count does not match its ports (the order is inputs, resources, outputs)");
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
    // Whether every input parameter may be called without a value (fw::Optional or fw::InOut): ON_HALTED
    static constexpr bool inputs_optional() {
        return ((!is_in_src<S>::value || is_optional_input(param_traits<P>::kind) ||
                 param_traits<P>::kind == ParamKind::inout) &&
                ...);
    }

    static bool optional_at(std::size_t k) {
        constexpr bool flags[] = {
            (is_optional_input(param_traits<P>::kind) || param_traits<P>::kind == ParamKind::inout)..., false};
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
        static_assert(std::is_same_v<typename sig::cls, Cls>,
                      "fw: a handler must be a member function of the registered class");
        static_assert(std::is_void_v<typename sig::ret>,
                      "fw: handlers must return void; results go through output parameters");
    }
    return true;
}

// ON_EMERGENCY returns bool: true stops the actuator and latches it
template <class Cls, class Fn>
constexpr bool check_emergency_fn() {
    using sig = fn_sig<Fn>;
    static_assert(sig::valid, "fw: a handler must be a member function pointer (&Cls::fn)");
    if constexpr (sig::valid) {
        static_assert(std::is_same_v<typename sig::cls, Cls>,
                      "fw: a handler must be a member function of the registered class");
        static_assert(
            std::is_same_v<typename sig::ret, bool>,
            "fw: ON_EMERGENCY returns bool: true stops the actuator (SAFE_STOP(emergency)) until it is activated "
            "again");
    }
    return true;
}

// BT handlers return fw::bt::Status; ON_HALTED returns void
template <class Cls, class Fn, HandlerKind K>
constexpr bool check_bt_handler_fn() {
    using sig = fn_sig<Fn>;
    static_assert(sig::valid, "fw: a handler must be a member function pointer (&Cls::fn)");
    if constexpr (sig::valid) {
        static_assert(std::is_same_v<typename sig::cls, Cls>,
                      "fw: a handler must be a member function of the registered class");
        if constexpr (K == HandlerKind::bt_halted)
            static_assert(std::is_void_v<typename sig::ret>, "fw: ON_HALTED returns void");
        else
            static_assert(std::is_same_v<typename sig::ret, bt::Status>,
                          "fw: ON_TICK / ON_START / ON_RUNNING return fw::bt::Status");
    }
    return true;
}

// A handler may declare fw::Context& as its first parameter; it is bound to no port. A filesystem plugin's
// write handlers take fw::PluginContext& there instead.
template <class Params> struct strip_ctx {
    using type = Params;
    static constexpr bool has = false;
    static constexpr bool plugin = false;
};
template <class... A> struct strip_ctx<std::tuple<Context&, A...>> {
    using type = std::tuple<A...>;
    static constexpr bool has = true;
    static constexpr bool plugin = false;
};
template <class... A> struct strip_ctx<std::tuple<PluginContext&, A...>> {
    using type = std::tuple<A...>;
    static constexpr bool has = true;
    static constexpr bool plugin = true;
};
template <class C> C& ctx_of(Invocation& inv) {
    if constexpr (std::is_same_v<C, PluginContext>) {
        if (!inv.plugin_ctx)
            throw std::logic_error(
                "fw: fw::PluginContext& belongs to the write handlers of filesystem plugins; "
                "an algorithm's handler takes fw::Context&");
        return *inv.plugin_ctx;
    } else {
        return *inv.ctx;
    }
}
template <class Fn> using bound_params_t = typename strip_ctx<typename fn_sig<Fn>::params>::type;

template <class InputList, class OutputList, class Srcs, class Fn>
Thunk make_thunk(Fn fn) {
    using sig = fn_sig<Fn>;
    constexpr bool with_ctx = strip_ctx<typename sig::params>::has;
    using C = std::conditional_t<strip_ctx<typename sig::params>::plugin, PluginContext, Context>;
    using B = Binder<InputList, OutputList, bound_params_t<Fn>, Srcs>;
    static_assert(B::check());
    if constexpr (!B::count_ok) {
        return Thunk{};  // already reported; avoids follow-up errors
    } else if constexpr (std::is_same_v<typename sig::ret, bt::Status>) {
        // A BT handler: its status is set once it returned and its outputs were collected
        return [fn](void* o, Invocation& inv) {
            bt::Status st = bt::Status::FAILURE;
            B::call(
                [&](auto&&... a) {
                    if constexpr (std::is_void_v<typename sig::cls>) {
                        if constexpr (with_ctx) st = fn(ctx_of<C>(inv), std::forward<decltype(a)>(a)...);
                        else st = fn(std::forward<decltype(a)>(a)...);
                    } else {
                        using Cls = typename sig::cls;
                        if constexpr (with_ctx)
                            st = (static_cast<Cls*>(o)->*fn)(ctx_of<C>(inv), std::forward<decltype(a)>(a)...);
                        else st = (static_cast<Cls*>(o)->*fn)(std::forward<decltype(a)>(a)...);
                    }
                },
                inv);
            inv.status = st;
        };
    } else if constexpr (std::is_same_v<typename sig::ret, bool>) {
        // ON_EMERGENCY: true asks for SAFE_STOP(emergency); an actuator is a class
        using Cls = typename sig::cls;
        return [fn](void* o, Invocation& inv) {
            bool stop = false;
            B::call(
                [&](auto&&... a) {
                    if constexpr (with_ctx)
                        stop = (static_cast<Cls*>(o)->*fn)(ctx_of<C>(inv), std::forward<decltype(a)>(a)...);
                    else stop = (static_cast<Cls*>(o)->*fn)(std::forward<decltype(a)>(a)...);
                },
                inv);
            inv.stop = stop;
        };
    } else if constexpr (std::is_void_v<typename sig::cls>) {
        return [fn](void*, Invocation& inv) {
            if constexpr (with_ctx)
                B::call([&](auto&&... a) { fn(ctx_of<C>(inv), std::forward<decltype(a)>(a)...); }, inv);
            else B::call(fn, inv);
        };
    } else {
        using Cls = typename sig::cls;
        return [fn](void* o, Invocation& inv) {
            if constexpr (with_ctx)
                B::call(
                    [&](auto&&... a) { (static_cast<Cls*>(o)->*fn)(ctx_of<C>(inv), std::forward<decltype(a)>(a)...); },
                    inv);
            else B::call([&](auto&&... a) { (static_cast<Cls*>(o)->*fn)(std::forward<decltype(a)>(a)...); }, inv);
        };
    }
}

// Positional sources for the single-handler shorthand: INPUTS in order, then OUTPUTS in order
template <class IS, class RS, class OS, class ResList> struct positional;
template <std::size_t... I, std::size_t... R, std::size_t... J, class ResList>
struct positional<std::index_sequence<I...>, std::index_sequence<R...>, std::index_sequence<J...>, ResList> {
    using type = tlist<InSrc<I>..., RsrcSrc<R, typename tat<R, ResList>::type>..., OutSrc<J>...>;
};

template <class T>
struct has_call_op {
    template <class U> static auto test(int) -> decltype(&U::operator(), std::true_type{});
    template <class> static std::false_type test(...);
    static constexpr bool value = decltype(test<T>(0))::value;
};

template <class Ports, std::size_t... I>
std::vector<InputPortDesc> in_descs(const Ports& ports, std::index_sequence<I...>) {
    return {std::get<I>(ports).desc...};
}
template <class Ports, std::size_t... I>
std::vector<OutputPortDesc> out_descs(const Ports& ports, std::index_sequence<I...>) {
    return {std::get<I>(ports).desc...};
}

// Number of ports the ON / ON_SYNC clauses declare among the first I clauses (index of their first port after the
// INPUTS ports)
template <std::size_t I, class... Cs>
constexpr std::size_t on_ordinal() {
    constexpr std::size_t on[] = {tlen<typename on_port_list<Cs>::type>::value..., 0};
    std::size_t n = 0;
    for (std::size_t k = 0; k < I; ++k) n += on[k];
    return n;
}

// The clause index of the ON_SYNC whose group clause I is about (the end when there is none): itself, or for a
// SYNC_TIMEOUT the one right before it. The block's only ON_SYNC may also come after its SYNC_TIMEOUT
template <std::size_t I, class... Cs>
constexpr std::size_t sync_clause_of() {
    constexpr bool m[] = {is_on_sync<Cs>::value..., false};
    if (m[I]) return I;
    if (I > 0 && m[I - 1]) return I - 1;
    std::size_t k = 0;
    while (k < sizeof...(Cs) && !m[k]) ++k;
    return k;
}
// Whether every SYNC_TIMEOUT follows an ON_SYNC directly
template <class... Cs>
constexpr bool sync_timeouts_follow() {
    constexpr bool on[] = {is_on_sync<Cs>::value..., false}, late[] = {is_sync_timeout<Cs>::value..., false};
    for (std::size_t k = 0; k < sizeof...(Cs); ++k)
        if (late[k] && (k == 0 || !on[k - 1])) return false;
    return true;
}
// The number of ports clause I declares (ON, ON_SYNC)
template <std::size_t I, class... Cs>
constexpr std::size_t on_port_count() {
    constexpr std::size_t n[] = {tlen<typename on_port_list<Cs>::type>::value..., 0};
    return n[I];
}

template <template <std::size_t> class Src, std::size_t Base, class IS> struct src_range;
template <template <std::size_t> class Src, std::size_t Base, std::size_t... K>
struct src_range<Src, Base, std::index_sequence<K...>> {
    using type = tlist<Src<Base + K>...>;
};

template <template <class> class Pred, std::size_t I, class... Cs>
constexpr std::size_t ordinal_of() {
    constexpr bool m[] = {Pred<Cs>::value..., false};
    std::size_t n = 0;
    for (std::size_t k = 0; k < I; ++k) n += m[k] ? 1 : 0;
    return n;
}

template <class C> struct srv_or_void {
    using type = void;
};
template <class P, class F, class U, class E> struct srv_or_void<CallsClause<P, F, U, E>> {
    using type = typename P::srv;
};
template <class P, class F, class U, class E> struct srv_or_void<ServesClause<P, F, U, E>> {
    using type = typename P::srv;
};

// Adds one declared handler (ON / ON_PERIOD / ON_EOS / lifecycle / CALLS / SERVES); block clauses add nothing.
template <class Cls, class InputList, class OutputList, class CallList, class ResList, std::size_t NI, std::size_t I,
          class... Cs, class C>
void add_declared(BlockDescriptor& d, std::vector<Thunk>& thunks, const C& c) {
    if constexpr (is_on<C>::value || is_on_sync<C>::value || is_sync_timeout<C>::value || is_on_period<C>::value ||
                  is_on_eos<C>::value || is_lifecycle<C>::value || is_calls<C>::value || is_serves<C>::value ||
                  is_bt<C>::value || is_safe_stop<C>::value || is_emergency<C>::value) {
        static_assert(!std::is_void_v<Cls>,
                      "fw: ON, ON_PERIOD, ON_EOS, CALLS, SERVES, ON_TICK / ON_START / ON_RUNNING / ON_HALTED and "
                      "lifecycle callbacks need a class; use FW_REGISTER_ALGORITHM_CLASS / FW_REGISTER_BT_*_CLASS");
        if constexpr (is_bt<C>::value) static_assert(check_bt_handler_fn<Cls, decltype(c.fn), bt_kind_of<C>::value>());
        else if constexpr (is_emergency<C>::value) static_assert(check_emergency_fn<Cls, decltype(c.fn)>());
        else static_assert(check_handler_fn<Cls, decltype(c.fn)>());
        using RU = resolve_uses<InputList, CallList, ResList, typename uses_t<C>::type>;
        using RE = resolve_emits<OutputList, typename emits_t<C>::type>;
        static_assert(RU::all_found, "fw: USES names a port that does not exist in this block");
        static_assert(RU::all_latest,
                      "fw: USES may name only latest ports, resources and call ports; a trigger port "
                      "of another handler is not re-sent as latest");
        static_assert(!(RU::has_calls && (is_on_eos<C>::value || is_lifecycle<C>::value || is_safe_stop<C>::value)),
                      "fw: ON_EOS and lifecycle callbacks cannot USES call ports");
        static_assert(!(RU::has_inout && is_lifecycle<C>::value),
                      "fw: lifecycle callbacks cannot USES inout ports: they write their key, which only a tick does");
        static_assert(RE::all_found, "fw: EMITS names an output that does not exist in this block");
        if constexpr (RU::all_found && RE::all_found) {
            using Params = bound_params_t<decltype(c.fn)>;
            HandlerDesc h;
            h.name = short_name(c.fn_name);
            h.calls = RU::calls();
            std::size_t first_use = 0;
            using Rest = typename tconcat<typename RU::srcs, typename RE::srcs>::type;
            constexpr std::size_t group = sync_clause_of<I, Cs...>();  // ON_SYNC and SYNC_TIMEOUT: whose ports
            constexpr std::size_t NS = on_port_count<group, Cs...>();
            constexpr std::size_t sync_base = NI + on_ordinal<group, Cs...>();
            using Srcs = std::conditional_t<
                is_on<C>::value || is_emergency<C>::value,
                typename tconcat<tlist<InSrc<NI + on_ordinal<I, Cs...>()>>, Rest>::type,
                std::conditional_t<
                    is_safe_stop<C>::value, typename tconcat<tlist<StopSrc>, Rest>::type,
                    std::conditional_t<
                        is_on_sync<C>::value,
                        typename tconcat<typename src_range<InSrc, sync_base, std::make_index_sequence<NS>>::type,
                                         Rest>::type,
                        std::conditional_t<
                            is_sync_timeout<C>::value,
                            typename tconcat<
                                typename src_range<SyncOptSrc, sync_base, std::make_index_sequence<NS>>::type,
                                Rest>::type,
                            std::conditional_t<
                                is_calls<C>::value,
                                typename tconcat<tlist<ReplySrc<typename srv_or_void<C>::type>>, Rest>::type,
                                std::conditional_t<is_serves<C>::value,
                                                   typename tconcat<tlist<ReqSrc<typename srv_or_void<C>::type>,
                                                                          ResSrc<typename srv_or_void<C>::type>>,
                                                                    Rest>::type,
                                                   Rest>>>>>>;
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
            } else if constexpr (is_on<C>::value || is_emergency<C>::value) {
                h.kind = HandlerKind::data;
                h.emergency = is_emergency<C>::value;
                h.trigger_ports.push_back(NI + on_ordinal<I, Cs...>());
                d.inputs.push_back(c.port.desc);
                first_use = 1;
            } else if constexpr (is_safe_stop<C>::value) {
                h.kind = HandlerKind::safe_stop;
                first_use = 1;
            } else if constexpr (is_on_sync<C>::value) {
                h.kind = HandlerKind::data;
                for (std::size_t k = 0; k < NS; ++k) h.trigger_ports.push_back(sync_base + k);
                std::apply([&](const auto&... port) { (d.inputs.push_back(port.desc), ...); }, c.ports);
                h.sync_exact = c.match.given ? c.match.exact : d.options.sync_exact;
                h.sync_slop = c.match.given ? c.match.slop : d.options.sync_slop;
                first_use = NS;
            } else if constexpr (is_sync_timeout<C>::value) {
                h.kind = HandlerKind::data;  // it waits for and ends with the same ports as its ON_SYNC
                for (std::size_t k = 0; k < NS; ++k) h.trigger_ports.push_back(sync_base + k);
                h.sync_timeout = c.timeout;
                first_use = NS;
            } else if constexpr (is_on_period<C>::value) {
                h.kind = HandlerKind::period;
                h.period = c.spec;
            } else if constexpr (is_on_eos<C>::value) {
                h.kind = HandlerKind::eos;
            } else if constexpr (is_bt<C>::value) {
                h.kind = bt_kind_of<C>::value;
            } else {
                h.kind = lifecycle_kind_of<C>::value;
            }
            using B = Binder<InputList, OutputList, Params, Srcs>;
            if constexpr (is_safe_stop<C>::value && B::count_ok)
                static_assert(B::inputs_optional(),
                              "fw: SAFE_STOP is called whether its inputs have values or not (even before the first "
                              "command); take each latest input it USES as fw::Optional");
            if constexpr (is_bt_halted<C>::value && B::count_ok)
                static_assert(B::inputs_optional(),
                              "fw: ON_HALTED is called whether its inputs have values or not; take each input it USES "
                              "as fw::Optional (or fw::InOut)");
            h.uses = use_list<typename RU::srcs>::template get<B>(first_use);
            h.resources = RU::resources();
            h.emits = src_indices<typename RE::srcs>::get();
            thunks.push_back(make_thunk<InputList, OutputList, Srcs>(c.fn));
            d.handlers.push_back(std::move(h));
        }
    }
}

template <class Cls, class InputList, class OutputList, class CallList, class ResList, std::size_t NI, class Tuple,
          std::size_t... I, class... Cs>
void add_all_declared(BlockDescriptor& d, std::vector<Thunk>& thunks, const Tuple& cs, std::index_sequence<I...>,
                      tlist<Cs...>) {
    (add_declared<Cls, InputList, OutputList, CallList, ResList, NI, I, Cs...>(d, thunks, std::get<I>(cs)), ...);
}

// Port names a tree file uses for its own keys: a BT algorithm cannot take them
template <class L> struct no_reserved_bt_names;
template <class... P>
struct no_reserved_bt_names<tlist<P...>>
    : std::bool_constant<((P::name::view != "name" && P::name::view != "child" && P::name::view != "children") &&
                          ...)> {};

template <class L> struct has_write_res;
template <class... P> struct has_write_res<tlist<P...>> : std::bool_constant<(P::write || ...)> {};

// The compile-time rules of BT algorithms; BK none: none of their clauses and ports
template <BtKind BK, class DeclIns, class OutputList, class ResList, class Opts, class... Cs>
constexpr bool check_bt_rules() {
    constexpr std::size_t n_bt = count_if<is_bt, Cs...>;
    constexpr std::size_t n_inout = count_policy<inout_t, DeclIns>::value;
    if constexpr (BK == BtKind::none) {
        static_assert(n_bt == 0,
                      "fw: ON_TICK / ON_START / ON_RUNNING / ON_HALTED belong to BT algorithms; register with "
                      "FW_REGISTER_BT_ACTION_CLASS / FW_REGISTER_BT_CONDITION_CLASS");
        static_assert(n_inout == 0, "fw: inout ports (fw::InOut<T>) belong to BT algorithms (FW_REGISTER_BT_*)");
    } else {
        static_assert(count_if<is_on, Cs...> + count_if<is_on_sync, Cs...> + count_if<is_sync_timeout, Cs...> +
                              count_if<is_on_period, Cs...> + count_inst<PeriodClause, Cs...> +
                              count_if<is_on_eos, Cs...> + count_if<is_calls, Cs...> + count_if<is_serves, Cs...> ==
                          0,
                      "fw: a BT algorithm takes INPUTS, OUTPUTS, RESOURCES, OPTIONS(THREADS(n)), ON_TICK / ON_START / "
                      "ON_RUNNING / ON_HALTED and ON_CONFIGURE / ON_ACTIVATE / ON_DEACTIVATE / ON_CLEANUP; ON, "
                      "ON_SYNC, SYNC_TIMEOUT, ON_PERIOD, PERIOD, ON_EOS, CALLS and SERVES are not for tree leaves");
        static_assert(options_only_threads<Opts>::value,
                      "fw: the OPTIONS of a BT algorithm hold only THREADS(n): the tree runs its leaves one at a time");
        static_assert(count_policy<trigger_t, DeclIns>::value == 0 && count_policy<sync_t, DeclIns>::value == 0,
                      "fw: the inputs of a BT algorithm are latest or inout: the tree ticks it, not its data");
        static_assert(no_reserved_bt_names<typename tconcat<DeclIns, OutputList, ResList>::type>::value,
                      "fw: name, child and children are reserved words of tree files; a BT algorithm's ports cannot "
                      "use them");
        static_assert(BK != BtKind::condition || tlen<OutputList>::value == 0,
                      "fw: a BT condition has no outputs; register a node that writes as an action");
        static_assert(BK != BtKind::condition || !has_write_res<ResList>::value,
                      "fw: a BT condition does not write resources; register a node that writes as an action");
        static_assert(BK != BtKind::condition || n_inout == 0,
                      "fw: a BT condition has no inout ports (they write their key); register it as an action");
        static_assert(count_if<is_bt_tick, Cs...> <= 1 && count_if<is_bt_start, Cs...> <= 1 &&
                          count_if<is_bt_running, Cs...> <= 1 && count_if<is_bt_halted, Cs...> <= 1,
                      "fw: ON_TICK, ON_START, ON_RUNNING and ON_HALTED may each appear at most once");
        constexpr std::size_t n_stateful = count_if<is_bt_start, Cs...> + count_if<is_bt_running, Cs...> +
                                           count_if<is_bt_halted, Cs...>;
        static_assert(BK != BtKind::condition || n_stateful == 0,
                      "fw: a BT condition has ON_TICK only; ON_START / ON_RUNNING / ON_HALTED make a stateful action "
                      "(FW_REGISTER_BT_ACTION_CLASS)");
        static_assert(
            BK != BtKind::stateful || (n_stateful == 3 && count_if<is_bt_tick, Cs...> == 0),
            "fw: a stateful BT action declares ON_START, ON_RUNNING and ON_HALTED, all three, and no ON_TICK");
        static_assert(BK != BtKind::action || n_stateful == 0, "fw: internal: an action with stateful handlers");
    }
    return true;
}

// Run-time checks of a BT algorithm's ports: options a tree has no use for
inline void check_bt_ports(const BlockDescriptor& d) {
    auto err = [&](const std::string& port, const char* opt) {
        Registry::instance().add_error(
            "BT algorithm '" + d.name + "': " + opt + " on port '" + port +
            "' does not apply; a tree leaf reads and writes blackboard keys, which keep only "
            "the latest value");
    };
    for (const auto& p : d.inputs) {
        if (p.queue) err(p.name, "QUEUE");
        if (p.max_wait) err(p.name, "MAX_WAIT");
        if (p.coalesce) err(p.name, "COALESCE");
    }
    for (const auto& p : d.outputs)
        if (p.stream) err(p.name, "STREAM");
}

// WATCHDOG(port, d) of an actuator: its port is a trigger input of a command handler
template <class InputList, class C>
void apply_watchdog(BlockDescriptor& d, const C& c) {
    if constexpr (is_watchdog<C>::value) {
        using Name = typename C::name_t;
        constexpr std::size_t i = find_name<Name, InputList>::value;
        static_assert(i != npos, "fw: WATCHDOG names a port that does not exist in this block");
        if constexpr (i != npos) {
            static_assert(std::is_same_v<typename tat<i, InputList>::type::policy, trigger_t>,
                          "fw: WATCHDOG watches a trigger port: the commands it expects");
            const std::string port(Name::view);
            for (const auto& h : d.handlers)
                if (h.emergency && !h.trigger_ports.empty() && h.trigger_ports[0] == i)
                    Registry::instance().add_error("block '" + d.name + "': WATCHDOG on '" + port +
                                                   "', its emergency port; WATCHDOG watches a command port");
            if (d.inputs[i].watchdog)
                Registry::instance().add_error("block '" + d.name + "': WATCHDOG on '" + port + "' twice");
            if (c.d <= Duration::zero())
                Registry::instance().add_error("block '" + d.name + "': WATCHDOG on '" + port +
                                               "' needs a positive time");
            d.inputs[i].watchdog = c.d;
        }
    }
}

// The compile-time rules of actuators: a class with SAFE_STOP. ON_EMERGENCY and WATCHDOG belong to one; it
// ends with SAFE_STOP(eos), so it has no ON_EOS. Whether it writes a device is the graph's to say (fw check).
template <BtKind BK, class... Cs>
constexpr bool check_actuator_rules() {
    constexpr std::size_t stops = count_if<is_safe_stop, Cs...>;
    static_assert(stops <= 1, "fw: SAFE_STOP may appear at most once");
    static_assert(stops == 1 || count_if<is_emergency, Cs...> + count_if<is_watchdog, Cs...> == 0,
                  "fw: ON_EMERGENCY and WATCHDOG stop an actuator: declare SAFE_STOP(&Cls::fn, EMITS(...)), what it "
                  "sends its devices when commands stop");
    static_assert(stops == 0 || count_if<is_on_eos, Cs...> == 0,
                  "fw: an actuator ends with SAFE_STOP(eos), called in place of ON_EOS; it has no ON_EOS");
    static_assert(stops == 0 || BK == BtKind::none, "fw: SAFE_STOP is for graph blocks, not BT algorithms");
    static_assert(count_if<is_read, Cs...> == 0, "fw: ON_READ belongs to devices; register with FW_REGISTER_DEVICE");
    return true;
}

// Builds the descriptor shared by plain-function and class blocks.
// Cls is void for plain functions; short_fn is the single-handler shorthand (function pointer or &Cls::operator()).
// BK: a BT algorithm; its function form has the single handler bt_tick.
template <class Cls, BtKind BK = BtKind::none, class ShortFn, class... Cs>
BlockDescriptor build_block(const char* name, ShortFn short_fn, const Cs&... cs) {
    static_assert(count_inst<InputsClause, Cs...> <= 1 && count_inst<OutputsClause, Cs...> <= 1 &&
                      count_inst<OptionsClause, Cs...> <= 1 && count_inst<PeriodClause, Cs...> <= 1 &&
                      count_inst<ResourcesClause, Cs...> <= 1,
                  "fw: INPUTS, OUTPUTS, RESOURCES, OPTIONS and PERIOD may each appear at most once");
    static_assert(count_if<is_on_eos, Cs...> <= 1, "fw: ON_EOS may appear at most once");
    static_assert(count_if<is_sync_timeout, Cs...> <= count_if<is_on_sync, Cs...>,
                  "fw: SYNC_TIMEOUT needs ON_SYNC, and appears at most once for each");
    static_assert(count_if<is_on_sync, Cs...> <= 1 || sync_timeouts_follow<Cs...>(),
                  "fw: with two or more ON_SYNC, a SYNC_TIMEOUT comes right after the ON_SYNC whose ports it is for");
    static_assert(count_same<PrefixClause, Cs...> == 0 && count_inst<FileChangedClause, Cs...> == 0,
                  "fw: PREFIX and ON_FILE_CHANGED belong to FW_REGISTER_FS_PLUGIN");
    static_assert(count_inst<ParamsClause, Cs...> == 0,
                  "fw: PARAMS is the drivers' parameter port; an algorithm takes parameters through a latest input of "
                  "the FW_PARAMS type");

    auto ins = get_clause<InputsClause>(cs...);
    auto outs = get_clause<OutputsClause>(cs...);
    auto opts = get_clause<OptionsClause>(cs...);
    auto res = get_clause<ResourcesClause>(cs...);
    using ResList = typename ports_of<decltype(res)>::type;
    constexpr std::size_t NR = tlen<ResList>::value;
    using DeclIns = typename ports_of<decltype(ins)>::type;
    using InputList = typename tconcat<DeclIns, typename on_ports<Cs...>::type>::type;
    using OutputList = typename ports_of<decltype(outs)>::type;
    using CallList = typename call_ports<Cs...>::type;
    using ServeList = typename serve_ports<Cs...>::type;
    constexpr std::size_t NI = tlen<DeclIns>::value;
    constexpr std::size_t NO = tlen<OutputList>::value;

    constexpr bool multi = count_if<is_on, Cs...> + count_if<is_on_sync, Cs...> + count_if<is_on_period, Cs...> +
                               count_if<is_calls, Cs...> + count_if<is_serves, Cs...> + count_if<is_bt, Cs...> +
                               count_if<is_emergency, Cs...> >
                           0;
    constexpr bool has_period = count_inst<PeriodClause, Cs...> == 1;
    constexpr bool reentrant = options_reentrant<decltype(opts)>::value;
    static_assert(check_bt_rules<BK, DeclIns, OutputList, ResList, decltype(opts), Cs...>());
    static_assert(check_actuator_rules<BK, Cs...>());
    constexpr bool bt = BK != BtKind::none;

    static_assert(names_unique<typename tconcat<InputList, OutputList, CallList, ServeList, ResList>::type>::value,
                  "fw: port names (inputs, outputs, call, serve and resource ports) must be unique within a block");

    BlockDescriptor d;
    d.name = name;
    d.bt_kind = BK;
    d.inputs = in_descs(ins.ports, std::make_index_sequence<NI>{});
    d.outputs = out_descs(outs.ports, std::make_index_sequence<NO>{});
    d.resources = res_descs(res.ports, std::make_index_sequence<NR>{});
    d.options = opts.opts;
    for (const auto& o : d.outputs)
        if (o.guaranteed)
            Registry::instance().add_error("block '" + std::string(name) + "': GUARANTEED on output '" + o.name +
                                           "' belongs to filesystem plugins");
    auto thunks = std::make_shared<std::vector<Thunk>>();

    if constexpr (bt && !multi) {
        // FW_REGISTER_BT_ACTION / FW_REGISTER_BT_CONDITION: the function is ON_TICK, with INPUTS, RESOURCES, OUTPUTS
        // in their order; it uses every input and resource and emits every output
        using sig = fn_sig<ShortFn>;
        static_assert(std::is_same_v<typename sig::ret, bt::Status>,
                      "fw: a BT algorithm's function returns fw::bt::Status");
        using Srcs = typename positional<std::make_index_sequence<NI>, std::make_index_sequence<NR>,
                                         std::make_index_sequence<NO>, ResList>::type;
        using B = Binder<InputList, OutputList, bound_params_t<ShortFn>, Srcs>;
        thunks->push_back(make_thunk<InputList, OutputList, Srcs>(short_fn));
        HandlerDesc h;
        h.name = name;
        h.kind = HandlerKind::bt_tick;
        for (std::size_t i = 0; i < NI; ++i) h.uses.push_back({i, B::optional_at(i)});
        for (std::size_t j = 0; j < NO; ++j) h.emits.push_back(j);
        for (std::size_t r = 0; r < NR; ++r) h.resources.push_back(r);
        d.handlers.push_back(std::move(h));
    } else if constexpr (!multi) {
        // Single-handler shorthand: handler 0
        constexpr std::size_t n_sources = count_policy<trigger_t, DeclIns>::value +
                                          (count_policy<sync_t, DeclIns>::value > 0 ? 1 : 0) + (has_period ? 1 : 0);
        static_assert(n_sources <= 1,
                      "fw: a block with two or more independent trigger sources (trigger ports, a set of sync ports, "
                      "PERIOD) must use FW_REGISTER_ALGORITHM_CLASS with ON / ON_PERIOD giving each source its own "
                      "handler");
        static_assert(n_sources >= 1,
                      "fw: block has no trigger source (trigger / sync port or PERIOD) and would never run");
        using sig = fn_sig<ShortFn>;
        static_assert(std::is_void_v<typename sig::ret>,
                      "fw: algorithm functions must return void; results go through output parameters");
        // Parameters: INPUTS, RESOURCES, OUTPUTS, in their order
        using Srcs = typename positional<std::make_index_sequence<NI>, std::make_index_sequence<NR>,
                                         std::make_index_sequence<NO>, ResList>::type;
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
        for (std::size_t r = 0; r < NR; ++r) h.resources.push_back(r);
        if constexpr (has_period) h.period = get_clause<PeriodClause>(cs...).spec;
        if constexpr (count_policy<sync_t, DeclIns>::value > 0) {
            h.sync_exact = d.options.sync_exact;
            h.sync_slop = d.options.sync_slop;
        }
        d.handlers.push_back(std::move(h));
    } else {
        static_assert(!std::is_void_v<Cls>, "fw: ON / ON_PERIOD need a class; use FW_REGISTER_ALGORITHM_CLASS");
        static_assert(count_policy<trigger_t, DeclIns>::value == 0 && count_policy<sync_t, DeclIns>::value == 0,
                      "fw: with two or more data handlers, INPUTS holds only latest ports; declare each trigger port "
                      "with ON and each group of sync ports with ON_SYNC");
        static_assert(!has_period,
                      "fw: with ON / ON_PERIOD handlers, declare the timer with ON_PERIOD instead of PERIOD");
        static_assert(!reentrant,
                      "fw: FW_REENTRANT is only allowed on blocks with a single data handler; to run queries "
                      "and updates in parallel, put the shared state in a fw::Shared resource and split the block");
        static_assert(all_latest_used<DeclIns, Cs...>::value,
                      "fw: a latest port in INPUTS is not used by any handler; add it to a USES or remove it");
        static_assert(all_outputs_emitted<OutputList, Cs...>::value,
                      "fw: an output is not emitted by any handler; add it to an EMITS or remove it");
        static_assert(all_calls_used<CallList, Cs...>::value,
                      "fw: a CALLS port is not used by any handler; add it to the USES of the handler that calls it");
        static_assert(all_resources_used<ResList, Cs...>::value,
                      "fw: a resource port is not used by any handler; add it to a USES or remove it");
    }

    add_all_declared<Cls, InputList, OutputList, CallList, ResList, NI>(
        d, *thunks, std::forward_as_tuple(cs...), std::index_sequence_for<Cs...>{}, tlist<Cs...>{});

    if constexpr (bt) check_bt_ports(d);
    (apply_watchdog<InputList>(d, cs), ...);
    std::shared_ptr<const std::vector<Thunk>> shared = thunks;
    d.thunks = shared;  // a filesystem plugin calls them on its own object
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
    static_assert(
        std::is_pointer_v<decltype(Fn)> && std::is_function_v<std::remove_pointer_t<decltype(Fn)>>,
        "fw: FW_REGISTER_ALGORITHM needs a plain function; use FW_REGISTER_ALGORITHM_CLASS for stateful blocks");
    return build_block<void>(name, Fn, cs...);
}

template <class Cls, class... Cs>
BlockDescriptor build_class(const char* name, const Cs&... cs) {
    static_assert(std::is_class_v<Cls>, "fw: FW_REGISTER_ALGORITHM_CLASS needs a class");
    // SAFE_STOP and WATCHDOG do not make it multi: an actuator with one command handler may implement operator()
    constexpr bool multi = count_if<is_on, Cs...> + count_if<is_on_sync, Cs...> + count_if<is_on_period, Cs...> +
                               count_if<is_calls, Cs...> + count_if<is_serves, Cs...> + count_if<is_emergency, Cs...> +
                               count_if<is_read, Cs...> >
                           0;
    if constexpr (multi) {
        return build_block<Cls>(name, nullptr, cs...);
    } else {
        static_assert(has_call_op<Cls>::value,
                      "fw: a class block with a single handler implements operator(); with several handlers, or with "
                      "ON_EMERGENCY, declare them with ON / ON_PERIOD");
        if constexpr (has_call_op<Cls>::value) return build_block<Cls>(name, &Cls::operator(), cs...);
        else return BlockDescriptor{};
    }
}

// FW_REGISTER_BT_ACTION / FW_REGISTER_BT_CONDITION
template <auto Fn, BtKind BK, class... Cs>
BlockDescriptor build_bt_function(const char* name, const Cs&... cs) {
    static_assert(std::is_pointer_v<decltype(Fn)> && std::is_function_v<std::remove_pointer_t<decltype(Fn)>>,
                  "fw: FW_REGISTER_BT_ACTION / FW_REGISTER_BT_CONDITION need a plain function; use "
                  "FW_REGISTER_BT_ACTION_CLASS / FW_REGISTER_BT_CONDITION_CLASS for a class");
    return build_block<void, BK>(name, Fn, cs...);
}

// FW_REGISTER_BT_ACTION_CLASS / FW_REGISTER_BT_CONDITION_CLASS: ON_TICK, or (actions) ON_START + ON_RUNNING + ON_HALTED
template <class Cls, bool Condition, class... Cs>
BlockDescriptor build_bt_class(const char* name, const Cs&... cs) {
    static_assert(std::is_class_v<Cls>,
                  "fw: FW_REGISTER_BT_ACTION_CLASS / FW_REGISTER_BT_CONDITION_CLASS need a class");
    constexpr bool stateful = count_if<is_bt_start, Cs...> + count_if<is_bt_running, Cs...> +
                                  count_if<is_bt_halted, Cs...> >
                              0;
    static_assert(
        count_if<is_bt, Cs...> > 0,
        "fw: a BT class declares its handler: ON_TICK(&Cls::fn), or for a stateful action ON_START, ON_RUNNING "
        "and ON_HALTED");
    constexpr BtKind bk = Condition ? BtKind::condition : stateful ? BtKind::stateful : BtKind::action;
    if constexpr (count_if<is_bt, Cs...> > 0) return build_block<Cls, bk>(name, nullptr, cs...);
    else return BlockDescriptor{};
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
#define FW_IS_CLAUSE_ON_SYNC(...) FW_PP_PROBE
#define FW_IS_CLAUSE_SYNC_TIMEOUT(...) FW_PP_PROBE
#define FW_IS_CLAUSE_SERVES(...) FW_PP_PROBE
#define FW_IS_CLAUSE_PREFIX(...) FW_PP_PROBE
#define FW_IS_CLAUSE_PARAMS(...) FW_PP_PROBE
#define FW_IS_CLAUSE_ONE_INSTANCE FW_PP_PROBE
#define FW_IS_CLAUSE_ON_FILE_CHANGED(...) FW_PP_PROBE
#define FW_IS_CLAUSE_RESOURCES(...) FW_PP_PROBE
#define FW_IS_CLAUSE_ON_TICK(...) FW_PP_PROBE
#define FW_IS_CLAUSE_ON_START(...) FW_PP_PROBE
#define FW_IS_CLAUSE_ON_RUNNING(...) FW_PP_PROBE
#define FW_IS_CLAUSE_ON_HALTED(...) FW_PP_PROBE
#define FW_IS_CLAUSE_SAFE_STOP(...) FW_PP_PROBE
#define FW_IS_CLAUSE_ON_EMERGENCY(...) FW_PP_PROBE
#define FW_IS_CLAUSE_WATCHDOG(...) FW_PP_PROBE
#define FW_IS_CLAUSE_ON_READ(...) FW_PP_PROBE
#define FW_DETAIL_CLAUSE(c) FW_PP_IIF(FW_PP_CHECK(FW_IS_CLAUSE_##c))(FW_DETAIL_CLAUSE_OK, FW_DETAIL_CLAUSE_BAD)(c)
#define FW_DETAIL_CLAUSE_OK(c) FW_CLAUSE_##c
#define FW_DETAIL_CLAUSE_BAD(c)                                                                                                                                                                                                                                                                                                                                                                                                                   \
    FW_PP_ERROR(                                                                                                                                                                                                                                                                                                                                                                                                                                  \
        "fw: unknown clause; accepted are INPUTS, OUTPUTS, OPTIONS, PERIOD, ON, ON_SYNC, SYNC_TIMEOUT, ON_PERIOD, ON_EOS, ON_CONFIGURE, ON_ACTIVATE, ON_DEACTIVATE, ON_CLEANUP, CALLS, SERVES, RESOURCES, PARAMS (drivers, filesystem plugins), PREFIX, ONE_INSTANCE and ON_FILE_CHANGED (filesystem plugins), ON_TICK, ON_START, ON_RUNNING and ON_HALTED (BT algorithms), SAFE_STOP, ON_EMERGENCY and WATCHDOG (actuators), ON_READ (devices)") \
    ::fw::detail::BadKeyword {}
#define FW_DETAIL_CLAUSES(...) __VA_OPT__(, FW_PP1_MAP(FW_DETAIL_CLAUSE, __VA_ARGS__))

#define FW_CLAUSE_INPUTS(...) ::fw::detail::make_inputs(FW_PP2_MAP(FW_DETAIL_IN_PORT, __VA_ARGS__))
#define FW_CLAUSE_OUTPUTS(...) ::fw::detail::make_outputs(FW_PP2_MAP(FW_DETAIL_OUT_PORT, __VA_ARGS__))
#define FW_CLAUSE_OPTIONS(...) ::fw::detail::make_options(FW_PP2_MAP(FW_DETAIL_BLOCK_OPT, __VA_ARGS__))
#define FW_CLAUSE_PERIOD(t, ...) \
    ::fw::detail::make_period(t __VA_OPT__(, FW_PP2_MAP(FW_DETAIL_PERIOD_OPT, __VA_ARGS__)))
#define FW_CLAUSE_ON(port, fn, ...) \
    ::fw::detail::make_on(FW_DETAIL_IN_PORT(port), fn, #fn __VA_OPT__(, FW_PP2_MAP(FW_DETAIL_HANDLER_OPT, __VA_ARGS__)))
#define FW_CLAUSE_ON_SYNC(ports, fn, ...)                      \
    ::fw::detail::make_on_sync(FW_DETAIL_SYNC_PORTS ports, fn, \
                               #fn __VA_OPT__(, FW_PP2_MAP(FW_DETAIL_HANDLER_OPT, __VA_ARGS__)))
#define FW_DETAIL_SYNC_PORTS(...) ::fw::detail::make_sync_ports(FW_PP2_MAP(FW_DETAIL_SYNC_PORT, __VA_ARGS__))
#define FW_DETAIL_SYNC_PORT(p) FW_DETAIL_SYNC_PORT_I p
#define FW_DETAIL_SYNC_PORT_I(name, T, ...)                       \
    __VA_OPT__(FW_PP3_SEQ(FW_DETAIL_CHECK_PORT_OPT, __VA_ARGS__)) \
    ::fw::detail::in_port<T, FW_CSTR(name)>(                      \
        ::fw::detail::sync_t {} __VA_OPT__(, FW_PP3_MAP(FW_DETAIL_PORT_OPT, __VA_ARGS__)))
#define FW_CLAUSE_SYNC_TIMEOUT(t, fn, ...) \
    ::fw::detail::make_sync_timeout(t, fn, #fn __VA_OPT__(, FW_PP2_MAP(FW_DETAIL_HANDLER_OPT, __VA_ARGS__)))
#define FW_CLAUSE_ON_PERIOD(t, fn, ...) \
    ::fw::detail::make_on_period(t, fn, #fn __VA_OPT__(, FW_PP2_MAP(FW_DETAIL_HANDLER_OPT, __VA_ARGS__)))
#define FW_CLAUSE_ON_EOS(fn, ...) \
    ::fw::detail::make_on_eos(fn, #fn __VA_OPT__(, FW_PP2_MAP(FW_DETAIL_HANDLER_OPT, __VA_ARGS__)))
#define FW_DETAIL_LIFECYCLE(kind, fn, ...)                 \
    ::fw::detail::make_lifecycle<::fw::HandlerKind::kind>( \
        fn, #fn __VA_OPT__(, FW_PP2_MAP(FW_DETAIL_HANDLER_OPT, __VA_ARGS__)))
#define FW_CLAUSE_ON_CONFIGURE(...) FW_DETAIL_LIFECYCLE(configure, __VA_ARGS__)
#define FW_CLAUSE_ON_ACTIVATE(...) FW_DETAIL_LIFECYCLE(activate, __VA_ARGS__)
#define FW_CLAUSE_ON_DEACTIVATE(...) FW_DETAIL_LIFECYCLE(deactivate, __VA_ARGS__)
#define FW_CLAUSE_ON_CLEANUP(...) FW_DETAIL_LIFECYCLE(cleanup, __VA_ARGS__)
#define FW_CLAUSE_CALLS(port, fn, ...)                      \
    ::fw::detail::make_calls(FW_DETAIL_CALL_PORT(port), fn, \
                             #fn __VA_OPT__(, FW_PP2_MAP(FW_DETAIL_HANDLER_OPT, __VA_ARGS__)))
#define FW_DETAIL_BT_HANDLER(kind, fn, ...) \
    ::fw::detail::make_bt<::fw::HandlerKind::kind>(fn, #fn __VA_OPT__(, FW_PP2_MAP(FW_DETAIL_HANDLER_OPT, __VA_ARGS__)))
#define FW_CLAUSE_ON_TICK(...) FW_DETAIL_BT_HANDLER(bt_tick, __VA_ARGS__)
#define FW_CLAUSE_ON_START(...) FW_DETAIL_BT_HANDLER(bt_start, __VA_ARGS__)
#define FW_CLAUSE_ON_RUNNING(...) FW_DETAIL_BT_HANDLER(bt_running, __VA_ARGS__)
#define FW_CLAUSE_ON_HALTED(...) FW_DETAIL_BT_HANDLER(bt_halted, __VA_ARGS__)
#define FW_CLAUSE_SAFE_STOP(fn, ...) \
    ::fw::detail::make_safe_stop(fn, #fn __VA_OPT__(, FW_PP2_MAP(FW_DETAIL_HANDLER_OPT, __VA_ARGS__)))
#define FW_CLAUSE_ON_EMERGENCY(port, fn, ...)                 \
    ::fw::detail::make_emergency(FW_DETAIL_IN_PORT(port), fn, \
                                 #fn __VA_OPT__(, FW_PP2_MAP(FW_DETAIL_HANDLER_OPT, __VA_ARGS__)))
#define FW_CLAUSE_WATCHDOG(port, t) ::fw::detail::make_watchdog<FW_CSTR(port)>(t)
#define FW_CLAUSE_ON_READ(fn, ...) \
    ::fw::detail::make_read(fn, #fn __VA_OPT__(, FW_PP2_MAP(FW_DETAIL_HANDLER_OPT, __VA_ARGS__)))
#define FW_CLAUSE_PREFIX(p) \
    ::fw::detail::PrefixClause { p }
#define FW_CLAUSE_PARAMS(T) \
    ::fw::detail::ParamsClause<T> {}
#define FW_CLAUSE_ONE_INSTANCE \
    ::fw::detail::OneInstanceClause {}
#define FW_CLAUSE_ON_FILE_CHANGED(fn) ::fw::detail::make_file_changed(fn)
#define FW_CLAUSE_RESOURCES(...) ::fw::detail::make_resources(FW_PP2_MAP(FW_DETAIL_RES_PORT, __VA_ARGS__))
// (name, T, read | write [, NONBLOCKING]); fw::File: (name, fw::File, read | read_write)
#define FW_DETAIL_RES_PORT(p) FW_DETAIL_RES_PORT_I p
#define FW_DETAIL_RES_PORT_I(name, T, mode, ...) \
    ::fw::detail::res_port<T, FW_CSTR(name)>(    \
        ::fw::detail::res_##mode##_t {} __VA_OPT__(, ::fw::detail::res_opt_##__VA_ARGS__{}))
#define FW_CLAUSE_SERVES(port, fn, ...)                       \
    ::fw::detail::make_serves(FW_DETAIL_SERVE_PORT(port), fn, \
                              #fn __VA_OPT__(, FW_PP2_MAP(FW_DETAIL_HANDLER_OPT, __VA_ARGS__)))

// Call and serve ports
#define FW_DETAIL_CALL_PORT(p) FW_DETAIL_CALL_PORT_I p
#define FW_DETAIL_CALL_PORT_I(name, Srv, ...) \
    ::fw::detail::call_port<Srv, FW_CSTR(name)>(__VA_OPT__(FW_PP3_MAP(FW_DETAIL_CALL_OPT, __VA_ARGS__)))
#define FW_DETAIL_SERVE_PORT(p) FW_DETAIL_SERVE_PORT_I p
#define FW_DETAIL_SERVE_PORT_I(name, Srv) ::fw::detail::serve_port<Srv, FW_CSTR(name)>()
#define FW_IS_CALL_OPT_MAX_INFLIGHT(...) FW_PP_PROBE
#define FW_IS_CALL_OPT_TIMEOUT(...) FW_PP_PROBE
#define FW_DETAIL_CALL_OPT(o) \
    FW_PP_IIF(FW_PP_CHECK(FW_IS_CALL_OPT_##o))(FW_DETAIL_CALL_OPT_OK, FW_DETAIL_CALL_OPT_BAD)(o)
#define FW_DETAIL_CALL_OPT_OK(o) FW_CALL_OPT_##o
#define FW_DETAIL_CALL_OPT_BAD(o) \
    FW_PP_ERROR("fw: unknown call port option; expected MAX_INFLIGHT(n) or TIMEOUT(t)")::fw::detail::BadKeyword {}
#define FW_CALL_OPT_MAX_INFLIGHT(n) \
    ::fw::detail::MaxInflightOpt { n }
#define FW_CALL_OPT_TIMEOUT(t) ::fw::detail::TimeoutOpt(t)

// Ports
// Keyword checks are emitted before the port expression: when a type was split at a top-level comma,
// the compiler then reports our message before its own errors about the broken type.
#define FW_DETAIL_IN_PORT(p) FW_DETAIL_IN_PORT_I p
#define FW_DETAIL_IN_PORT_I(name, T, pol, ...)                                                            \
    FW_DETAIL_CHECK_POLICY(pol)                                                                           \
    __VA_OPT__(FW_PP3_SEQ(FW_DETAIL_CHECK_PORT_OPT, __VA_ARGS__))::fw::detail::in_port<T, FW_CSTR(name)>( \
        FW_DETAIL_POLICY(pol) __VA_OPT__(, FW_PP3_MAP(FW_DETAIL_PORT_OPT, __VA_ARGS__)))
#define FW_DETAIL_OUT_PORT(p) FW_DETAIL_OUT_PORT_I p
#define FW_DETAIL_OUT_PORT_I(name, T, ...)                        \
    __VA_OPT__(FW_PP3_SEQ(FW_DETAIL_CHECK_PORT_OPT, __VA_ARGS__)) \
    ::fw::detail::out_port<T, FW_CSTR(name)>(__VA_OPT__(FW_PP3_MAP(FW_DETAIL_PORT_OPT, __VA_ARGS__)))

// Trigger policies
#define FW_IS_POLICY_trigger FW_PP_PROBE
#define FW_IS_POLICY_latest FW_PP_PROBE
#define FW_IS_POLICY_sync FW_PP_PROBE
#define FW_IS_POLICY_inout FW_PP_PROBE
#define FW_DETAIL_IS_POLICY(pol) FW_PP_CHECK(FW_IS_POLICY_##pol)
#define FW_DETAIL_CHECK_POLICY(pol) \
    FW_PP_IIF(FW_DETAIL_IS_POLICY(pol))(FW_DETAIL_NOTHING, FW_DETAIL_CHECK_POLICY_BAD)(pol)
// Each message is a single string literal: GCC's #pragma GCC error keeps only the first literal.
#define FW_DETAIL_CHECK_POLICY_BAD(pol) \
    FW_PP_ERROR(                        \
        "fw: invalid trigger policy; expected trigger, latest, sync or inout (BT algorithms). If the port type contains a top-level comma (e.g. std::map<K, V>), declare an alias first: using MyMap = std::map<K, V>;")
#define FW_DETAIL_POLICY(pol) FW_PP_IIF(FW_DETAIL_IS_POLICY(pol))(FW_DETAIL_POLICY_OK, FW_DETAIL_POLICY_BAD)(pol)
#define FW_DETAIL_POLICY_OK(pol) \
    FW_POLICY_##pol {}
#define FW_DETAIL_POLICY_BAD(pol) \
    ::fw::detail::trigger_t {}
#define FW_POLICY_trigger ::fw::detail::trigger_t
#define FW_POLICY_latest ::fw::detail::latest_t
#define FW_POLICY_sync ::fw::detail::sync_t
#define FW_POLICY_inout ::fw::detail::inout_t

// Port options
#define FW_IS_PORT_OPT_QUEUE(...) FW_PP_PROBE
#define FW_IS_PORT_OPT_INIT(...) FW_PP_PROBE
#define FW_IS_PORT_OPT_MAX_WAIT(...) FW_PP_PROBE
#define FW_IS_PORT_OPT_STREAM(...) FW_PP_PROBE
#define FW_IS_PORT_OPT_GUARANTEED FW_PP_PROBE
#define FW_IS_PORT_OPT_COALESCE FW_PP_PROBE
#define FW_DETAIL_IS_PORT_OPT(o) FW_PP_CHECK(FW_IS_PORT_OPT_##o)
#define FW_DETAIL_CHECK_PORT_OPT(o) \
    FW_PP_IIF(FW_DETAIL_IS_PORT_OPT(o))(FW_DETAIL_NOTHING, FW_DETAIL_CHECK_PORT_OPT_BAD)(o)
#define FW_DETAIL_CHECK_PORT_OPT_BAD(o) \
    FW_PP_ERROR(                        \
        "fw: unknown port option; expected QUEUE(n, drop_oldest / drop_newest), INIT(v), MAX_WAIT(t), STREAM(n), COALESCE or GUARANTEED (filesystem plugin outputs). If the port type contains a top-level comma (e.g. std::map<K, V>), declare an alias first: using MyMap = std::map<K, V>;")
#define FW_DETAIL_PORT_OPT(o) FW_PP_IIF(FW_DETAIL_IS_PORT_OPT(o))(FW_DETAIL_PORT_OPT_OK, FW_DETAIL_PORT_OPT_BAD)(o)
#define FW_DETAIL_PORT_OPT_OK(o) FW_PORT_OPT_##o
#define FW_DETAIL_PORT_OPT_BAD(o) \
    ::fw::detail::BadKeyword {}
#define FW_PORT_OPT_QUEUE(n, pol) \
    ::fw::detail::QueueOpt { n, ::fw::QueuePolicy::pol }
#define FW_PORT_OPT_INIT(...) ::fw::detail::make_init(__VA_ARGS__)
#define FW_PORT_OPT_MAX_WAIT(t) ::fw::detail::MaxWaitOpt(t)
#define FW_PORT_OPT_STREAM(n) \
    ::fw::detail::StreamOpt { n }
#define FW_PORT_OPT_GUARANTEED \
    ::fw::detail::GuaranteedOpt {}
#define FW_PORT_OPT_COALESCE \
    ::fw::detail::CoalesceOpt {}

// Handler options
#define FW_IS_HOPT_USES(...) FW_PP_PROBE
#define FW_IS_HOPT_EMITS(...) FW_PP_PROBE
#define FW_IS_HOPT_MAX_WAIT(...) FW_PP_PROBE
#define FW_IS_HOPT_catchup FW_PP_PROBE
#define FW_IS_HOPT_SYNC_EXACT FW_PP_PROBE
#define FW_IS_HOPT_SYNC_SLOP(...) FW_PP_PROBE
#define FW_DETAIL_HANDLER_OPT(o) \
    FW_PP_IIF(FW_PP_CHECK(FW_IS_HOPT_##o))(FW_DETAIL_HANDLER_OPT_OK, FW_DETAIL_HANDLER_OPT_BAD)(o)
#define FW_DETAIL_HANDLER_OPT_OK(o) FW_HOPT_##o
#define FW_DETAIL_HANDLER_OPT_BAD(o)                                                                                                            \
    FW_PP_ERROR(                                                                                                                                \
        "fw: unknown handler option; expected USES(...), EMITS(...), MAX_WAIT(t), catchup (ON_PERIOD), SYNC_EXACT or SYNC_SLOP(t) (ON_SYNC)"):: \
        fw::detail::BadKeyword {}
#define FW_DETAIL_NAME(s) FW_CSTR(s)
#define FW_HOPT_USES(...) \
    ::fw::detail::Uses<FW_PP3_MAP(FW_DETAIL_NAME, __VA_ARGS__)> {}
#define FW_HOPT_EMITS(...) \
    ::fw::detail::Emits<FW_PP3_MAP(FW_DETAIL_NAME, __VA_ARGS__)> {}
#define FW_HOPT_MAX_WAIT(t) ::fw::detail::MaxWaitOpt(t)
#define FW_HOPT_catchup \
    ::fw::detail::catchup_t {}
#define FW_HOPT_SYNC_EXACT \
    ::fw::detail::SyncExactOpt {}
#define FW_HOPT_SYNC_SLOP(t) ::fw::detail::SyncSlopOpt(t)

// Block options
#define FW_IS_BLOCK_OPT_FW_REENTRANT FW_PP_PROBE
#define FW_IS_BLOCK_OPT_MAX_WAIT(...) FW_PP_PROBE
#define FW_IS_BLOCK_OPT_THREADS(...) FW_PP_PROBE
#define FW_IS_BLOCK_OPT_RESTART_PROCESS FW_PP_PROBE
#define FW_IS_BLOCK_OPT_SYNC_EXACT FW_PP_PROBE
#define FW_IS_BLOCK_OPT_SYNC_SLOP(...) FW_PP_PROBE
#define FW_DETAIL_BLOCK_OPT(o) \
    FW_PP_IIF(FW_PP_CHECK(FW_IS_BLOCK_OPT_##o))(FW_DETAIL_BLOCK_OPT_OK, FW_DETAIL_BLOCK_OPT_BAD)(o)
#define FW_DETAIL_BLOCK_OPT_OK(o) FW_BLOCK_OPT_##o
#define FW_DETAIL_BLOCK_OPT_BAD(o)                                                                                               \
    FW_PP_ERROR(                                                                                                                 \
        "fw: unknown block option; expected FW_REENTRANT, MAX_WAIT(t), THREADS(n), RESTART_PROCESS, SYNC_EXACT or SYNC_SLOP(t)") \
    ::fw::detail::BadKeyword {}
#define FW_BLOCK_OPT_FW_REENTRANT \
    ::fw::detail::ReentrantOpt {}
#define FW_BLOCK_OPT_MAX_WAIT(t) ::fw::detail::MaxWaitOpt(t)
#define FW_BLOCK_OPT_THREADS(n) \
    ::fw::detail::ThreadsOpt { n }
#define FW_BLOCK_OPT_RESTART_PROCESS \
    ::fw::detail::RestartProcessOpt {}
#define FW_BLOCK_OPT_SYNC_EXACT \
    ::fw::detail::SyncExactOpt {}
#define FW_BLOCK_OPT_SYNC_SLOP(t) ::fw::detail::SyncSlopOpt(t)

// PERIOD options
#define FW_IS_PERIOD_OPT_catchup FW_PP_PROBE
#define FW_DETAIL_PERIOD_OPT(o) \
    FW_PP_IIF(FW_PP_CHECK(FW_IS_PERIOD_OPT_##o))(FW_DETAIL_PERIOD_OPT_OK, FW_DETAIL_PERIOD_OPT_BAD)(o)
#define FW_DETAIL_PERIOD_OPT_OK(o) FW_PERIOD_OPT_##o
#define FW_DETAIL_PERIOD_OPT_BAD(o) \
    FW_PP_ERROR("fw: unknown PERIOD option; expected catchup")::fw::detail::BadKeyword {}
#define FW_PERIOD_OPT_catchup \
    ::fw::detail::catchup_t {}

#define FW_DETAIL_REGISTER(expr)                                                            \
    namespace {                                                                             \
    const bool FW_PP_CAT(fw_registered_block_, __COUNTER__) = ::fw::detail::register_block( \
        [] {                                                                                \
            using namespace std::chrono_literals;                                           \
            return expr;                                                                    \
        }(),                                                                                \
        __FILE__, __LINE__);                                                                \
    }

#define FW_REGISTER_ALGORITHM(fn, ...) \
    FW_DETAIL_REGISTER(::fw::detail::build_function<&fn>(#fn FW_DETAIL_CLAUSES(__VA_ARGS__)))

#define FW_REGISTER_ALGORITHM_CLASS(Cls, ...) \
    FW_DETAIL_REGISTER(::fw::detail::build_class<Cls>(#Cls FW_DETAIL_CLAUSES(__VA_ARGS__)))

// BT algorithms: tree leaves only
#define FW_REGISTER_BT_ACTION(fn, ...) \
    FW_DETAIL_REGISTER((::fw::detail::build_bt_function<&fn, ::fw::BtKind::action>(#fn FW_DETAIL_CLAUSES(__VA_ARGS__))))
#define FW_REGISTER_BT_CONDITION(fn, ...) \
    FW_DETAIL_REGISTER(                   \
        (::fw::detail::build_bt_function<&fn, ::fw::BtKind::condition>(#fn FW_DETAIL_CLAUSES(__VA_ARGS__))))
#define FW_REGISTER_BT_ACTION_CLASS(Cls, ...) \
    FW_DETAIL_REGISTER((::fw::detail::build_bt_class<Cls, false>(#Cls FW_DETAIL_CLAUSES(__VA_ARGS__))))
#define FW_REGISTER_BT_CONDITION_CLASS(Cls, ...) \
    FW_DETAIL_REGISTER((::fw::detail::build_bt_class<Cls, true>(#Cls FW_DETAIL_CLAUSES(__VA_ARGS__))))
