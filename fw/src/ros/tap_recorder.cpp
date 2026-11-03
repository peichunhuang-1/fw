#include "fw/ros/tap_recorder.hpp"

#include <algorithm>
#include <cctype>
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

const std::set<std::string> kPrimitives = {"bool",   "byte",   "char",   "float32", "float64", "int8",
                                           "uint8",  "int16",  "uint16", "int32",   "uint32",  "int64",
                                           "uint64", "string", "wstring", "time",   "duration"};

// The .msg text of "pkg/Type" (or "pkg/msg/Type"); empty when not found
std::string load_msg(const std::string& pkg, const std::string& name) {
    try {
        const auto path = ament_index_cpp::get_package_share_directory(pkg) + "/msg/" + name + ".msg";
        std::ifstream f(path);
        if (!f) return {};
        std::stringstream ss;
        ss << f.rdbuf();
        return ss.str();
    } catch (const std::exception&) {
        return {};
    }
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

std::string timestamp_name() {
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
    localtime_r(&t, &tm);
    char b[32];
    std::strftime(b, sizeof b, "%Y%m%d-%H%M%S", &tm);
    return b;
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
    std::string dir, box;
    std::function<void(const std::string&)> warn;
    std::string path;
    mcap::McapWriter writer;
    bool open = false;
    std::map<std::string, mcap::SchemaId> schemas;  // by type
    std::map<std::size_t, mcap::ChannelId> channels;  // by tap index
    std::map<std::size_t, std::uint32_t> sequence;
    std::uint64_t bytes = 0;

    void ensure_open() {
        if (open) return;
        std::filesystem::create_directories(dir);
        const std::string base = dir + "/" + box + "-" + timestamp_name();
        path = base + ".mcap";
        for (int k = 2; std::filesystem::exists(path); ++k) path = base + "-" + std::to_string(k) + ".mcap";  // never overwrite
        mcap::McapWriterOptions opts("ros2");
        opts.compression = mcap::Compression::Zstd;
        const auto st = writer.open(path, opts);
        if (!st.ok()) throw std::runtime_error("cannot create " + path + ": " + st.message);
        open = true;
    }

    mcap::ChannelId channel(std::size_t tap, const TapEndpoint& ep) {
        if (auto it = channels.find(tap); it != channels.end()) return it->second;
        const std::string schema_type(ep.schema);
        auto s = schemas.find(schema_type);
        if (s == schemas.end()) {
            const std::string def = message_definition(schema_type);
            if (def.empty() && warn)
                warn("tap: no .msg definition found for " + schema_type + "; it is recorded, but tools such as Foxglove "
                     "cannot decode it");
            mcap::Schema schema(schema_type, "ros2msg", def);
            writer.addSchema(schema);
            s = schemas.emplace(schema_type, schema.id).first;
        }
        mcap::KeyValueMap meta{{"fw_tap", "1"},      {"fw_box", box},
                               {"fw_block", ep.block}, {"fw_port", ep.port},
                               {"fw_type", std::string(ep.type)}};
        if (ep.view) meta["fw_view"] = "1";
        mcap::Channel ch(ep.topic, "cdr", s->second, meta);
        writer.addChannel(ch);
        channels[tap] = ch.id;
        return ch.id;
    }
};

TapRecorder::TapRecorder(std::string dir, std::string box, std::function<void(const std::string&)> warn)
    : impl_(std::make_unique<Impl>()) {
    impl_->dir = std::move(dir);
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
    if (!st.ok()) throw std::runtime_error("cannot write " + d.path + ": " + st.message);
    d.bytes += size;
}

void TapRecorder::close() {
    if (!impl_ || !impl_->open) return;
    impl_->writer.close();
    impl_->open = false;
}

std::string TapRecorder::path() const { return impl_->path; }
std::uint64_t TapRecorder::bytes() const { return impl_->bytes; }

}  // namespace fw::ros
