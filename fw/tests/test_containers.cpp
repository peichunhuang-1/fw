// The containers and the statistics of the hot paths, against what they stand in for
#include <deque>
#include <functional>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "../src/containers.hpp"
#include "../src/stats.hpp"
#include "check.hpp"

using fw::internal::Few;
using fw::internal::Fifo;
using fw::internal::Histogram;
using fw::internal::Task;

namespace {

// A value that counts how many hold it
std::shared_ptr<const int> value(int n) { return std::make_shared<const int>(n); }

bool same(const Fifo<std::shared_ptr<const int>>& a, const std::deque<std::shared_ptr<const int>>& b) {
    if (a.size() != b.size() || a.empty() != b.empty()) return false;
    for (std::size_t i = 0; i < b.size(); ++i)
        if (a[i] != b[i]) return false;
    std::size_t i = 0;
    for (const auto& v : a)
        if (v != b[i++]) return false;
    return i == b.size();
}

}  // namespace

TEST_CASE(a_fifo_does_what_a_deque_does) {
    std::mt19937 rnd(7);
    Fifo<std::shared_ptr<const int>> f;
    std::deque<std::shared_ptr<const int>> d;
    bool ok = true;
    for (int n = 0; n < 20000; ++n) {
        const auto what = rnd() % 100;
        if (what < 52) {
            auto v = value(n);
            f.push_back(v);
            d.push_back(v);
        } else if (what < 90) {
            if (d.empty()) continue;
            ok = ok && f.pop_front() == d.front();
            d.pop_front();
        } else if (what < 97) {
            if (d.empty()) continue;
            const auto i = rnd() % d.size();
            ok = ok && f.take(i) == d[i];
            d.erase(d.begin() + static_cast<std::ptrdiff_t>(i));
        } else if (what < 99) {
            const int k = static_cast<int>(rnd() % 3);
            auto gone = [k](const std::shared_ptr<const int>& v) { return *v % 3 == k; };
            const auto before = d.size();
            d.erase(std::remove_if(d.begin(), d.end(), gone), d.end());
            ok = ok && f.remove_if(gone) == before - d.size();
        } else {
            Fifo<std::shared_ptr<const int>> moved(std::move(f));
            ok = ok && f.empty();
            f = std::move(moved);
        }
        ok = ok && same(f, d);
    }
    CHECK(ok);
    CHECK(d.size() > 10);
    f.clear();
    CHECK(f.empty());
    bool only_ours = true;  // nothing that left it is still held in a place of its
    for (const auto& v : d) only_ours = only_ours && v.use_count() == 1;
    CHECK(only_ours);
}

TEST_CASE(few_keeps_what_is_beyond_its_own_places) {
    Few<std::shared_ptr<const int>, 3> few;
    std::vector<std::shared_ptr<const int>> all;
    for (int n = 0; n < 8; ++n) {
        all.push_back(value(n));
        few.push_back(all.back());
        CHECK(few.size() == all.size() && few.has(all.back()) && !few.has(value(n)));
    }
    bool ok = true;
    for (std::size_t i = 0; i < all.size(); ++i) ok = ok && few[i] == all[i] && all[i].use_count() == 2;
    CHECK(ok);
    few.clear();
    CHECK(few.empty());
    for (const auto& v : all) ok = ok && v.use_count() == 1;
    CHECK(ok);
}

TEST_CASE(a_task_runs_and_ends_what_it_holds_once) {
    int ran = 0;
    const auto held = std::make_shared<int>(1);
    struct Big {  // too large for the task's own room: on the heap
        std::shared_ptr<int> held;
        int* ran;
        char more[200] = {};
        void operator()() { *ran += 10; }
    };
    {
        Task none;
        CHECK(!none);
        Task small([&ran, held] { ++ran; });
        Task big(Big{held, &ran});
        CHECK(small && big && held.use_count() == 3);
        Task moved(std::move(small));
        CHECK(!small && moved && held.use_count() == 3);  // NOLINT(bugprone-use-after-move): moved from is empty
        moved();
        big();
        CHECK(ran == 11);
        moved = std::move(big);
        CHECK(held.use_count() == 2);
        moved();
        CHECK(ran == 21);
        Task only([p = std::make_unique<int>(5), &ran] { ran += *p; });  // move-only
        std::function<void()> f = [&ran] { ran += 100; };
        Task wrapped(f);
        only();
        wrapped();
        CHECK(ran == 126);
    }
    CHECK(held.use_count() == 1);
}

// The exact values are known here: count, mean and max are exact, the 95th percentile is within a bucket (12%)
TEST_CASE(a_histogram_tells_its_values) {
    Histogram shared, alone;
    CHECK(alone.snapshot().count == 0 && alone.snapshot().max == fw::Duration{0});
    std::mt19937_64 rnd(3);
    std::vector<std::int64_t> values;
    std::int64_t sum = 0;
    for (int k = 0; k < 20000; ++k) {
        const std::int64_t v = static_cast<std::int64_t>(rnd() >> (20 + rnd() % 40));  // from a few ns to hours
        values.push_back(v);
        sum += v;
        alone.record_alone(v);
    }
    std::vector<std::thread> threads;
    for (std::size_t t = 0; t < 4; ++t)
        threads.emplace_back([&, t] {
            for (std::size_t i = t; i < values.size(); i += 4) shared.record(values[i]);
        });
    for (auto& t : threads) t.join();
    std::sort(values.begin(), values.end());
    const double p95 = static_cast<double>(values[values.size() * 95 / 100 - 1]);
    for (const auto& s : {shared.snapshot(), alone.snapshot()}) {
        CHECK(s.count == values.size());
        CHECK(s.mean.count() == sum / static_cast<std::int64_t>(values.size()));
        CHECK(s.max.count() == values.back());
        CHECK(std::abs(static_cast<double>(s.p95.count()) - p95) <= 0.13 * p95);
    }
    alone.record_alone(-5);  // a clock that went back: no time at all
    CHECK(alone.snapshot().count == values.size() + 1);
}

int main() { return fwtest::run_all(); }
