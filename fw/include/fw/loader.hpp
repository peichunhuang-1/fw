#pragma once

// Loads a block library (.so). Its blocks register themselves during static initialization (§4.1);
// descriptors whose ABI tag differs from the framework's are rejected by the registry (§5).

#include <string>
#include <vector>

namespace fw {

struct LibraryLoad {
    bool ok = false;
    std::vector<std::string> blocks;  // block types the library registered
    std::vector<std::string> errors;  // dlopen failure, ABI mismatches, duplicate names
};

LibraryLoad load_library(const std::string& path);

}  // namespace fw
