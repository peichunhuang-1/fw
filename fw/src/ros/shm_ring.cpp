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

#include "fw/container.hpp"

namespace fw::ros::shm {
namespace {

constexpr std::uint32_t kMagic = 0x32527766;  // "fwR2"
constexpr std::size_t kNameBytes = 128;
constexpr std::size_t kKeyBytes = 64;
constexpr std::uint64_t kCurrent = std::numeric_limits<std::uint64_t>::max();  // Data::end of the current segment
std::size_t page_size() {
    static const std::size_t p = [] {
        const long v = ::sysconf(_SC_PAGESIZE);
        return v > 0 ? static_cast<std::size_t>(v) : std::size_t{4096};
    }();
    return p;
}
static_assert(std::atomic<std::uint64_t>::is_always_lock_free && std::atomic<std::uint32_t>::is_always_lock_free,
              "the ring's atomics live in shared memory");

long futex(std::atomic<std::uint32_t>* word, int op, std::uint32_t value) {
    // Shared (no FUTEX_PRIVATE_FLAG): the word is in memory other processes map
    return syscall(SYS_futex, reinterpret_cast<std::uint32_t*>(word), op, value, nullptr, nullptr, 0);
}

std::string error_text(const std::string& what, int err) { return what + ": " + std::strerror(err); }
std::string no_room(std::size_t bytes, const std::string& name, int err) {
    return error_text("no room for " + std::to_string(bytes) + " bytes of shared memory " + name +
                          " (/dev/shm; in a container, --shm-size)",
                      err);
}

struct Created {
    void* at;
    int fd;
};
// Creates a segment of bytes (zeroed) and maps it. Its first `backed` bytes get their memory now, the rest later
// through fd: a full /dev/shm is an error then and not a SIGBUS on a write
Created create_segment(const std::string& name, std::size_t bytes, std::size_t backed) {
    const int fd = shm_open(name.c_str(), O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC, 0600);
    if (fd < 0) throw std::runtime_error(error_text("cannot create shared memory " + name, errno));
    auto fail = [&](const std::string& why) {
        close(fd);
        shm_unlink(name.c_str());
        throw std::runtime_error(why);
    };
    if (ftruncate(fd, static_cast<off_t>(bytes)) != 0) fail(no_room(bytes, name, errno));
    if (const int e = posix_fallocate(fd, 0, static_cast<off_t>(backed)); e != 0) fail(no_room(backed, name, e));
    void* p = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) fail(error_text("cannot map shared memory " + name, errno));
    return {p, fd};
}
// One that is used whole from the start
void* create_segment(const std::string& name, std::size_t bytes) {
    const Created c = create_segment(name, bytes, bytes);
    close(c.fd);
    return c.at;
}

// Maps an existing segment whole; nullptr (and why) when it is not there
void* open_segment(const std::string& name, std::size_t& bytes, std::string& why) {
    const int fd = shm_open(name.c_str(), O_RDWR | O_CLOEXEC, 0);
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
    std::atomic<std::uint64_t> process;   // whose it is (process_run_id)
    std::atomic<std::uint64_t> cursor;    // the next message it takes
    std::atomic<std::uint64_t> bell_gen;  // odd while bell is written
    char key[kKeyBytes];
    char bell[kNameBytes];
};
struct BufferHeader {
    std::atomic<std::uint64_t> seq;  // 2k+1 while message k is written, 2k+2 while it can be taken
    std::uint64_t size;
};
std::size_t pages(std::size_t bytes) {
    const std::size_t p = page_size();
    return (bytes + p - 1) / p * p;
}

// What a reader may hold: a box has `depth` messages waiting, one being delivered and one it just took. It copies the
// next one out and lets go of it at once
std::size_t most_held(std::size_t depth) { return depth + 2; }
// So there is always one to write to: what readers have yet to take, what they hold, and one more
std::size_t buffers_for(std::size_t depth, std::size_t readers) { return depth + readers * (most_held(depth) + 1) + 1; }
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

// Behind it: a header per buffer, which buffer each of the last `depth` messages is in, how many buffers each reader
// holds, how often each reader holds each buffer (a box that attaches again may hold a message twice), and from a page
// boundary on the buffers
struct Writer::Data {
    std::uint32_t magic;
    std::uint32_t depth;
    std::uint32_t buffers;
    std::uint32_t readers;
    std::uint64_t buffer_bytes;
    std::uint64_t base;              // its first message
    std::atomic<std::uint64_t> end;  // the first message not in it; kCurrent while it is the current one
    std::uint64_t pad[3];

    static std::size_t head_bytes(std::size_t depth, std::size_t readers, std::size_t buffers) {
        return pages(sizeof(Data) + buffers * sizeof(BufferHeader) +
                     (depth + readers + readers * buffers) * sizeof(std::uint32_t));
    }
    std::size_t offset(std::uint32_t buffer) const {
        return head_bytes(depth, readers, buffers) + buffer * buffer_bytes;
    }
    std::uint8_t* at(std::uint32_t buffer) { return reinterpret_cast<std::uint8_t*>(this) + offset(buffer); }

    BufferHeader& header(std::uint32_t buffer) { return reinterpret_cast<BufferHeader*>(this + 1)[buffer]; }
    std::atomic<std::uint32_t>& where(std::uint64_t message) { return numbers()[message % depth]; }
    std::atomic<std::uint32_t>& holding(std::uint32_t reader) { return numbers()[depth + reader]; }
    std::atomic<std::uint32_t>& holds(std::uint32_t reader, std::uint32_t buffer) {
        return numbers()[depth + readers + std::size_t{reader} * buffers + buffer];
    }

    bool held(std::uint32_t buffer) {
        for (std::uint32_t r = 0; r < readers; ++r)
            if (holds(r, buffer).load(std::memory_order_seq_cst)) return true;
        return false;
    }

private:
    std::atomic<std::uint32_t>* numbers() {
        return reinterpret_cast<std::atomic<std::uint32_t>*>(reinterpret_cast<BufferHeader*>(this + 1) + buffers);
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
    if (name_.size() >= kNameBytes)
        throw std::runtime_error("box name too long for a shared memory ring segment: " + box);
    for (const auto& k : readers)
        if (k.size() >= kKeyBytes) throw std::runtime_error("reader name too long for a shared memory ring: " + k);
    c_bytes_ = sizeof(Control) + readers.size() * sizeof(ReaderSlot);
    c_ = static_cast<Control*>(create_segment(name_, c_bytes_));  // zeroed: no reader attached, nothing written
    c_->magic = kMagic;
    c_->readers = static_cast<std::uint32_t>(readers.size());
    for (std::size_t i = 0; i < readers.size(); ++i) put_name(c_->slots()[i].key, kKeyBytes, readers[i]);
    bells_.resize(readers.size());
    try {
        grow(page_size());
    } catch (...) {
        munmap(c_, c_bytes_);
        shm_unlink(name_.c_str());
        throw;
    }
}

Writer::~Writer() {
    for (auto& b : bells_)
        if (b.s) munmap(b.s, sizeof(Doorbell::State));
    data_.remove();
    munmap(c_, c_bytes_);
    shm_unlink(name_.c_str());
}

void Writer::Segment::remove() {
    if (!d) return;
    munmap(d, bytes);
    close(fd);
    shm_unlink(name.c_str());
}

void Writer::grow(std::size_t size) {
    const auto depth = static_cast<std::uint32_t>(depth_);
    const auto buffers = static_cast<std::uint32_t>(buffers_for(depth_, c_->readers));
    // At least twice as large as the old ones: a size that keeps growing moves the ring a few times only
    const std::uint64_t buffer_bytes = std::max<std::uint64_t>(pages(size), data_.d ? data_.d->buffer_bytes * 2 : 0);
    const std::size_t head = Data::head_bytes(depth, c_->readers, buffers);
    Segment next;
    next.name = new_segment_name(box_, "data");
    if (next.name.size() >= kNameBytes)
        throw std::runtime_error("shared memory data segment name too long: " + next.name);
    next.bytes = head + buffers * buffer_bytes;
    next.buffers.resize(buffers);
    const Created made = create_segment(next.name, next.bytes, head);
    next.fd = made.fd;
    next.d = new (made.at) Data{
        kMagic, depth, buffers, c_->readers, buffer_bytes, c_->written.load(std::memory_order_relaxed), {kCurrent}, {}};
    // The name first, then the old segment's end: a reader that sees the end finds the new name
    c_->gen.store(gen_ + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    put_name(c_->data, kNameBytes, next.name);
    c_->gen.store(gen_ + 2, std::memory_order_release);
    gen_ += 2;
    if (data_.d) data_.d->end.store(next.d->base, std::memory_order_release);
    data_.remove();
    data_ = std::move(next);
}

std::uint64_t Writer::first_wanted() const {
    std::uint64_t first = c_->written.load(std::memory_order_relaxed);
    const std::uint64_t kept = first < depth_ ? 0
                                              : first - depth_ + 1;  // the next message overwrites the one before it
    for (std::uint32_t i = 0; i < c_->readers; ++i) {
        const ReaderSlot& r = c_->slots()[i];
        if (r.attached.load(std::memory_order_acquire))
            first = std::min(first, r.cursor.load(std::memory_order_acquire));
    }
    return std::max(first, kept);
}

bool Writer::take_over(std::uint32_t buffer, std::uint64_t wanted) {
    const std::uint64_t next = c_->written.load(std::memory_order_relaxed);
    std::uint64_t& message = data_.buffers[buffer].message;
    // The last one stays for a reader that starts at it
    if (message != kNone && (message + 1 == next || message >= wanted)) return false;
    // A reader says that it holds a buffer, then looks at its number; this changes the number, then looks at who holds
    // it (both seq_cst): either the reader sees the change, or this sees the reader
    data_.d->header(buffer).seq.store(2 * next + 1, std::memory_order_seq_cst);
    if (data_.d->held(buffer)) return false;
    message = kNone;
    return true;
}

int Writer::back(std::uint32_t buffer, std::size_t size) {
    std::size_t& backed = data_.buffers[buffer].backed;
    if (size <= backed) return 0;
    const std::size_t to = pages(size);
    const std::size_t from = data_.d->offset(buffer) + backed;
    const int e = posix_fallocate(data_.fd, static_cast<off_t>(from), static_cast<off_t>(to - backed));
    if (e == 0) backed = to;
    return e;
}

std::uint8_t* Writer::reserve(std::size_t size, std::string& why) {
    if (size > data_.d->buffer_bytes) {
        try {
            grow(size);
        } catch (const std::exception& e) {
            why = e.what();
            return nullptr;
        }
    }
    Data& d = *data_.d;
    auto use = [&](std::uint32_t buffer) {
        data_.reserved = buffer;
        d.header(buffer).size = size;
        return d.at(buffer);
    };
    // The first one nobody needs: the fewer are in use, the less memory they take and the warmer they are
    const std::uint64_t wanted = first_wanted();
    int full = 0;
    for (std::uint32_t b = 0; b < d.buffers; ++b) {
        if (!take_over(b, wanted)) continue;
        const int e = back(b, size);
        if (e == 0) return use(b);
        full = e;
    }
    // No memory for another one: the oldest message makes room
    why = no_room(size, data_.name, full);
    const std::uint64_t next = c_->written.load(std::memory_order_relaxed);
    for (std::uint64_t k = std::max(wanted, d.base); k < next; ++k) {
        const std::uint32_t b = d.where(k).load(std::memory_order_relaxed);
        if (data_.buffers[b].message == k && data_.buffers[b].backed >= size && take_over(b, next)) return use(b);
    }
    return nullptr;
}

void Writer::commit() {
    Data& d = *data_.d;
    const std::uint64_t k = c_->written.load(std::memory_order_relaxed);
    data_.buffers[data_.reserved].message = k;
    d.header(data_.reserved).seq.store(2 * k + 2, std::memory_order_release);
    d.where(k).store(data_.reserved, std::memory_order_release);
    c_->written.store(k + 1, std::memory_order_release);
    ring_readers();
}

bool Writer::write(const std::uint8_t* data, std::size_t size, std::string& why) {
    std::uint8_t* const to = reserve(size, why);
    if (!to) return false;
    std::memcpy(to, data, size);
    commit();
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

struct Reader::Mapping {
    Writer::Data* d;
    std::size_t bytes;
    ~Mapping() { munmap(d, bytes); }
};

// A reader's hold on a buffer
class Reader::Held {
public:
    Held(std::shared_ptr<const Mapping> in, std::uint32_t reader, std::uint32_t buffer)
        : in_(std::move(in)), reader_(reader), buffer_(buffer) {
        in_->d->holding(reader_).fetch_add(1, std::memory_order_relaxed);
        in_->d->holds(reader_, buffer_).fetch_add(1, std::memory_order_seq_cst);
    }
    ~Held() {
        in_->d->holds(reader_, buffer_).fetch_sub(1, std::memory_order_release);
        in_->d->holding(reader_).fetch_sub(1, std::memory_order_relaxed);
    }
    Held(const Held&) = delete;
    Held& operator=(const Held&) = delete;

private:
    const std::shared_ptr<const Mapping> in_;
    const std::uint32_t reader_, buffer_;
};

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
    std::uint32_t i = 0;
    for (; i < c_->readers; ++i)
        if (key == c_->slots()[i].key) break;
    if (i == c_->readers)
        fail("shared memory ring " + ring + " has no reader '" + key + "' (do the boxes run the same graph?)");
    slot_ = i;
    if (bell.name().size() >= kNameBytes) fail("shared memory doorbell name too long: " + bell.name());
    ReaderSlot& r = c_->slots()[slot_];
    // This box's doorbell (a sequence lock: the writer reads it while it may change)
    std::uint64_t g = r.bell_gen.load(std::memory_order_relaxed);
    if (g & 1) ++g;  // left odd by a reader of this key that crashed while writing it
    r.bell_gen.store(g + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    put_name(r.bell, kNameBytes, bell.name());
    r.bell_gen.store(g + 2, std::memory_order_release);
    if (!remap()) fail("shared memory ring " + ring + ": its data cannot be opened");
    if (r.process.exchange(process_run_id(), std::memory_order_relaxed) != process_run_id()) {
        // What a process of this box held when it crashed
        for (std::uint32_t b = 0; b < d_->d->buffers; ++b) d_->d->holds(slot_, b).store(0, std::memory_order_relaxed);
        d_->d->holding(slot_).store(0, std::memory_order_relaxed);
    }
    const std::uint64_t w = c_->written.load(std::memory_order_acquire);
    next_ = std::max(from_last && w > 0 ? w - 1 : w, d_->d->base);
    r.cursor.store(next_, std::memory_order_release);
    // Messages written from here on ring this box's doorbell; the owner looks at the ring once after attaching,
    // for what came in between
    r.attached.store(1, std::memory_order_release);
}

Reader::~Reader() {
    if (!c_) return;
    c_->slots()[slot_].attached.store(0, std::memory_order_release);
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
        if (bytes < sizeof(Writer::Data) || d->magic != kMagic || bytes < d->offset(d->buffers) ||
            slot_ >= d->readers) {
            munmap(p, bytes);
            return false;
        }
        d_.reset(new Mapping{d, bytes});
        return true;
    }
    return false;
}

Message Reader::take() {
    ReaderSlot& me = c_->slots()[slot_];
    for (;;) {
        const std::uint64_t w = c_->written.load(std::memory_order_acquire);
        if (next_ >= w) return {};
        Writer::Data& d = *d_->d;
        const std::uint64_t end = d.end.load(std::memory_order_acquire);
        if (end != kCurrent && next_ >= end) {  // the ring moved to larger buffers
            if (!remap()) return {};
            next_ = std::max(next_, d_->d->base);  // it moved more than once: what was between is lost
            continue;
        }
        // Not overwritten yet: the last depth messages of this segment
        const std::uint64_t last = end == kCurrent ? w : end;
        if (last - next_ > d.depth) next_ = last - d.depth;
        const std::uint64_t k = next_++;
        const std::uint32_t buffer = d.where(k).load(std::memory_order_acquire);
        std::shared_ptr<const Held> held;
        if (buffer < d.buffers) held = std::make_shared<Held>(d_, slot_, buffer);
        const bool there = held && d.header(buffer).seq.load(std::memory_order_seq_cst) == 2 * k + 2;
        // Not before that look: once this says that the message was taken, the writer may change the number
        me.cursor.store(next_, std::memory_order_release);
        if (!there) continue;  // overwritten meanwhile (Writer::take_over)
        const std::uint8_t* const at = d.at(buffer);
        const std::size_t size = d.header(buffer).size;
        if (size > d.buffer_bytes) continue;
        if (d.holding(slot_).load(std::memory_order_relaxed) <= most_held(d.depth)) return {at, size, std::move(held)};
        auto copy = std::make_shared<const std::vector<std::uint8_t>>(at, at + size);
        return {copy->data(), size, copy};
    }
}

}  // namespace fw::ros::shm
