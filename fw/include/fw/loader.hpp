#pragma once

// Loads a block library (.so). Its blocks register themselves during static initialization;
// descriptors whose ABI tag differs from the framework's are rejected by the registry.

#include <string>
#include <vector>

namespace fw {

struct LibraryLoad {
    bool ok = false;
    std::vector<std::string> blocks;      // block types the library registered
    std::vector<std::string> errors;      // dlopen failure, ABI mismatches, duplicate names
    std::vector<std::string> validators;  // file validators it registered (fw/file.hpp)
};

LibraryLoad load_library(const std::string& path);

}  // namespace fw
