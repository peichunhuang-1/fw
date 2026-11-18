// The shared memory ring between boxes (§4.3 同機快速連線): order, a full ring, latest, larger slots, the doorbell,
// torn reads, two readers, another process, and the removal of segments a process left. Linux only.

#include <sys/mman.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "check.hpp"
#include "../src/ros/shm_ring.hpp"

using namespace std::chrono_literals;
namespace shm = fw::ros::shm;

namespace {

// Each test process its own box names: ctest runs tests in parallel
std::string box(const char* what) { return std::string("t") + std::to_string(getpid()) + "_" + what; }

// A message: its number k in the first 8 bytes, then size - 8 bytes of (k & 0xff)
std::vector<std::uint8_t> msg(std::uint64_t k, std::size_t size = 16) {
    std::vector<std::uint8_t> m(size, static_cast<std::uint8_t>(k & 0xff));
    std::memcpy(m.data(), &k, sizeof k);
    return m;
}
void write(shm::Writer& w, std::uint64_t k, std::size_t size = 16) {
    const auto m = msg(k, size);
    std::string why;
    CHECK(w.write(m.data(), m.size(), why));
}
// The next message's number, or -1 when there is none; whole means every byte agrees with it
struct Took {
    long long k = -1;
    std::size_t size = 0;
    bool whole = true;
};
Took take(shm::Reader& r) {
    std::vector<std::uint8_t> buf;
    Took t;
    if (!r.take([&](std::size_t n) {
            buf.resize(n);
            return buf.data();
        }))
        return t;
    std::uint64_t k = 0;
    std::memcpy(&k, buf.data(), sizeof k);
    t.k = static_cast<long long>(k);
    t.size = buf.size();
    for (std::size_t i = sizeof k; i < buf.size(); ++i)
        if (buf[i] != static_cast<std::uint8_t>(k & 0xff)) t.whole = false;
    return t;
}
bool shm_exists(const std::string& name) {
    const int fd = shm_open(name.c_str(), O_RDONLY, 0);
    if (fd < 0) return false;
    close(fd);
    return true;
}

}  // namespace

TEST_CASE(messages_come_in_order) {
    const auto b = box("order");
    shm::Doorbell bell(b);
    shm::Writer w(b, 8, {"rx#stream"});
    shm::Reader r(w.name(), "rx#stream", bell, false);
    for (int k = 0; k < 20; ++k) {
        write(w, static_cast<std::uint64_t>(k));
        const auto t = take(r);
        CHECK(t.k == k && t.whole);
    }
    CHECK(take(r).k == -1);
    CHECK(w.all_taken());
}

TEST_CASE(a_full_ring_keeps_the_newest) {
    const auto b = box("full");
    shm::Doorbell bell(b);
    shm::Writer w(b, 4, {"rx#stream"});
    shm::Reader r(w.name(), "rx#stream", bell, false);
    for (int k = 0; k < 10; ++k) write(w, static_cast<std::uint64_t>(k));
    CHECK(!w.all_taken());
    for (int k = 6; k < 10; ++k) CHECK(take(r).k == k);  // 0..5 overwritten: the envelope sequence shows the gap
    CHECK(take(r).k == -1);
    CHECK(w.all_taken());
}

TEST_CASE(a_reader_starts_now_or_at_the_last) {
    const auto b = box("start");
    shm::Doorbell bell(b);
    shm::Writer w(b, 8, {"rx#stream", "rx#latest"});
    for (int k = 0; k < 5; ++k) write(w, static_cast<std::uint64_t>(k));
    shm::Reader now(w.name(), "rx#stream", bell, false);  // volatile: nothing from before
    shm::Reader last(w.name(), "rx#latest", bell, true);  // latest: the last one written
    CHECK(take(now).k == -1);
    CHECK(take(last).k == 4);
    CHECK(take(last).k == -1);
    write(w, 5);
    CHECK(take(now).k == 5 && take(last).k == 5);
}

TEST_CASE(latest_of_an_empty_ring_waits_for_the_first) {
    const auto b = box("empty");
    shm::Doorbell bell(b);
    shm::Writer w(b, 1, {"rx#latest"});
    shm::Reader r(w.name(), "rx#latest", bell, true);
    CHECK(take(r).k == -1);
    write(w, 0);
    CHECK(take(r).k == 0);
}

TEST_CASE(a_large_message_moves_the_ring_to_larger_slots) {
    const auto b = box("grow");
    shm::Doorbell bell(b);
    shm::Writer w(b, 4, {"rx#stream"});
    shm::Reader r(w.name(), "rx#stream", bell, false);
    write(w, 0, 16);
    write(w, 1, 10000);  // over the first slots (256 bytes): the reader finishes the old segment, then moves
    write(w, 2, 40);
    for (int k = 0; k < 3; ++k) {
        const auto t = take(r);
        CHECK(t.k == k && t.whole);
    }
    CHECK(take(r).size == 0);
    // Moved twice while the reader is behind: what it can still take is whole and in order
    write(w, 3, 16);
    write(w, 4, 100000);
    write(w, 5, 1000000);
    write(w, 6, 16);
    long long last = 2;
    for (Took t; (t = take(r)).k >= 0;) {
        CHECK(t.k > last && t.whole);
        last = t.k;
    }
    CHECK(last == 6);
    // A reader that attaches afterwards opens the current segment
    shm::Writer w2(b, 2, {"rx#latest"});
    write(w2, 7, 500000);
    shm::Reader late(w2.name(), "rx#latest", bell, true);
    const auto t = take(late);
    CHECK(t.k == 7 && t.size == 500000 && t.whole);
}

TEST_CASE(two_readers_each_take_everything) {
    const auto b = box("two");
    shm::Doorbell bell(b);
    shm::Writer w(b, 16, {"a#stream", "b#stream"});
    shm::Reader ra(w.name(), "a#stream", bell, false);
    CHECK(w.attached("a#stream") && !w.attached("b#stream"));
    shm::Reader rb(w.name(), "b#stream", bell, false);
    CHECK(w.attached("b#stream"));
    for (int k = 0; k < 10; ++k) write(w, static_cast<std::uint64_t>(k));
    for (int k = 0; k < 10; ++k) CHECK(take(ra).k == k);
    CHECK(!w.all_taken());  // b has not
    for (int k = 0; k < 10; ++k) CHECK(take(rb).k == k);
    CHECK(w.all_taken());
}

TEST_CASE(a_detached_reader_does_not_hold_up_all_taken) {
    const auto b = box("detach");
    shm::Doorbell bell(b);
    shm::Writer w(b, 4, {"rx#stream"});
    {
        shm::Reader r(w.name(), "rx#stream", bell, false);
        write(w, 0);
        CHECK(!w.all_taken());
    }
    CHECK(!w.attached("rx#stream") && w.all_taken());
}

TEST_CASE(an_unknown_reader_is_refused) {
    const auto b = box("unknown");
    shm::Doorbell bell(b);
    shm::Writer w(b, 4, {"rx#stream"});
    bool threw = false;
    try {
        shm::Reader r(w.name(), "other#stream", bell, false);
    } catch (const std::runtime_error& e) {
        threw = std::string(e.what()).find("no reader 'other#stream'") != std::string::npos;
    }
    CHECK(threw);
    threw = false;
    try {
        shm::Reader r(w.name() + ".gone", "rx#stream", bell, false);
    } catch (const std::runtime_error&) {
        threw = true;
    }
    CHECK(threw);
}

// The doorbell loses no wakeup: a reader that sleeps between messages takes every one of them. The ring holds
// them all (a lapped reader would skip some by design, and wait for ever for them under load)
TEST_CASE(the_doorbell_wakes_a_sleeping_reader) {
    const auto b = box("bell");
    shm::Doorbell bell(b);
    constexpr int kCount = 20000;
    shm::Writer w(b, kCount, {"rx#stream"});
    shm::Reader r(w.name(), "rx#stream", bell, false);
    std::atomic<int> got{0};
    std::atomic<bool> in_order{true};
    std::thread reader([&] {
        long long last = -1;
        while (got < kCount) {
            const auto seen = bell.seen();
            bool any = false;
            for (Took t; (t = take(r)).k >= 0;) {
                if (t.k != last + 1) in_order = false;
                last = t.k;
                ++got;
                any = true;
            }
            if (!any) bell.sleep_unless_rung_since(seen);
        }
    });
    for (int k = 0; k < kCount; ++k) {
        write(w, static_cast<std::uint64_t>(k));
        if (k % 97 == 0) std::this_thread::sleep_for(50us);  // let the reader fall asleep now and then
    }
    for (int i = 0; i < 2000 && got < kCount; ++i) std::this_thread::sleep_for(10ms);
    if (got < kCount) bell.ring();  // a lost wakeup: let the test end, and fail
    const int seen_before_ring = got;
    reader.join();
    CHECK(seen_before_ring == kCount);
    CHECK(in_order);
}

// A writer that laps a slow reader: what the reader takes is whole (the sequence lock), and in order
TEST_CASE(a_slot_overwritten_while_read_is_not_taken) {
    const auto b = box("torn");
    shm::Doorbell bell(b);
    shm::Writer w(b, 2, {"rx#stream"});
    shm::Reader r(w.name(), "rx#stream", bell, false);
    std::atomic<bool> stop{false};
    std::thread writer([&] {
        for (std::uint64_t k = 0; !stop; ++k) write(w, k, 4096);
    });
    long long last = -1;
    int taken = 0;
    bool whole = true, in_order = true;
    for (auto end = std::chrono::steady_clock::now() + 300ms; std::chrono::steady_clock::now() < end;) {
        const auto t = take(r);
        if (t.k < 0) continue;
        whole = whole && t.whole && t.size == 4096;
        in_order = in_order && t.k > last;
        last = t.k;
        ++taken;
    }
    stop = true;
    writer.join();
    CHECK(whole && in_order);
    CHECK(taken > 0);
}

// Another process writes (the futex word is shared between processes)
TEST_CASE(a_writer_in_another_process) {
    const auto b = box("fork");
    shm::Doorbell bell(b);
    int pipefd[2];
    CHECK(pipe(pipefd) == 0);
    shm::Writer* w = new shm::Writer(b, 1024, {"rx#stream"});  // holds them all: none is skipped, however late
    const std::string name = w->name();
    const pid_t child = fork();
    if (child == 0) {
        char c;
        if (read(pipefd[0], &c, 1) != 1) _exit(2);  // the parent attached
        for (int k = 0; k < 1000; ++k) {
            const auto m = msg(static_cast<std::uint64_t>(k));
            std::string why;
            if (!w->write(m.data(), m.size(), why)) _exit(3);
            if (k % 50 == 0) usleep(200);
        }
        _exit(0);
    }
    shm::Reader r(name, "rx#stream", bell, false);
    CHECK(write(pipefd[1], "x", 1) == 1);
    // Once the child ended, one more ring: a reader asleep then would otherwise wait for ever (and the test hang)
    std::atomic<bool> ended{false};
    int status = 0;
    std::thread reaper([&] {
        waitpid(child, &status, 0);
        ended = true;
        bell.ring();
    });
    int got = 0;
    long long last = -1;
    bool in_order = true;
    for (;;) {
        const auto seen = bell.seen();
        const bool done = ended;
        bool any = false;
        for (Took t; (t = take(r)).k >= 0;) {
            in_order = in_order && t.k == last + 1;
            last = t.k;
            ++got;
            any = true;
        }
        if (got == 1000 || done) break;  // done: the child wrote all it will
        if (!any) bell.sleep_unless_rung_since(seen);
    }
    reaper.join();
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    CHECK(got == 1000 && in_order);
    delete w;
}

TEST_CASE(segments_of_a_process_that_is_gone_are_removed) {
    const auto b = box("stale");
    const pid_t child = fork();
    if (child == 0) _exit(0);
    waitpid(child, nullptr, 0);  // its pid is free now
    const std::string dead = shm::segment_prefix(b, child) + "1.ring";
    const int fd = shm_open(dead.c_str(), O_CREAT | O_RDWR, 0600);
    CHECK(fd >= 0);
    close(fd);
    shm::Doorbell mine(b);  // this process's own stays
    CHECK(shm_exists(dead) && shm_exists(mine.name()));
    shm::remove_stale_segments(b);
    CHECK(!shm_exists(dead) && shm_exists(mine.name()));
    // ... and what the outer process removes once its inner one ended
    const std::string ended = shm::segment_prefix(b, 4242) + "7.bell";
    const int fd2 = shm_open(ended.c_str(), O_CREAT | O_RDWR, 0600);
    CHECK(fd2 >= 0);
    close(fd2);
    shm::remove_segments_of(b, 4242);
    CHECK(!shm_exists(ended));
}

TEST_CASE(objects_remove_their_segments) {
    const auto b = box("own");
    std::string ring, bellname;
    {
        shm::Doorbell bell(b);
        shm::Writer w(b, 4, {"rx#stream"});
        ring = w.name();
        bellname = bell.name();
        CHECK(shm_exists(ring) && shm_exists(bellname));
    }
    CHECK(!shm_exists(ring) && !shm_exists(bellname));
}

int main() { return fwtest::run_all(); }
