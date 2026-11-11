#include "fw/registry.hpp"
#include "fw/resource.hpp"
#include "fw/write_file.hpp"

#include <algorithm>
#include <cstring>
#include <map>
#include <mutex>
#include <string>

// The anchor of this framework's ABI version (fw/descriptor.hpp): only this one exists, so a library that refers to
// another version's cannot be loaded
extern "C" const char FW_ABI_ANCHOR = 0;

namespace fw {

Registry& Registry::instance() {
    static Registry r;
    return r;
}

bool abi_compatible(const AbiTag& tag, std::string* why) {
    // kAbiTag here is fixed when libfw_core is compiled, so it represents the framework itself
    const bool ok = tag.version == kAbiTag.version && std::strcmp(tag.arch, kAbiTag.arch) == 0 &&
                    std::strcmp(tag.compiler, kAbiTag.compiler) == 0;
    if (!ok && why) {
        *why = "descriptor ABI " + std::to_string(tag.version) + "/" + tag.arch + "/" + tag.compiler +
               ", framework ABI " + std::to_string(kAbiTag.version) + "/" + kAbiTag.arch + "/" +
               kAbiTag.compiler + "; rebuild with the same framework version and toolchain";
    }
    return ok;
}

bool Registry::add(BlockDescriptor desc) {
    std::lock_guard<std::mutex> lock(mu_);
    std::string why;
    if (!abi_compatible(desc.abi, &why)) {
        errors_.push_back("block '" + desc.name + "' rejected: " + why);
        return false;
    }
    for (const auto& b : blocks_) {
        if (b.name == desc.name) {
            errors_.push_back("duplicate block name: '" + desc.name + "'");
            return false;
        }
        if (desc.kind == BlockKind::fs_plugin && b.kind == BlockKind::fs_plugin && b.prefix == desc.prefix && !b.per_port_type) {
            errors_.push_back("filesystem plugins '" + b.name + "' and '" + desc.name + "' both declare " + desc.prefix + "://");
            return false;
        }
    }
    if (desc.kind == BlockKind::fs_plugin)
        for (const auto& [p, f] : factories_)
            if (p == desc.prefix) {
                errors_.push_back("filesystem plugin '" + desc.name + "' declares " + p + "://, which is built in");
                return false;
            }
    blocks_.push_back(std::move(desc));
    return true;
}

void Registry::add_error(std::string error) {
    std::lock_guard<std::mutex> lock(mu_);
    errors_.push_back(std::move(error));
}

void Registry::add_enum(EnumDesc desc) {
    std::lock_guard<std::mutex> lock(mu_);
    for (std::size_t i = 0; i < desc.values.size(); ++i)
        for (std::size_t k = i + 1; k < desc.values.size(); ++k)
            if (desc.values[i].first == desc.values[k].first) {
                errors_.push_back("FW_ENUM(" + std::string(desc.type) + "): the name '" + desc.values[i].first +
                                  "' is listed twice");
                return;
            } else if (desc.values[i].second == desc.values[k].second) {
                errors_.push_back("FW_ENUM(" + std::string(desc.type) + "): '" + desc.values[i].first + "' and '" +
                                  desc.values[k].first + "' have the same value; a name maps to one value and back");
                return;
            }
    for (const auto& e : enums_) {
        if (e.type != desc.type) continue;
        if (e.values != desc.values)
            errors_.push_back("FW_ENUM(" + std::string(desc.type) +
                              ") is registered twice with different names or values (two libraries disagree)");
        return;  // the same enum from another library: the first one is kept
    }
    enums_.push_back(std::move(desc));
}

const EnumDesc* Registry::find_enum(TypeId type) const {
    std::lock_guard<std::mutex> lock(mu_);
    for (const auto& e : enums_)
        if (e.type == type) return &e;
    return nullptr;
}

std::vector<TypeId> Registry::enum_types() const {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<TypeId> v;
    for (const auto& e : enums_) v.push_back(e.type);
    return v;
}

void Registry::add_source_factory(const std::string& prefix, SourceFactory make) {
    std::lock_guard<std::mutex> lock(mu_);
    for (auto& [p, f] : factories_)
        if (p == prefix) {
            f = make;
            return;
        }
    factories_.push_back({prefix, make});
}

const BlockDescriptor* Registry::plugin(const std::string& prefix, const InputPortDesc& target, std::string& error) {
    std::lock_guard<std::mutex> lock(mu_);
    for (const auto& b : blocks_)
        if (b.kind == BlockKind::fs_plugin && b.prefix == prefix && !b.per_port_type) return &b;
    for (const auto& [p, make] : factories_) {
        if (p != prefix) continue;
        const std::string name = prefix + ":" + std::string(target.type);  // one per port type
        for (const auto& b : blocks_)
            if (b.name == name) return &b;
        BlockDescriptor d = make(target, error);
        if (!error.empty()) return nullptr;
        d.name = name;
        d.kind = BlockKind::fs_plugin;
        d.prefix = prefix;
        d.per_port_type = true;
        blocks_.push_back(std::move(d));
        return &blocks_.back();
    }
    std::string known;
    for (const auto& b : blocks_)
        if (b.kind == BlockKind::fs_plugin && !b.per_port_type) known += (known.empty() ? "" : ", ") + b.prefix + "://";
    for (const auto& [p, f] : factories_) known += (known.empty() ? "" : ", ") + p + "://";
    error = "no filesystem plugin for " + prefix + ":// (known: " + (known.empty() ? "none" : known) + ")";
    return nullptr;
}

void Registry::add_writer_factory(const std::string& prefix, WriterFactory make, std::string variant) {
    std::lock_guard<std::mutex> lock(mu_);
    for (auto& w : writer_factories_)
        if (w.prefix == prefix) {
            w.make = make;
            w.variant = std::move(variant);
            return;
        }
    writer_factories_.push_back({prefix, make, std::move(variant)});
}

bool Registry::writer_factory(const std::string& prefix) const {
    std::lock_guard<std::mutex> lock(mu_);
    for (const auto& w : writer_factories_)
        if (w.prefix == prefix) return true;
    return false;
}

const BlockDescriptor* Registry::writer_plugin(const std::string& prefix, TypeId type, std::string& error,
                                               const OutputPortDesc* source) {
    std::lock_guard<std::mutex> lock(mu_);
    for (const auto& b : blocks_)
        if (b.kind == BlockKind::fs_plugin && b.prefix == prefix && !b.per_port_type) {
            if (b.inputs.empty() && b.serves.empty()) {
                error = "plugin '" + b.name + "' (" + prefix + "://) has no write port; it only provides values";
                return nullptr;
            }
            return &b;
        }
    for (const auto& w : writer_factories_) {
        if (w.prefix != prefix) continue;
        // One per type, shared with a source factory of the prefix unless the writer is a variant
        const std::string name = prefix + ":" + std::string(type) + (w.variant.empty() ? "" : "+" + w.variant);
        for (const auto& b : blocks_)
            if (b.name == name) return &b;
        BlockDescriptor d = w.make(type, source, error);
        if (!error.empty()) return nullptr;
        d.name = name;
        d.kind = BlockKind::fs_plugin;
        d.prefix = prefix;
        d.per_port_type = true;
        blocks_.push_back(std::move(d));
        return &blocks_.back();
    }
    for (const auto& [p, f] : factories_)
        if (p == prefix) {
            error = prefix + ":// takes no writes yet";
            return nullptr;
        }
    error = "no filesystem plugin for " + prefix + "://";
    return nullptr;
}

namespace detail {
const std::string& write_file_request_id(TypeId value_type) {
    static std::mutex mu;
    static std::map<std::string, std::string> ids;  // nodes never move: the references stay valid
    std::lock_guard<std::mutex> lk(mu);
    const std::string key(value_type);
    auto it = ids.find(key);
    if (it == ids.end()) it = ids.emplace(key, "fw/WriteFile/" + key).first;
    return it->second;
}
}  // namespace detail

const BlockDescriptor* Registry::resource_block(const ResourcePortDesc& port) {
    std::lock_guard<std::mutex> lock(mu_);
    const std::string name = "resource:" + std::string(port.type);
    for (const auto& b : blocks_)
        if (b.name == name) return &b;
    BlockDescriptor d;
    d.name = name;
    d.kind = BlockKind::resource;
    if (!port.file) {  // a fw::File has no version port (§4.4)
        OutputPortDesc v;
        v.name = "version";
        const TypeInfo t = type_info<ResourceVersion>();
        v.type = t.id;
        d.outputs.push_back(v);
    }
    ResourcePortDesc value = port;
    value.name = "value";
    value.write = value.nonblocking = false;
    d.resources.push_back(value);
    blocks_.push_back(std::move(d));
    return &blocks_.back();
}

namespace detail {
std::string check_plugin_prefix(const std::string& prefix) {
    bool ok = !prefix.empty() && prefix[0] >= 'a' && prefix[0] <= 'z';
    for (char c : prefix) ok = ok && ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_');
    if (!ok) return "PREFIX(\"" + prefix + "\") is not a folder name (lowercase letters, digits and _, starting with a letter)";
    if (prefix == "bags") return "bags:// is built in (mcap files, §4.7)";
    return {};
}
}  // namespace detail

std::vector<std::string> Registry::prefixes() const {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<std::string> r;
    for (const auto& [p, f] : factories_) r.push_back(p);
    for (const auto& w : writer_factories_)
        if (std::find(r.begin(), r.end(), w.prefix) == r.end()) r.push_back(w.prefix);
    for (const auto& b : blocks_)
        if (b.kind == BlockKind::fs_plugin && !b.per_port_type) r.push_back(b.prefix);
    return r;
}

const BlockDescriptor* Registry::find(const std::string& name) const {
    std::lock_guard<std::mutex> lock(mu_);
    for (const auto& b : blocks_) {
        if (b.name == name) return &b;
    }
    return nullptr;
}

std::vector<std::string> Registry::names() const {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<std::string> r;
    for (const auto& b : blocks_) r.push_back(b.name);
    return r;
}

std::vector<std::string> Registry::errors() const {
    std::lock_guard<std::mutex> lock(mu_);
    return errors_;
}

}  // namespace fw
