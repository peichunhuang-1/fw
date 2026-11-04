#pragma once

// Active drivers (§4.7): the framework gives each driver its own thread; the driver runs its own loop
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
// every block downstream (§4.3 EOS). Returning without it while the box is active is an error (§4.7).
// PARAMS (bound to filesystem sources) arrives with M4.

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

    // The end of this driver's data (§4.3): nothing may be emitted afterwards (emit throws); return from run() next
    virtual void eos() = 0;

    // For type-erased drivers such as the mcap driver: the binding (nullptr for other drivers), waiting for the box to
    // be idle (lossless replay; false once stopping), the ROS clock it drives (/clock), and lossless mode
    virtual const ReplayBinding* replay() const { return nullptr; }
    virtual bool wait_idle() { return ok(); }
    virtual void publish_clock(Time) {}
    virtual void set_lossless(bool) {}
    // Emits a message of output `output` whose payload has the port's type (no type check: the caller decoded it)
    void emit_message(std::size_t output, AnyMsg msg) { emit_any(output, std::move(msg)); }

    // Emits a new message with an explicit timestamp (the sensor sampling time, §4.3)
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

    virtual const BlockDescriptor& descriptor() const = 0;

protected:
    virtual void emit_any(std::size_t output, AnyMsg msg) = 0;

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
        throw std::invalid_argument("fw: driver '" + descriptor().name + "' has no output port '" + std::string(port) + "'");
    }
};

namespace detail {

template <auto Fn, class... Cs>
BlockDescriptor build_driver(const char* name, const Cs&... cs) {
    static_assert(std::is_same_v<decltype(Fn), void (*)(DriverContext&)>,
                  "fw: a driver is a function void run(fw::DriverContext& ctx)");
    static_assert(sizeof...(Cs) == count_inst<OutputsClause, Cs...> && count_inst<OutputsClause, Cs...> == 1,
                  "fw: a driver takes exactly one OUTPUTS clause (PARAMS arrives with the filesystem layer, M4)");
    auto outs = get_clause<OutputsClause>(cs...);
    using OutputList = typename ports_of<decltype(outs)>::type;
    static_assert(names_unique<OutputList>::value, "fw: output port names must be unique within a block");

    BlockDescriptor d;
    d.name = name;
    d.kind = BlockKind::driver;
    d.outputs = out_descs(outs.ports, std::make_index_sequence<tlen<OutputList>::value>{});
    d.run = Fn;
    return d;
}

}  // namespace detail
}  // namespace fw

#define FW_REGISTER_DRIVER(fn, ...) \
    FW_DETAIL_REGISTER(::fw::detail::build_driver<&fn>(#fn FW_DETAIL_CLAUSES(__VA_ARGS__)))
