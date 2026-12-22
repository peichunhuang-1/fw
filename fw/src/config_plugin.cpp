// config://: the built-in parameter source. A factory-made plugin: its one output has the FW_PARAMS type of
// the port it feeds; it reads <root>/config/<path>, takes the fragment (#/a/b) and decodes it, at configure.
// Hot reload: when the file changed it sends again, only when its own fragment's value changed; a file that does not
// read or decode keeps the last value and reports degraded until it does.
#include <algorithm>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include <sys/stat.h>

#include "fw/config_source.hpp"
#include "fw/param_file.hpp"
#include "fw/params.hpp"
#include "fw/pending.hpp"
#include "fw/plugin.hpp"
#include "fw/registry.hpp"
#include "text.hpp"

namespace fw {
namespace {

// Size, modification time and inode: a file read while it changed is read again. A different stamp proves a change;
// an equal one proves nothing (Linux file times are coarse: a same-size rewrite within one tick keeps all three).
struct Stamp {
    long long size = -1, mtime_ns = 0, inode = 0;
    bool operator==(const Stamp& o) const { return size == o.size && mtime_ns == o.mtime_ns && inode == o.inode; }
};
Stamp stamp_of(const std::string& path) {
    struct stat st{};
    Stamp s;
    if (::stat(path.c_str(), &st) != 0) return s;
    s.size = static_cast<long long>(st.st_size);
#ifdef __APPLE__
    s.mtime_ns = static_cast<long long>(st.st_mtimespec.tv_sec) * 1000000000LL + st.st_mtimespec.tv_nsec;
#else
    s.mtime_ns = static_cast<long long>(st.st_mtim.tv_sec) * 1000000000LL + st.st_mtim.tv_nsec;
#endif
    s.inode = static_cast<long long>(st.st_ino);
    return s;
}

// One parse per file content, shared by the instances reading parts of it. Keyed by the content
// itself: the file is read on every change anyway, and its stamp cannot tell a same-size rewrite within one tick.
struct Parsed {
    bool readable = false;
    std::string text;
    std::shared_ptr<const ParamNode> root;
    std::string error;
};
std::mutex cache_mu;
std::map<std::string, Parsed> cache;

Parsed parse_file(const std::string& path) {
    for (int attempt = 0;; ++attempt) {
        const Stamp before = stamp_of(path);
        Parsed p;
        p.readable = internal::read_text(path, p.text);
        if (!(stamp_of(path) == before) && attempt < 5) continue;  // changed while read: read it again
        std::lock_guard<std::mutex> lk(cache_mu);
        if (auto it = cache.find(path);
            it != cache.end() && it->second.readable == p.readable && it->second.text == p.text)
            return it->second;
        if (!p.readable) {
            p.error = path + ": cannot be read";
        } else {
            try {
                p.root = std::make_shared<const ParamNode>(parse_param_yaml(p.text, path));
            } catch (const std::exception& e) { p.error = e.what(); }
        }
        cache[path] = p;
        return p;
    }
}

// This process's config:// instances and the pending overlay: the effective value is the YAML file with the
// overlay set on top
struct Held {
    std::string path, fragment, root;
    const ParamsSchema* schema = nullptr;
    std::optional<ConfigOverrides> overrides;  // a sub-graph instance's config pin
};
std::mutex held_mu;
std::mutex proposer_mu;
Proposer proposer;  // fw_container's link to fw_agent
std::vector<const Held*> held;
std::map<std::string, std::vector<std::pair<std::string, ParamNode>>> overlay;  // path -> key -> value

// The effective document of a file (held_mu held): the parse, with the overlay set on top
std::shared_ptr<const ParamNode> effective(const std::string& path, const Parsed& p) {
    auto it = overlay.find(path);
    if (!p.root || it == overlay.end() || it->second.empty()) return p.root;
    auto doc = std::make_shared<ParamNode>(*p.root);
    for (const auto& [key, v] : it->second) {
        try {
            param_set(*doc, key, v);
        } catch (const std::exception&) {  // a list element that is gone from the file: the file wins
        }
    }
    return doc;
}

// The overrides' lines, marked as the second file's (ParamDecoder: kParamSecondFileLine)
void mark_second(ParamNode& n) {
    if (n.line > 0) n.line += kParamSecondFileLine;
    for (auto& k : n.keys)
        if (k.line > 0) k.line += kParamSecondFileLine;
    for (auto& i : n.items) mark_second(i);
}

// over merged onto base: maps key by key, anything else replaced whole
void merge_into(ParamNode& base, const ParamNode& over) {
    if (base.kind != ParamNode::Kind::map || over.kind != ParamNode::Kind::map) {
        base = over;
        return;
    }
    for (std::size_t i = 0; i < over.keys.size() && i < over.items.size(); ++i) {
        bool found = false;
        for (std::size_t j = 0; j < base.keys.size() && j < base.items.size(); ++j)
            if (base.keys[j].name == over.keys[i].name) {
                merge_into(base.items[j], over.items[i]);
                found = true;
                break;
            }
        if (!found) {
            base.keys.push_back(over.keys[i]);
            base.items.push_back(over.items[i]);
        }
    }
}

// The document a config:// reads (held_mu held): the file with its pending overlay, and the instance's overrides
// (with their own overlay) merged on top. ov_doc: the overrides file to use instead of the file's own content (a
// trial value); null when there is none or it is read here.
std::shared_ptr<const ParamNode> document(const std::string& path, const Parsed& p, const ConfigOverrides* ov,
                                          std::vector<std::string>& errors, const ParamNode* ov_doc = nullptr) {
    std::shared_ptr<const ParamNode> doc = effective(path, p);
    if (!ov || !doc) return doc;
    std::shared_ptr<const ParamNode> odoc;
    if (ov_doc) {
        odoc = std::shared_ptr<const ParamNode>(std::shared_ptr<const ParamNode>{}, ov_doc);
    } else {
        const Parsed q = parse_file(ov->path);
        if (!q.root) {
            errors.push_back(q.error + " (the config overrides of sub-graph instance '" + ov->instance + "')");
            return nullptr;
        }
        odoc = effective(ov->path, q);
    }
    std::string why;
    const ParamNode* part = param_pointer(*odoc, ov->pointer, why);
    if (!part) return doc;  // nothing overridden in this file
    ParamNode over = *part;
    mark_second(over);
    auto merged = std::make_shared<ParamNode>(*doc);
    merge_into(*merged, over);
    return merged;
}

// Every problem of one file for one structure; the value when there is none. canonical: the fragment's content.
std::shared_ptr<void> read(const ParamsSchema& schema, const std::string& path, const std::string& fragment,
                           std::vector<std::string>& errors, std::string* canonical = nullptr,
                           const ConfigOverrides* ov = nullptr) {
    const Parsed p = parse_file(path);
    if (!p.root) {
        errors.push_back(p.error);
        return nullptr;
    }
    std::shared_ptr<const ParamNode> doc;
    {
        std::lock_guard<std::mutex> lk(held_mu);
        doc = document(path, p, ov, errors);
    }
    if (!doc) return nullptr;
    std::string why;
    const ParamNode* n = param_pointer(*doc, fragment, why);
    if (!n) {
        errors.push_back(path + ": #" + fragment + ": " + why);
        return nullptr;
    }
    if (canonical) *canonical = param_canonical(*n);
    ParamDecoder dec(path, ov ? ov->path : std::string());
    auto v = schema.decode(*n, dec);
    errors = dec.errors();
    return v;
}

bool under(const std::string& key, const std::string& fragment) {
    return fragment.empty() || key == fragment || key.rfind(fragment + "/", 0) == 0;
}

class ConfigSource final : public PluginInstance {
public:
    ~ConfigSource() override {
        std::lock_guard<std::mutex> lk(held_mu);
        held.erase(std::remove(held.begin(), held.end(), &me_), held.end());
    }

    void call(HandlerKind kind, PluginContext& ctx) override {
        if (kind != HandlerKind::configure) return;
        std::vector<std::string> errors;
        auto v = read(*ctx.descriptor().outputs[0].params, ctx.path(), ctx.fragment(), errors, &sent_, ctx.overrides());
        if (!v) throw std::runtime_error(internal::joined(errors, "; "));
        ctx.emit_payload(0, std::move(v));
        me_ = Held{ctx.path(), ctx.fragment(), ctx.root(), ctx.descriptor().outputs[0].params, {}};
        if (ctx.overrides()) me_.overrides = *ctx.overrides();
        {
            std::lock_guard<std::mutex> lk(held_mu);
            if (std::find(held.begin(), held.end(), &me_) == held.end()) held.push_back(&me_);
        }
        notice_pending(ctx);
    }

    // Hot reload: its own fragment, sent when it changed; otherwise the last value stays
    void file_changed(PluginContext& ctx) override {
        std::vector<std::string> errors;
        std::string text;
        auto v = read(*ctx.descriptor().outputs[0].params, ctx.path(), ctx.fragment(), errors, &text, ctx.overrides());
        if (!v) {
            ctx.report(Health::degraded, internal::joined(errors, "; ") + "; keeping the last value");
            return;
        }
        ctx.report(Health::ok, {});
        if (text == sent_) return;  // comments or layout only, or another part of the file
        sent_ = text;
        ctx.emit_payload(0, std::move(v));
    }

private:
    // A restart reads the YAML only: say that changes are waiting for review
    void notice_pending(PluginContext& ctx) {
        const std::string config = ctx.root() + "/config/";
        const ConfigOverrides* ov = ctx.overrides();
        const std::string& file = ov ? ov->path : ctx.path();  // with overrides, changes are made in that file
        const std::string scope = ov ? ov->pointer + ctx.fragment() : ctx.fragment();
        if (file.rfind(config, 0) != 0) return;
        try {
            std::size_t n = 0;
            for (const auto& e : read_pending(ctx.root(), file.substr(config.size()))) n += under(e.key, scope) ? 1 : 0;
            if (n)
                ctx.warn(std::to_string(n) +
                         " pending change(s) of this file are not applied (a start reads the YAML "
                         "file only); review them with fw params diff");
        } catch (const std::exception& e) { ctx.warn(std::string("cannot read its pending changes: ") + e.what()); }
    }

    std::string sent_;  // canonical text of the fragment last sent
    Held me_;

public:
    // The proposal port (config:<type>+propose): the keys that differ from the effective value go to fw_agent
    void invoke(std::size_t, Invocation& inv) override {
        PluginContext& ctx = *inv.plugin_ctx;
        const ParamsSchema& schema = *ctx.descriptor().outputs[0].params;
        std::vector<ProposalEntry> entries;
        std::string text;
        try {
            text = schema.text(inv.inputs[0]->data.get());
            entries = proposal(schema, ctx.path(), ctx.fragment(), parse_param_yaml(text, "the proposal"),
                               ctx.overrides());
        } catch (const std::exception& e) {
            ctx.report(Health::degraded, std::string("a proposal could not be read: ") + e.what());
            return;
        }
        if (entries.empty()) return;  // nothing differs
        Proposer p;
        {
            std::lock_guard<std::mutex> lk(proposer_mu);
            p = proposer;
        }
        const std::string& file = ctx.overrides() ? ctx.overrides()->path : ctx.path();  // proposed into the overrides
        const std::string why = p ? p(ctx.root(), file, entries)
                                  : "there is no fw_agent (run the box with fw_container)";
        if (!why.empty()) {
            std::string all;
            for (const auto& e : entries) all += (all.empty() ? "" : ", ") + e.key + ": " + e.value;
            ctx.report(Health::degraded, "a proposal did not reach the pending layer: " + why);
            ctx.warn("proposal not delivered, recorded here so it is not lost: " + all);
        }
    }

private:
    // The fields whose proposed value differs from the effective one, with what fw_agent needs to keep them
    // With a sub-graph instance's overrides, the keys are the overrides file's: <pointer><fragment>/<field>
    static std::vector<ProposalEntry> proposal(const ParamsSchema& schema, const std::string& path,
                                               const std::string& fragment, const ParamNode& proposed,
                                               const ConfigOverrides* ov) {
        const Parsed p = parse_file(path);
        const Parsed file_p = ov ? parse_file(ov->path) : p;  // where the change is written
        std::shared_ptr<const ParamNode> doc;
        {
            std::lock_guard<std::mutex> lk(held_mu);
            std::vector<std::string> ignored;
            doc = p.root ? document(path, p, ov, ignored) : nullptr;
        }
        const std::string prefix = ov ? ov->pointer : std::string();
        std::vector<ProposalEntry> out;
        for (const auto& f : schema.fields) {
            const ParamNode* v = nullptr;
            for (std::size_t i = 0; i < proposed.keys.size() && i < proposed.items.size(); ++i)
                if (proposed.keys[i].name == f.key) v = &proposed.items[i];
            if (!v) continue;
            ProposalEntry e;
            const std::string in_doc = fragment + "/" + f.key;
            e.key = prefix + in_doc;
            e.value = param_flow(*v);
            std::string why;
            const ParamNode* now = doc ? param_pointer(*doc, in_doc, why) : nullptr;
            if (now && param_flow(*now) == e.value) continue;
            if (file_p.root)
                if (const ParamNode* in_file = param_pointer(*file_p.root, e.key, why)) {
                    e.base = param_flow(*in_file);
                    e.has_base = true;
                }
            e.scope = prefix + fragment;
            e.group = f.group;
            for (const auto& g : schema.groups)
                if (g.name == f.group) {
                    e.persist = g.persist == Persist::ask;
                    e.apply = g.apply_immediate || !e.persist;
                }
            out.push_back(std::move(e));
        }
        return out;
    }
};

// config:// with a proposal port: the source descriptor and a write port "propose" of the same structure
BlockDescriptor make_propose(TypeId type, const OutputPortDesc* source, std::string& error);

std::vector<std::string> check(const BlockDescriptor& d, const std::string& path, const std::string& fragment) {
    std::vector<std::string> errors;
    read(*d.outputs[0].params, path, fragment, errors);
    return errors;
}

std::vector<std::string> check_overridden(const BlockDescriptor& d, const std::string& path,
                                          const std::string& fragment, const ConfigOverrides& ov) {
    std::vector<std::string> errors;
    read(*d.outputs[0].params, path, fragment, errors, nullptr, &ov);
    return errors;
}

BlockDescriptor make(const InputPortDesc& target, std::string& error) {
    if (!target.params) {
        error = "config:// feeds parameter ports (a FW_PARAMS structure); '" + target.name + "' takes " +
                std::string(target.type);
        return {};
    }
    if (target.params->hardware) {  // hardware comes from the robot only
        error = "'" + target.name + "' is hardware (FW_HARDWARE " + std::string(target.type) +
                "): it takes only robot://<robot>/hardware, not config://";
        return {};
    }
    BlockDescriptor d;
    OutputPortDesc o;
    o.name = "value";
    o.type = target.type;
    o.guaranteed = true;
    o.params = target.params;
    d.outputs.push_back(o);
    d.create_plugin = [] { return std::unique_ptr<PluginInstance>(new ConfigSource); };
    d.watches_file = true;  // hot reload
    d.check_source = &check;
    d.check_overridden = &check_overridden;
    return d;
}

}  // namespace

ConfigSetCheck config_check_set(const std::string& path, const std::string& key, const std::string& value) {
    ConfigSetCheck r;
    ParamNode v;
    try {
        v = parse_param_yaml(value, "the value");
    } catch (const std::exception& e) {
        r.errors.push_back(std::string("not a YAML value: ") + e.what());
        return r;
    }
    const Parsed p = parse_file(path);
    std::lock_guard<std::mutex> lk(held_mu);
    if (p.root) {
        std::string why;
        if (const ParamNode* now = param_pointer(*p.root, key, why)) {
            r.base = param_flow(*now);
            r.has_base = true;
        }
    }
    std::shared_ptr<const ParamNode> doc = p.root ? effective(path, p) : nullptr;
    for (const Held* h : held) {
        // path is the file read, or the overrides file of a sub-graph instance (its keys: <pointer><fragment>/...)
        // (a change of the file itself reaches an instance with overrides too: what they leave out is the file's)
        const bool via_overrides = h->overrides && h->overrides->path == path;
        const std::string scope = via_overrides ? h->overrides->pointer + h->fragment : h->fragment;
        if ((!via_overrides && h->path != path) || !under(key, scope)) continue;
        r.held = true;
        r.scope = scope;
        const std::string rel = key.substr(scope.size());  // "/kp" or "/lens/k1"
        const std::string field = rel.size() > 1
                                      ? rel.substr(1, rel.find('/', 1) == std::string::npos ? std::string::npos
                                                                                            : rel.find('/', 1) - 1)
                                      : "";
        if (field.empty()) {
            r.errors.push_back(key + " is the whole structure; set its keys one by one");
            continue;
        }
        for (const auto& f : h->schema->fields)
            if (f.key == field) {
                r.group = f.group;
                for (const auto& g : h->schema->groups)
                    if (g.name == f.group) r.persist = g.persist == Persist::ask;
            }
        if (!doc) {
            r.errors.push_back(p.error);
            continue;
        }
        ParamNode trial = *doc;
        try {
            param_set(trial, key, v);
        } catch (const std::exception& e) {
            r.errors.push_back(key + ": " + e.what());
            continue;
        }
        std::shared_ptr<const ParamNode> read_doc(std::shared_ptr<const ParamNode>{}, &trial);
        if (via_overrides) {  // the trial overrides merged onto the file the instance reads
            const Parsed f = parse_file(h->path);
            if (!f.root) {
                r.errors.push_back(f.error);
                continue;
            }
            read_doc = document(h->path, f, &*h->overrides, r.errors, &trial);
            if (!read_doc) continue;
        } else if (h->overrides) {  // the trial file with the instance's overrides on top
            const Parsed q = parse_file(h->overrides->path);
            if (q.root) {
                std::string why;
                if (const ParamNode* part = param_pointer(*effective(h->overrides->path, q), h->overrides->pointer,
                                                          why)) {
                    ParamNode over = *part;
                    mark_second(over);
                    auto merged = std::make_shared<ParamNode>(trial);
                    merge_into(*merged, over);
                    read_doc = merged;
                }
            }
        }
        std::string why;
        const ParamNode* n = param_pointer(*read_doc, h->fragment, why);
        ParamDecoder dec(h->path, h->overrides ? h->overrides->path : std::string());
        if (n) h->schema->decode(*n, dec);
        for (const auto& e : dec.errors()) r.errors.push_back(e);
    }
    return r;
}

std::map<std::string, std::vector<std::pair<std::string, std::string>>> overlay_text;  // as fw_agent sent it

void config_set_overlay(const std::string& path, const std::vector<std::pair<std::string, std::string>>& entries) {
    std::vector<std::pair<std::string, ParamNode>> nodes;
    for (const auto& [key, text] : entries)
        nodes.emplace_back(key, parse_param_yaml(text, "the pending value of " + key));
    std::lock_guard<std::mutex> lk(held_mu);
    if (nodes.empty()) {
        overlay.erase(path);
        overlay_text.erase(path);
    } else {
        overlay[path] = std::move(nodes);
        overlay_text[path] = entries;
    }
}

std::vector<std::pair<std::string, std::string>> config_overlay(const std::string& path) {
    std::lock_guard<std::mutex> lk(held_mu);
    auto it = overlay_text.find(path);
    return it == overlay_text.end() ? std::vector<std::pair<std::string, std::string>>{} : it->second;
}

std::vector<std::pair<std::string, std::string>> config_held_files() {
    std::lock_guard<std::mutex> lk(held_mu);
    std::vector<std::pair<std::string, std::string>> out;
    auto add = [&](const std::string& path, const std::string& root) {
        if (std::find(out.begin(), out.end(), std::make_pair(path, root)) == out.end()) out.emplace_back(path, root);
    };
    for (const Held* h : held) {
        add(h->path, h->root);
        if (h->overrides) add(h->overrides->path, h->root);  // its changes are made there
    }
    return out;
}

std::vector<ConfigOverrides> config_held_overrides() {
    std::lock_guard<std::mutex> lk(held_mu);
    std::vector<ConfigOverrides> out;
    for (const Held* h : held)
        if (h->overrides && std::none_of(out.begin(), out.end(), [&](const ConfigOverrides& o) {
                return o.instance == h->overrides->instance && o.file == h->overrides->file;
            }))
            out.push_back(*h->overrides);
    return out;
}

namespace {
BlockDescriptor make_propose(TypeId type, const OutputPortDesc* source, std::string& error) {
    const ParamsSchema* params = source ? source->params : nullptr;
    if (!params) {
        error = "config:// takes proposals of a FW_PARAMS structure, not " + std::string(type);
        return {};
    }
    InputPortDesc target;
    target.name = "propose";
    target.type = type;
    target.params = params;
    BlockDescriptor d = make(target, error);
    InputPortDesc in;
    in.name = "propose";
    in.type = type;
    in.params = params;
    in.trigger = Trigger::trigger;
    in.queue = QueueSpec{1, QueuePolicy::drop_oldest};  // the latest proposal; the pending layer keeps one per key
    in.coalesce = true;
    d.inputs.push_back(in);
    HandlerDesc h;
    h.name = "propose";
    h.kind = HandlerKind::data;
    h.trigger_ports = {0};
    d.handlers.push_back(h);
    return d;
}
}  // namespace

void config_set_proposer(Proposer p) {
    std::lock_guard<std::mutex> lk(proposer_mu);
    proposer = std::move(p);
}

void register_config_source() {
    Registry::instance().add_source_factory("config", &make);
    Registry::instance().add_writer_factory("config", &make_propose, "propose");
}

}  // namespace fw
