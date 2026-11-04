#include "fw/manifest.hpp"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <map>
#include <optional>
#include <stdexcept>

namespace fw {
namespace {

// A minimal JSON writer: two-space indentation, keys in the order written
class Json {
public:
    std::string str() const { return out_ + "\n"; }

    Json& obj() { return open('{'); }
    Json& arr() { return open('['); }
    Json& end() {
        const char c = stack_.back().close;
        const bool empty = stack_.back().count == 0;
        stack_.pop_back();
        if (!empty) newline();
        out_ += c;
        return *this;
    }
    Json& key(const std::string& k) {
        item();
        quote(k);
        out_ += ": ";
        pending_key_ = true;
        return *this;
    }
    Json& val(const std::string& s) { return scalar([&] { quote(s); }); }
    Json& val(const char* s) { return s ? val(std::string(s)) : null(); }
    Json& val(bool b) { return scalar([&] { out_ += b ? "true" : "false"; }); }
    Json& val(long long n) { return scalar([&] { out_ += std::to_string(n); }); }
    Json& val(std::size_t n) { return val(static_cast<long long>(n)); }
    Json& val(int n) { return val(static_cast<long long>(n)); }
    Json& null() { return scalar([&] { out_ += "null"; }); }
    template <class T>
    Json& opt(const std::optional<T>& v) { return v ? val(*v) : null(); }
    Json& names(const std::vector<std::string>& v) {
        arr();
        for (const auto& s : v) val(s);
        return end();
    }

private:
    struct Level {
        char close;
        std::size_t count = 0;
    };
    std::string out_;
    std::vector<Level> stack_;
    bool pending_key_ = false;

    void newline() {
        out_ += '\n';
        out_.append(stack_.size() * 2, ' ');
    }
    // Separator and indentation before an item (a key, or an array element)
    void item() {
        if (stack_.empty()) return;
        if (stack_.back().count++ > 0) out_ += ',';
        newline();
    }
    void value_prefix() {
        if (pending_key_) pending_key_ = false;
        else item();
    }
    template <class F>
    Json& scalar(F f) {
        value_prefix();
        f();
        return *this;
    }
    Json& open(char c) {
        value_prefix();
        out_ += c;
        stack_.push_back({c == '{' ? '}' : ']'});
        return *this;
    }
    void quote(const std::string& s) {
        out_ += '"';
        for (const unsigned char ch : s) {
            switch (ch) {
                case '"': out_ += "\\\""; break;
                case '\\': out_ += "\\\\"; break;
                case '\n': out_ += "\\n"; break;
                case '\t': out_ += "\\t"; break;
                case '\r': out_ += "\\r"; break;
                default:
                    if (ch < 0x20) {
                        char b[8];
                        std::snprintf(b, sizeof b, "\\u%04x", ch);
                        out_ += b;
                    } else {
                        out_ += static_cast<char>(ch);
                    }
            }
        }
        out_ += '"';
    }
};

const char* kind_name(BlockKind k) {
    switch (k) {
        case BlockKind::algorithm: return "algorithm";
        case BlockKind::driver: return "driver";
        case BlockKind::ros_input: return "ros_input";
        case BlockKind::ros_output: return "ros_output";
        case BlockKind::ros_service_in: return "ros_service_in";
        case BlockKind::ros_service_out: return "ros_service_out";
    }
    return "?";
}

const char* handler_kind_name(HandlerKind k) {
    switch (k) {
        case HandlerKind::data: return "data";
        case HandlerKind::period: return "period";
        case HandlerKind::eos: return "eos";
        case HandlerKind::configure: return "configure";
        case HandlerKind::activate: return "activate";
        case HandlerKind::deactivate: return "deactivate";
        case HandlerKind::cleanup: return "cleanup";
        case HandlerKind::reply: return "reply";
        case HandlerKind::serve: return "serve";
    }
    return "?";
}

const char* trigger_name(Trigger t) {
    switch (t) {
        case Trigger::trigger: return "trigger";
        case Trigger::latest: return "latest";
        case Trigger::sync: return "sync";
    }
    return "?";
}

long long ns(Duration d) { return static_cast<long long>(d.count()); }

// "max_wait_ns": null (unset: the default), "unbounded", or nanoseconds
void max_wait(Json& j, const std::optional<MaxWait>& m) {
    j.key("max_wait_ns");
    if (!m) j.null();
    else if (m->unbounded) j.val("unbounded");
    else j.val(ns(m->value));
}

std::string tid(TypeId t) { return std::string(t); }
void type_or_null(Json& j, TypeId t) { t.empty() ? j.null() : j.val(tid(t)); }

std::string relative_source(const std::string& file, const std::string& source_dir) {
    namespace fs = std::filesystem;
    if (file.empty() || source_dir.empty()) return file;
    std::error_code ec;
    const fs::path f = fs::weakly_canonical(fs::path(file), ec);
    if (ec) return file;
    const fs::path d = fs::weakly_canonical(fs::path(source_dir), ec);
    if (ec) return file;
    const fs::path rel = f.lexically_relative(d);
    if (rel.empty() || *rel.begin() == "..") return file;  // outside the package (e.g. built-in blocks): as is
    return rel.generic_string();
}

struct TypeEntry {
    std::string wire;
    bool stamped = false;
    std::string view;
};

void write_block(Json& j, const BlockDescriptor& d, const std::string& source_dir) {
    auto in_name = [&](std::size_t i) { return d.inputs.at(i).name; };
    auto out_name = [&](std::size_t i) { return d.outputs.at(i).name; };
    j.obj();
    j.key("name").val(d.name);
    j.key("kind").val(kind_name(d.kind));
    j.key("source");
    if (d.source_file.empty()) {
        j.null();
    } else {
        j.obj().key("file").val(relative_source(d.source_file, source_dir)).key("line").val(d.source_line).end();
    }
    j.key("inputs").arr();
    for (const auto& p : d.inputs) {
        j.obj().key("name").val(p.name).key("type").val(tid(p.type)).key("trigger").val(trigger_name(p.trigger));
        j.key("queue");
        if (p.queue) {
            j.obj().key("depth").val(p.queue->depth);
            j.key("policy").val(p.queue->policy == QueuePolicy::drop_oldest ? "drop_oldest" : "drop_newest").end();
        } else {
            j.null();
        }
        max_wait(j, p.max_wait);
        j.key("init").val(p.init.has_value()).end();
    }
    j.end();
    j.key("outputs").arr();
    for (const auto& p : d.outputs) j.obj().key("name").val(p.name).key("type").val(tid(p.type)).key("stream").opt(p.stream).end();
    j.end();
    j.key("calls").arr();
    for (const auto& c : d.calls) {
        j.obj().key("name").val(c.name).key("request").val(tid(c.request)).key("response").val(tid(c.response));
        j.key("max_inflight").val(c.max_inflight).key("timeout_ns").val(ns(c.timeout));
        max_wait(j, c.max_wait);
        j.end();
    }
    j.end();
    j.key("serves").arr();
    for (const auto& s : d.serves) {
        j.obj().key("name").val(s.name).key("request").val(tid(s.request)).key("response").val(tid(s.response));
        max_wait(j, s.max_wait);
        j.end();
    }
    j.end();
    j.key("handlers").arr();
    for (const auto& h : d.handlers) {
        j.obj().key("name").val(h.name).key("kind").val(handler_kind_name(h.kind));
        std::vector<std::string> triggers, emits, calls;
        for (auto i : h.trigger_ports) triggers.push_back(in_name(i));
        for (auto i : h.emits) emits.push_back(out_name(i));
        for (auto i : h.calls) calls.push_back(d.calls.at(i).name);
        j.key("triggers").names(triggers);
        j.key("period");
        if (h.period) j.obj().key("period_ns").val(ns(h.period->period)).key("catchup").val(h.period->catchup).end();
        else j.null();
        j.key("uses").arr();
        for (const auto& u : h.uses) j.obj().key("port").val(in_name(u.input)).key("optional").val(u.optional).end();
        j.end();
        j.key("emits").names(emits).key("calls").names(calls);
        j.key("call_port");
        h.call_port ? j.val(d.calls.at(*h.call_port).name) : j.null();
        j.key("serve_port");
        h.serve_port ? j.val(d.serves.at(*h.serve_port).name) : j.null();
        j.end();
    }
    j.end();
    j.key("options").obj();
    j.key("reentrant").val(d.options.reentrant).key("threads").val(d.options.threads);
    j.key("restart_process").val(d.options.restart_process).key("sync_exact").val(d.options.sync_exact);
    max_wait(j, d.options.max_wait);
    j.end();
    j.key("ros");
    if (d.kind == BlockKind::algorithm || d.kind == BlockKind::driver) {
        j.null();
    } else {
        j.obj().key("defaults").obj();
        for (const auto& [port, r] : d.ros_defaults) {
            j.key(port).obj().key("topic").val(r.topic).key("stamp");
            r.stamp ? j.val(to_string(*r.stamp)) : j.null();
            j.key("qos").obj().key("reliability");
            if (r.qos.reliability) j.val(*r.qos.reliability == Reliability::reliable ? "reliable" : "best_effort");
            else j.null();
            j.key("depth").opt(r.qos.depth).key("durability");
            if (r.qos.durability) j.val(*r.qos.durability == Durability::transient_local ? "transient_local" : "volatile");
            else j.null();
            j.end().key("static").val(r.static_).end();
        }
        j.end();
        j.key("tf_output").val(d.tf_output);
        j.key("service_error_reply").val(d.service_error_reply);
        j.end();
    }
    j.end();
}

}  // namespace

std::string manifest_json(const ManifestInput& in, const Registry& registry) {
    std::vector<const BlockDescriptor*> blocks;
    for (const auto& lib : in.libraries) {
        for (const auto& name : lib.blocks) {
            const auto* d = registry.find(name);
            if (!d) throw std::runtime_error("block '" + name + "' is not in the registry");
            blocks.push_back(d);
        }
    }
    std::sort(blocks.begin(), blocks.end(), [](auto* a, auto* b) { return a->name < b->name; });

    // Port types (call and serve ports name their request / response types in place)
    std::map<std::string, TypeEntry> types;
    for (const auto* d : blocks) {
        for (const auto& p : d->inputs) {
            auto& t = types[tid(p.type)];
            t.wire = tid(p.wire);
            t.stamped = p.stamped;
        }
        for (const auto& p : d->outputs) {
            auto& t = types[tid(p.type)];
            t.wire = tid(p.wire);
            t.stamped = p.stamped;
            if (!p.view.empty()) t.view = tid(p.view);
        }
    }

    Json j;
    j.obj();
    j.key("fw_manifest").val(kManifestVersion);
    j.key("package").val(in.package);
    j.key("abi").obj().key("version").val(static_cast<long long>(kAbiTag.version));
    j.key("arch").val(kAbiTag.arch).key("compiler").val(kAbiTag.compiler).end();
    j.key("libraries").arr();
    for (const auto& lib : in.libraries) {
        auto names = lib.blocks;
        std::sort(names.begin(), names.end());
        j.obj().key("path").val(lib.path).key("blocks").names(names).end();
    }
    j.end();
    j.key("types").arr();
    for (const auto& [name, t] : types) {
        j.obj().key("name").val(name).key("wire");
        type_or_null(j, t.wire);
        j.key("stamped").val(t.stamped).key("view");
        type_or_null(j, t.view);
        j.end();
    }
    j.end();
    j.key("blocks").arr();
    for (const auto* d : blocks) write_block(j, *d, in.source_dir);
    j.end();
    j.end();
    return j.str();
}

}  // namespace fw
