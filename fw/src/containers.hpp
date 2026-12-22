#pragma once
// Containers for the hot paths: what a running box needs over and over allocates nothing once it has warmed up, and
// what it does not use takes no memory (an empty std::deque takes 576 bytes, and every input has queues).

#include <array>
#include <cstddef>
#include <iterator>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>
#include <vector>

namespace fw::internal {

// A queue in one piece of memory, which doubles when it is full. A T that was moved from must hold nothing: what leaves
// the queue is moved out of its place, and the place stays.
template <class T>
class Fifo {
    template <class Queue, class Value>
    struct Position {
        using iterator_category = std::forward_iterator_tag;
        using value_type = T;
        using difference_type = std::ptrdiff_t;
        using pointer = Value*;
        using reference = Value&;
        Queue* q;
        std::size_t i;
        Value& operator*() const { return (*q)[i]; }
        Value* operator->() const { return &(*q)[i]; }
        Position& operator++() {
            ++i;
            return *this;
        }
        bool operator==(const Position& o) const { return i == o.i; }
        bool operator!=(const Position& o) const { return i != o.i; }
    };

public:
    Fifo() = default;
    Fifo(Fifo&& o) noexcept { swap(o); }
    Fifo& operator=(Fifo&& o) noexcept {
        Fifo taken(std::move(o));
        swap(taken);
        return *this;
    }
    void swap(Fifo& o) noexcept {
        std::swap(places_, o.places_);
        std::swap(room_, o.room_);
        std::swap(first_, o.first_);
        std::swap(size_, o.size_);
    }

    bool empty() const { return size_ == 0; }
    std::size_t size() const { return size_; }
    T& operator[](std::size_t i) { return places_[(first_ + i) & (room_ - 1)]; }
    const T& operator[](std::size_t i) const { return places_[(first_ + i) & (room_ - 1)]; }
    T& front() { return (*this)[0]; }
    const T& front() const { return (*this)[0]; }
    auto begin() { return Position<Fifo, T>{this, 0}; }
    auto end() { return Position<Fifo, T>{this, size_}; }
    auto begin() const { return Position<const Fifo, const T>{this, 0}; }
    auto end() const { return Position<const Fifo, const T>{this, size_}; }

    void push_back(T v) {
        if (size_ == room_) grow();
        ++size_;
        (*this)[size_ - 1] = std::move(v);
    }
    T pop_front() {
        T v = std::move(front());
        first_ = (first_ + 1) & (room_ - 1);
        --size_;
        return v;
    }
    T take(std::size_t i) {  // out of the middle; those behind it move up
        T v = std::move((*this)[i]);
        for (; i + 1 < size_; ++i) (*this)[i] = std::move((*this)[i + 1]);
        --size_;
        return v;
    }
    template <class Gone>
    std::size_t remove_if(Gone gone) {  // how many went
        std::size_t kept = 0;
        for (std::size_t i = 0; i < size_; ++i) {
            T v = std::move((*this)[i]);
            if (!gone(std::as_const(v))) (*this)[kept++] = std::move(v);
        }
        const std::size_t went = size_ - kept;
        size_ = kept;
        return went;
    }
    void clear() {
        while (!empty()) pop_front();
    }

private:
    void grow() {
        const std::size_t room = room_ ? room_ * 2 : 2;
        std::unique_ptr<T[]> places(new T[room]());
        for (std::size_t i = 0; i < size_; ++i) places[i] = std::move((*this)[i]);
        places_ = std::move(places);
        room_ = room;
        first_ = 0;
    }

    std::unique_ptr<T[]> places_;
    std::size_t room_ = 0;  // a power of two, or 0
    std::size_t first_ = 0, size_ = 0;
};

// A list with room of its own for N, on the heap only beyond that
template <class T, std::size_t N>
class Few {
public:
    std::size_t size() const { return size_; }
    bool empty() const { return size_ == 0; }
    T& operator[](std::size_t i) { return i < N ? own_[i] : more_[i - N]; }
    const T& operator[](std::size_t i) const { return i < N ? own_[i] : more_[i - N]; }
    void push_back(T v) {
        if (size_ < N) own_[size_] = std::move(v);
        else more_.push_back(std::move(v));
        ++size_;
    }
    void clear() {
        for (std::size_t i = 0; i < size_ && i < N; ++i) own_[i] = T{};
        more_.clear();
        size_ = 0;
    }
    bool has(const T& v) const {
        for (std::size_t i = 0; i < size_; ++i)
            if ((*this)[i] == v) return true;
        return false;
    }

private:
    std::array<T, N> own_{};
    std::vector<T> more_;
    std::size_t size_ = 0;
};

// What a thread is given to do: a callable without arguments, moved around in place when it is small (a few pointers),
// on the heap when it is not
class Task {
public:
    Task() = default;
    template <class F, class = std::enable_if_t<!std::is_same_v<std::decay_t<F>, Task>>>
    Task(F&& f) {  // NOLINT(google-explicit-constructor): post([...] { ... })
        using Fn = std::decay_t<F>;
        if constexpr (sizeof(Fn) <= kRoom && alignof(Fn) <= alignof(void*) && std::is_nothrow_move_constructible_v<Fn>)
            place<Fn>(std::forward<F>(f));
        else place<OnHeap<Fn>>(OnHeap<Fn>{std::make_unique<Fn>(std::forward<F>(f))});
    }
    Task(Task&& o) noexcept { take(o); }
    Task& operator=(Task&& o) noexcept {
        if (this != &o) {
            drop();
            take(o);
        }
        return *this;
    }
    ~Task() { drop(); }
    explicit operator bool() const { return kind_ != nullptr; }
    void operator()() { kind_->run(room_); }

private:
    static constexpr std::size_t kRoom = 5 * sizeof(void*);
    struct Kind {
        void (*run)(void* f);
        void (*move)(void* from, void* to);  // `from` is destroyed
        void (*destroy)(void* f);
    };
    template <class Fn>
    struct OnHeap {
        std::unique_ptr<Fn> f;
        void operator()() { (*f)(); }
    };
    template <class Fn>
    static constexpr Kind kKind{[](void* f) { (*static_cast<Fn*>(f))(); },
                                [](void* from, void* to) {
                                    new (to) Fn(std::move(*static_cast<Fn*>(from)));
                                    static_cast<Fn*>(from)->~Fn();
                                },
                                [](void* f) { static_cast<Fn*>(f)->~Fn(); }};
    template <class Fn, class F>
    void place(F&& f) {
        new (room_) Fn(std::forward<F>(f));
        kind_ = &kKind<Fn>;
    }
    void take(Task& o) {
        if (o.kind_) o.kind_->move(o.room_, room_);
        kind_ = std::exchange(o.kind_, nullptr);
    }
    void drop() {
        if (kind_) std::exchange(kind_, nullptr)->destroy(room_);
    }

    alignas(void*) unsigned char room_[kRoom];
    const Kind* kind_ = nullptr;
};

}  // namespace fw::internal
