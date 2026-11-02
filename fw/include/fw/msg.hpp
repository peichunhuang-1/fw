#pragma once

#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

#include "fw/time.hpp"
#include "fw/type_id.hpp"

namespace fw {

// Envelope extension area (batch etc., §6 TODO). Empty for now; new fields go here only,
// so the layout of AnyMsg stays the same and the ABI does not break.
struct EnvelopeExt;

// Type-erased envelope: queues, latest values and forwarding all pass this around.
// The payload is shared via shared_ptr<const void> (zero copy); the envelope itself is copied by value.
struct AnyMsg {
    TypeId type;
    Time stamp;
    std::shared_ptr<const EnvelopeExt> ext;  // reserved, always null for now
    std::shared_ptr<const void> data;

    explicit operator bool() const { return data != nullptr; }
};

template <class T>
class Msg {
public:
    Msg() = default;

    // Framework internal: restore from a type-erased envelope. Throws on type mismatch
    // (already checked at load time, so this should never happen).
    static Msg from_any(AnyMsg m) {
        if (m.data && m.type != type_id<T>()) {
            throw std::logic_error("fw: Msg type mismatch: expected " + std::string(type_id<T>()) + ", got " +
                                   std::string(m.type));
        }
        Msg r;
        r.m_ = std::move(m);
        return r;
    }

    const T& operator*() const { return *get(); }
    const T* operator->() const { return get(); }
    const T* get() const { return static_cast<const T*>(m_.data.get()); }
    explicit operator bool() const { return m_.data != nullptr; }

    Time stamp() const { return m_.stamp; }

    const AnyMsg& any() const& { return m_; }
    AnyMsg any() && { return std::move(m_); }

private:
    AnyMsg m_;
};

// Create a new message with an explicit timestamp (overrides inheritance, §4.3 timestamps)
template <class T>
Msg<T> make_msg(T value, Time stamp) {
    AnyMsg m;
    m.type = type_id<T>();
    m.stamp = stamp;
    m.data = std::make_shared<T>(std::move(value));  // created non-const: a sole owner may take ownership
    return Msg<T>::from_any(std::move(m));
}

}  // namespace fw
