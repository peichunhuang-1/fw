#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace fw::internal {

// Bounded multi-producer, single-consumer ring for the tap queue (§4.10). Senders claim a slot with a CAS and
// never wait: a full ring refuses the item. Each slot's sequence number says whether it is free for position pos
// (2 pos) or written (2 pos + 1), after D. Vyukov's bounded queue; doubling keeps the two states apart even with
// one slot. A sender preempted between claiming and writing its slot holds up only the consumer, which waits for
// it (the recording is delayed, never a worker).
template <class T>
class TapRing {
public:
    // Only while no sender or consumer runs
    void reset(std::size_t capacity) {
        cap_ = std::max<std::size_t>(capacity, 1);
        slots_ = std::make_unique<Slot[]>(cap_);
        for (std::size_t i = 0; i < cap_; ++i) slots_[i].seq.store(2 * i, std::memory_order_relaxed);
        tail_.store(0, std::memory_order_relaxed);
        head_ = 0;
    }
    bool push(T&& v) {
        std::uint64_t pos = tail_.load(std::memory_order_relaxed);
        for (;;) {
            Slot& s = slots_[pos % cap_];
            const std::uint64_t seq = s.seq.load(std::memory_order_acquire);
            if (seq == 2 * pos) {
                if (tail_.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed)) {
                    s.value = std::move(v);
                    s.seq.store(2 * pos + 1, std::memory_order_release);
                    return true;
                }
            } else if (seq < 2 * pos) {
                return false;  // the slot still holds an item a lap behind: full
            } else {
                pos = tail_.load(std::memory_order_relaxed);
            }
        }
    }
    // Consumer only; pos is the item's position (in sending order)
    bool pop(T& out, std::uint64_t& pos) {
        Slot& s = slots_[head_ % cap_];
        if (s.seq.load(std::memory_order_acquire) != 2 * head_ + 1) return false;
        out = std::move(s.value);
        s.value = T{};
        pos = head_;
        s.seq.store(2 * (head_ + cap_), std::memory_order_release);
        ++head_;
        return true;
    }
    // Consumer only: the next item is written
    bool ready() const { return slots_ && slots_[head_ % cap_].seq.load(std::memory_order_acquire) == 2 * head_ + 1; }
    // Position of the next item to be sent
    std::uint64_t tail() const { return tail_.load(std::memory_order_acquire); }

private:
    struct Slot {
        std::atomic<std::uint64_t> seq{0};
        T value{};
    };
    std::unique_ptr<Slot[]> slots_;
    std::size_t cap_ = 1;
    std::atomic<std::uint64_t> tail_{0};
    std::uint64_t head_ = 0;
};

}  // namespace fw::internal
