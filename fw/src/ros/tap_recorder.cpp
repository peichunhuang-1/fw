#include "fw/ros/tap_recorder.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <vector>

#include <ament_index_cpp/get_package_share_directory.hpp>
#include <mcap/writer.hpp>

namespace fw::ros {
namespace {

const std::set<std::string> kPrimitives = {"bool",   "byte",   "char",    "float32", "float64", "int8",
                                           "uint8",  "int16",  "uint16",  "int32",   "uint32",  "int64",
                                           "uint64", "string", "wstring", "time",    "duration"};

// The .msg text of "pkg/Type" (or "pkg/msg/Type"); empty when not found
std::string load_msg(const std::string& pkg, const std::string& name) {
    try {
        const auto path = ament_index_cpp::get_package_share_directory(pkg) + "/msg/" + name + ".msg";
        std::ifstream f(path);
        if (!f) return {};
        std::stringstream ss;
        ss << f.rdbuf();
        return ss.str();
    } catch (const std::exception&) { return {}; }
}

// The non-primitive field types of a .msg text, as "pkg/Type"
std::vector<std::string> field_types(const std::string& text, const std::string& pkg) {
    std::vector<std::string> r;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        if (auto h = line.find('#'); h != std::string::npos) line.resize(h);
        std::istringstream ls(line);
        std::string type, name;
        if (!(ls >> type >> name)) continue;
        if (auto b = type.find('['); b != std::string::npos) type.resize(b);   // arrays
        if (auto b = type.find("<="); b != std::string::npos) type.resize(b);  // bounded strings
        if (kPrimitives.count(type)) continue;
        if (type == "Header") type = "std_msgs/Header";
        else if (type.find('/') == std::string::npos) type = pkg + "/" + type;
        r.push_back(type);
    }
    return r;
}

}  // namespace

std::string message_definition(const std::string& type) {
    // "pkg/msg/Type" -> pkg, Type
    const auto first = type.find('/'), last = type.rfind('/');
    if (first == std::string::npos) return {};
    const std::string pkg = type.substr(0, first), name = type.substr(last + 1);
    const std::string main = load_msg(pkg, name);
    if (main.empty()) return {};
    std::string out = main;
    std::set<std::string> seen;
    // Depth first, each type once, in first-use order (as rosbag2)
    std::function<bool(const std::string&)> visit = [&](const std::string& dep) {
        if (!seen.insert(dep).second) return true;
        const auto slash = dep.find('/');
        const std::string dp = dep.substr(0, slash), dn = dep.substr(slash + 1);
        const std::string text = load_msg(dp, dn);
        if (text.empty()) return false;
        out += "\n" + std::string(80, '=') + "\nMSG: " + dep + "\n" + text;
        for (const auto& t : field_types(text, dp))
            if (!visit(t)) return false;
        return true;
    };
    for (const auto& t : field_types(main, pkg))
        if (!visit(t)) return {};
    return out;
}

namespace {

// The recording's bytes, on the .partial's own descriptor (the one that holds its lock): kept until there are
// kSinkBuffer of them or flush() is asked, so that what the writer finished can be brought to the file at any time
// (mcap's own file sink keeps them in a FILE buffer it does not let us flush)
class PartialSink final : public mcap::IWritable {
public:
    void attach(int fd, std::string path) {
        fd_ = fd;
        path_ = std::move(path);
        size_ = 0;
        buf_.clear();
    }
    void end() override { flush(); }
    uint64_t size() const override { return size_; }
    bool pending() const { return !buf_.empty(); }
    void flush() {
        std::size_t off = 0;
        while (off < buf_.size()) {
            const ssize_t n = ::write(fd_, buf_.data() + off, buf_.size() - off);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) {
                const std::string why = std::strerror(errno);
                buf_.erase(buf_.begin(), buf_.begin() + static_cast<std::ptrdiff_t>(off));
                throw std::runtime_error("cannot write " + path_ + ": " + why);
            }
            off += static_cast<std::size_t>(n);
        }
        buf_.clear();
    }

protected:
    void handleWrite(const std::byte* data, uint64_t size) override {
        buf_.insert(buf_.end(), data, data + size);
        size_ += size;
        if (buf_.size() >= kSinkBuffer) flush();
    }

private:
    static constexpr std::size_t kSinkBuffer = 256 * 1024;
    int fd_ = -1;
    std::string path_;
    uint64_t size_ = 0;
    std::vector<std::byte> buf_;
};

}  // namespace

struct TapRecorder::Impl {
    PartialSink sink;
    // The open chunk (flush_older): when it began, and the message bytes it took. A chunk the writer closed by
    // itself (full) is seen by those bytes passing the chunk size.
    std::chrono::steady_clock::time_point chunk_since{};
    std::uint64_t chunk_bytes = 0;
    bool chunk_open = false;
    std::string box;
    std::function<void(const std::string&)> warn;
    std::string path;
    mcap::McapWriter writer;
    bool open = false;
    int lock_fd = -1;                                 // flock on the .partial while it is written
    std::map<std::string, mcap::SchemaId> schemas;    // by type
    std::map<std::size_t, mcap::ChannelId> channels;  // by tap index
    std::map<std::size_t, std::uint32_t> sequence;
    std::uint64_t bytes = 0;
    std::shared_ptr<const TapRecording> run;

    void ensure_open() {
        if (open) return;
        std::filesystem::create_directories(std::filesystem::path(path).parent_path());
        // Held until the file has its final name: fw rec tells a recording from a cut-off one by it.
        // Taken before the writer opens the file, so no moment shows an unlocked .partial of a live writer.
        lock_fd = ::open((path + ".partial").c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0666);
        if (lock_fd < 0) throw std::runtime_error("cannot create " + path + ".partial: " + std::strerror(errno));
        if (::flock(lock_fd, LOCK_EX | LOCK_NB) != 0) {
            ::close(lock_fd);
            lock_fd = -1;
            throw std::runtime_error(path + ".partial is being written by another process");
        }
        if (::ftruncate(lock_fd, 0) != 0) {  // a file of that name is replaced; only now that the lock is ours
            const std::string why = std::strerror(errno);
            ::close(lock_fd);
            lock_fd = -1;
            throw std::runtime_error("cannot create " + path + ".partial: " + why);
        }
        mcap::McapWriterOptions opts("ros2");
        opts.compression = mcap::Compression::Zstd;
        sink.attach(lock_fd, path + ".partial");
        writer.open(sink, opts);
        open = true;
        chunk_open = false;
        chunk_bytes = 0;
        if (!run) return;
        // Self-describing: read back from the summary, no project needed
        mcap::Metadata meta;
        meta.name = "fw_run";
        for (const auto& [k, v] : run->run) meta.metadata[k] = v;
        if (const auto ms = writer.write(meta); !ms.ok())
            throw std::runtime_error("cannot write " + path + ".partial: " + ms.message);
        for (const auto& a : run->attachments) {
            mcap::Attachment at;
            at.name = a.name;
            at.mediaType = a.media_type;
            at.data = reinterpret_cast<const std::byte*>(a.data.data());
            at.dataSize = a.data.size();
            if (const auto as = writer.write(at); !as.ok())
                throw std::runtime_error("cannot write " + path + ".partial: " + as.message);
        }
    }

    mcap::ChannelId channel(std::size_t tap, const TapEndpoint& ep) {
        if (auto it = channels.find(tap); it != channels.end()) return it->second;
        const std::string schema_type(ep.schema);
        auto s = schemas.find(schema_type);
        if (s == schemas.end()) {
            const std::string def = message_definition(schema_type);
            if (def.empty() && warn)
                warn("tap: no .msg definition found for " + schema_type +
                     "; it is recorded, but tools such as Foxglove "
                     "cannot decode it");
            mcap::Schema schema(schema_type, "ros2msg", def);
            writer.addSchema(schema);
            s = schemas.emplace(schema_type, schema.id).first;
        }
        mcap::KeyValueMap meta{{"fw_tap", "1"},
                               {"fw_box", box},
                               {"fw_block", ep.block},
                               {"fw_port", ep.port},
                               {"fw_type", std::string(ep.type)}};
        if (ep.view) meta["fw_view"] = "1";
        if (ep.resource) meta["fw_resource"] = "1";  // a resource tap: sampled states
        mcap::Channel ch(ep.topic, "cdr", s->second, meta);
        writer.addChannel(ch);
        channels[tap] = ch.id;
        return ch.id;
    }
};

TapRecorder::TapRecorder(std::string path, std::string box, std::function<void(const std::string&)> warn,
                         std::shared_ptr<const TapRecording> run)
    : impl_(std::make_unique<Impl>()) {
    impl_->run = std::move(run);
    impl_->path = std::move(path);
    impl_->box = std::move(box);
    impl_->warn = std::move(warn);
}

TapRecorder::~TapRecorder() { close(); }

void TapRecorder::write(std::size_t tap, const TapEndpoint& ep, std::int64_t log_time, std::int64_t publish_time,
                        const std::uint8_t* data, std::size_t size) {
    auto& d = *impl_;
    d.ensure_open();
    mcap::Message m;
    m.channelId = d.channel(tap, ep);
    m.sequence = ++d.sequence[tap];
    m.logTime = static_cast<mcap::Timestamp>(std::max<std::int64_t>(log_time, 0));
    m.publishTime = static_cast<mcap::Timestamp>(std::max<std::int64_t>(publish_time, 0));
    m.data = reinterpret_cast<const std::byte*>(data);
    m.dataSize = size;
    const auto st = d.writer.write(m);
    if (!st.ok()) throw std::runtime_error("cannot write " + d.path + ".partial: " + st.message);
    d.bytes += size;
    if (!d.chunk_open) {
        d.chunk_open = true;
        d.chunk_since = std::chrono::steady_clock::now();
        d.chunk_bytes = 0;
    }
    d.chunk_bytes += size;
    if (d.chunk_bytes >= mcap::DefaultChunkSize) {  // the writer closed that chunk: the next one begins about now
        d.chunk_since = std::chrono::steady_clock::now();
        d.chunk_bytes = 0;
    }
}

bool TapRecorder::flush_older(std::chrono::nanoseconds max_age) {
    auto& d = *impl_;
    if (!d.open) return false;
    if (d.chunk_open && std::chrono::steady_clock::now() - d.chunk_since >= max_age) {
        d.writer.closeLastChunk();
        d.chunk_open = false;
        d.chunk_bytes = 0;
        d.sink.flush();
    } else if (!d.chunk_open && d.sink.pending()) {
        d.sink.flush();
    }
    return d.chunk_open || d.sink.pending();
}

// Never throws: it ends the destructor too. What cannot be written (a full disk) is told, and the recording stays a
// .partial, as one cut short is (fw rec lists it as such); renamed, it would claim to be complete.
void TapRecorder::close() {
    if (!impl_ || !impl_->open) return;
    impl_->open = false;
    bool complete = true;
    try {
        impl_->writer.close();
    } catch (const std::exception& e) {
        complete = false;
        if (impl_->warn)
            impl_->warn(std::string("tap: the recording is not complete, it stays a .partial: ") + e.what());
    }
    if (complete) {
        std::error_code ec;
        std::filesystem::rename(impl_->path + ".partial", impl_->path, ec);  // complete: under its name (out:// rules)
        if (ec && impl_->warn)
            impl_->warn("tap: cannot rename " + impl_->path + ".partial to its name: " + ec.message());
    }
    if (impl_->lock_fd >= 0) ::close(impl_->lock_fd);  // after the rename: never an unlocked .partial of a live writer
    impl_->lock_fd = -1;
}

std::string TapRecorder::path() const { return impl_->path; }
std::uint64_t TapRecorder::bytes() const { return impl_->bytes; }

}  // namespace fw::ros
