#pragma once

// Statistics primitives. Updated with relaxed atomics, inside the scheduler's existing block lock where
// there is one, so reading statistics never takes a scheduler lock and cannot delay scheduling.
// add() and record() are for several threads at once; add_alone() and record_alone() for one thread at a time (a lock
// is held, or this thread runs the block), without the locked instructions, which are most of what counting costs. One
// counter is written in one of the two ways, never in both.

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>

#include "fw/container.hpp"

namespace fw::internal {

class Counter {
public:
    void add(std::uint64_t n = 1) { v_.fetch_add(n, std::memory_order_relaxed); }
    void add_alone(std::uint64_t n = 1) { v_.store(v_.load(std::memory_order_relaxed) + n, std::memory_order_relaxed); }
    std::uint64_t get() const { return v_.load(std::memory_order_relaxed); }

private:
    std::atomic<std::uint64_t> v_{0};
};

class MaxNs {
public:
    void update(std::int64_t x) {
        std::int64_t cur = v_.load(std::memory_order_relaxed);
        while (x > cur && !v_.compare_exchange_weak(cur, x, std::memory_order_relaxed)) {}
    }
    std::int64_t get() const { return v_.load(std::memory_order_relaxed); }

private:
    std::atomic<std::int64_t> v_{0};
};

// Log histogram of nanosecond values: 4 buckets per power of two, so percentiles are accurate to about 12%, however
// much data passes. The buckets are made in parts of 4 powers of two, each when the first value falls into it: a box
// has several histograms per block, most of them empty, and what one measures lies close together.
class Histogram {
public:
    Histogram() = default;
    Histogram(const Histogram&) = delete;
    Histogram& operator=(const Histogram&) = delete;
    ~Histogram() {
        const Parts* parts = parts_.load(std::memory_order_acquire);
        if (!parts) return;
        for (const auto& p : *parts) delete p.load(std::memory_order_acquire);
        delete parts;
    }

    void record(std::int64_t ns) {
        const auto v = static_cast<std::uint64_t>(ns < 0 ? 0 : ns);
        sum_.add(v);
        max_.update(static_cast<std::int64_t>(v));
        bucket(index(v)).add();
    }
    void record_alone(std::int64_t ns) {
        const auto v = static_cast<std::uint64_t>(ns < 0 ? 0 : ns);
        sum_.add_alone(v);
        max_.update(static_cast<std::int64_t>(v));
        bucket(index(v)).add_alone();
    }

    LatencyStats snapshot() const {
        LatencyStats s;
        std::array<std::uint64_t, kBuckets> n{};
        const Parts* parts = parts_.load(std::memory_order_acquire);
        for (std::size_t i = 0; parts && i < kBuckets; ++i)
            if (const Part* p = (*parts)[i / kPart].load(std::memory_order_acquire))
                s.count += n[i] = (*p)[i % kPart].get();
        if (s.count == 0) return s;
        s.mean = Duration(static_cast<std::int64_t>(sum_.get() / s.count));
        s.max = Duration(max_.get());
        s.p95 = s.max;
        const std::uint64_t rank = (s.count * 95 + 99) / 100;  // ceil(0.95 n)
        if (rank >= s.count) return s;  // fewer than 20 samples: the 95th percentile is the largest one
        std::uint64_t seen = 0;
        for (std::size_t i = 0; i < kBuckets; ++i) {
            seen += n[i];
            if (seen >= rank) {
                s.p95 = std::min(Duration(static_cast<std::int64_t>(midpoint(i))), s.max);
                break;
            }
        }
        return s;
    }

private:
    static constexpr std::size_t kBuckets = 4 + 61 * 4, kPart = 16;
    using Part = std::array<Counter, kPart>;
    using Parts = std::array<std::atomic<Part*>, (kBuckets + kPart - 1) / kPart>;

    static std::size_t index(std::uint64_t v) {
        if (v < 4) return static_cast<std::size_t>(v);
        const int k = 63 - __builtin_clzll(v);  // floor(log2 v) >= 2
        const auto sub = static_cast<std::size_t>((v >> (k - 2)) & 3);
        return 4 + static_cast<std::size_t>(k - 2) * 4 + sub;
    }
    static std::uint64_t midpoint(std::size_t i) {
        if (i < 4) return i;
        const std::size_t k = (i - 4) / 4 + 2, sub = (i - 4) % 4;
        const std::uint64_t lo = (4 + sub) << (k - 2), hi = (5 + sub) << (k - 2);
        return (lo + hi) / 2;
    }
    Counter& bucket(std::size_t i) { return made(made(parts_)[i / kPart])[i % kPart]; }
    template <class T>
    static T& made(std::atomic<T*>& at) {
        if (T* p = at.load(std::memory_order_acquire)) return *p;
        auto fresh = std::make_unique<T>();  // zeroed
        T* first = nullptr;
        if (at.compare_exchange_strong(first, fresh.get(), std::memory_order_acq_rel)) return *fresh.release();
        return *first;  // another thread made it meanwhile
    }

    Counter sum_;
    MaxNs max_;
    std::atomic<Parts*> parts_{nullptr};
};

}  // namespace fw::internal
