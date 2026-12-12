#pragma once

// Statistics primitives (§5). Updated with relaxed atomics, inside the scheduler's existing block lock where
// there is one, so reading statistics never takes a scheduler lock and cannot delay scheduling (§4.11).

#include <array>
#include <atomic>
#include <cstdint>

#include "fw/container.hpp"

namespace fw::internal {

class Counter {
public:
    void add(std::uint64_t n = 1) { v_.fetch_add(n, std::memory_order_relaxed); }
    std::uint64_t get() const { return v_.load(std::memory_order_relaxed); }

private:
    std::atomic<std::uint64_t> v_{0};
};

class MaxNs {
public:
    void update(std::int64_t x) {
        std::int64_t cur = v_.load(std::memory_order_relaxed);
        while (x > cur && !v_.compare_exchange_weak(cur, x, std::memory_order_relaxed)) {
        }
    }
    std::int64_t get() const { return v_.load(std::memory_order_relaxed); }

private:
    std::atomic<std::int64_t> v_{0};
};

// Fixed-size log histogram of nanosecond values: 4 sub-buckets per power of two, so percentiles are
// accurate to about 12% and memory stays constant however much data passes.
class Histogram {
public:
    void record(std::int64_t ns) {
        if (ns < 0) ns = 0;
        const auto v = static_cast<std::uint64_t>(ns);
        count_.add();
        sum_.add(v);
        max_.update(ns);
        buckets_[index(v)].fetch_add(1, std::memory_order_relaxed);
    }

    LatencyStats snapshot() const {
        LatencyStats s;
        s.count = count_.get();
        if (s.count == 0) return s;
        s.mean = Duration(static_cast<std::int64_t>(sum_.get() / s.count));
        s.max = Duration(max_.get());
        const std::uint64_t rank = (s.count * 95 + 99) / 100;  // ceil(0.95 n)
        if (rank >= s.count) {  // fewer than 20 samples: the 95th percentile is the largest one
            s.p95 = s.max;
            return s;
        }
        std::uint64_t seen = 0;
        for (std::size_t i = 0; i < kBuckets; ++i) {
            seen += buckets_[i].load(std::memory_order_relaxed);
            if (seen >= rank) {
                s.p95 = std::min(Duration(static_cast<std::int64_t>(midpoint(i))), s.max);
                return s;
            }
        }
        // The buckets are behind the count (a record() under way counts before it fills its bucket): not 0
        s.p95 = s.max;
        return s;
    }

private:
    static constexpr std::size_t kBuckets = 4 + 61 * 4;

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

    Counter count_;
    Counter sum_;
    MaxNs max_;
    std::array<std::atomic<std::uint64_t>, kBuckets> buckets_{};
};

}  // namespace fw::internal
