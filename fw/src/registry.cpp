#include "fw/registry.hpp"

#include <cstring>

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
    }
    blocks_.push_back(std::move(desc));
    return true;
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
