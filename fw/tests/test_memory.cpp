// The memory of large messages: a process of fw's own uses it again instead of getting it anew for each of them.

#include <cstdlib>
#include <memory>
#include <thread>

#include <sys/resource.h>

#include "check.hpp"
#include "../src/memory.hpp"

using fw::internal::keep_freed_memory;

TEST_CASE(what_the_user_set_up_stays) {
    ::setenv("MALLOC_TRIM_THRESHOLD_", "1000000", 1);
    CHECK(!keep_freed_memory());
    ::unsetenv("MALLOC_TRIM_THRESHOLD_");
    ::setenv("GLIBC_TUNABLES", "glibc.cpu.x86_rep_movsb_threshold=4096:glibc.malloc.arena_max=2", 1);
    CHECK(!keep_freed_memory());
    ::unsetenv("GLIBC_TUNABLES");
}

#if defined(__GLIBC__) && !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)
TEST_CASE(the_next_large_message_gets_the_memory_of_the_last) {
    CHECK(keep_freed_memory());
    const auto faults = [] {
        rusage u{};
        getrusage(RUSAGE_THREAD, &u);
        return u.ru_minflt;
    };
    const auto message = [] {  // three blocks of 6 MB, all of their pages written, freed together
        std::unique_ptr<char[]> blocks[3];
        for (auto& b : blocks) {
            b.reset(new char[6 << 20]);
            for (int i = 0; i < 6 << 20; i += 4096) static_cast<volatile char*>(b.get())[i] = 1;
        }
    };
    long per_message = 0;
    std::thread([&] {  // the heap of a thread, as a box's messages have it
        for (int i = 0; i < 5; ++i) message();
        const long before = faults();
        for (int i = 0; i < 10; ++i) message();
        per_message = (faults() - before) / 10;
    })
        .join();
    std::printf("  %ld page faults a message\n", per_message);
    CHECK(per_message < 100);  // 4608 when each gets its memory anew
}
#endif

int main() { return fwtest::run_all(); }
