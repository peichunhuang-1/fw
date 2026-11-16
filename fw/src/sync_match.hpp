// Matching of a block's sync ports (§4.3): pure decisions over the stamps queued per port, in order per port.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace fw::internal {

struct SyncStep {
    enum class Kind { wait, emit, skip } kind = Kind::wait;
    std::size_t port = 0;  // skip: the port whose oldest item cannot be in a better group
};

// One step of the approximate rule. Only moving the port with the oldest head can bring the heads closer, so its next
// item decides: a smaller span skips the oldest item, a larger one means the current heads are the best group. A port
// that ended has no next item. count(p) and stamp(p, i) read the queues; ended(p) tells that no more data comes.
template <class Count, class Stamp, class Ended>
SyncStep approximate_step(std::size_t ports, std::optional<std::int64_t> slop, const Count& count, const Stamp& stamp,
                          const Ended& ended) {
    bool complete = true, any = false;
    std::size_t oldest = 0;
    std::int64_t lo = 0, hi = 0;
    for (std::size_t p = 0; p < ports; ++p) {
        if (count(p) == 0) {
            complete = false;
            continue;
        }
        const std::int64_t t = stamp(p, 0);
        if (!any || t < lo) {
            lo = t;
            oldest = p;
        }
        if (!any || t > hi) hi = t;
        any = true;
    }
    if (!any) return {};
    // Later items of the other ports are only later: an oldest item beyond the slop can never be in a group
    if (slop && hi - lo > *slop) return {SyncStep::Kind::skip, oldest};
    if (!complete) return {};
    if (hi == lo) return {SyncStep::Kind::emit, 0};
    if (count(oldest) < 2) return ended(oldest) ? SyncStep{SyncStep::Kind::emit, 0} : SyncStep{};
    const std::int64_t next = stamp(oldest, 1);
    std::int64_t new_lo = next, new_hi = std::max(hi, next);
    for (std::size_t p = 0; p < ports; ++p)
        if (p != oldest) new_lo = std::min(new_lo, stamp(p, 0));
    if (new_hi - new_lo < hi - lo) return {SyncStep::Kind::skip, oldest};
    return {SyncStep::Kind::emit, 0};
}

// The position of the first stamp not below t in a port
template <class Count, class Stamp>
std::size_t stamp_position(std::size_t port, std::int64_t t, const Count& count, const Stamp& stamp) {
    std::size_t a = 0, b = count(port);
    while (a < b) {
        const std::size_t m = a + (b - a) / 2;
        if (stamp(port, m) < t) a = m + 1;
        else b = m;
    }
    return a;
}

// Whether every port holds an item with stamp t (the exact rule, for the stamp that just arrived)
template <class Count, class Stamp>
bool exact_complete(std::size_t ports, std::int64_t t, const Count& count, const Stamp& stamp) {
    for (std::size_t p = 0; p < ports; ++p) {
        const std::size_t i = stamp_position(p, t, count, stamp);
        if (i == count(p) || stamp(p, i) != t) return false;
    }
    return true;
}

}  // namespace fw::internal
