#include "shm_ring.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <linux/futex.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#include <stdexcept>

namespace fw::ros::shm {
namespace {

constexpr std::uint32_t kMagic = 0x31527766;  // "fwR1"
constexpr std::size_t kNameBytes = 128;
constexpr std::size_t kKeyBytes = 64;
constexpr std::uint64_t kCurrent = std::numeric_limits<std::uint64_t>::max();  // Data::end of the current segment
constexpr std::size_t kFirstSlot = 256;
static_assert(std::atomic<std::uint64_t>::is_always_lock_free && std::atomic<std::uint32_t>::is_always_lock_free,
              "the ring's atomics live in shared memory");

long futex(std::atomic<std::uint32_t>* word, int op, std::uint32_t value) {
    // Shared (no FUTEX_PRIVATE_FLAG): the word is in memory other processes map
    return syscall(SYS_futex, reinterpret_cast<std::uint32_t*>(word), op, value, nullptr, nullptr, 0);
}

std::string error_text(const std::string& what, int err) { return what + ": " + std::strerror(err); }

// Creates a segment of bytes (zeroed) and maps it; the pages are reserved now, so a full /dev/shm is an error here
// and not a SIGBUS on a later write
void* create_segment(const std::string& name, std::size_t bytes) {
    const int fd = shm_open(name.c_str(), O_CREAT | O_EXCL | O_RDWR, 0600);
    if (fd < 0) throw std::runtime_error(error_text("cannot create shared memory " + name, errno));
    if (const int e = posix_fallocate(fd, 0, static_cast<off_t>(bytes)); e != 0) {
        close(fd);
        shm_unlink(name.c_str());
        throw std::runtime_error(error_text("no room for " + std::to_string(bytes) + " bytes of shared memory " + name +
                                                " (/dev/shm; in a container, --shm-size)",
                                            e));
    }
    void* p = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    const int e = errno;
    close(fd);
    if (p == MAP_FAILED) {
        shm_unlink(name.c_str());
        throw std::runtime_error(error_text("cannot map shared memory " + name, e));
    }
    return p;
}

// Maps an existing segment whole; nullptr (and why) when it is not there
void* open_segment(const std::string& name, std::size_t& bytes, std::string& why) {
    const int fd = shm_open(name.c_str(), O_RDWR, 0);
    if (fd < 0) {
        why = error_text("cannot open shared memory " + name, errno);
        return nullptr;
    }
    struct stat st{};
    if (fstat(fd, &st) != 0 || st.st_size <= 0) {
        why = "shared memory " + name + " is empty";
        close(fd);
        return nullptr;
    }
    bytes = static_cast<std::size_t>(st.st_size);
    void* p = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    const int e = errno;
    close(fd);
    if (p == MAP_FAILED) {
        why = error_text("cannot map shared memory " + name, e);
        return nullptr;
    }
    return p;
}

void put_name(char* dst, std::size_t cap, const std::string& s) {
    std::memset(dst, 0, cap);
    std::memcpy(dst, s.data(), std::min(s.size(), cap - 1));
}

std::string domain() {
    const char* d = std::getenv("ROS_DOMAIN_ID");
    std::string out;
    for (const char* p = d ? d : ""; *p; ++p)
        if (*p >= '0' && *p <= '9') out += *p;
    return out.empty() ? "0" : out;
}

std::string box_prefix(const std::string& box) {
    return "/fw." + std::to_string(getuid()) + ".d" + domain() + "." + box + ".";
}

// Every segment name in /dev/shm (with the leading /) that starts with prefix
std::vector<std::string> names_with(const std::string& prefix) {
    std::vector<std::string> out;
    DIR* d = opendir("/dev/shm");
    if (!d) return out;
    while (const dirent* e = readdir(d)) {
        const std::string n = std::string("/") + e->d_name;
        if (n.compare(0, prefix.size(), prefix) == 0) out.push_back(n);
    }
    closedir(d);
    return out;
}

}  // namespace

// ---- layout (both sides are the same build: fw_container checks the graph's sha256, the boxes run one fw) ----

struct Doorbell::State {
    std::atomic<std::uint32_t> word;     // bumped by every message to the box
    std::atomic<std::uint32_t> waiting;  // the box's receiving thread sleeps, or is about to
};

namespace {
struct ReaderSlot {
    std::atomic<std::uint32_t> attached;
    std::uint32_t pad;
    std::atomic<std::uint64_t> cursor;    // the next message it takes
    std::atomic<std::uint64_t> bell_gen;  // odd while bell is written
    char key[kKeyBytes];
    char bell[kNameBytes];
};
struct SlotHeader {
    std::atomic<std::uint64_t> seq;  // 2k+1 while message k is written, 2k+2 once it is complete
    std::uint64_t size;
};
std::size_t stride(std::uint64_t slot_bytes) { return (sizeof(SlotHeader) + slot_bytes + 63) / 64 * 64; }
}  // namespace

struct Writer::Control {
    std::uint32_t magic;
    std::uint32_t readers;
    std::atomic<std::uint64_t> written;  // messages written, over all data segments
    std::atomic<std::uint32_t> gen;      // odd while data is written
    std::uint32_t pad;
    char data[kNameBytes];  // the current data segment
    ReaderSlot* slots() { return reinterpret_cast<ReaderSlot*>(this + 1); }
};

struct Writer::Data {
    std::uint32_t magic;
    std::uint32_t depth;
    std::uint64_t slot_bytes;
    std::uint64_t base;              // its first message
    std::atomic<std::uint64_t> end;  // the first message not in it; kCurrent while it is the current one
    std::uint64_t pad[3];
    SlotHeader* slot(std::uint64_t k) {
        auto* first = reinterpret_cast<std::uint8_t*>(this + 1);
        return reinterpret_cast<SlotHeader*>(first + (k % depth) * stride(slot_bytes));
    }
};

// ---- names ----

std::string segment_prefix(const std::string& box, pid_t pid) { return box_prefix(box) + std::to_string(pid) + "."; }

std::string new_segment_name(const std::string& box, const std::string& what) {
    static std::atomic<std::uint64_t> next{1};
    return segment_prefix(box, getpid()) + std::to_string(next.fetch_add(1)) + "." + what;
}

void remove_segments_of(const std::string& box, pid_t pid) {
    for (const auto& n : names_with(segment_prefix(box, pid))) shm_unlink(n.c_str());
}

void remove_stale_segments(const std::string& box) {
    const std::string prefix = box_prefix(box);
    for (const auto& n : names_with(prefix)) {
        const auto dot = n.find('.', prefix.size());
        if (dot == std::string::npos) continue;
        char* end = nullptr;
        const long pid = std::strtol(n.c_str() + prefix.size(), &end, 10);
        if (end != n.c_str() + dot || pid <= 0 || pid == getpid()) continue;
        if (kill(static_cast<pid_t>(pid), 0) != 0 && errno == ESRCH) shm_unlink(n.c_str());
    }
}

// ---- Doorbell ----

Doorbell::Doorbell(const std::string& box) : name_(new_segment_name(box, "bell")) {
    s_ = new (create_segment(name_, sizeof(State))) State{};
}

Doorbell::~Doorbell() {
    munmap(s_, sizeof(State));
    shm_unlink(name_.c_str());
}

std::uint32_t Doorbell::seen() const { return s_->word.load(std::memory_order_seq_cst); }

void Doorbell::sleep_unless_rung_since(std::uint32_t seen) {
    // A writer bumps the word, then looks at waiting; this sets waiting, then looks at the word (both seq_cst):
    // either this sees the bump, or the writer sees waiting and wakes it (a stale value returns at once)
    s_->waiting.store(1, std::memory_order_seq_cst);
    if (s_->word.load(std::memory_order_seq_cst) == seen) futex(&s_->word, FUTEX_WAIT, seen);
    s_->waiting.store(0, std::memory_order_seq_cst);
}

void Doorbell::ring() {
    s_->word.fetch_add(1, std::memory_order_seq_cst);
    if (s_->waiting.load(std::memory_order_seq_cst)) futex(&s_->word, FUTEX_WAKE, INT_MAX);
}

// ---- Writer ----

Writer::Writer(const std::string& box, std::size_t depth, const std::vector<std::string>& readers)
    : box_(box), name_(new_segment_name(box, "ring")), depth_(depth == 0 ? 1 : depth) {
    for (const auto& k : readers)
        if (k.size() >= kKeyBytes) throw std::runtime_error("reader name too long for a shared memory ring: " + k);
    c_bytes_ = sizeof(Control) + readers.size() * sizeof(ReaderSlot);
    c_ = static_cast<Control*>(create_segment(name_, c_bytes_));  // zeroed: no reader attached, nothing written
    c_->magic = kMagic;
    c_->readers = static_cast<std::uint32_t>(readers.size());
    for (std::size_t i = 0; i < readers.size(); ++i) put_name(c_->slots()[i].key, kKeyBytes, readers[i]);
    bells_.resize(readers.size());
    try {
        grow(kFirstSlot);
    } catch (...) {
        munmap(c_, c_bytes_);
        shm_unlink(name_.c_str());
        throw;
    }
}

Writer::~Writer() {
    for (auto& b : bells_)
        if (b.s) munmap(b.s, sizeof(Doorbell::State));
    if (data_.d) {
        munmap(data_.d, data_.bytes);
        shm_unlink(data_.name.c_str());
    }
    munmap(c_, c_bytes_);
    shm_unlink(name_.c_str());
}

void Writer::grow(std::size_t size) {
    // At least twice the old slots (a size that keeps growing moves the ring a few times only), and the message
    // rounded up to pages: a ring of large messages of one size (images) takes depth times their size, no more
    const std::uint64_t page = (static_cast<std::uint64_t>(size) + 4095) / 4096 * 4096;
    std::uint64_t slot = data_.d ? std::max<std::uint64_t>(data_.d->slot_bytes * 2, page)
                                 : std::max<std::uint64_t>(kFirstSlot, size);
    Segment next;
    next.name = new_segment_name(box_, "data");
    next.bytes = sizeof(Data) + depth_ * stride(slot);
    next.d = static_cast<Data*>(create_segment(next.name, next.bytes));
    next.d->magic = kMagic;
    next.d->depth = static_cast<std::uint32_t>(depth_);
    next.d->slot_bytes = slot;
    next.d->base = c_->written.load(std::memory_order_relaxed);
    next.d->end.store(kCurrent, std::memory_order_relaxed);
    // The name first, then the old segment's end: a reader that sees the end finds the new name
    c_->gen.store(gen_ + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    put_name(c_->data, kNameBytes, next.name);
    c_->gen.store(gen_ + 2, std::memory_order_release);
    gen_ += 2;
    if (data_.d) {
        data_.d->end.store(next.d->base, std::memory_order_release);
        munmap(data_.d, data_.bytes);
        shm_unlink(data_.name.c_str());  // readers that map it keep it; new ones open the current one
    }
    data_ = std::move(next);
}

bool Writer::write(const std::uint8_t* data, std::size_t size, std::string& why) {
    if (size > data_.d->slot_bytes) {
        try {
            grow(size);
        } catch (const std::exception& e) {
            why = e.what();
            return false;
        }
    }
    const std::uint64_t k = c_->written.load(std::memory_order_relaxed);
    SlotHeader* s = data_.d->slot(k);
    s->seq.store(2 * k + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    std::memcpy(reinterpret_cast<std::uint8_t*>(s + 1), data, size);  // the payload, right after the header
    s->size = size;
    s->seq.store(2 * k + 2, std::memory_order_release);
    c_->written.store(k + 1, std::memory_order_release);
    ring_readers();
    return true;
}

void Writer::ring_readers() {
    for (std::uint32_t i = 0; i < c_->readers; ++i) {
        ReaderSlot& r = c_->slots()[i];
        if (!r.attached.load(std::memory_order_acquire)) continue;
        Bell& b = bells_[i];
        const std::uint64_t g = r.bell_gen.load(std::memory_order_acquire);
        if (g & 1) continue;  // the reader is naming its doorbell: it looks at the ring once it attached
        if (g != b.gen) {     // a new reader (or the same box after a restart): its doorbell
            char name[kNameBytes];
            std::memcpy(name, r.bell, kNameBytes);
            std::atomic_thread_fence(std::memory_order_acquire);
            if (r.bell_gen.load(std::memory_order_relaxed) != g) continue;
            name[kNameBytes - 1] = 0;
            if (b.s) munmap(b.s, sizeof(Doorbell::State));
            b.s = nullptr;
            b.gen = g;  // looked at once per doorbell: a reader that went away is not looked for on every message
            std::size_t bytes = 0;
            std::string why;
            if (void* p = open_segment(name, bytes, why); p && bytes >= sizeof(Doorbell::State))
                b.s = static_cast<Doorbell::State*>(p);
            else if (p) munmap(p, bytes);
        }
        if (!b.s) continue;
        b.s->word.fetch_add(1, std::memory_order_seq_cst);
        if (b.s->waiting.load(std::memory_order_seq_cst)) futex(&b.s->word, FUTEX_WAKE, INT_MAX);
    }
}

std::uint64_t Writer::written() const { return c_->written.load(std::memory_order_acquire); }

bool Writer::attached(const std::string& key) const {
    for (std::uint32_t i = 0; i < c_->readers; ++i) {
        const ReaderSlot& r = c_->slots()[i];
        if (key == r.key) return r.attached.load(std::memory_order_acquire) != 0;
    }
    return false;
}

bool Writer::all_taken() const {
    const std::uint64_t w = written();
    for (std::uint32_t i = 0; i < c_->readers; ++i) {
        const ReaderSlot& r = c_->slots()[i];
        if (r.attached.load(std::memory_order_acquire) && r.cursor.load(std::memory_order_acquire) < w) return false;
    }
    return true;
}

// ---- Reader ----

Reader::Reader(const std::string& ring, const std::string& key, const Doorbell& bell, bool from_last) : ring_(ring) {
    std::string why;
    void* p = open_segment(ring, c_bytes_, why);
    if (!p) throw std::runtime_error(why);
    c_ = static_cast<Writer::Control*>(p);
    auto fail = [&](const std::string& w) {
        munmap(c_, c_bytes_);
        c_ = nullptr;
        throw std::runtime_error(w);
    };
    if (c_bytes_ < sizeof(Writer::Control) || c_->magic != kMagic ||
        c_bytes_ < sizeof(Writer::Control) + c_->readers * sizeof(ReaderSlot))
        fail("shared memory " + ring + " is not an fw ring");
    std::size_t i = 0;
    for (; i < c_->readers; ++i)
        if (key == c_->slots()[i].key) break;
    if (i == c_->readers)
        fail("shared memory ring " + ring + " has no reader '" + key + "' (do the boxes run the same graph?)");
    slot_ = i;
    ReaderSlot& r = c_->slots()[slot_];
    // This box's doorbell (a sequence lock: the writer reads it while it may change)
    std::uint64_t g = r.bell_gen.load(std::memory_order_relaxed);
    if (g & 1) ++g;  // left odd by a reader of this key that crashed while writing it
    r.bell_gen.store(g + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    put_name(r.bell, kNameBytes, bell.name());
    r.bell_gen.store(g + 2, std::memory_order_release);
    if (!remap()) fail("shared memory ring " + ring + ": its data cannot be opened");
    const std::uint64_t w = c_->written.load(std::memory_order_acquire);
    next_ = from_last && w > 0 ? w - 1 : w;
    if (next_ < d_->base) next_ = d_->base;
    r.cursor.store(next_, std::memory_order_release);
    // Messages written from here on ring this box's doorbell; the owner looks at the ring once after attaching,
    // for what came in between
    r.attached.store(1, std::memory_order_release);
}

Reader::~Reader() {
    if (!c_) return;
    c_->slots()[slot_].attached.store(0, std::memory_order_release);
    if (d_) munmap(d_, d_bytes_);
    munmap(c_, c_bytes_);
}

bool Reader::remap() {
    for (int attempt = 0; attempt < 8; ++attempt) {
        const std::uint32_t g = c_->gen.load(std::memory_order_acquire);
        if (g & 1) continue;
        char name[kNameBytes];
        std::memcpy(name, c_->data, kNameBytes);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (c_->gen.load(std::memory_order_relaxed) != g) continue;
        name[kNameBytes - 1] = 0;
        std::size_t bytes = 0;
        std::string why;
        void* p = open_segment(name, bytes, why);
        if (!p) continue;  // replaced and removed meanwhile: the name is read again
        auto* d = static_cast<Writer::Data*>(p);
        if (bytes < sizeof(Writer::Data) || d->magic != kMagic ||
            bytes < sizeof(Writer::Data) + d->depth * stride(d->slot_bytes)) {
            munmap(p, bytes);
            return false;
        }
        if (d_) munmap(d_, d_bytes_);
        d_ = d;
        d_bytes_ = bytes;
        return true;
    }
    return false;
}

bool Reader::take(const std::function<std::uint8_t*(std::size_t)>& alloc) {
    ReaderSlot& r = c_->slots()[slot_];
    for (;;) {
        const std::uint64_t w = c_->written.load(std::memory_order_acquire);
        if (next_ >= w) return false;
        const std::uint64_t end = d_->end.load(std::memory_order_acquire);
        if (end != kCurrent && next_ >= end) {  // the ring moved to larger slots
            if (!remap()) return false;
            if (next_ < d_->base) next_ = d_->base;  // it moved more than once: what was between is lost
            continue;
        }
        // Not overwritten yet: the last depth messages of this segment
        const std::uint64_t last = end == kCurrent ? w : end;
        if (last - next_ > d_->depth) next_ = last - d_->depth;
        SlotHeader* s = d_->slot(next_);
        const std::uint64_t q = s->seq.load(std::memory_order_acquire);
        if (q != 2 * next_ + 2) {  // overwritten meanwhile
            ++next_;
            continue;
        }
        const std::uint64_t size = s->size;
        if (size > d_->slot_bytes) {
            ++next_;
            continue;
        }
        std::uint8_t* dst = alloc(static_cast<std::size_t>(size));
        std::memcpy(dst, s + 1, static_cast<std::size_t>(size));
        std::atomic_thread_fence(std::memory_order_acquire);
        const bool torn = s->seq.load(std::memory_order_relaxed) != q;
        ++next_;
        r.cursor.store(next_, std::memory_order_release);
        if (!torn) return true;
    }
}

}  // namespace fw::ros::shm
