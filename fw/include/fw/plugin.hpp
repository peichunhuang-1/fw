#pragma once

// Filesystem plugins: a URI prefix x:// is the project folder <root>/x/; the plugin turns what is there into
// typed outputs that the graph connects to blocks (vocab://ORBvoc.bin -> tracking.vocab). One instance per
// (URI, box). Its callbacks take a PluginContext and send with ctx.emit, in configure or later (its own threads).
//
//   struct VocabPlugin {
//       void on_configure(fw::PluginContext& ctx) { ctx.emit("vocab", load_vocabulary(ctx.path())); }
//   };
//   FW_REGISTER_FS_PLUGIN(VocabPlugin, PREFIX("vocab"),
//       OUTPUTS(("vocab", ORBVocabulary, GUARANTEED)),   // GUARANTEED: a value is there once configure is done
//       ON_CONFIGURE(&VocabPlugin::on_configure));
//
// Hot reload: ON_FILE_CHANGED(&Cls::fn) (void fn(fw::PluginContext&)) is called when its file was written (closed
// by the writer, or renamed into place) or removed; it reads it again and emits. Plugins without it are not watched.
// It never runs at the same time as the plugin's other callbacks.
//
// A plugin with one output is connected by its URI alone; with several, by uri:port (a URI path has no ':').
//
// PARAMS(T) gives it a parameter port "params", fed from a parameter source in the graph
// (config://ws.yaml -> maps://site/:params); ctx.params<T>() returns its current value, as for a driver.
// ONE_INSTANCE: its file has one instance in the whole graph (large data: a working set, a vocabulary).
// The PluginContext& of a callback is valid during that callback; a thread of the plugin's own sends through
// ctx.keep(), valid until the plugin's ON_CLEANUP returned (the plugin stops its threads before that).
//
// Write ports: a plugin that writes declares trigger inputs with ON, an optional ON_EOS and write confirmation
// with SERVES; its handlers take fw::PluginContext& first and have no USES / EMITS. They run on the plugin's own
// writer thread (never a worker), in arrival order across ports, and never at the same time as its other callbacks.
// A write port must declare its QUEUE (the graph may override it on the connection); any drop makes it degraded.
//
//   struct TrajWriter {
//       void on_pose(fw::PluginContext& ctx, const Pose& p) { ctx.output() << p.x << ' ' << p.y << '\n'; }
//   };
//   FW_REGISTER_FS_PLUGIN(TrajWriter, PREFIX("traj"),
//       ON(("pose", Pose, trigger, QUEUE(256, drop_newest)), &TrajWriter::on_pose));

#include <array>
#include <memory>
#include <ostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <vector>

#include "fw/call.hpp"
#include "fw/descriptor.hpp"
#include "fw/driver.hpp"
#include "fw/msg.hpp"
#include "fw/register.hpp"

namespace fw {

class PluginContext {
public:
    virtual ~PluginContext() = default;

    // The URI as the graph writes it, e.g. config://cam.yaml#/left
    virtual const std::string& uri() const = 0;
    // The file it names: <project root>/<prefix>/<path>, with {box} (the box's name) and {start} (the system time of
    // this configure, YYYYmmdd-HHMMSS) filled in
    virtual const std::string& path() const = 0;
    // The JSON Pointer after #, without it; empty when none
    virtual const std::string& fragment() const = 0;
    // What the plugin's registration declares: its name and ports
    virtual const BlockDescriptor& descriptor() const = 0;
    // The input this instance feeds (a factory-made plugin such as config:// decodes for its parameter type)
    virtual const InputPortDesc& target() const = 0;

    // The project root
    virtual const std::string& root() const = 0;

    // Reports the plugin's health; writes a warning to the box's log. A write that failed reports degraded or
    // error with the reason (it is the plugin's last error in the statistics)
    virtual void report(Health h, std::string message) = 0;
    // What its write handlers have thrown, as fw::Context::exceptions
    virtual ExceptionCount exceptions() const = 0;
    // The file to write, piece by piece: ctx.output() << x. What is written goes to <path>.partial, which fw gives its
    // name once the file is complete: after ON_EOS (or the end of the data, without one), and after ON_CLEANUP when the
    // graph is stopped before that. Until then, and when a write fails or the process crashes, the file of the last run
    // is there. Only from the plugin's callbacks, not from its own threads (keep()).
    virtual std::ostream& output() = 0;
    // The whole file at once, for a plugin that keeps the latest value or answers a request to save: it is on disk, and
    // in place, when this returns. Throws, and leaves the file as it is, when it cannot
    virtual void write_file(std::string_view content) = 0;
    // A write handler wrote this many bytes by itself (the plugin's write statistics have those of the two above)
    virtual void wrote(std::size_t bytes) = 0;
    // What feeds a write port: "block.port" and its output (type, .msg form, serialization); port null when
    // nothing is connected
    struct Source {
        std::string name;
        const OutputPortDesc* port = nullptr;
    };
    // What feeds this write port (by its index)
    virtual Source source(std::size_t input) const = 0;
    // The time on the box's ROS clock
    virtual Time now() const = 0;
    // Writes a warning to the box's log; the health stays as it is
    virtual void warn(const std::string& message) = 0;
    // The same context for the plugin's own threads, valid until its ON_CLEANUP returned
    virtual std::shared_ptr<PluginContext> keep() const = 0;
    // config:// in a sub-graph instance whose config pin is connected: its overrides; null
    // when none
    virtual const ConfigOverrides* overrides() const { return nullptr; }

    // The current value of the PARAMS port: ctx.params<MyParams>()
    template <class T>
    Msg<T> params() const {
        for (const auto& in : descriptor().inputs)
            if (in.name == "params" && in.params) {
                if (in.type != type_id<T>())
                    throw std::invalid_argument("fw: plugin '" + descriptor().name + "' declares PARAMS(" +
                                                std::string(in.type) + "), not PARAMS(" + std::string(type_id<T>()) +
                                                ")");
                return Msg<T>::from_any(params_any());
            }
        throw std::invalid_argument("fw: plugin '" + descriptor().name + "' declares no PARAMS");
    }

    // Sends a value on an output, stamped with the ROS clock now
    template <class T>
    void emit(std::string_view port, T value) {
        const std::size_t i = output_index(port, type_id<T>());
        emit_payload(i, std::make_shared<T>(std::move(value)));
    }
    // Sends a payload of the output's type (no type check: the caller made it, e.g. from a ParamsSchema)
    void emit_payload(std::size_t output, std::shared_ptr<const void> payload) { emit_any(output, std::move(payload)); }

protected:
    virtual void emit_any(std::size_t output, std::shared_ptr<const void> payload) = 0;
    virtual AnyMsg params_any() const = 0;

private:
    std::size_t output_index(std::string_view port, TypeId type) const {
        const auto& outs = descriptor().outputs;
        for (std::size_t i = 0; i < outs.size(); ++i)
            if (outs[i].name == port) {
                if (outs[i].type != type)
                    throw std::invalid_argument("fw: plugin '" + descriptor().name + "' emits " + std::string(type) +
                                                " on '" + std::string(port) + "', declared as " +
                                                std::string(outs[i].type));
                return i;
            }
        throw std::invalid_argument("fw: plugin '" + descriptor().name + "' has no output '" + std::string(port) + "'");
    }
};

namespace detail {

template <class Cls>
class PluginBlock final : public PluginInstance {
public:
    using Hook = void (Cls::*)(PluginContext&);
    PluginBlock(std::shared_ptr<const std::array<Hook, 5>> hooks, std::shared_ptr<const std::vector<Thunk>> thunks)
        : hooks_(std::move(hooks)), thunks_(std::move(thunks)) {}
    void invoke(std::size_t handler, Invocation& inv) override { (*thunks_)[handler](&obj_, inv); }
    void call(HandlerKind kind, PluginContext& ctx) override {
        const int i = kind == HandlerKind::configure    ? 0
                      : kind == HandlerKind::activate   ? 1
                      : kind == HandlerKind::deactivate ? 2
                                                        : 3;
        if (const Hook h = (*hooks_)[i]) (obj_.*h)(ctx);
    }
    void file_changed(PluginContext& ctx) override {
        if (const Hook h = (*hooks_)[4]) (obj_.*h)(ctx);
    }

private:
    Cls obj_;
    std::shared_ptr<const std::array<Hook, 5>> hooks_;
    std::shared_ptr<const std::vector<Thunk>> thunks_;  // its write handlers
};

template <class C> struct ue_of {
    using U = Uses<>;
    using E = Emits<>;
};
template <class P, class F, class U_, class E_> struct ue_of<OnClause<P, F, U_, E_>> {
    using U = U_;
    using E = E_;
};
template <class F, class U_, class E_> struct ue_of<OnEosClause<F, U_, E_>> {
    using U = U_;
    using E = E_;
};
template <class P, class F, class U_, class E_> struct ue_of<ServesClause<P, F, U_, E_>> {
    using U = U_;
    using E = E_;
};
template <class C> struct uses_of {
    static constexpr bool empty = std::is_same_v<typename ue_of<C>::U, Uses<>>;
};
template <class C> struct emits_of {
    static constexpr bool empty = std::is_same_v<typename ue_of<C>::E, Emits<>>;
};

template <class C> struct is_write_clause
    : std::bool_constant<is_on<C>::value || is_on_eos<C>::value || is_serves<C>::value> {};

// A write handler: fw::PluginContext& first, no USES / EMITS; a write port declares its QUEUE
template <class C>
constexpr bool check_write_clause() {
    if constexpr (is_write_clause<C>::value) {
        using Fn = decltype(std::declval<C>().fn);
        static_assert(strip_ctx<typename fn_sig<Fn>::params>::plugin,
                      "fw: a plugin's ON / ON_EOS / SERVES handler takes fw::PluginContext& as its first parameter");
        static_assert(uses_of<C>::empty && emits_of<C>::empty, "fw: a plugin's write handlers have no USES / EMITS");
        if constexpr (is_on<C>::value)
            static_assert(decltype(std::declval<C>().port)::has_queue,
                          "fw: a plugin's write port declares its QUEUE(depth, policy): dropped data is missing from "
                          "the file, so the framework does not pick a default");
    }
    return true;
}

// The write handlers go through the algorithms' builder: ports, handler descriptors, calls
template <class Cls, class Tuple, std::size_t... I>
BlockDescriptor build_write_part(const char* name, const Tuple& t, std::index_sequence<I...>) {
    return build_block<Cls>(name, nullptr, std::get<I>(t)...);
}
template <class C>
auto write_clause_tuple(const C& c) {
    if constexpr (is_write_clause<C>::value) return std::tuple<C>(c);
    else return std::tuple<>();
}

template <class Cls, class C>
void add_plugin_clause(BlockDescriptor& d, std::array<void (Cls::*)(PluginContext&), 5>& hooks, const C& c) {
    if constexpr (std::is_same_v<C, PrefixClause>) {
        d.prefix = c.prefix;
    } else if constexpr (std::is_same_v<C, OneInstanceClause>) {
        d.one_instance = true;
    } else if constexpr (is_inst<ParamsClause, C>::value) {
        for (const auto& in : d.inputs)
            if (in.name == "params")
                Registry::instance().add_error("filesystem plugin '" + d.name +
                                               "': a write port is named 'params', "
                                               "the name of its PARAMS port");
        add_params_port(d, c);
    } else if constexpr (is_inst<FileChangedClause, C>::value) {
        static_assert(std::is_same_v<decltype(c.fn), void (Cls::*)(PluginContext&)>,
                      "fw: ON_FILE_CHANGED is void Cls::fn(fw::PluginContext&)");
        if constexpr (std::is_same_v<decltype(c.fn), void (Cls::*)(PluginContext&)>) {
            hooks[4] = c.fn;
            d.watches_file = true;
        }
    } else if constexpr (is_inst<OutputsClause, C>::value) {
        using OutputList = typename ports_of<C>::type;
        static_assert(names_unique<OutputList>::value, "fw: output port names must be unique within a plugin");
        d.outputs = out_descs(c.ports, std::make_index_sequence<tlen<OutputList>::value>{});
    } else if constexpr (is_write_clause<C>::value) {
        // built by build_write_part
    } else if constexpr (is_lifecycle<C>::value) {
        static_assert(std::is_same_v<decltype(c.fn), void (Cls::*)(PluginContext&)>,
                      "fw: a plugin's ON_CONFIGURE / ON_ACTIVATE / ON_DEACTIVATE / ON_CLEANUP is "
                      "void Cls::fn(fw::PluginContext&), without USES / EMITS (it sends with ctx.emit)");
        if constexpr (std::is_same_v<decltype(c.fn), void (Cls::*)(PluginContext&)>) {
            constexpr HandlerKind k = lifecycle_kind_of<C>::value;
            hooks[k == HandlerKind::configure    ? 0
                  : k == HandlerKind::activate   ? 1
                  : k == HandlerKind::deactivate ? 2
                                                 : 3] = c.fn;
        }
    } else {
        static_assert(
            always_false<C>,
            "fw: a filesystem plugin takes PREFIX, ONE_INSTANCE, PARAMS, OUTPUTS, ON (write ports), ON_EOS, SERVES, "
            "ON_CONFIGURE / ON_ACTIVATE / ON_DEACTIVATE / ON_CLEANUP and ON_FILE_CHANGED");
    }
}

std::string check_plugin_prefix(const std::string& prefix);  // why the prefix is not usable, empty when it is

template <class Cls, class... Cs>
BlockDescriptor build_plugin(const char* name, const Cs&... cs) {
    static_assert(std::is_class_v<Cls> && std::is_default_constructible_v<Cls>,
                  "fw: a filesystem plugin is a default constructible class");
    static_assert(count_same<PrefixClause, Cs...> == 1, "fw: a filesystem plugin declares its PREFIX(\"x\") once");
    static_assert(count_inst<OutputsClause, Cs...> <= 1, "fw: a filesystem plugin declares at most one OUTPUTS clause");
    static_assert(count_inst<ParamsClause, Cs...> <= 1 && count_same<OneInstanceClause, Cs...> <= 1,
                  "fw: a filesystem plugin declares PARAMS and ONE_INSTANCE at most once");
    static_assert((check_write_clause<Cs>() && ...));
    constexpr bool writes = count_if<is_on, Cs...> + count_if<is_serves, Cs...> > 0;
    static_assert(writes || count_if<is_on_eos, Cs...> == 0,
                  "fw: a plugin's ON_EOS goes with its write ports (ON / SERVES)");
    BlockDescriptor d;
    std::shared_ptr<const std::vector<Thunk>> thunks = std::make_shared<const std::vector<Thunk>>();
    if constexpr (writes) {
        auto wc = std::tuple_cat(write_clause_tuple(cs)...);
        BlockDescriptor w = build_write_part<Cls>(name, wc,
                                                  std::make_index_sequence<std::tuple_size_v<decltype(wc)>>{});
        d.inputs = std::move(w.inputs);
        d.serves = std::move(w.serves);
        d.handlers = std::move(w.handlers);
        thunks = std::static_pointer_cast<const std::vector<Thunk>>(w.thunks);
    }
    d.name = name;
    d.kind = BlockKind::fs_plugin;
    std::array<void (Cls::*)(PluginContext&), 5> hooks{};
    (add_plugin_clause<Cls>(d, hooks, cs), ...);
    if (auto why = check_plugin_prefix(d.prefix); !why.empty())
        Registry::instance().add_error("filesystem plugin '" + d.name + "': " + why);
    if (d.outputs.empty() && d.inputs.empty() && d.serves.empty())
        Registry::instance().add_error("filesystem plugin '" + d.name + "' has no output and no write port");
    auto shared = std::make_shared<const std::array<void (Cls::*)(PluginContext&), 5>>(hooks);
    d.create_plugin = [shared, thunks] {
        return std::unique_ptr<PluginInstance>(new PluginBlock<Cls>(shared, thunks));
    };
    return d;
}

}  // namespace detail
}  // namespace fw

#define FW_REGISTER_FS_PLUGIN(Cls, ...) \
    FW_DETAIL_REGISTER(::fw::detail::build_plugin<Cls>(#Cls FW_DETAIL_CLAUSES(__VA_ARGS__)))
