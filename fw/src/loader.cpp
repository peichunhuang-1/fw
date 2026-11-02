#include "fw/loader.hpp"

#include <dlfcn.h>

#include <algorithm>

#include "fw/registry.hpp"

namespace fw {

LibraryLoad load_library(const std::string& path) {
    LibraryLoad r;
    auto& reg = Registry::instance();
    const auto names_before = reg.names();
    const auto errors_before = reg.errors().size();

    // Libraries stay loaded for the life of the process: descriptors point into them.
    if (!dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL)) {
        const char* e = dlerror();
        r.errors.push_back("cannot load '" + path + "': " + (e ? e : "unknown error"));
        return r;
    }
    for (const auto& n : reg.names())
        if (std::find(names_before.begin(), names_before.end(), n) == names_before.end()) r.blocks.push_back(n);
    const auto errors = reg.errors();
    for (std::size_t i = errors_before; i < errors.size(); ++i) r.errors.push_back("'" + path + "': " + errors[i]);
    r.ok = r.errors.empty();
    return r;
}

}  // namespace fw
