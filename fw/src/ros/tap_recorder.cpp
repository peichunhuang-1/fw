#include "fw/ros/tap_recorder.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <utility>
#include <vector>

#include <ament_index_cpp/get_package_share_directory.hpp>

#include "mcap_file.hpp"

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

struct TapRecorder::Impl {
    std::optional<McapFile> file;  // from the first message until close
    std::string box;
    std::function<void(const std::string&)> warn;
    std::string path;
    int lock_fd = -1;                                 // flock on the .partial while it is written
    std::map<std::size_t, mcap::ChannelId> channels;  // by tap index
    std::uint64_t bytes = 0;
    std::shared_ptr<const TapRecording> run;

    void ensure_open() {
        if (file) return;
        std::filesystem::create_directories(std::filesystem::path(path).parent_path());
        // Held until the file has its final name: fw rec tells a recording from a cut-off one by it.
        // Taken before the writer opens the file, so no moment shows an unlocked .partial of a live writer.
        lock_fd = ::open((path + ".partial").c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0666);
        if (lock_fd < 0) throw std::runtime_error("cannot create " + path + ".partial: " + std::strerror(errno));
        try {
            if (::flock(lock_fd, LOCK_EX | LOCK_NB) != 0)
                throw std::runtime_error(path + ".partial is being written by another process");
            if (::ftruncate(lock_fd, 0) != 0)  // a file of that name is replaced; only now that the lock is ours
                throw std::runtime_error("cannot create " + path + ".partial: " + std::strerror(errno));
            file.emplace(lock_fd, path + ".partial");
            if (run) describe_run();
        } catch (...) {  // the next message tries again
            file.reset();
            ::close(std::exchange(lock_fd, -1));
            throw;
        }
    }

    // Self-describing: read back from the summary, no project needed
    void describe_run() {
        mcap::Metadata meta;
        meta.name = "fw_run";
        for (const auto& [k, v] : run->run) meta.metadata[k] = v;
        file->write(meta);
        for (const auto& a : run->attachments) file->attach(a.name, a.media_type, a.data.data(), a.data.size());
    }

    mcap::ChannelId channel(std::size_t tap, const TapEndpoint& ep) {
        if (auto it = channels.find(tap); it != channels.end()) return it->second;
        mcap::KeyValueMap meta{{"fw_tap", "1"},
                               {"fw_box", box},
                               {"fw_block", ep.block},
                               {"fw_port", ep.port},
                               {"fw_type", std::string(ep.type)}};
        if (ep.view) meta["fw_view"] = "1";
        if (ep.resource) meta["fw_resource"] = "1";  // a resource tap: sampled states
        const mcap::ChannelId id = file->add_channel(ep.topic, std::string(ep.schema), meta,
                                                     [this](const std::string& m) {
                                                         if (warn) warn("tap: " + m);
                                                     });
        channels[tap] = id;
        return id;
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
    d.file->write(d.channel(tap, ep), log_time, publish_time, data, size);
    d.bytes += size;
}

bool TapRecorder::flush_older(std::chrono::nanoseconds max_age) { return impl_->file && impl_->file->tidy(max_age); }

// Never throws: it ends the destructor too. What cannot be written (a full disk) is told, and the recording stays a
// .partial, as one cut short is (fw rec lists it as such); renamed, it would claim to be complete.
void TapRecorder::close() {
    if (!impl_ || !impl_->file) return;
    bool complete = true;
    try {
        impl_->file->close();
    } catch (const std::exception& e) {
        complete = false;
        if (impl_->warn)
            impl_->warn(std::string("tap: the recording is not complete, it stays a .partial: ") + e.what());
    }
    impl_->file.reset();
    if (complete) {
        std::error_code ec;
        std::filesystem::rename(impl_->path + ".partial", impl_->path, ec);  // complete: under its name (out:// rules)
        if (ec && impl_->warn)
            impl_->warn("tap: cannot rename " + impl_->path + ".partial to its name: " + ec.message());
    }
    ::close(std::exchange(impl_->lock_fd, -1));  // after the rename: never an unlocked .partial of a live writer
}

std::string TapRecorder::path() const { return impl_->path; }
std::uint64_t TapRecorder::bytes() const { return impl_->bytes; }

}  // namespace fw::ros
