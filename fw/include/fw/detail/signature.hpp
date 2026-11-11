#pragma once

// Deduce port types and ownership from the function signature (§4.1, §4.2).

#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>

#include "fw/bt.hpp"
#include "fw/msg.hpp"
#include "fw/optional.hpp"

namespace fw::detail {

enum class ParamKind {
    in_ref,       // const T&                  borrow, zero copy
    in_msg,       // Msg<T> / const Msg<T>&    hold, refcount +1
    in_copy,      // T                         by value; moved when sole owner, otherwise copied
    in_opt_ref,   // Optional<const T&>        latest, empty when no value yet
    in_opt_msg,   // Optional<Msg<T>>          latest, empty when no value yet
    out_value,    // T&
    out_opt,      // Optional<T>&              no message when left empty
    out_msg,      // Msg<T>&                   forward / explicit timestamp
    out_opt_msg,  // Optional<Msg<T>>&
    inout,        // InOut<T>&                 BT algorithms: read-modify-write a key (§4.13)
    invalid,
};

constexpr bool is_input(ParamKind k) { return k <= ParamKind::in_opt_msg; }
constexpr bool is_output(ParamKind k) { return k >= ParamKind::out_value && k <= ParamKind::out_opt_msg; }
constexpr bool is_optional_input(ParamKind k) { return k == ParamKind::in_opt_ref || k == ParamKind::in_opt_msg; }
constexpr bool is_optional_output(ParamKind k) { return k == ParamKind::out_opt || k == ParamKind::out_opt_msg; }

template <class T> struct is_msg : std::false_type {};
template <class T> struct is_msg<Msg<T>> : std::true_type {};
template <class T> struct is_optional : std::false_type {};
template <class T> struct is_optional<Optional<T>> : std::true_type {};
template <class T> struct is_inout : std::false_type {};
template <class T> struct is_inout<InOut<T>> : std::true_type {};

template <class T>
inline constexpr bool is_plain = !is_msg<T>::value && !is_optional<T>::value && !is_inout<T>::value;

// ---- Parameter classification ----
template <class P, class = void>
struct param_traits {
    static constexpr ParamKind kind = ParamKind::invalid;
    using value_type = void;
};

// T / const T (by value)
template <class T>
struct param_traits<T, std::enable_if_t<!std::is_reference_v<T> && is_plain<std::remove_const_t<T>>>> {
    static constexpr ParamKind kind = ParamKind::in_copy;
    using value_type = std::remove_const_t<T>;
};
// const T&
template <class T>
struct param_traits<const T&, std::enable_if_t<is_plain<T>>> {
    static constexpr ParamKind kind = ParamKind::in_ref;
    using value_type = T;
};
// T&
template <class T>
struct param_traits<T&, std::enable_if_t<!std::is_const_v<T> && is_plain<T>>> {
    static constexpr ParamKind kind = ParamKind::out_value;
    using value_type = T;
};
// Msg<T>, const Msg<T>&
template <class T>
struct param_traits<Msg<T>> {
    static constexpr ParamKind kind = ParamKind::in_msg;
    using value_type = T;
};
template <class T>
struct param_traits<const Msg<T>&> : param_traits<Msg<T>> {};
// Msg<T>&
template <class T>
struct param_traits<Msg<T>&> {
    static constexpr ParamKind kind = ParamKind::out_msg;
    using value_type = T;
};
// Optional<const T&>
template <class T>
struct param_traits<Optional<const T&>> {
    static constexpr ParamKind kind = ParamKind::in_opt_ref;
    using value_type = T;
};
// Optional<Msg<T>>, const Optional<Msg<T>>&
template <class T>
struct param_traits<Optional<Msg<T>>> {
    static constexpr ParamKind kind = ParamKind::in_opt_msg;
    using value_type = T;
};
template <class T>
struct param_traits<const Optional<Msg<T>>&> : param_traits<Optional<Msg<T>>> {};
// Optional<Msg<T>>&
template <class T>
struct param_traits<Optional<Msg<T>>&> {
    static constexpr ParamKind kind = ParamKind::out_opt_msg;
    using value_type = T;
};
// Optional<T>&
template <class T>
struct param_traits<Optional<T>&, std::enable_if_t<is_plain<T>>> {
    static constexpr ParamKind kind = ParamKind::out_opt;
    using value_type = T;
};

// InOut<T>&
template <class T>
struct param_traits<InOut<T>&> {
    static constexpr ParamKind kind = ParamKind::inout;
    using value_type = T;
};

// ---- Argument holders: turn type-erased envelopes into what the user's signature asks for ----
template <class P, ParamKind K = param_traits<P>::kind>
struct Arg;

template <class P>
struct Arg<P, ParamKind::in_ref> {
    using T = typename param_traits<P>::value_type;
    const T* p;
    explicit Arg(AnyMsg* m) : p(static_cast<const T*>(m->data.get())) {}
    P get() { return *p; }
};

template <class P>
struct Arg<P, ParamKind::in_msg> {
    using T = typename param_traits<P>::value_type;
    Msg<T> m;
    explicit Arg(AnyMsg* a) : m(Msg<T>::from_any(*a)) {}
    P get() {
        if constexpr (std::is_reference_v<P>) return m;
        else return std::move(m);
    }
};

template <class P>
struct Arg<P, ParamKind::in_copy> {
    using T = typename param_traits<P>::value_type;
    T v;
    explicit Arg(AnyMsg* a) : v(take(a)) {}
    P get() { return std::move(v); }

    static T take(AnyMsg* a) {
        // Take ownership when we are the sole owner (the queue handed it over and no other downstream or
        // latest slot holds it). Payloads are always created non-const by the framework (make_shared<T>),
        // so moving out after const_cast is well defined.
        if (a->data.use_count() == 1) {
            T* p = const_cast<T*>(static_cast<const T*>(a->data.get()));
            return std::move(*p);
        }
        return *static_cast<const T*>(a->data.get());
    }
};

template <class P>
struct Arg<P, ParamKind::in_opt_ref> {
    using T = typename param_traits<P>::value_type;
    Optional<const T&> o;
    explicit Arg(AnyMsg* a) : o(a ? static_cast<const T*>(a->data.get()) : nullptr) {}
    P get() { return o; }
};

template <class P>
struct Arg<P, ParamKind::in_opt_msg> {
    using T = typename param_traits<P>::value_type;
    Optional<Msg<T>> o;
    explicit Arg(AnyMsg* a) {
        if (a) o = Msg<T>::from_any(*a);
    }
    P get() {
        if constexpr (std::is_reference_v<P>) return o;
        else return std::move(o);
    }
};

// Outputs: default-constructed before the call, turned into envelopes by collect() afterwards
template <class P>
struct Arg<P, ParamKind::out_value> {
    using T = typename param_traits<P>::value_type;
    static_assert(std::is_default_constructible_v<T>, "fw: output types must be default constructible");
    T v{};
    P get() { return v; }
    std::optional<AnyMsg> collect(Time stamp, const char*) {
        return AnyMsg{type_id<T>(), stamp, nullptr, std::make_shared<T>(std::move(v))};
    }
};

template <class P>
struct Arg<P, ParamKind::out_opt> {
    using T = typename param_traits<P>::value_type;
    Optional<T> v;
    P get() { return v; }
    std::optional<AnyMsg> collect(Time stamp, const char*) {
        if (!v) return std::nullopt;
        return AnyMsg{type_id<T>(), stamp, nullptr, std::make_shared<T>(std::move(*v))};
    }
};

// Msg<T>& keeps its own envelope (including the stamp) instead of inheriting the trigger's stamp (§4.3)
template <class P>
struct Arg<P, ParamKind::out_msg> {
    using T = typename param_traits<P>::value_type;
    Msg<T> v;
    P get() { return v; }
    std::optional<AnyMsg> collect(Time, const char* port) {
        if (!v) {
            throw std::runtime_error(std::string("fw: output port '") + port +
                                     "' is Msg<T>& but was not set; declare it as fw::Optional<Msg<T>>& "
                                     "if it may be left empty");
        }
        return std::move(v).any();
    }
};

struct InOutAccess {
    template <class T> static std::shared_ptr<T>& ptr(InOut<T>& v) { return v.p_; }
    template <class T> static bool& had(InOut<T>& v) { return v.had_; }
};

// The key's value, in place when the key is its only holder (§4.13), else a copy
template <class P>
struct Arg<P, ParamKind::inout> {
    using T = typename param_traits<P>::value_type;
    static_assert(std::is_copy_constructible_v<T>, "fw: an fw::InOut<T> port needs a copyable T (§4.13)");
    InOut<T> v;
    explicit Arg(AnyMsg* a) {
        if (!a || !a->data) return;
        auto& p = InOutAccess::ptr(v);
        if (a->data.use_count() == 1)  // created non-const by the framework (make_shared<T>)
            p = std::const_pointer_cast<T>(std::static_pointer_cast<const T>(a->data));
        else
            p = std::make_shared<T>(*static_cast<const T*>(a->data.get()));
        InOutAccess::had(v) = true;
    }
    P get() { return v; }
    // What goes back to the key: unset when nothing does (no value before, none after); an empty value clears it
    std::optional<std::optional<AnyMsg>> collect(Time stamp) {
        auto& p = InOutAccess::ptr(v);
        if (p) return std::optional<AnyMsg>(AnyMsg{type_id<T>(), stamp, nullptr, std::move(p)});
        if (InOutAccess::had(v)) return std::optional<AnyMsg>{};
        return std::nullopt;
    }
};

template <class P>
struct Arg<P, ParamKind::out_opt_msg> {
    using T = typename param_traits<P>::value_type;
    Optional<Msg<T>> v;
    P get() { return v; }
    std::optional<AnyMsg> collect(Time, const char*) {
        if (!v || !*v) return std::nullopt;
        return std::move(*v).any();
    }
};

}  // namespace fw::detail
