#pragma once

#include <deque>
#include <mutex>
#include <string>
#include <vector>

#include "fw/descriptor.hpp"

namespace fw {

// Global registry (§4.1). Lives in libfw_core, so every dlopen'ed .so shares one instance.
// Registration happens during static initialization and therefore never throws: duplicate names,
// ABI mismatches etc. are recorded in errors() for the loader to report.
class Registry {
public:
    static Registry& instance();

    bool add(BlockDescriptor desc);

    // nullptr when not found
    const BlockDescriptor* find(const std::string& name) const;
    std::vector<std::string> names() const;
    std::vector<std::string> errors() const;

private:
    mutable std::mutex mu_;
    std::deque<BlockDescriptor> blocks_;  // deque: add() does not invalidate pointers returned by find()
    std::vector<std::string> errors_;
};

// Whether a descriptor matches this framework's (libfw_core) ABI; on mismatch, why explains it
bool abi_compatible(const AbiTag& tag, std::string* why = nullptr);

}  // namespace fw
