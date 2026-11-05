// Built-in writer plugins (§4.8): out:// and state://, made per type at load time (writer factories). They serialize
// what they write through the port type's .msg form, so they live with ROS 2.
//
//   out://x.mcap    every message appended (zstd chunks), one channel per source ("block.port"); written to
//                   x.mcap.partial and renamed when closed (ON_EOS or cleanup)
//   out://x.yaml    each message replaces the file atomically (the latest value)
//   state://x       the latest value, CDR behind a one-line header, written atomically with fsync; its output sends
//                   the value read at configure (what the last run left), never what this run writes
//
// Both serve fw::WriteFile<T> ("save"): the answer comes once the value is on disk.
#include "fw/ros/fs_writers.hpp"

#include <cerrno>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include <fcntl.h>
#include <unistd.h>

#include <mcap/writer.hpp>

#include "fw/call.hpp"
#include "fw/plugin.hpp"
#include "fw/registry.hpp"
#include "fw/ros/tap_recorder.hpp"
#include "fw/write_file.hpp"

namespace fw::ros {
namespace {

namespace fs = std::filesystem;

// Their handlers, by number (they are made at run time, not by a registration macro)
constexpr std::size_t kWrite = 0, kSave = 1, kEos = 2;

// Any WriteFile<T>: the request is read as WriteFileData, the response is the same for every T
struct AnyWriteFile {
    using Request = WriteFileData;
    using Response = WriteFileResponse;
};

std::string errno_text(const std::string& what, const std::string& path) {
    return what + " " + path + ": " + std::strerror(errno);
}

void write_all(int fd, const void* data, std::size_t size, const std::string& path) {
    const auto* p = static_cast<const char*>(data);
    while (size > 0) {
        const ssize_t n = ::write(fd, p, size);
        if (n < 0) {
            if (errno == EINTR) continue;
            throw std::runtime_error(errno_text("cannot write", path));
        }
        p += n;
        size -= static_cast<std::size_t>(n);
    }
}

void fsync_dir(const std::string& path) {
    const int d = ::open(fs::path(path).parent_path().c_str(), O_RDONLY | O_CLOEXEC);
    if (d < 0) return;
    (void)::fsync(d);
    ::close(d);
}

// The whole file replaced at once: a temporary file, fsync, renamed over the old one, the folder fsync'ed
void write_atomic(const std::string& path, const std::string& head, const void* data, std::size_t size) {
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    const std::string tmp = path + ".tmp~";
    const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) throw std::runtime_error(errno_text("cannot create", tmp));
    try {
        write_all(fd, head.data(), head.size(), tmp);
        write_all(fd, data, size, tmp);
        if (::fsync(fd) != 0) throw std::runtime_error(errno_text("cannot sync", tmp));
    } catch (...) {
        ::close(fd);
        ::unlink(tmp.c_str());
        throw;
    }
    ::close(fd);
    if (::rename(tmp.c_str(), path.c_str()) != 0) {
        const std::string e = errno_text("cannot rename to", path);
        ::unlink(tmp.c_str());
        throw std::runtime_error(e);
    }
    fsync_dir(path);
}

std::vector<std::uint8_t> to_cdr(const WireCodec& codec, const void* payload) {
    std::vector<std::uint8_t> out;
    codec.to_cdr(
        payload, nullptr,
        [](void* ctx, const std::uint8_t* d, std::size_t n) { static_cast<std::vector<std::uint8_t>*>(ctx)->assign(d, d + n); },
        &out);
    return out;
}

bool ends_with(const std::string& s, const std::string& tail) {
    return s.size() >= tail.size() && s.compare(s.size() - tail.size(), tail.size(), tail) == 0;
}

// An mcap sink on a file descriptor, so a write confirmation can fsync it
class FdSink final : public mcap::IWritable {
public:
    void open(const std::string& path) {
        path_ = path;
        fd_ = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (fd_ < 0) throw std::runtime_error(errno_text("cannot create", path));
    }
    void end() override {}
    uint64_t size() const override { return size_; }
    void sync() {
        if (::fsync(fd_) != 0) throw std::runtime_error(errno_text("cannot sync", path_));
    }
    void close() {
        if (fd_ >= 0) ::close(fd_);
        fd_ = -1;
    }
    ~FdSink() override { close(); }

protected:
    void handleWrite(const std::byte* data, uint64_t size) override {
        write_all(fd_, data, size, path_);
        size_ += size;
    }

private:
    std::string path_;
    int fd_ = -1;
    uint64_t size_ = 0;
};

// out:// (§4.8)
class OutPlugin final : public PluginInstance {
public:
    void call(HandlerKind kind, PluginContext&) override {
        if (kind == HandlerKind::cleanup) close();
    }

    void invoke(std::size_t handler, Invocation& inv) override {
        PluginContext& ctx = *inv.plugin_ctx;
        if (handler == kWrite) {
            const AnyMsg& m = *inv.inputs[0];
            const auto src = ctx.source(0);
            try {
                if (!src.port || !src.port->codec) throw std::runtime_error("no .msg serialization for " + std::string(m.type));
                write(ctx, src.name, src.port->wire, *src.port->codec, m.data.get(), m.stamp);
            } catch (const std::exception& e) {
                ctx.report(Health::degraded, std::string("a write failed and was dropped: ") + e.what());
            }
        } else if (handler == kSave) {
            const auto* ra = static_cast<const detail::RequestAny*>(inv.trigger->data.get());
            Responder<AnyWriteFile> res(ra->record);
            const auto& req = *static_cast<const WriteFileData*>(ra->request.data.get());
            try {
                if (!req.codec) throw std::runtime_error(std::string(req.type) + " has no .msg form; out:// writes .msg types");
                write(ctx, "save", req.wire, *req.codec, req.payload.get(), ra->request.stamp);
                sync();
                res.reply({ctx.path()});
            } catch (const std::exception& e) {
                ctx.report(Health::degraded, std::string("a write failed: ") + e.what());
                res.fail(e.what());
            }
        } else if (handler == kEos) {
            close();
        }
    }

private:
    void write(PluginContext& ctx, const std::string& channel, TypeId wire, const WireCodec& codec, const void* payload,
               Time stamp) {
        const std::string& path = ctx.path();
        if (ends_with(path, ".yaml")) {
            if (!codec.to_yaml) throw std::runtime_error("no YAML form for " + std::string(wire));
            const std::string text = codec.to_yaml(payload);
            write_atomic(path, "", text.data(), text.size());
            ctx.wrote(text.size());
            return;
        }
        const auto cdr = to_cdr(codec, payload);
        open(ctx, path);
        auto ch = channels_.find(channel);
        if (ch == channels_.end()) {
            const std::string type(wire);
            auto s = schemas_.find(type);
            if (s == schemas_.end()) {
                const std::string def = message_definition(type);
                if (def.empty()) ctx.warn("no .msg definition found for " + type + "; tools such as Foxglove cannot decode it");
                mcap::Schema schema(type, "ros2msg", def);
                writer_.addSchema(schema);
                s = schemas_.emplace(type, schema.id).first;
            }
            mcap::Channel c(channel, "cdr", s->second);
            writer_.addChannel(c);
            ch = channels_.emplace(channel, std::make_pair(c.id, std::uint32_t{0})).first;
        }
        mcap::Message msg;
        msg.channelId = ch->second.first;
        msg.sequence = ++ch->second.second;
        msg.logTime = static_cast<mcap::Timestamp>(std::max<std::int64_t>(ctx.now().ns, 0));
        msg.publishTime = static_cast<mcap::Timestamp>(std::max<std::int64_t>(stamp.ns, 0));
        msg.data = reinterpret_cast<const std::byte*>(cdr.data());
        msg.dataSize = cdr.size();
        const auto st = writer_.write(msg);
        if (!st.ok()) throw std::runtime_error("cannot write " + partial_ + ": " + st.message);
        ctx.wrote(cdr.size());
    }

    void open(PluginContext&, const std::string& path) {
        if (open_) return;
        std::error_code ec;
        fs::create_directories(fs::path(path).parent_path(), ec);
        final_ = path;
        partial_ = path + ".partial";
        sink_.open(partial_);
        mcap::McapWriterOptions opts("ros2");
        opts.compression = mcap::Compression::Zstd;
        writer_.open(sink_, opts);
        open_ = true;
    }

    void sync() {  // a confirmation: the data so far is in the file
        if (!open_) return;
        writer_.closeLastChunk();
        sink_.sync();
    }

    void close() {
        if (!open_) return;
        open_ = false;
        writer_.close();
        sink_.sync();
        sink_.close();
        channels_.clear();
        schemas_.clear();
        if (::rename(partial_.c_str(), final_.c_str()) != 0)
            throw std::runtime_error(errno_text("cannot rename " + partial_ + " to", final_));
        fsync_dir(final_);
    }

    bool open_ = false;
    std::string final_, partial_;
    FdSink sink_;
    mcap::McapWriter writer_;
    std::map<std::string, std::pair<mcap::ChannelId, std::uint32_t>> channels_;  // channel, last sequence
    std::map<std::string, mcap::SchemaId> schemas_;
};

// state:// (§4.8): "fw-state 1 <pkg/msg/Type>\n" then the CDR of the value
class StatePlugin final : public PluginInstance {
public:
    void call(HandlerKind kind, PluginContext& ctx) override {
        if (kind != HandlerKind::configure) return;
        const std::string& path = ctx.path();
        std::error_code ec;
        if (!fs::exists(path, ec)) return;  // the first run: no value
        const WireCodec* codec = nullptr;
        TypeId wire;
        if (const auto src = ctx.source(0); src.port) {
            codec = src.port->codec;
            wire = src.port->wire;
        }
        if (!codec && !ctx.descriptor().outputs.empty()) {
            try {
                const auto& t = ctx.target();
                codec = t.codec;
                wire = t.wire;
            } catch (const std::exception&) {  // nothing reads it
            }
        }
        if (!codec) return;
        try {
            std::ifstream f(path, std::ios::binary);
            std::string head;
            std::getline(f, head);
            const std::string want = "fw-state 1 " + std::string(wire);
            if (head != want)
                throw std::runtime_error("it holds '" + head + "', expected '" + want + "' (another type, or not a state file)");
            std::vector<std::uint8_t> cdr((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            auto value = codec->from_cdr(cdr.data(), cdr.size(), nullptr);
            if (!ctx.descriptor().outputs.empty()) ctx.emit_payload(0, std::move(value));
        } catch (const std::exception& e) {
            ctx.report(Health::degraded, "cannot read " + path + ": " + e.what() + "; no value is sent");
        }
    }

    void invoke(std::size_t handler, Invocation& inv) override {
        PluginContext& ctx = *inv.plugin_ctx;
        if (handler == kWrite) {
            const auto src = ctx.source(0);
            try {
                if (!src.port || !src.port->codec) throw std::runtime_error("no .msg serialization");
                save(ctx, src.port->wire, *src.port->codec, inv.inputs[0]->data.get());
            } catch (const std::exception& e) {
                ctx.report(Health::degraded, std::string("a write failed and was dropped: ") + e.what());
            }
        } else if (handler == kSave) {
            const auto* ra = static_cast<const detail::RequestAny*>(inv.trigger->data.get());
            Responder<AnyWriteFile> res(ra->record);
            const auto& req = *static_cast<const WriteFileData*>(ra->request.data.get());
            try {
                if (!req.codec) throw std::runtime_error(std::string(req.type) + " has no .msg form; state:// writes .msg types");
                save(ctx, req.wire, *req.codec, req.payload.get());
                res.reply({ctx.path()});
            } catch (const std::exception& e) {
                ctx.report(Health::degraded, std::string("a write failed: ") + e.what());
                res.fail(e.what());
            }
        }
    }

private:
    static void save(PluginContext& ctx, TypeId wire, const WireCodec& codec, const void* payload) {
        const auto cdr = to_cdr(codec, payload);
        write_atomic(ctx.path(), "fw-state 1 " + std::string(wire) + "\n", cdr.data(), cdr.size());
        ctx.wrote(cdr.size());
    }
};

// The descriptor both share: a write port "in", a serve port "save" (fw::WriteFile<T>), ON_EOS; state:// also has
// an output "value"
BlockDescriptor writer_descriptor(TypeId type, std::size_t depth, QueuePolicy policy, bool output, bool coalesce) {
    BlockDescriptor d;
    InputPortDesc in;
    in.name = "in";
    in.type = type;
    in.trigger = Trigger::trigger;
    in.queue = QueueSpec{depth, policy};
    in.coalesce = coalesce;
    d.inputs.push_back(in);
    ServePortDesc s;
    s.name = "save";
    s.request = detail::write_file_request_id(type);
    s.response = type_id<WriteFileResponse>();
    d.serves.push_back(s);
    HandlerDesc w;
    w.name = "write";
    w.kind = HandlerKind::data;
    w.trigger_ports = {0};
    HandlerDesc sv;
    sv.name = "save";
    sv.kind = HandlerKind::serve;
    sv.serve_port = 0;
    HandlerDesc eos;
    eos.name = "on_eos";
    eos.kind = HandlerKind::eos;
    d.handlers = {w, sv, eos};
    if (output) {
        OutputPortDesc o;
        o.name = "value";
        o.type = type;
        d.outputs.push_back(o);
    }
    return d;
}

std::vector<std::string> check_out(const BlockDescriptor&, const std::string& path, const std::string& fragment) {
    std::vector<std::string> e;
    if (!ends_with(path, ".mcap") && !ends_with(path, ".yaml"))
        e.push_back("out://: " + path + ": the format is the extension, .mcap (every message) or .yaml (the latest); "
                    "for another format write a plugin");
    if (!fragment.empty()) e.push_back("out://: " + path + ": a fragment (#" + fragment + ") does not apply to a file written");
    return e;
}

// out:// and state:// serialize what they write: .msg types only
bool serializable(TypeId type, const OutputPortDesc* source, const char* prefix, std::string& error) {
    if (!source || source->codec) return true;
    error = std::string(prefix) + ":// serializes what it writes, and " + std::string(type) +
            " has no .msg form; write a plugin of your own for an in-process type";
    return false;
}

BlockDescriptor make_out(TypeId type, const OutputPortDesc* source, std::string& error) {
    if (!serializable(type, source, "out", error)) return {};
    BlockDescriptor d = writer_descriptor(type, 1024, QueuePolicy::drop_newest, false, false);
    d.check_source = &check_out;
    d.create_plugin = [] { return std::unique_ptr<PluginInstance>(new OutPlugin()); };
    return d;
}

BlockDescriptor make_state(TypeId type, const OutputPortDesc* source, std::string& error) {
    if (!serializable(type, source, "state", error)) return {};
    BlockDescriptor d = writer_descriptor(type, 1, QueuePolicy::drop_oldest, true, true);  // the latest state: COALESCE
    d.create_plugin = [] { return std::unique_ptr<PluginInstance>(new StatePlugin()); };
    return d;
}

// state:// read without a writer: the same descriptor, made for the port it feeds
BlockDescriptor make_state_source(const InputPortDesc& target, std::string& error) {
    if (!target.codec) {
        error = "state:// reads .msg types; " + std::string(target.type) + " has no .msg form";
        return {};
    }
    return make_state(target.type, nullptr, error);
}

}  // namespace

void register_fs_writers() {
    static const bool once = [] {
        Registry::instance().add_writer_factory("out", &make_out);
        Registry::instance().add_writer_factory("state", &make_state);
        Registry::instance().add_source_factory("state", &make_state_source);
        return true;
    }();
    (void)once;
}

namespace {
const bool registered_on_load = (register_fs_writers(), true);  // whoever loads fw_ros (BoxNode, fw_container)
}  // namespace

}  // namespace fw::ros
