#pragma once

// Counts the heap allocations (operator new) of a whole program: fw::bench::allocations(). It replaces the global
// operator new and delete, so one source file of a program includes it.

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <new>

namespace fw::bench {

// A counter for each thread (above 64 they share), or the threads would wait for each other to count
struct alignas(64) AllocationCount {
    std::atomic<std::uint64_t> n{0};
};
inline AllocationCount allocation_counts[64];
inline std::atomic<unsigned> allocating_threads{0};
inline thread_local AllocationCount* allocation_count = nullptr;

inline std::uint64_t allocations() {
    std::uint64_t all = 0;
    for (const auto& c : allocation_counts) all += c.n.load(std::memory_order_relaxed);
    return all;
}

}  // namespace fw::bench

// Not inlined: GCC 11 takes a new or a delete that it can see into for one half of a mismatched pair
__attribute__((noinline)) void* operator new(std::size_t n) {
    using namespace fw::bench;
    if (!allocation_count) allocation_count = &allocation_counts[allocating_threads.fetch_add(1) % 64];
    allocation_count->n.fetch_add(1, std::memory_order_relaxed);
    if (void* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
__attribute__((noinline)) void operator delete(void* p) noexcept { std::free(p); }
__attribute__((noinline)) void operator delete(void* p, std::size_t) noexcept { std::free(p); }
