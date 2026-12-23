// The shared memory ring between boxes: order, a full ring, latest, larger buffers, messages held by their readers, the
// memory it takes, the doorbell, two readers, another process, and the removal of segments a process left. Linux only.
//   test_shm_ring --crash <ring> <key> <n>: takes n messages and ends while it holds them (one of the cases)
//   test_shm_ring --full: only the case that fills /dev/shm, which no other test may use meanwhile

#include <dirent.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <deque>
#include <random>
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
// A message's number, or -1 when there is none; whole means every byte agrees with it
struct Took {
    long long k = -1;
    std::size_t size = 0;
    bool whole = true;
};
Took look(const shm::Message& m) {
    Took t;
    if (!m.data) return t;
    std::uint64_t k = 0;
    std::memcpy(&k, m.data, sizeof k);
    t.k = static_cast<long long>(k);
    t.size = m.size;
    for (std::size_t i = sizeof k; i < m.size; ++i)
        if (m.data[i] != static_cast<std::uint8_t>(k & 0xff)) t.whole = false;
    return t;
}
Took take(shm::Reader& r) { return look(r.take()); }

// What the buffers of a box's rings take of /dev/shm
std::size_t memory_of(const std::string& box) {
    const std::string prefix = shm::segment_prefix(box, getpid()).substr(1);
    std::size_t bytes = 0;
    DIR* d = opendir("/dev/shm");
    while (const dirent* e = readdir(d)) {
        const std::string name = e->d_name;
        if (name.rfind(prefix, 0) != 0 || name.find(".data") == std::string::npos) continue;
        struct stat st{};
        if (stat(("/dev/shm/" + name).c_str(), &st) == 0) bytes += static_cast<std::size_t>(st.st_blocks) * 512;
    }
    closedir(d);
    return bytes;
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

TEST_CASE(the_last_message_stays_while_the_next_is_written) {
    const auto b = box("last");
    shm::Doorbell bell(b);
    shm::Writer w(b, 1, {"rx#latest"});
    for (std::uint64_t k = 0; k < 3; ++k) write(w, k);
    std::string why;
    std::uint8_t* to = w.reserve(16, why);
    shm::Reader r(w.name(), "rx#latest", bell, true);
    CHECK(take(r).k == 2);
    CHECK(take(r).k == -1);
    to = w.reserve(16, why);  // the first one was given up: a message's own conversion failed
    std::memcpy(to, msg(3).data(), 16);
    w.commit();
    CHECK(take(r).k == 3 && take(r).k == -1);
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

TEST_CASE(a_large_message_moves_the_ring_to_larger_buffers) {
    const auto b = box("grow");
    shm::Doorbell bell(b);
    shm::Writer w(b, 4, {"rx#stream"});
    shm::Reader r(w.name(), "rx#stream", bell, false);
    write(w, 0, 16);
    write(w, 1, 10000);  // too large for the first buffers: the reader finishes the old segment, then moves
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
    } catch (const std::runtime_error&) { threw = true; }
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

TEST_CASE(a_message_that_is_held_is_not_written_over) {
    const auto b = box("held");
    shm::Doorbell bell(b);
    shm::Writer w(b, 4, {"rx#stream"});
    auto r = std::make_unique<shm::Reader>(w.name(), "rx#stream", bell, false);
    write(w, 0, 3000);
    shm::Message first = r->take();
    for (std::uint64_t k = 1; k < 100; ++k) write(w, k, 3000);
    CHECK(look(first).k == 0 && look(first).whole);
    CHECK(take(*r).k == 96);  // the four newest are there all the same
    // Nor when the ring moved on, the reader detached and the writer is gone
    write(w, 100, 50000);
    shm::Message moved = r->take();
    CHECK(look(moved).k == 97);
    r.reset();
    for (std::uint64_t k = 101; k < 200; ++k) write(w, k, 50000);
    CHECK(look(first).k == 0 && look(first).whole && look(moved).k == 97 && look(moved).whole);
}

TEST_CASE(who_holds_more_than_its_queue_gets_copies) {
    const auto b = box("many");
    shm::Doorbell bell(b);
    shm::Writer w(b, 2, {"rx#stream", "ry#stream"});
    shm::Reader rx(w.name(), "rx#stream", bell, false), ry(w.name(), "ry#stream", bell, false);
    std::vector<shm::Message> held;
    for (std::uint64_t k = 0; k < 50; ++k) {  // the writer never runs out of buffers
        write(w, k);
        held.push_back(rx.take());
        held.push_back(ry.take());
    }
    for (std::size_t i = 0; i < held.size(); ++i)
        CHECK(look(held[i]).k == static_cast<long long>(i / 2) && look(held[i]).whole);
}

TEST_CASE(readers_that_keep_up_cost_two_or_three_buffers) {
    const auto b = box("memory");
    constexpr std::size_t kMessage = 1 << 20, kOther = 64 << 10;
    shm::Doorbell bell(b);
    shm::Writer w(b, 8, {"rx#stream"});
    CHECK(memory_of(b) <= kOther);  // nothing written, nothing taken
    shm::Reader r(w.name(), "rx#stream", bell, false);
    shm::Message last;  // the box still reads the message before this one
    for (std::uint64_t k = 0; k < 50; ++k) {
        write(w, k, kMessage);
        last = r.take();
        CHECK(look(last).k == static_cast<long long>(k));
    }
    CHECK(memory_of(b) <= 3 * kMessage + kOther);
    for (std::uint64_t k = 50; k < 100; ++k) write(w, k, kMessage);  // a reader that lags costs its queue length
    CHECK(memory_of(b) >= 8 * kMessage && memory_of(b) <= 10 * kMessage + kOther);
}

TEST_CASE(what_a_crashed_reader_held_is_free_again) {
    const auto b = box("crash");
    constexpr std::size_t kMessage = 1 << 20, kOther = 64 << 10;
    shm::Doorbell bell(b);
    shm::Writer w(b, 4, {"rx#latest", "ry#stream"});
    shm::Reader other(w.name(), "ry#stream", bell, false);  // of a box that lives, and holds one as well
    write(w, 0, kMessage);
    const shm::Message kept = other.take();
    const std::string ring = w.name();
    const pid_t child = fork();
    if (child == 0) {
        execl("/proc/self/exe", "test_shm_ring", "--crash", ring.c_str(), "rx#latest", "3", nullptr);
        _exit(9);
    }
    for (int i = 0; i < 1000 && !w.attached("rx#latest"); ++i) std::this_thread::sleep_for(10ms);
    for (std::uint64_t k = 1; k < 3; ++k) {
        write(w, k, kMessage);
        CHECK(take(other).k == static_cast<long long>(k));
    }
    int status = 0;
    waitpid(child, &status, 0);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    write(w, 3, kMessage);  // the box is started again, by now with four buffers in use
    CHECK(take(other).k == 3);
    shm::Reader r(ring, "rx#latest", bell, true);
    for (std::uint64_t k = 4; k < 50; ++k) {
        write(w, k, kMessage);
        CHECK(take(other).k == static_cast<long long>(k));
        while (take(r).k >= 0) {}
    }
    CHECK(memory_of(b) <= 4 * kMessage + kOther);
    CHECK(look(kept).k == 0 && look(kept).whole);
}

// A writer that laps slow readers which hold what they took for a while: what they hold stays whole, and in order
TEST_CASE(a_writer_laps_readers_that_hold_messages) {
    const auto b = box("laps");
    shm::Doorbell bell(b);
    shm::Writer w(b, 3, {"rx#stream", "ry#stream"});
    std::atomic<bool> stop{false}, whole{true}, in_order{true};
    std::atomic<int> taken{0};
    auto reader = [&](const char* key, unsigned seed) {
        shm::Reader r(w.name(), key, bell, false);
        std::mt19937 rng(seed);
        std::deque<std::pair<shm::Message, long long>> held;
        long long last = -1;
        while (!stop) {
            shm::Message m = r.take();
            if (m.data) {
                const long long k = look(m).k;
                in_order = in_order && k > last;
                last = k;
                ++taken;
                held.emplace_back(std::move(m), k);
            }
            if (!held.empty() && (held.size() > rng() % 8 || !m.data)) {
                const Took t = look(held.front().first);  // read once more, some messages later
                whole = whole && t.whole && t.k == held.front().second;
                held.pop_front();
            }
        }
    };
    std::thread rx(reader, "rx#stream", 1), ry(reader, "ry#stream", 2);
    std::mt19937 rng(3);
    std::uint64_t k = 0;
    for (auto end = std::chrono::steady_clock::now() + 500ms; std::chrono::steady_clock::now() < end; ++k)
        write(w, k, 100 + rng() % (k < 1000 ? 4000 : 9000));  // the ring moves once on the way
    stop = true;
    rx.join();
    ry.join();
    CHECK(whole && in_order);
    CHECK(taken > 100);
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

// /dev/shm is full: a message takes the place of the oldest one a reader had yet to take, and one that has no place at
// all is refused with the reason
static void a_full_dev_shm() {
    struct statvfs fs{};
    CHECK(statvfs("/dev/shm", &fs) == 0);
    const std::size_t room = static_cast<std::size_t>(fs.f_bavail) * fs.f_frsize;
    if (room > (std::size_t{4} << 30)) {
        std::printf("  skipped: /dev/shm has %zu MB, too many to fill\n", room >> 20);
        return;
    }
    const std::size_t third = room / 3 / 4096 * 4096 - (64 << 10);  // three fit, a fourth does not
    const auto b = box("nospace");
    shm::Doorbell bell(b);
    shm::Writer w(b, 8, {"rx#stream"});
    shm::Reader r(w.name(), "rx#stream", bell, false);
    std::string why;
    for (std::uint64_t k = 0; k < 6; ++k) {
        why.clear();
        std::uint8_t* const to = w.reserve(third, why);
        CHECK(to && why.empty() == (k < 3));
        if (!to) return;
        std::memcpy(to, &k, sizeof k);
        w.commit();
    }
    CHECK(why.find("no room for") != std::string::npos && why.find("No space left") != std::string::npos);
    for (long long k = 3; k < 6; ++k) {
        const shm::Message m = r.take();
        std::uint64_t got = 0;
        if (m.data) std::memcpy(&got, m.data, sizeof got);
        CHECK(m.data && static_cast<long long>(got) == k);
    }
    why.clear();
    CHECK(!w.reserve(room * 2, why) && why.find("No space left") != std::string::npos);
    write(w, 6);  // a smaller one still goes
    CHECK(take(r).k == 6);
}

// The process of what_a_crashed_reader_held_is_free_again
static int crash(const char* ring, const char* key, int n) {
    shm::Doorbell bell(box("crashing"));
    const std::string name = bell.name();
    shm::Reader r(ring, key, bell, true);
    std::vector<shm::Message> held;
    while (static_cast<int>(held.size()) < n) {
        const auto seen = bell.seen();
        shm::Message m = r.take();
        if (m.data) held.push_back(std::move(m));
        else bell.sleep_unless_rung_since(seen);
    }
    shm_unlink(name.c_str());
    _exit(0);  // no destructor runs
}

int main(int argc, char** argv) {
    if (argc == 5 && std::string(argv[1]) == "--crash") return crash(argv[2], argv[3], std::atoi(argv[4]));
    if (argc == 2 && std::string(argv[1]) == "--full") {
        a_full_dev_shm();
        return fwtest::failures() ? 1 : 0;
    }
    return fwtest::run_all();
}
