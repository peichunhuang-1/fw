#pragma once

// Behavior tree leaves (§4.13): the status a BT algorithm returns, and fw::InOut<T>, its read-modify-write port.
// Registration: FW_REGISTER_BT_ACTION / FW_REGISTER_BT_ACTION_CLASS / FW_REGISTER_BT_CONDITION(_CLASS) (register.hpp).

#include <cstdint>
#include <memory>
#include <stdexcept>
#include <utility>

namespace fw {

namespace detail {
struct InOutAccess;
}  // namespace detail

namespace bt {

// Same values as BT.CPP's NodeStatus. A leaf returns RUNNING, SUCCESS or FAILURE; IDLE and SKIPPED are set by the
// framework only (a leaf returning one, or a condition returning RUNNING, counts as FAILURE, §4.13).
enum class Status : std::uint8_t { IDLE = 0, RUNNING = 1, SUCCESS = 2, FAILURE = 3, SKIPPED = 4 };

inline const char* to_string(Status s) {
    switch (s) {
        case Status::IDLE: return "IDLE";
        case Status::RUNNING: return "RUNNING";
        case Status::SUCCESS: return "SUCCESS";
        case Status::FAILURE: return "FAILURE";
        case Status::SKIPPED: return "SKIPPED";
    }
    return "?";
}

}  // namespace bt

// A read-modify-write port of a BT algorithm (INPUTS((name, T, inout)), §4.13), bound to one blackboard key. The
// handler is called whether the key has a value or not. On return: has_value() writes the value back to the key (its
// write count goes up by one, even when unchanged); after reset() the key is cleared. When the handler throws,
// nothing is written back. The value is modified in place when the key is its only holder, otherwise the handler gets
// a copy (it is still held elsewhere: sent, tapped). In place, a handler that throws half-way leaves its changes in
// the key's value; one that must leave the key unchanged on failure works on a local copy and assigns *io last.
template <class T>
class InOut {
public:
    bool has_value() const { return p_ != nullptr; }
    explicit operator bool() const { return has_value(); }
    T& operator*() { return *checked(); }
    const T& operator*() const { return *checked(); }
    T* operator->() { return checked(); }
    const T* operator->() const { return checked(); }
    template <class... A>
    T& emplace(A&&... a) {
        p_ = std::make_shared<T>(std::forward<A>(a)...);
        return *p_;
    }
    void reset() { p_.reset(); }

private:
    friend struct detail::InOutAccess;
    T* checked() const {
        if (!p_) throw std::logic_error("fw: fw::InOut has no value; check has_value() or emplace() first");
        return p_.get();
    }
    std::shared_ptr<T> p_;
    bool had_ = false;  // the key had a value when the handler was called
};

}  // namespace fw
