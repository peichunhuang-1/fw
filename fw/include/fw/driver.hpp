#pragma once

// Active drivers: the framework gives each driver its own thread; the driver runs its own loop
// and calls emit(). Drivers only have outputs.
//
//   void run(fw::DriverContext& ctx) {
//       while (ctx.ok()) {                      // false once deactivate / shutdown starts
//           auto frame = cam.read();
//           ctx.emit("image", std::move(frame), stamp);
//       }
//   }
//   FW_REGISTER_DRIVER(run, OUTPUTS(("image", Image)));
//
// A finite driver (a file, a dataset) calls ctx.eos() after its last emit and returns: the end of its data reaches
// every block downstream. Returning without it while the box is active is an error.
//
// Parameters: PARAMS(T) with a FW_PARAMS structure T gives the driver an input port "params", connected in
// the graph like any other (config://drivers/cam.yaml -> cam.params). ctx.params<T>() returns the current value: a
// snapshot that stays as it is while held; call it again for a newer one (hot reload).
//
//   FW_REGISTER_DRIVER(run, PARAMS(CamParams), OUTPUTS(("image", Image)));

#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>

#include "fw/descriptor.hpp"
#include "fw/msg.hpp"
#include "fw/register.hpp"

namespace fw {

class DriverContext {
public:
    virtual ~DriverContext() = default;

    // False once the box starts deactivating; the loop must then return.
    virtual bool ok() const = 0;

    // Sleeps up to d, waking early when the driver is asked to stop. Returns ok() afterwards.
    virtual bool sleep_for(Duration d) = 0;

    // For a loop at a fixed rate: sleeps until one period after the previous call was due (the first call: after
    // now), so the work of an iteration and a late wake-up do not add to the period. More than one period late, it
    // starts over from now instead of catching up. Wakes early and returns as sleep_for does.
    virtual bool sleep_period(Duration period) = 0;

    // The end of this driver's data: nothing may be emitted afterwards (emit throws); return from run() next
    virtual void eos() = 0;

    // For replay drivers such as the mcap driver: what the graph binds to it; nullptr for other drivers
    virtual const ReplayBinding* replay() const { return nullptr; }
    // For replay drivers: waits for the box to be idle (lossless replay); false once stopping
    virtual bool wait_idle() { return ok(); }
    // For replay drivers: sets the ROS clock the driver drives (/clock)
    virtual void publish_clock(Time) {}
    // For replay drivers: lossless mode, in which the driver's own box drops no message
    virtual void set_lossless(bool) {}
    // For replay drivers: emits a message of output `output` whose payload has the port's type (no type check: the
    // caller decoded it)
    void emit_message(std::size_t output, AnyMsg msg) { emit_any(output, std::move(msg)); }

    // Emits a new message with an explicit timestamp (the sensor sampling time)
    template <class T>
    void emit(std::string_view port, T value, Time stamp) {
        const std::size_t i = output_index(port, type_id<T>());
        emit_any(i, std::move(make_msg(std::move(value), stamp)).any());
    }

    // Emits an existing message with its own envelope (zero copy)
    template <class T>
    void emit(std::string_view port, Msg<T> msg) {
        const std::size_t i = output_index(port, type_id<T>());
        emit_any(i, std::move(msg).any());
    }

    // What the driver's registration declares: its name and ports
    virtual const BlockDescriptor& descriptor() const = 0;

    // The current value of the PARAMS port: ctx.params<MyParams>()
    template <class T>
    Msg<T> params() const {
        const auto& in = descriptor().inputs;
        if (in.empty() || in[0].type != type_id<T>())
            throw std::invalid_argument(
                "fw: driver '" + descriptor().name + "' declares " +
                (in.empty() ? std::string("no PARAMS") : "PARAMS(" + std::string(in[0].type) + ")") + ", not PARAMS(" +
                std::string(type_id<T>()) + ")");
        return Msg<T>::from_any(params_any());
    }

protected:
    virtual void emit_any(std::size_t output, AnyMsg msg) = 0;
    virtual AnyMsg params_any() const { return {}; }

private:
    std::size_t output_index(std::string_view port, TypeId type) const {
        const auto& outs = descriptor().outputs;
        for (std::size_t i = 0; i < outs.size(); ++i) {
            if (outs[i].name == port) {
                if (outs[i].type != type) {
                    throw std::invalid_argument("fw: driver '" + descriptor().name + "' emits " + std::string(type) +
                                                " on port '" + std::string(port) + "', declared as " +
                                                std::string(outs[i].type));
                }
                return i;
            }
        }
        throw std::invalid_argument("fw: driver '" + descriptor().name + "' has no output port '" + std::string(port) +
                                    "'");
    }
};

namespace detail {

// PARAMS(T): the driver's input "params", a latest port of the FW_PARAMS type T
inline void add_params_port(BlockDescriptor&) {}
template <class C, class... Rest>
void add_params_port(BlockDescriptor& d, const C&, const Rest&... rest) {
    if constexpr (is_inst<ParamsClause, C>::value) {
        using T = typename params_of<C>::type;
        static_assert(ParamsTraits<T>::declared, "fw: PARAMS(T) needs a structure declared with FW_PARAMS");
        InputPortDesc p;
        p.name = "params";
        p.type = type_id<T>();
        p.trigger = Trigger::latest;
        p.params = &params_schema<T>();
        d.inputs.push_back(p);
    } else {
        add_params_port(d, rest...);
    }
}

template <auto Fn, class... Cs>
BlockDescriptor build_driver(const char* name, const Cs&... cs) {
    static_assert(std::is_same_v<decltype(Fn), void (*)(DriverContext&)>,
                  "fw: a driver is a function void run(fw::DriverContext& ctx)");
    static_assert(count_inst<OutputsClause, Cs...> == 1 && count_inst<ParamsClause, Cs...> <= 1 &&
                      sizeof...(Cs) == count_inst<OutputsClause, Cs...> + count_inst<ParamsClause, Cs...>,
                  "fw: a driver takes one OUTPUTS clause and at most one PARAMS clause");
    auto outs = get_clause<OutputsClause>(cs...);
    using OutputList = typename ports_of<decltype(outs)>::type;
    static_assert(names_unique<OutputList>::value, "fw: output port names must be unique within a block");

    BlockDescriptor d;
    d.name = name;
    d.kind = BlockKind::driver;
    d.outputs = out_descs(outs.ports, std::make_index_sequence<tlen<OutputList>::value>{});
    d.run = Fn;
    add_params_port(d, cs...);
    return d;
}

}  // namespace detail
}  // namespace fw

#define FW_REGISTER_DRIVER(fn, ...) \
    FW_DETAIL_REGISTER(::fw::detail::build_driver<&fn>(#fn FW_DETAIL_CLAUSES(__VA_ARGS__)))
