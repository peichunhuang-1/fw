#pragma once

#include <optional>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace fw {

// fw::Optional<T>& (output): no message is produced when left empty (§4.1)
// fw::Optional<Msg<T>> (latest input / forwarding output)
template <class T>
class Optional : public std::optional<T> {
public:
    using std::optional<T>::optional;

    Optional& operator=(std::nullopt_t) {
        this->reset();
        return *this;
    }
    // out = value; (inheriting std::optional's operator= is ambiguous with the implicit
    // converting constructor, so it is defined explicitly)
    template <class U, class = std::enable_if_t<!std::is_base_of_v<std::optional<T>, std::decay_t<U>> &&
                                                 !std::is_same_v<std::decay_t<U>, std::nullopt_t> &&
                                                 std::is_constructible_v<T, U&&>>>
    Optional& operator=(U&& v) {
        this->emplace(std::forward<U>(v));
        return *this;
    }
};

// fw::Optional<const T&> (latest input, empty when no value yet, §4.3).
// std::optional does not support references, so this is a separate implementation.
template <class T>
class Optional<const T&> {
public:
    Optional() = default;
    Optional(std::nullopt_t) {}
    explicit Optional(const T* p) : p_(p) {}

    bool has_value() const { return p_ != nullptr; }
    explicit operator bool() const { return has_value(); }
    const T& operator*() const { return *p_; }
    const T* operator->() const { return p_; }
    const T& value() const {
        if (!p_) throw std::bad_optional_access();
        return *p_;
    }

private:
    const T* p_ = nullptr;
};

}  // namespace fw
